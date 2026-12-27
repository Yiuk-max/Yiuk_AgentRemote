#include "failure.h"
#include "visionservice.h"
#include "ocrlocator.h"

#include "apppaths.h"

#include "input/inputcontroller.h"

#include <QBuffer>
#include <QColor>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QThread>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtMath>
#include <QSaveFile>
#include <QStandardPaths>

namespace yiuk::vision {

namespace {

constexpr double kStableMeanThreshold = 0.001;
constexpr double kStablePixelThreshold = 0.001;
constexpr int kStableFrameCount = 3;
constexpr int kWaitPollMs = 250;

struct ProgressMetrics {
    double progress = 0.0;
    double confidence = 0.0;
    QString orientation;
    int filledPixels = 0;
    int totalPixels = 0;
};

bool cancelledNow(const std::atomic_bool *flag) { return flag && flag->load(); }

bool captureForWait(VisionService &service, const QString &sessionId, const QRect &region,
                    bool reuseFrame, const std::atomic_bool *cancelled, CaptureOutcome *outcome,
                    QString *code, QString *message) {
    CaptureOptions options;
    options.saveToDisk = false;
    options.keepImage = true;
    if (reuseFrame) {
        options.geometry = CaptureOptions::Geometry::ReuseFrame;
    } else {
        options.hasRegion = true;
        options.region = region;
        options.scale = 1.0;
    }
    return service.capture(sessionId, options, cancelled, outcome, code, message);
}

QJsonArray waitRegion(const QRect &region) {
    return QJsonArray{region.left(), region.top(), region.right() + 1, region.bottom() + 1};
}

ProgressMetrics measureProgress(const QImage &image, const QString &requested) {
    ProgressMetrics result;
    result.totalPixels = image.width() * image.height();
    if (image.isNull() || result.totalPixels <= 0) return result;
    const QColor background = image.pixelColor(0, 0);
    auto foreground = [&](int x, int y) {
        const QColor color = image.pixelColor(x, y);
        return qAbs(color.red() - background.red()) + qAbs(color.green() - background.green()) +
                   qAbs(color.blue() - background.blue()) > 45;
    };
    double horizontalProgress = 0.0, horizontalConfidence = 0.0;
    int horizontalLast = -1;
    for (int x = 0; x < image.width(); ++x) {
        int count = 0;
        for (int y = 0; y < image.height(); ++y)
            if (foreground(x, y)) ++count;
        const double fraction = double(count) / image.height();
        horizontalConfidence = qMax(horizontalConfidence, fraction);
        if (fraction >= 0.15) horizontalLast = x;
    }
    if (horizontalLast >= 0)
        horizontalProgress = double(horizontalLast + 1) / image.width();

    double verticalProgress = 0.0, verticalConfidence = 0.0;
    int verticalLast = -1;
    for (int y = 0; y < image.height(); ++y) {
        int count = 0;
        for (int x = 0; x < image.width(); ++x)
            if (foreground(x, y)) ++count;
        const double fraction = double(count) / image.width();
        verticalConfidence = qMax(verticalConfidence, fraction);
        if (fraction >= 0.15) verticalLast = y;
    }
    if (verticalLast >= 0)
        verticalProgress = double(verticalLast + 1) / image.height();

    if (requested == "horizontal") {
        result.orientation = "horizontal";
        result.progress = horizontalProgress;
        result.confidence = horizontalConfidence;
    } else if (requested == "vertical") {
        result.orientation = "vertical";
        result.progress = verticalProgress;
        result.confidence = verticalConfidence;
    } else if (horizontalConfidence >= verticalConfidence) {
        result.orientation = "horizontal";
        result.progress = horizontalProgress;
        result.confidence = horizontalConfidence;
    } else {
        result.orientation = "vertical";
        result.progress = verticalProgress;
        result.confidence = verticalConfidence;
    }
    result.progress = qBound(0.0, result.progress, 1.0);
    result.confidence = qBound(0.0, result.confidence, 1.0);
    result.filledPixels = qRound(result.progress * result.totalPixels);
    return result;
}

}  // namespace

namespace {

// 只覆盖本次 acquire 的 RAII：任何提前返回都会归还会话门。
struct LimiterGuard {
    SessionLimiter *limiter;
    QString sessionId;
    ~LimiterGuard() { limiter->release(sessionId); }
};

QString normalizedFormat(const QString &format) {
    if (format.compare(QLatin1String("jpeg"), Qt::CaseInsensitive) == 0 ||
        format.compare(QLatin1String("jpg"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("jpeg");
    return QStringLiteral("png");
}

// 定位输入是截图像素；只有 UIA 接受物理屏幕坐标。无效区域不能退化为全屏搜索。
bool physicalQuery(const TextQuery &input, const ScreenGeometry &g, TextQuery *out, QString *code, QString *message) {
    *out = input;
    if (input.region.isNull()) return true;
    if (!input.region.isValid() || !QRect(0, 0, g.width, g.height).contains(input.region))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("region 必须完整落在截图内"));
    out->region = screenshotRectToScreen(g, input.region);
    return out->region.isValid() || failWith(code, message, "SCREENSHOT_FAILED", QStringLiteral("截图几何无效"));
}

// WinRT 在复杂桌面上可能漏掉小标签。只识别同一帧的指定区域，词框仍按整张截图返回。
bool recognizeRegion(const CaptureOutcome &shot, const TextQuery &query, const std::atomic_bool *cancelled,
                     OcrOutcome *out, QString *code, QString *message) {
    if (query.region.isNull()) return recognizeText(shot.image, query.text, cancelled, out, code, message);
    if (!query.region.isValid() || !shot.image.rect().contains(query.region))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("region 必须完整落在截图内"));
    if (!recognizeText(shot.image.copy(query.region), query.text, cancelled, out, code, message)) return false;
    for (auto &line : out->lines)
        for (auto &word : line.words) word.rect.translate(query.region.topLeft());
    return true;
}

// 视觉结果共用的坐标基准字段。
QJsonObject capturedPayload(const ScreenGeometry &geometry, const QString &screenshotId,
                            const QString &layoutVersion) {
    QJsonObject payload = geometryToJson(geometry);
    payload.insert(QStringLiteral("captured"), true);
    payload.insert(QStringLiteral("screenshot_id"), screenshotId);
    payload.insert(QStringLiteral("layout_version"), layoutVersion);
    return payload;
}

// 一个视觉命中（UIA / OCR / OpenCV）的统一 JSON 形状。
// automationId / enabled 只有 UIA 候选才有值（OCR / OpenCV 不伪造控件属性）。
QJsonObject matchJson(const QRect &rect, double score, const QString &source, const QString &text,
                      const QString &controlType, const QString &automationId = QString(),
                      int enabled = -1, double scale = 1.0) {
    QJsonObject entry{
        {QStringLiteral("bbox"),
         QJsonArray{rect.left(), rect.top(), rect.left() + rect.width(), rect.top() + rect.height()}},
        {QStringLiteral("center"), QJsonArray{rect.left() + rect.width() / 2, rect.top() + rect.height() / 2}},
        {QStringLiteral("score"), score},
        {QStringLiteral("source"), source},
        {QStringLiteral("text"), text},
        {QStringLiteral("control_type"), controlType},
    };
    if (!automationId.isEmpty()) entry.insert(QStringLiteral("automation_id"), automationId);
    if (enabled >= 0) entry.insert(QStringLiteral("enabled"), enabled != 0);
    if (source == QStringLiteral("opencv")) entry.insert(QStringLiteral("scale"), scale);
    return entry;
}

}  // namespace

const double kAmbiguityScoreGap = 0.03;

namespace {

// 两个候选是不是「同一个视觉目标」。
//
// UIA 经常把按钮和它内部的文本节点一起返回（同一个字的两个框），OpenCV 的 NMS
// 也可能留下几乎重叠的两个框。它们不是歧义，否则一个按钮永远点不成。
// 判据：中心重合，或者一个框有 ≥ 60% 的面积被另一个盖住。
bool sameVisualTarget(const TargetCandidate &a, const TargetCandidate &b) {
    if (a.center() == b.center()) return true;
    const QRect overlap = a.bbox.intersected(b.bbox);
    if (overlap.isEmpty()) return false;
    const qint64 overlapArea = qint64(overlap.width()) * overlap.height();
    const qint64 smallerArea = qMin(qint64(a.bbox.width()) * a.bbox.height(),
                                    qint64(b.bbox.width()) * b.bbox.height());
    return smallerArea > 0 && overlapArea * 10 >= smallerArea * 6;
}

}  // namespace

TargetPickOutcome pickTarget(const QVector<TargetCandidate> &candidates, const QString &pickRaw) {
    TargetPickOutcome outcome;
    const QString pick = pickRaw.trimmed().toLower();
    if (candidates.isEmpty()) {
        outcome.status = TargetPickStatus::NotFound;
        outcome.message = QStringLiteral("没有命中任何候选");
        return outcome;
    }

    // 得分最高者；同分时取返回顺序靠前的那个（UIA 阅读顺序更接近人的预期）。
    const auto bestIndex = [&candidates]() {
        int best = 0;
        for (int i = 1; i < candidates.size(); ++i) {
            if (candidates.at(i).score > candidates.at(best).score) best = i;
        }
        return best;
    };

    if (pick.isEmpty() || pick == QLatin1String("unique")) {
        const int top = bestIndex();
        // 只把「不在同一个视觉目标上」的候选当竞争对手：同框的父子节点 / NMS 残留
        // 不是歧义，否则一个按钮永远点不成。
        int competitor = -1;
        for (int i = 0; i < candidates.size(); ++i) {
            if (i == top || sameVisualTarget(candidates.at(i), candidates.at(top))) continue;
            if (competitor < 0 || candidates.at(i).score > candidates.at(competitor).score) competitor = i;
        }
        outcome.index = top;
        outcome.competitor = competitor;
        if (competitor >= 0 && candidates.at(top).score - candidates.at(competitor).score < kAmbiguityScoreGap) {
            outcome.status = TargetPickStatus::Ambiguous;
            outcome.message = QStringLiteral("命中 %1 个候选，第一与第二名得分差小于 %2，不点击")
                                  .arg(candidates.size())
                                  .arg(kAmbiguityScoreGap, 0, 'g', 2);
            return outcome;
        }
        outcome.status = TargetPickStatus::Picked;
        return outcome;
    }

    if (pick == QLatin1String("best")) {
        outcome.status = TargetPickStatus::Picked;
        outcome.index = bestIndex();
        return outcome;
    }

    if (pick == QLatin1String("first")) {
        outcome.status = TargetPickStatus::Picked;
        outcome.index = 0;
        return outcome;
    }

    if (pick.startsWith(QLatin1String("index:"))) {
        bool ok = false;
        const int number = pick.mid(6).trimmed().toInt(&ok);
        if (!ok || number < 1 || number > candidates.size()) {
            outcome.status = TargetPickStatus::InvalidPick;
            outcome.message = QStringLiteral("pick=index:%1 超出候选范围（共 %2 个，从 1 起）")
                                  .arg(pick.mid(6).trimmed(), QString::number(candidates.size()));
            return outcome;
        }
        outcome.status = TargetPickStatus::Picked;
        outcome.index = number - 1;
        return outcome;
    }

    outcome.status = TargetPickStatus::InvalidPick;
    outcome.message = QStringLiteral("pick 只能是 unique / best / first / index:N，收到 %1").arg(pickRaw);
    return outcome;
}

VisionService::VisionService(QObject *parent) : QObject(parent), layoutVersion_(currentLayoutVersion()) {}

VisionService::DeviceLock::DeviceLock(VisionService &service, const std::atomic_bool *cancelled, QString *code,
                                      QString *message)
    : service_(&service) {
    QString error;
    if (service_->deviceGate_.enter(cancelled, &error)) {
        held_ = true;
        return;
    }
    // 排队期间被取消：与抓屏取消的语义保持一致（CANCELLED，而不是通用失败）。
    if (code) *code = QStringLiteral("CANCELLED");
    if (message) *message = error;
    service_ = nullptr;
}

VisionService::DeviceLock::~DeviceLock() {
    release();
}

void VisionService::DeviceLock::release() {
    if (held_ && service_ != nullptr) {
        service_->deviceGate_.leave();
        held_ = false;
    }
}

QString VisionService::screenshotsDirectory() {
    // 跟配置同一个根：程序目录 data\screenshots（绿色版），不可写时才回退用户目录。
    return programDataPath(QStringLiteral("screenshots"));
}

bool VisionService::captureWindow(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                                  QJsonObject *data, QString *code, QString *message) {
    DeviceLock lock(*this, cancelled, code, message);
    if (!lock.held()) return false;
    if (!limiter_.acquire(session, cancelled, message)) {
        if (code) *code = QStringLiteral("CANCELLED");
        return false;
    }
    LimiterGuard guard{&limiter_, session};
    QImage image;
    if (!controls_.capture(session, args, cancelled, data, &image, code, message)) return false;
    SnapshotRef file;
    file.id = data->value("snapshot_id").toString();
    file.takenAtMs = QDateTime::currentMSecsSinceEpoch();
    file.filePath = QDir(screenshotsDirectory()).filePath(QStringLiteral("window-%1.png").arg(file.id));
    QString error;
    if (!saveImage(image, file.filePath, "png", 100, &error)) {
        QFile::remove(file.filePath);
        controls_.forgetSession(session);
        return failWith(code, message, "SCREENSHOT_SAVE_FAILED", error);
    }
    if (!windowFiles_.remember(session, file) || (cancelled && cancelled->load())) {
        windowFiles_.forgetFile(session, file.filePath);
        QFile::remove(file.filePath);
        controls_.forgetSession(session);
        return failWith(code, message, "CANCELLED", QStringLiteral("窗口截图已取消"));
    }
    // The local path stays inside the transport layer and is stripped from the MCP result.
    data->insert("path", file.filePath);
    pruneOrphanScreenshots(screenshotsDirectory(), 5 * 60 * 1000, store_.trackedFiles() + windowFiles_.trackedFiles(),
                           QDateTime::currentMSecsSinceEpoch());
    return true;
}

bool VisionService::capture(const QString &sessionId, const CaptureOptions &options,
                            const std::atomic_bool *cancelled, CaptureOutcome *outcome, QString *code,
                            QString *message) {
    if (sessionId.isEmpty()) {
        if (code) *code = QStringLiteral("INVALID_ARGUMENT");
        if (message) *message = QStringLiteral("会话 ID 为空");
        return false;
    }
    // 设备级门在最外层：两个会话同时抓屏时必须排队，不能一起抢 CPU 与 GDI。
    DeviceLock deviceLock(*this, cancelled, code, message);
    if (!deviceLock.held()) return false;
    return captureLocked(sessionId, options, cancelled, outcome, code, message);
}

bool VisionService::captureLocked(const QString &sessionId, const CaptureOptions &options,
                                  const std::atomic_bool *cancelled, CaptureOutcome *outcome, QString *code,
                                  QString *message) {
    if (sessionId.isEmpty()) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("会话 ID 为空"));

    if (!limiter_.acquire(sessionId, cancelled, message)) {
        if (code) *code = QStringLiteral("CANCELLED");
        return false;
    }
    LimiterGuard guard{&limiter_, sessionId};

    // 布局变了就让所有旧 id 失效：不能拿"上一块屏幕"的坐标去点新画面。
    const QString layout = currentLayoutVersion();
    const bool layoutChanged = layout != layoutVersion_;
    if (layoutChanged) {
        if (!layoutVersion_.isEmpty()) controls_.forgetAll();
        store_.forgetAll();
        layoutVersion_ = layout;
    }

    if (cancelled != nullptr && cancelled->load())
        return failWith(code, message, QStringLiteral("CANCELLED"), QStringLiteral("操作已被取消"));

    ScreenCapture shot;
    QString error;
    QImage image;
    // region 局部抓屏：直接把目标物理矩形交给 GDI，只 BitBlt 这一块。
    // 不再抓整屏再 QImage::copy，固定开销从"整屏拷贝 + 裁剪"降为"只拷区域"。
    if (options.geometry == CaptureOptions::Geometry::ReuseFrame && layoutChanged)
        return failWith(code, message, "STALE_SCREENSHOT", QStringLiteral("桌面布局已改变，请重新截图"));
    SnapshotRef prior;
    if (options.geometry == CaptureOptions::Geometry::ReuseFrame && store_.latest(sessionId, &prior)) {
        // 重新抓取相同范围的当前像素，不能把裁剪图的宽度当成全桌面的 max_width。
        const auto &g = prior.geometry;
        if (!captureDesktopRect(QRect(g.left, g.top, g.screenWidth, g.screenHeight), &shot, &error))
            return failWith(code, message, "SCREENSHOT_FAILED", error);
        image = shot.image.scaled(g.width, g.height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (image.isNull()) return failWith(code, message, "SCREENSHOT_FAILED", QStringLiteral("缩放后图像为空"));
        shot.geometry = g;
    } else if (options.hasRegion) {
        if (options.region.width() <= 0 || options.region.height() <= 0)
            return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 必须有正面积"));
        SnapshotRef base;
        if (!store_.latest(sessionId, &base))
            return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                        QStringLiteral("该会话还没有截图；region 坐标必须以最近一次截图为基准"));
        if (base.geometry.width <= 0 || base.geometry.height <= 0)
            return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("快照缺少有效的输出尺寸"));
        const QRect bounds(0, 0, base.geometry.width, base.geometry.height);
        const QRect area = options.region.intersected(bounds);
        if (area.width() <= 0 || area.height() <= 0 || area != options.region)
            return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                        QStringLiteral("region 必须完整落在最近一张截图内（%1x%2）")
                            .arg(base.geometry.width)
                            .arg(base.geometry.height));
        const QRect physicalRect = screenshotRectToScreen(base.geometry, options.region);
        if (physicalRect.width() <= 0 || physicalRect.height() <= 0)
            return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 换算后的物理区域为空"));
        if (!captureDesktopRect(physicalRect, &shot, &error))
            return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), error);
        image = options.modelCapture
                    ? scaleToLongestEdge(shot.image, qBound(1, options.maxWidth, kMaxOutputWidth))
                    : scaleByFactor(shot.image, qBound(0.1, options.scale, 4.0));
        if (image.isNull()) return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("缩放后图像为空"));
        // 几何仍是 region 的物理矩形 + 输出尺寸：click / window_at 换算不变。
        shot.geometry.left = physicalRect.left();
        shot.geometry.top = physicalRect.top();
        shot.geometry.screenWidth = physicalRect.width();
        shot.geometry.screenHeight = physicalRect.height();
        shot.geometry.width = image.width();
        shot.geometry.height = image.height();
    } else {
        if (!captureDesktop(&shot, &error)) return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), error);
        int maxWidth = qBound(0, options.maxWidth, kMaxOutputWidth);
        if (options.geometry == CaptureOptions::Geometry::InheritWidth && store_.latest(sessionId, &prior))
            maxWidth = qMin(prior.geometry.width, kMaxOutputWidth);
        image = options.modelCapture ? scaleToLongestEdge(shot.image, maxWidth)
                                     : scaleToWidth(shot.image, maxWidth);
        if (image.isNull()) return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("缩放后图像为空"));
        shot.geometry.width = image.width();
        shot.geometry.height = image.height();
    }

    if (options.marks) {
        QJsonObject marks;
        const QRect physicalFrame(shot.geometry.left, shot.geometry.top,
                                  shot.geometry.screenWidth, shot.geometry.screenHeight);
        if (!controls_.markDesktop(&image, physicalFrame, cancelled, &marks, code, message))
            return false;
        // P1.3: UIA 树稀疏时（如自绘窗口/游戏/部分 Qt 控件），对同一帧运行 OCR 并统一追加 #N 编号。
        int uiaCount = marks.value(QStringLiteral("marked_count")).toInt();
        if (uiaCount < 3 && !cancelledNow(cancelled)) {
            OcrOutcome ocr;
            QString ocrCode, ocrMsg;
            if (recognizeText(image, QString(), cancelled, &ocr, &ocrCode, &ocrMsg) && !ocr.lines.isEmpty()) {
                QJsonArray list = marks.value(QStringLiteral("marks_list")).toArray();
                int nextNum = list.size() + 1;
                for (const auto &entryVal : list) {
                    const int m = entryVal.toObject().value(QStringLiteral("mark")).toInt();
                    if (m >= nextNum) nextNum = m + 1;
                }
                int bytes = 2;
                for (const auto &v : list)
                    bytes += QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact).size() + 1;
                int ocrAdded = 0;
                constexpr int maxMarksBytes = 20 * 1024;
                for (const auto &line : ocr.lines) {
                    QString text = line.text.simplified();
                    if (text.isEmpty()) continue;
                    QRect box;
                    for (const auto &w : line.words) box = box.isNull() ? w.rect : box.united(w.rect);
                    if (box.isEmpty()) continue;
                    if (text.size() > 50) text = text.left(50);
                    QJsonObject item{
                        {QStringLiteral("mark"), nextNum},
                        {QStringLiteral("element"), QStringLiteral("#%1").arg(nextNum)},
                        {QStringLiteral("role"), QStringLiteral("ocr_text")},
                        {QStringLiteral("name"), text},
                        {QStringLiteral("center"), QJsonArray{box.center().x(), box.center().y()}},
                        {QStringLiteral("actions"), QJsonArray{QStringLiteral("click")}},
                        {QStringLiteral("source"), QStringLiteral("ocr")},
                    };
                    const int itemBytes = QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
                    if (bytes + itemBytes > maxMarksBytes) break;
                    list.append(item);
                    bytes += itemBytes;
                    ++nextNum;
                    ++ocrAdded;
                }
                if (ocrAdded > 0) {
                    marks.insert(QStringLiteral("marks_list"), list);
                    marks.insert(QStringLiteral("marked_count"), uiaCount + ocrAdded);
                    marks.insert(QStringLiteral("mark_source"),
                                 uiaCount > 0 ? QStringLiteral("uia+ocr") : QStringLiteral("ocr"));
                }
            }
        }
        if (outcome) outcome->marks = marks;
    }

    const QString id = SnapshotStore::newId();
    SnapshotRef ref;
    ref.id = id;
    ref.geometry = shot.geometry;
    ref.layoutVersion = layout;
    ref.takenAtMs = QDateTime::currentMSecsSinceEpoch();

    if (options.saveToDisk) {
        const QString format = normalizedFormat(options.format);
        const QString fileName = QStringLiteral("%1-%2-%3.%4")
                                     .arg(sessionId.left(8))
                                     .arg(ref.takenAtMs)
                                     .arg(id)
                                     .arg(format);
        const QString path = QDir(screenshotsDirectory()).filePath(fileName);
        if (!saveImage(image, path, format, options.jpegQuality, &error))
            return failWith(code, message, QStringLiteral("SCREENSHOT_SAVE_FAILED"), error);
        ref.filePath = path;
    }

    // 像素只留最近一张（约 16 MB 预算），save_template 靠它裁剪；旧快照的图会被放掉。
    ref.image = image;
    if (!store_.remember(sessionId, ref))
        return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("无法登记快照"));

    // 崩溃/断电会留下不在任何快照里的文件：每次抓屏顺手清掉 5 分钟前的残留。
    pruneOrphanScreenshots(screenshotsDirectory(), 5 * 60 * 1000, store_.trackedFiles() + windowFiles_.trackedFiles(),
                           QDateTime::currentMSecsSinceEpoch());

    if (outcome && options.keepImage) outcome->image = image;
    if (outcome) {
        outcome->screenshotId = ref.id;
        outcome->filePath = ref.filePath;
        outcome->sizeBytes = ref.filePath.isEmpty() ? 0 : QFileInfo(ref.filePath).size();
        outcome->geometry = ref.geometry;
        outcome->layoutVersion = ref.layoutVersion;
    }
    return true;
}

bool VisionService::waitForChange(const QString &sessionId, const QRect &region, int timeoutSeconds,
                                  const std::atomic_bool *cancelled, QJsonObject *data,
                                  QString *code, QString *message) {
    if (data == nullptr || sessionId.isEmpty() || region.isEmpty() ||
        timeoutSeconds < 1 || timeoutSeconds > 25)
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("等待区域或时限无效"));
    CaptureOutcome before;
    if (!captureForWait(*this, sessionId, region, false, cancelled, &before, code, message))
        return false;
    QElapsedTimer timer;
    timer.start();
    QDeadlineTimer deadline(timeoutSeconds * 1000);
    int frames = 1;
    double diffRatio = 0.0, changedRatio = 0.0;
    while (!deadline.hasExpired()) {
        if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("等待已取消"));
        QThread::msleep(kWaitPollMs);
        CaptureOutcome after;
        if (!captureForWait(*this, sessionId, region, true, cancelled, &after, code, message))
            return false;
        ++frames;
        const auto metrics = yiuk::input::compareImages(before.image, after.image);
        diffRatio = metrics.diffRatio;
        changedRatio = metrics.changedRatio;
        const bool changed = metrics.changedRatio >= yiuk::input::kChangedPixelRatioThreshold ||
                             metrics.diffRatio >= yiuk::input::kChangedMeanThreshold;
        if (changed) {
            *data = {
                {"changed", true}, {"timed_out", false}, {"elapsed_ms", int(timer.elapsed())},
                {"frames", frames}, {"diff_ratio", metrics.diffRatio},
                {"changed_ratio", metrics.changedRatio}, {"screenshot_id", after.screenshotId},
                {"region", waitRegion(region)}, {"timeout_seconds", timeoutSeconds},
            };
            return true;
        }
        before = after;
    }
    *data = {
        {"changed", false}, {"timed_out", true}, {"elapsed_ms", int(timer.elapsed())},
        {"frames", frames}, {"diff_ratio", diffRatio}, {"changed_ratio", changedRatio},
        {"screenshot_id", before.screenshotId}, {"region", waitRegion(region)},
        {"timeout_seconds", timeoutSeconds},
    };
    return true;
}

bool VisionService::waitUntilStable(const QString &sessionId, const QRect &region, int timeoutSeconds,
                                    const std::atomic_bool *cancelled, QJsonObject *data,
                                    QString *code, QString *message) {
    if (data == nullptr || sessionId.isEmpty() || region.isEmpty() ||
        timeoutSeconds < 1 || timeoutSeconds > 25)
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("等待区域或时限无效"));
    CaptureOutcome before;
    if (!captureForWait(*this, sessionId, region, false, cancelled, &before, code, message))
        return false;
    QElapsedTimer timer;
    timer.start();
    QDeadlineTimer deadline(timeoutSeconds * 1000);
    int frames = 1, stableFrames = 0;
    double diffRatio = 0.0, changedRatio = 0.0;
    while (!deadline.hasExpired()) {
        if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("等待已取消"));
        QThread::msleep(kWaitPollMs);
        CaptureOutcome after;
        if (!captureForWait(*this, sessionId, region, true, cancelled, &after, code, message))
            return false;
        ++frames;
        const auto metrics = yiuk::input::compareImages(before.image, after.image);
        diffRatio = metrics.diffRatio;
        changedRatio = metrics.changedRatio;
        if (metrics.diffRatio <= kStableMeanThreshold &&
            metrics.changedRatio <= kStablePixelThreshold) {
            ++stableFrames;
        } else {
            stableFrames = 0;
        }
        if (stableFrames >= kStableFrameCount) {
            *data = {
                {"stable", true}, {"timed_out", false}, {"elapsed_ms", int(timer.elapsed())},
                {"frames", frames}, {"stable_frames", stableFrames}, {"diff_ratio", diffRatio},
                {"changed_ratio", changedRatio}, {"screenshot_id", after.screenshotId},
                {"region", waitRegion(region)}, {"timeout_seconds", timeoutSeconds},
            };
            return true;
        }
        before = after;
    }
    *data = {
        {"stable", false}, {"timed_out", true}, {"elapsed_ms", int(timer.elapsed())},
        {"frames", frames}, {"stable_frames", stableFrames}, {"diff_ratio", diffRatio},
        {"changed_ratio", changedRatio}, {"screenshot_id", before.screenshotId},
        {"region", waitRegion(region)}, {"timeout_seconds", timeoutSeconds},
    };
    return true;
}

bool VisionService::readColor(const QString &sessionId, int x, int y, const QString &screenshotId,
                              const std::atomic_bool *cancelled, QJsonObject *data,
                              QString *code, QString *message) {
    if (data == nullptr || sessionId.isEmpty() || x < 0 || y < 0)
        return failWith(code, message, "INVALID_ARGUMENT", "颜色坐标无效");
    if (!validateScreenshotId(sessionId, screenshotId, code, message)) return false;
    CaptureOutcome shot;
    if (!captureForWait(*this, sessionId, QRect(), true, cancelled, &shot, code, message))
        return false;
    if (x >= shot.image.width() || y >= shot.image.height())
        return failWith(code, message, "INVALID_ARGUMENT", "颜色坐标超出最近截图");
    const QColor color = shot.image.pixelColor(x, y);
    *data = {
        {"x", x}, {"y", y}, {"r", color.red()}, {"g", color.green()}, {"b", color.blue()},
        {"a", color.alpha()}, {"hex", color.name(QColor::HexArgb)},
        {"screenshot_id", shot.screenshotId}, {"coordinate_space", "screenshot"},
    };
    return true;
}

bool VisionService::readProgress(const QString &sessionId, const QRect &region, const QString &orientation,
                                 const std::atomic_bool *cancelled, QJsonObject *data,
                                 QString *code, QString *message) {
    if (data == nullptr || sessionId.isEmpty() || region.isEmpty())
        return failWith(code, message, "INVALID_ARGUMENT", "进度区域无效");
    const QString mode = orientation.isEmpty() ? "auto" : orientation.toLower();
    if (mode != "auto" && mode != "horizontal" && mode != "vertical")
        return failWith(code, message, "INVALID_ARGUMENT", "orientation 必须是 auto/horizontal/vertical");
    CaptureOutcome shot;
    if (!captureForWait(*this, sessionId, region, false, cancelled, &shot, code, message))
        return false;
    const ProgressMetrics metrics = measureProgress(shot.image, mode);
    *data = {
        {"progress", qRound(metrics.progress * 100.0)},
        {"confidence", metrics.confidence},
        {"orientation", metrics.orientation},
        {"filled_pixels", metrics.filledPixels},
        {"total_pixels", metrics.totalPixels},
        {"screenshot_id", shot.screenshotId},
        {"region", waitRegion(region)},
        {"coordinate_space", "screenshot"},
    };
    return true;
}

bool VisionService::validateScreenshotId(const QString &sessionId, const QString &id, QString *code,
                                         QString *message) const {
    // 推送帧只有几何、没有像素：像素类工具应明确要求重新 screenshot，而不是报“不是本会话的截图”。
    if (!id.isEmpty() && pushGeometries_.contains(sessionId, id)) {
        ScreenGeometry geometry;
        if (pushGeometries_.find(sessionId, id, currentLayoutVersion(), &geometry))
            return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                        QStringLiteral("推送帧不包含像素；请调用 screenshot 重新抓屏后再读像素或保存模板"));
        return failWith(code, message, QStringLiteral("STALE_SCREENSHOT"),
                    QStringLiteral("screenshot_id 已过期（桌面布局已变化），请重新截图后再操作"));
    }
    SnapshotRef latest;
    if (!store_.latest(sessionId, &latest))
        return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                    QStringLiteral("该会话还没有截图；坐标必须以最近一次截图为基准"));
    if (id.isEmpty()) return true;
    if (id == latest.id) return true;

    SnapshotRef ref;
    switch (store_.validate(sessionId, id, &ref)) {
        case SnapshotStore::Validation::Ok:
            return true;
        case SnapshotStore::Validation::Stale:
            return failWith(code, message, QStringLiteral("STALE_SCREENSHOT"),
                        QStringLiteral("screenshot_id 已过期（有更新的截图或桌面布局变化），请重新截图后再操作"));
        case SnapshotStore::Validation::Unknown:
            break;
    }
    return failWith(code, message, QStringLiteral("STALE_SCREENSHOT"),
                QStringLiteral("screenshot_id 不是本会话的截图，请重新截图后再操作"));
}

bool VisionService::latestScreenshot(const QString &sessionId, SnapshotRef *out) const {
    return store_.latest(sessionId, out);
}

namespace {

CaptureOptions locateCapture(bool hasRegion) {
    CaptureOptions options;
    options.saveToDisk = false;
    options.keepImage = true;
    options.geometry = hasRegion ? CaptureOptions::Geometry::ReuseFrame : CaptureOptions::Geometry::InheritWidth;
    return options;
}

// 可取消的等待：点击后的 settle 期间取消也要立刻生效。
bool waitCancellable(int milliseconds, const std::atomic_bool *cancelled) {
    int remaining = milliseconds;
    while (remaining > 0) {
        if (cancelled != nullptr && cancelled->load()) return false;
        const int slice = qMin(remaining, 10);
        QThread::msleep(static_cast<unsigned long>(slice));
        remaining -= slice;
    }
    return cancelled == nullptr || !cancelled->load();
}

}  // namespace

bool VisionService::clickWithOptions(const QString &sessionId, const QString &screenshotId, int x, int y,
                                     const QString &button, bool doubleClick, bool detectChange, int settleMs,
                                     const std::atomic_bool *cancelled, QJsonObject *data, QString *code,
                                     QString *message) {
    if (data == nullptr) {
        if (code) *code = QStringLiteral("INVALID_ARGUMENT");
        if (message) *message = QStringLiteral("data 为空");
        return false;
    }
    DeviceLock lock(*this, cancelled, code, message);
    if (!lock.held()) return false;
    return clickPointLocked(sessionId, screenshotId, x, y, button, doubleClick, detectChange, settleMs, cancelled,
                            data, code, message);
}

bool VisionService::clickPointLocked(const QString &sessionId, const QString &screenshotId, int x, int y,
                                     const QString &button, bool doubleClick, bool detectChange, int settleMs,
                                     const std::atomic_bool *cancelled, QJsonObject *data, QString *code,
                                     QString *message) {
    if (data == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("data 为空"));

    int screenX = 0;
    int screenY = 0;
    if (!toScreenPoint(sessionId, screenshotId, x, y, &screenX, &screenY, code, message)) return false;

    // 前台标题必须在点击之前取：点击本身可能切换前台窗口。
    const QString foreground = yiuk::input::foregroundTitle();
    QVector<uchar> before;
    if (detectChange && !yiuk::input::sampleRegion(screenX, screenY, &before, message))
        return failWith(code, message, QStringLiteral("INPUT_FAILED"), *message);

    QString error;
    if (!yiuk::input::click(screenX, screenY, button, doubleClick ? 2 : 1, cancelled, &error)) {
        const bool cancelledByCaller = cancelled != nullptr && cancelled->load();
        return failWith(code, message, cancelledByCaller ? QStringLiteral("CANCELLED") : QStringLiteral("INPUT_FAILED"), error);
    }

    QJsonObject payload{
        {QStringLiteral("x"), x},
        {QStringLiteral("y"), y},
        {QStringLiteral("screen_x"), screenX},
        {QStringLiteral("screen_y"), screenY},
        {QStringLiteral("button"), button},
        {QStringLiteral("double"), doubleClick},
        {QStringLiteral("foreground_title"), foreground},
    };
    if (detectChange) {
        if (!waitCancellable(settleMs, cancelled))
            return failWith(code, message, QStringLiteral("CANCELLED"), QStringLiteral("操作已被取消"));
        QVector<uchar> after;
        if (!yiuk::input::sampleRegion(screenX, screenY, &after, message))
            return failWith(code, message, QStringLiteral("INPUT_FAILED"), *message);
        const yiuk::input::ChangeMetrics metrics = yiuk::input::compareSamples(before, after);
        payload.insert(QStringLiteral("diff_ratio"), metrics.diffRatio);
        payload.insert(QStringLiteral("changed_ratio"), metrics.changedRatio);
    }
    *data = payload;
    return true;
}

namespace {

QJsonArray candidatesToJson(const QVector<TargetCandidate> &candidates) {
    QJsonArray array;
    for (const TargetCandidate &candidate : candidates) {
        const bool uia = candidate.source == QLatin1String("uia");
        array.append(matchJson(candidate.bbox, candidate.score, candidate.source, candidate.text,
                               candidate.controlType, uia ? candidate.automationId : QString(),
                               uia ? (candidate.enabled ? 1 : 0) : -1));
    }
    return array;
}

}  // namespace

bool VisionService::clickTarget(const QString &sessionId, const ClickTargetOptions &options,
                                const std::atomic_bool *cancelled, QJsonObject *data, QString *code,
                                QString *message) {
    if (data == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("data 为空"));
    if (sessionId.isEmpty()) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("会话 ID 为空"));
    if (!options.useImage && options.text.text.trimmed().isEmpty())
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("text 不能为空"));
    QImage needle = options.needle;
    if (options.useImage && needle.isNull()) {
        if (options.templateId.isEmpty())
            return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("模板图像为空"));
        // 引用已保存的模板：像素读在门外面，文件 IO 不该占着设备门。
        if (!loadTemplate(options.templateId, &needle, code, message)) return false;
    }

    // pick 先校验：参数写错不应该先付一次抓屏的代价。
    const QString pick = options.pick.trimmed().isEmpty() ? QStringLiteral("unique") : options.pick.trimmed();
    const QString pickLower = pick.toLower();
    if (pickLower.startsWith(QLatin1String("index:"))) {
        bool ok = false;
        const int number = pickLower.mid(6).trimmed().toInt(&ok);
        if (!ok || number < 1)
            return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("pick 的 index:N 需要 N >= 1"));
    } else if (pickLower != QLatin1String("unique") && pickLower != QLatin1String("best") &&
               pickLower != QLatin1String("first")) {
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("pick 只能是 unique / best / first / index:N"));
    }

    // 等待的时候一轮一轮重新取门：不能为了等一个按钮把整台设备锁住 20 秒。
    const qint64 startedAtMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 deadlineMs =
        options.waitUntilFound ? startedAtMs + qMax<qint64>(0, options.waitTimeoutMs) : startedAtMs;
    int attempts = 0;

    for (;;) {
    ++attempts;

    // 本轮全程持门：抓屏 -> 定位 -> 点击之间不能让别的会话插进来改画面或抢鼠标。
    DeviceLock lock(*this, cancelled, code, message);
    if (!lock.held()) return false;

    // 1. 抓一帧作为坐标基准。不落盘。若会话已有最近一张快照，沿用它的输出宽度，
    // 让定位/点击坐标与用户看到的那张图同比例；没有快照时保持物理全宽。
    const auto &region = options.useImage ? options.image.region : options.text.region;
    const CaptureOptions captureOptions = locateCapture(!region.isNull());
    CaptureOutcome shot;
    if (!captureLocked(sessionId, captureOptions, cancelled, &shot, code, message)) return false;

    // 2. 定位。unique 至少要两个候选才判断得了歧义，所以把 limit 抬到 2。
    int limit = options.useImage ? options.image.limit : options.text.limit;
    if (pickLower == QLatin1String("unique")) limit = qMax(2, limit);
    limit = qBound(1, limit, 20);

    QVector<TargetCandidate> candidates;
    const QString wantedSource = options.useImage ? QString() : options.text.source.trimmed().toLower();
    if (!options.useImage && wantedSource != QLatin1String("auto") && wantedSource != QLatin1String("uia") &&
        wantedSource != QLatin1String("ocr"))
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("source 只能是 auto / uia / ocr"));
    QString source = options.useImage ? QStringLiteral("opencv") : QStringLiteral("uia");
    // OCR 是否真的跑过：决定 source 报 uia 还是 ocr。
    // 以前只有"OCR 有候选"时才把 source 改成 ocr，于是 wanted=ocr 但没命中时会谎报 uia，
    // 让调用方以为参数没生效（实测 todo 42）。
    bool ocrAttempted = false;
    QStringList ocrSamples;  // 没命中时回给 hint 的现场：OCR 在那片区域实际读到的文字
    bool truncated = false;
    int visitedNodes = 0;
    int locateMs = 0;
    QString ocrLanguage;
    QString ocrNote;
    // 注意：click_target **不用** ROI 缓存。unique/best 必须验证全域有没有竞争候选，
    // 只看旧位置会漏掉歧义、点错目标——慢一点没关系，点错不行。
    TextQuery uiaQuery;
    TemplateStats stats;  // 图像分支的现场（零命中也要带回去给 hint 用）
    if (options.useImage) {
        TemplateOptions imageOptions = options.image;
        imageOptions.limit = limit;
        QVector<TemplateHit> hits;
        if (!matchTemplateImage(shot.image, needle, imageOptions, &hits, &stats, code, message)) return false;
        for (const TemplateHit &hit : hits) {
            TargetCandidate candidate;
            candidate.bbox = hit.rect;
            candidate.score = hit.score;
            candidate.source = source;
            candidates.append(candidate);
        }
    } else {
        TextQuery query = options.text;
        query.limit = limit;
        if (!physicalQuery(query, shot.geometry, &uiaQuery, code, message)) return false;

        // UIA 优先（能拿到控件类型，也最准）；auto 模式下它失败或没命中都不算致命。
        if (wantedSource != QLatin1String("ocr")) {
            TextSearchOutcome outcome;
            if (!findText(uiaQuery, &outcome, code, message)) {
                if (wantedSource == QLatin1String("uia")) return false;
                ocrNote = *message;  // 记下 UIA 为什么没给结果
            } else {
                truncated = outcome.truncated;
                visitedNodes = outcome.visitedNodes;
                locateMs = outcome.elapsedMs;
                for (const TextMatch &hit : outcome.matches) {
                    QRect rect;
                    SnapshotRef ignored;
                    // UIA 给的是物理屏幕坐标，必须换算到刚抓这一帧的坐标系。
                    if (!screenRectToScreenshot(sessionId, hit.rect, &rect, &ignored, code, message)) continue;
                    TargetCandidate candidate;
                    candidate.bbox = rect;
                    candidate.physicalBounds = hit.rect;
                    candidate.score = hit.score;
                    candidate.text = hit.name;
                    candidate.source = hit.source;
                    candidate.controlType = hit.controlType;
                    candidate.automationId = hit.automationId;
                    candidate.enabled = hit.enabled;
                    candidate.invokable = hit.invokable;
                    candidates.append(candidate);
                }
            }
        }

        // OCR 兜底：UIA 没有候选（或调用方直接要 ocr）时，在**同一帧**上识别。
        // 同一帧很关键：定位与点击共用这一帧，OCR 的框不需要再换一次坐标基准。
        if (candidates.isEmpty() && wantedSource != QLatin1String("uia")) {
            ocrAttempted = true;
            OcrOutcome ocr;
            QString ocrCode;
            QString ocrMessage;
            if (!recognizeRegion(shot, query, cancelled, &ocr, &ocrCode, &ocrMessage)) {
                if (ocrCode == QLatin1String("CANCELLED")) return failWith(code, message, ocrCode, ocrMessage);
                if (wantedSource == QLatin1String("ocr"))
                    return failWith(code, message, ocrCode, ocrMessage);
                ocrNote = ocrMessage;
            } else {
                ocrLanguage = ocr.language;
                locateMs += ocr.elapsedMs;
                // OCR 没有控件类型：「搜索按钮」/「Search button」这类口语查询用解析后的名字
                // 兜底（否则 UIA 没命中时，OCR 也找不到只写着「搜索」的按钮）。
                TextQuery ocrQuery = query;
                ocrQuery.text = parseTextQuery(query.text, query.controlType).needle;
                QVector<TextMatch> ocrHits;
                matchOcrText(ocr, ocrQuery, query.region, &ocrHits);
                for (const TextMatch &hit : ocrHits) {
                    TargetCandidate candidate;
                    candidate.bbox = hit.rect;
                    candidate.score = hit.score;
                    candidate.text = hit.name;
                    candidate.source = QStringLiteral("ocr");
                    candidates.append(candidate);
                }
                if (candidates.isEmpty()) {
                    for (const OcrLine &line : ocr.lines) {
                        const QString text = line.text.trimmed();
                        if (!text.isEmpty() && !ocrSamples.contains(text)) ocrSamples.append(text);
                    }
                }
            }
        }

        // source 报"实际用/实际尝试的那一个"：只要 OCR 真的跑过且没被 uia 锁死，就报 ocr。
        // auto 模式下 UIA 有候选时不会进 OCR 分支，仍然报 uia。
        if (wantedSource == QLatin1String("ocr") ||
            (wantedSource != QLatin1String("uia") && ocrAttempted))
            source = QStringLiteral("ocr");
        else
            source = QStringLiteral("uia");
    }

    // 3. 选择。未命中 / 歧义都在这里收口，保证不发任何 down 事件。
    QJsonObject detail = capturedPayload(shot.geometry, shot.screenshotId, shot.layoutVersion);
    detail.insert(QStringLiteral("matches"), candidatesToJson(candidates));
    detail.insert(QStringLiteral("candidate_count"), candidates.size());
    detail.insert(QStringLiteral("source"), source);
    // 与 find_on_screen 对齐：请求的 source 与实际使用的 source 都要能被调用方核对。
    detail.insert(QStringLiteral("requested_source"),
                  options.useImage ? QStringLiteral("opencv")
                                   : (wantedSource.isEmpty() ? QStringLiteral("auto") : wantedSource));
    // 失败现场也要带前台标题：否则调用方看到 NOT_FOUND 时不知道"当时前台是谁"。
    detail.insert(QStringLiteral("foreground_title"), yiuk::input::foregroundTitle());
    if (!options.useImage && candidates.isEmpty()) {
        // NOT_FOUND 也要给现场：区域里真实存在的可访问名 / OCR 读到的文字。
        // 典型现场：调用方拿占位符当 text，而真实可访问名不一样（todo 43）。
        const QStringList nearby = nearbyAccessibleNames(uiaQuery.region, 5);
        if (!nearby.isEmpty())
            detail.insert(QStringLiteral("nearby_names"), QJsonArray::fromStringList(nearby));
        if (!ocrSamples.isEmpty()) {
            QStringList capped = ocrSamples.mid(0, 5);
            detail.insert(QStringLiteral("nearby_text"), QJsonArray::fromStringList(capped));
        }
    }
    detail.insert(QStringLiteral("pick"), pick);
    detail.insert(QStringLiteral("truncated"), truncated);
    detail.insert(QStringLiteral("visited_nodes"), visitedNodes);
    detail.insert(QStringLiteral("locate_ms"), locateMs);
    if (options.useImage) {
        detail.insert(QStringLiteral("threshold"), options.image.threshold);
        detail.insert(QStringLiteral("max_score"), stats.bestScore);
        detail.insert(QStringLiteral("uniform_area"), stats.uniformArea);
        detail.insert(QStringLiteral("area_stddev"), stats.areaStdDev);
    }
    if (!ocrLanguage.isEmpty()) detail.insert(QStringLiteral("ocr_language"), ocrLanguage);
    if (!ocrNote.isEmpty()) detail.insert(QStringLiteral("ocr_note"), ocrNote);

    const TargetPickOutcome choice = pickTarget(candidates, pick);
    if (choice.status != TargetPickStatus::Picked) {
        // 失败也把现场带回去：Agent 要靠候选、得分、阈值决定下一步怎么改参数。
        if (choice.index >= 0 && choice.index < candidates.size())
            detail.insert(QStringLiteral("top_score"), candidates.at(choice.index).score);
        if (choice.competitor >= 0 && choice.competitor < candidates.size())
            detail.insert(QStringLiteral("competitor_score"), candidates.at(choice.competitor).score);
        *data = detail;
        switch (choice.status) {
            case TargetPickStatus::NotFound: {
                // 等目标出现：没到截止时间就放门、等一轮再试；到了就带着现场报 NOT_FOUND。
                const bool expired = QDateTime::currentMSecsSinceEpoch() >= deadlineMs;
                if (options.waitUntilFound && !expired) {
                    lock.release();  // 轮间不霸占设备：另一个会话要截屏/点鼠标得能进来
                    if (!waitCancellable(500, cancelled))
                        return failWith(code, message, QStringLiteral("CANCELLED"), QStringLiteral("操作已被取消"));
                    continue;
                }
                detail.insert(QStringLiteral("timed_out"), options.waitUntilFound && expired);
                detail.insert(QStringLiteral("attempts"), attempts);
                detail.insert(QStringLiteral("waited_ms"),
                              QDateTime::currentMSecsSinceEpoch() - startedAtMs);
                *data = detail;
                const QString why = options.waitUntilFound && expired
                                        ? QStringLiteral("等待 %1 ms 仍未命中任何候选（共 %2 轮）")
                                              .arg(options.waitTimeoutMs)
                                              .arg(attempts)
                                        : choice.message;
                return failWith(code, message, QStringLiteral("NOT_FOUND"), why);
            }
            case TargetPickStatus::Ambiguous:
                return failWith(code, message, QStringLiteral("AMBIGUOUS_TARGET"), choice.message);
            default:
                return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), choice.message);
        }
    }

    // 4. 执行动作：UIA 元素优先 InvokePattern.Invoke()（不移动鼠标、不发送 SendInput），
    //    未投递且不支持模式 / 非左键单击仍可走坐标；目标已变化或投递不确定不补点。
    const TargetCandidate &chosen = candidates.at(choice.index);
    const QPoint point = chosen.center();
    const int settleMs = options.detectChange ? (options.settleMs > 0 ? options.settleMs : 250) : 0;
    const QString button = options.button.isEmpty() ? QStringLiteral("left") : options.button;
    QJsonObject clicked;
    bool invoked = false;
    if (!options.useImage && chosen.source == QLatin1String("uia") && chosen.invokable &&
        button == QLatin1String("left") && !options.doubleClick) {
        QString foregroundError;
        if (!yiuk::input::foregroundAllowsInput(&foregroundError))
            return failWith(code, message, "FOREGROUND_MISMATCH", foregroundError);
        TextMatch target;
        target.rect = chosen.physicalBounds;
        target.name = chosen.text;
        target.controlType = chosen.controlType;
        target.automationId = chosen.automationId;
        target.enabled = chosen.enabled;
        target.invokable = chosen.invokable;
        // Prepare observation before delivery. Never turn a failed verification into a second click.
        int screenX = 0, screenY = 0;
        if (!toScreenPoint(sessionId, shot.screenshotId, point.x(), point.y(), &screenX, &screenY, code, message))
            return false;
        QVector<uchar> before;
        const QString foreground = yiuk::input::foregroundTitle();
        if (options.detectChange && !yiuk::input::sampleRegion(screenX, screenY, &before, message)) {
            if (code) *code = QStringLiteral("INPUT_FAILED");
            return false;
        }
        if (cancelled && cancelled->load())
            return failWith(code, message, "CANCELLED", QStringLiteral("操作已取消"));
        QString invokeMessage;
        const InvokeOutcome outcome = invokeTextMatch(target, &invokeMessage, cancelled);
        if (outcome == InvokeOutcome::Cancelled)
            return failWith(code, message, "CANCELLED", QStringLiteral("操作已取消"));
        if (outcome == InvokeOutcome::Unconfirmed)
            return failWith(code, message, "RESULT_UNKNOWN", QStringLiteral("控件调用结果未知，请检查界面，不要重复点击"));
        if (outcome == InvokeOutcome::Stale)
            return failWith(code, message, "STALE_ELEMENT", invokeMessage);
        if (outcome == InvokeOutcome::Invoked) {
            invoked = true;
            clicked = {{"x", point.x()}, {"y", point.y()}, {"screen_x", screenX}, {"screen_y", screenY},
                       {"button", button}, {"double", false}, {"foreground_title", foreground},
                       {"action", "invoke"}, {"invoked", true}};
            if (options.detectChange) {
                QVector<uchar> after;
                if (!waitCancellable(settleMs, cancelled) ||
                    !yiuk::input::sampleRegion(screenX, screenY, &after, &invokeMessage))
                    return failWith(code, message, "RESULT_UNKNOWN", QStringLiteral("已调用控件，但未能验证界面变化，请勿重复点击"));
                const auto metrics = yiuk::input::compareSamples(before, after);
                clicked.insert("diff_ratio", metrics.diffRatio);
                clicked.insert("changed_ratio", metrics.changedRatio);
            }
        }
    }
    if (!invoked) {
        if (!clickPointLocked(sessionId, shot.screenshotId, point.x(), point.y(), button, options.doubleClick,
                              options.detectChange, settleMs, cancelled, &clicked, code, message)) {
            return false;
        }
        clicked.insert(QStringLiteral("action"), QStringLiteral("click"));
        clicked.insert(QStringLiteral("invoked"), false);
    }

    QJsonObject payload = detail;
    for (auto it = clicked.begin(); it != clicked.end(); ++it) payload.insert(it.key(), it.value());
    const bool pickedUia = chosen.source == QLatin1String("uia");
    QJsonObject picked = matchJson(chosen.bbox, chosen.score, chosen.source, chosen.text, chosen.controlType,
                                   pickedUia ? chosen.automationId : QString(), pickedUia ? (chosen.enabled ? 1 : 0) : -1);
    picked.insert(QStringLiteral("index"), choice.index + 1);
    payload.insert(QStringLiteral("picked"), picked);
    payload.insert(QStringLiteral("detect_change"), options.detectChange);
    payload.insert(QStringLiteral("attempts"), attempts);
    payload.insert(QStringLiteral("waited_ms"), QDateTime::currentMSecsSinceEpoch() - startedAtMs);
    payload.insert(QStringLiteral("timed_out"), false);
    payload.insert(QStringLiteral("elapsed_ms"), QDateTime::currentMSecsSinceEpoch() - startedAtMs);
    *data = payload;
    return true;
    }  // for (;;)
}

bool VisionService::matchImage(const QString &sessionId, const QImage &needle, const TemplateOptions &options,
                               const std::atomic_bool *cancelled, QJsonObject *data, QString *code,
                               QString *message) {
    if (data == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("data 为空"));
    if (needle.isNull()) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("模板图像为空"));

    const CaptureOptions captureOptions = locateCapture(!options.region.isNull());
    CaptureOutcome shot;
    if (!capture(sessionId, captureOptions, cancelled, &shot, code, message)) return false;
    if (shot.image.isNull()) return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("抓屏结果为空"));

    // ROI 缓存：只在这个调用只想要一个命中时启用（limit == 1）。
    // 要多个候选却只查旧位置，会悄悄少报结果——那比慢更糟。
    const QString roiKey = RoiCache::imageKey(needle, options, shot.layoutVersion);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const QRect searchArea = options.region.isNull()
                                 ? QRect(0, 0, shot.image.width(), shot.image.height())
                                 : options.region.intersected(QRect(0, 0, shot.image.width(), shot.image.height()));
    bool roiCached = false;
    QRect searchedArea = searchArea;

    QVector<TemplateHit> hits;
    TemplateStats stats;
    if (qBound(1, options.limit, 20) == 1) {
        const QRect cached = roiCache_.lookup(roiKey, nowMs);
        const QRect roi = RoiCache::expand(cached, RoiCache::kMarginPx, searchArea);
        if (!roi.isNull() && roi.width() >= needle.width() && roi.height() >= needle.height()) {
            TemplateOptions narrowed = options;
            narrowed.region = roi;
            QVector<TemplateHit> roiHits;
            const bool matched = options.multiScale
                                     ? matchTemplateImageMultiScale(shot.image, needle, narrowed,
                                                                    &roiHits, &stats, code, message)
                                     : matchTemplateImage(shot.image, needle, narrowed,
                                                          &roiHits, &stats, code, message);
            if (matched &&
                !roiHits.isEmpty()) {
                hits = roiHits;
                roiCached = true;
                searchedArea = roi;
            }
        }
    }
    if (hits.isEmpty()) {
        TemplateOptions full = options;
        full.region = options.region.isNull() ? QRect() : options.region;
        const bool matched = options.multiScale
                                 ? matchTemplateImageMultiScale(shot.image, needle, full,
                                                                &hits, &stats, code, message)
                                 : matchTemplateImage(shot.image, needle, full,
                                                      &hits, &stats, code, message);
        if (!matched) return false;
        searchedArea = searchArea;
        // 记住这次的位置，下一次可以先在它附近找。
        if (!hits.isEmpty()) roiCache_.store(roiKey, hits.first().rect, nowMs);
    }


    QJsonArray matches;
    for (const TemplateHit &hit : hits) {
        matches.append(matchJson(hit.rect, hit.score, QStringLiteral("opencv"), QString(), QString(),
                                 QString(), -1, hit.scale));
    }

    QJsonObject payload = capturedPayload(shot.geometry, shot.screenshotId, shot.layoutVersion);
    payload.insert(QStringLiteral("matches"), matches);
    payload.insert(QStringLiteral("truncated"), false);
    payload.insert(QStringLiteral("visited_nodes"), 0);
    payload.insert(QStringLiteral("elapsed_ms"), 0);
    payload.insert(QStringLiteral("source"), QStringLiteral("opencv"));
    // 图像/模板分支没有 UIA→OCR 这回事：requested_source 就是 opencv。
    // 不写的话 Go 侧会用 firstNonEmpty(..., "auto") 补成 auto，
    // 于是 find_on_screen(template_id) 报 source=opencv / requested_source=auto（自相矛盾）。
    payload.insert(QStringLiteral("requested_source"), QStringLiteral("opencv"));
    // 零命中也要把现场带回去：最高分与"区域是不是纯色"决定 hint 该说什么。
    payload.insert(QStringLiteral("threshold"), options.threshold);
    payload.insert(QStringLiteral("max_score"), stats.bestScore);
    payload.insert(QStringLiteral("uniform_area"), stats.uniformArea);
    payload.insert(QStringLiteral("area_stddev"), stats.areaStdDev);
    // ROI 缓存的现场：命中来自旧位置附近就标注出来，并给出实际搜索面积与整屏面积。
    payload.insert(QStringLiteral("roi_cached"), roiCached);
    payload.insert(QStringLiteral("searched_area"),
                   searchedArea.isNull() ? 0 : searchedArea.width() * searchedArea.height());
    payload.insert(QStringLiteral("search_area"),
                   searchArea.isNull() ? 0 : searchArea.width() * searchArea.height());
    *data = payload;
    return true;
}

bool VisionService::findImage(const QString &sessionId, const QString &name, const QRect &region,
                              const std::atomic_bool *cancelled, QJsonObject *data,
                              QString *code, QString *message) {
    if (data == nullptr)
        return failWith(code, message, "INVALID_ARGUMENT", "data 为空");
    QImage needle;
    QString templateId;
    if (!loadTemplateByName(name, &needle, &templateId, code, message)) return false;
    TemplateOptions options;
    options.threshold = 0.88;
    options.limit = 1;
    options.region = region;
    options.multiScale = true;
    options.edge = true;
    if (!matchImage(sessionId, needle, options, cancelled, data, code, message)) return false;
    const auto matches = data->value(QStringLiteral("matches")).toArray();
    if (matches.isEmpty()) {
        options.edge = false;
        if (!matchImage(sessionId, needle, options, cancelled, data, code, message)) return false;
    }
    data->insert(QStringLiteral("template_name"), name.trimmed());
    data->insert(QStringLiteral("template_id"), templateId);
    data->insert(QStringLiteral("source"), QStringLiteral("opencv"));
    return true;
}

bool VisionService::searchText(const QString &sessionId, const TextQuery &query,
                               const std::atomic_bool *cancelled, QJsonObject *data, QString *code,
                               QString *message) {
    if (data == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("data 为空"));

    // 定位来源：auto（UIA 优先，找不到再 OCR）/ uia / ocr。
    const QString wanted = query.source.trimmed().toLower();
    if (wanted != QLatin1String("auto") && wanted != QLatin1String("uia") && wanted != QLatin1String("ocr"))
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("source 只能是 auto / uia / ocr"));

    // 坐标基准：没有就必须先抓一张（不落盘），否则返回的坐标无处可用。
    // 明确只要 OCR 时不先抓：下面那次抓屏会同时建立基准，少一次全屏抓取。
    SnapshotRef ref;
    bool haveRef = latestScreenshot(sessionId, &ref);
    TextQuery uiaQuery;
    QVector<TextMatch> hits;  // UIA 返回物理坐标，OCR 保留原始截图像素，避免放大后往返取整。
    bool truncated = false;
    int visitedNodes = 0;
    int elapsedMs = 0;

    if (wanted != QLatin1String("ocr")) {
        if (!haveRef) {
            CaptureOptions options;
            options.saveToDisk = false;
            CaptureOutcome outcome;
            if (!capture(sessionId, options, cancelled, &outcome, code, message)) return false;
            haveRef = latestScreenshot(sessionId, &ref);
            if (!haveRef) return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("无法建立坐标基准"));
        }
        TextSearchOutcome outcome;
        if (!query.region.isNull() && ref.layoutVersion != currentLayoutVersion())
            return failWith(code, message, "STALE_SCREENSHOT", QStringLiteral("桌面布局已改变，请重新截图"));
        if (!physicalQuery(query, ref.geometry, &uiaQuery, code, message)) return false;
        if (!findText(uiaQuery, &outcome, code, message)) {
            // auto：UIA 用不了（锁屏、前台不是普通窗口、没有前台窗口）不该挡住 OCR 兜底。
            if (wanted == QLatin1String("uia")) return false;
        } else {
            truncated = outcome.truncated;
            visitedNodes = outcome.visitedNodes;
            elapsedMs = outcome.elapsedMs;
            hits = outcome.matches;
        }
    }

    // OCR 是否真的跑过：决定 source 报 uia 还是 ocr（没命中时也不能谎报 uia，todo 42）。
    bool ocrAttempted = false;
    QStringList ocrSamples;
    QString ocrLanguage;
    QString ocrNote;
    int ocrMs = 0;

    if (hits.isEmpty() && wanted != QLatin1String("uia")) {
        // OCR 要像素：抓一帧不落盘的画面，并让它成为新的坐标基准。
        // 沿用会话已有快照的输出宽度，让 OCR 框与用户看到的图同比例。
        const CaptureOptions captureOptions = locateCapture(!query.region.isNull());
        CaptureOutcome shot;
        if (!capture(sessionId, captureOptions, cancelled, &shot, code, message)) return false;
        ref = SnapshotRef{};
        if (!latestScreenshot(sessionId, &ref))
            return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("无法建立坐标基准"));

        if (ref.id != shot.screenshotId)
            return failWith(code, message, "STALE_SCREENSHOT", QStringLiteral("截图基准已改变"));
        if (!physicalQuery(query, shot.geometry, &uiaQuery, code, message)) return false;
        ocrAttempted = true;
        OcrOutcome ocr;
        QString ocrCode;
        QString ocrMessage;
        if (!recognizeRegion(shot, query, cancelled, &ocr, &ocrCode, &ocrMessage)) {
            if (ocrCode == QLatin1String("CANCELLED")) return failWith(code, message, ocrCode, ocrMessage);
            if (wanted == QLatin1String("ocr")) {
                const QString hint = ocrCode == QLatin1String("OCR_UNAVAILABLE")
                                         ? QStringLiteral("在设备上安装 OCR 语言包（设置 → 时间和语言 → 语言），或用 image 模板匹配")
                                         : QString();
                if (code) *code = ocrCode;
                if (message) *message = ocrMessage;
                // 显式要 OCR 却没成：带 hint 交给上层，不当成"找不到"。
                if (data) {
                    QJsonObject detail = capturedPayload(ref.geometry, ref.id, ref.layoutVersion);
                    detail.insert(QStringLiteral("source"), QStringLiteral("ocr"));
                    detail.insert(QStringLiteral("requested_source"), QStringLiteral("ocr"));
                    detail.insert(QStringLiteral("ocr_hint"), hint);
                    *data = detail;
                }
                return false;
            }
            ocrNote = ocrMessage;  // auto：记下为什么没用 OCR，然后照常返回空结果
        } else {
            ocrLanguage = ocr.language;
            ocrMs = ocr.elapsedMs;
            // 与 click_target 一致：UIA 没命中时，OCR 用剥离角色后缀后的名字兜底。
            TextQuery ocrQuery = query;
            ocrQuery.text = parseTextQuery(query.text, query.controlType).needle;
            matchOcrText(ocr, ocrQuery, query.region, &hits);
            if (hits.isEmpty()) {
                for (const OcrLine &line : ocr.lines) {
                    const QString text = line.text.trimmed();
                    if (!text.isEmpty() && !ocrSamples.contains(text)) ocrSamples.append(text);
                }
            }
            elapsedMs += ocrMs;
        }
    }

    const QString usedSource = (wanted == QLatin1String("ocr") ||
                                (wanted != QLatin1String("uia") && ocrAttempted))
                                   ? QStringLiteral("ocr")
                                   : QStringLiteral("uia");

    QJsonArray matches;
    int emitted = 0;
    const int limit = qBound(1, query.limit, 20);
    for (const TextMatch &hit : hits) {
        if (emitted >= limit) break;
        const bool uia = hit.source == QLatin1String("uia");
        QRect shotRect = hit.rect;
        if (uia) {
            SnapshotRef mapped;
            if (!screenRectToScreenshot(sessionId, hit.rect, &shotRect, &mapped, code, message)) return false;
            if (mapped.id != ref.id)
                return failWith(code, message, "STALE_SCREENSHOT", QStringLiteral("截图基准已改变"));
        }
        matches.append(matchJson(shotRect, hit.score, hit.source, hit.name, hit.controlType,
                                 uia ? hit.automationId : QString(), uia ? (hit.enabled ? 1 : 0) : -1));
        ++emitted;
    }

    QJsonObject payload = capturedPayload(ref.geometry, ref.id, ref.layoutVersion);
    payload.insert(QStringLiteral("matches"), matches);
    payload.insert(QStringLiteral("truncated"), truncated);
    payload.insert(QStringLiteral("visited_nodes"), visitedNodes);
    payload.insert(QStringLiteral("elapsed_ms"), elapsedMs);
    payload.insert(QStringLiteral("source"), usedSource);
    payload.insert(QStringLiteral("requested_source"), wanted.isEmpty() ? QStringLiteral("auto") : wanted);
    if (hits.isEmpty()) {
        // NOT_FOUND 的现场：区域里真实存在的可访问名 / OCR 读到的文字（todo 43）。
        const QStringList nearby = nearbyAccessibleNames(uiaQuery.region, 5);
        if (!nearby.isEmpty())
            payload.insert(QStringLiteral("nearby_names"), QJsonArray::fromStringList(nearby));
        if (!ocrSamples.isEmpty())
            payload.insert(QStringLiteral("nearby_text"),
                           QJsonArray::fromStringList(ocrSamples.mid(0, 5)));
    }
    if (!ocrLanguage.isEmpty()) payload.insert(QStringLiteral("ocr_language"), ocrLanguage);
    if (!ocrNote.isEmpty()) payload.insert(QStringLiteral("ocr_note"), ocrNote);
    *data = payload;
    return true;
}

bool VisionService::screenRectToScreenshot(const QString &sessionId, const QRect &screenRect, QRect *out,
                                            SnapshotRef *ref, QString *code, QString *message) const {
    SnapshotRef latest;
    if (!store_.latest(sessionId, &latest))
        return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                    QStringLiteral("该会话还没有截图；坐标必须以最近一次截图为基准"));
    const ScreenGeometry &geometry = latest.geometry;
    if (geometry.width <= 0 || geometry.height <= 0 || geometry.screenWidth <= 0 || geometry.screenHeight <= 0)
        return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("快照缺少有效的几何信息"));
    if (ref) *ref = latest;
    if (out) {
        const auto scaleX = [&](int value) {
            return qRound(static_cast<double>(value - geometry.left) * geometry.width / geometry.screenWidth);
        };
        const auto scaleY = [&](int value) {
            return qRound(static_cast<double>(value - geometry.top) * geometry.height / geometry.screenHeight);
        };
        const int left = scaleX(screenRect.left());
        const int top = scaleY(screenRect.top());
        const int right = scaleX(screenRect.left() + screenRect.width());
        const int bottom = scaleY(screenRect.top() + screenRect.height());
        *out = QRect(left, top, qMax(1, right - left), qMax(1, bottom - top));
    }
    return true;
}


namespace {

// 判断裁剪块里 alpha 是否有变化。全 0 / 全 255 的 alpha（如 GDI 抓屏）不算"有 alpha"，
// 此时改用边缘颜色法收缩，而不是拿一个空的 alpha 包围盒。
bool alphaVaries(const QImage &crop) {
    int minA = 255;
    int maxA = 0;
    for (int y = 0; y < crop.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(crop.constScanLine(y));
        for (int x = 0; x < crop.width(); ++x) {
            const int a = qAlpha(line[x]);
            if (a < minA) minA = a;
            if (a > maxA) maxA = a;
        }
    }
    return minA < maxA;
}

// 裁剪区内四边像素里出现最多的颜色（精确 RGB）。1×1 时就是那一个像素。
QRgb mostCommonEdgeColor(const QImage &crop, const QRect &rect) {
    QHash<QRgb, int> counts;
    const int left = rect.left();
    const int top = rect.top();
    const int right = rect.right();
    const int bottom = rect.bottom();
    for (int x = left; x <= right; ++x) {
        counts[crop.pixel(x, top)]++;
        counts[crop.pixel(x, bottom)]++;
    }
    for (int y = top + 1; y < bottom; ++y) {
        counts[crop.pixel(left, y)]++;
        counts[crop.pixel(right, y)]++;
    }
    QRgb best = crop.pixel(left, top);
    int bestCount = -1;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (it.value() > bestCount) {
            best = it.key();
            bestCount = it.value();
        }
    }
    return best;
}

// 把裁剪区收缩到非背景包围盒。image 是整张快照，rect 是待收缩的裁剪区（截图坐标）。
QRect tightenToContent(const QImage &image, const QRect &rect) {
    if (rect.width() <= 0 || rect.height() <= 0) return rect;
    const QImage crop = image.copy(rect).convertToFormat(QImage::Format_ARGB32);
    const int w = crop.width();
    const int h = crop.height();
    if (w <= 0 || h <= 0) return rect;

    if (crop.hasAlphaChannel() && alphaVaries(crop)) {
        int minX = w, minY = h, maxX = -1, maxY = -1;
        bool found = false;
        for (int y = 0; y < h; ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(crop.constScanLine(y));
            for (int x = 0; x < w; ++x) {
                if (qAlpha(line[x]) > 0) {
                    found = true;
                    if (x < minX) minX = x;
                    if (x > maxX) maxX = x;
                    if (y < minY) minY = y;
                    if (y > maxY) maxY = y;
                }
            }
        }
        if (!found) return QRect(rect.left(), rect.top(), 1, 1);
        return QRect(rect.left() + minX, rect.top() + minY, maxX - minX + 1, maxY - minY + 1);
    }

    const QRgb bg = mostCommonEdgeColor(crop, QRect(0, 0, w, h));
    const QRgb bgRgb = bg & 0x00ffffff;
    QVector<int> keptRows;
    QVector<int> keptCols;
    for (int y = 0; y < h; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(crop.constScanLine(y));
        int nonBg = 0;
        for (int x = 0; x < w; ++x) {
            if ((line[x] & 0x00ffffff) != bgRgb) ++nonBg;
        }
        if (static_cast<double>(nonBg) / w >= 0.01) keptRows.append(y);
    }
    for (int x = 0; x < w; ++x) {
        int nonBg = 0;
        for (int y = 0; y < h; ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(crop.constScanLine(y));
            if ((line[x] & 0x00ffffff) != bgRgb) ++nonBg;
        }
        if (static_cast<double>(nonBg) / h >= 0.01) keptCols.append(x);
    }
    if (keptRows.isEmpty() || keptCols.isEmpty()) return QRect(rect.left(), rect.top(), 1, 1);
    const int minX = keptCols.first();
    const int maxX = keptCols.last();
    const int minY = keptRows.first();
    const int maxY = keptRows.last();
    return QRect(rect.left() + minX, rect.top() + minY, maxX - minX + 1, maxY - minY + 1);
}

// 模板目录内的索引：只放元数据，用来做配额统计与尺寸/缩放查询。
QString templateIndexPath() {
    return QDir(VisionService::templatesDirectory()).filePath(QStringLiteral("index.json"));
}

bool validTemplateId(const QString &id) {
    if (id.size() != 12) return false;
    for (const QChar ch : id) {
        const ushort value = ch.unicode();
        const bool digit = value >= '0' && value <= '9';
        const bool lower = value >= 'a' && value <= 'f';
        if (!digit && !lower) return false;
    }
    return true;
}

bool validTemplateName(const QString &name) {
    const QString trimmed = name.trimmed();
    return !trimmed.isEmpty() && trimmed.toUcs4().size() <= 64 &&
           !trimmed.contains(QChar::Null) && !trimmed.contains(QChar('/')) &&
           !trimmed.contains(QChar('\\'));
}

QString normalizedTemplateName(const QString &name) {
    return name.trimmed().toCaseFolded();
}

QJsonObject readTemplateIndex() {
    QFile file(templateIndexPath());
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject();
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object() : QJsonObject();
}

QString templateIdByName(const QString &name) {
    const QString wanted = normalizedTemplateName(name);
    if (wanted.isEmpty()) return {};
    const QJsonObject index = readTemplateIndex();
    const QJsonObject templates = index.value(QStringLiteral("templates")).toObject();
    for (auto it = templates.begin(); it != templates.end(); ++it) {
        const auto metadata = it.value().toObject();
        if (normalizedTemplateName(metadata.value(QStringLiteral("name")).toString()) == wanted)
            return it.key();
    }
    return {};
}

// 原子写：先写临时文件再改名，崩在中间也不会留下半个模板或半个 index。
bool writeAtomically(const QString &path, const QByteArray &bytes, QString *error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    if (file.write(bytes) != bytes.size()) {
        if (error) *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

}  // namespace

QString VisionService::templatesDirectory() {
    // 与截图同一个根：程序目录 data\templates（绿色版），不可写时回退用户目录。
    return programDataPath(QStringLiteral("templates"));
}

bool VisionService::saveTemplate(const QString &sessionId, const QString &screenshotId, const QRect &region,
                                 TemplateOutcome *outcome, QString *code, QString *message) {
    return saveTemplate(sessionId, screenshotId, region, false, QString(), outcome, code, message);
}

bool VisionService::saveTemplate(const QString &sessionId, const QString &screenshotId, const QRect &region,
                                 bool autoTighten, TemplateOutcome *outcome, QString *code, QString *message) {
    return saveTemplate(sessionId, screenshotId, region, autoTighten, QString(), outcome, code, message);
}

bool VisionService::saveTemplate(const QString &sessionId, const QString &screenshotId, const QRect &region,
                                 bool autoTighten, const QString &name, TemplateOutcome *outcome,
                                 QString *code, QString *message) {
    if (outcome == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("outcome 为空"));
    *outcome = TemplateOutcome{};
    if (sessionId.isEmpty()) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("会话 ID 为空"));
    const QString cleanName = name.trimmed();
    if (!name.isEmpty() && !validTemplateName(cleanName))
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("template_name 必须是 1..64 个字符且不能含路径分隔符"));
    if (region.width() <= 0 || region.height() <= 0)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 必须有正面积"));
    if (!screenshotId.isEmpty() && pushGeometries_.contains(sessionId, screenshotId))
        return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                    QStringLiteral("推送帧不包含像素；请调用 screenshot 重新抓屏后再裁剪模板"));

    SnapshotRef ref;
    if (!store_.latest(sessionId, &ref))
        return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                    QStringLiteral("该会话还没有截图；先 take_screenshot 再裁剪模板"));
    // 只认"最近一张"：旧截图的像素已经放掉，绝不能拿现在的画面顶替。
    if (!screenshotId.isEmpty() && screenshotId != ref.id)
        return failWith(code, message, QStringLiteral("STALE_SCREENSHOT"),
                    QStringLiteral("screenshot_id 不是最近一张截图；模板只能从当前这一帧裁剪，请重新截图"));
    if (ref.image.isNull())
        return failWith(code, message, QStringLiteral("STALE_SCREENSHOT"),
                    QStringLiteral("这一帧的像素已被回收（只在最近一张快照上保留）；请重新 take_screenshot"));
    if (ref.layoutVersion != currentLayoutVersion())
        return failWith(code, message, QStringLiteral("STALE_SCREENSHOT"),
                    QStringLiteral("桌面布局已变化；请重新 take_screenshot 再裁剪模板"));

    const QRect imageRect(0, 0, ref.image.width(), ref.image.height());
    const QRect area = region.intersected(imageRect);
    if (area.width() <= 0 || area.height() <= 0 || area != region)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("region 必须完整落在最近一张截图内（%1x%2）")
                        .arg(imageRect.width())
                        .arg(imageRect.height()));
    // auto_tighten：先把裁剪区收缩到非背景包围盒，之后所有尺寸/配额判断都按收缩后的图。
    QRect cropArea = area;
    if (autoTighten) cropArea = tightenToContent(ref.image, area);
    if (cropArea.width() > 2048 || cropArea.height() > 2048)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("模板 %1x%2 超过 2048x2048 上限").arg(cropArea.width()).arg(cropArea.height()));

    const QImage crop = ref.image.copy(cropArea);
    QByteArray png;
    {
        QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !crop.save(&buffer, "PNG"))
            return failWith(code, message, QStringLiteral("TEMPLATE_SAVE_FAILED"), QStringLiteral("模板编码失败"));
    }
    if (png.size() > kMaxTemplateBytes)
        return failWith(code, message, QStringLiteral("TEMPLATE_TOO_LARGE"),
                    QStringLiteral("模板编码后 %1 字节，超过单个上限 %2 字节（缩小 region 或降低分辨率）")
                        .arg(png.size())
                        .arg(kMaxTemplateBytes));

    // 配额：数目与总量都要挡，且拒绝要明确（不静默删别人的模板）。
    QJsonObject index = readTemplateIndex();
    QJsonObject templates = index.value(QStringLiteral("templates")).toObject();
    if (!cleanName.isEmpty()) {
        const QString wanted = normalizedTemplateName(cleanName);
        for (auto it = templates.begin(); it != templates.end(); ++it) {
            const auto metadata = it.value().toObject();
            if (normalizedTemplateName(metadata.value(QStringLiteral("name")).toString()) == wanted)
                return failWith(code, message, QStringLiteral("TEMPLATE_NAME_EXISTS"),
                            QStringLiteral("模板名称已存在：%1").arg(cleanName));
        }
    }
    qint64 totalBytes = 0;
    for (auto it = templates.begin(); it != templates.end(); ++it)
        totalBytes += static_cast<qint64>(it.value().toObject().value(QStringLiteral("bytes")).toDouble());
    if (templates.size() >= kMaxTemplateCount)
        return failWith(code, message, QStringLiteral("TEMPLATE_QUOTA_EXCEEDED"),
                    QStringLiteral("模板数量已达上限 %1 个；请清理 %2 后重试")
                        .arg(kMaxTemplateCount)
                        .arg(templatesDirectory()));
    if (totalBytes + png.size() > kMaxTemplatesTotalBytes)
        return failWith(code, message, QStringLiteral("TEMPLATE_QUOTA_EXCEEDED"),
                    QStringLiteral("模板总大小将超过 %1 字节（当前 %2）；请清理 %3 后重试")
                        .arg(kMaxTemplatesTotalBytes)
                        .arg(totalBytes)
                        .arg(templatesDirectory()));

    const QString directory = templatesDirectory();
    if (!QDir().mkpath(directory))
        return failWith(code, message, QStringLiteral("TEMPLATE_SAVE_FAILED"),
                    QStringLiteral("无法创建模板目录 %1").arg(directory));
    const QString id = SnapshotStore::newId();
    QString writeError;
    if (!writeAtomically(QDir(directory).filePath(id + QStringLiteral(".png")), png, &writeError))
        return failWith(code, message, QStringLiteral("TEMPLATE_SAVE_FAILED"),
                    QStringLiteral("模板写入失败：%1").arg(writeError));

    // 记录来源缩放：模板是在这张截图坐标系里裁的，之后按同一缩放匹配才有意义。
    const double scale = ref.geometry.screenWidth > 0
                             ? static_cast<double>(ref.geometry.width) / ref.geometry.screenWidth
                             : 1.0;
    templates.insert(id, QJsonObject{
                             {QStringLiteral("width"), cropArea.width()},
                             {QStringLiteral("height"), cropArea.height()},
                             {QStringLiteral("bytes"), static_cast<double>(png.size())},
                             {QStringLiteral("scale"), scale},
                             {QStringLiteral("name"), cleanName},
                             {QStringLiteral("created_ms"),
                              static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
                         });
    index.insert(QStringLiteral("templates"), templates);
    if (!writeAtomically(templateIndexPath(), QJsonDocument(index).toJson(QJsonDocument::Compact),
                         &writeError)) {
        // 索引写不进去就把刚写的 PNG 删掉，别留一个没人登记的孤儿文件。
        QFile::remove(QDir(directory).filePath(id + QStringLiteral(".png")));
        return failWith(code, message, QStringLiteral("TEMPLATE_SAVE_FAILED"),
                    QStringLiteral("模板索引写入失败：%1").arg(writeError));
    }

    outcome->templateId = id;
    outcome->templateName = cleanName;
    outcome->width = cropArea.width();
    outcome->height = cropArea.height();
    outcome->sizeBytes = png.size();
    outcome->region = cropArea;
    outcome->originalRegion = area;
    outcome->tightened = cropArea != area;
    return true;
}

bool VisionService::loadTemplate(const QString &templateId, QImage *image, QString *code,
                                 QString *message) const {
    if (image == nullptr) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("image 为空"));
    *image = QImage();
    // id 只允许 12 位小写 hex：这既是格式校验，也是路径穿越防线。
    if (!validTemplateId(templateId))
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("template_id 必须是 12 位小写十六进制"));
    const QString path = QDir(templatesDirectory()).filePath(templateId + QStringLiteral(".png"));
    const QFileInfo info(path);
    if (!info.exists())
        return failWith(code, message, QStringLiteral("TEMPLATE_NOT_FOUND"),
                    QStringLiteral("没有这个模板（可能已被清理）：%1").arg(templateId));
    if (info.size() > kMaxTemplateBytes)
        return failWith(code, message, QStringLiteral("TEMPLATE_CORRUPTED"),
                    QStringLiteral("模板 %1 体积异常（%2 字节）").arg(templateId).arg(info.size()));
    QImage loaded;
    if (!loaded.load(path))
        return failWith(code, message, QStringLiteral("TEMPLATE_CORRUPTED"),
                    QStringLiteral("模板 %1 无法解码（文件可能已损坏）").arg(templateId));
    if (loaded.width() > 2048 || loaded.height() > 2048)
        return failWith(code, message, QStringLiteral("TEMPLATE_CORRUPTED"),
                    QStringLiteral("模板 %1 尺寸异常（%2x%3）")
                        .arg(templateId)
                        .arg(loaded.width())
                        .arg(loaded.height()));
    *image = loaded;
    return true;
}

bool VisionService::loadTemplateByName(const QString &name, QImage *image, QString *templateId,
                                       QString *code, QString *message) const {
    if (image == nullptr || templateId == nullptr)
        return failWith(code, message, "INVALID_ARGUMENT", "模板名称解析输出为空");
    *image = QImage();
    *templateId = {};
    const QString cleanName = name.trimmed();
    if (!validTemplateName(cleanName))
        return failWith(code, message, "INVALID_ARGUMENT", "template_name 必须是 1..64 个字符且不能含路径分隔符");
    const QString id = templateIdByName(cleanName);
    if (id.isEmpty())
        return failWith(code, message, "TEMPLATE_NOT_FOUND",
                    QStringLiteral("没有这个模板名称：%1").arg(cleanName));
    if (!loadTemplate(id, image, code, message)) return false;
    *templateId = id;
    return true;
}

bool VisionService::releaseScreenshotFile(const QString &sessionId, const QString &path, QString *code,
                                          QString *message) {
    if (path.isEmpty()) return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("path 为空"));
    // 只允许删截图目录里的文件：这条能力不能被用来删用户的任意文件。
    const QString canonical = QFileInfo(path).canonicalFilePath();
    const QString allowedRoot = QFileInfo(screenshotsDirectory()).canonicalFilePath();
    if (canonical.isEmpty() || allowedRoot.isEmpty() || !canonical.startsWith(allowedRoot + QLatin1Char('/')))
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("path 不在客户端截图目录内，拒绝删除"));

    // 元数据保留：screenshot_id 依然可以作为坐标基准，只是没有图片了。
    if (!store_.forgetFile(sessionId, path) && !windowFiles_.forgetFile(sessionId, path))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("截图不属于此会话"));
    QFile::remove(canonical);
    return true;
}

int VisionService::pruneOrphanScreenshots(const QString &directory, qint64 olderThanMs, const QStringList &keep,
                                          qint64 nowMs) {
    QDir dir(directory);
    if (!dir.exists()) return 0;
    const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoSymLinks);
    int removed = 0;
    for (const QFileInfo &entry : entries) {
        const QString canonical = entry.canonicalFilePath();
        if (canonical.isEmpty() || keep.contains(canonical) || keep.contains(entry.absoluteFilePath())) continue;
        if (nowMs - entry.lastModified().toMSecsSinceEpoch() < olderThanMs) continue;
        if (QFile::remove(canonical)) ++removed;
    }
    return removed;
}

bool VisionService::toScreenPoint(const QString &sessionId, const QString &screenshotId, int x, int y,
                                  int *screenX, int *screenY, QString *code, QString *message) const {
    ScreenGeometry geometry;
    bool resolved = false;
    if (!screenshotId.isEmpty()) {
        SnapshotRef ref;
        if (store_.validate(sessionId, screenshotId, &ref) == SnapshotStore::Validation::Ok) {
            geometry = ref.geometry;
            resolved = true;
        } else if (pushGeometries_.find(sessionId, screenshotId, currentLayoutVersion(), &geometry)) {
            // 推流帧：只认最近窗口内、且桌面布局未变化的几何。
            resolved = true;
        }
    }
    if (!resolved) {
        if (!validateScreenshotId(sessionId, screenshotId, code, message)) return false;
        SnapshotRef latest;
        if (!store_.latest(sessionId, &latest))
            return failWith(code, message, QStringLiteral("SCREENSHOT_REQUIRED"),
                        QStringLiteral("该会话还没有截图；坐标必须以最近一次截图为基准"));
        geometry = latest.geometry;
    }
    if (geometry.width <= 0 || geometry.height <= 0)
        return failWith(code, message, QStringLiteral("SCREENSHOT_FAILED"), QStringLiteral("快照缺少有效的输出尺寸"));
    if (x < 0 || y < 0 || x >= geometry.width || y >= geometry.height)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("x/y 必须落在最近一次截图内（%1x%2）").arg(geometry.width).arg(geometry.height));
    // 截图可能是缩放后的（max_width），屏幕坐标必须按输出尺寸等比换回物理像素。
    if (screenX)
        *screenX = geometry.left + qMin(geometry.screenWidth - 1,
            qRound(static_cast<double>(x) * geometry.screenWidth / geometry.width));
    if (screenY)
        *screenY = geometry.top + qMin(geometry.screenHeight - 1,
            qRound(static_cast<double>(y) * geometry.screenHeight / geometry.height));
    return true;
}

bool VisionService::capturePushFrame(int quality, bool forceEncode, PushCaptureResult *result) {
    if (result == nullptr) return false;
    *result = PushCaptureResult();

    // 非阻塞尝试设备门：Agent 正在抓屏/输入时直接放弃本拍，推送永远让路。
    // 布局检查与清空必须在持有设备门之后执行：布局版本与快照/模板状态都不是线程安全的，
    // 普通 captureLocked 同样在这把门下读写它们。
    if (!deviceGate_.tryEnter()) {
        result->capturedAtMs = QDateTime::currentMSecsSinceEpoch();
        return false;
    }
    struct GateGuard {
        DeviceGate &gate;
        ~GateGuard() { gate.leave(); }
    } guard{deviceGate_};

    const QString layout = currentLayoutVersion();
    const bool layoutChanged = layout != layoutVersion_;
    if (layoutChanged) {
        if (!layoutVersion_.isEmpty()) {
            controls_.forgetAll();
            store_.forgetAll();
            pushGeometries_.clearAll();
            lastPushThumbnail_ = QImage();
        }
        layoutVersion_ = layout;
    }
    result->layoutVersion = layout;

    ScreenCapture shot;
    QString error;
    if (!captureDesktop(&shot, &error)) {
        result->capturedAtMs = QDateTime::currentMSecsSinceEpoch();
        return false;
    }
    QImage image = scaleToLongestEdge(shot.image, 1280);
    if (image.isNull()) {
        result->capturedAtMs = QDateTime::currentMSecsSinceEpoch();
        return false;
    }
    shot.geometry.width = image.width();
    shot.geometry.height = image.height();

    const QImage thumbnail = image.scaled(32, 18, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                 .convertToFormat(QImage::Format_Grayscale8);
    const bool changed = pushThumbnailChanged(lastPushThumbnail_, thumbnail);
    lastPushThumbnail_ = thumbnail;
    result->changed = changed;
    result->geometry = shot.geometry;
    result->capturedAtMs = QDateTime::currentMSecsSinceEpoch();

    if (!changed && !forceEncode) {
        result->encoded = false;
        return true;
    }

    // JPEG 编码在内存完成，不落盘。超过平台单帧上限时逐级降质量，仍超则丢弃本帧。
    constexpr int kMaxPushedFrameBytes = 1 << 20;
    const int requested = qBound(30, quality, 100);
    const int qualities[] = {requested, qMin(requested, 60), qMin(requested, 50)};
    int usedQuality = requested;
    for (int candidate : qualities) {
        if (candidate <= 0) continue;
        QByteArray encoded;
        QBuffer buffer(&encoded);
        if (!buffer.open(QIODevice::WriteOnly)) continue;
        if (!image.save(&buffer, "JPEG", candidate)) continue;
        buffer.close();
        if (encoded.size() > kMaxPushedFrameBytes) continue;
        result->imageData = encoded;
        result->encoded = true;
        result->quality = candidate;
        return true;
    }
    return false;
}

void VisionService::registerPushFrame(const QString &sessionId, const QString &frameId,
                                     const ScreenGeometry &geometry, qint64 takenAtMs,
                                     const QString &layoutVersion) {
    if (sessionId.isEmpty() || frameId.isEmpty()) return;
    PushFrameGeometry frame;
    frame.frameId = frameId;
    frame.geometry = geometry;
    frame.layoutVersion = layoutVersion.isEmpty() ? currentLayoutVersion() : layoutVersion;
    frame.takenAtMs = takenAtMs;
    pushGeometries_.remember(sessionId, frame);
}

void VisionService::forgetSession(const QString &sessionId) {
    controls_.forgetSession(sessionId);
    windowFiles_.forgetSession(sessionId);
    store_.forgetSession(sessionId);
    pushGeometries_.forgetSession(sessionId);
}

void VisionService::forgetAll() {
    controls_.forgetAll();
    windowFiles_.forgetAll();
    store_.forgetAll();
    pushGeometries_.clearAll();
    lastPushThumbnail_ = QImage();
}

}  // namespace yiuk::vision

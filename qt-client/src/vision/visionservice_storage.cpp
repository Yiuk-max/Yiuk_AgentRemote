#include "failure.h"
#include "visionservice.h"

#include "apppaths.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QtMath>

namespace yiuk::vision {

namespace {

// 判断裁剪块里 alpha 是否有变化。全 0 / 全 255 的 alpha（如 GDI 抓屏）不算"有 alpha"，
// 此时改用边缘颜色法收缩，而不是拿一个空的 alpha 包围盒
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

// 裁剪区内四边像素里出现最多的颜色（精确 RGB）。1×1 时就是那一个像素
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

// 把裁剪区收缩到非背景包围盒。image 是整张快照，rect 是待收缩的裁剪区（截图坐标）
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

// 模板目录内的索引：只放元数据，用来做配额统计与尺寸/缩放查询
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

// 原子写：先写临时文件再改名，崩在中间也不会留下半个模板或半个 index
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
    // 与截图同一个根：程序目录 data\templates（绿色版），不可写时回退用户目录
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
    // 只认"最近一张"：旧截图的像素已经放掉，绝不能拿现在的画面顶替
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
    // auto_tighten：先把裁剪区收缩到非背景包围盒，之后所有尺寸/配额判断都按收缩后的图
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

    // 配额：数目与总量都要挡，且拒绝要明确（不静默删别人的模板）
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

    // 记录来源缩放：模板是在这张截图坐标系里裁的，之后按同一缩放匹配才有意义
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
        // 索引写不进去就把刚写的 PNG 删掉，别留一个没人登记的孤儿文件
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
    // id 只允许 12 位小写 hex：这既是格式校验，也是路径穿越防线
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
    // 只允许删截图目录里的文件：这条能力不能被用来删用户的任意文件
    const QString canonical = QFileInfo(path).canonicalFilePath();
    const QString allowedRoot = QFileInfo(screenshotsDirectory()).canonicalFilePath();
    if (canonical.isEmpty() || allowedRoot.isEmpty() || !canonical.startsWith(allowedRoot + QLatin1Char('/')))
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                    QStringLiteral("path 不在客户端截图目录内，拒绝删除"));

    // 元数据保留：screenshot_id 依然可以作为坐标基准，只是没有图片了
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
            // 推流帧：只认最近窗口内、且桌面布局未变化的几何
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
    // 截图可能是缩放后的（max_width），屏幕坐标必须按输出尺寸等比换回物理像素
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

    // 非阻塞尝试设备门：Agent 正在抓屏/输入时直接放弃本拍，推送永远让路
    // 布局检查与清空必须在持有设备门之后执行：布局版本与快照/模板状态都不是线程安全的，
    // 普通 captureLocked 同样在这把门下读写它们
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

    // JPEG 编码在内存完成，不落盘。超过平台单帧上限时逐级降质量，仍超则丢弃本帧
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

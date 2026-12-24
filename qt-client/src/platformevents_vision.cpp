#include "mainwindow.h"

#include "browser/browserclient.h"
#include "nativeops.h"
#include "vision/framework.h"
#include "vision/requestparser.h"
#include "vision/visionservice.h"

#include <QJsonArray>
#include <QImage>
#include <QFileInfo>

namespace {

bool browserProcess(const QString &name) {
    const QString executable = QFileInfo(name).fileName().toLower();
    return executable == QLatin1String("chrome.exe") || executable == QLatin1String("msedge.exe") ||
           executable == QLatin1String("chromium.exe") || executable == QLatin1String("brave.exe");
}

bool browserSnapshotForText(yiuk::browser::BrowserClient *browser, const QString &sessionId,
                            const QJsonObject &arguments, const std::atomic_bool *cancelled,
                            QJsonObject *snapshot) {
    if (!browser || !browser->hasSession(sessionId)) return false;
    const QString text = arguments.value(QStringLiteral("text")).toString().trimmed();
    if (text.isEmpty()) return false;
    QJsonObject query{{QStringLiteral("query"), text}, {QStringLiteral("limit"), 100},
                      {QStringLiteral("require_focused_target"), true}};
    const QString match = arguments.value(QStringLiteral("match")).toString();
    if (!match.isEmpty()) query.insert(QStringLiteral("match"), match);
    const QString role = arguments.value(QStringLiteral("control_type")).toString().trimmed().toLower();
    if (!role.isEmpty()) query.insert(QStringLiteral("role"), role);
    QString code, message;
    if (!browser->snapshot(sessionId, query, cancelled, snapshot, &code, &message)) return false;
    const bool found = snapshot->value(QStringLiteral("count")).toInt() > 0;
    if (!found)
        browser->discardSnapshot(sessionId, snapshot->value(QStringLiteral("snapshot_id")).toString());
    return found;
}

// template_id 在解析阶段只带 id；这里用 VisionService 把像素读出来。
// 格式校验、路径穿越、缺失与损坏的判定都在 VisionService::loadTemplate 里（唯一入口）。
bool resolveTemplate(yiuk::vision::VisionService *vision, yiuk::vision::LocateRequest *request, QString *code,
                     QString *message) {
    if (request->locate.templateId.isEmpty()) return true;
    QImage needle;
    if (!vision->loadTemplate(request->locate.templateId, &needle, code, message)) return false;
    request->locate.needle = needle;
    request->locate.useImage = true;
    return true;
}
}  // namespace

// 原生操作 vision.find：UIA 文本定位 / OpenCV 图像模板匹配（P3）。
//
// 参数解析全在 yiuk::vision::buildLocateRequest（与互操作程序共用一份），
// "确保坐标基准 -> 查找 -> 换算成截图坐标" 在 VisionService 里。
QJsonObject MainWindow::runVisionFind(const QString &sessionId, const QJsonObject &arguments,
                                      const std::atomic_bool *cancelled) {
    QJsonObject routedArguments = arguments;
    const bool textTarget = !arguments.value(QStringLiteral("text")).toString().trimmed().isEmpty();
    const QString requestedSource = arguments.value(QStringLiteral("source")).toString().trimmed().toLower();
    const bool routeDefault = requestedSource.isEmpty() || requestedSource == QLatin1String("auto");
    const QString process = yiuk::vision::foregroundProcessName();
    const QString mode = textTarget && routeDefault ? yiuk::vision::applicationInteractionMode(process)
                                                    : QStringLiteral("auto");
    if (textTarget && mode == QLatin1String("pixel"))
        return NativeOperationDispatcher::envelopeOk(
            QJsonObject{{QStringLiteral("pixel_fallback"), true}, {QStringLiteral("pixel_only"), true}});
    if (textTarget && routeDefault && (mode == QLatin1String("auto") || mode == QLatin1String("structured")) &&
        arguments.value(QStringLiteral("region")).isUndefined() && browserProcess(process)) {
        QJsonObject snapshot;
        if (browserSnapshotForText(browser, sessionId, arguments, cancelled, &snapshot))
            return NativeOperationDispatcher::envelopeOk(
                QJsonObject{{QStringLiteral("browser_snapshot"), snapshot}});
    }
    if (textTarget && mode == QLatin1String("visual"))
        routedArguments.insert(QStringLiteral("source"), QStringLiteral("ocr"));
    else if (textTarget && mode == QLatin1String("structured"))
        routedArguments.insert(QStringLiteral("source"), QStringLiteral("uia"));

    yiuk::vision::LocateRequest request;
    QString code;
    QString message;
    if (!yiuk::vision::buildLocateRequest(routedArguments, &request, &code, &message) ||
        !resolveTemplate(vision, &request, &code, &message))
        return NativeOperationDispatcher::envelopeError(code, message, yiuk::vision::failureHint(code, QJsonObject()));

    QJsonObject data;
    const bool ok = request.locate.useImage
                        ? vision->matchImage(sessionId, request.locate.needle, request.image, cancelled, &data,
                                             &code, &message)
                        : vision->searchText(sessionId, request.text, cancelled, &data, &code, &message);
    if (!ok) {
        if (textTarget && (code == QLatin1String("UIA_UNAVAILABLE") ||
                           code == QLatin1String("OCR_UNAVAILABLE")))
            return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("pixel_fallback"), true}});
        const QString hint = code == QLatin1String("INVALID_ARGUMENT")
                                 ? QStringLiteral("减小模板尺寸，或把搜索范围限制在 region 内")
                                 : yiuk::vision::failureHint(code, data);
        // 失败现场必须跟着错误一起回：以前这里漏了 data，
        // 于是 find_on_screen 的 NOT_FOUND 到了 MCP 侧就只剩 code，matches/nearby_* 全丢。
        return NativeOperationDispatcher::envelopeError(code, message, hint, data);
    }
    if (data.value(QStringLiteral("matches")).toArray().isEmpty())
        data.insert(QStringLiteral("pixel_fallback"), true);
    return NativeOperationDispatcher::envelopeOk(data);
}

QJsonObject MainWindow::runVisionFindImage(const QString &sessionId, const QJsonObject &arguments,
                                           const std::atomic_bool *cancelled) {
    const QString name = arguments.value(QStringLiteral("template_name")).toString();
    const QJsonArray regionArray = arguments.value(QStringLiteral("region")).toArray();
    if (regionArray.size() != 0 && regionArray.size() != 4)
        return NativeOperationDispatcher::envelopeError(
            QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 必须是四个整数或省略"));
    QRect region;
    if (regionArray.size() == 4) {
        region = QRect(regionArray.at(0).toInt(), regionArray.at(1).toInt(),
                       regionArray.at(2).toInt() - regionArray.at(0).toInt(),
                       regionArray.at(3).toInt() - regionArray.at(1).toInt());
    }
    QJsonObject data;
    QString code, message;
    if (!vision->findImage(sessionId, name, region, cancelled, &data, &code, &message))
        return NativeOperationDispatcher::envelopeError(code, message,
                                                        yiuk::vision::failureHint(code, data), data);
    return NativeOperationDispatcher::envelopeOk(data);
}

// 原生操作 vision.click_target：客户端内 find -> pick -> click 一笔事务（P4）。
//
// 与"find 完再 click"相比，关键差别是每轮都持设备门：定位用的那一帧就是点击的
// 坐标基准，中间不会插进别的会话抓屏或抢鼠标。找不到 / 歧义 / 取消时一个 down 都不发。
QJsonObject MainWindow::runVisionClickTarget(const QString &sessionId, const QJsonObject &arguments,
                                            const std::atomic_bool *cancelled) {
    const bool textTarget = !arguments.value(QStringLiteral("text")).toString().trimmed().isEmpty();
    const QString requestedSource = arguments.value(QStringLiteral("source")).toString().trimmed().toLower();
    const QString mode = textTarget && (requestedSource.isEmpty() || requestedSource == QLatin1String("auto"))
                             ? yiuk::vision::applicationInteractionMode(yiuk::vision::foregroundProcessName())
                             : QStringLiteral("auto");
    if (textTarget && mode == QLatin1String("pixel"))
        return NativeOperationDispatcher::envelopeError(
            QStringLiteral("PIXEL_ROUTE_REQUIRED"), QStringLiteral("请先查看当前画面，再按截图坐标操作"),
            QStringLiteral("调用 screenshot 查看当前画面，然后使用 click 并传入截图中的坐标和 screenshot_id。"));

    QJsonObject routedArguments = arguments;
    if (textTarget && mode == QLatin1String("visual"))
        routedArguments.insert(QStringLiteral("source"), QStringLiteral("ocr"));
    else if (textTarget && mode == QLatin1String("structured"))
        routedArguments.insert(QStringLiteral("source"), QStringLiteral("uia"));

    yiuk::vision::ClickTargetOptions options;
    QString code;
    QString message;
    if (!yiuk::vision::buildClickTargetOptions(routedArguments, &options, &code, &message))
        return NativeOperationDispatcher::envelopeError(code, message, yiuk::vision::failureHint(code, QJsonObject()));

    QJsonObject data;
    if (!vision->clickTarget(sessionId, options, cancelled, &data, &code, &message)) {
        // data 里带着现场（候选、得分、阈值）：失败也是信息，不是"什么都没发生"。
        return NativeOperationDispatcher::envelopeError(code, message, yiuk::vision::failureHint(code, data), data);
    }
    return NativeOperationDispatcher::envelopeOk(data);
}

// 原生操作 vision.save_template：从**最近一张快照保留的像素**裁剪模板并存盘。
//
// 与 find 的图像分支共享同一份 template_id 语义：这里的产物直接可以被
// find_on_screen / click_target 的 template_id 引用，省掉每次上传图片。
QJsonObject MainWindow::runVisionSaveTemplate(const QString &sessionId, const QJsonObject &arguments,
                                              const std::atomic_bool *) {
    const auto envelopeError = [](const QString &code, const QString &message, const QString &hint = QString()) {
        return NativeOperationDispatcher::envelopeError(code, message, hint);
    };
    const QJsonArray regionArray = arguments.value(QStringLiteral("region")).toArray();
    if (regionArray.size() != 4)
        return envelopeError(QStringLiteral("INVALID_ARGUMENT"),
                             QStringLiteral("region 必须是 [left,top,right,bottom] 四个整数"));
    const QRect region(regionArray.at(0).toInt(), regionArray.at(1).toInt(),
                       regionArray.at(2).toInt() - regionArray.at(0).toInt(),
                       regionArray.at(3).toInt() - regionArray.at(1).toInt());
    if (region.width() <= 0 || region.height() <= 0)
        return envelopeError(QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 必须有正面积"));

    yiuk::vision::TemplateOutcome outcome;
    QString code;
    QString message;
    const bool autoTighten = arguments.value(QStringLiteral("auto_tighten")).toBool(false);
    const QString name = arguments.value(QStringLiteral("template_name")).toString();
    if (!vision->saveTemplate(sessionId, arguments.value(QStringLiteral("screenshot_id")).toString(), region,
                              autoTighten, name, &outcome, &code, &message)) {
        QString hint;
        if (code == QLatin1String("STALE_SCREENSHOT"))
            hint = QStringLiteral("重新 take_screenshot，模板只能从最近一帧裁剪");
        else if (code == QLatin1String("TEMPLATE_QUOTA_EXCEEDED"))
            hint = QStringLiteral("清理设备上的 data\templates 目录后重试");
        return NativeOperationDispatcher::envelopeError(code, message, hint);
    }

    QJsonObject data{
        {QStringLiteral("template_id"), outcome.templateId},
        {QStringLiteral("template_name"), outcome.templateName},
        {QStringLiteral("width"), outcome.width},
        {QStringLiteral("height"), outcome.height},
        {QStringLiteral("size_bytes"), static_cast<double>(outcome.sizeBytes)},
        {QStringLiteral("region"),
         QJsonArray{outcome.region.left(), outcome.region.top(), outcome.region.left() + outcome.region.width(),
                    outcome.region.top() + outcome.region.height()}},
        {QStringLiteral("original_region"),
         QJsonArray{outcome.originalRegion.left(), outcome.originalRegion.top(),
                    outcome.originalRegion.left() + outcome.originalRegion.width(),
                    outcome.originalRegion.top() + outcome.originalRegion.height()}},
        {QStringLiteral("tightened"), outcome.tightened},
    };
    return NativeOperationDispatcher::envelopeOk(data);
}

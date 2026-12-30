#include "mainwindow.h"

#include "browser/browserclient.h"
#include "input/inputcontroller.h"
#include "nativeops.h"
#include "vision/framework.h"
#include "vision/screengrab.h"
#include "vision/visionservice.h"
#include "watchdog.h"
#include "windowenum.h"

#include <QJsonArray>
#include <QJsonDocument>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// 视觉/输入类错误的下一步建议：不要只说"失败了"
QString nativeHintForCode(const QString &code) {
    if (code == QLatin1String("STALE_SCREENSHOT"))
        return QStringLiteral("重新 take_screenshot，并用新截图的坐标重试");
    if (code == QLatin1String("SCREENSHOT_REQUIRED"))
        return QStringLiteral("先调用 take_screenshot 建立坐标基准");
    if (code == QLatin1String("INPUT_FAILED") || code == QLatin1String("SCREENSHOT_FAILED"))
        return QStringLiteral("确认设备未锁屏、没有停留在 UAC 安全桌面");
    return QString();
}

QJsonObject inputFailureEnvelope(const QString &error, const std::atomic_bool *cancelled) {
    const bool cancelledByCaller = cancelled != nullptr && cancelled->load();
    return NativeOperationDispatcher::envelopeError(
        cancelledByCaller ? QStringLiteral("CANCELLED") : QStringLiteral("INPUT_FAILED"), error,
        nativeHintForCode(QStringLiteral("INPUT_FAILED")));
}

QJsonObject visionFailure(const QString &code, const QString &message) {
    return NativeOperationDispatcher::envelopeError(code, message, nativeHintForCode(code));
}

}  // namespace


void MainWindow::setupNativeOperations() {
    if (nativeOps) return;
    nativeOps = new NativeOperationDispatcher(this);
    // 所有抓屏/视觉重操作都走同一个 VisionService：会话级互斥、500ms 最小间隔、
    // 统一 screenshot_id 与临时文件生命周期，不允许另建一套坐标基准
    if (!vision) vision = new yiuk::vision::VisionService(this);
    if (!browser) browser = new yiuk::browser::BrowserClient;

    // screen.capture：支持 max_width 缩放与 PNG/JPEG 落盘，但**仍然不回图片本体**：
    // 图片走既有的文件下载通路
    nativeOps->registerOperation(
        QStringLiteral("screen.capture"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            yiuk::vision::CaptureOptions options;
            const QJsonValue maxWidth = arguments.value(QStringLiteral("max_width"));
            if (maxWidth.isDouble()) options.maxWidth = maxWidth.toInt();
            options.maxWidth = qBound(0, options.maxWidth, yiuk::vision::VisionService::kMaxOutputWidth);
            const QString format = arguments.value(QStringLiteral("format")).toString();
            if (!format.isEmpty()) options.format = format;
            // save 显式给 false 时只回几何（视觉查找不需要图片时用）
            options.saveToDisk = arguments.value(QStringLiteral("save")).toBool(true);
            options.modelCapture = arguments.value(QStringLiteral("model")).toBool(false);
            options.marks = arguments.value(QStringLiteral("marks")).toBool(false);
            const QJsonValue quality = arguments.value(QStringLiteral("jpeg_quality"));
            if (quality.isDouble()) options.jpegQuality = quality.toInt();
            // region（截图坐标，右下开区间）+ scale：局部裁剪与放大。region 非空时忽略 max_width
            const QJsonArray regionArray = arguments.value(QStringLiteral("region")).toArray();
            if (regionArray.size() == 4) {
                options.hasRegion = true;
                options.region = QRect(regionArray.at(0).toInt(), regionArray.at(1).toInt(),
                                       regionArray.at(2).toInt() - regionArray.at(0).toInt(),
                                       regionArray.at(3).toInt() - regionArray.at(1).toInt());
            }
            double scale = 1.0;
            const QJsonValue scaleValue = arguments.value(QStringLiteral("scale"));
            if (scaleValue.isDouble()) scale = qBound(0.1, scaleValue.toDouble(), 4.0);
            options.scale = scale;

            yiuk::vision::CaptureOutcome outcome;
            QString code;
            QString message;
            if (!vision->capture(sessionId, options, cancelled, &outcome, &code, &message)) {
                const QString hint = code == QLatin1String("SCREENSHOT_FAILED")
                                         ? QStringLiteral("确认设备未锁屏、没有停留在 UAC 安全桌面")
                                         : QString();
                return NativeOperationDispatcher::envelopeError(code, message, hint);
            }

            QJsonObject data = yiuk::vision::geometryToJson(outcome.geometry);
            data.insert(QStringLiteral("captured"), true);
            data.insert(QStringLiteral("screenshot_id"), outcome.screenshotId);
            data.insert(QStringLiteral("layout_version"), outcome.layoutVersion);
            data.insert(QStringLiteral("format"),
                        options.format.compare(QLatin1String("jpeg"), Qt::CaseInsensitive) == 0
                            || options.format.compare(QLatin1String("jpg"), Qt::CaseInsensitive) == 0
                            ? QStringLiteral("jpeg")
                            : QStringLiteral("png"));
            data.insert(QStringLiteral("size_bytes"), static_cast<double>(outcome.sizeBytes));
            if (options.marks) {
                data.insert(QStringLiteral("marks"), true);
                data.insert(QStringLiteral("marked_count"), outcome.marks.value(QStringLiteral("marked_count")));
                data.insert(QStringLiteral("uia_available"), outcome.marks.value(QStringLiteral("uia_available")));
                data.insert(QStringLiteral("mark_source"), outcome.marks.value(QStringLiteral("mark_source")));
                if (outcome.marks.contains(QStringLiteral("marks_list")))
                    data.insert(QStringLiteral("marks_list"), outcome.marks.value(QStringLiteral("marks_list")));
            }
            // 只有落盘后才有 path；没有 path 时调用方不能下载图片，只能用几何
            if (!outcome.filePath.isEmpty()) data.insert(QStringLiteral("path"), outcome.filePath);
            return NativeOperationDispatcher::envelopeOk(data);
        });

    const auto registerWait = [this](const QString &operation, bool stable) {
        nativeOps->registerOperation(operation,
            [this, stable](const QString &sessionId, const QJsonObject &arguments,
                           const std::atomic_bool *cancelled) {
                const QJsonArray regionArray = arguments.value(QStringLiteral("region")).toArray();
                if (regionArray.size() != 4)
                    return NativeOperationDispatcher::envelopeError(
                        QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 必须是四个整数"));
                const QRect region(regionArray.at(0).toInt(), regionArray.at(1).toInt(),
                                   regionArray.at(2).toInt() - regionArray.at(0).toInt(),
                                   regionArray.at(3).toInt() - regionArray.at(1).toInt());
                const int timeout = qBound(1, arguments.value(QStringLiteral("timeout_seconds")).toInt(10), 25);
                QJsonObject data;
                QString code, message;
                const bool ok = stable
                    ? vision->waitUntilStable(sessionId, region, timeout, cancelled, &data, &code, &message)
                    : vision->waitForChange(sessionId, region, timeout, cancelled, &data, &code, &message);
                if (!ok) return visionFailure(code, message);
                return NativeOperationDispatcher::envelopeOk(data);
            });
    };
    registerWait(QStringLiteral("vision.wait_change"), false);
    registerWait(QStringLiteral("vision.wait_stable"), true);

    nativeOps->registerOperation(
        QStringLiteral("vision.read_color"),
        [this](const QString &sessionId, const QJsonObject &arguments,
               const std::atomic_bool *cancelled) {
            QJsonObject data;
            QString code, message;
            if (!vision->readColor(sessionId, arguments.value(QStringLiteral("x")).toInt(),
                                   arguments.value(QStringLiteral("y")).toInt(),
                                   arguments.value(QStringLiteral("screenshot_id")).toString(),
                                   cancelled, &data, &code, &message))
                return visionFailure(code, message);
            return NativeOperationDispatcher::envelopeOk(data);
        });

    nativeOps->registerOperation(
        QStringLiteral("vision.read_progress"),
        [this](const QString &sessionId, const QJsonObject &arguments,
               const std::atomic_bool *cancelled) {
            const QJsonArray regionArray = arguments.value(QStringLiteral("region")).toArray();
            if (regionArray.size() != 4)
                return NativeOperationDispatcher::envelopeError(
                    QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("region 必须是四个整数"));
            const QRect region(regionArray.at(0).toInt(), regionArray.at(1).toInt(),
                               regionArray.at(2).toInt() - regionArray.at(0).toInt(),
                               regionArray.at(3).toInt() - regionArray.at(1).toInt());
            QJsonObject data;
            QString code, message;
            if (!vision->readProgress(sessionId, region,
                                      arguments.value(QStringLiteral("orientation")).toString(),
                                      cancelled, &data, &code, &message))
                return visionFailure(code, message);
            return NativeOperationDispatcher::envelopeOk(data);
        });

    // input.click：截图坐标 -> 物理坐标 -> 原生点击，可选点击前后的局部变化采样
    // 具体流程在 VisionService::clickWithOptions，互操作程序也调同一份
    nativeOps->registerOperation(
        QStringLiteral("input.click"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            QString button = arguments.value(QStringLiteral("button")).toString();
            if (button.isEmpty()) button = QStringLiteral("left");
            const int settleMs = qMax(0, arguments.value(QStringLiteral("settle_ms")).toInt());
            QJsonObject data;
            QString code;
            QString message;
            if (!vision->clickWithOptions(sessionId, arguments.value(QStringLiteral("screenshot_id")).toString(),
                                          arguments.value(QStringLiteral("x")).toInt(),
                                          arguments.value(QStringLiteral("y")).toInt(), button,
                                          arguments.value(QStringLiteral("double")).toBool(),
                                          arguments.value(QStringLiteral("detect_change")).toBool(), settleMs,
                                          cancelled, &data, &code, &message))
                return visionFailure(code, message);
            return NativeOperationDispatcher::envelopeOk(data);
        });

    // input.move：duration_ms > 0 时按确定性 ease-in-out 分步移动（悬停菜单 / dock 需要中间 mousemove）
    nativeOps->registerOperation(
        QStringLiteral("input.move"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            const int x = arguments.value(QStringLiteral("x")).toInt();
            const int y = arguments.value(QStringLiteral("y")).toInt();
            const QString screenshotId = arguments.value(QStringLiteral("screenshot_id")).toString();
            const int durationMs = qBound(0, arguments.value(QStringLiteral("duration_ms")).toInt(), 2000);
            const int settleMs = qBound(0, arguments.value(QStringLiteral("settle_ms")).toInt(), 2000);

            QString code;
            QString message;
            yiuk::vision::VisionService::DeviceLock deviceLock(*vision, cancelled, &code, &message);
            if (!deviceLock.held())
                return NativeOperationDispatcher::envelopeError(code, message);

            int screenX = 0;
            int screenY = 0;
            if (!vision->toScreenPoint(sessionId, screenshotId, x, y, &screenX, &screenY, &code, &message))
                return visionFailure(code, message);

            const QString foreground = yiuk::input::foregroundTitle();
            QString error;
            if (!yiuk::input::move(screenX, screenY, durationMs, cancelled, &error)) {
                return inputFailureEnvelope(error, cancelled);
            }
            if (settleMs > 0 && !yiuk::input::waitCancellable(settleMs, cancelled))
                return NativeOperationDispatcher::envelopeError(QStringLiteral("CANCELLED"),
                                                               QStringLiteral("操作已被取消"));

            QJsonObject data{
                {QStringLiteral("x"), x},
                {QStringLiteral("y"), y},
                {QStringLiteral("screen_x"), screenX},
                {QStringLiteral("screen_y"), screenY},
                {QStringLiteral("duration_ms"), durationMs},
                {QStringLiteral("settle_ms"), settleMs},
                {QStringLiteral("foreground_title"), foreground},
            };
            return NativeOperationDispatcher::envelopeOk(data);
        });

    // input.keys：原生按键。parseKeyChord 已在 Go 侧把 chord 解析成 VK 码数组，
    // 这里直接按 modify→主键→反向抬起发送，不在设备端重复解析规则
    nativeOps->registerOperation(
        QStringLiteral("input.keys"),
        [](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            Q_UNUSED(sessionId)
            const QJsonArray keys = arguments.value(QStringLiteral("keys")).toArray();
            if (keys.isEmpty() || keys.size() > 64)
                return NativeOperationDispatcher::envelopeError(
                    QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("keys 必须是非空的 VK 码数组"));
            QVector<int> vks;
            vks.reserve(keys.size());
            for (const QJsonValue &value : keys) {
                if (!value.isDouble())
                    return NativeOperationDispatcher::envelopeError(
                        QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("keys 数组必须都是整数"));
                const int vk = value.toInt();
                if (vk < 0 || vk > 255)
                    return NativeOperationDispatcher::envelopeError(
                        QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("VK 码必须在 0..255 之间"));
                vks.append(vk);
            }
            const int repeat = qBound(1, arguments.value(QStringLiteral("repeat")).toInt(1), 20);
            const int intervalMs = qBound(0, arguments.value(QStringLiteral("interval_ms")).toInt(60), 1000);

            const QString foreground = yiuk::input::foregroundTitle();
            QString error;
            if (!yiuk::input::keys(vks, repeat, intervalMs, cancelled, &error)) {
                return inputFailureEnvelope(error, cancelled);
            }
            return NativeOperationDispatcher::envelopeOk(QJsonObject{
                {QStringLiteral("sent"), true},
                {QStringLiteral("repeat"), repeat},
                {QStringLiteral("interval_ms"), intervalMs},
                {QStringLiteral("foreground_title"), foreground},
            });
        });

    // input.type：原生文本输入。method=type 用 KEYEVENTF_UNICODE 逐 UTF-16 单元发送
    // （换行 Shift+Enter，与脚本一致）；method=paste 走剪贴板 Ctrl+V 并恢复原文本
    nativeOps->registerOperation(
        QStringLiteral("input.type"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            const QString text = arguments.value(QStringLiteral("text")).toString();
            QString method = arguments.value(QStringLiteral("method")).toString();
            if (method.isEmpty()) method = QStringLiteral("type");
            if (method != QLatin1String("type") && method != QLatin1String("paste"))
                return NativeOperationDispatcher::envelopeError(
                    QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("method 只能是 type 或 paste"));
            const bool pressEnter = arguments.value(QStringLiteral("press_enter")).toBool();
            const QString expectedFocusName = arguments.value(QStringLiteral("expected_focus_name")).toString();
            const QString expectedAutomationId = arguments.value(QStringLiteral("expected_automation_id")).toString();
            if (expectedFocusName.size() > 200 || expectedAutomationId.size() > 256)
                return NativeOperationDispatcher::envelopeError("INVALID_ARGUMENT", "焦点控件标识过长");

            QJsonObject cdpBefore;
            bool cdpEditable = false;
            QString cdpCode, cdpMessage;
            if (browser->hasSession(sessionId) &&
                browser->focusedControl(sessionId, &cdpBefore, &cdpCode, &cdpMessage, cancelled))
                cdpEditable = cdpBefore.value(QStringLiteral("editable")).toBool(false) &&
                              !cdpBefore.value(QStringLiteral("password")).toBool(false);
            const QString focusedName = cdpBefore.value(QStringLiteral("name")).toString();
            const QString focusedAutomationId = cdpBefore.value(QStringLiteral("automation_id")).toString();
            if (cdpEditable && ((!expectedFocusName.isEmpty() &&
                    !focusedName.contains(expectedFocusName, Qt::CaseInsensitive)) ||
                    (!expectedAutomationId.isEmpty() && focusedAutomationId != expectedAutomationId))) {
                return NativeOperationDispatcher::envelopeError(QStringLiteral("FOCUS_MISMATCH"),
                    QStringLiteral("当前 Chromium 聚焦控件与请求目标不匹配；未发送文本"), {},
                    QJsonObject{{"sent", false}, {"focus_checked", true},
                                {"focused_name", focusedName},
                                {"focused_role", cdpBefore.value(QStringLiteral("role")).toString()},
                                {"focused_automation_id", focusedAutomationId}});
            }

            const QString foreground = yiuk::input::foregroundTitle();
            QString error;
            yiuk::input::TextInputResult typed;
            if (!yiuk::input::typeText(text, method, pressEnter,
                                       cdpEditable ? QString() : expectedFocusName,
                                       cdpEditable ? QString() : expectedAutomationId,
                                       cancelled, &typed, &error)) {
                return inputFailureEnvelope(error, cancelled);
            }
            QJsonObject result{
                {QStringLiteral("method"), method},
                {QStringLiteral("press_enter"), pressEnter},
                {QStringLiteral("foreground_title"), foreground},
                {QStringLiteral("sent"), typed.sent},
                {QStringLiteral("focus_checked"), typed.focusChecked},
                {QStringLiteral("focus_mismatch"), typed.focusMismatch},
                {QStringLiteral("focused_name"), typed.focusName},
                {QStringLiteral("focused_role"), typed.focusRole},
                {QStringLiteral("focused_automation_id"), typed.focusAutomationId},
                {QStringLiteral("focus_changed"), typed.focusChanged},
                {QStringLiteral("value_readable"), typed.valueReadable},
                {QStringLiteral("value_verified"), typed.valueVerified},
                {QStringLiteral("value_readback"), typed.valueReadback},
            };
            if (cdpEditable) {
                QJsonObject cdpAfter;
                QString verifyCode, verifyMessage;
                const bool readAfter = browser->focusedControl(sessionId, &cdpAfter, &verifyCode, &verifyMessage, cancelled) &&
                                       cdpAfter.value(QStringLiteral("editable")).toBool(false) &&
                                       !cdpAfter.value(QStringLiteral("password")).toBool(false);
                QString normalized = text;
                normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
                normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
                const QString readback = readAfter ? cdpAfter.value(QStringLiteral("value")).toString() : QString();
                const bool readable = readAfter && cdpAfter.value(QStringLiteral("value_readable")).toBool(false) &&
                                      readback.size() <= 4000;
                const QString finalName = readAfter ? cdpAfter.value(QStringLiteral("name")).toString() : focusedName;
                const QString finalRole = readAfter ? cdpAfter.value(QStringLiteral("role")).toString() :
                                                      cdpBefore.value(QStringLiteral("role")).toString();
                const QString finalAutomationId = readAfter ? cdpAfter.value(QStringLiteral("automation_id")).toString() :
                                                             focusedAutomationId;
                result.insert(QStringLiteral("focus_checked"), true);
                result.insert(QStringLiteral("focused_name"), finalName);
                result.insert(QStringLiteral("focused_role"), finalRole);
                result.insert(QStringLiteral("focused_automation_id"), finalAutomationId);
                result.insert(QStringLiteral("focus_changed"), focusedName != finalName ||
                              focusedAutomationId != finalAutomationId ||
                              cdpBefore.value(QStringLiteral("role")).toString() != finalRole);
                result.insert(QStringLiteral("value_readable"), readable);
                result.insert(QStringLiteral("value_readback"), readable ? readback.left(4000) : QString());
                result.insert(QStringLiteral("value_verified"), readable && !normalized.isEmpty() && readback.contains(normalized));
            }
            return NativeOperationDispatcher::envelopeOk(result);
        });

    // vision.find：UIA 文本定位 / OpenCV 模板匹配。坐标以最近一张截图为准，返回里的
    // screenshot_id 可以直接交给 click 或 drag
    nativeOps->registerOperation(
        QStringLiteral("vision.find"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            return runVisionFind(sessionId, arguments, cancelled);
        });

    nativeOps->registerOperation(
        QStringLiteral("vision.find_image"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            return runVisionFindImage(sessionId, arguments, cancelled);
        });

    // vision.click_target：客户端内 find -> pick -> click 一笔事务（全程持设备门）
    // 找不到 / 歧义 / 取消时一个 down 都不发，失败信封里带候选供 Agent 换参数
    nativeOps->registerOperation(
        QStringLiteral("vision.click_target"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            return runVisionClickTarget(sessionId, arguments, cancelled);
        });

    // vision.save_template：从最近一张快照保留的像素裁剪模板（find 可以按 template_id 引用）
    nativeOps->registerOperation(
        QStringLiteral("vision.save_template"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            return runVisionSaveTemplate(sessionId, arguments, cancelled);
        });

    // input.drag：按住左键沿确定性路径拖动（窗口、滑块、拖拽排序）
    // 起终点都用截图坐标；按键抬起由 input::drag 的 guard 保证
    nativeOps->registerOperation(
        QStringLiteral("input.drag"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            const QString screenshotId = arguments.value(QStringLiteral("screenshot_id")).toString();
            const QJsonArray from = arguments.value(QStringLiteral("from")).toArray();
            const QJsonArray to = arguments.value(QStringLiteral("to")).toArray();
            if (from.size() != 2 || to.size() != 2)
                return NativeOperationDispatcher::envelopeError(QStringLiteral("INVALID_ARGUMENT"),
                                                               QStringLiteral("from 与 to 必须是 [x,y] 两个整数"));
            const int durationMs = qBound(50, arguments.value(QStringLiteral("duration_ms")).toInt(400), 5000);
            const int holdMs = qBound(0, arguments.value(QStringLiteral("hold_ms")).toInt(50), 1000);

            QString code;
            QString message;
            // 拖动会在中途持续占用鼠标，必须与抓屏/点击共用设备门
            yiuk::vision::VisionService::DeviceLock deviceLock(*vision, cancelled, &code, &message);
            if (!deviceLock.held()) return NativeOperationDispatcher::envelopeError(code, message);

            int screenFromX = 0;
            int screenFromY = 0;
            int screenToX = 0;
            int screenToY = 0;
            if (!vision->toScreenPoint(sessionId, screenshotId, from.at(0).toInt(), from.at(1).toInt(),
                                       &screenFromX, &screenFromY, &code, &message))
                return visionFailure(code, message);
            if (!vision->toScreenPoint(sessionId, screenshotId, to.at(0).toInt(), to.at(1).toInt(), &screenToX,
                                       &screenToY, &code, &message))
                return visionFailure(code, message);

            QString error;
            if (!yiuk::input::drag(screenFromX, screenFromY, screenToX, screenToY, durationMs, holdMs, cancelled,
                                   &error)) {
                return inputFailureEnvelope(error, cancelled);
            }
            return NativeOperationDispatcher::envelopeOk(QJsonObject{
                {QStringLiteral("from"), QJsonArray{from.at(0).toInt(), from.at(1).toInt()}},
                {QStringLiteral("to"), QJsonArray{to.at(0).toInt(), to.at(1).toInt()}},
                {QStringLiteral("screen_from"), QJsonArray{screenFromX, screenFromY}},
                {QStringLiteral("screen_to"), QJsonArray{screenToX, screenToY}},
                {QStringLiteral("duration_ms"), durationMs},
                {QStringLiteral("hold_ms"), holdMs},
                {QStringLiteral("released"), true},
            });
        });

    // screen.release：MCP 下载完截图后让设备删掉临时文件。只删截图目录内的文件；
    // 快照元数据保留，screenshot_id 仍然可以作为坐标基准
    nativeOps->registerOperation(
        QStringLiteral("screen.release"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *) {
            const QString path = arguments.value(QStringLiteral("path")).toString();
            QString code;
            QString message;
            if (!vision->releaseScreenshotFile(sessionId, path, &code, &message))
                return NativeOperationDispatcher::envelopeError(code, message);
            return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("released"), true}});
        });

    // All calls use the same session-bound references and device gate
    const auto registerControls = [this](const QString &operation, auto handler) {
        nativeOps->registerOperation(operation,
            [this, handler, operation](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
                QString code, message;
                QJsonObject data;
                yiuk::vision::VisionService::DeviceLock lock(*vision, cancelled, &code, &message);
                if (!lock.held()) return NativeOperationDispatcher::envelopeError(code, message, nativeHintForCode(code), data);

                const quintptr handle = arguments.value(QStringLiteral("handle")).toString().toULongLong();
                const quint32 pid = quint32(arguments.value(QStringLiteral("pid")).toInteger());
                const auto framework = yiuk::vision::detectWindowFramework(handle, pid);
                const bool cdpFramework = framework == yiuk::vision::WindowFramework::Chromium ||
                                          framework == yiuk::vision::WindowFramework::Electron ||
                                          framework == yiuk::vision::WindowFramework::Cef;
                if (operation == QLatin1String("window.inspect") && cdpFramework && browser->hasSession(sessionId) &&
                    !arguments.contains(QStringLiteral("automation_id")) && !arguments.contains(QStringLiteral("since"))) {
                    QJsonObject browserArgs = arguments;
                    browserArgs.remove(QStringLiteral("handle"));
                    browserArgs.remove(QStringLiteral("pid"));
                    browserArgs.remove(QStringLiteral("include_offscreen"));
#ifdef Q_OS_WIN
                    browserArgs.insert(QStringLiteral("require_focused_target"), !IsIconic(reinterpret_cast<HWND>(handle)));
#else
                    browserArgs.insert(QStringLiteral("require_focused_target"), true);
#endif
                    if (browser->snapshot(sessionId, browserArgs, cancelled, &data, &code, &message)) {
                        data.insert(QStringLiteral("handle"), arguments.value(QStringLiteral("handle")));
                        data.insert(QStringLiteral("pid"), qint64(pid));
                        data.insert(QStringLiteral("framework"), yiuk::vision::frameworkName(framework));
                        data.insert(QStringLiteral("uia_coordinate_space"), QStringLiteral("unknown"));
                        data.insert(QStringLiteral("compatibility"), QStringLiteral("uia-or-cdp"));
                        data.insert(QStringLiteral("pixel_fallback"), true);
                        return NativeOperationDispatcher::envelopeOk(data);
                    }
                    // A browser session may be connected to another profile/window. Preserve the
                    // established UIA path when no safe CDP target can be selected
                    code.clear();
                    message.clear();
                    data = QJsonObject();
                }
                if (operation == QLatin1String("window.act") && browser->hasSnapshot(sessionId,
                        arguments.value(QStringLiteral("snapshot_id")).toString())) {
                    QJsonObject browserArgs = arguments;
                    const QString requestedAction = browserArgs.value(QStringLiteral("action")).toString();
                    if (requestedAction == QLatin1String("invoke")) browserArgs.insert(QStringLiteral("action"), QStringLiteral("click"));
                    if (browser->act(sessionId, browserArgs, cancelled, &data, &code, &message)) {
                        data.insert(QStringLiteral("action"), requestedAction);
                        return NativeOperationDispatcher::envelopeOk(data);
                    }
                    return NativeOperationDispatcher::envelopeError(code, message, nativeHintForCode(code), data);
                }
                if (operation == QLatin1String("window.scroll") &&
                    browser->hasSnapshot(sessionId, arguments.value(QStringLiteral("snapshot_id")).toString())) {
                    if (arguments.contains(QStringLiteral("x")) || arguments.contains(QStringLiteral("y")))
                        return NativeOperationDispatcher::envelopeError(QStringLiteral("BROWSER_COORDINATE_SCROLL_UNSUPPORTED"),
                            QStringLiteral("CDP 页面滚动不接受窗口截图坐标；未执行滚动"));
                    if (browser->scroll(sessionId, arguments, cancelled, &data, &code, &message))
                        return NativeOperationDispatcher::envelopeOk(data);
                    return NativeOperationDispatcher::envelopeError(code, message, nativeHintForCode(code), data);
                }
                if (!(vision->controls().*handler)(sessionId, arguments, cancelled, &data, &code, &message))
                    return NativeOperationDispatcher::envelopeError(code, message, nativeHintForCode(code), data);
                return NativeOperationDispatcher::envelopeOk(data);
            });
    };
    registerControls(QStringLiteral("window.inspect"), &yiuk::vision::WindowControls::inspect);
    registerControls(QStringLiteral("window.act"), &yiuk::vision::WindowControls::act);
    registerControls(QStringLiteral("window.steps"), &yiuk::vision::WindowControls::runSteps);
    registerControls(QStringLiteral("window.manage"), &yiuk::vision::WindowControls::manage);
    registerControls(QStringLiteral("window.scroll"), &yiuk::vision::WindowControls::scroll);
    const auto registerBrowser = [this](const QString &operation, auto handler) {
        nativeOps->registerOperation(operation,
            [this, handler](const QString &session, const QJsonObject &arguments,
                            const std::atomic_bool *cancelled) {
                QString code, message;
                QJsonObject data;
                if (!(browser->*handler)(session, arguments, cancelled, &data, &code, &message))
                    return NativeOperationDispatcher::envelopeError(code, message);
                return NativeOperationDispatcher::envelopeOk(data);
            });
    };
    registerBrowser(QStringLiteral("browser.open"), &yiuk::browser::BrowserClient::open);
    registerBrowser(QStringLiteral("browser.targets"), &yiuk::browser::BrowserClient::targets);
    registerBrowser(QStringLiteral("browser.snapshot"), &yiuk::browser::BrowserClient::snapshot);
    registerBrowser(QStringLiteral("browser.act"), &yiuk::browser::BrowserClient::act);
    nativeOps->registerOperation(QStringLiteral("window.capture"),
        [this](const QString &session, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
            QJsonObject data;
            QString code, message;
            if (!vision->captureWindow(session, arguments, cancelled, &data, &code, &message))
                return visionFailure(code, message);
            return NativeOperationDispatcher::envelopeOk(data);
        });

    // window.list：枚举顶层窗口（句柄、标题、类名、进程、rect、状态）。只读，不碰桌面输入
    nativeOps->registerOperation(
        QStringLiteral("window.list"),
        [](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *) {
            Q_UNUSED(sessionId)
            const bool includeHidden = arguments.value(QStringLiteral("include_hidden")).toBool(false);
            const bool includeAuxiliary = arguments.value(QStringLiteral("include_auxiliary")).toBool(false);
            const int limit = qBound(1, arguments.value(QStringLiteral("limit")).toInt(200), 500);
            const QString processName = arguments.value(QStringLiteral("process_name")).toString();
            const QString title = arguments.value(QStringLiteral("title")).toString();
            if (processName.size() > 128 || title.size() > 200)
                return NativeOperationDispatcher::envelopeError("INVALID_ARGUMENT", "窗口过滤文本过长");
            return NativeOperationDispatcher::envelopeOk(yiuk::window::listTopLevelWindows(
                includeHidden, includeAuxiliary, limit, processName, title));
        });

    // window.at：把截图坐标换算成物理坐标后，用 WindowFromPoint 返回该点下的顶层窗口
    nativeOps->registerOperation(
        QStringLiteral("window.at"),
        [this](const QString &sessionId, const QJsonObject &arguments, const std::atomic_bool *) {
            const int x = arguments.value(QStringLiteral("x")).toInt();
            const int y = arguments.value(QStringLiteral("y")).toInt();
            const QString screenshotId = arguments.value(QStringLiteral("screenshot_id")).toString();
            QString code;
            QString message;
            int screenX = 0;
            int screenY = 0;
            if (!vision->toScreenPoint(sessionId, screenshotId, x, y, &screenX, &screenY, &code, &message))
                return visionFailure(code, message);
            QJsonObject window = yiuk::window::windowAtPoint(screenX, screenY);
            if (window.isEmpty())
                return NativeOperationDispatcher::envelopeError(
                    QStringLiteral("NOT_FOUND"), QStringLiteral("该坐标下没有窗口"),
                    QStringLiteral("换一个点，或用 list_windows 枚举后按 rect 定位"));
            window.insert(QStringLiteral("x"), x);
            window.insert(QStringLiteral("y"), y);
            window.insert(QStringLiteral("screen_x"), screenX);
            window.insert(QStringLiteral("screen_y"), screenY);
            window.insert(QStringLiteral("coordinate_space"), QStringLiteral("screen"));
            return NativeOperationDispatcher::envelopeOk(window);
        });

    connect(nativeOps, &NativeOperationDispatcher::activity, this,
            [this](const QString &sessionId, const QString &summary) {
        appendActivity(sessionId, summary, ActivityKind::Execute);
    });
    connect(nativeOps, &NativeOperationDispatcher::finished, this,
            [this](const QString &sessionId, const QString &requestId, const QString &status,
                   const QJsonObject &envelope) {
        // 只转发平台下发的原生请求
        if (!nativeRequestIds.remove(requestId)) return;
        if (status == QLatin1String("cancelled") || status == QLatin1String("timed_out")) {
            // 平台已经把任务当成"未确认"：只回报终态，不再发信封
            if (platform && platform->isConnected())
                platform->sendCommandResult(sessionId, requestId, status, QJsonValue(), true, false);
            refreshSessionsPage();
            return;
        }
        sendNativeEnvelope(sessionId, requestId, envelope);
    });
    connect(nativeOps, &NativeOperationDispatcher::workerStuck, this, &MainWindow::handleNativeWorkerStuck);
}

void MainWindow::handleNativeWorkerStuck(const QString &reason, const QString &operation, int stuckCount) {
    const bool gateBusy = vision && vision->deviceBusy();
    const QString fullReason = QStringLiteral("%1 gate_busy=%2").arg(reason, gateBusy ? QStringLiteral("1") : QStringLiteral("0"));
    ClientWatchdog::appendDiagnosticLog(
        QStringLiteral("native_worker_stuck"),
        QStringLiteral("op=%1 stuck=%2 %3").arg(operation).arg(stuckCount).arg(fullReason));
    if (watchdog) {
        watchdog->requestAutoRestart(fullReason);
    }
}

// sendNativeEnvelope 把业务信封写成一条 stdout 输出，再补终态
// 任务成功只表示"设备把操作跑完了"，业务失败（NOT_FOUND 等）在信封里
void MainWindow::sendNativeEnvelope(const QString &sessionId, const QString &requestId,
                                    const QJsonObject &envelope) {
    if (!platform || !platform->isConnected()) return;
    if (envelope.value("ok").toBool()) notifyScreenshotPushDemand();
    const QByteArray payload = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    const QString text = QString::fromUtf8(payload);
    const quint64 sequence = nextPlatformOutputSequenceByRequest.value(requestId, 1);
    nextPlatformOutputSequenceByRequest.insert(requestId, sequence + 1);
    platform->sendCommandOutput(sessionId, requestId, QStringLiteral("stdout"), text, sequence);
    platform->sendCommandResult(sessionId, requestId, QStringLiteral("succeeded"), QJsonValue(), true, false);
    nextPlatformOutputSequenceByRequest.remove(requestId);
    const auto data = envelope.value("data").toObject();
    const QString summary = data.contains("results")
        ? QStringLiteral("已完成 %1 步").arg(data.value("completed").toInt())
        : data.contains("elements") ? QStringLiteral("已读取 %1 个控件").arg(data.value("count").toInt()) : text.left(400);
    appendActivity(sessionId, QString("原生操作 %1 完成：%2").arg(requestId.left(8), summary), ActivityKind::Output);
    refreshSessionsPage();
    refreshActiveSessions();
}

void MainWindow::onPlatformNativeRequested(const QString &sessionId, const QString &requestId,
                                           const QString &operation, const QJsonObject &arguments,
                                           int timeoutSeconds) {
    if (requestId.isEmpty() || !nativeOps) return;
    if (nativeRequestIds.contains(requestId)) return;
    const QString sessionState = sessions.value(sessionId).value("status").toString();
    if (sessionState != QLatin1String("active") && sessionState != QLatin1String("approved")) {
        if (platform && platform->isConnected())
            platform->sendCommandResult(sessionId, requestId, QStringLiteral("cancelled"), QJsonValue(), true, false);
        return;
    }
    if (!nativeOps->supports(operation)) {
        // 平台侧白名单比客户端新（客户端未升级）：明确回 UNSUPPORTED_OPERATION，
        // 不静默丢弃，否则 Agent 只能等超时
        sendNativeEnvelope(sessionId, requestId,
                           NativeOperationDispatcher::envelopeError(
                               QStringLiteral("UNSUPPORTED_OPERATION"),
                               QStringLiteral("客户端未实现操作 %1").arg(operation),
                               QStringLiteral("升级 Qt 客户端到与平台相同的发布批次")));
        return;
    }
    nativeRequestIds.insert(requestId);
    appendActivity(sessionId, QString("Agent 请求原生操作 %1").arg(operation), ActivityKind::Execute);
    if (!nativeOps->start(sessionId, requestId, operation, arguments, timeoutSeconds)) {
        nativeRequestIds.remove(requestId);
        sendNativeEnvelope(sessionId, requestId,
                           NativeOperationDispatcher::envelopeError(
                               QStringLiteral("NATIVE_BUSY"), QStringLiteral("同名请求已在执行"),
                               QStringLiteral("等待上一个请求结束后重试")));
    }
}


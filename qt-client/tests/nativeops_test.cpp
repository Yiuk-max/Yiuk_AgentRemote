// 原生操作分发器的行为测试（控制台程序，不需要 GUI 交互）。
//
// 覆盖：能力列表、正常信封、未知操作、取消、超时、超大信封、抓屏几何。
// 这里直接实例化 NativeOperationDispatcher，不经过平台：协议那一层已经由
// Go 的 gateway/platformclient 测试覆盖，两边合起来才是完整链路。

#include "nativeops.h"
#include "input/inputcontroller.h"
#include "vision/screengrab.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonObject>
#include <QTimer>

#include <QThread>

#include <atomic>
#include <cstdio>
#include <functional>

namespace {

int failures = 0;

void check(bool condition, const QString &what) {
    if (condition) {
        std::printf("ok   %s\n", qPrintable(what));
        return;
    }
    ++failures;
    std::printf("FAIL %s\n", qPrintable(what));
}

struct Outcome {
    QString status;
    QJsonObject envelope;
    int completedCount = 0;
};

// runAndWait 启动一次操作并等待 finished()；返回结构化结果。
Outcome runAndWait(NativeOperationDispatcher &dispatcher, const QString &sessionId, const QString &requestId,
                   const QString &operation, const QJsonObject &arguments, int timeoutSeconds,
                   std::function<void()> whileRunning = {}) {
    Outcome outcome;
    QEventLoop loop;
    QObject::connect(&dispatcher, &NativeOperationDispatcher::finished, &loop,
                     [&](const QString &, const QString &finishedId, const QString &status, const QJsonObject &envelope) {
        if (finishedId != requestId) return;
        outcome.status = status;
        outcome.envelope = envelope;
        outcome.completedCount++;
        loop.quit();
    });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, [&]() {
        std::printf("FAIL %s: finished() never arrived\n", qPrintable(operation));
        ++failures;
        loop.quit();
    });
    guard.start(10000);

    if (!dispatcher.start(sessionId, requestId, operation, arguments, timeoutSeconds)) {
        std::printf("FAIL %s: start() refused\n", qPrintable(operation));
        ++failures;
        return outcome;
    }
    if (whileRunning) QTimer::singleShot(0, &loop, whileRunning);
    loop.exec();
    return outcome;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    NativeOperationDispatcher dispatcher;

    dispatcher.registerOperation(QStringLiteral("test.echo"),
                                 [](const QString &, const QJsonObject &arguments, const std::atomic_bool *) {
        return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("echo"), arguments}});
    });
    dispatcher.registerOperation(QStringLiteral("test.slow"),
                                 [](const QString &, const QJsonObject &arguments, const std::atomic_bool *cancelled) {
        const int totalMs = arguments.value(QStringLiteral("ms")).toInt(2000);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < totalMs) {
            if (cancelled && cancelled->load())
                return NativeOperationDispatcher::envelopeError(QStringLiteral("CANCELLED"),
                                                                QStringLiteral("handler stopped early"));
            QThread::msleep(10);
        }
        return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("slept"), totalMs}});
    });
    dispatcher.registerOperation(QStringLiteral("test.huge"),
                                 [](const QString &, const QJsonObject &, const std::atomic_bool *) {
        return NativeOperationDispatcher::envelopeOk(
            QJsonObject{{QStringLiteral("blob"), QString(40000, QLatin1Char('x'))}});
    });

    check(dispatcher.supports(QStringLiteral("test.echo")), QStringLiteral("supports() reports registered operation"));
    const QStringList capabilities = dispatcher.capabilities();
    check(capabilities.contains(QStringLiteral("test.echo")) &&
              capabilities.contains(QStringLiteral("test.slow")) &&
              capabilities.contains(QStringLiteral("test.huge")),
          QStringLiteral("capabilities() lists registered operations"));
    check(capabilities == QStringList(capabilities).mid(0) && capabilities.first() == QStringLiteral("test.echo"),
          QStringLiteral("capabilities() is sorted"));

    // 正常路径：参数原样进入信封。
    const Outcome echoed = runAndWait(dispatcher, "session-1", "req-echo", "test.echo",
                                      QJsonObject{{QStringLiteral("text"), QStringLiteral("收藏")}}, 5);
    check(echoed.status == QLatin1String("succeeded"), QStringLiteral("echo status is succeeded"));
    check(echoed.envelope.value(QStringLiteral("ok")).toBool(), QStringLiteral("echo envelope ok=true"));
    check(echoed.envelope.value(QStringLiteral("data")).toObject()
                  .value(QStringLiteral("echo")).toObject()
                  .value(QStringLiteral("text")).toString() == QStringLiteral("收藏"),
          QStringLiteral("echo data round-trips arguments"));

    // 未知操作：仍然要回复，而不是让平台等超时。
    const Outcome unknown = runAndWait(dispatcher, "session-1", "req-unknown", "vision.nope", QJsonObject{}, 5);
    check(unknown.envelope.value(QStringLiteral("code")).toString() == QLatin1String("UNSUPPORTED_OPERATION"),
          QStringLiteral("unknown operation returns UNSUPPORTED_OPERATION"));

    // 取消：处理器能看到标记并提前退出。
    const Outcome cancelled = runAndWait(dispatcher, "session-1", "req-cancel", "test.slow",
                                          QJsonObject{{QStringLiteral("ms"), 5000}}, 10,
                                          [&dispatcher]() { dispatcher.cancel("req-cancel"); });
    check(cancelled.status == QLatin1String("cancelled"), QStringLiteral("cancel status is cancelled"));
    check(cancelled.envelope.value(QStringLiteral("code")).toString() == QLatin1String("CANCELLED"),
          QStringLiteral("cancel envelope carries CANCELLED"));
    check(dispatcher.activeCount() == 0, QStringLiteral("no job leaks after cancel"));

    // 超时：处理器仍在跑，但调度器先结算。
    QElapsedTimer timeoutClock;
    timeoutClock.start();
    const Outcome timedOut = runAndWait(dispatcher, "session-1", "req-timeout", "test.slow",
                                        QJsonObject{{QStringLiteral("ms"), 3000}}, 1);
    check(timedOut.status == QLatin1String("timed_out"), QStringLiteral("timeout status is timed_out"));
    check(timedOut.envelope.value(QStringLiteral("code")).toString() == QLatin1String("NATIVE_TIMEOUT"),
          QStringLiteral("timeout envelope carries NATIVE_TIMEOUT"));
    check(timeoutClock.elapsed() < 2500, QStringLiteral("timeout fires near the deadline, not after the handler"));
    check(dispatcher.activeCount() == 0, QStringLiteral("no job leaks after timeout"));

    // 取消语义：等处理器收尾（最多 kCancelGraceMs）再回报，不提前宣称“已清理”。
    std::atomic_bool stubbornStarted{false};
    dispatcher.registerOperation(QStringLiteral("test.stubborn"),
                                 [&stubbornStarted](const QString &, const QJsonObject &arguments, const std::atomic_bool *) {
        stubbornStarted.store(true);
        // 故意不理会取消标记：模拟“正在做不可中断的收尾”（例如等鼠标抬起）。
        QThread::msleep(static_cast<unsigned long>(arguments.value(QStringLiteral("ms")).toInt()));
        return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("done"), true}});
    });
    const auto cancelOnceStarted = [&dispatcher, &stubbornStarted](const QString &requestId) {
        QElapsedTimer wait;
        wait.start();
        while (!stubbornStarted.load() && wait.elapsed() < 1000) QThread::msleep(5);
        dispatcher.cancel(requestId);
    };
    stubbornStarted.store(false);
    QElapsedTimer stubbornClock;
    stubbornClock.start();
    const Outcome late = runAndWait(dispatcher, "session-1", "req-late", "test.stubborn",
                                    QJsonObject{{QStringLiteral("ms"), 300}}, 10,
                                    [&cancelOnceStarted]() { cancelOnceStarted(QStringLiteral("req-late")); });
    check(late.status == QLatin1String("succeeded"),
          QStringLiteral("a handler that finished before the grace reports succeeded, not cancelled"));
    check(stubbornClock.elapsed() >= 250, QStringLiteral("cancel waits for the handler to clean up"));

    // 处理器超过收尾宽限期：这时才报 cancelled（不让操作者一直等）。
    stubbornStarted.store(false);
    QElapsedTimer graceClock;
    graceClock.start();
    const Outcome slow = runAndWait(dispatcher, "session-1", "req-grace", "test.stubborn",
                                    QJsonObject{{QStringLiteral("ms"), 3200}}, 10,
                                    [&cancelOnceStarted]() { cancelOnceStarted(QStringLiteral("req-grace")); });
    check(slow.status == QLatin1String("cancelled"),
          QStringLiteral("a handler that outlives the grace is reported as cancelled"));
    check(slow.envelope.value(QStringLiteral("code")).toString() == QLatin1String("CANCELLED"),
          QStringLiteral("grace-timeout envelope still carries CANCELLED"));
    check(graceClock.elapsed() >= NativeOperationDispatcher::kCancelGraceMs - 100 &&
              graceClock.elapsed() < 3200,
          QStringLiteral("the grace deadline is what bounds the cancel reply"));
    check(dispatcher.activeCount() == 0, QStringLiteral("no job leaks after the grace timeout"));

    // 超大信封：换成明确的错误，而不是发一个必然被截断的帧。
    const Outcome huge = runAndWait(dispatcher, "session-1", "req-huge", "test.huge", QJsonObject{}, 5);
    check(huge.envelope.value(QStringLiteral("code")).toString() == QLatin1String("NATIVE_RESULT_TOO_LARGE"),
          QStringLiteral("oversized envelope becomes NATIVE_RESULT_TOO_LARGE"));

    // 同一 request_id 重放：start() 直接拒绝，不会第二次执行。
    check(!dispatcher.start("session-1", "req-echo", "test.echo", QJsonObject{}, 5),
          QStringLiteral("duplicate request id is refused by start()"));

    // 抓屏：真实桌面几何可用（无桌面会话时降级为警告，不判失败）。
    dispatcher.registerOperation(QStringLiteral("screen.capture"),
                                 [](const QString &, const QJsonObject &, const std::atomic_bool *) {
        yiuk::vision::ScreenCapture capture;
        QString error;
        if (!yiuk::vision::captureDesktop(&capture, &error))
            return NativeOperationDispatcher::envelopeError(QStringLiteral("SCREENSHOT_FAILED"), error);
        QJsonObject data = yiuk::vision::geometryToJson(capture.geometry);
        data.insert(QStringLiteral("captured"), true);
        return NativeOperationDispatcher::envelopeOk(data);
    });
    const Outcome capture = runAndWait(dispatcher, "session-1", "req-capture", "screen.capture", QJsonObject{}, 10);
    const bool captureOk = capture.envelope.value(QStringLiteral("ok")).toBool();
    if (captureOk) {
        const QJsonObject data = capture.envelope.value(QStringLiteral("data")).toObject();
        check(data.value(QStringLiteral("width")).toInt() > 0 && data.value(QStringLiteral("height")).toInt() > 0,
              QStringLiteral("screen.capture returns non-empty geometry"));
        std::printf("     desktop %dx%d at (%d,%d)\n", data.value(QStringLiteral("width")).toInt(),
                    data.value(QStringLiteral("height")).toInt(), data.value(QStringLiteral("screen_left")).toInt(),
                    data.value(QStringLiteral("screen_top")).toInt());
    } else {
        std::printf("WARN screen.capture unavailable in this session: %s\n",
                    qPrintable(capture.envelope.value(QStringLiteral("message")).toString()));
    }

    // 前台断言回执回归（T-45 R2）：test.guard 的 handler 只调用 foregroundAllowsInput
    // 登记检查点标题、不发任何输入（不碰 SendInput）；断言回执里的 foreground_title
    // 来自检查点（expectation.actualTitle()），而非事后采集的 foreground_after。
    dispatcher.registerOperation(QStringLiteral("test.guard"),
                                 [](const QString &, const QJsonObject &, const std::atomic_bool *) {
        const QString before = yiuk::input::foregroundTitle();
        QString error;
        (void)yiuk::input::foregroundAllowsInput(&error);  // 只登记，不发输入
        return NativeOperationDispatcher::envelopeOk(
            QJsonObject{{QStringLiteral("checkpoint"), before}});
    });

    // guarded change 成功：foreground_title 必须等于检查点标题（字段在场且非事后值）。
    const Outcome guarded = runAndWait(dispatcher, "session-1", "req-guard", "test.guard",
                                       QJsonObject{{QStringLiteral("expect_foreground_change"), true}}, 5);
    check(guarded.status == QLatin1String("succeeded"), QStringLiteral("guarded status is succeeded"));
    const QJsonObject guardedData = guarded.envelope.value(QStringLiteral("data")).toObject();
    const QString checkpoint = guardedData.value(QStringLiteral("checkpoint")).toString();
    check(guardedData.value(QStringLiteral("foreground_verified")).toBool(),
          QStringLiteral("guarded success reports foreground_verified=true"));
    check(guardedData.contains(QStringLiteral("foreground_title")),
          QStringLiteral("guarded success reports foreground_title"));
    check(guardedData.value(QStringLiteral("foreground_title")).toString() == checkpoint,
          QStringLiteral("foreground_title equals the check-point title, not a post-hoc value"));
    check(guardedData.contains(QStringLiteral("foreground_after")) &&
              guardedData.contains(QStringLiteral("foreground_changed")),
          QStringLiteral("guarded change reports foreground_after / foreground_changed"));

    // 未 guard：不新增任何前台断言字段。
    const Outcome plain = runAndWait(dispatcher, "session-1", "req-plain", "test.guard", QJsonObject{}, 5);
    check(plain.status == QLatin1String("succeeded"), QStringLiteral("un-guarded status is succeeded"));
    const QJsonObject plainData = plain.envelope.value(QStringLiteral("data")).toObject();
    check(!plainData.contains(QStringLiteral("foreground_verified")) &&
              !plainData.contains(QStringLiteral("foreground_title")) &&
              !plainData.contains(QStringLiteral("foreground_after")) &&
              !plainData.contains(QStringLiteral("foreground_changed")),
          QStringLiteral("un-guarded response has no foreground assertion fields"));

    // 工作线程卡滞检测与自愈：handler 忽略取消且持续卡住，调度器应发出 workerStuck 信号，
    // 且期间不阻塞其它只读操作；handler 最终退出后 stuckWorkerCount 归零。
    {
        NativeOperationDispatcher wd;
        wd.setWatchdogThresholds(250, 3);
        std::atomic_bool releaseStuck{false};
        wd.registerOperation(QStringLiteral("test.wedged"),
                             [&releaseStuck](const QString &, const QJsonObject &, const std::atomic_bool *) {
            while (!releaseStuck.load()) QThread::msleep(20);
            return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("unwedged"), true}});
        });
        wd.registerOperation(QStringLiteral("test.fast"),
                             [](const QString &, const QJsonObject &, const std::atomic_bool *) {
            return NativeOperationDispatcher::envelopeOk(QJsonObject{{QStringLiteral("ok"), true}});
        });

        QString stuckReason;
        QString stuckOp;
        int stuckCountSeen = 0;
        QEventLoop stuckLoop;
        QObject::connect(&wd, &NativeOperationDispatcher::workerStuck, &stuckLoop,
                         [&](const QString &reason, const QString &op, int count) {
            stuckReason = reason;
            stuckOp = op;
            stuckCountSeen = count;
            stuckLoop.quit();
        });
        QTimer stuckGuard;
        stuckGuard.setSingleShot(true);
        QObject::connect(&stuckGuard, &QTimer::timeout, &stuckLoop, &QEventLoop::quit);
        stuckGuard.start(5000);

        const Outcome wedged = runAndWait(wd, "session-w", "req-wedged", "test.wedged", QJsonObject{}, 1);
        check(wedged.status == QLatin1String("timed_out"), QStringLiteral("wedged handler times out on deadline"));
        check(wd.stuckWorkerCount() == 1, QStringLiteral("orphaned stuck worker is tracked after timeout"));

        // 即使有一个只读线程卡住，其它只读操作仍能立即正常执行。
        const Outcome fast = runAndWait(wd, "session-w", "req-fast", "test.fast", QJsonObject{}, 3);
        check(fast.status == QLatin1String("succeeded"),
              QStringLiteral("healthy read operations still succeed while one worker is stuck"));

        if (stuckReason.isEmpty()) stuckLoop.exec();
        check(!stuckReason.isEmpty() && stuckOp == QLatin1String("test.wedged") && stuckCountSeen == 1,
              QStringLiteral("workerStuck fires after grace period for wedged handler"));

        releaseStuck.store(true);
        QElapsedTimer drainClock;
        drainClock.start();
        while (wd.stuckWorkerCount() > 0 && drainClock.elapsed() < 2000) {
            QCoreApplication::processEvents();
            QThread::msleep(10);
        }
        check(wd.stuckWorkerCount() == 0, QStringLiteral("stuckWorkerCount returns to 0 after worker exits"));
    }

    std::printf(failures == 0 ? "NATIVEOPS OK\n" : "NATIVEOPS FAILED (%d)\n", failures);
    return failures == 0 ? 0 : 1;
}

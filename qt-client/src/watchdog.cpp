#include "watchdog.h"

#include "apphelpers.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QTimer>

#include <chrono>
#include <cstdlib>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

bool autoRestartDisabled() {
    const QString value = qEnvironmentVariable("YIUK_DISABLE_AUTO_RESTART").trimmed().toLower();
    return value == QLatin1String("1") || value == QLatin1String("true") || value == QLatin1String("yes");
}

qint64 currentEpochMs() {
    return QDateTime::currentMSecsSinceEpoch();
}

void appendLogToRoot(const QString &root, const QString &event, const QString &detail) {
    if (root.isEmpty()) return;
    QDir().mkpath(root);
    QFile file(QDir(root).filePath(QStringLiteral("watchdog.log")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
    const QString line = QStringLiteral("[%1] pid=%2 event=%3 %4\n")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))
                             .arg(QCoreApplication::applicationPid())
                             .arg(event, detail);
    file.write(line.toUtf8());
    file.flush();
    file.close();
}

void spawnReplacementProcess(const QString &exePath, qint64 currentPid, bool autoRestart) {
    QStringList args{QStringLiteral("--wait-pid"), QString::number(currentPid)};
    if (autoRestart) args.append(QStringLiteral("--auto-restarted"));
    QProcess::startDetached(exePath, args, QFileInfo(exePath).absolutePath());
}

[[noreturn]] void hardExitProcess() {
#ifdef Q_OS_WIN
    TerminateProcess(GetCurrentProcess(), 0);
#endif
    std::_Exit(0);
}

}  // namespace

ClientWatchdog::ClientWatchdog(QObject *parent) : QObject(parent) {
    executablePath_ = QCoreApplication::applicationFilePath();
    dataRoot_ = yiukConfigRoot();
}

ClientWatchdog::~ClientWatchdog() {
    stop();
}

void ClientWatchdog::setBeforeRestartCallback(std::function<void()> callback) {
    beforeRestart_ = std::move(callback);
}

void ClientWatchdog::start() {
    if (heartbeatTimer_) return;
    stop_.store(false);
    lastHeartbeatMs_.store(currentEpochMs());
    heartbeatTimer_ = new QTimer(this);
    heartbeatTimer_->setInterval(kHeartbeatIntervalMs);
    connect(heartbeatTimer_, &QTimer::timeout, this, [this] {
        lastHeartbeatMs_.store(currentEpochMs());
    });
    heartbeatTimer_->start();

    if (!autoRestartDisabled()) {
        monitorThread_ = std::thread([this] { monitorLoop(); });
    }
}

void ClientWatchdog::stop() {
    stop_.store(true);
    if (heartbeatTimer_) {
        heartbeatTimer_->stop();
        heartbeatTimer_->deleteLater();
        heartbeatTimer_ = nullptr;
    }
    if (monitorThread_.joinable()) {
        monitorThread_.join();
    }
}

void ClientWatchdog::appendDiagnosticLog(const QString &event, const QString &detail) {
    appendLogToRoot(yiukConfigRoot(), event, detail);
}

void ClientWatchdog::waitForPreviousProcess(qint64 pid, int timeoutMs) {
    if (pid <= 0 || pid == QCoreApplication::applicationPid()) return;
#ifdef Q_OS_WIN
    HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (handle != nullptr) {
        WaitForSingleObject(handle, static_cast<DWORD>(qMax(0, timeoutMs)));
        CloseHandle(handle);
    }
#else
    Q_UNUSED(timeoutMs)
#endif
}

bool ClientWatchdog::consumeRestartQuota(const QString &stateFilePath, qint64 nowMs,
                                         int maxInWindow, qint64 windowMs) {
    QJsonArray kept;
    QFile input(stateFilePath);
    if (input.open(QIODevice::ReadOnly)) {
        const QJsonDocument doc = QJsonDocument::fromJson(input.readAll());
        if (doc.isObject()) {
            for (const QJsonValue &v : doc.object().value(QStringLiteral("restarts")).toArray()) {
                const qint64 ts = static_cast<qint64>(v.toDouble());
                if (ts > 0 && nowMs - ts >= 0 && nowMs - ts <= windowMs) {
                    kept.append(static_cast<double>(ts));
                }
            }
        }
        input.close();
    }
    if (kept.size() >= maxInWindow) return false;
    kept.append(static_cast<double>(nowMs));
    QDir().mkpath(QFileInfo(stateFilePath).absolutePath());
    QSaveFile output(stateFilePath);
    if (output.open(QIODevice::WriteOnly)) {
        output.write(QJsonDocument(QJsonObject{{QStringLiteral("restarts"), kept}}).toJson(QJsonDocument::Compact));
        output.commit();
    }
    return true;
}

bool ClientWatchdog::requestAutoRestart(const QString &reason) {
    if (autoRestartDisabled()) {
        appendLogToRoot(dataRoot_, QStringLiteral("auto_restart_disabled"), reason);
        return false;
    }
    const QString stateFile = QDir(dataRoot_).filePath(QStringLiteral("watchdog-state.json"));
    if (!consumeRestartQuota(stateFile, currentEpochMs())) {
        appendLogToRoot(dataRoot_, QStringLiteral("auto_restart_rate_limited"), reason);
        emit restartSuppressed(reason);
        return false;
    }
    launchAndExit(reason, true, true);
    return true;
}

bool ClientWatchdog::requestManualRestart() {
    launchAndExit(QStringLiteral("manual_tray_restart"), false, true);
    return true;
}

void ClientWatchdog::launchAndExit(const QString &reason, bool autoRestart, bool fromMainThread) {
    bool expected = false;
    if (!restarting_.compare_exchange_strong(expected, true)) return;
    stop_.store(true);
    appendLogToRoot(dataRoot_,
                    autoRestart ? QStringLiteral("auto_restart") : QStringLiteral("manual_restart"),
                    QStringLiteral("reason=%1 from_main=%2").arg(reason, fromMainThread ? QStringLiteral("1") : QStringLiteral("0")));
    if (fromMainThread && beforeRestart_) {
        beforeRestart_();
    }
    spawnReplacementProcess(executablePath_, QCoreApplication::applicationPid(), autoRestart);
    // 已有卡死工作线程或主线程假死时，正常析构可能会在 QThreadPool::waitForDone 里继续阻塞；
    // 释放单实例锁并拉起新进程后直接结束当前进程，新进程通过 --wait-pid 接管。
    hardExitProcess();
}

void ClientWatchdog::monitorLoop() {
    while (!stop_.load()) {
        for (int i = 0; i < 20 && !stop_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (stop_.load()) break;
        const qint64 now = currentEpochMs();
        const qint64 last = lastHeartbeatMs_.load();
        if (last <= 0) continue;
        const qint64 stallMs = now - last;
        if (stallMs < kMainThreadFreezeMs) continue;

        const QString reason = QStringLiteral("main_thread_frozen(%1ms)").arg(stallMs);
        const QString stateFile = QDir(dataRoot_).filePath(QStringLiteral("watchdog-state.json"));
        if (!consumeRestartQuota(stateFile, now)) {
            appendLogToRoot(dataRoot_, QStringLiteral("auto_restart_rate_limited"), reason);
            // 触发限流后拉高基线，避免每 2 秒刷一次日志。
            lastHeartbeatMs_.store(now);
            continue;
        }
        launchAndExit(reason, true, false);
    }
}

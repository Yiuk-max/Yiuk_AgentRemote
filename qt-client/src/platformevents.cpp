#include "mainwindow.h"

#include "nativeops.h"
#include "powershellrunner.h"

#include <QDateTime>

void MainWindow::refreshSessionViews() {
    if (pushTimer && !pushTimer->isActive()) pushTimer->start();
    refreshPendingRequests();
    refreshActiveSessions();
    refreshSessionsPage();
}

void MainWindow::notifySessionExpired(const QString &sessionId) {
    if (expiredNotifiedSessions.contains(sessionId)) return;
    expiredNotifiedSessions.insert(sessionId);
    showStatusMessage(QStringLiteral("会话已过期，远程协助已停止"), 5000);
    if (trayIcon && QSystemTrayIcon::supportsMessages()) {
        trayIcon->showMessage(QStringLiteral("远程协助已停止"),
                              QStringLiteral("会话已过期，远程协助已停止"),
                              QSystemTrayIcon::Warning, 10000);
    }
}

// 会话结束时停止一切仍在进行的工作：命令、原生操作、截图快照与上传临时文件
void MainWindow::stopSessionWork(const QString &sessionId, const QString &commandStatus, bool discardUploads) {
    cancelSessionCommands(sessionId, commandStatus);
    if (discardUploads) discardSessionUploads(sessionId);
}


// storeIncomingDeviceSession 记录本客户端作为被协助设备参与的会话
// 包括平台跳过批准请求的直连模式
void MainWindow::storeIncomingDeviceSession(const QJsonObject &session, bool approved) {
    const QString sessionId = session.value("session_id").toString();
    if (sessionId.isEmpty()) return;
    if (!canAdmitPlatformSession(session)) {
        if (platform && platform->isConnected()) platform->requestSessionClose(sessionId);
        return;
    }
    const bool isNewSession = !sessions.contains(sessionId);
    QJsonObject sessionRecord = session;
    sessionRecord.insert("source", "platform");
    if (!sessionRecord.contains("expires_at_ms") && sessionRecord.value("expires_at").isDouble())
        sessionRecord.insert("expires_at_ms", sessionRecord.value("expires_at").toDouble() * 1000.0);
    if (sessionRecord.value("requester").toString().isEmpty())
        sessionRecord.insert("requester", session.value("operator").toString("平台操作者"));
    if (sessionRecord.value("source_device").toString().isEmpty())
        sessionRecord.insert("source_device", session.value("operator_device").toString());
    sessions.insert(sessionId, sessionRecord);
    if (isNewSession) {
        appendActivity(sessionId, approved
            ? QString("Agent 已直接连接（无需批准）：%1").arg(sessionRecord.value("purpose").toString())
            : QString("收到 Agent 协助请求：%1").arg(sessionRecord.value("purpose").toString()),
            ActivityKind::Session);
        notificationSessions.insert(sessionId, sessionRecord.value("purpose").toString());
    }
    persistSessionState();
    refreshSessionViews();
    showStatusMessage(approved ? "已建立直接连接会话" : "有待批准的协助请求", 4000);
    if (approved) openOrActivateActivityPanel(sessionId);
    if (isNewSession && trayIcon && QSystemTrayIcon::supportsMessages()) {
        trayIcon->showMessage(approved ? "远程协助已连接" : "需要批准远程协助",
                              sessionRecord.value("purpose").toString(),
                              QSystemTrayIcon::Information, 10000);
    }
}


void MainWindow::onPlatformSessionRequested(const QJsonObject &session) {
    const QString sessionId = session.value("session_id").toString();
    if (sessionId.isEmpty() || sessions.contains(sessionId)) return;
    if (!canAdmitPlatformSession(session)) {
        if (platform && platform->isConnected()) platform->rejectSession(sessionId);
        QJsonObject rejected = session;
        rejected.insert("source", "platform");
        rejected.insert("status", "rejected");
        rejected.insert("end_reason", "已有活动会话");
        sessions.insert(sessionId, rejected);
        persistSessionState();
        refreshSessionsPage();
        showStatusMessage("已有一个远程会话，已拒绝新的连接请求", 5000);
        return;
    }
    storeIncomingDeviceSession(session, false);
    if (trayIcon && QSystemTrayIcon::supportsMessages()) return;
    QTimer::singleShot(0, this, [this, sessionId] { showApprovalDialog(sessionId); });
}


void MainWindow::onPlatformSessionUpdated(const QJsonObject &session) {
    const QString sessionId = session.value("session_id").toString();
    if (sessionId.isEmpty()) return;
    const QJsonObject existing = sessions.value(sessionId);
    const bool hasStoredSessionSource = existing.contains("source");
    if (!canAdmitPlatformSession(session)) {
        if (platform && platform->isConnected()) platform->requestSessionClose(sessionId);
        QJsonObject rejected = session;
        rejected.insert("source", "platform");
        rejected.insert("status", "closed");
        rejected.insert("end_reason", "已有活动会话");
        sessions.insert(sessionId, rejected);
        persistSessionState();
        refreshSessionsPage();
        return;
    }
    QJsonObject sessionRecord = session;
    if (!sessionRecord.contains("source")) {
        if (hasStoredSessionSource) {
            sessionRecord.insert("source", existing.value("source"));
        } else if (session.value("device_id").toString() == deviceId()) {
            // direct 模式：平台直接下发已批准会话，没有 session_request 阶段
            storeIncomingDeviceSession(session, session.value("status").toString() == "approved");
            return;
        } else {
            sessionRecord.insert("source", "platform-operator");
        }
    }
    if (!sessionRecord.contains("expires_at_ms") && sessionRecord.value("expires_at").isDouble())
        sessionRecord.insert("expires_at_ms", sessionRecord.value("expires_at").toDouble() * 1000.0);
    if (sessionRecord.value("source").toString() == QLatin1String("platform")) {
        if (sessionRecord.value("requester").toString().isEmpty())
            sessionRecord.insert("requester", session.value("operator").toString("平台操作者"));
        if (sessionRecord.value("source_device").toString().isEmpty())
            sessionRecord.insert("source_device", session.value("operator_device").toString());
    }
    const bool statusChanged = existing.value("status").toString() != sessionRecord.value("status").toString();
    sessions.insert(sessionId, sessionRecord);
    if (statusChanged)
        appendActivity(sessionId, QString("平台会话状态：%1").arg(session.value("status").toString()),
                       ActivityKind::Session);
    persistSessionState();
    const QString status = session.value("status").toString();
    // 平台也会在过期时推送 session_status expired：与 close_session 的提示合并成
    // 一次性可见提示，避免每次刷新/重推都重弹。普通 closed/rejected 不弹
    if (status == QLatin1String("expired")) notifySessionExpired(sessionId);
    if (status != "active" && status != "approved" && status != "pending_approval") {
        stopSessionWork(sessionId, status == "closed" ? "cancelled" : "result_unknown", true);
    }
    refreshSessionViews();
}


void MainWindow::onPlatformSessionCreated(const QJsonObject &session) {
    if (session.value("device_id").toString() == deviceId()) {
        if (!canAdmitPlatformSession(session)) {
            const QString sessionId = session.value("session_id").toString();
            if (platform && platform->isConnected()) platform->requestSessionClose(sessionId);
            return;
        }
        storeIncomingDeviceSession(session, session.value("status").toString() == "approved");
        return;
    }
    const QString sessionId = session.value("session_id").toString();
    if (sessionId.isEmpty()) return;
    QJsonObject sessionRecord = session;
    sessionRecord.insert("source", "platform-operator");
    if (!sessionRecord.contains("expires_at_ms") && sessionRecord.value("expires_at").isDouble())
        sessionRecord.insert("expires_at_ms", sessionRecord.value("expires_at").toDouble() * 1000.0);
    sessions.insert(sessionId, sessionRecord);
    persistSessionState();
    refreshSessionsPage();
    const QString status = session.value("status").toString();
    showStatusMessage(status == "approved" ? "会话已批准" : "已发送协助请求，等待对方批准", 4000);
}


void MainWindow::onPlatformCloseRequested(const QString &sessionId, const QString &code, const QString &message) {
    Q_UNUSED(message)
    const bool expired = code == QLatin1String("SESSION_EXPIRED");
    appendActivity(sessionId, expired ? QStringLiteral("会话已过期，远程协助已停止")
                                      : QStringLiteral("平台已请求结束会话"),
                   ActivityKind::Session);
    stopSessionWork(sessionId, "cancelled", false);
    QJsonObject session = sessions.value(sessionId);
    // 过期不是普通的关闭：把状态明确标成 expired，而不是 closed
    session.insert("status", expired ? QStringLiteral("expired") : QStringLiteral("closed"));
    sessions.insert(sessionId, session);
    persistSessionState();
    refreshSessionViews();
    if (expired) notifySessionExpired(sessionId);
}


void MainWindow::onPlatformCancelRequested(const QString &sessionId, const QString &requestId) {
    appendActivity(sessionId, QString("Agent 请求停止任务：%1").arg(requestId.left(8)));
    // 原生操作由 NativeOperationDispatcher 统一按宽限期收敛：
    // 不把原生 requestId 写进 PowerShell tasks 表，也不在工作线程尚未收尾前提前向平台报 cancelled
    if (nativeRequestIds.contains(requestId) && nativeOps) {
        nativeOps->cancel(requestId);
        return;
    }
    if (tasks.contains(requestId) || commandRunners.contains(requestId)) {
        QJsonObject commandTask = tasks.value(requestId);
        commandTask.insert("status", "cancelled");
        commandTask.insert("exit_code", QJsonValue(QJsonValue::Null));
        tasks.insert(requestId, commandTask);
        persistSessionState();
        if (PowerShellRunner *runner = commandRunners.value(requestId)) runner->cancel();
    }
    nextPlatformOutputSequenceByRequest.remove(requestId);
    platformSessionByRequest.remove(requestId);
    if (platform && platform->isConnected())
        platform->sendCommandResult(sessionId, requestId, "cancelled", QJsonValue(), true, false);
    refreshSessionsPage();
    refreshActiveSessions();
}



void MainWindow::onPlatformCommandRequested(const QString &sessionId, const QString &requestId, const QString &command,
                                const QString &workingDirectory, int timeoutSeconds) {
    if (requestId.isEmpty() || commandRunners.contains(requestId)) return;
    const QString sessionState = sessions.value(sessionId).value("status").toString();
    if (sessionState != QLatin1String("active") && sessionState != QLatin1String("approved")) {
        if (platform && platform->isConnected())
            platform->sendCommandResult(sessionId, requestId, "cancelled", QJsonValue(), true, false);
        return;
    }
    appendActivity(sessionId, QString("Agent 开始执行任务 %1\nPowerShell> %2").arg(requestId.left(8), command),
                   ActivityKind::Execute);
    startPlatformCommand(sessionId, requestId, command, workingDirectory, timeoutSeconds);
}


void MainWindow::startPlatformCommand(const QString &sessionId, const QString &requestId, const QString &command,
                            const QString &workingDirectory, int timeoutSeconds) {
    auto sendFailure = [this, sessionId, requestId](const QString &message) {
        QJsonObject commandTask{{"session_id", sessionId}, {"request_id", requestId}, {"status", "failed"},
                         {"stdout", ""}, {"stderr", message}, {"exit_code", QJsonValue(QJsonValue::Null)}, {"truncated", false}};
        tasks.insert(requestId, commandTask);
        if (platform && platform->isConnected())
            platform->sendCommandResult(sessionId, requestId, "failed", QJsonValue(), true, false);
        refreshSessionsPage();
    };
    if (command.trimmed().isEmpty() || command.size() > 32768) {
        sendFailure("命令为空或超过 32 KiB");
        return;
    }
    const QString effectiveWorkingDirectory = workingDirectory.trimmed().isEmpty()
        ? defaultCommandWorkingDirectory() : workingDirectory.trimmed();

    PowerShellRunner::Callbacks callbacks;
    callbacks.onOutput = [this, requestId, sessionId](const QByteArray &retainedOutput, bool isStandardError, bool truncated) {
        QJsonObject commandTask = tasks.value(requestId);
        const QString outputField = isStandardError ? QStringLiteral("stderr") : QStringLiteral("stdout");
        const QString output = QString::fromUtf8(retainedOutput);
        commandTask.insert(outputField, commandTask.value(outputField).toString() + output);
        commandTask.insert("truncated", truncated);
        tasks.insert(requestId, commandTask);
        appendActivity(sessionId, output.left(4000),
                       isStandardError ? ActivityKind::Error : ActivityKind::Output);
        if (platform && platform->isConnected() && !retainedOutput.isEmpty()) {
            const quint64 sequence = nextPlatformOutputSequenceByRequest.value(requestId, 1);
            nextPlatformOutputSequenceByRequest.insert(requestId, sequence + 1);
            platform->sendCommandOutput(sessionId, requestId, isStandardError ? "stderr" : "stdout", output, sequence);
        }
    };
    callbacks.onFinished = [this, requestId, sessionId](const QString &status, int exitCode, const QString &error) {
        if (PowerShellRunner *runner = commandRunners.take(requestId)) runner->deleteLater();
        nextPlatformOutputSequenceByRequest.remove(requestId);
        platformSessionByRequest.remove(requestId);
        QJsonObject commandTask = tasks.value(requestId);
        if (status == QLatin1String("timed_out")) {
            commandTask.insert("status", "timed_out");
            tasks.insert(requestId, commandTask);
            appendActivity(sessionId, QString("任务 %1 已超时，正在停止 PowerShell").arg(requestId.left(8)),
                           ActivityKind::Error);
            persistSessionState();
            if (platform && platform->isConnected())
                platform->sendCommandResult(sessionId, requestId, "timed_out", QJsonValue(), false, commandTask.value("truncated").toBool());
            refreshSessionsPage();
            refreshActiveSessions();
            return;
        }
        if (status == QLatin1String("cancelled")) {
            // 发起取消的调用方已经记录了最终状态
            if (commandTask.value("status").toString() == QLatin1String("running"))
                commandTask.insert("status", "cancelled");
            tasks.insert(requestId, commandTask);
            persistSessionState();
            refreshSessionsPage();
            refreshActiveSessions();
            return;
        }
        if (!error.isEmpty()) {
            commandTask.insert("status", "failed");
            commandTask.insert("stderr", commandTask.value("stderr").toString() + error);
            tasks.insert(requestId, commandTask);
            persistSessionState();
            if (platform && platform->isConnected())
                platform->sendCommandResult(sessionId, requestId, "failed", QJsonValue(), true, false);
            refreshSessionsPage();
            refreshActiveSessions();
            return;
        }
        commandTask.insert("status", status);
        commandTask.insert("exit_code", exitCode);
        tasks.insert(requestId, commandTask);
        persistSessionState();
        if (platform && platform->isConnected())
            platform->sendCommandResult(sessionId, requestId, status, exitCode, true, commandTask.value("truncated").toBool());
        refreshSessionsPage();
        refreshActiveSessions();
        showStatusMessage("平台命令任务完成", 3000);
    };

    tasks.insert(requestId, {{"session_id", sessionId}, {"request_id", requestId}, {"status", "running"},
                             {"stdout", ""}, {"stderr", ""}, {"exit_code", QJsonValue(QJsonValue::Null)}, {"truncated", false}});
    platformSessionByRequest.insert(requestId, sessionId);
    nextPlatformOutputSequenceByRequest.insert(requestId, 1);
    appendActivity(sessionId, QString("本机已启动 PowerShell 任务 %1").arg(requestId.left(8)));

    auto *runner = new PowerShellRunner(this, requestId, command, effectiveWorkingDirectory, timeoutSeconds, callbacks);
    commandRunners.insert(requestId, runner);
    QString startError;
    if (!runner->start(&startError)) {
        commandRunners.remove(requestId);
        runner->deleteLater();
        tasks.remove(requestId);
        platformSessionByRequest.remove(requestId);
        nextPlatformOutputSequenceByRequest.remove(requestId);
        sendFailure(startError);
        return;
    }
    showStatusMessage("正在执行平台下发任务", 3000);
    refreshActiveSessions();
}

#include "mainwindow.h"

#include "browser/browserclient.h"
#include "powershellrunner.h"
#include "nativeops.h"
#include "vision/visionservice.h"
#include "yiukdialog.h"


void MainWindow::expireSessionIfNeeded(const QString &sessionId) {
    if (!sessions.contains(sessionId)) return;
    QJsonObject session = sessions.value(sessionId);
    const QString status = session.value("status").toString();
    const qint64 expiresAt = static_cast<qint64>(session.value("expires_at_ms").toDouble());
    if ((status == "pending_approval" || status == "approved" || status == "active") && expiresAt > 0 && QDateTime::currentMSecsSinceEpoch() >= expiresAt) {
        session.insert("status", "expired");
        sessions.insert(sessionId, session);
        persistSessionState();
        cancelSessionCommands(sessionId, "cancelled");
        refreshPendingRequests();
        refreshActiveSessions();
    }
}


void MainWindow::cancelSessionCommands(const QString &sessionId, const QString &status) {
    if (nativeOps) nativeOps->cancelSession(sessionId);
    if (vision) vision->forgetSession(sessionId);
    forgetScreenshotPushSession(sessionId);
    if (browser) browser->forgetSession(sessionId);
    if (userQuestion) userQuestion->cancelSession(sessionId, status == "result_unknown" ? status : QStringLiteral("cancelled"));
    QStringList requestIds;
    for (auto taskIt = tasks.cbegin(); taskIt != tasks.cend(); ++taskIt) {
        if (taskIt.value().value("session_id").toString() == sessionId && commandRunners.contains(taskIt.key()))
            requestIds.append(taskIt.key());
    }
    for (const QString &requestId : requestIds) {
        // 先记录最终状态：运行器会向完成钩子报告 "cancelled"，该钩子会保留调用方已设置的状态
        QJsonObject commandTask = tasks.value(requestId);
        commandTask.insert("status", status);
        tasks.insert(requestId, commandTask);
        if (PowerShellRunner *runner = commandRunners.value(requestId)) runner->cancel();
    }
}


void MainWindow::refreshPendingRequests() {
    clearLayout(pendingLayout);
    for (auto sessionIt = sessions.cbegin(); sessionIt != sessions.cend(); ++sessionIt) {
        expireSessionIfNeeded(sessionIt.key());
        const QJsonObject session = sessions.value(sessionIt.key());
        if (session.value("status").toString() != "pending_approval") continue;
        auto *card = new QFrame;
        card->setStyleSheet("QFrame { background: #fff9e8; border: 1px solid #f2d58a; border-radius: 7px; }");
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(12, 9, 10, 9);
        const qint64 remaining = qMax<qint64>(0, (static_cast<qint64>(session.value("expires_at_ms").toDouble()) - QDateTime::currentMSecsSinceEpoch()) / 1000);
        const QString details = yiuk::i18n::text(
                QStringLiteral("请求者：%1  ·  来源：%2\n请求时间：%3  ·  剩余：%4 秒\n用途：%5"),
                QStringLiteral("Requester: %1  ·  Source: %2\nRequested: %3  ·  Remaining: %4s\nPurpose: %5"))
            .arg(session.value("requester").toString(), session.value("source_device").toString(),
                 session.value("created_at").toString(), QString::number(remaining),
                 session.value("purpose").toString());
        auto *text = makeLabel(details, "color: #49566a; font-size: 12px;");
        text->setWordWrap(true);
        row->addWidget(text, 1);
        auto *approve = makePrimaryButton(yiuk::i18n::text(QStringLiteral("批准"), QStringLiteral("Approve")), 32);
        auto *reject = makeButton(yiuk::i18n::text(QStringLiteral("拒绝"), QStringLiteral("Reject")));
        reject->setObjectName("subtle");
        row->addWidget(approve);
        row->addWidget(reject);
        const QString sessionId = sessionIt.key();
        connect(approve, &QPushButton::clicked, this, [this, sessionId] { applySessionDecision(sessionId, true); });
        connect(reject, &QPushButton::clicked, this, [this, sessionId] { applySessionDecision(sessionId, false); });
        pendingLayout->addWidget(card);
    }
}


void MainWindow::showApprovalDialog(const QString &sessionId) {
    if (!sessions.contains(sessionId) || sessions.value(sessionId).value("status").toString() != "pending_approval") return;
    expireSessionIfNeeded(sessionId);
    if (sessions.value(sessionId).value("status").toString() != "pending_approval") return;
    const QJsonObject session = sessions.value(sessionId);
    // 无边框的蓝白色批准窗口：标题栏和按钮与主窗口一致，不使用 Windows 原生对话框边框
    YiukDialog dialog(this, yiuk::i18n::text(QStringLiteral("远程协助授权"), QStringLiteral("Remote Assistance Authorization")));
    dialog.setFixedWidth(560);
    dialog.content()->addWidget(makeLabel(yiuk::i18n::text(QStringLiteral("Agent 请求远程协助权限"), QStringLiteral("An Agent is requesting remote access")),
                                          "font-size: 15px; font-weight: 650; color: #263446;"));
    auto *details = makeLabel(yiuk::i18n::text(
            QStringLiteral("请求者：%1\n来源设备：%2\n请求时间：%3\n用途：%4\n有效期至：%5\n\n批准后，Agent 可在当前用户权限内执行命令和读写文件，这不是沙箱；请求者身份未经远程验证。"),
            QStringLiteral("Requester: %1\nSource device: %2\nRequested at: %3\nPurpose: %4\nExpires at: %5\n\nOnce approved, the Agent can run commands and read/write files with your current user permissions (not sandboxed)."))
        .arg(session.value("requester").toString(), session.value("source_device").toString(),
             session.value("created_at").toString(), session.value("purpose").toString(),
             session.value("expires_at").toString()),
        "font-size: 12px; color: #49566a;");
    details->setTextFormat(Qt::PlainText);
    details->setWordWrap(true);
    details->setTextInteractionFlags(Qt::TextSelectableByMouse);
    dialog.content()->addWidget(details);
    dialog.content()->addStretch();
    auto *reject = dialog.addButton(yiuk::i18n::text(QStringLiteral("拒绝"), QStringLiteral("Reject")));
    auto *approve = dialog.addButton(yiuk::i18n::text(QStringLiteral("批准本次会话"), QStringLiteral("Approve Session")), YiukDialog::ButtonKind::Primary);
    approve->setDefault(true);
    QObject::connect(reject, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(approve, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.adjustSize();
    // 登记正在 exec() 的模态框：断线时 interruptPlatformSessions() 会 reject() 它。
    approvalDialog = &dialog;
    const bool approved = dialog.exec() == QDialog::Accepted;
    approvalDialog = nullptr;
    applySessionDecision(sessionId, approved);
    showNormal();
    activateWindow();
}


void MainWindow::applySessionDecision(const QString &sessionId, bool approved) {
    if (!sessions.contains(sessionId)) return;
    QJsonObject session = sessions.value(sessionId);
    if (session.value("status").toString() != "pending_approval") return;
    session.insert("status", approved ? "active" : "rejected");
    session.insert("decided_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    sessions.insert(sessionId, session);
    persistSessionState();
    refreshSessionViews();
    const bool platformSession = session.value("source").toString() == "platform";
    if (platformSession && platform && platform->isConnected()) {
        if (approved) platform->approveSession(sessionId); else platform->rejectSession(sessionId);
    }
    appendActivity(sessionId, approved ? "本机用户已批准 Agent 会话" : "本机用户已拒绝 Agent 会话",
                   ActivityKind::Session);
    if (approved && platformSession) openOrActivateActivityPanel(sessionId);
    showStatusMessage(approved ? "会话已批准" : "连接申请已拒绝", 4000);
}


void MainWindow::refreshActiveSessions() {
    clearLayout(activeLayout);
    bool hasActive = false;
    const QStringList sessionIds = sessions.keys();
    for (const QString &sessionId : sessionIds) {
        expireSessionIfNeeded(sessionId);
        const QJsonObject session = sessions.value(sessionId);
        const QString status = session.value("status").toString();
        if (status != "active" && status != "approved") continue;
        hasActive = true;
        const QString selectedSessionId = sessionId;
        auto *card = new QFrame;
        card->setStyleSheet("QFrame { background: #edf8f2; border: 1px solid #b9e2ca; border-radius: 7px; }");
        auto *column = new QVBoxLayout(card);
        column->setContentsMargins(13, 11, 13, 11);
        auto *titleRow = new QHBoxLayout;
        titleRow->addWidget(makeLabel(yiuk::i18n::text(QStringLiteral("活跃会话"), QStringLiteral("Active Session")), "font-size: 14px; font-weight: 650; color: #185c3b;"));
        titleRow->addStretch();
        auto *viewActivity = makeButton(yiuk::i18n::text(QStringLiteral("查看活动"), QStringLiteral("View Activity")));
        viewActivity->setObjectName("subtle");
        titleRow->addWidget(viewActivity);
        auto *stop = makeDangerButton(yiuk::i18n::text(QStringLiteral("立即停止会话"), QStringLiteral("Stop Session")));
        titleRow->addWidget(stop);
        column->addLayout(titleRow);
        const qint64 remainingSeconds = qMax<qint64>(0, (static_cast<qint64>(session.value("expires_at_ms").toDouble()) - QDateTime::currentMSecsSinceEpoch()) / 1000);
        const QString remaining = QString("%1:%2").arg(remainingSeconds / 60, 2, 10, QLatin1Char('0')).arg(remainingSeconds % 60, 2, 10, QLatin1Char('0'));
        auto *details = makeLabel(yiuk::i18n::text(
                QStringLiteral("操作者：%1  ·  来源设备：%2\n开始时间：%3  ·  剩余时间：%4\n任务：%5"),
                QStringLiteral("Operator: %1  ·  Source device: %2\nStarted: %3  ·  Remaining: %4\nTask: %5"))
            .arg(session.value("requester").toString(), session.value("source_device").toString(),
                 session.value("decided_at").toString(), remaining, activeTaskSummary(selectedSessionId)),
            "font-size: 12px; color: #536b5e;");
        details->setWordWrap(true);
        column->addWidget(details);
        connect(viewActivity, &QPushButton::clicked, this, [this, selectedSessionId] { openOrActivateActivityPanel(selectedSessionId); });
        connect(stop, &QPushButton::clicked, this, [this, selectedSessionId] {
            if (askConfirm(this,
                           yiuk::i18n::text(QStringLiteral("立即停止会话"), QStringLiteral("Stop Session")),
                           yiuk::i18n::text(QStringLiteral("停止后将撤销授权并取消正在运行的任务。"),
                                            QStringLiteral("Stopping will revoke access and cancel running tasks.")),
                           yiuk::i18n::text(QStringLiteral("立即停止"), QStringLiteral("Stop Now"))))
                closeSessionAndStopTasks(selectedSessionId);
        });
        activeLayout->addWidget(card);
    }
    activePanel->setVisible(hasActive);
    // 只有会话变更可以更新活动面板；面板只能由所有者打开，此刷新流程不会打开面板
    refreshOpenActivityPanel();
}


QString MainWindow::activeTaskSummary(const QString &sessionId) const {
    for (auto taskIt = tasks.cbegin(); taskIt != tasks.cend(); ++taskIt) {
        if (taskIt.value().value("session_id").toString() == sessionId && taskIt.value().value("status").toString() == "running")
            return yiuk::i18n::text(QStringLiteral("PowerShell 正在运行 ("), QStringLiteral("PowerShell running (")) + taskIt.key().left(8) + ")";
    }
    return yiuk::i18n::text(QStringLiteral("无运行任务"), QStringLiteral("No running tasks"));
}


void MainWindow::closeSessionAndStopTasks(const QString &sessionId) {
    if (!sessions.contains(sessionId)) return;
    QJsonObject session = sessions.value(sessionId);
    const bool platformSession = session.value("source").toString().startsWith(QStringLiteral("platform"));
    session.insert("status", "closed");
    sessions.insert(sessionId, session);
    persistSessionState();
    cancelSessionCommands(sessionId, "cancelled");
    discardSessionUploads(sessionId);
    refreshSessionViews();
    notificationSessions.remove(sessionId);
    if (platformSession && platform && platform->isConnected()) platform->requestSessionClose(sessionId);
    appendActivity(sessionId, "本机会话已断开，远程控制已停止", ActivityKind::Session);
    showStatusMessage("会话已关闭", 3000);
}


QString MainWindow::sessionStatusText(const QString &sessionId) const {
    const QString status = sessions.value(sessionId).value("status").toString();
    if (status == "active" || status == "approved")
        return yiuk::i18n::text(QStringLiteral("远程协助进行中"), QStringLiteral("Session active"));
    if (status == "pending_approval")
        return yiuk::i18n::text(QStringLiteral("等待本机批准"), QStringLiteral("Waiting for approval"));
    if (status == "closed")
        return yiuk::i18n::text(QStringLiteral("已断开，远程控制已停止"), QStringLiteral("Disconnected"));
    if (status == "expired")
        return yiuk::i18n::text(QStringLiteral("会话已过期"), QStringLiteral("Session expired"));
    if (status == "rejected")
        return yiuk::i18n::text(QStringLiteral("请求已拒绝"), QStringLiteral("Request rejected"));
    if (status == "interrupted")
        return yiuk::i18n::text(QStringLiteral("平台连接中断，协助已结束"), QStringLiteral("Connection lost"));
    return status.isEmpty()
        ? yiuk::i18n::text(QStringLiteral("无活动会话"), QStringLiteral("No active session"))
        : status;
}


// interruptPlatformSessions 将因平台连接断开而不再活动的平台会话标记为中断
void MainWindow::interruptPlatformSessions() {
    bool changed = false;
    const QStringList sessionIds = sessions.keys();
    for (const QString &sessionId : sessionIds) {
        QJsonObject session = sessions.value(sessionId);
        if (!session.value("source").toString().startsWith(QStringLiteral("platform"))) continue;
        const QString status = session.value("status").toString();
        if (status != "active" && status != "approved" && status != "pending_approval" &&
            status != "requested") {
            continue;
        }
        session.insert("status", "interrupted");
        session.insert("close_reason", "platform_disconnected");
        sessions.insert(sessionId, session);
        cancelSessionCommands(sessionId, "result_unknown");
        discardSessionUploads(sessionId);
        notificationSessions.remove(sessionId);
        appendActivity(sessionId, "平台连接已断开，会话中断", ActivityKind::Session);
        changed = true;
    }
    if (!changed) {
        // 即使没有活动平台会话，也要关闭仍在 exec() 的孤儿模态框：
        // 链路已失效，一个证书/审批模态框会吞掉主窗口全部点击。
        if (approvalDialog) approvalDialog->reject();
        if (certificateDialog) certificateDialog->reject();
        return;
    }
    persistSessionState();
    refreshSessionViews();
    refreshOpenActivityPanel();
    showStatusMessage("平台连接已断开，远程协助已中断", 5000);
    // 关闭模态框必须发生在会话已被标为 interrupted 之后：applySessionDecision()
    // 会因状态不再是 pending_approval 而早退，不会误报“用户拒绝了会话”。
    if (approvalDialog) approvalDialog->reject();
    if (certificateDialog) certificateDialog->reject();
}

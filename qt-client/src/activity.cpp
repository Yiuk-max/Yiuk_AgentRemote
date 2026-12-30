#include "mainwindow.h"

#include "yiukdialog.h"


// 活动面板始终显示当前所属的会话：优先显示活动会话，否则显示最近结束的会话
QString MainWindow::preferredActivitySessionId() const {
    QString latestOpenSessionId;
    QString latestSessionId;
    qint64 latestOpenCreatedAtMs = -1;
    qint64 latestCreatedAtMs = -1;
    for (auto it = sessions.cbegin(); it != sessions.cend(); ++it) {
        const QJsonObject session = it.value();
        if (session.value("source").toString() != QLatin1String("platform")) continue;
        const qint64 createdAtMs = static_cast<qint64>(session.value("created_at_ms").toDouble());
        const QString status = session.value("status").toString();
        if (status == QLatin1String("active") || status == QLatin1String("approved") ||
            status == QLatin1String("pending_approval")) {
            if (createdAtMs >= latestOpenCreatedAtMs) {
                latestOpenCreatedAtMs = createdAtMs;
                latestOpenSessionId = it.key();
            }
        }
        if (createdAtMs >= latestCreatedAtMs) {
            latestCreatedAtMs = createdAtMs;
            latestSessionId = it.key();
        }
    }
    return latestOpenSessionId.isEmpty() ? latestSessionId : latestOpenSessionId;
}


QString MainWindow::activitySessionLabel(const QString &sessionId) const {
    if (sessionId.isEmpty() || !sessions.contains(sessionId)) return QStringLiteral("当前没有会话");
    const QJsonObject session = sessions.value(sessionId);
    QString name = session.value("requester").toString().trimmed();
    if (name.isEmpty()) name = QStringLiteral("Agent");
    const QString device = session.value("source_device").toString().trimmed();
    if (device.isEmpty()) return name;
    QString digits;
    for (const QChar ch : device) if (ch.isDigit()) digits += ch;
    return name + QStringLiteral(" · ") + (digits.size() == 9 ? formatDeviceCode(digits) : device);
}


QString MainWindow::activitySessionState(const QString &sessionId) const {
    if (sessionId.isEmpty() || !sessions.contains(sessionId)) return QStringLiteral("none");
    const QString status = sessions.value(sessionId).value("status").toString();
    if (status == QLatin1String("active") || status == QLatin1String("approved"))
        return QStringLiteral("active");
    if (status == QLatin1String("pending_approval")) return QStringLiteral("pending");
    return QStringLiteral("closed");
}


void MainWindow::appendActivity(const QString &sessionId, const QString &message, ActivityKind kind) {
    if (sessionId.isEmpty() || message.isEmpty()) return;
    QVector<ActivityEntry> &sessionLog = activityLogs[sessionId];
    ActivityEntry entry;
    entry.kind = kind;
    entry.time = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    entry.text = message;
    sessionLog.append(entry);
    while (sessionLog.size() > 400) sessionLog.removeFirst();
    // 面板关闭后不会因新活动而重新打开或置顶；只有所有者能从活动会话卡片或托盘菜单打开面板
    if (!activityPanel || !activityPanel->isOpen() || activityPanel->sessionId() != sessionId) return;
    activityPanel->append(entry);
    activityPanel->setStatus(activitySessionState(sessionId), sessionStatusText(sessionId));
}


void MainWindow::refreshOpenActivityPanel() {
    if (!activityPanel || !activityPanel->isOpen()) return;
    const QString id = preferredActivitySessionId();
    if (id.isEmpty()) {
        activityPanel->setStatus(QStringLiteral("none"), QStringLiteral("当前没有远程协助会话"));
        return;
    }
    // 切换内容只是更新数据；窗口保持原有层级和焦点，不会因新活动而遮挡所有者正在进行的工作
    if (activityPanel->sessionId() != id) {
        activityPanel->setSessionId(id);
        activityPanel->replaceHistoryAndStatus(activitySessionLabel(id), activitySessionState(id), sessionStatusText(id),
                             activityLogs.value(id));
        return;
    }
    activityPanel->setStatus(activitySessionState(id), sessionStatusText(id));
}


void MainWindow::openOrActivateActivityPanel(const QString &sessionId) {
    const QString id = sessionId.isEmpty() ? preferredActivitySessionId() : sessionId;
    if (!activityPanel) {
        activityPanel = new ActivityPanel(this);
        activityPanel->setBorderStyle(dockBorderStyle);
        connect(activityPanel, &ActivityPanel::stopSessionRequested, this, [this](const QString &sid) {
            closeSessionAndStopTasks(sid);
        });
        connect(activityPanel, &ActivityPanel::showMainWindowRequested, this, [this] {
            showMainWindow();
        });
    }
    activityPanel->setBorderStyle(dockBorderStyle);
    if (activityPanel->isOpen()) {
        refreshOpenActivityPanel();
        activityPanel->activate();
        return;
    }
    const QString label = id.isEmpty() ? QStringLiteral("当前没有会话") : activitySessionLabel(id);
    const QString state = activitySessionState(id);
    const QString status = id.isEmpty() ? QStringLiteral("当前没有远程协助会话") : sessionStatusText(id);
    activityPanel->setSessionId(id);
    if (!activityPanel->open(QStringLiteral("远程协助 Dock"), label, state, status, activityLogs.value(id))) {
        showInfoMessage(this,
                        yiuk::i18n::text(QStringLiteral("悬浮栏无法启动"), QStringLiteral("Cannot Start Activity Dock")),
                        yiuk::i18n::text(
                            QStringLiteral("找不到 yiuk-activity-panel.exe。请重新安装客户端，或确认它与主程序位于同一目录。"),
                            QStringLiteral("yiuk-activity-panel.exe was not found. Reinstall the client or ensure it is in the same folder.")));
    }
}

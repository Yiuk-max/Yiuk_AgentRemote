#include "mainwindow.h"

#include "browser/browserclient.h"
#include "powershellrunner.h"
#include "nativeops.h"
#include "vision/visionservice.h"
#include "yiukdialog.h"

#include <QPainter>
#include <cmath>

namespace {

// 活跃 / 待批准状态徽章内的柔和呼吸脉冲圆点，一眼区分实时进行中的会话与静态卡片
class LivePulseDot final : public QWidget {
public:
    explicit LivePulseDot(const QColor &color, QWidget *parent = nullptr)
        : QWidget(parent), dotColor(color) {
        setFixedSize(12, 12);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setStyleSheet(QStringLiteral("background: transparent; border: none;"));
        timer.setInterval(45);
        connect(&timer, &QTimer::timeout, this, [this] {
            phase += 0.14;
            if (phase >= 6.2831853) phase -= 6.2831853;
            update();
        });
        timer.start();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal pulse = 0.5 + 0.5 * std::sin(phase);
        const QPointF center(width() * 0.5, height() * 0.5);

        QColor halo = dotColor;
        halo.setAlphaF(0.14 + 0.24 * pulse);
        p.setPen(Qt::NoPen);
        p.setBrush(halo);
        const qreal haloR = 3.6 + 2.0 * pulse;
        p.drawEllipse(center, haloR, haloR);

        p.setBrush(dotColor);
        p.drawEllipse(center, 2.9, 2.9);
    }

private:
    QColor dotColor;
    double phase = 0.0;
    QTimer timer;
};

QWidget *makeLiveStatusPill(const QString &text, const QColor &dotColor,
                            const QString &textColor, const QString &bgColor,
                            const QString &borderColor) {
    auto *pill = new QFrame;
    pill->setObjectName(QStringLiteral("liveStatusPill"));
    pill->setStyleSheet(QStringLiteral(
        "QFrame#liveStatusPill { background: %1; border: 1px solid %2; border-radius: 10px; }")
        .arg(bgColor, borderColor));
    auto *row = new QHBoxLayout(pill);
    row->setContentsMargins(7, 2, 9, 2);
    row->setSpacing(4);
    row->addWidget(new LivePulseDot(dotColor, pill), 0, Qt::AlignVCenter);
    row->addWidget(makeLabel(text,
        QStringLiteral("font-size: 11px; font-weight: 600; color: %1; background: transparent; border: none;")
        .arg(textColor)), 0, Qt::AlignVCenter);
    return pill;
}

}  // namespace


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
    if (!pendingLayout) return;
    QStringList pendingIds;
    const QStringList allIds = sessions.keys();
    for (const QString &sessionId : allIds) {
        expireSessionIfNeeded(sessionId);
        if (sessions.value(sessionId).value("status").toString() == "pending_approval")
            pendingIds.append(sessionId);
    }
    std::sort(pendingIds.begin(), pendingIds.end());

    const auto pendingRemainingText = [this](const QString &sessionId) {
        const QJsonObject session = sessions.value(sessionId);
        const qint64 remaining = qMax<qint64>(0, (static_cast<qint64>(session.value("expires_at_ms").toDouble()) - QDateTime::currentMSecsSinceEpoch()) / 1000);
        return yiuk::i18n::text(QStringLiteral("%1 秒"), QStringLiteral("%1s")).arg(remaining);
    };

    bool canUpdateInPlace = (pendingIds == renderedPendingSessionIds);
    if (canUpdateInPlace) {
        for (const QString &id : pendingIds) {
            if (!pendingSessionRemainingLabels.value(id)) {
                canUpdateInPlace = false;
                break;
            }
        }
    }
    if (canUpdateInPlace) {
        for (const QString &id : pendingIds) {
            pendingSessionRemainingLabels.value(id)->setText(pendingRemainingText(id));
        }
        if (pendingPanel) pendingPanel->setVisible(!pendingIds.isEmpty());
        return;
    }

    clearLayout(pendingLayout);
    renderedPendingSessionIds = pendingIds;
    pendingSessionRemainingLabels.clear();
    for (const QString &sessionId : pendingIds) {
        const QJsonObject session = sessions.value(sessionId);
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("pendingSessionCard"));
        card->setStyleSheet(QStringLiteral(
            "QFrame#pendingSessionCard { "
            "background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #fffcf4, stop:1 #fffdf9); "
            "border: 1px solid #efd69a; border-radius: 14px; }"));
        auto *column = new QVBoxLayout(card);
        column->setContentsMargins(20, 16, 20, 16);
        column->setSpacing(13);

        auto *header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(9);
        auto *accent = new QFrame;
        accent->setFixedSize(4, 18);
        accent->setStyleSheet(QStringLiteral("background: #d98218; border-radius: 2px; border: none;"));
        header->addWidget(accent, 0, Qt::AlignVCenter);
        header->addWidget(makeLabel(
            yiuk::i18n::text(QStringLiteral("协助请求"), QStringLiteral("Session Request")),
            QStringLiteral("font-size: 15px; font-weight: 650; color: #172435; border: none;")));
        header->addWidget(makeLiveStatusPill(
            yiuk::i18n::text(QStringLiteral("待批准"), QStringLiteral("Pending")),
            QColor("#d98218"), QStringLiteral("#8a5b14"), QStringLiteral("#fff3d4"), QStringLiteral("#f2d896")));
        header->addStretch(1);

        auto *reject = makeButton(yiuk::i18n::text(QStringLiteral("拒绝"), QStringLiteral("Reject")),
            QStringLiteral("QPushButton { background: #ffffff; color: #263446; border: 1px solid #d5dde8; border-radius: 8px; font-size: 13px; font-weight: 500; padding: 0 14px; } "
                           "QPushButton:hover { background: #eef3f9; border-color: #c2cedd; }"));
        reject->setFixedHeight(32);
        reject->setMinimumWidth(84);
        auto *approve = makeButton(yiuk::i18n::text(QStringLiteral("批准"), QStringLiteral("Approve")),
            QStringLiteral("QPushButton { background: #1479ed; color: #ffffff; border: 1px solid #1479ed; border-radius: 8px; font-size: 13px; font-weight: 600; padding: 0 14px; } "
                           "QPushButton:hover { background: #096bd7; border-color: #096bd7; }"));
        approve->setFixedHeight(32);
        approve->setMinimumWidth(84);
        header->addWidget(reject);
        header->addWidget(approve);
        column->addLayout(header);

        auto *divider = new QFrame;
        divider->setFixedHeight(1);
        divider->setStyleSheet(QStringLiteral("background: #f2e5c5; border: none;"));
        column->addWidget(divider);

        auto *metaRow = new QHBoxLayout;
        metaRow->setContentsMargins(0, 0, 0, 0);
        metaRow->setSpacing(24);
        const auto addMetaCol = [&](const QString &caption, const QString &value, const QString &valueStyle, int stretch) -> QLabel * {
            auto *col = new QVBoxLayout;
            col->setContentsMargins(0, 0, 0, 0);
            col->setSpacing(4);
            col->addWidget(makeLabel(caption, QStringLiteral("font-size: 12px; color: #758297; border: none;")));
            auto *val = makeLabel(value, valueStyle + QStringLiteral(" border: none;"));
            val->setWordWrap(true);
            col->addWidget(val);
            metaRow->addLayout(col, stretch);
            return val;
        };

        const QString sourceRaw = session.value("source_device").toString().trimmed();
        const QString sourceText = sourceRaw.isEmpty()
            ? yiuk::i18n::text(QStringLiteral("未知"), QStringLiteral("Unknown"))
            : (sourceRaw.size() == 9 ? formatDeviceCode(sourceRaw) : sourceRaw);
        const QString purposeText = session.value("purpose").toString().trimmed();
        addMetaCol(yiuk::i18n::text(QStringLiteral("来源设备"), QStringLiteral("Source")),
                   sourceText, QStringLiteral("font-size: 13px; font-weight: 500; color: #172435;"), 0);
        addMetaCol(yiuk::i18n::text(QStringLiteral("协助用途"), QStringLiteral("Purpose")),
                   purposeText.isEmpty() ? yiuk::i18n::text(QStringLiteral("远程协助"), QStringLiteral("Remote assistance")) : purposeText,
                   QStringLiteral("font-size: 13px; font-weight: 500; color: #172435;"), 1);
        auto *remainingLabel = addMetaCol(yiuk::i18n::text(QStringLiteral("剩余时间"), QStringLiteral("Time Left")),
                                          pendingRemainingText(sessionId),
                                          QStringLiteral("font-family: Consolas, monospace; font-size: 13.5px; font-weight: 600; color: #8a5b14;"), 0);
        pendingSessionRemainingLabels.insert(sessionId, remainingLabel);
        column->addLayout(metaRow);

        connect(approve, &QPushButton::clicked, this, [this, sessionId] { applySessionDecision(sessionId, true); });
        connect(reject, &QPushButton::clicked, this, [this, sessionId] { applySessionDecision(sessionId, false); });
        pendingLayout->addWidget(card);
    }
    if (pendingPanel) pendingPanel->setVisible(!pendingIds.isEmpty());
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
    showStatusMessage(approved
        ? yiuk::i18n::text(QStringLiteral("会话已批准"), QStringLiteral("Session approved"))
        : yiuk::i18n::text(QStringLiteral("连接申请已拒绝"), QStringLiteral("Session request rejected")), 4000);
}


void MainWindow::refreshActiveSessions() {
    if (!activeLayout || !activePanel) return;
    QStringList activeIds;
    const QStringList sessionIds = sessions.keys();
    for (const QString &sessionId : sessionIds) {
        expireSessionIfNeeded(sessionId);
        const QString status = sessions.value(sessionId).value("status").toString();
        if (status == "active" || status == "approved") activeIds.append(sessionId);
    }
    std::sort(activeIds.begin(), activeIds.end());

    const auto remainingClockText = [this](const QString &sessionId) {
        const QJsonObject session = sessions.value(sessionId);
        const qint64 remainingSeconds = qMax<qint64>(0, (static_cast<qint64>(session.value("expires_at_ms").toDouble()) - QDateTime::currentMSecsSinceEpoch()) / 1000);
        return QString("%1:%2").arg(remainingSeconds / 60, 2, 10, QLatin1Char('0')).arg(remainingSeconds % 60, 2, 10, QLatin1Char('0'));
    };

    bool canUpdateInPlace = (activeIds == renderedActiveSessionIds);
    if (canUpdateInPlace) {
        for (const QString &id : activeIds) {
            const auto labels = activeSessionCardLabels.value(id);
            if (!labels.task || !labels.remaining) {
                canUpdateInPlace = false;
                break;
            }
        }
    }

    if (canUpdateInPlace) {
        for (const QString &id : activeIds) {
            const auto labels = activeSessionCardLabels.value(id);
            labels.task->setText(activeTaskSummary(id));
            labels.remaining->setText(remainingClockText(id));
        }
        activePanel->setVisible(!activeIds.isEmpty());
        refreshOpenActivityPanel();
        return;
    }

    clearLayout(activeLayout);
    renderedActiveSessionIds = activeIds;
    activeSessionCardLabels.clear();
    for (const QString &selectedSessionId : activeIds) {
        const QJsonObject session = sessions.value(selectedSessionId);
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("activeSessionCard"));
        // 淡薄荷绿渐变卡片 + 翡翠绿细边 + 左侧呼吸脉冲徽章，一眼识别实时远控会话且无子控件嵌套框线
        card->setStyleSheet(QStringLiteral(
            "QFrame#activeSessionCard { "
            "background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #f2fbf6, stop:1 #f8fdfb); "
            "border: 1px solid #bde5d0; border-radius: 14px; }"));
        auto *column = new QVBoxLayout(card);
        column->setContentsMargins(20, 16, 20, 16);
        column->setSpacing(13);

        auto *titleRow = new QHBoxLayout;
        titleRow->setContentsMargins(0, 0, 0, 0);
        titleRow->setSpacing(9);
        auto *accent = new QFrame;
        accent->setFixedSize(4, 18);
        accent->setStyleSheet(QStringLiteral("background: #16a34a; border-radius: 2px; border: none;"));
        titleRow->addWidget(accent, 0, Qt::AlignVCenter);
        titleRow->addWidget(makeLabel(
            yiuk::i18n::text(QStringLiteral("活跃会话"), QStringLiteral("Active Session")),
            QStringLiteral("font-size: 15px; font-weight: 650; color: #133827; border: none;")));
        titleRow->addWidget(makeLiveStatusPill(
            yiuk::i18n::text(QStringLiteral("远程控制中"), QStringLiteral("Live")),
            QColor("#16a34a"), QStringLiteral("#157347"), QStringLiteral("#e2f6ec"), QStringLiteral("#b6e3cb")));
        titleRow->addStretch(1);

        auto *viewActivity = makeButton(
            yiuk::i18n::text(QStringLiteral("查看活动"), QStringLiteral("View Activity")),
            QStringLiteral("QPushButton { background: #ffffff; color: #263446; border: 1px solid #cfe0d7; border-radius: 8px; font-size: 13px; font-weight: 500; padding: 0 14px; } "
                           "QPushButton:hover { background: #edf7f2; border-color: #aacbb9; }"));
        viewActivity->setFixedHeight(32);
        viewActivity->setMinimumWidth(92);

        auto *stop = makeButton(
            yiuk::i18n::text(QStringLiteral("停止会话"), QStringLiteral("Stop Session")),
            QStringLiteral("QPushButton { background: #fff5f5; color: #c4231d; border: 1px solid #f0bcbc; border-radius: 8px; font-size: 13px; font-weight: 600; padding: 0 14px; } "
                           "QPushButton:hover { background: #dc2626; color: #ffffff; border-color: #dc2626; }"));
        stop->setFixedHeight(32);
        stop->setMinimumWidth(92);

        titleRow->addWidget(viewActivity);
        titleRow->addWidget(stop);
        column->addLayout(titleRow);

        auto *divider = new QFrame;
        divider->setFixedHeight(1);
        divider->setStyleSheet(QStringLiteral("background: #dceddf; border: none;"));
        column->addWidget(divider);

        auto *metaRow = new QHBoxLayout;
        metaRow->setContentsMargins(0, 0, 0, 0);
        metaRow->setSpacing(28);
        const auto addMetaCol = [&](const QString &caption, const QString &value, const QString &valueStyle, int stretch) -> QLabel * {
            auto *col = new QVBoxLayout;
            col->setContentsMargins(0, 0, 0, 0);
            col->setSpacing(4);
            col->addWidget(makeLabel(caption, QStringLiteral("font-size: 12px; color: #5b7568; border: none;")));
            auto *val = makeLabel(value, valueStyle + QStringLiteral(" border: none;"));
            val->setTextInteractionFlags(Qt::TextSelectableByMouse);
            col->addWidget(val);
            metaRow->addLayout(col, stretch);
            return val;
        };

        const QString sourceRaw = session.value("source_device").toString().trimmed();
        const QString sourceText = sourceRaw.isEmpty()
            ? yiuk::i18n::text(QStringLiteral("未知"), QStringLiteral("Unknown"))
            : (sourceRaw.size() == 9 ? formatDeviceCode(sourceRaw) : sourceRaw);

        addMetaCol(yiuk::i18n::text(QStringLiteral("来源设备"), QStringLiteral("Source")),
                   sourceText, QStringLiteral("font-size: 13.5px; font-weight: 600; color: #172435;"), 0);
        auto *taskLabel = addMetaCol(yiuk::i18n::text(QStringLiteral("当前任务"), QStringLiteral("Current Task")),
                                     activeTaskSummary(selectedSessionId),
                                     QStringLiteral("font-size: 13.5px; font-weight: 500; color: #1f3329;"), 1);

        // 剩余时间做成干净的白底等宽计时小胶囊，强化实时倒计时视觉焦点
        auto *timeCol = new QVBoxLayout;
        timeCol->setContentsMargins(0, 0, 0, 0);
        timeCol->setSpacing(4);
        timeCol->addWidget(makeLabel(yiuk::i18n::text(QStringLiteral("剩余时间"), QStringLiteral("Time Left")),
                                     QStringLiteral("font-size: 12px; color: #5b7568; border: none;")));
        auto *remainingLabel = makeLabel(remainingClockText(selectedSessionId),
            QStringLiteral("font-family: Consolas, monospace; font-size: 14px; font-weight: 700; color: #157347; "
                           "background: #ffffff; border: 1px solid #cce7d8; border-radius: 7px; padding: 2px 10px;"));
        timeCol->addWidget(remainingLabel, 0, Qt::AlignLeft);
        metaRow->addLayout(timeCol, 0);
        activeSessionCardLabels.insert(selectedSessionId, ActiveCardLabels{taskLabel, remainingLabel});
        column->addLayout(metaRow);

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
    activePanel->setVisible(!activeIds.isEmpty());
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
    showStatusMessage(yiuk::i18n::text(QStringLiteral("会话已关闭"), QStringLiteral("Session closed")), 3000);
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
    showStatusMessage(yiuk::i18n::text(
        QStringLiteral("平台连接已断开，远程协助已中断"),
        QStringLiteral("Platform disconnected; remote session interrupted")), 5000);
    // 关闭模态框必须发生在会话已被标为 interrupted 之后：applySessionDecision()
    // 会因状态不再是 pending_approval 而早退，不会误报“用户拒绝了会话”。
    if (approvalDialog) approvalDialog->reject();
    if (certificateDialog) certificateDialog->reject();
}

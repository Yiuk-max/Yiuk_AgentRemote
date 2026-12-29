#include "mainwindow.h"

#include "yiukdialog.h"


QWidget *MainWindow::createHomePage() {
    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(57, 22, 57, 22);
    layout->setSpacing(0);
    auto *heading = new QHBoxLayout;
    heading->addWidget(makeLabel(yiuk::i18n::text(QStringLiteral("主页"), QStringLiteral("Home")), "font-size: 22px; font-weight: 650; color: #1d2939;"));
    heading->addStretch();
    layout->addLayout(heading);
    layout->addSpacing(18);

    auto *identity = new QFrame;
    identity->setObjectName("identityPanel");
    auto *identityLayout = new QHBoxLayout(identity);
    identityLayout->setContentsMargins(22, 18, 22, 18);
    identityLayout->setSpacing(18);
    auto *deviceColumn = new QVBoxLayout;
    deviceColumn->setSpacing(9);
    deviceColumn->addWidget(makeLabel(yiuk::i18n::text(QStringLiteral("本机设备码"), QStringLiteral("Device Code")), "color: #758297; font-size: 13px;"));
    auto *codeRow = new QHBoxLayout;
    homeDeviceCodeValue = makeLabel(deviceCode, "font-size: 27px; font-weight: 500; color: #172435;");
    codeRow->addWidget(homeDeviceCodeValue);
    codeRow->addSpacing(5);
    auto *copyCode = iconButton(Glyph::Copy, yiuk::i18n::text(QStringLiteral("复制设备码"), QStringLiteral("Copy device code")));
    codeRow->addWidget(copyCode);
    codeRow->addStretch();
    deviceColumn->addLayout(codeRow);
    identityLayout->addLayout(deviceColumn, 1);

    auto *separator = new QFrame;
    separator->setFrameShape(QFrame::VLine);
    separator->setStyleSheet("color: #e0e5eb;");
    identityLayout->addWidget(separator);

    auto *passwordColumn = new QVBoxLayout;
    passwordColumn->setSpacing(9);
    passwordColumn->addWidget(makeLabel(yiuk::i18n::text(QStringLiteral("连接密码"), QStringLiteral("Temporary Password")), "color: #758297; font-size: 13px;"));
    auto *passwordRow = new QHBoxLayout;
    passwordRow->setContentsMargins(0, 0, 0, 0);
    passwordValue = makeLabel("********", "font-family: Consolas, monospace; font-size: 13px; color: #172435;");
    passwordValue->setMinimumHeight(32);
    passwordValue->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    passwordRow->addWidget(passwordValue, 1);
    passwordColumn->addLayout(passwordRow);
    auto *passwordActions = new QHBoxLayout;
    passwordActions->setContentsMargins(0, 0, 0, 0);
    passwordActions->addStretch();
    auto *copyPassword = iconButton(Glyph::Copy, yiuk::i18n::text(QStringLiteral("复制密码"), QStringLiteral("Copy password")));
    togglePassword = iconButton(Glyph::EyeOff, yiuk::i18n::text(QStringLiteral("显示密码"), QStringLiteral("Show password")));
    togglePassword->setIcon(QIcon(QStringLiteral(":/icons/eye-closed.svg")));
    togglePassword->setObjectName("passwordEye");
    togglePassword->setCheckable(true);
    auto *refreshPassword = iconButton(Glyph::Refresh, yiuk::i18n::text(QStringLiteral("重新生成密码"), QStringLiteral("Regenerate password")));
    passwordActions->addWidget(copyPassword);
    passwordActions->addWidget(togglePassword);
    passwordActions->addWidget(refreshPassword);
    passwordColumn->addLayout(passwordActions);
    identityLayout->addLayout(passwordColumn, 1);
    layout->addWidget(identity);

    if (!passwordHideTimer) {
        passwordHideTimer = new QTimer(this);
        passwordHideTimer->setSingleShot(true);
        passwordHideTimer->setInterval(60 * 1000);
        connect(passwordHideTimer, &QTimer::timeout, this, [this] {
            if (!passwordVisible) return;
            if (togglePassword) {
                togglePassword->setChecked(false);
            } else {
                passwordVisible = false;
                if (passwordValue) passwordValue->setText(QStringLiteral("********"));
            }
        });
    }

    connect(copyCode, &QPushButton::clicked, this, [this, copyCode] {
        copyToClipboard(deviceCode, yiuk::i18n::text(QStringLiteral("设备码已复制"), QStringLiteral("Device code copied")));
        flashButtonGreen(copyCode);
    });
    connect(togglePassword, &QPushButton::toggled, this, [this](bool visible) {
        passwordVisible = visible;
        if (passwordHideTimer) {
            if (passwordVisible) passwordHideTimer->start();
            else passwordHideTimer->stop();
        }
        passwordValue->setText(passwordVisible ? formatTemporaryPassword(temporaryPassword) : "********");
        togglePassword->setIcon(QIcon(passwordVisible ? QStringLiteral(":/icons/eye-open.svg")
                                                       : QStringLiteral(":/icons/eye-closed.svg")));
        togglePassword->setToolTip(passwordVisible
            ? yiuk::i18n::text(QStringLiteral("隐藏密码"), QStringLiteral("Hide password"))
            : yiuk::i18n::text(QStringLiteral("显示密码"), QStringLiteral("Show password")));
    });
    connect(copyPassword, &QPushButton::clicked, this, [this, copyPassword] {
        copyToClipboard(temporaryPassword, yiuk::i18n::text(QStringLiteral("密码已复制"), QStringLiteral("Password copied")));
        flashButtonGreen(copyPassword);
    });
    connect(refreshPassword, &QPushButton::clicked, this, [this] {
        if (!platform || !platform->isConnected()) {
            showStatusMessage(yiuk::i18n::text(
                QStringLiteral("请先连接平台，再手动更新连接密码"),
                QStringLiteral("Connect to the platform before rotating the password")), 2500);
            return;
        }
        temporaryPassword = generateTemporaryPassword(32);
        ++passwordVersion;
        platform->updateTemporaryPassword(temporaryPassword, passwordVersion, platform->config().ttlSeconds);
        showStatusMessage(yiuk::i18n::text(
            QStringLiteral("正在手动更新连接密码"),
            QStringLiteral("Updating temporary password…")), 1800);
    });

    layout->addSpacing(16);
    pendingPanel = new QWidget;
    pendingPanel->setVisible(false);
    pendingLayout = new QVBoxLayout(pendingPanel);
    pendingLayout->setContentsMargins(0, 0, 0, 0);
    pendingLayout->setSpacing(10);
    layout->addWidget(pendingPanel);
    activePanel = new QWidget;
    activePanel->setVisible(false);
    activeLayout = new QVBoxLayout(activePanel);
    activeLayout->setContentsMargins(0, 0, 0, 0);
    activeLayout->setSpacing(10);
    layout->addWidget(activePanel);
    sessionTimer = new QTimer(this);
    sessionTimer->setInterval(1000);
    connect(sessionTimer, &QTimer::timeout, this, [this] { refreshActiveSessions(); });
    sessionTimer->start();

    layout->addStretch();
    homePage = content;
    return content;
}


void MainWindow::lookupDeviceBeforeConnecting(const QString &deviceId) {
    if (!platform || !platform->isConnected()) {
        showInfoMessage(this,
                        yiuk::i18n::text(QStringLiteral("远程平台未连接"), QStringLiteral("Platform Not Connected")),
                        yiuk::i18n::text(QStringLiteral("请先在设置中连接平台服务器。"), QStringLiteral("Connect to the platform server in Settings first.")));
        return;
    }
    if (!pendingDeviceLookupCorrelationId.isEmpty()) return;
    pendingDeviceLookupCorrelationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    pendingDeviceLookupDeviceId = deviceId;
    platform->listDevices(pendingDeviceLookupCorrelationId);
    showStatusMessage(yiuk::i18n::text(QStringLiteral("正在查询设备…"), QStringLiteral("Looking up device…")), 2000);
    const QString requestId = pendingDeviceLookupCorrelationId;
    QTimer::singleShot(6000, this, [this, requestId] {
        if (pendingDeviceLookupCorrelationId != requestId) return;
        pendingDeviceLookupCorrelationId.clear();
        pendingDeviceLookupDeviceId.clear();
        showWarningMessage(this,
                           yiuk::i18n::text(QStringLiteral("设备查询超时"), QStringLiteral("Device Lookup Timed Out")),
                           yiuk::i18n::text(QStringLiteral("请稍后重试。"), QStringLiteral("Please try again later.")));
    });
}


void MainWindow::promptAndRequestConnection(const QString &deviceId) {
    if (hasOtherLiveSession()) {
        showWarningMessage(this,
                           yiuk::i18n::text(QStringLiteral("已有活动会话"), QStringLiteral("Active Session Exists")),
                           yiuk::i18n::text(QStringLiteral("请先结束当前会话。"), QStringLiteral("End the current session first.")));
        return;
    }
    if (!platform || !platform->isConnected()) return;
    QString temporary;
    if (!askText(this,
                 yiuk::i18n::text(QStringLiteral("连接设备"), QStringLiteral("Connect to Device")),
                 yiuk::i18n::text(QStringLiteral("留空则等待对方批准"), QStringLiteral("Leave blank to wait for approval")),
                 QLineEdit::Password, QString(), &temporary))
        return;
    if (!temporary.isEmpty() && temporary.size() < 32) {
        showWarningMessage(this,
                           yiuk::i18n::text(QStringLiteral("临时密码无效"), QStringLiteral("Invalid Temporary Password")),
                           yiuk::i18n::text(QStringLiteral("至少需要 32 个字符。"), QStringLiteral("Must be at least 32 characters.")));
        return;
    }
    QString purpose;
    if (!askText(this,
                 yiuk::i18n::text(QStringLiteral("协助用途"), QStringLiteral("Purpose")),
                 yiuk::i18n::text(QStringLiteral("本次用途"), QStringLiteral("Session purpose")),
                 QLineEdit::Normal,
                 yiuk::i18n::text(QStringLiteral("远程协助"), QStringLiteral("Remote assistance")), &purpose) || purpose.isEmpty())
        return;
    platform->requestSession(deviceId, purpose, temporary);
    showStatusMessage(temporary.isEmpty()
        ? yiuk::i18n::text(QStringLiteral("已发送连接申请"), QStringLiteral("Connection request sent"))
        : yiuk::i18n::text(QStringLiteral("正在建立直接连接"), QStringLiteral("Establishing direct connection")), 4000);
}

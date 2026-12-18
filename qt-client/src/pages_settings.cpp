#include "mainwindow.h"

#include "yiukdialog.h"

#include <QSignalBlocker>


QWidget *MainWindow::createSettingsPage() {
    QVBoxLayout *layout = nullptr;
    settingsPage = pageShell("设置", QString(), &layout);
    layout->setContentsMargins(57, 16, 57, 10);

    auto *settingsBody = new QVBoxLayout;
    settingsBody->setContentsMargins(0, 0, 0, 0);
    settingsBody->setSpacing(0);

    auto *settingsScroll = new QScrollArea;
    settingsScroll->setObjectName("settingsScroll");
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    settingsScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *settingsContent = new QWidget;
    auto *settingsContentLayout = new QVBoxLayout(settingsContent);
    settingsContentLayout->setContentsMargins(0, 0, 0, 8);
    settingsContentLayout->setSpacing(8);
    settingsScroll->setWidget(settingsContent);
    settingsBody->addWidget(settingsScroll, 1);
    layout->addLayout(settingsBody, 1);

    auto addSectionHeader = [](QVBoxLayout *sectionLayout, const QString &title, const QString &description) {
        sectionLayout->addWidget(makeLabel(title, "font-size: 16px; font-weight: 650; color: #263446;"));
        if (!description.isEmpty()) {
            auto *descriptionLabel = makeLabel(description, "font-size: 12px; color: #7a8798;");
            descriptionLabel->setWordWrap(true);
            sectionLayout->addWidget(descriptionLabel);
        }
    };
    auto addFormRow = [](QVBoxLayout *sectionLayout, const QString &labelText, QWidget *control) {
        auto *row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(14);
        auto *label = makeLabel(labelText);
        label->setObjectName("settingsFieldLabel");
        label->setFixedWidth(96);
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        row->addWidget(label);
        row->addWidget(control, 1);
        sectionLayout->addLayout(row);
    };
    auto makeSettingsCard = []() {
        auto *card = new QFrame;
        card->setObjectName("settingsCard");
        auto *cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(16, 10, 16, 10);
        cardLayout->setSpacing(7);
        return qMakePair(card, cardLayout);
    };

    auto *risk = makeLabel("PowerShell 以当前 Windows 用户权限运行，不是沙箱。",
                           "font-size: 12px; color: #8a5b14; background: #fff6e5; "
                           "border: 1px solid #f3dfb0; border-radius: 6px; padding: 7px 9px;");
    settingsContentLayout->addWidget(risk);

    auto platformParts = makeSettingsCard();
    QFrame *platformSection = platformParts.first;
    QVBoxLayout *platformLayout = platformParts.second;
    addSectionHeader(platformLayout, "平台服务", "");
    platformAddress = new QLineEdit;
    platformAddress->setObjectName("settingsField");
    platformAddress->setMinimumHeight(32);
    platformAddress->setPlaceholderText(PlatformClient::defaultAddress());
    platformAddress->setToolTip("填服务器地址即可，例如 103.185.248.64:29564");
    addFormRow(platformLayout, "服务器地址", platformAddress);

    platformTls = new QCheckBox("使用 TLS");
    platformTls->setChecked(true);
    addFormRow(platformLayout, "连接安全", platformTls);

    auto *platformActionRow = new QHBoxLayout;
    platformActionRow->setContentsMargins(110, 1, 0, 0);
    platformActionRow->setSpacing(12);
    platformConnectButton = makePrimaryButton(QStringLiteral("连接平台"), 40);
    platformConnectButton->setMinimumWidth(120);
    platformActionRow->addWidget(platformConnectButton);
    auto *resetDefaults = makeButton(QStringLiteral("恢复默认"));
    resetDefaults->setMinimumHeight(40);
    platformActionRow->addWidget(resetDefaults);
    platformActionRow->addStretch();
    platformLayout->addLayout(platformActionRow);
    settingsContentLayout->addWidget(platformSection);

    auto *agentSection = new QFrame;
    agentSection->setObjectName("settingsCard");
    auto *agentLayout = new QHBoxLayout(agentSection);
    agentLayout->setContentsMargins(16, 8, 16, 8);
    agentLayout->setSpacing(8);
    agentLayout->addWidget(makeLabel("Agent / MCP 接入", "font-size: 16px; font-weight: 650; color: #263446;"));
    auto *copyMcpPrompt = iconButton(Glyph::Copy, "复制 MCP 安装提示词");
    agentLayout->addWidget(copyMcpPrompt);
    agentLayout->addStretch();
    settingsContentLayout->addWidget(agentSection);
    connect(copyMcpPrompt, &QPushButton::clicked, this, [this] { copyMcpSetupPrompt(); });

    auto *dataSection = new QFrame;
    dataSection->setObjectName("settingsCard");
    auto *dataLayout = new QHBoxLayout(dataSection);
    dataLayout->setContentsMargins(16, 8, 16, 8);
    auto *dataTitle = makeLabel("本地数据", "font-size: 16px; font-weight: 650; color: #263446;");
    dataLayout->addWidget(dataTitle);
    dataLayout->addStretch();
    auto *clearHistory = makeDangerButton(QStringLiteral("清除本地会话和任务记录"));
    dataLayout->addWidget(clearHistory);
    settingsContentLayout->addWidget(dataSection);
    settingsContentLayout->addStretch();

    connect(platformConnectButton, &QPushButton::clicked, this, [this] {
        if (!platform) return;
        savePlatformConfig();
        // 判定与文案同源：连接/连接中 → 断开，否则连接。
        const QString state = platform->state();
        const bool connected = platform->isConnected();
        const bool connecting = state == "connecting" || state == "authenticating";
        // state() 与 isConnected() 互相矛盾时，以“能断开就断开，否则连接”为序：
        // isConnected() 为真一定走断开；否则即便 state() 自称 connected 也走连接。
        const bool contradictory = (connected && state != "connected") || (!connected && state == "connected");
        if (connected || connecting) {
            showStatusMessage(contradictory ? "平台状态异常，正在断开平台连接…" : "正在断开平台连接…", 3000);
            platform->disconnectFromPlatform();
        } else {
            showStatusMessage(contradictory ? "平台状态异常，正在连接平台…" : "正在连接平台…", 3000);
            platform->connectToPlatform();
        }
        // 无条件刷新：无论走哪个分支都重算一遍界面文案，杜绝“点了没反应”。
        refreshPlatformUi();
    });
    connect(platformAddress, &QLineEdit::editingFinished, this, [this] {
        if (platformAddress) {
            const QString address = PlatformClient::normalizeAddress(platformAddress->text());
            if (address != platformAddress->text()) {
                const QSignalBlocker block(platformAddress);
                platformAddress->setText(address);
            }
            if (platform) {
                PlatformClient::Config cfg = platform->config();
                if (PlatformClient::normalizeAddress(cfg.address) != address) {
                    // 不同服务器代表不同身份，不能沿用之前对证书的信任
                    cfg.pinnedFingerprint.clear();
                    platform->setConfig(cfg);
                }
            }
        }
        savePlatformConfig();
    });
    connect(platformTls, &QCheckBox::toggled, this, [this] { savePlatformConfig(); });
    connect(resetDefaults, &QPushButton::clicked, this, [this] {
        const QString address = PlatformClient::defaultAddress();
        if (platformAddress) {
            const QSignalBlocker block(platformAddress);
            platformAddress->setText(address);
        }
        if (platformTls) {
            const QSignalBlocker block(platformTls);
            platformTls->setChecked(true);
        }
        if (platform) {
            PlatformClient::Config cfg = platform->config();
            if (PlatformClient::normalizeAddress(cfg.address) != address) cfg.pinnedFingerprint.clear();
            cfg.address = address;
            cfg.tls = true;
            cfg.playerPassword = PlatformClient::defaultPlayerPassword();
            platform->setConfig(cfg);
        }
        savePlatformConfig();
        showStatusMessage("已恢复默认设置", 2500);
    });
    connect(clearHistory, &QPushButton::clicked, this, [this] {
        if (!askConfirm(this, "清除本地记录",
                        "清除所有本机会话和任务记录？正在运行的任务不受影响，且无法恢复。",
                        "清除记录"))
            return;
        sessions.clear();
        tasks.clear();
        persistSessionState();
        refreshSessionsPage();
        refreshActiveSessions();
    });
    return settingsPage;
}

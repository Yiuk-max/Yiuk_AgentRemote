#include "mainwindow.h"

#include "yiukdialog.h"

#include <QSignalBlocker>
#include <QComboBox>
#include <QFileInfo>

namespace {

QString routingModeDescription(const QString &mode) {
    if (mode == QLatin1String("structured"))
        return QStringLiteral("只通过 UIA 查找，不会改用 OCR；find_on_screen 可先查已连接浏览器的焦点页 DOM。");
    if (mode == QLatin1String("visual"))
        return QStringLiteral("直接用 OCR 从画面识别文字，适合控件树不完整的软件。");
    if (mode == QLatin1String("pixel"))
        return QStringLiteral("不做文字定位，返回截图供 Agent 按截图坐标操作。");
    return QStringLiteral("先读 UIA 控件或网页 DOM，未命中时再用 OCR。适合大多数软件。");
}

bool validRoutingMode(const QString &mode) {
    return mode == QLatin1String("auto") || mode == QLatin1String("structured") ||
           mode == QLatin1String("visual") || mode == QLatin1String("pixel");
}

bool validRoutingExecutable(const QString &executable) {
    return !executable.isEmpty() && !executable.contains(QLatin1Char('/')) &&
           !executable.contains(QLatin1Char('\\')) && executable.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive);
}

void populateRoutingModeChoice(QComboBox *choice, const QString &mode) {
    choice->addItem(QStringLiteral("自动（推荐）"), QStringLiteral("auto"));
    choice->addItem(QStringLiteral("控件优先"), QStringLiteral("structured"));
    choice->addItem(QStringLiteral("OCR 视觉识别"), QStringLiteral("visual"));
    choice->addItem(QStringLiteral("截图坐标"), QStringLiteral("pixel"));
    choice->setToolTip(QStringLiteral("自动：控件/网页 DOM 优先，未命中时 OCR；控件优先：只查 UIA，浏览器 find_on_screen 可查焦点页 DOM；OCR：直接读屏；截图坐标：不做文字定位。"));
    const int index = choice->findData(mode);
    choice->setCurrentIndex(index < 0 ? 0 : index);
}

}  // namespace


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

    auto *modeControl = new QWidget;
    auto *modeRow = new QHBoxLayout(modeControl);
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->setSpacing(10);
    platformModeLabel = makeLabel(QString(), QStringLiteral("font-size: 13px; font-weight: 600; color: #263446;"));
    platformModeButton = makeButton(QStringLiteral("切换到本地模式"));
    platformModeButton->setMinimumHeight(34);
    modeRow->addWidget(platformModeLabel, 1);
    modeRow->addWidget(platformModeButton);
    addFormRow(platformLayout, "运行模式", modeControl);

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

    auto routingParts = makeSettingsCard();
    QFrame *routingSection = routingParts.first;
    QVBoxLayout *routingLayout = routingParts.second;
    addSectionHeader(routingLayout, "软件交互规则",
                     "为特定软件指定界面识别方式。只填写 exe 文件名，例如 msedge.exe；不要填写路径。没有单独规则的软件使用自动模式。规则只保存在这台设备上。");

    auto *routingEntryRow = new QHBoxLayout;
    routingEntryRow->setSpacing(10);
    auto *routingExecutableInput = new QLineEdit;
    routingExecutableInput->setObjectName(QStringLiteral("settingsField"));
    routingExecutableInput->setMinimumHeight(42);
    routingExecutableInput->setPlaceholderText(QStringLiteral("输入软件 exe 名称，例如 msedge.exe"));
    routingExecutableInput->setToolTip(QStringLiteral("可在任务管理器的“详细信息”页查看映像名称。只输入文件名，不需要路径。"));
    auto *addRouting = makePrimaryButton(QStringLiteral("添加规则"), 42);
    addRouting->setMinimumWidth(112);
    routingEntryRow->addWidget(routingExecutableInput, 1);
    routingEntryRow->addWidget(addRouting);
    routingLayout->addLayout(routingEntryRow);
    auto *routingHint = makeLabel(QStringLiteral("查找 exe 名：打开任务管理器 → 详细信息 → 映像名称。"),
                                  QStringLiteral("font-size: 11px; color: #7a8798;"));
    routingLayout->addWidget(routingHint);

    auto *routingHeader = new QHBoxLayout;
    routingHeader->addWidget(makeLabel(QStringLiteral("已添加的软件"),
                                       QStringLiteral("font-size: 13px; font-weight: 600; color: #455468;")));
    routingHeader->addStretch();
    appRoutingCountLabel = makeLabel(QString(), QStringLiteral("font-size: 12px; color: #7a8798;"));
    routingHeader->addWidget(appRoutingCountLabel);
    routingLayout->addLayout(routingHeader);

    auto *routingRulesContainer = new QWidget;
    appRoutingRulesLayout = new QVBoxLayout(routingRulesContainer);
    appRoutingRulesLayout->setContentsMargins(0, 0, 0, 0);
    appRoutingRulesLayout->setSpacing(8);
    appRoutingEmptyState = new QFrame;
    appRoutingEmptyState->setObjectName(QStringLiteral("routingEmptyState"));
    auto *emptyLayout = new QHBoxLayout(appRoutingEmptyState);
    emptyLayout->setContentsMargins(14, 12, 14, 12);
    emptyLayout->setSpacing(12);
    auto *emptyBadge = makeLabel(QStringLiteral("AUTO"),
        QStringLiteral("font-size: 10px; font-weight: 700; color: #1769c2; background: #e8f1fd; border-radius: 8px; padding: 7px 8px;"));
    emptyLayout->addWidget(emptyBadge, 0, Qt::AlignTop);
    auto *emptyText = new QVBoxLayout;
    emptyText->setSpacing(3);
    emptyText->addWidget(makeLabel(QStringLiteral("当前所有软件都使用自动模式"),
                                   QStringLiteral("font-size: 13px; font-weight: 600; color: #334155;")));
    auto *emptyDescription = makeLabel(QStringLiteral("添加 exe 名称后，就能单独设置这个软件的识别方式。"),
                                       QStringLiteral("font-size: 12px; color: #7a8798;"));
    emptyDescription->setWordWrap(true);
    emptyText->addWidget(emptyDescription);
    emptyLayout->addLayout(emptyText, 1);
    appRoutingRulesLayout->addWidget(appRoutingEmptyState);
    routingLayout->addWidget(routingRulesContainer);
    settingsContentLayout->addWidget(routingSection);

    QSettings routingSettings;
    routingSettings.beginGroup(QStringLiteral("routing/applicationModes"));
    for (const QString &processName : routingSettings.allKeys()) {
        const QString executable = QFileInfo(processName).fileName().toLower();
        const QString storedMode = routingSettings.value(processName).toString();
        if (validRoutingExecutable(executable))
            appRoutingModes.insert(executable, validRoutingMode(storedMode) ? storedMode : QStringLiteral("auto"));
    }
    routingSettings.endGroup();
    refreshAppRoutingRules();

    const auto addTypedRule = [this, routingExecutableInput] {
        const QString raw = routingExecutableInput->text().trimmed();
        if (raw.isEmpty()) {
            showStatusMessage(QStringLiteral("请输入软件 exe 名称，例如 msedge.exe"), 2500);
            routingExecutableInput->setFocus();
            return;
        }
        if (!validRoutingExecutable(raw)) {
            showWarningMessage(this, QStringLiteral("exe 名称格式不正确"),
                               QStringLiteral("只填写 exe 文件名，例如 msedge.exe；不要填写文件夹路径。"));
            routingExecutableInput->setFocus();
            return;
        }
        const QString executable = raw.toLower();
        if (appRoutingModes.contains(executable)) {
            showStatusMessage(QStringLiteral("%1 已有规则，可直接修改下方模式").arg(executable), 3000);
            routingExecutableInput->clear();
            return;
        }
        appRoutingModes.insert(executable, QStringLiteral("auto"));
        saveAppRoutingConfig();
        refreshAppRoutingRules();
        routingExecutableInput->clear();
        showStatusMessage(QStringLiteral("已添加 %1，默认使用自动模式").arg(executable), 2500);
    };
    connect(addRouting, &QPushButton::clicked, this, addTypedRule);
    connect(routingExecutableInput, &QLineEdit::returnPressed, this, addTypedRule);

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
    connect(platformModeButton, &QPushButton::clicked, this, [this] {
        switchPlatformMode(!isLocalMode());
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
        refreshPlatformModeUi();
    });
    connect(platformTls, &QCheckBox::toggled, this, [this] {
        savePlatformConfig();
        refreshPlatformModeUi();
    });
    connect(resetDefaults, &QPushButton::clicked, this, [this] {
        stopLocalPlatformProcesses();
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
        refreshPlatformModeUi();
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

void MainWindow::saveAppRoutingConfig() {
    QSettings settings;
    settings.beginGroup(QStringLiteral("routing/applicationModes"));
    settings.remove(QString());
    for (auto it = appRoutingModes.cbegin(); it != appRoutingModes.cend(); ++it) {
        const QString executable = it.key().trimmed().toLower();
        if (!validRoutingExecutable(executable) || !validRoutingMode(it.value()))
            continue;
        settings.setValue(executable, it.value());
    }
    settings.endGroup();
    settings.sync();
}

void MainWindow::refreshAppRoutingRules() {
    if (!appRoutingRulesLayout || !appRoutingEmptyState) return;

    while (appRoutingRulesLayout->count() > 0) {
        QLayoutItem *item = appRoutingRulesLayout->takeAt(0);
        if (item->widget() && item->widget() != appRoutingEmptyState) item->widget()->deleteLater();
        delete item;
    }

    QStringList executables = appRoutingModes.keys();
    executables.sort(Qt::CaseInsensitive);
    if (executables.isEmpty()) {
        appRoutingEmptyState->setVisible(true);
        appRoutingRulesLayout->addWidget(appRoutingEmptyState);
    } else {
        appRoutingEmptyState->setVisible(false);
        for (const QString &executable : executables) addAppRoutingRule(executable, appRoutingModes.value(executable));
    }
    if (appRoutingCountLabel)
        appRoutingCountLabel->setText(QStringLiteral("%1 条规则").arg(executables.size()));
}

void MainWindow::addAppRoutingRule(const QString &executable, const QString &mode) {
    if (!appRoutingRulesLayout || !validRoutingMode(mode)) return;
    const QString normalizedExecutable = executable.trimmed().toLower();
    if (!validRoutingExecutable(normalizedExecutable)) return;
    appRoutingModes.insert(normalizedExecutable, mode);

    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("routingRuleCard"));
    auto *row = new QHBoxLayout(card);
    row->setContentsMargins(12, 10, 12, 10);
    row->setSpacing(12);

    auto *identity = new QVBoxLayout;
    identity->setSpacing(2);
    auto *exeLabel = makeLabel(normalizedExecutable,
                               QStringLiteral("font-size: 13px; font-weight: 650; color: #263446;"));
    exeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    identity->addWidget(exeLabel);
    identity->addWidget(makeLabel(QStringLiteral("软件 exe 名称"),
                                  QStringLiteral("font-size: 11px; color: #8995a5;")));
    row->addLayout(identity, 1);

    auto *modeColumn = new QVBoxLayout;
    modeColumn->setSpacing(3);
    auto *choice = new QComboBox;
    choice->setObjectName(QStringLiteral("settingsField"));
    choice->setMinimumWidth(154);
    populateRoutingModeChoice(choice, mode);
    auto *description = makeLabel(routingModeDescription(mode),
                                  QStringLiteral("font-size: 11px; color: #7a8798;"));
    description->setWordWrap(true);
    modeColumn->addWidget(choice);
    modeColumn->addWidget(description);
    row->addLayout(modeColumn, 2);

    auto *remove = makeButton(QStringLiteral("删除"));
    remove->setMinimumHeight(34);
    row->addWidget(remove, 0, Qt::AlignVCenter);
    appRoutingRulesLayout->addWidget(card);

    connect(choice, &QComboBox::currentIndexChanged, this, [this, normalizedExecutable, choice, description](int) {
        const QString selectedMode = choice->currentData().toString();
        if (!validRoutingMode(selectedMode)) return;
        appRoutingModes.insert(normalizedExecutable, selectedMode);
        description->setText(routingModeDescription(selectedMode));
        saveAppRoutingConfig();
    });
    connect(remove, &QPushButton::clicked, this, [this, normalizedExecutable] {
        appRoutingModes.remove(normalizedExecutable);
        saveAppRoutingConfig();
        refreshAppRoutingRules();
        showStatusMessage(QStringLiteral("已删除 %1 的规则").arg(normalizedExecutable), 2500);
    });
}

#include "mainwindow.h"

#include "yiukcombobox.h"
#include "yiukdialog.h"

#include <QSignalBlocker>
#include <QComboBox>
#include <QFileInfo>

namespace {

bool validRoutingMode(const QString &mode) {
    return mode == QLatin1String("auto") || mode == QLatin1String("structured") ||
           mode == QLatin1String("visual") || mode == QLatin1String("pixel");
}

bool validRoutingExecutable(const QString &executable) {
    return !executable.isEmpty() && !executable.contains(QLatin1Char('/')) &&
           !executable.contains(QLatin1Char('\\')) && executable.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive);
}

void populateRoutingModeChoice(QComboBox *choice, const QString &mode) {
    choice->addItem(yiuk::i18n::text(QStringLiteral("自动（推荐）"), QStringLiteral("Auto (Recommended)")), QStringLiteral("auto"));
    choice->addItem(yiuk::i18n::text(QStringLiteral("控件优先"), QStringLiteral("Controls First")), QStringLiteral("structured"));
    choice->addItem(yiuk::i18n::text(QStringLiteral("OCR 视觉识别"), QStringLiteral("OCR Vision")), QStringLiteral("visual"));
    choice->addItem(yiuk::i18n::text(QStringLiteral("截图坐标"), QStringLiteral("Screenshot Coordinates")), QStringLiteral("pixel"));
    const int index = choice->findData(mode);
    choice->setCurrentIndex(index < 0 ? 0 : index);
}

}  // namespace


QWidget *MainWindow::createSettingsPage() {
    QVBoxLayout *layout = nullptr;
    settingsPage = pageShell(yiuk::i18n::text(QStringLiteral("设置"), QStringLiteral("Settings")), QString(), &layout);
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

    auto addSectionHeader = [](QVBoxLayout *sectionLayout, const QString &title) {
        sectionLayout->addWidget(makeLabel(title, "font-size: 16px; font-weight: 650; color: #263446;"));
    };
    auto addFormRow = [](QVBoxLayout *sectionLayout, const QString &labelText, QWidget *control) {
        auto *row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(14);
        auto *label = makeLabel(labelText);
        label->setObjectName("settingsFieldLabel");
        label->setFixedWidth(112);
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

    auto *risk = makeLabel(yiuk::i18n::text(
                               QStringLiteral("PowerShell 以当前 Windows 用户权限运行，不是沙箱。"),
                               QStringLiteral("PowerShell runs with the current Windows user's permissions and is not sandboxed.")),
                           "font-size: 12px; color: #8a5b14; background: #fff6e5; "
                           "border: 1px solid #f3dfb0; border-radius: 6px; padding: 7px 9px;");
    settingsContentLayout->addWidget(risk);

    auto languageParts = makeSettingsCard();
    QFrame *languageSection = languageParts.first;
    QVBoxLayout *languageLayout = languageParts.second;
    auto *languageChoice = new YiukComboBox;
    languageChoice->addItem(QStringLiteral("中文"), QStringLiteral("zh"));
    languageChoice->addItem(QStringLiteral("English"), QStringLiteral("en"));
    const int currentLangIndex = languageChoice->findData(yiuk::i18n::currentLanguageCode());
    languageChoice->setCurrentIndex(currentLangIndex < 0 ? 0 : currentLangIndex);
    // Keep the setting label strictly as "Language" regardless of the active UI language.
    addFormRow(languageLayout, QStringLiteral("Language"), languageChoice);
    settingsContentLayout->addWidget(languageSection);
    connect(languageChoice, &QComboBox::currentIndexChanged, this, [this, languageChoice](int) {
        const QString selectedCode = languageChoice->currentData().toString();
        if (selectedCode == yiuk::i18n::currentLanguageCode()) return;
        yiuk::i18n::setLanguageByCode(selectedCode);
        QTimer::singleShot(0, this, [this] { rebuildUiForLanguage(); });
    });

    auto platformParts = makeSettingsCard();
    QFrame *platformSection = platformParts.first;
    QVBoxLayout *platformLayout = platformParts.second;
    addSectionHeader(platformLayout, yiuk::i18n::text(QStringLiteral("平台服务"), QStringLiteral("Platform Service")));

    auto *modeControl = new QWidget;
    auto *modeRow = new QHBoxLayout(modeControl);
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->setSpacing(10);
    platformModeLabel = makeLabel(QString(), QStringLiteral("font-size: 13px; font-weight: 600; color: #263446;"));
    platformModeButton = makeButton(yiuk::i18n::text(QStringLiteral("切换到本地模式"), QStringLiteral("Switch to Local Mode")));
    platformModeButton->setMinimumHeight(34);
    modeRow->addWidget(platformModeLabel, 1);
    modeRow->addWidget(platformModeButton);
    addFormRow(platformLayout, yiuk::i18n::text(QStringLiteral("运行模式"), QStringLiteral("Mode")), modeControl);

    platformAddress = new QLineEdit;
    platformAddress->setObjectName("settingsField");
    platformAddress->setMinimumHeight(32);
    platformAddress->setPlaceholderText(PlatformClient::defaultAddress());
    platformAddress->setToolTip(yiuk::i18n::text(
        QStringLiteral("填服务器地址即可，例如 103.185.248.64:29564"),
        QStringLiteral("Enter server address, e.g. 103.185.248.64:29564")));
    addFormRow(platformLayout, yiuk::i18n::text(QStringLiteral("服务器地址"), QStringLiteral("Server Address")), platformAddress);

    platformTls = new QCheckBox(yiuk::i18n::text(QStringLiteral("使用 TLS"), QStringLiteral("Use TLS")));
    platformTls->setChecked(true);
    addFormRow(platformLayout, yiuk::i18n::text(QStringLiteral("连接安全"), QStringLiteral("Security")), platformTls);

    auto *platformActionRow = new QHBoxLayout;
    platformActionRow->setContentsMargins(126, 1, 0, 0);
    platformActionRow->setSpacing(12);
    platformConnectButton = makePrimaryButton(yiuk::i18n::text(QStringLiteral("连接平台"), QStringLiteral("Connect")), 40);
    platformConnectButton->setMinimumWidth(120);
    platformActionRow->addWidget(platformConnectButton);
    auto *resetDefaults = makeButton(yiuk::i18n::text(QStringLiteral("恢复默认"), QStringLiteral("Reset Defaults")));
    resetDefaults->setMinimumHeight(40);
    platformActionRow->addWidget(resetDefaults);
    platformActionRow->addStretch();
    platformLayout->addLayout(platformActionRow);
    settingsContentLayout->addWidget(platformSection);

    auto routingParts = makeSettingsCard();
    QFrame *routingSection = routingParts.first;
    QVBoxLayout *routingLayout = routingParts.second;
    addSectionHeader(routingLayout, yiuk::i18n::text(QStringLiteral("软件交互规则"), QStringLiteral("App Interaction Rules")));

    auto *routingEntryRow = new QHBoxLayout;
    routingEntryRow->setSpacing(10);
    auto *routingExecutableInput = new QLineEdit;
    routingExecutableInput->setObjectName(QStringLiteral("settingsField"));
    routingExecutableInput->setMinimumHeight(42);
    routingExecutableInput->setPlaceholderText(yiuk::i18n::text(
        QStringLiteral("输入软件 exe 名称，例如 msedge.exe"),
        QStringLiteral("Enter app executable name, e.g. msedge.exe")));
    auto *addRouting = makePrimaryButton(yiuk::i18n::text(QStringLiteral("添加规则"), QStringLiteral("Add Rule")), 42);
    addRouting->setMinimumWidth(112);
    routingEntryRow->addWidget(routingExecutableInput, 1);
    routingEntryRow->addWidget(addRouting);
    routingLayout->addLayout(routingEntryRow);

    auto *routingRulesContainer = new QWidget;
    appRoutingRulesLayout = new QVBoxLayout(routingRulesContainer);
    appRoutingRulesLayout->setContentsMargins(0, 0, 0, 0);
    appRoutingRulesLayout->setSpacing(8);
    appRoutingEmptyState = new QFrame;
    appRoutingEmptyState->setObjectName(QStringLiteral("routingEmptyState"));
    auto *emptyLayout = new QHBoxLayout(appRoutingEmptyState);
    emptyLayout->setContentsMargins(14, 10, 14, 10);
    emptyLayout->addWidget(makeLabel(yiuk::i18n::text(
                                         QStringLiteral("暂无规则，所有软件使用自动模式。"),
                                         QStringLiteral("No rules yet. All apps use Auto mode.")),
                                     QStringLiteral("font-size: 12px; color: #7a8798;")));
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
            showStatusMessage(yiuk::i18n::text(
                QStringLiteral("请输入软件 exe 名称，例如 msedge.exe"),
                QStringLiteral("Please enter an executable name, e.g. msedge.exe")), 2500);
            routingExecutableInput->setFocus();
            return;
        }
        if (!validRoutingExecutable(raw)) {
            showWarningMessage(this,
                               yiuk::i18n::text(QStringLiteral("exe 名称格式不正确"), QStringLiteral("Invalid Executable Name")),
                               yiuk::i18n::text(QStringLiteral("只填写 exe 文件名，例如 msedge.exe；不要填写文件夹路径。"),
                                                QStringLiteral("Enter only the .exe filename (e.g. msedge.exe), without a folder path.")));
            routingExecutableInput->setFocus();
            return;
        }
        const QString executable = raw.toLower();
        if (appRoutingModes.contains(executable)) {
            showStatusMessage(yiuk::i18n::text(
                QStringLiteral("%1 已有规则，可直接修改下方模式"),
                QStringLiteral("A rule for %1 already exists; change its mode below.")).arg(executable), 3000);
            routingExecutableInput->clear();
            return;
        }
        appRoutingModes.insert(executable, QStringLiteral("auto"));
        saveAppRoutingConfig();
        refreshAppRoutingRules();
        routingExecutableInput->clear();
        showStatusMessage(yiuk::i18n::text(
            QStringLiteral("已添加 %1，默认使用自动模式"),
            QStringLiteral("Added %1 (default: Auto mode)")).arg(executable), 2500);
    };
    connect(addRouting, &QPushButton::clicked, this, addTypedRule);
    connect(routingExecutableInput, &QLineEdit::returnPressed, this, addTypedRule);

    auto *dataSection = new QFrame;
    dataSection->setObjectName("settingsCard");
    auto *dataLayout = new QHBoxLayout(dataSection);
    dataLayout->setContentsMargins(16, 8, 16, 8);
    auto *dataTitle = makeLabel(yiuk::i18n::text(QStringLiteral("本地数据"), QStringLiteral("Local Data")), "font-size: 16px; font-weight: 650; color: #263446;");
    dataLayout->addWidget(dataTitle);
    dataLayout->addStretch();
    auto *clearHistory = makeDangerButton(yiuk::i18n::text(QStringLiteral("清除本地会话和任务记录"), QStringLiteral("Clear Local Session & Task History")));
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
            showStatusMessage(contradictory
                ? yiuk::i18n::text(QStringLiteral("平台状态异常，正在断开平台连接…"), QStringLiteral("Platform state mismatch; disconnecting…"))
                : yiuk::i18n::text(QStringLiteral("正在断开平台连接…"), QStringLiteral("Disconnecting from platform…")), 3000);
            platform->disconnectFromPlatform();
        } else {
            showStatusMessage(contradictory
                ? yiuk::i18n::text(QStringLiteral("平台状态异常，正在连接平台…"), QStringLiteral("Platform state mismatch; connecting…"))
                : yiuk::i18n::text(QStringLiteral("正在连接平台…"), QStringLiteral("Connecting to platform…")), 3000);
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
        showStatusMessage(yiuk::i18n::text(QStringLiteral("已恢复默认设置"), QStringLiteral("Defaults restored")), 2500);
    });
    connect(clearHistory, &QPushButton::clicked, this, [this] {
        if (!askConfirm(this,
                        yiuk::i18n::text(QStringLiteral("清除本地记录"), QStringLiteral("Clear Local History")),
                        yiuk::i18n::text(QStringLiteral("清除所有本机会话和任务记录？正在运行的任务不受影响，且无法恢复。"),
                                         QStringLiteral("Clear all local session and task records? Running tasks are not affected. This cannot be undone.")),
                        yiuk::i18n::text(QStringLiteral("清除记录"), QStringLiteral("Clear History"))))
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

    auto *exeLabel = makeLabel(normalizedExecutable,
                               QStringLiteral("font-size: 13px; font-weight: 650; color: #263446;"));
    exeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    row->addWidget(exeLabel, 1);

    auto *choice = new YiukComboBox;
    choice->setMinimumWidth(164);
    populateRoutingModeChoice(choice, mode);
    row->addWidget(choice);

    auto *remove = makeButton(yiuk::i18n::text(QStringLiteral("删除"), QStringLiteral("Remove")));
    remove->setMinimumHeight(34);
    row->addWidget(remove, 0, Qt::AlignVCenter);
    appRoutingRulesLayout->addWidget(card);

    connect(choice, &QComboBox::currentIndexChanged, this, [this, normalizedExecutable, choice](int) {
        const QString selectedMode = choice->currentData().toString();
        if (!validRoutingMode(selectedMode)) return;
        appRoutingModes.insert(normalizedExecutable, selectedMode);
        saveAppRoutingConfig();
    });
    connect(remove, &QPushButton::clicked, this, [this, normalizedExecutable] {
        appRoutingModes.remove(normalizedExecutable);
        saveAppRoutingConfig();
        refreshAppRoutingRules();
        showStatusMessage(yiuk::i18n::text(
            QStringLiteral("已删除 %1 的规则"),
            QStringLiteral("Removed rule for %1")).arg(normalizedExecutable), 2500);
    });
}

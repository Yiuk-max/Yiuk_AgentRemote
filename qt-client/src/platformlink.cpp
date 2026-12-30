#include "mainwindow.h"

#include "yiukdialog.h"
#include "nativeops.h"


void MainWindow::loadPlatformConfig() {
    PlatformClient::Config platformConfig;
    const QJsonObject identity = loadYiukIdentity();
    const QString storedDeviceID = identity.value("device_id").toString();
    platformConfig.deviceId = storedDeviceID.size() == 9 ? storedDeviceID : deviceId();
    platformConfig.deviceName = QSysInfo::machineHostName();
    platformConfig.ttlSeconds = identity.value("ttl_seconds").toInt(24 * 60 * 60);
    platformConfig.allowInsecure = false;
    // 能力随每次保存配置刷新：客户端升级/降级后平台看到的是当前实现，而不是旧快照
    platformConfig.capabilities = nativeOps ? nativeOps->capabilities() : QStringList{};
    if (!platformConfig.capabilities.contains(QStringLiteral("screen.push")))
        platformConfig.capabilities << QStringLiteral("screen.push");
    platformConfig.clientVersion = QStringLiteral(YIUK_CLIENT_VERSION);
    platformConfig.temporaryPassword = generateTemporaryPassword(32);
    const QString storedAddress = identity.value("address").toString();
    platformConfig.address = PlatformClient::normalizeAddress(
        storedAddress.trimmed().isEmpty() ? PlatformClient::defaultAddress() : storedAddress);
    platformConfig.tls = identity.value("tls").toBool(true);
    platformConfig.caFile = identity.value("ca_file").toString();
    platformConfig.pinnedFingerprint = identity.value("certificate_fingerprint").toString();
    platformConfig.passwordVersion = identity.value("password_version").toInt(1);
    // 玩家密码不再由用户填写，也不再从旧配置读取：统一用内置默认值
    //（仅测试/高级部署可用 YIUK_PLATFORM_PASSWORD 环境变量覆盖）
    const QString envPassword = qEnvironmentVariable("YIUK_PLATFORM_PASSWORD");
    platformConfig.playerPassword =
        envPassword.isEmpty() ? PlatformClient::defaultPlayerPassword() : envPassword;
    const QString storedPassword = SecureStore::unprotect(identity.value("temporary_password").toString());
    if (!storedPassword.isEmpty()) platformConfig.temporaryPassword = storedPassword;
    temporaryPassword = platformConfig.temporaryPassword;
    passwordVersion = platformConfig.passwordVersion;
    platform->setConfig(platformConfig);
    const QSignalBlocker blockAddress(platformAddress);
    const QSignalBlocker blockTls(platformTls);
    if (platformAddress) platformAddress->setText(platformConfig.address);
    if (platformTls) platformTls->setChecked(platformConfig.tls);
    if (passwordValue) passwordValue->setText(passwordVisible ? formatTemporaryPassword(temporaryPassword) : "********");
    refreshPlatformModeUi();
    writeMcpPlatformClientConfig(platformConfig);
}


void MainWindow::savePlatformConfig() {
    if (!platform) return;
    PlatformClient::Config platformConfig = platform->config();
    platformConfig.deviceId = deviceId();
    platformConfig.deviceName = QSysInfo::machineHostName();
    platformConfig.temporaryPassword = temporaryPassword;
    platformConfig.passwordVersion = passwordVersion;
    if (platformAddress) {
        const QString address = PlatformClient::normalizeAddress(platformAddress->text());
        platformConfig.address = address;
        if (address != platformAddress->text()) {
            const QSignalBlocker block(platformAddress);
            platformAddress->setText(address);
        }
    }
    if (platformConfig.playerPassword.isEmpty())
        platformConfig.playerPassword = PlatformClient::defaultPlayerPassword();
    if (platformTls) platformConfig.tls = platformTls->isChecked();
    platformConfig.allowInsecure = false;
    // 能力随每次保存配置刷新：客户端升级/降级后平台看到的是当前实现，而不是旧快照
    platformConfig.capabilities = nativeOps ? nativeOps->capabilities() : QStringList{};
    if (!platformConfig.capabilities.contains(QStringLiteral("screen.push")))
        platformConfig.capabilities << QStringLiteral("screen.push");
    platformConfig.clientVersion = QStringLiteral(YIUK_CLIENT_VERSION);
    platform->setConfig(platformConfig);
    // 设备码、临时密码和 password_version 在同一个文件里一次提交，
    // 服务端重新分配设备码时不会出现“新码配旧密码”
    saveYiukIdentity(QJsonObject{
        {"device_id", deviceId()},
        {"device_name", platformConfig.deviceName},
                {"ttl_seconds", platformConfig.ttlSeconds},
        {"password_version", platformConfig.passwordVersion},
        {"temporary_password", SecureStore::protect(platformConfig.temporaryPassword)},
        {"address", platformConfig.address},
        {"tls", platformConfig.tls},
        {"ca_file", platformConfig.caFile},
        {"certificate_fingerprint", platformConfig.pinnedFingerprint},
    });
    writeMcpPlatformClientConfig(platformConfig);
}


QString MainWindow::mcpExecutablePath() const {
    return QDir(QCoreApplication::applicationDirPath()).filePath("yiuk-mcp.exe");
}


QString MainWindow::mcpSetupPromptText() const {
    const QString installDir = QDir::toNativeSeparators(QCoreApplication::applicationDirPath());
    const QString sourceExe = QDir::toNativeSeparators(mcpExecutablePath());
    const QString clientConfig = QDir::toNativeSeparators(yiukConfigPath("platform-client.json"));
    const QString agentGuide = QDir::toNativeSeparators(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("AGENT_GUIDE.md")));
    const QString agentRules = QDir::toNativeSeparators(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("AGENT.md")));
    const QString readmeFile = QDir::toNativeSeparators(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("README.txt")));
    const QString mcpExeJson = QDir::fromNativeSeparators(mcpExecutablePath());
    if (yiuk::i18n::isEnglish()) {
        return QStringLiteral(
            "Please help me connect Yiuk Device Assist (a remote control app for AI Agents) to this Agent.\n\n"
            "1. Installation directory\n"
            "%1\n\n"
            "2. Key files and docs\n"
            "- MCP Server executable (yiuk-mcp.exe, must stay in the install directory): %2\n"
            "- Platform client config (platform-client.json, maintained by the client): %3\n"
            "- Agent operating rules & adaptive memory (AGENT.md, must read first and update at the end of every turn): %4\n"
            "- Agent usage guide (AGENT_GUIDE.md, recommended): %5\n"
            "- App README (README.txt): %6\n"
            "- Sibling executables: yiuk-device-assist.exe (main app), yiuk-activity-panel.exe (floating Dock, launched automatically)\n\n"
            "3. Setup steps\n"
            "1. Verify %1 contains yiuk-mcp.exe, AGENT.md, and AGENT_GUIDE.md. Do not copy or move yiuk-mcp.exe.\n"
            "2. Register this stdio MCP server using the Agent's config mechanism (recommended name: yiuk, empty args):\n"
            "   {\"mcpServers\":{\"yiuk\":{\"command\":\"%7\",\"args\":[]}}}\n"
            "3. Connection settings are automatically written to %3 (platform-client.json) when switching between Remote Mode and Local Mode (127.0.0.1:29564, auto-approve). Do not manually alter address, credentials, or TLS settings.\n"
            "4. Read AGENT.md and AGENT_GUIDE.md, verify config syntax, and tell me how to restart/reload the Agent.\n\n"
            "4. Capabilities\n"
            "Devices & sessions (list_devices, get_device_status, request_connection, get_session_status, close_session, takeover_session), commands & files (run_command, execute_command, get_command_result, cancel_command, download_file, upload_file, list_dir, stat_path), window & desktop control (list_windows, inspect_window, act_on_element, run_steps, take_screenshot, click, type_text, press_keys, find_on_screen, click_target), browser CDP (browser_open, browser_targets, browser_snapshot, browser_act), and human-in-the-loop (ask_user, get_user_reply).\n"
            "Note: Do not share the data directory containing identity.json."
        ).arg(installDir, sourceExe, clientConfig, agentRules, agentGuide, readmeFile, mcpExeJson);
    }
    return QStringLiteral(
        "请帮我把 Yiuk Device Assist（一个面向 Agent 的远控软件）接入当前 Agent。\n\n"
        "一、软件安装位置\n"
        "%1\n\n"
        "二、关键文件与文档名称（请按名称和路径查找）\n"
        "- MCP Server 可执行文件（yiuk-mcp.exe，必须保持在安装位置）：%2\n"
        "- 平台连接配置文件（platform-client.json，由客户端自动维护）：%3\n"
        "- 给 AI 看的操作规则与自适应记录文档（AGENT.md，必须先阅读并在每轮对话结束后按规则维护）：%4\n"
        "- 给 AI 看的接入与工具使用文档（AGENT_GUIDE.md，建议完整阅读）：%5\n"
        "- 软件说明文档（README.txt）：%6\n"
        "- 同目录其他程序：yiuk-device-assist.exe（主软件）、yiuk-activity-panel.exe（悬浮 Dock，自动拉起，无需手动运行）\n\n"
        "三、配置步骤\n"
        "1. 确认安装位置 %1 存在，且其中的 yiuk-mcp.exe、AGENT.md、AGENT_GUIDE.md 均存在；不要复制或移动 yiuk-mcp.exe 到其他目录。\n"
        "2. 识别当前 Agent 自己的 MCP 注册方式，将下面的 stdio MCP Server 注册进去（名称推荐 yiuk，args 为空）：\n"
        "   {\"mcpServers\":{\"yiuk\":{\"command\":\"%7\",\"args\":[]}}}\n"
        "3. 连接配置由客户端自动写入 %3（platform-client.json），包含平台地址和 TLS/明文（allow_plaintext）设置；玩家密码已内置，无需手动填写。客户端切换「远程模式」或「本地模式（127.0.0.1:29564，自动批准会话）」时会自动更新该文件。不要擅自修改地址、凭据或 TLS 安全选项。\n"
        "4. 先阅读 AGENT.md，再阅读 AGENT_GUIDE.md 了解完整工具用法与约束，最后校验配置语法并告诉我如何重启/重新加载当前 Agent 使工具生效。\n\n"
        "四、能力概览\n"
        "设备与会话（list_devices、get_device_status、request_connection、get_session_status、close_session、takeover_session）、命令与文件（run_command、execute_command、get_command_result、cancel_command、download_file、upload_file、list_dir、stat_path）、窗口与桌面控制（list_windows、inspect_window、act_on_element、run_steps、take_screenshot、click、type_text、press_keys、find_on_screen、click_target）、浏览器 CDP（browser_open、browser_targets、browser_snapshot、browser_act）以及人工协同（ask_user、get_user_reply）。\n"
        "说明：远程模式下无有效临时密码需等待本机弹窗批准；本地模式下不带密码的 request_connection 会自动批准，但 ask_user 仍会弹窗向人提问。不要将包含 identity.json 的 data 目录外发。"
    ).arg(installDir, sourceExe, clientConfig, agentRules, agentGuide, readmeFile, mcpExeJson);
}


// 将 Qt 平台连接配置转换并写入 Go MCP 客户端使用的 platform-client.json
// 只写地址与 TLS 设置：玩家密码不再由用户填写，也不写进这个文件（MCP 侧用内置默认值）
bool MainWindow::writeMcpPlatformClientConfig(const PlatformClient::Config &platformConfig) {
    const auto mark = [this](bool ok) {
        if (!mcpState) return ok;
    if (mcpState) {
        mcpState->setText(ok
            ? yiuk::i18n::text(QStringLiteral("MCP：配置就绪"), QStringLiteral("MCP: Ready"))
            : yiuk::i18n::text(QStringLiteral("MCP：配置写入失败"), QStringLiteral("MCP: Config error")));
        mcpState->setStyleSheet(ok ? "font-size: 11px; color: #16825d; padding: 2px 5px;"
                                   : "font-size: 11px; color: #b42318; padding: 2px 5px;");
    }
        return ok;
    };
    const QString address = PlatformClient::normalizeAddress(platformConfig.address);
    if (address.isEmpty()) return mark(false);
    const QString root = yiukConfigRoot();
    if (!QDir().mkpath(root)) return mark(false);
    QJsonObject object{
        {"address", address},
        {"timeout_seconds", 30},
    };
    if (platformConfig.tls) {
        if (!platformConfig.caFile.trimmed().isEmpty()) object.insert("tls_ca", platformConfig.caFile.trimmed());
        if (!platformConfig.pinnedFingerprint.trimmed().isEmpty()) object.insert("pinned_cert_sha256", platformConfig.pinnedFingerprint.trimmed());
        object.insert("insecure_skip_verify", platformConfig.allowInsecure);
    } else {
        object.insert("allow_plaintext", true);
    }
    QFile file(QDir(root).filePath("platform-client.json"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return mark(false);
    return mark(file.write(QJsonDocument(object).toJson(QJsonDocument::Compact)) >= 0);
}


void MainWindow::copyMcpSetupPrompt() {
    copyToClipboard(mcpSetupPromptText(), yiuk::i18n::text(QStringLiteral("MCP 安装提示词已复制"), QStringLiteral("MCP setup prompt copied")));
    showStatusMessage(yiuk::i18n::text(QStringLiteral("已复制 MCP 安装提示词"), QStringLiteral("MCP setup prompt copied")), 4000);
}


// 创建平台客户端、绑定信号并加载配置，已配置地址时安排首次连接
void MainWindow::initializePlatformClient() {
    // 原生分发器必须先于平台配置加载：注册时要把 capabilities 报给平台
    setupNativeOperations();
    platform = new PlatformClient(this);
    setupScreenshotPush();
    connect(platform, &PlatformClient::stateChanged, this, [this](const QString &state) {
        updatePlatformState(state);
        // 断线只取消平台投递的请求，不重放。本机 HTTP 桥共用分发器，仍可正常回包
        if (state == QLatin1String("disconnected") && nativeOps) {
            const auto pending = nativeRequestIds;
            for (const auto &id : pending) nativeOps->cancel(id);
        }
    });
    connect(platform, &PlatformClient::credentialsRenewed, this,
            [this](const QString &password, int version) {
        temporaryPassword = password;
        passwordVersion = version;
        if (passwordValue)
            passwordValue->setText(passwordVisible ? formatTemporaryPassword(password) : "********");
        savePlatformConfig();
    });
    connect(platform, &PlatformClient::deviceListReceived, this, &MainWindow::onDeviceListReceived);
    connect(platform, &PlatformClient::deviceCodeAssigned, this, &MainWindow::onDeviceCodeAssigned);
    connect(platform, &PlatformClient::requestFailed, this, &MainWindow::onPlatformRequestFailed);
    connect(platform, &PlatformClient::sessionRequested, this, &MainWindow::onPlatformSessionRequested);
    connect(platform, &PlatformClient::sessionUpdated, this, &MainWindow::onPlatformSessionUpdated);
    connect(platform, &PlatformClient::sessionCreated, this, &MainWindow::onPlatformSessionCreated);
    connect(platform, &PlatformClient::userQuestionRequested, this, [this](const QJsonObject &request) {
        const QString sessionId = request.value("session_id").toString();
        const QString requestId = request.value("request_id").toString();
        if (!allowsUserQuestion(sessionId) || sessions.value(sessionId).value("source").toString() != "platform") {
            platform->sendUserReply(QJsonObject{{"type", "user_question_failed"}, {"session_id", sessionId}, {"request_id", requestId}});
            return;
        }
        const bool first = userQuestion->result(sessionId, requestId).isEmpty();
        const QString error = userQuestion->ask(request);
        if (!error.isEmpty()) {
            platform->sendUserReply(QJsonObject{{"type", "user_question_failed"}, {"session_id", sessionId}, {"request_id", requestId}, {"code", error}});
            return;
        }
        const auto reply = userQuestion->result(sessionId, requestId);
        if (reply.value("status").toString() != "pending") platform->sendUserReply(reply);
        else platformQuestionIds.insert(requestId);
        if (first) {
            appendActivity(sessionId, QStringLiteral("Agent 发起用户询问"));
            // Tray-resident owners may be working in another app; the window is
            // top-most, and this reminder uses the same path as session alerts
            if (trayIcon && !isVisible() && QSystemTrayIcon::supportsMessages())
                trayIcon->showMessage(QStringLiteral("Agent 需要你回答"),
                                      QStringLiteral("远程协助中的一个询问正在等待你的回复。"),
                                      QSystemTrayIcon::Information, 8000);
        }
    });
    connect(platform, &PlatformClient::userQuestionCanceled, this, [this](const QJsonObject &request) {
        const QString id = request.value("request_id").toString();
        platformQuestionIds.remove(id);
        const QString status = request.value("status").toString();
        userQuestion->cancel(request.value("session_id").toString(), id,
            status == "timed_out" || status == "result_unknown" ? status : QStringLiteral("cancelled"));
    });
    connect(platform, &PlatformClient::commandRequested, this, &MainWindow::onPlatformCommandRequested);
    connect(platform, &PlatformClient::nativeRequested, this, &MainWindow::onPlatformNativeRequested);
    connect(platform, &PlatformClient::fileDownloadRequested, this, &MainWindow::onPlatformFileDownloadRequested);
    connect(platform, &PlatformClient::fileUploadRequested, this, &MainWindow::onPlatformFileUploadRequested);
    connect(platform, &PlatformClient::fileUploadChunkReceived, this, &MainWindow::onPlatformFileUploadChunk);
    connect(platform, &PlatformClient::fileUploadCanceled, this, [this](const QString &sessionId, const QString &requestId) {
        const QSharedPointer<FileUploadState> state = activeFileUploads.value(requestId);
        if (!state || state->sessionId != sessionId) return;
        appendActivity(sessionId, QString("平台已取消文件上传 %1").arg(requestId.left(8)), ActivityKind::Upload);
        releaseUploadState(state, true);
        activeFileUploads.remove(requestId);
        refreshActiveSessions();
    });
    connect(platform, &PlatformClient::fileDownloadCanceled, this, [this](const QString &sessionId, const QString &requestId) {
        activeFileDownloads.remove(requestId);
        appendActivity(sessionId, QString("平台已取消文件下载 %1").arg(requestId.left(8)),
                       ActivityKind::Download);
    });
    connect(platform, &PlatformClient::cancelRequested, this, &MainWindow::onPlatformCancelRequested);
    connect(platform, &PlatformClient::closeRequested, this, &MainWindow::onPlatformCloseRequested);
    connect(platform, &PlatformClient::temporaryPasswordUpdated, this,
            [this](const QString &password, int version, qint64) {
        temporaryPassword = password;
        passwordVersion = version;
        if (passwordValue)
            passwordValue->setText(passwordVisible ? formatTemporaryPassword(temporaryPassword) : "********");
        savePlatformConfig();
        showStatusMessage("连接密码已更新", 1800);
    });
    connect(platform, &PlatformClient::platformError, this, [this](const QString &code, const QString &message) {
        showStatusMessage(QString("平台错误：%1 %2").arg(code, message), 4000);
    });
    connect(platform, &PlatformClient::connectionError, this, [this](const QString &message) {
        showStatusMessage("平台连接：" + message, 4000);
    });
    connect(platform, &PlatformClient::certificateUntrusted, this,
            [this](const QString &fingerprint, const QString &subject, const QString &details, bool changed) {
        // 无边框安全提示使用共用的白色底板；琥珀色横幅沿用设置页的警告样式
        YiukDialog dialog(this, changed
            ? yiuk::i18n::text(QStringLiteral("服务器证书已变更"), QStringLiteral("Server Certificate Changed"))
            : yiuk::i18n::text(QStringLiteral("服务器证书不受信任"), QStringLiteral("Untrusted Server Certificate")));
        dialog.setFixedWidth(560);
        auto *banner = makeLabel(changed
                                     ? yiuk::i18n::text(QStringLiteral("服务器证书与之前记录的不一致，可能存在中间人攻击。"),
                                                        QStringLiteral("The server certificate differs from the previously pinned one. A man-in-the-middle attack may be in progress."))
                                     : yiuk::i18n::text(QStringLiteral("服务器使用了自签名证书，系统无法验证其身份。"),
                                                        QStringLiteral("The server uses a self-signed certificate that Windows cannot verify.")),
                                 "font-size: 12px; color: #8a5b14; background: #fff6e5; "
                                 "border: 1px solid #f3dfb0; border-radius: 6px; padding: 7px 9px;");
        banner->setWordWrap(true);
        dialog.content()->addWidget(banner);
        auto *detailsLabel = makeLabel(yiuk::i18n::text(
                QStringLiteral("证书名称：%1\nSHA-256 指纹：%2\n\n%3\n\n仅当你能确认这是自己的服务器时，才选择“信任此证书”。"),
                QStringLiteral("Subject: %1\nSHA-256 Fingerprint: %2\n\n%3\n\nOnly trust this certificate if you confirm it belongs to your server."))
            .arg(subject, fingerprint, details),
            "font-size: 12px; color: #49566a;");
        detailsLabel->setTextFormat(Qt::PlainText);
        detailsLabel->setWordWrap(true);
        detailsLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        dialog.content()->addWidget(detailsLabel);
        dialog.content()->addStretch();
        auto *cancel = dialog.addButton(yiuk::i18n::text(QStringLiteral("取消"), QStringLiteral("Cancel")));
        auto *trust = dialog.addButton(yiuk::i18n::text(QStringLiteral("信任此证书"), QStringLiteral("Trust Certificate")), YiukDialog::ButtonKind::Primary);
        (changed ? cancel : trust)->setDefault(true);
        QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
        QObject::connect(trust, &QPushButton::clicked, &dialog, &QDialog::accept);
        dialog.adjustSize();
        certificateDialog = &dialog;
        const int result = dialog.exec();
        certificateDialog = nullptr;
        if (result != QDialog::Accepted) {
            showStatusMessage(yiuk::i18n::text(QStringLiteral("已取消连接：服务器证书未被信任"), QStringLiteral("Connection cancelled: certificate not trusted")), 5000);
            return;
        }
        PlatformClient::Config platformConfig = platform->config();
        platformConfig.pinnedFingerprint = fingerprint;
        platform->setConfig(platformConfig);
        savePlatformConfig();
        platform->connectToPlatform();
    });
    loadPlatformConfig();
    if (!platform->config().address.isEmpty()) {
        const bool startedLocal = isLocalMode() && ensureLocalPlatformRunning();
        showStatusMessage(isLocalMode()
            ? yiuk::i18n::text(QStringLiteral("正在连接本地平台…"), QStringLiteral("Connecting to local platform…"))
            : yiuk::i18n::text(QStringLiteral("正在连接平台…"), QStringLiteral("Connecting to platform…")), 3000);
        // 等窗口首帧渲染后再连接，避免启动时 TLS 握手与证书弹框抢在界面出现前；
        // 若刚拉起本地后端进程，留出 350ms 让网关监听就绪
        QTimer::singleShot(startedLocal ? 350 : 0, this, [this] {
            if (platform && platform->state() == "disconnected") platform->connectToPlatform();
        });
    }
    updatePlatformState(platform->state());
}


void MainWindow::onDeviceListReceived(const QJsonArray &devices, const QString &correlationId) {
    if (pendingDeviceLookupCorrelationId.isEmpty() || correlationId != pendingDeviceLookupCorrelationId) return;
    const QString deviceId = pendingDeviceLookupDeviceId;
    pendingDeviceLookupCorrelationId.clear();
    pendingDeviceLookupDeviceId.clear();
    QJsonObject matchedDevice;
    for (const QJsonValue &value : devices) {
        const QJsonObject device = value.toObject();
        if (device.value("device_id").toString() == deviceId) {
            matchedDevice = device;
            break;
        }
    }
    if (matchedDevice.isEmpty()) {
        showWarningMessage(this, "设备不存在",
            "后端没有找到设备码 " + formatDeviceCode(deviceId) + "，请确认对方设备已在平台注册。");
        return;
    }
    if (!matchedDevice.value("online").toBool()) {
        showWarningMessage(this, "设备不在线",
            "后端找到了设备码 " + formatDeviceCode(deviceId) + "，但该设备当前不在线。");
        return;
    }
    promptAndRequestConnection(deviceId);
}


void MainWindow::onPlatformRequestFailed(const QString &correlationId, const QString &code, const QString &message) {
    if (pendingDeviceLookupCorrelationId.isEmpty() || correlationId != pendingDeviceLookupCorrelationId) return;
    pendingDeviceLookupCorrelationId.clear();
    pendingDeviceLookupDeviceId.clear();
    showWarningMessage(this, "设备查询失败",
        QString("后端返回错误：%1\n%2").arg(code, message));
}


void MainWindow::updatePlatformState(const QString &state) {
    const bool connected = state == "connected";
    const bool linkLost = platformWasConnected && !connected;
    platformWasConnected = connected;
    if (linkLost) {
        // 会话中断在前、关闭模态框在后：interruptPlatformSessions() 已先把会话
        // 标为 interrupted，applySessionDecision() 会因此早退，不会误报“用户拒绝”
        interruptPlatformSessions();
        if (!platformDisconnectNotified) {
            platformDisconnectNotified = true;
            showStatusMessage(QStringLiteral("平台连接已断开"), 5000);
            if (trayIcon) trayIcon->setToolTip(QStringLiteral("Yiuk Device Assist — 平台未连接"));
            if (trayIcon && !isVisible() && QSystemTrayIcon::supportsMessages())
                trayIcon->showMessage(QStringLiteral("平台连接已断开"),
                                      QStringLiteral("Yiuk Device Assist 已与平台断开连接。"),
                                      QSystemTrayIcon::Warning, 8000);
        }
    } else if (connected) {
        // 恢复连接：复位“掉线提示”去重标记并恢复托盘 tooltip
        platformDisconnectNotified = false;
        if (trayIcon) trayIcon->setToolTip(QStringLiteral("Yiuk Device Assist"));
    }
    refreshPlatformUi();
}

// 平台状态的唯一渲染入口：文案只由 platform->state() 推导，按钮文案与颜色同步
// updatePlatformState、按钮点击、platform->stateChanged 都汇到这里，避免界面与状态脱节
void MainWindow::refreshPlatformUi() {
    if (!platform) return;
    const QString state = platform->state();
    const bool connected = state == "connected";
    const bool connecting = state == "connecting" || state == "authenticating";
    if (platformState) {
        platformState->setText(connected
            ? yiuk::i18n::text(QStringLiteral("平台：已连接"), QStringLiteral("Platform: Connected"))
            : (connecting
                ? yiuk::i18n::text(QStringLiteral("平台：连接中"), QStringLiteral("Platform: Connecting"))
                : yiuk::i18n::text(QStringLiteral("平台：未连接"), QStringLiteral("Platform: Disconnected"))));
        platformState->setStyleSheet(connected ? "font-size: 11px; color: #16825d; padding: 2px 5px;"
                                               : "font-size: 11px; color: #687588; padding: 2px 5px;");
    }
    if (deviceState) {
        deviceState->setText(connected
            ? yiuk::i18n::text(QStringLiteral("设备：平台在线"), QStringLiteral("Device: Online"))
            : yiuk::i18n::text(QStringLiteral("设备：未注册"), QStringLiteral("Device: Unregistered")));
    }
    if (platformConnectButton) {
        platformConnectButton->setText(connected || connecting
            ? yiuk::i18n::text(QStringLiteral("断开平台"), QStringLiteral("Disconnect"))
            : yiuk::i18n::text(QStringLiteral("连接平台"), QStringLiteral("Connect")));
    }
    refreshPlatformModeUi();
}

bool MainWindow::isLocalMode() const {
    if (!platform) return false;
    const PlatformClient::Config cfg = platform->config();
    const QString addr = PlatformClient::normalizeAddress(cfg.address);
    return !cfg.tls &&
           (addr == QLatin1String("127.0.0.1:29564") ||
            addr.compare(QLatin1String("localhost:29564"), Qt::CaseInsensitive) == 0 ||
            addr == QLatin1String("[::1]:29564"));
}

void MainWindow::refreshPlatformModeUi() {
    const bool local = isLocalMode();
    if (platformModeLabel) {
        platformModeLabel->setText(local
            ? yiuk::i18n::text(QStringLiteral("本地模式（127.0.0.1:29564 · 自动批准会话）"),
                               QStringLiteral("Local Mode (127.0.0.1:29564 · Auto-approve)"))
            : yiuk::i18n::text(QStringLiteral("远程模式（TLS · 需临时密码或人工批准）"),
                               QStringLiteral("Remote Mode (TLS · Password or approval)")));
    }
    if (platformModeButton) {
        platformModeButton->setText(local
            ? yiuk::i18n::text(QStringLiteral("切换到远程模式"), QStringLiteral("Switch to Remote Mode"))
            : yiuk::i18n::text(QStringLiteral("切换到本地模式"), QStringLiteral("Switch to Local Mode")));
    }
}

void MainWindow::switchPlatformMode(bool localMode) {
    if (!platform) return;
    QSettings settings;
    PlatformClient::Config cfg = platform->config();
    const QString currentAddr = PlatformClient::normalizeAddress(cfg.address);

    QString targetAddress;
    bool targetTls = true;
    if (localMode) {
        if (!isLocalMode() && !currentAddr.isEmpty()) {
            settings.setValue(QStringLiteral("platform/lastRemoteAddress"), currentAddr);
            settings.setValue(QStringLiteral("platform/lastRemoteTls"), cfg.tls);
        }
        targetAddress = QStringLiteral("127.0.0.1:29564");
        targetTls = false;
    } else {
        const QString savedRemote = PlatformClient::normalizeAddress(
            settings.value(QStringLiteral("platform/lastRemoteAddress")).toString());
        targetAddress = (!savedRemote.isEmpty() && savedRemote != QLatin1String("127.0.0.1:29564"))
            ? savedRemote
            : PlatformClient::defaultAddress();
        targetTls = settings.value(QStringLiteral("platform/lastRemoteTls"), true).toBool();
    }

    if (platformAddress) {
        const QSignalBlocker block(platformAddress);
        platformAddress->setText(targetAddress);
    }
    if (platformTls) {
        const QSignalBlocker block(platformTls);
        platformTls->setChecked(targetTls);
    }
    if (PlatformClient::normalizeAddress(cfg.address) != targetAddress) {
        cfg.pinnedFingerprint.clear();
    }
    cfg.address = targetAddress;
    cfg.tls = targetTls;
    cfg.playerPassword = PlatformClient::defaultPlayerPassword();
    platform->setConfig(cfg);
    savePlatformConfig();
    refreshPlatformModeUi();

    if (platform->isConnected() || platform->state() == QLatin1String("connecting") ||
        platform->state() == QLatin1String("authenticating")) {
        platform->disconnectFromPlatform();
    }

    if (localMode) {
        const bool started = ensureLocalPlatformRunning();
        showStatusMessage(started
            ? yiuk::i18n::text(QStringLiteral("已切换到本地模式并启动本机平台…"), QStringLiteral("Switched to Local Mode; starting local platform…"))
            : yiuk::i18n::text(QStringLiteral("已切换到本地模式（127.0.0.1:29564）"), QStringLiteral("Switched to Local Mode (127.0.0.1:29564)")),
                          4000);
        QTimer::singleShot(started ? 450 : 50, this, [this] {
            if (platform) platform->connectToPlatform();
        });
    } else {
        stopLocalPlatformProcesses();
        showStatusMessage(yiuk::i18n::text(QStringLiteral("已切换到远程模式，正在连接平台…"), QStringLiteral("Switched to Remote Mode; connecting…")), 3000);
        QTimer::singleShot(50, this, [this] {
            if (platform) platform->connectToPlatform();
        });
    }
}

bool MainWindow::ensureLocalPlatformRunning() {
    for (QProcess *proc : std::as_const(localPlatformProcesses)) {
        if (proc && proc->state() != QProcess::NotRunning) return false;
    }
    stopLocalPlatformProcesses();

    const QString appDir = QCoreApplication::applicationDirPath();
    const QString redisExe = QDir(appDir).filePath(QStringLiteral("dev-redis.exe"));
    const QString coreExe = QDir(appDir).filePath(QStringLiteral("platform-core.exe"));
    const QString gatewayExe = QDir(appDir).filePath(QStringLiteral("platform-gateway.exe"));
    const QString configPath = QDir(appDir).filePath(QStringLiteral("configs/platform.local.yaml"));
    if (!QFileInfo::exists(redisExe) || !QFileInfo::exists(coreExe) ||
        !QFileInfo::exists(gatewayExe) || !QFileInfo::exists(configPath)) {
        return false;
    }

    const QString workDir = yiukConfigRoot();
    QDir().mkpath(workDir);

    auto startProc = [this, &workDir](const QString &exe, const QStringList &args) -> bool {
        auto *proc = new QProcess(this);
        proc->setWorkingDirectory(workDir);
        proc->setProcessChannelMode(QProcess::MergedChannels);
        proc->start(exe, args);
        if (!proc->waitForStarted(2000)) {
            proc->deleteLater();
            return false;
        }
        localPlatformProcesses.append(proc);
        return true;
    };

    if (!startProc(redisExe, {})) {
        stopLocalPlatformProcesses();
        return false;
    }
    if (!startProc(coreExe, {QStringLiteral("-config"), configPath})) {
        stopLocalPlatformProcesses();
        return false;
    }
    if (!startProc(gatewayExe, {QStringLiteral("-config"), configPath})) {
        stopLocalPlatformProcesses();
        return false;
    }
    return true;
}

void MainWindow::stopLocalPlatformProcesses() {
    for (QProcess *proc : std::as_const(localPlatformProcesses)) {
        if (!proc) continue;
        if (proc->state() != QProcess::NotRunning) {
            proc->terminate();
            if (!proc->waitForFinished(1000)) proc->kill();
        }
        proc->deleteLater();
    }
    localPlatformProcesses.clear();
}

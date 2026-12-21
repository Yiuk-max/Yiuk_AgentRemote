#include "mainwindow.h"

#include "yiukdialog.h"
#include "nativeops.h"


void MainWindow::startLocalBridge() {
    bridge = new LocalBridge([this](const QString &tool, const QJsonObject &input) {
        return invokeLocalTool(tool, input);
    }, this);
    // 原生操作走异步通道：抓屏/OCR/等目标出现不能把 GUI 事件循环按住。
    bridge->setNativeHandler([this](const QJsonObject &request, LocalBridge::NativeResponder respond) {
        runLocalNative(request, respond);
    });
    QString error;
    if (!bridge->start(&error)) {
        serviceState->setText("● 本机 MCP 桥接启动失败");
        serviceState->setStyleSheet("font-size: 11px; color: #b42318; padding: 0 5px;");
        return;
    }
    const QString configRoot = yiukConfigRoot();
    if (!QDir().mkpath(configRoot)) {
        serviceState->setText("● MCP 配置目录创建失败");
        return;
    }
    QFile config(QDir(configRoot).filePath("local-api.json"));
    if (!config.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        serviceState->setText("● MCP 配置写入失败");
        return;
    }
    const QJsonObject configObject{{"url", bridge->endpoint()}, {"token", bridge->token()}};
    if (config.write(QJsonDocument(configObject).toJson(QJsonDocument::Compact)) < 0) {
        serviceState->setText("● MCP 配置写入失败");
        return;
    }
    config.close();
    serviceState->setText("MCP：本机桥接就绪");
    serviceState->setStyleSheet("font-size: 11px; color: #16825d; padding: 2px 5px;");
    platformState->setText("平台：未连接");
    deviceState->setText("设备：本机未注册");
}


void MainWindow::loadPlatformConfig() {
    PlatformClient::Config platformConfig;
    const QJsonObject identity = loadYiukIdentity();
    const QString storedDeviceID = identity.value("device_id").toString();
    platformConfig.deviceId = storedDeviceID.size() == 9 ? storedDeviceID : deviceId();
    platformConfig.deviceName = QSysInfo::machineHostName();
    platformConfig.ttlSeconds = identity.value("ttl_seconds").toInt(24 * 60 * 60);
    platformConfig.enabled = true;
    platformConfig.allowInsecure = false;
    // 能力随每次保存配置刷新：客户端升级/降级后平台看到的是当前实现，而不是旧快照。
    platformConfig.capabilities = nativeOps ? nativeOps->capabilities() : QStringList{};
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
    //（仅测试/高级部署可用 YIUK_PLATFORM_PASSWORD 环境变量覆盖）。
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
    platformConfig.enabled = true;
    platformConfig.allowInsecure = false;
    // 能力随每次保存配置刷新：客户端升级/降级后平台看到的是当前实现，而不是旧快照。
    platformConfig.capabilities = nativeOps ? nativeOps->capabilities() : QStringList{};
    platformConfig.clientVersion = QStringLiteral(YIUK_CLIENT_VERSION);
    platform->setConfig(platformConfig);
    // 设备码、临时密码和 password_version 在同一个文件里一次提交，
    // 服务端重新分配设备码时不会出现“新码配旧密码”。
    saveYiukIdentity(QJsonObject{
        {"device_id", deviceId()},
        {"device_name", platformConfig.deviceName},
                {"ttl_seconds", platformConfig.ttlSeconds},
        {"password_version", platformConfig.passwordVersion},
        // 玩家密码改为内置默认值，不再写入身份文件（旧文件里的残留字段会被删掉）。
        {"player_password", QJsonValue::Null},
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
    const QString sourceExe = QDir::toNativeSeparators(mcpExecutablePath());
    const QString clientConfig = QDir::toNativeSeparators(yiukConfigPath("platform-client.json"));
    return QStringLiteral(
        "请帮我把 Yiuk AgentRemote 的 MCP Server 接入当前 Agent。\n\n"
        "MCP Server 可执行文件：\n%1\n\n"
        "请按以下步骤操作：\n"
        "1. 检查该文件存在，并将 yiuk-mcp.exe 复制到你管理的本地工具目录；不要移动或覆盖原文件。\n"
        "2. 按当前 Agent 的 MCP 配置格式注册一个名为 agentremote 的 stdio MCP Server，command 指向复制后的 yiuk-mcp.exe，args 为空。不要假设 MCP 配置格式或路径对所有 Agent 通用；先识别当前 Agent 并使用它自己的注册方式。\n"
        "3. 本机平台连接配置由 Yiuk 客户端维护，位置为：\n%2\n"
        "   其中包含平台地址与 TLS 设置；玩家密码由客户端内置，不需要填写。MCP Server 会从该配置文件读取连接信息。\n"
        "4. 检查 MCP 配置语法并告知我如何重启/重新加载当前 Agent 以启用工具。不要擅自修改平台地址、凭据或 TLS 安全选项。\n\n"
        "可用工具包括 list_devices、get_device_status、request_connection、run_command、execute_command、get_command_result、download_file、upload_file、cancel_command、close_session、ask_user、get_user_reply、press_keys、move_mouse、wait、wait_for、list_dir 和 stat_path。远程操作前先确认目标设备与任务；没有有效临时密码时，连接请求需要目标设备所有者批准。"
    ).arg(sourceExe, clientConfig);
}


// 将 Qt 平台连接配置转换并写入 Go MCP 客户端使用的 platform-client.json。
// 只写地址与 TLS 设置：玩家密码不再由用户填写，也不写进这个文件（MCP 侧用内置默认值）。
bool MainWindow::writeMcpPlatformClientConfig(const PlatformClient::Config &platformConfig) {
    const QString address = PlatformClient::normalizeAddress(platformConfig.address);
    if (address.isEmpty()) return false;
    const QString root = yiukConfigRoot();
    if (!QDir().mkpath(root)) return false;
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
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(QJsonDocument(object).toJson(QJsonDocument::Compact)) >= 0;
}


void MainWindow::copyMcpSetupPrompt() {
    copyToClipboard(mcpSetupPromptText(), "MCP 安装提示词已复制");
    showStatusMessage("已复制 MCP 安装提示词", 4000);
}


// 创建平台客户端、绑定信号并加载配置，已配置地址时安排首次连接。
void MainWindow::initializePlatformClient() {
    // 原生分发器必须先于平台配置加载：注册时要把 capabilities 报给平台。
    setupNativeOperations();
    platform = new PlatformClient(this);
    connect(platform, &PlatformClient::stateChanged, this, [this](const QString &state) {
        updatePlatformState(state);
        // 断线只取消平台投递的请求，不重放。本机 HTTP 桥共用分发器，仍可正常回包。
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
            // top-most, and this reminder uses the same path as session alerts.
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
        YiukDialog dialog(this, changed ? QStringLiteral("服务器证书已变更") : QStringLiteral("服务器证书不受信任"));
        dialog.setFixedWidth(560);
        auto *banner = makeLabel(changed ? QStringLiteral("服务器证书与之前记录的不一致，可能存在中间人攻击。")
                                         : QStringLiteral("服务器使用了自签名证书，系统无法验证其身份。"),
                                 "font-size: 12px; color: #8a5b14; background: #fff6e5; "
                                 "border: 1px solid #f3dfb0; border-radius: 6px; padding: 7px 9px;");
        banner->setWordWrap(true);
        dialog.content()->addWidget(banner);
        auto *detailsLabel = makeLabel(QString("证书名称：%1\nSHA-256 指纹：%2\n\n%3\n\n仅当你能确认这是自己的服务器时，才选择“信任此证书”。")
            .arg(subject, fingerprint, details),
            "font-size: 12px; color: #49566a;");
        detailsLabel->setTextFormat(Qt::PlainText);
        detailsLabel->setWordWrap(true);
        detailsLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        dialog.content()->addWidget(detailsLabel);
        dialog.content()->addStretch();
        auto *cancel = dialog.addButton(QStringLiteral("取消"));
        auto *trust = dialog.addButton(QStringLiteral("信任此证书"), YiukDialog::ButtonKind::Primary);
        (changed ? cancel : trust)->setDefault(true);
        QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
        QObject::connect(trust, &QPushButton::clicked, &dialog, &QDialog::accept);
        dialog.adjustSize();
        certificateDialog = &dialog;
        const int result = dialog.exec();
        certificateDialog = nullptr;
        if (result != QDialog::Accepted) {
            showStatusMessage("已取消连接：服务器证书未被信任", 5000);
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
        showStatusMessage("正在连接平台…", 3000);
        // 等窗口首帧渲染后再连接，避免启动时 TLS 握手与证书弹框抢在界面出现前
        QTimer::singleShot(0, this, [this] {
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
        // 标为 interrupted，applySessionDecision() 会因此早退，不会误报“用户拒绝”。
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

// 平台状态的唯一渲染入口：文案只由 platform->state() 推导，按钮文案与颜色同步。
// updatePlatformState、按钮点击、platform->stateChanged 都汇到这里，避免界面与状态脱节。
void MainWindow::refreshPlatformUi() {
    if (!platform) return;
    const QString state = platform->state();
    const bool connected = state == "connected";
    const bool connecting = state == "connecting" || state == "authenticating";
    if (platformState) {
        platformState->setText(connected ? "平台：已连接" : (connecting ? "平台：连接中" : "平台：未连接"));
        platformState->setStyleSheet(connected ? "font-size: 11px; color: #16825d; padding: 2px 5px;"
                                               : "font-size: 11px; color: #687588; padding: 2px 5px;");
    }
    if (deviceState) deviceState->setText(connected ? "设备：平台在线" : "设备：未注册");
    if (platformConnectButton) platformConnectButton->setText(connected || connecting ? "断开平台" : "连接平台");
    refreshDevicesPage();
}

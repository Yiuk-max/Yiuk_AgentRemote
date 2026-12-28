#include "platformclient.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonValue>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkProxyQuery>
#include <QRandomGenerator>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QtEndian>
#include <QUrl>
#include <limits>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
constexpr int kProtocolVersion = 1;
constexpr int kMaxMessageBytes = 256 * 1024;
// 限流是 1 分钟窗口的临时状态：用比普通重连更长的固定退避，等窗口滑过去。
constexpr int kRateLimitedRetryDelayMs = 60000;

QString certificateFingerprint(const QSslCertificate &certificate) {
    return QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex());
}

bool matchesPinnedFingerprint(const QString &pin, const QString &fingerprint) {
    return !pin.isEmpty() && !fingerprint.isEmpty() &&
           fingerprint.compare(pin, Qt::CaseInsensitive) == 0;
}

QString makeTemporaryPassword() {
    static constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    constexpr int alphabetSize = sizeof(alphabet) - 1;
    QString password;
    password.reserve(32);
    for (int i = 0; i < 32; ++i)
        password.append(QLatin1Char(alphabet[QRandomGenerator::system()->bounded(alphabetSize)]));
    return password;
}

QString detectOSVersion() {
    return QSysInfo::prettyProductName().trimmed();
}

QString detectMemorySize() {
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status) || status.ullTotalPhys == 0) return {};
    constexpr double kBytesPerGB = 1024.0 * 1024.0 * 1024.0;
    const double gb = static_cast<double>(status.ullTotalPhys) / kBytesPerGB;
    if (gb >= 1.0) return QStringLiteral("%1 GB").arg(qRound(gb));
    constexpr double kBytesPerMB = 1024.0 * 1024.0;
    const double mb = static_cast<double>(status.ullTotalPhys) / kBytesPerMB;
    return QStringLiteral("%1 MB").arg(qRound(mb));
#else
    return {};
#endif
}

QString detectGPUModel() {
#ifdef Q_OS_WIN
    QString fallback;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) continue;
        const QString name = QString::fromWCharArray(dd.DeviceString).trimmed();
        if (name.isEmpty()) continue;
        if (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
            if (!name.contains(QLatin1String("Microsoft Basic Display"), Qt::CaseInsensitive))
                return name;
        }
        if (fallback.isEmpty()) fallback = name;
    }
    return fallback;
#else
    return {};
#endif
}
} // namespace

QString PlatformClient::defaultAddress() {
    return QStringLiteral("103.185.248.64:29564");
}

QString PlatformClient::defaultPlayerPassword() {
    return QStringLiteral("Yiuk29564");
}

QString PlatformClient::normalizeAddress(const QString &raw) {
    QString value = raw.trimmed();
    if (value.isEmpty()) return value;
    static const char *const schemes[] = {"wss://", "ws://", "https://", "http://"};
    for (const char *scheme : schemes) {
        const QLatin1String prefix(scheme);
        if (value.startsWith(prefix, Qt::CaseInsensitive)) {
            value = value.mid(prefix.size()).trimmed();
            break;
        }
    }
    const int slash = value.indexOf(QLatin1Char('/'));
    if (slash >= 0) value = value.left(slash);
    const int query = value.indexOf(QLatin1Char('?'));
    if (query >= 0) value = value.left(query);
    value = value.trimmed();
    if (!value.isEmpty() && !value.contains(QLatin1Char(':'))) value += QStringLiteral(":29564");
    return value;
}

PlatformClient::PlatformClient(QObject *parent) : QObject(parent) {
    QNetworkProxyFactory::setUseSystemConfiguration(true);
    heartbeatTimer_.setInterval(15000);
    connect(&heartbeatTimer_, &QTimer::timeout, this, &PlatformClient::sendDeviceHeartbeat);
    reconnectTimer_.setSingleShot(true);
    connect(&reconnectTimer_, &QTimer::timeout, this, &PlatformClient::reconnectIfNeeded);
    linkWatchdogTimer_.setSingleShot(true);
    connect(&linkWatchdogTimer_, &QTimer::timeout, this, &PlatformClient::checkLinkAlive);
    connectTimeoutTimer_.setSingleShot(true);
    connect(&connectTimeoutTimer_, &QTimer::timeout, this, &PlatformClient::onConnectTimeout);
}

void PlatformClient::closeSocket() {
    if (!socket_) return;
    QTcpSocket *socket = socket_;
    socket_ = nullptr;
    socket->abort();
    socket->deleteLater();
}

void PlatformClient::setConfig(const Config &config) {
    config_ = config;
    proxyFallbackAttempted_ = false;
    forceDirectConnection_ = false;
    // 时间常量可能是调用方漏填的 0（旧代码只设置字段的一部分），统一兜回线上默认，
    // 避免 0 毫秒心跳或 0 毫秒看门狗把正常连接当成掉线。
    if (config_.heartbeatIntervalMs <= 0) config_.heartbeatIntervalMs = 15000;
    if (config_.linkStaleMs <= 0) config_.linkStaleMs = 45000;
    if (config_.connectTimeoutMs <= 0) config_.connectTimeoutMs = 12000;
    if (config_.reconnectBaseDelayMs <= 0) config_.reconnectBaseDelayMs = 1000;
    if (config_.reconnectMaxDelayMs <= 0) config_.reconnectMaxDelayMs = 30000;
    if (config_.reconnectMaxDelayMs < config_.reconnectBaseDelayMs)
        config_.reconnectMaxDelayMs = config_.reconnectBaseDelayMs;
    heartbeatTimer_.setInterval(config_.heartbeatIntervalMs);
}

void PlatformClient::connectToPlatform() {
    reconnectSuppressed_ = false;
    reconnectTimer_.stop();
    // 残留 socket（上次建连失败 / 被中止后未清理）先彻底清理再建连：
    // 这里绝不静默 return，避免“既不建连也不改状态”的分支。
    closeSocket();
    receiveBuffer_.clear();
    websocketHandshakeKey_.clear();
    websocketHandshakeComplete_ = false;
    connectionId_.clear();
    authenticated_ = false;
    registered_ = false;
    certificateErrorsSeen_ = false;
    tlsErrorReported_ = false;
    usingProxy_ = false;
    lastInboundFrameMs_ = 0;
    linkWatchdogTimer_.stop();
    connectTimeoutTimer_.stop();

    if (config_.address.trimmed().isEmpty()) {
        emit connectionError(QStringLiteral("未配置平台服务器地址"));
        setState(QStringLiteral("disconnected"));
        return;
    }
    const QString address = normalizeAddress(config_.address);
    const int portSeparator = address.lastIndexOf(QLatin1Char(':'));
    if (portSeparator <= 0) {
        emit connectionError(QStringLiteral("平台地址必须为 host:port"));
        setState(QStringLiteral("disconnected"));
        return;
    }
    const QString host = address.left(portSeparator);
    bool isPortValid = false;
    const int port = address.mid(portSeparator + 1).toInt(&isPortValid);
    if (!isPortValid || port < 1 || port > 65535) {
        emit connectionError(QStringLiteral("平台端口无效"));
        setState(QStringLiteral("disconnected"));
        return;
    }

    auto *socket = new QSslSocket(this);
    socket_ = socket;
    // 优先使用 VPN 配置的系统代理；如果代理无法完成 TLS 握手，则通过 Windows 路由表直接重试
    const QList<QNetworkProxy> proxies = QNetworkProxyFactory::systemProxyForQuery(
        QNetworkProxyQuery(host, static_cast<quint16>(port), QString(), QNetworkProxyQuery::TcpSocket));
    usingProxy_ = !forceDirectConnection_ && !proxies.isEmpty() &&
                  proxies.first().type() != QNetworkProxy::NoProxy;
    socket->setProxy(forceDirectConnection_ ? QNetworkProxy(QNetworkProxy::NoProxy)
                                            : QNetworkProxy(QNetworkProxy::DefaultProxy));
    connect(socket, &QTcpSocket::connected, this, &PlatformClient::onSocketConnected);
    connect(socket, &QSslSocket::encrypted, this, &PlatformClient::onTlsEncrypted);
    connect(socket, &QTcpSocket::readyRead, this, &PlatformClient::onSocketReadyRead);
    connect(socket, &QTcpSocket::disconnected, this, &PlatformClient::onSocketDisconnected);
    connect(socket, &QAbstractSocket::errorOccurred, this, &PlatformClient::onSocketError);
    connect(socket, &QSslSocket::sslErrors, this, [this, socket](const QList<QSslError> &errors) {
        if (config_.allowInsecure) {
            socket->ignoreSslErrors();
            return;
        }
        const QString fingerprint = certificateFingerprint(socket->peerCertificate());
        if (matchesPinnedFingerprint(config_.pinnedFingerprint, fingerprint)) {
            // QueryPeer 仍要求明确忽略匹配的证书错误，否则 Qt 会在触发 encrypted() 前中止连接
            socket->ignoreSslErrors();
            return;
        }
        // 完成传输层握手，以便 onTlsEncrypted() 在 Schannel 和 OpenSSL 上都能一致地判断证书
        // 证书验证通过前不会发送任何应用层数据帧
        certificateErrorsSeen_ = true;
        socket->ignoreSslErrors(errors);
    });

    setState(QStringLiteral("connecting"));
    // 单次建连（TCP+TLS+WS 握手+认证+注册）超时保护：不依赖 TCP 自身的长时间超时。
    connectTimeoutTimer_.start(config_.connectTimeoutMs);
    const auto networkProtocol = config_.forceIPv4 ? QAbstractSocket::IPv4Protocol
                                                   : QAbstractSocket::AnyIPProtocol;
    if (config_.tls) {
        // TLS 握手完成后，根据证书的 DER 指纹精确验证固定证书
        // 此处避免依赖不同后端的 CA 验证：Schannel 可能在 encrypted() 触发前中止自签名证书握手，并只报告容易误导的“远程主机已关闭”错误
        if (!config_.pinnedFingerprint.trimmed().isEmpty())
            socket->setPeerVerifyMode(QSslSocket::VerifyNone);
        else
            socket->setPeerVerifyMode(QSslSocket::QueryPeer);
        if (config_.forceTls12) {
            QSslConfiguration sslConfiguration = socket->sslConfiguration();
            sslConfiguration.setProtocol(QSsl::TlsV1_2);
            socket->setSslConfiguration(sslConfiguration);
        }
        if (!config_.caFile.trimmed().isEmpty()) {
            const QList<QSslCertificate> certificates = QSslCertificate::fromPath(config_.caFile.trimmed());
            if (certificates.isEmpty()) {
                emit connectionError(QStringLiteral("无法加载 CA 证书：%1").arg(config_.caFile));
            } else {
                QSslConfiguration sslConfiguration = socket->sslConfiguration();
                sslConfiguration.setCaCertificates(certificates);
                socket->setSslConfiguration(sslConfiguration);
            }
        }
        // 保留原始主机名用于 SNI 和证书主机名检查
        // 仅限制 DNS 和套接字路由使用的地址族
        socket->connectToHostEncrypted(host, static_cast<quint16>(port), host,
                                       QIODevice::ReadWrite, networkProtocol);
    } else {
        socket->connectToHost(host, static_cast<quint16>(port), QIODevice::ReadWrite,
                              networkProtocol);
    }
}

void PlatformClient::disconnectFromPlatform() {
    // 主动断开：禁止自动重连，停掉所有排程；四种状态下都要可观察地回到 disconnected，
    // 并且每次都显式发射 stateChanged，即使 state_ 本来就是 disconnected。
    reconnectSuppressed_ = true;
    reconnectTimer_.stop();
    heartbeatTimer_.stop();
    linkWatchdogTimer_.stop();
    connectTimeoutTimer_.stop();
    closeSocket();
    receiveBuffer_.clear();
    authenticated_ = false;
    registered_ = false;
    lastInboundFrameMs_ = 0;
    scheduledReconnectDelayMs_ = 0;
    reconnectAttempts_ = 0;
    state_ = QStringLiteral("disconnected");
    emit stateChanged(state_);
}

bool PlatformClient::linkAlive() const {
    if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState) return false;
    if (!authenticated_ || !registered_) return false;
    return lastInboundFrameMs_ > 0 &&
           (QDateTime::currentMSecsSinceEpoch() - lastInboundFrameMs_) <= config_.linkStaleMs;
}

bool PlatformClient::isConnected() const {
    return linkAlive();
}

int PlatformClient::reconnectDelaySeconds() const {
    if (!reconnectTimer_.isActive()) return 0;
    return (scheduledReconnectDelayMs_ + 999) / 1000;
}

void PlatformClient::onSocketConnected() {
    auto *socket = qobject_cast<QTcpSocket *>(sender());
    if (!socket || socket != socket_) return;
    // 仅当 onTlsEncrypted() 接受证书后才开始 WebSocket 握手
    if (config_.tls) return;
    beginWebSocketHandshake();
}

void PlatformClient::onTlsEncrypted() {
    auto *socket = qobject_cast<QSslSocket *>(sender());
    if (!socket || socket != socket_) return;
    const QSslCertificate certificate = socket->peerCertificate();
    const QString fingerprint = certificateFingerprint(certificate);
    if (config_.allowInsecure || matchesPinnedFingerprint(config_.pinnedFingerprint, fingerprint)) {
        beginWebSocketHandshake();
        return;
    }
    if (!certificateErrorsSeen_ && config_.pinnedFingerprint.isEmpty()) {
        // 已通过平台 CA 存储验证证书
        beginWebSocketHandshake();
        return;
    }
    rejectCertificate(fingerprint, certificate.subjectDisplayName(),
                      QStringLiteral("系统证书库无法验证该服务器证书"),
                      !config_.pinnedFingerprint.isEmpty());
}

void PlatformClient::rejectCertificate(const QString &fingerprint, const QString &subject,
                                       const QString &details, bool changed) {
    reconnectSuppressed_ = true;
    tlsErrorReported_ = true;
    reconnectTimer_.stop();
    heartbeatTimer_.stop();
    linkWatchdogTimer_.stop();
    connectTimeoutTimer_.stop();
    if (socket_) socket_->abort();
    setState(QStringLiteral("disconnected"));
    emit connectionError(QStringLiteral("服务器证书未被信任：%1").arg(subject));
    if (!fingerprint.isEmpty())
        emit certificateUntrusted(fingerprint, subject, details, changed);
}

void PlatformClient::beginWebSocketHandshake() {
    if (!socket_ || websocketHandshakeComplete_ || !websocketHandshakeKey_.isEmpty()) return;
    QByteArray nonce(16, Qt::Uninitialized);
    for (int i = 0; i < nonce.size(); ++i)
        nonce[i] = static_cast<char>(QRandomGenerator::system()->generate() & 0xff);
    websocketHandshakeKey_ = nonce.toBase64();
    QString host = config_.address.trimmed();
    const int schemeSeparator = host.indexOf(QStringLiteral("://"));
    if (schemeSeparator >= 0) host.remove(0, schemeSeparator + 3);
    const int portSeparator = host.lastIndexOf(QLatin1Char(':'));
    if (portSeparator > 0) host.truncate(portSeparator);
    const QByteArray request = "GET / HTTP/1.1\r\nHost: " + host.toUtf8() + "\r\n"
                               "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                               "Sec-WebSocket-Key: " + websocketHandshakeKey_ + "\r\n"
                               "Sec-WebSocket-Version: 13\r\n\r\n";
    socket_->write(request);
}

void PlatformClient::sendWebSocketControlFrame(quint8 opcode, const QByteArray &payload) {
    if (!socket_ || !websocketHandshakeComplete_ || payload.size() > 125) return;
    QByteArray frame;
    frame.append(static_cast<char>(0x80 | opcode));
    frame.append(static_cast<char>(0x80 | payload.size()));
    QByteArray maskingKey(4, Qt::Uninitialized);
    for (int i = 0; i < maskingKey.size(); ++i)
        maskingKey[i] = static_cast<char>(QRandomGenerator::system()->generate() & 0xff);
    frame += maskingKey;
    for (int i = 0; i < payload.size(); ++i)
        frame.append(static_cast<char>(payload.at(i) ^ maskingKey.at(i % 4)));
    socket_->write(frame);
}

void PlatformClient::sendPlatformAuthentication() {
    QJsonObject authenticationRequest{
        {QStringLiteral("version"), kProtocolVersion},
        {QStringLiteral("business_type"), QStringLiteral("agent_assist")},
        {QStringLiteral("type"), QStringLiteral("authenticate_player")},
        {QStringLiteral("identity_type"), QStringLiteral("player")},
        {QStringLiteral("player_password"), config_.playerPassword},
    };
    sendProtocolMessage(authenticationRequest);
}

void PlatformClient::onSocketReadyRead() {
    auto *socket = qobject_cast<QTcpSocket *>(sender());
    if (!socket || socket != socket_) return;
    touchLinkAlive();
    receiveBuffer_ += socket->readAll();
    if (!websocketHandshakeComplete_) {
        const int headersEnd = receiveBuffer_.indexOf("\r\n\r\n");
        if (headersEnd < 0) return;
        const QByteArray headers = receiveBuffer_.left(headersEnd);
        receiveBuffer_.remove(0, headersEnd + 4);
        const QByteArray expectedAcceptValue = QCryptographicHash::hash(
            websocketHandshakeKey_ + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", QCryptographicHash::Sha1).toBase64();
        const QByteArray lowerHeaders = headers.toLower();
        const QByteArray expectedAccept = ("sec-websocket-accept: " + expectedAcceptValue).toLower();
        if (!headers.startsWith("HTTP/1.1 101 ") || !lowerHeaders.contains(expectedAccept)) {
            emit connectionError(QStringLiteral("WebSocket 握手失败"));
            socket_->abort();
            return;
        }
        websocketHandshakeComplete_ = true;
        websocketHandshakeKey_.clear();
        sendPlatformAuthentication();
    }
    while (receiveBuffer_.size() >= 2) {
        const auto *data = reinterpret_cast<const uchar *>(receiveBuffer_.constData());
        const quint8 opcodeAndFlags = data[0];
        const quint8 maskAndLength = data[1];
        quint64 payloadLength = maskAndLength & 0x7f;
        int frameHeaderBytes = 2;
        if (payloadLength == 126) {
            if (receiveBuffer_.size() < 4) return;
            payloadLength = qFromBigEndian<quint16>(data + 2);
            frameHeaderBytes = 4;
        } else if (payloadLength == 127) {
            if (receiveBuffer_.size() < 10) return;
            payloadLength = qFromBigEndian<quint64>(data + 2);
            frameHeaderBytes = 10;
        }
        if (payloadLength > kMaxMessageBytes) {
            emit connectionError(QStringLiteral("平台 WebSocket 消息超过上限"));
            socket_->abort();
            return;
        }
        if (receiveBuffer_.size() < frameHeaderBytes + static_cast<qsizetype>(payloadLength)) return;
        const QByteArray payload = receiveBuffer_.mid(frameHeaderBytes, static_cast<qsizetype>(payloadLength));
        receiveBuffer_.remove(0, frameHeaderBytes + static_cast<qsizetype>(payloadLength));
        if ((opcodeAndFlags & 0x0f) == 0x8) {
            socket_->abort();
            return;
        }
        if ((opcodeAndFlags & 0x0f) == 0x9) {
            sendWebSocketControlFrame(0xA, payload);
            continue;
        }
        if ((opcodeAndFlags & 0x0f) == 0xA) continue;
        if ((opcodeAndFlags & 0x0f) != 0x2 || (opcodeAndFlags & 0x80) == 0 || (maskAndLength & 0x80) != 0) {
            emit connectionError(QStringLiteral("平台 WebSocket 帧无效"));
            socket_->abort();
            return;
        }
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            emit connectionError(QStringLiteral("平台消息不是有效 JSON"));
            continue;
        }
        dispatchPlatformMessage(document.object());
    }
}

void PlatformClient::onSocketDisconnected() {
    auto *socket = qobject_cast<QSslSocket *>(sender());
    if (!socket || socket != socket_) return;
    if (usingProxy_ && !proxyFallbackAttempted_ && config_.tls && !socket->isEncrypted()) {
        retryWithoutProxy();
        return;
    }
    handleSocketFailure();
}

void PlatformClient::onSocketError(QAbstractSocket::SocketError error) {
    auto *socket = qobject_cast<QSslSocket *>(sender());
    if (!socket || socket != socket_) return;
    if (usingProxy_ && !proxyFallbackAttempted_ && config_.tls && !socket->isEncrypted() &&
        (error == QAbstractSocket::RemoteHostClosedError ||
         error == QAbstractSocket::SslHandshakeFailedError ||
         error == QAbstractSocket::ProxyConnectionClosedError ||
         error == QAbstractSocket::ProxyConnectionRefusedError ||
         error == QAbstractSocket::ProxyConnectionTimeoutError)) {
        retryWithoutProxy();
        return;
    }
    if (tlsErrorReported_) {
        // TLS 对话框和提示信息已经说明失败原因；握手中止通常会在此处显示为 RemoteHostClosedError
        return;
    }
    QString connectionErrorText;
    const bool closedDuringTlsHandshake = config_.tls && !socket->isEncrypted() &&
                                    (error == QAbstractSocket::RemoteHostClosedError ||
                                     error == QAbstractSocket::SslHandshakeFailedError);
    if (closedDuringTlsHandshake) {
        connectionErrorText = QStringLiteral("TLS 握手失败：服务器在加密连接建立前关闭了连接，请检查服务端 TLS 配置或中间防火墙");
    } else {
        switch (error) {
        case QAbstractSocket::ConnectionRefusedError:
            connectionErrorText = QStringLiteral("服务器拒绝连接：端口未开放，或平台服务未启动");
            break;
        case QAbstractSocket::HostNotFoundError:
            connectionErrorText = QStringLiteral("找不到服务器地址，请检查域名或 IP");
            break;
        case QAbstractSocket::SocketTimeoutError:
            connectionErrorText = QStringLiteral("连接超时，请检查网络或防火墙");
            break;
        case QAbstractSocket::RemoteHostClosedError:
            connectionErrorText = QStringLiteral("服务器断开了连接（证书或协议可能不匹配）");
            break;
        case QAbstractSocket::SslHandshakeFailedError:
            connectionErrorText = QStringLiteral("TLS 握手失败，请检查端口是否为平台服务端口");
            break;
        default:
            connectionErrorText = socket->errorString();
            break;
        }
    }
    if (!connectionErrorText.isEmpty()) emit connectionError(connectionErrorText);
    // 任何一次失败建连都必须排程下一次重试（除非被抑制），不能停在 connecting 悬空。
    if (!reconnectSuppressed_) handleSocketFailure();
}

void PlatformClient::sendDeviceHeartbeat() {
    if (!registered_) return;
    sendProtocolMessage(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("device_heartbeat")},
        {QStringLiteral("device_id"), config_.deviceId},
    });
}

void PlatformClient::reconnectIfNeeded() {
    if (reconnectSuppressed_ || socket_) return;
    connectToPlatform();
}

void PlatformClient::retryWithoutProxy() {
    if (proxyFallbackAttempted_ || reconnectSuppressed_) return;
    proxyFallbackAttempted_ = true;
    forceDirectConnection_ = true;
    closeSocket();
    connectToPlatform();
}

void PlatformClient::scheduleReconnect() {
    if (reconnectSuppressed_) return;
    ++reconnectAttempts_;
    const int attempt = reconnectAttempts_;
    const int reconnectDelayMs = qMin(config_.reconnectMaxDelayMs,
                                      config_.reconnectBaseDelayMs * (1 << qMin(attempt - 1, 5)));
    scheduledReconnectDelayMs_ = reconnectDelayMs;
    reconnectTimer_.start(reconnectDelayMs);
    emit reconnectScheduled((reconnectDelayMs + 999) / 1000, attempt);
}

// 统一清理当前 socket 并回到 disconnected；未抑制时排程重连。可重复调用：
// socket_ 置空后第二次调用只做状态收敛，不会重复排程。
void PlatformClient::handleSocketFailure() {
    closeSocket();
    heartbeatTimer_.stop();
    linkWatchdogTimer_.stop();
    connectTimeoutTimer_.stop();
    authenticated_ = false;
    registered_ = false;
    lastInboundFrameMs_ = 0;
    setState(QStringLiteral("disconnected"));
    if (!reconnectSuppressed_) scheduleReconnect();
}

void PlatformClient::touchLinkAlive() {
    lastInboundFrameMs_ = QDateTime::currentMSecsSinceEpoch();
    if (state_ == QStringLiteral("connected"))
        linkWatchdogTimer_.start(config_.linkStaleMs);
}

void PlatformClient::checkLinkAlive() {
    if (state_ != QStringLiteral("connected")) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (lastInboundFrameMs_ > 0 && (now - lastInboundFrameMs_) <= config_.linkStaleMs) {
        // 有迟到的新帧：按剩余时间重新排程，避免误判。
        linkWatchdogTimer_.start(static_cast<int>(config_.linkStaleMs - (now - lastInboundFrameMs_)));
        return;
    }
    emit linkLost(QStringLiteral("平台心跳超时"));
    handleSocketFailure();
}

void PlatformClient::onConnectTimeout() {
    // 只有"建连中"才算超时：已经连上（connected）或已经收敛到 disconnected 时
    // 不再重复触发，避免第二次排程把重试计数抬高。
    if (state_ != QStringLiteral("connecting") && state_ != QStringLiteral("authenticating")) return;
    emit connectionError(QStringLiteral("连接超时，请检查网络或防火墙"));
    handleSocketFailure();
}

void PlatformClient::setState(const QString &state) {
    if (state_ == state) return;
    state_ = state;
    emit stateChanged(state_);
}

void PlatformClient::sendProtocolMessage(const QJsonObject &message) {
    if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState || !websocketHandshakeComplete_) return;
    QJsonObject protocolMessage = message;
    protocolMessage.insert(QStringLiteral("version"), kProtocolVersion);
    if (!protocolMessage.contains(QStringLiteral("business_type")))
        protocolMessage.insert(QStringLiteral("business_type"), QStringLiteral("agent_assist"));
    const QByteArray encodedMessage = QJsonDocument(protocolMessage).toJson(QJsonDocument::Compact);
    if (encodedMessage.size() > kMaxMessageBytes) {
        emit connectionError(QStringLiteral("平台消息超过大小上限"));
        return;
    }
    const QByteArray &messageBytes = encodedMessage;
    QByteArray websocketFrame;
    websocketFrame.append(static_cast<char>(0x82));
    const quint64 payloadLength = static_cast<quint64>(messageBytes.size());
    if (payloadLength < 126) {
        websocketFrame.append(static_cast<char>(0x80 | payloadLength));
    } else if (payloadLength <= 0xffff) {
        websocketFrame.append(static_cast<char>(0x80 | 126));
        const auto shortPayloadLength = static_cast<quint16>(payloadLength);
        websocketFrame.append(static_cast<char>(shortPayloadLength >> 8));
        websocketFrame.append(static_cast<char>(shortPayloadLength));
    } else {
        websocketFrame.append(static_cast<char>(0x80 | 127));
        for (int i = 7; i >= 0; --i) websocketFrame.append(static_cast<char>(payloadLength >> (i * 8)));
    }
    QByteArray maskingKey(4, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i)
        maskingKey[i] = static_cast<char>(QRandomGenerator::system()->generate() & 0xff);
    websocketFrame += maskingKey;
    for (qsizetype i = 0; i < messageBytes.size(); ++i)
        websocketFrame.append(static_cast<char>(messageBytes.at(i) ^ maskingKey.at(i % 4)));
    socket_->write(websocketFrame);
}

void PlatformClient::dispatchPlatformMessage(const QJsonObject &message) {
    const QString type = message.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("authenticated")) {
        connectionId_ = message.value(QStringLiteral("connection_id")).toString();
        serverCapabilities_.clear();
        for (const QJsonValue &capability : message.value(QStringLiteral("server_capabilities")).toArray())
            serverCapabilities_.insert(capability.toString());
        authenticated_ = true;
        setState(QStringLiteral("authenticating"));
        QJsonObject registerMessage{
            {QStringLiteral("type"), QStringLiteral("register_device")},
            {QStringLiteral("device_id"), config_.deviceId},
            {QStringLiteral("device_name"), config_.deviceName},
            {QStringLiteral("platform"), QStringLiteral("windows")},
            {QStringLiteral("temporary_password"), config_.temporaryPassword},
            {QStringLiteral("password_version"), config_.passwordVersion},
            {QStringLiteral("expires_at"), QDateTime::currentSecsSinceEpoch() + config_.ttlSeconds},
            // 能力与版本：平台存进设备快照，用于判断是否下发 execute_native。
            {QStringLiteral("client_version"), config_.clientVersion},
            {QStringLiteral("capabilities"), QJsonArray::fromStringList(config_.capabilities)},
        };
        const QString osVersion = detectOSVersion();
        const QString memorySize = detectMemorySize();
        const QString gpuModel = detectGPUModel();
        if (!osVersion.isEmpty()) registerMessage.insert(QStringLiteral("os_version"), osVersion);
        if (!memorySize.isEmpty()) registerMessage.insert(QStringLiteral("memory_size"), memorySize);
        if (!gpuModel.isEmpty()) registerMessage.insert(QStringLiteral("gpu_model"), gpuModel);
        sendProtocolMessage(registerMessage);
        return;
    }
    if (type == QLatin1String("device_registered")) {
        registered_ = true;
        for (const QJsonValue &capability : message.value(QStringLiteral("server_capabilities")).toArray())
            serverCapabilities_.insert(capability.toString());
        // 服务端在“请求的设备码已被占用且密码不匹配”时会重新分配设备码。
        // 必须采纳回传值，否则心跳、会话和后续重连都会继续用旧码。
        const QString assignedDeviceId = message.value(QStringLiteral("device_id")).toString();
        if (!assignedDeviceId.isEmpty() && assignedDeviceId != config_.deviceId) {
            config_.deviceId = assignedDeviceId;
            emit deviceCodeAssigned(assignedDeviceId);
        }
        const QString serverPassword = message.value(QStringLiteral("temporary_password")).toString();
        const int previousPasswordVersion = config_.passwordVersion;
        if (!serverPassword.isEmpty())
            config_.temporaryPassword = serverPassword;
        if (message.value(QStringLiteral("password_version")).isDouble())
            config_.passwordVersion = message.value(QStringLiteral("password_version")).toInt();
        const bool serverRotatedPassword = !serverPassword.isEmpty() ||
                                           config_.passwordVersion != previousPasswordVersion;
        if (serverRotatedPassword) {
            rotatePasswordOnFirstRegistration_ = false;
            emit credentialsRenewed(config_.temporaryPassword, config_.passwordVersion);
        } else if (rotatePasswordOnFirstRegistration_) {
            rotatePasswordOnFirstRegistration_ = false;
            pendingTemporaryPassword_ = makeTemporaryPassword();
            updateTemporaryPassword(pendingTemporaryPassword_, config_.passwordVersion + 1, config_.ttlSeconds);
        }
        reconnectAttempts_ = 0;
        scheduledReconnectDelayMs_ = 0;
        connectTimeoutTimer_.stop();
        lastInboundFrameMs_ = QDateTime::currentMSecsSinceEpoch();
        setState(QStringLiteral("connected"));
        heartbeatTimer_.start();
        linkWatchdogTimer_.start(config_.linkStaleMs);
        const QJsonObject device = message.value(QStringLiteral("device")).toObject();
        emit registered(device);
        return;
    }
    if (type == QLatin1String("device_list")) {
        emit deviceListReceived(message.value(QStringLiteral("devices")).toArray(),
                                message.value(QStringLiteral("correlation_id")).toString());
        return;
    }
    if (type == QLatin1String("session_request")) {
        emit sessionRequested(message.value(QStringLiteral("session")).toObject());
        return;
    }
    if (type == QLatin1String("session_created")) {
        emit sessionCreated(message.value(QStringLiteral("session")).toObject());
        return;
    }
    if (type == QLatin1String("session_status")) {
        emit sessionUpdated(message.value(QStringLiteral("session")).toObject());
        return;
    }
    if (type == QLatin1String("ask_user")) {
        emit userQuestionRequested(message);
        return;
    }
    if (type == QLatin1String("cancel_user_question")) {
        emit userQuestionCanceled(message);
        return;
    }
    if (type == QLatin1String("execute_command")) {
        emit commandRequested(message.value(QStringLiteral("session_id")).toString(),
                              message.value(QStringLiteral("request_id")).toString(),
                              message.value(QStringLiteral("command")).toString(),
                              message.value(QStringLiteral("working_directory")).toString(),
                              message.value(QStringLiteral("timeout_seconds")).toInt(60));
        return;
    }
    if (type == QLatin1String("execute_native")) {
        emit nativeRequested(message.value(QStringLiteral("session_id")).toString(),
                             message.value(QStringLiteral("request_id")).toString(),
                             message.value(QStringLiteral("operation")).toString(),
                             message.value(QStringLiteral("arguments")).toObject(),
                             message.value(QStringLiteral("timeout_seconds")).toInt(10));
        return;
    }
    if (type == QLatin1String("command_output")) {
        emit commandOutputReceived(message.value(QStringLiteral("session_id")).toString(),
                           message.value(QStringLiteral("request_id")).toString(),
                           message.value(QStringLiteral("stream")).toString(),
                           message.value(QStringLiteral("data")).toString(),
                           static_cast<quint64>(message.value(QStringLiteral("sequence")).toDouble()),
                           message.value(QStringLiteral("truncated")).toBool());
        return;
    }
    if (type == QLatin1String("command_result")) {
        emit commandResultReceived(message.value(QStringLiteral("session_id")).toString(),
                           message.value(QStringLiteral("request_id")).toString(),
                           message.value(QStringLiteral("status")).toString(),
                           message.value(QStringLiteral("exit_code")),
                           message.value(QStringLiteral("result_known")).toBool(),
                           message.value(QStringLiteral("truncated")).toBool());
        return;
    }
    if (type == QLatin1String("download_file")) {
        emit fileDownloadRequested(message.value(QStringLiteral("session_id")).toString(),
                                   message.value(QStringLiteral("request_id")).toString(),
                                   message.value(QStringLiteral("remote_path")).toString());
        return;
    }
    if (type == QLatin1String("upload_file")) {
        emit fileUploadRequested(message.value(QStringLiteral("session_id")).toString(),
                                 message.value(QStringLiteral("request_id")).toString(),
                                 message.value(QStringLiteral("remote_path")).toString(),
                                 message.value(QStringLiteral("file_name")).toString(),
                                 static_cast<qint64>(message.value(QStringLiteral("file_size")).toDouble()),
                                 message.value(QStringLiteral("file_sha256")).toString(),
                                 message.value(QStringLiteral("overwrite")).toBool());
        return;
    }
    if (type == QLatin1String("file_upload_chunk")) {
        emit fileUploadChunkReceived(message.value(QStringLiteral("session_id")).toString(),
                                     message.value(QStringLiteral("request_id")).toString(),
                                     static_cast<quint64>(message.value(QStringLiteral("sequence")).toDouble()),
                                     message.value(QStringLiteral("data")).toString(),
                                     message.value(QStringLiteral("eof")).toBool());
        return;
    }
    if (type == QLatin1String("cancel_file_upload")) {
        emit fileUploadCanceled(message.value(QStringLiteral("session_id")).toString(),
                                message.value(QStringLiteral("request_id")).toString());
        return;
    }
    if (type == QLatin1String("cancel_file_download")) {
        emit fileDownloadCanceled(message.value(QStringLiteral("session_id")).toString(),
                                 message.value(QStringLiteral("request_id")).toString());
        return;
    }
    if (type == QLatin1String("cancel_command")) {
        emit cancelRequested(message.value(QStringLiteral("session_id")).toString(),
                             message.value(QStringLiteral("request_id")).toString());
        return;
    }
    if (type == QLatin1String("close_session")) {
        emit closeRequested(message.value(QStringLiteral("session_id")).toString(),
                            message.value(QStringLiteral("code")).toString(),
                            message.value(QStringLiteral("message")).toString());
        return;
    }
    if (type == QLatin1String("screen_push_hint")) {
        emit screenPushHint(message.value(QStringLiteral("session_id")).toString(),
                            static_cast<qint64>(message.value(QStringLiteral("horizon_ms")).toDouble()),
                            message.value(QStringLiteral("reason")).toString());
        return;
    }
    if (type == QLatin1String("screen_frame_rejected")) {
        emit screenFrameRejected(message.value(QStringLiteral("session_id")).toString(),
                                 message.value(QStringLiteral("frame_id")).toString(),
                                 message.value(QStringLiteral("code")).toString(),
                                 message.value(QStringLiteral("message")).toString());
        return;
    }
    if (type == QLatin1String("temporary_password_updated")) {
        if (message.value(QStringLiteral("password_version")).isDouble())
            config_.passwordVersion = message.value(QStringLiteral("password_version")).toInt();
        const QString serverPassword = message.value(QStringLiteral("temporary_password")).toString();
        if (!serverPassword.isEmpty())
            config_.temporaryPassword = serverPassword;
        else if (!pendingTemporaryPassword_.isEmpty())
            config_.temporaryPassword = pendingTemporaryPassword_;
        pendingTemporaryPassword_.clear();
        const qint64 expiresAt = static_cast<qint64>(message.value(QStringLiteral("expires_at")).toDouble());
        emit temporaryPasswordUpdated(config_.temporaryPassword, config_.passwordVersion, expiresAt);
        return;
    }
    if (type == QLatin1String("error")) {
        const QString code = message.value(QStringLiteral("code")).toString();
        const QString text = message.value(QStringLiteral("message")).toString();
        const QString correlationId = message.value(QStringLiteral("correlation_id")).toString();
        if (!correlationId.isEmpty()) emit requestFailed(correlationId, code, text);
        emit platformError(code, text);
        if (code == QLatin1String("DEVICE_ALREADY_ONLINE")) {
            // 这不是永久性故障：平台仍保留此设备 ID 的旧连接，通常是尚未达到心跳超时期限的半开 TCP 套接字
            // 延迟后重试，而不是一直保持离线状态直到用户手动重连
            heartbeatTimer_.stop();
            if (socket_)
                socket_->abort(); // onSocketDisconnected() 会安排延迟重试
            else if (!reconnectSuppressed_)
                scheduleReconnect();
            return;
        }
        if (code == QLatin1String("RATE_LIMITED")) {
            // 限流是 1 分钟窗口的临时状态（认证或注册超出单 IP 配额），必须退避重试。
            // 早先把 RATE_LIMITED 当成永久错误，服务端重启后同一出口 IP 的设备
            // 一旦撞上配额就再也不会自己重连。
            heartbeatTimer_.stop();
            if (socket_) {
                socket_->abort();
            } else {
                reconnectSuppressed_ = false;
                reconnectTimer_.start(kRateLimitedRetryDelayMs);
            }
            return;
        }
        if (code == QLatin1String("BAD_PASSWORD") || code == QLatin1String("BAD_IDENTITY") ||
            code == QLatin1String("BUSINESS_TYPE_NOT_SUPPORTED") || code == QLatin1String("BAD_VERSION") ||
            code == QLatin1String("BAD_TEMPORARY_PASSWORD") || code == QLatin1String("TEMPORARY_PASSWORD_EXPIRED") ||
            code == QLatin1String("TEMPORARY_PASSWORD_REVOKED") || code == QLatin1String("STALE_PASSWORD_VERSION") ||
            code == QLatin1String("DEVICE_NOT_FOUND") || code == QLatin1String("DEVICE_LIMIT")) {
            // 重新连接无法修复这些错误
            // 停止重试，等待用户修正设置或手动重新连接
            reconnectSuppressed_ = true;
            heartbeatTimer_.stop();
            if (socket_) socket_->abort();
        }
        return;
    }
    // 忽略 ping/pong/heartbeat_ack 等通知消息
}

void PlatformClient::sendUserReply(const QJsonObject &reply) {
    QJsonObject message = reply;
    if (!message.contains(QStringLiteral("type"))) message.insert(QStringLiteral("type"), QStringLiteral("user_reply"));
    sendProtocolMessage(message);
}

void PlatformClient::approveSession(const QString &sessionId) {
    QJsonObject message{{QStringLiteral("type"), QStringLiteral("approve_session")},
                        {QStringLiteral("session_id"), sessionId}};
    // 批准时把当前临时密码一并交给平台转给操作者：断线后它可以在密码有效期内直接重连，
    // 不必再弹一次审批。服务端会核对这是设备当前的密码，不是就只批准、不转交。
    if (!config_.temporaryPassword.isEmpty())
        message.insert(QStringLiteral("temporary_password"), config_.temporaryPassword);
    sendProtocolMessage(message);
}

void PlatformClient::rejectSession(const QString &sessionId) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("reject_session")},
                     {QStringLiteral("session_id"), sessionId},
                     {QStringLiteral("message"), QStringLiteral("rejected_by_owner")}});
}

void PlatformClient::sendCommandOutput(const QString &sessionId, const QString &requestId, const QString &stream,
                                       const QString &data, quint64 sequence) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("command_output")},
                     {QStringLiteral("session_id"), sessionId},
                     {QStringLiteral("request_id"), requestId},
                     {QStringLiteral("stream"), stream},
                     {QStringLiteral("data"), data},
                     {QStringLiteral("sequence"), static_cast<double>(sequence)}});
}

void PlatformClient::sendCommandResult(const QString &sessionId, const QString &requestId, const QString &status,
                                       const QJsonValue &exitCode, bool resultKnown, bool truncated) {
    QJsonObject message{{QStringLiteral("type"), QStringLiteral("command_result")},
                        {QStringLiteral("session_id"), sessionId},
                        {QStringLiteral("request_id"), requestId},
                        {QStringLiteral("status"), status},
                        {QStringLiteral("result_known"), resultKnown},
                        {QStringLiteral("truncated"), truncated}};
    if (!exitCode.isNull() && !exitCode.isUndefined()) message.insert(QStringLiteral("exit_code"), exitCode);
    sendProtocolMessage(message);
}

void PlatformClient::sendFileDownloadChunk(const QString &sessionId, const QString &requestId, quint64 sequence,
                                   const QByteArray &data, bool eof) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("file_chunk")},
                     {QStringLiteral("session_id"), sessionId},
                     {QStringLiteral("request_id"), requestId},
                     {QStringLiteral("sequence"), static_cast<double>(sequence)},
                     {QStringLiteral("data"), QString::fromLatin1(data.toBase64())},
                     {QStringLiteral("eof"), eof}});
}

void PlatformClient::sendFileDownloadResult(const QString &sessionId, const QString &requestId,
                                            const QString &status, const QString &fileName, qint64 fileSize,
                                            const QString &sha256, bool resultKnown) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("file_download_result")},
                     {QStringLiteral("session_id"), sessionId},
                     {QStringLiteral("request_id"), requestId},
                     {QStringLiteral("status"), status},
                     {QStringLiteral("file_name"), fileName},
                     {QStringLiteral("file_size"), static_cast<double>(fileSize)},
                     {QStringLiteral("file_sha256"), sha256},
                     {QStringLiteral("result_known"), resultKnown}});
}

void PlatformClient::sendFileUploadResult(const QString &sessionId, const QString &requestId,
                                          const QString &status, const QString &remotePath,
                                          const QString &fileName, qint64 fileSize,
                                          const QString &sha256, bool resultKnown) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("file_upload_result")},
                     {QStringLiteral("session_id"), sessionId},
                     {QStringLiteral("request_id"), requestId},
                     {QStringLiteral("status"), status},
                     {QStringLiteral("remote_path"), remotePath},
                     {QStringLiteral("file_name"), fileName},
                     {QStringLiteral("file_size"), static_cast<double>(fileSize)},
                     {QStringLiteral("file_sha256"), sha256},
                     {QStringLiteral("result_known"), resultKnown}});
}

void PlatformClient::updateTemporaryPassword(const QString &password, int version, int ttlSeconds) {
    pendingTemporaryPassword_ = password;
    QJsonObject message{{QStringLiteral("type"), QStringLiteral("update_temporary_password")},
                        {QStringLiteral("temporary_password"), password},
                        {QStringLiteral("password_version"), version}};
    if (ttlSeconds > 0) message.insert(QStringLiteral("expires_at"), QDateTime::currentSecsSinceEpoch() + ttlSeconds);
    sendProtocolMessage(message);
}

void PlatformClient::requestSessionClose(const QString &sessionId) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("close_session")},
                     {QStringLiteral("session_id"), sessionId}});
}

void PlatformClient::requestCommandCancel(const QString &sessionId, const QString &requestId) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("cancel_command")},
                     {QStringLiteral("session_id"), sessionId},
                     {QStringLiteral("request_id"), requestId}});
}

qint64 PlatformClient::pendingWriteBytes() const {
    return socket_ ? socket_->bytesToWrite() : 0;
}

void PlatformClient::sendScreenFrameBegin(const QString &sessionId, const QString &frameId, quint64 sequence,
                                          const QString &format, int width, int height,
                                          int screenLeft, int screenTop, int screenWidth, int screenHeight,
                                          qint64 sizeBytes, const QString &sha256, qint64 capturedAt) {
    sendProtocolMessage(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("screen_frame_begin")},
        {QStringLiteral("session_id"), sessionId},
        {QStringLiteral("screenshot"), QJsonObject{
            {QStringLiteral("frame_id"), frameId},
            {QStringLiteral("sequence"), static_cast<double>(sequence)},
            {QStringLiteral("format"), format},
            {QStringLiteral("width"), width},
            {QStringLiteral("height"), height},
            {QStringLiteral("screen_left"), screenLeft},
            {QStringLiteral("screen_top"), screenTop},
            {QStringLiteral("screen_width"), screenWidth},
            {QStringLiteral("screen_height"), screenHeight},
            {QStringLiteral("scope"), QStringLiteral("desktop")},
            {QStringLiteral("size_bytes"), static_cast<double>(sizeBytes)},
            {QStringLiteral("sha256"), sha256},
            {QStringLiteral("captured_at"), static_cast<double>(capturedAt)},
        }},
    });
}

void PlatformClient::sendScreenFrameChunk(const QString &sessionId, const QString &frameId, quint64 sequence,
                                          const QString &base64Data, bool eof) {
    sendProtocolMessage(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("screen_frame_chunk")},
        {QStringLiteral("session_id"), sessionId},
        {QStringLiteral("frame_id"), frameId},
        {QStringLiteral("sequence"), static_cast<double>(sequence)},
        {QStringLiteral("data"), base64Data},
        {QStringLiteral("eof"), eof},
    });
}

void PlatformClient::sendScreenFrameUnchanged(const QString &sessionId, const QString &frameId,
                                              quint64 sequence, qint64 capturedAt) {
    sendProtocolMessage(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("screen_frame_unchanged")},
        {QStringLiteral("session_id"), sessionId},
        {QStringLiteral("frame_id"), frameId},
        {QStringLiteral("sequence"), static_cast<double>(sequence)},
        {QStringLiteral("captured_at"), static_cast<double>(capturedAt)},
    });
}

void PlatformClient::listDevices(const QString &correlationId) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("list_devices")},
                     {QStringLiteral("request_id"), correlationId},
                     {QStringLiteral("correlation_id"), correlationId}});
}


void PlatformClient::requestSession(const QString &deviceId, const QString &purpose,
                                    const QString &temporaryPassword) {
    sendProtocolMessage(QJsonObject{{QStringLiteral("type"), QStringLiteral("request_session")},
                     {QStringLiteral("device_id"), deviceId},
                     {QStringLiteral("purpose"), purpose},
                     {QStringLiteral("temporary_password"), temporaryPassword}});
}

void PlatformClient::submitCommand(const QString &sessionId, const QString &requestId, const QString &command,
                                    const QString &workingDirectory, int timeoutSeconds) {
    QJsonObject message{{QStringLiteral("type"), QStringLiteral("execute_command")},
                        {QStringLiteral("session_id"), sessionId},
                        {QStringLiteral("request_id"), requestId},
                        {QStringLiteral("command"), command}};
    if (!workingDirectory.isEmpty()) message.insert(QStringLiteral("working_directory"), workingDirectory);
    if (timeoutSeconds > 0) message.insert(QStringLiteral("timeout_seconds"), timeoutSeconds);
    sendProtocolMessage(message);
}

void PlatformClient::submitNative(const QString &sessionId, const QString &requestId, const QString &operation,
                                  const QJsonObject &arguments, int timeoutSeconds) {
    QJsonObject message{{QStringLiteral("type"), QStringLiteral("execute_native")},
                        {QStringLiteral("session_id"), sessionId},
                        {QStringLiteral("request_id"), requestId},
                        {QStringLiteral("operation"), operation},
                        {QStringLiteral("arguments"), arguments}};
    if (timeoutSeconds > 0) message.insert(QStringLiteral("timeout_seconds"), timeoutSeconds);
    sendProtocolMessage(message);
}
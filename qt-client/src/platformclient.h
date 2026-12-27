#pragma once

#include <QAbstractSocket>
#include <QObject>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStringList>
#include <QTimer>

class QTcpSocket;

// PlatformClient 使用 Yiuk 平台的带帧 JSON 协议进行通信
//
// 同一对象既可作为本地设备（register_device、批准或拒绝会话、执行命令），也可作为操作端（request_session）
// 两种角色共用一个经过认证的连接，因为平台会将会话绑定到创建该会话的连接
class PlatformClient final : public QObject {
    Q_OBJECT
public:
    struct Config {
        QString address;            // 主机地址和端口
        QString playerPassword;     // 平台玩家密码
        QString deviceId;           // 本地设备 ID（仅数字）
        QString deviceName;         // 显示名称
        QString temporaryPassword;  // 32 位临时密码
        int passwordVersion = 1;
            int ttlSeconds = 24 * 60 * 60;
        bool tls = true;
        bool allowInsecure = false; // 仅用于开发：跳过证书验证
        QString caFile;
        // 服务器证书的 SHA-256 指纹，以十六进制编码
        // 设置后，客户端只接受该证书，而不依赖公共 CA
        // 这样使用自签名证书时无需关闭对任意证书的验证
        QString pinnedFingerprint;
        // 客户端自报的原生能力（如 "screen.capture"）与版本号。
        // 平台据此决定能不能下发 execute_native；旧的 MCP/平台不认识这些字段也不会受影响。
        QStringList capabilities;
        QString clientVersion;
        // 大多数 TUN 适配器只提供 IPv4 路由
        // 同时避免服务器使用 IP 地址配置时，IPv6 路由绕过 VPN
        bool forceIPv4 = true;
        // 某些 Windows Schannel 版本与特定 Go 服务端配置进行 TLS 1.3 握手时会失败，但 TLS 1.2 可以成功
        // 设置此选项后，连接将固定使用 TLS 1.2
        bool forceTls12 = false;
        bool enabled = true;
        // 链路与重连时间常量：默认值与线上行为一致，测试用毫秒级值覆盖。
        int heartbeatIntervalMs = 15000;
        int linkStaleMs = 45000;
        int connectTimeoutMs = 12000;
        int reconnectBaseDelayMs = 1000;
        int reconnectMaxDelayMs = 30000;
    };

    explicit PlatformClient(QObject *parent = nullptr);

    // 平台默认设置：设置页只需填服务器地址，玩家密码内置（用户不再需要填写）。
    static QString defaultAddress();
    static QString defaultPlayerPassword();
    // 把用户填的「网站」归一化成 host:port：去掉 ws:// wss:// http:// https:// 与路径，
    // 没写端口时补默认端口 29564。
    static QString normalizeAddress(const QString &raw);

    void setConfig(const Config &config);
    Config config() const { return config_; }

    void connectToPlatform();
    void disconnectFromPlatform();
    bool isConnected() const;
    bool isRegistered() const { return registered_; }
    QString connectionId() const { return connectionId_; }
    QString state() const { return state_; }
    // 链路是否仍被认为存活：最近 linkStaleMs 内收到过平台帧。
    bool linkAlive() const;
    // 待写出的字节数：截图推流据此做背压，避免慢网络下无限排队。
    qint64 pendingWriteBytes() const;
    // 平台在 authenticated / device_registered 中声明的能力（如 screen.push）。
    bool serverSupports(const QString &capability) const { return serverCapabilities_.contains(capability); }
    QStringList serverCapabilities() const { return serverCapabilities_.values(); }
    int reconnectAttempts() const { return reconnectAttempts_; }
    // 当前排程的重连延迟（秒）；无排程返回 0。
    int reconnectDelaySeconds() const;

    // 设备端操作
    void sendUserReply(const QJsonObject &reply);
    void approveSession(const QString &sessionId);
    void rejectSession(const QString &sessionId);
    void sendCommandOutput(const QString &sessionId, const QString &requestId, const QString &stream,
                           const QString &data, quint64 sequence);
    void sendCommandResult(const QString &sessionId, const QString &requestId, const QString &status,
                           const QJsonValue &exitCode, bool resultKnown, bool truncated);
    void sendFileDownloadChunk(const QString &sessionId, const QString &requestId, quint64 sequence,
                       const QByteArray &data, bool eof);
    void sendFileDownloadResult(const QString &sessionId, const QString &requestId, const QString &status,
                                const QString &fileName, qint64 fileSize, const QString &sha256,
                                bool resultKnown);
    void sendFileUploadResult(const QString &sessionId, const QString &requestId, const QString &status,
                              const QString &remotePath, const QString &fileName, qint64 fileSize,
                              const QString &sha256, bool resultKnown);
    void updateTemporaryPassword(const QString &password, int version, int ttlSeconds);
    void requestSessionClose(const QString &sessionId);
    void requestCommandCancel(const QString &sessionId, const QString &requestId);

    // 设备端主动推流截图（分块，不落盘）。
    void sendScreenFrameBegin(const QString &sessionId, const QString &frameId, quint64 sequence,
                              const QString &format, int width, int height,
                              int screenLeft, int screenTop, int screenWidth, int screenHeight,
                              qint64 sizeBytes, const QString &sha256, qint64 capturedAt);
    void sendScreenFrameChunk(const QString &sessionId, const QString &frameId, quint64 sequence,
                              const QString &base64Data, bool eof);
    void sendScreenFrameUnchanged(const QString &sessionId, const QString &frameId, quint64 sequence,
                                  qint64 capturedAt);

    // 操作端操作
    void listDevices(const QString &correlationId);
    void requestSession(const QString &deviceId, const QString &purpose,
                        const QStringList &permissions, const QString &temporaryPassword);
    void submitCommand(const QString &sessionId, const QString &requestId, const QString &command,
                        const QString &workingDirectory, int timeoutSeconds);
    // 操作端提交原生操作（execute_native）。设备端只会在命令行工具里用到，
    // MCP 侧走 Go 的 platformclient；这里保留是为了让互操作测试能覆盖整条线。
    void submitNative(const QString &sessionId, const QString &requestId, const QString &operation,
                      const QJsonObject &arguments, int timeoutSeconds);

signals:
    void stateChanged(const QString &state);
    void registered(const QJsonObject &device);
    void deviceCodeAssigned(const QString &deviceId);
    void deviceListReceived(const QJsonArray &devices, const QString &correlationId);
    void requestFailed(const QString &correlationId, const QString &code, const QString &message);
    void sessionRequested(const QJsonObject &session);
    void sessionUpdated(const QJsonObject &session);
    void sessionCreated(const QJsonObject &session);
    void userQuestionRequested(const QJsonObject &request);
    void userQuestionCanceled(const QJsonObject &request);
    void commandRequested(const QString &sessionId, const QString &requestId, const QString &command,
                          const QString &workingDirectory, int timeoutSeconds);
    // 原生操作：operation 必须在客户端注册过，arguments 是结构化 JSON。
    void nativeRequested(const QString &sessionId, const QString &requestId, const QString &operation,
                         const QJsonObject &arguments, int timeoutSeconds);
    void commandOutputReceived(const QString &sessionId, const QString &requestId, const QString &stream,
                       const QString &data, quint64 sequence, bool truncated);
    void commandResultReceived(const QString &sessionId, const QString &requestId, const QString &status,
                       const QJsonValue &exitCode, bool resultKnown, bool truncated);
    void fileDownloadRequested(const QString &sessionId, const QString &requestId, const QString &remotePath);
    void fileDownloadCanceled(const QString &sessionId, const QString &requestId);
    void fileUploadRequested(const QString &sessionId, const QString &requestId, const QString &remotePath,
                             const QString &fileName, qint64 fileSize, const QString &sha256, bool overwrite);
    void fileUploadChunkReceived(const QString &sessionId, const QString &requestId, quint64 sequence,
                                 const QString &data, bool eof);
    void fileUploadCanceled(const QString &sessionId, const QString &requestId);
    void cancelRequested(const QString &sessionId, const QString &requestId);
    // code/message 来自平台的 close_session 帧（例如 SESSION_EXPIRED）。
    // 普通关闭时 code 为空，设备端按 closed 处理；过期用 code 区分出来。
    void closeRequested(const QString &sessionId, const QString &code, const QString &message);
    void temporaryPasswordUpdated(const QString &password, int version, qint64 expiresAt);
    void credentialsRenewed(const QString &password, int version);
    // 平台提示需要新画面（Agent 正在等待取图），设备应立即抓取并短暂保持高频率。
    void screenPushHint(const QString &sessionId, qint64 horizonMs, const QString &reason);
    // 平台拒绝了某一帧（限流/过大/校验失败），设备据此降速降质量。
    void screenFrameRejected(const QString &sessionId, const QString &frameId,
                             const QString &code, const QString &message);
    void platformError(const QString &code, const QString &message);
    void connectionError(const QString &message);
    // 心跳看门狗判定超过 linkStaleMs 无入站帧时发射一次，链路已失效并转入重连。
    void linkLost(const QString &reason);
    // 一次失败建连后排程重试：delaySeconds 为退避延迟，attempt 为第几次尝试（从 1 起）。
    void reconnectScheduled(int delaySeconds, int attempt);
    // 服务器证书无法验证时发出
    // 用户必须明确确认信任该指纹后，客户端才会连接
    void certificateUntrusted(const QString &fingerprint, const QString &subject,
                              const QString &details, bool changed);

private slots:
    void onSocketConnected();
    void onTlsEncrypted();
    void onSocketReadyRead();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);
    void sendDeviceHeartbeat();
    void reconnectIfNeeded();
    void checkLinkAlive();
    void onConnectTimeout();

private:
    void closeSocket();
    void sendProtocolMessage(const QJsonObject &message);
    void dispatchPlatformMessage(const QJsonObject &message);
    void setState(const QString &state);
    void scheduleReconnect();
    void handleSocketFailure();
    void touchLinkAlive();
    void retryWithoutProxy();
    void beginWebSocketHandshake();
    // 仅发送平台认证请求；设备注册和远程会话申请由后续消息驱动。
    void sendPlatformAuthentication();
    void sendWebSocketControlFrame(quint8 opcode, const QByteArray &payload);
    void rejectCertificate(const QString &fingerprint, const QString &subject, const QString &details, bool changed);

    QTcpSocket *socket_ = nullptr;
    QTimer heartbeatTimer_;
    QTimer reconnectTimer_;
    QTimer linkWatchdogTimer_;
    QTimer connectTimeoutTimer_;
    qint64 lastInboundFrameMs_ = 0;
    int scheduledReconnectDelayMs_ = 0;
    Config config_;
    QByteArray receiveBuffer_;
    QByteArray websocketHandshakeKey_;
    bool websocketHandshakeComplete_ = false;
    QString connectionId_;
    QString state_ = QStringLiteral("disconnected");
    // 主动断开、证书拒绝或不可重试的认证错误会禁止自动重连。
    bool reconnectSuppressed_ = false;
    bool authenticated_ = false;
    bool registered_ = false;
    bool rotatePasswordOnFirstRegistration_ = true;
    QString pendingTemporaryPassword_;
    bool proxyFallbackAttempted_ = false;
    bool forceDirectConnection_ = false;
    bool usingProxy_ = false;
    // 当前连接已报告 TLS 验证失败时设置，避免对端中止连接后用笼统的“远程主机已关闭”替代真实原因
    // 对端证书无法通过平台 CA 存储验证时设置
    // 在握手完成后作出判断，确保 Schannel 和 OpenSSL 后端的结果一致
    bool certificateErrorsSeen_ = false;
    bool tlsErrorReported_ = false;
    int reconnectAttempts_ = 0;
    QSet<QString> serverCapabilities_;
};
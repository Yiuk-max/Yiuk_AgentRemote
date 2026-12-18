// 平台链路存活与重连状态机的离线测试：只驱动 PlatformClient，用进程内假平台断言
// "平台静默要能发现自己掉线"、"建连失败要持续重试"、"断开必须可观测且不再自动重连"。
//
// 假平台自己解析 HTTP 升级 + WebSocket 帧（QTcpServer 不做 WS 升级），不依赖外网、
// 不依赖 Go 平台、不碰真实桌面；时间常量全部用毫秒级 Config 缩短，整套断言 < 15s。
//
// 成功退出码 0；任一断言失败打印 FAIL 并退出码 1。
#include "platformclient.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <cstdio>
#include <functional>

namespace {

constexpr char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

int gFailures = 0;
QElapsedTimer gClock;

void note(const QString &text) {
    std::printf("[%6lldms] %s\n", static_cast<long long>(gClock.elapsed()), qPrintable(text));
}

void check(bool condition, const QString &what) {
    if (condition) {
        note(QStringLiteral("PASS  %1").arg(what));
        return;
    }
    ++gFailures;
    note(QStringLiteral("FAIL  %1").arg(what));
}

// 假平台：Healthy 正常回包；Silent 注册后停止回任何帧但保持 TCP；
// CloseAfterRegister 注册成功后立刻 RST。
class FakePlatform final : public QObject {
public:
    enum class Mode { Healthy, Silent, CloseAfterRegister };

    explicit FakePlatform(QObject *parent = nullptr) : QObject(parent) {
        server_.setParent(this);
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = server_.nextPendingConnection()) {
                sockets_.append(socket);
                ++connections_;
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadable(socket); });
                connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
                    sockets_.removeAll(socket);
                    socket->deleteLater();
                });
            }
        });
    }

    bool listen(quint16 port) { return server_.listen(QHostAddress::LocalHost, port); }
    quint16 port() const { return server_.serverPort(); }
    void stop() { server_.close(); }
    void setMode(Mode mode) { mode_ = mode; }
    void goSilent() { silent_ = true; }

    int connections() const { return connections_; }
    int registers() const { return registers_; }
    int heartbeats() const { return heartbeats_; }

private:
    static QByteArray unmask(const QByteArray &frame, int offset, int length, const QByteArray &mask) {
        QByteArray payload = frame.mid(offset, length);
        for (int i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(payload[i] ^ mask.at(i % 4));
        return payload;
    }

    void sendText(QTcpSocket *socket, const QJsonObject &object) {
        const QByteArray payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
        QByteArray frame;
        frame.append(static_cast<char>(0x82));
        if (payload.size() < 126) {
            frame.append(static_cast<char>(payload.size()));
        } else {
            frame.append(static_cast<char>(126));
            frame.append(static_cast<char>((payload.size() >> 8) & 0xff));
            frame.append(static_cast<char>(payload.size() & 0xff));
        }
        frame += payload;
        socket->write(frame);
        socket->flush();
    }

    void onReadable(QTcpSocket *socket) {
        buffer_[socket] += socket->readAll();
        QByteArray &buffer = buffer_[socket];
        if (!upgraded_.contains(socket)) {
            const int headersEnd = buffer.indexOf("\r\n\r\n");
            if (headersEnd < 0) return;
            const QByteArray request = buffer.left(headersEnd);
            buffer.remove(0, headersEnd + 4);
            QByteArray key;
            for (const QByteArray &line : request.split('\n')) {
                const QByteArray trimmed = line.trimmed();
                if (trimmed.toLower().startsWith("sec-websocket-key:"))
                    key = trimmed.mid(static_cast<int>(qstrlen("sec-websocket-key:"))).trimmed();
            }
            const QByteArray accept =
                QCryptographicHash::hash(key + kGuid, QCryptographicHash::Sha1).toBase64();
            socket->write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                          "Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n");
            socket->flush();
            upgraded_.insert(socket);
        }
        while (buffer.size() >= 2) {
            const auto *raw = reinterpret_cast<const unsigned char *>(buffer.constData());
            const quint8 opcode = raw[0] & 0x0f;
            quint64 length = raw[1] & 0x7f;
            int header = 2;
            if (length == 126) {
                if (buffer.size() < 4) return;
                length = static_cast<quint64>((raw[2] << 8) | raw[3]);
                header = 4;
            } else if (length == 127) {
                if (buffer.size() < 10) return;
                length = 0;
                for (int i = 2; i < 10; ++i) length = (length << 8) | raw[i];
                header = 10;
            }
            const bool masked = (raw[1] & 0x80) != 0;
            const int maskOffset = header;
            if (masked) header += 4;
            if (buffer.size() < header + static_cast<int>(length)) return;
            QByteArray payload = buffer.mid(header, static_cast<int>(length));
            if (masked) payload = unmask(buffer, header, static_cast<int>(length), buffer.mid(maskOffset, 4));
            buffer.remove(0, header + static_cast<int>(length));
            if (opcode == 0x8) {
                socket->abort();
                return;
            }
            if (opcode != 0x2) continue;
            handleMessage(socket, payload);
        }
    }

    void handleMessage(QTcpSocket *socket, const QByteArray &payload) {
        const QJsonObject message = QJsonDocument::fromJson(payload).object();
        const QString type = message.value(QStringLiteral("type")).toString();
        if (silent_) return;
        if (type == QLatin1String("authenticate_player")) {
            ++authorizes_;
            sendText(socket, QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("type"), QStringLiteral("authenticated")},
                                         {QStringLiteral("connection_id"), QStringLiteral("conn-fake")}});
            return;
        }
        if (type == QLatin1String("register_device")) {
            ++registers_;
            sendText(socket, QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("type"), QStringLiteral("device_registered")},
                                         {QStringLiteral("device_id"), QStringLiteral("123456789")},
                                         {QStringLiteral("temporary_password"),
                                          QStringLiteral("0123456789abcdef0123456789abcdef")},
                                         {QStringLiteral("password_version"), 2}});
            if (mode_ == Mode::CloseAfterRegister) {
                QTimer::singleShot(50, socket, [socket] { socket->abort(); });
            }
            return;
        }
        if (type == QLatin1String("device_heartbeat")) {
            ++heartbeats_;
            sendText(socket, QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("type"), QStringLiteral("heartbeat_ack")},
                                         {QStringLiteral("device_id"), QStringLiteral("123456789")},
                                         {QStringLiteral("active_sessions"), 0}});
            return;
        }
        if (type == QLatin1String("ping")) {
            sendText(socket, QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("type"), QStringLiteral("pong")}});
            return;
        }
    }

    QTcpServer server_;
    QList<QTcpSocket *> sockets_;
    QHash<QTcpSocket *, QByteArray> buffer_;
    QSet<QTcpSocket *> upgraded_;
    Mode mode_ = Mode::Healthy;
    bool silent_ = false;
    int connections_ = 0;
    int authorizes_ = 0;
    int registers_ = 0;
    int heartbeats_ = 0;
};

// 记录 PlatformClient 发出的信号序列，供断言使用。
struct Recorder {
    QStringList states;
    int linkLost = 0;
    int scheduled = 0;
    QStringList errors;
};

PlatformClient::Config fastConfig(const QString &address) {
    PlatformClient::Config config;
    config.address = address;
    config.playerPassword = QStringLiteral("player-password-1234567890");
    config.deviceId = QStringLiteral("123456789");
    config.deviceName = QStringLiteral("acceptance");
    config.temporaryPassword = QStringLiteral("0123456789abcdef0123456789abcdef");
    config.passwordVersion = 1;
    config.tls = false;
    config.heartbeatIntervalMs = 200;
    config.linkStaleMs = 600;
    config.connectTimeoutMs = 1500;
    config.reconnectBaseDelayMs = 200;
    config.reconnectMaxDelayMs = 800;
    return config;
}

void attachRecorder(PlatformClient &client, Recorder &recorder) {
    QObject::connect(&client, &PlatformClient::stateChanged, [&recorder](const QString &state) {
        recorder.states.append(state);
    });
    QObject::connect(&client, &PlatformClient::linkLost, [&recorder](const QString &reason) {
        ++recorder.linkLost;
        recorder.errors.append(QStringLiteral("linkLost: ") + reason);
    });
    QObject::connect(&client, &PlatformClient::reconnectScheduled, [&recorder](int, int) {
        ++recorder.scheduled;
    });
}

int countState(const Recorder &recorder, const QString &state) {
    return static_cast<int>(recorder.states.count(state));
}

bool waitFor(const std::function<bool()> &condition, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs) {
        QEventLoop loop;
        QTimer::singleShot(20, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return condition();
}

quint16 freePort() {
    QTcpServer probe;
    probe.listen(QHostAddress::LocalHost, 0);
    const quint16 port = probe.serverPort();
    probe.close();
    return port;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    gClock.start();

    // ---- S0 默认设置与地址归一化 ----
    check(PlatformClient::defaultAddress() == QStringLiteral("103.185.248.64:29564"),
          QStringLiteral("默认服务器地址是 103.185.248.64:29564"));
    check(PlatformClient::normalizeAddress(QStringLiteral(" https://103.185.248.64:29564/ ")) ==
              QStringLiteral("103.185.248.64:29564"),
          QStringLiteral("填网站 URL 会归一化为 host:port"));
    check(PlatformClient::normalizeAddress(QStringLiteral("wss://example.com:29564/path")) ==
              QStringLiteral("example.com:29564"),
          QStringLiteral("wss:// 与路径会被去掉"));
    check(PlatformClient::normalizeAddress(QStringLiteral("example.com")) == QStringLiteral("example.com:29564"),
          QStringLiteral("没写端口时补默认端口 29564"));

    // ---- S1 正常连接 ----
    {
        FakePlatform platform;
        check(platform.listen(0), QStringLiteral("S1 假平台监听"));
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(platform.port())));
        client.connectToPlatform();
        check(waitFor([&] { return client.state() == QLatin1String("connected"); }, 4000),
              QStringLiteral("S1 正常握手后进入 connected"));
        check(client.linkAlive(), QStringLiteral("S1 linkAlive() 为真"));
        check(client.isConnected(), QStringLiteral("S1 isConnected() 为真"));
        check(waitFor([&] { return platform.heartbeats() >= 1; }, 2000),
              QStringLiteral("S1 心跳已发出（平台收到 device_heartbeat）"));
        client.disconnectFromPlatform();
    }

    // ---- S2 平台静默：必须自己发现掉线（D1 回归） ----
    {
        FakePlatform platform;
        check(platform.listen(0), QStringLiteral("S2 假平台监听"));
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(platform.port())));
        client.connectToPlatform();
        check(waitFor([&] { return client.state() == QLatin1String("connected"); }, 4000),
              QStringLiteral("S2 先正常连上"));
        const int statesBefore = recorder.states.size();
        platform.goSilent();
        const bool noticed = waitFor([&] { return client.state() != QLatin1String("connected"); }, 3000);
        check(noticed, QStringLiteral("S2 平台静默后 3s 内不再自称 connected（D1）"));
        check(!client.isConnected(), QStringLiteral("S2 isConnected() 变为 false"));
        check(!client.linkAlive(), QStringLiteral("S2 linkAlive() 变为 false"));
        check(recorder.linkLost >= 1, QStringLiteral("S2 发出 linkLost"));
        check(recorder.states.size() > statesBefore, QStringLiteral("S2 状态变化有通知 UI"));
        check(waitFor([&] { return recorder.scheduled >= 1 || client.reconnectDelaySeconds() > 0; }, 2000),
              QStringLiteral("S2 掉线后排程重连"));
        client.disconnectFromPlatform();
    }

    // ---- S3 建连失败后持续重试，并在平台恢复后自动连上（D2 回归） ----
    {
        const quint16 port = freePort();
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(port)));
        client.connectToPlatform();
        // 端口上没有人监听：必须看到反复尝试，而不是一次之后就躺平。
        waitFor([&] { return countState(recorder, QStringLiteral("connecting")) >= 3; }, 4000);
        check(countState(recorder, QStringLiteral("connecting")) >= 3,
              QStringLiteral("S3 失败后至少重试 3 次（D2）"));
        check(countState(recorder, QStringLiteral("disconnected")) >= 1,
              QStringLiteral("S3 失败后不会长期停在 connecting"));
        FakePlatform platform;
        check(platform.listen(port), QStringLiteral("S3 平台随后上线"));
        check(waitFor([&] { return client.state() == QLatin1String("connected"); }, 5000),
              QStringLiteral("S3 平台恢复后自动重新 connected"));
        check(client.reconnectAttempts() == 0, QStringLiteral("S3 连上后重试计数归零"));
        client.disconnectFromPlatform();
    }

    // ---- S4 平台 RST 后自动重连 ----
    {
        FakePlatform platform;
        check(platform.listen(0), QStringLiteral("S4 假平台监听"));
        platform.setMode(FakePlatform::Mode::CloseAfterRegister);
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(platform.port())));
        client.connectToPlatform();
        check(waitFor([&] { return platform.connections() >= 2; }, 6000),
              QStringLiteral("S4 被 RST 后重新建连"));
        check(waitFor([&] { return client.state() == QLatin1String("connected"); }, 4000),
              QStringLiteral("S4 重连后回到 connected"));
        client.disconnectFromPlatform();
    }

    // ---- S5 断开语义：立即生效、可重复、之后不再自动重连 ----
    {
        FakePlatform platform;
        check(platform.listen(0), QStringLiteral("S5 假平台监听"));
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(platform.port())));
        client.connectToPlatform();
        check(waitFor([&] { return client.state() == QLatin1String("connected"); }, 4000),
              QStringLiteral("S5 先正常连上"));
        const int before = countState(recorder, QStringLiteral("disconnected"));
        client.disconnectFromPlatform();
        check(client.state() == QLatin1String("disconnected"), QStringLiteral("S5 connected -> 立即 disconnected"));
        check(countState(recorder, QStringLiteral("disconnected")) > before,
              QStringLiteral("S5 断开有 stateChanged"));
        const int afterFirst = countState(recorder, QStringLiteral("disconnected"));
        client.disconnectFromPlatform();
        check(countState(recorder, QStringLiteral("disconnected")) > afterFirst,
              QStringLiteral("S5 重复断开仍再发一次 stateChanged（UI 必刷新）"));
        const int connectingBefore = countState(recorder, QStringLiteral("connecting"));
        waitFor([] { return false; }, 1200);
        check(countState(recorder, QStringLiteral("connecting")) == connectingBefore,
              QStringLiteral("S5 主动断开后不再自动重连"));
    }

    // ---- S6 connecting 状态下断开也立即生效 ----
    {
        const quint16 port = freePort();
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(port)));
        client.connectToPlatform();
        check(waitFor([&] { return client.state() == QLatin1String("connecting"); }, 1000),
              QStringLiteral("S6 进入 connecting"));
        client.disconnectFromPlatform();
        check(client.state() == QLatin1String("disconnected"),
              QStringLiteral("S6 connecting 状态下断开立即生效"));
        const int connectingBefore = countState(recorder, QStringLiteral("connecting"));
        waitFor([] { return false; }, 1200);
        check(countState(recorder, QStringLiteral("connecting")) == connectingBefore,
              QStringLiteral("S6 断开后重连被抑制"));
    }

    // ---- S7 残留 socket 下 connectToPlatform 不得静默 return ----
    {
        const quint16 port = freePort();
        PlatformClient client;
        Recorder recorder;
        attachRecorder(client, recorder);
        client.setConfig(fastConfig(QStringLiteral("127.0.0.1:%1").arg(port)));
        client.connectToPlatform();
        waitFor([&] { return countState(recorder, QStringLiteral("connecting")) >= 1; }, 1000);
        FakePlatform platform;
        check(platform.listen(port), QStringLiteral("S7 平台上线"));
        client.connectToPlatform();  // 可能落在 failed socket 的窗口里
        check(waitFor([&] { return client.state() == QLatin1String("connected"); }, 5000),
              QStringLiteral("S7 显式 connectToPlatform() 不会因残留 socket 静默失败"));
        client.disconnectFromPlatform();
    }

    std::printf("\n%s (%d failures)\n", gFailures == 0 ? "ALL PASS" : "FAILURES", gFailures);
    return gFailures == 0 ? 0 : 1;
}

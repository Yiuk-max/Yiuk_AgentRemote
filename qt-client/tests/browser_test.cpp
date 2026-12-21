#include "browser/browserclient.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <atomic>
#include <cstdio>

using yiuk::browser::BrowserClient;

namespace {

const QByteArray kGuid("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");

class FakeCdpServer final : public QObject {
public:
    bool listen() {
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = server_.nextPendingConnection()) {
                socket->setParent(this);
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadable(socket); });
                connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
                    buffers_.remove(socket);
                    upgraded_.remove(socket);
                });
            }
        });
        return server_.listen(QHostAddress::LocalHost, 0);
    }

    quint16 port() const { return server_.serverPort(); }

private:
    static QByteArray unmask(const QByteArray &frame, int offset, int length,
                             const QByteArray &mask) {
        QByteArray payload = frame.mid(offset, length);
        for (int i = 0; i < payload.size(); ++i)
            payload[i] = static_cast<char>(payload[i] ^ mask.at(i % 4));
        return payload;
    }

    void sendHttp(QTcpSocket *socket, const QByteArray &body) {
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                      "Content-Length: " + QByteArray::number(body.size()) +
                      "\r\nConnection: close\r\n\r\n" + body);
        socket->flush();
        QTimer::singleShot(0, socket, [socket] { socket->disconnectFromHost(); });
    }

    void sendText(QTcpSocket *socket, const QJsonObject &object) {
        const QByteArray payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
        QByteArray frame;
        frame.append(static_cast<char>(0x81));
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
        buffers_[socket] += socket->readAll();
        QByteArray &buffer = buffers_[socket];
        if (!upgraded_.contains(socket)) {
            const int end = buffer.indexOf("\r\n\r\n");
            if (end < 0) return;
            const QByteArray request = buffer.left(end);
            buffer.remove(0, end + 4);
            const QByteArray first = request.split('\n').first();
            if (first.startsWith("GET /json/version")) {
                sendHttp(socket, QByteArray("{\"Browser\":\"Fake Browser\",\"Protocol-Version\":\"1.3\"}"));
                return;
            }
            if (first.startsWith("GET /json/list")) {
                const QByteArray body =
                    "{\"id\":\"page-1\",\"type\":\"page\",\"title\":\"Demo\",\"url\":\"https://example.com\","
                    "\"webSocketDebuggerUrl\":\"ws://127.0.0.1:" +
                    QByteArray::number(port()) + "/devtools/page/page-1\"}";
                sendHttp(socket, "[" + body + "]");
                return;
            }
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
                length = (quint64(raw[2]) << 8) | raw[3];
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
            if (masked)
                payload = unmask(buffer, header, static_cast<int>(length), buffer.mid(maskOffset, 4));
            buffer.remove(0, header + static_cast<int>(length));
            if (opcode == 0x8) {
                socket->abort();
                return;
            }
            if (opcode == 0x1) handleMessage(socket, payload);
        }
    }

    void handleMessage(QTcpSocket *socket, const QByteArray &payload) {
        const auto request = QJsonDocument::fromJson(payload).object();
        const int id = request.value("id").toInt();
        const QString method = request.value("method").toString();
        QJsonObject result;
        if (method == "Accessibility.getFullAXTree") {
            result.insert("nodes", QJsonArray{
                QJsonObject{
                    {"nodeId", "1"}, {"backendDOMNodeId", 7}, {"ignored", false},
                    {"role", QJsonObject{{"value", "button"}}},
                    {"name", QJsonObject{{"value", "Save"}}},
                    {"description", QJsonObject{{"value", "Save the form"}}},
                    {"value", QJsonObject{{"value", ""}}},
                    {"childIds", QJsonArray{}},
                    {"properties", QJsonArray{}},
                },
                QJsonObject{
                    {"nodeId", "2"}, {"backendDOMNodeId", 8}, {"ignored", false},
                    {"role", QJsonObject{{"value", "textbox"}}},
                    {"name", QJsonObject{{"value", "Query"}}},
                    {"description", QJsonObject{{"value", "Search query"}}},
                    {"value", QJsonObject{{"value", ""}}},
                    {"childIds", QJsonArray{}},
                    {"properties", QJsonArray{}},
                },
            });
        } else if (method == "DOM.resolveNode") {
            result.insert("object", QJsonObject{{"objectId", "object-8"}});
        } else if (method == "Runtime.callFunctionOn") {
            const auto arguments = request.value("params").toObject().value("arguments").toArray();
            const QString value = arguments.isEmpty() ? QString() :
                                  arguments.first().toObject().value("value").toString();
            result.insert("result", QJsonObject{{"value", value.isEmpty() ? true : QJsonValue(value)}});
        } else if (method == "Page.navigate") {
            result.insert("frameId", "frame-1");
        } else {
            result.insert("ok", true);
        }
        sendText(socket, QJsonObject{{"id", id}, {"result", result}});
    }

    QTcpServer server_;
    QHash<QTcpSocket *, QByteArray> buffers_;
    QSet<QTcpSocket *> upgraded_;
};

bool check(bool condition, const char *what) {
    if (!condition) std::fprintf(stderr, "FAIL %s\n", what);
    return condition;
}

int test() {
    FakeCdpServer server;
    if (!check(server.listen(), "fake CDP server listen")) return 1;
    const QString endpoint = QStringLiteral("http://127.0.0.1:%1").arg(server.port());
    BrowserClient browser;
    std::atomic_bool cancelled{false};
    QString code, message;
    QJsonObject data;

    if (!check(browser.open("s", {{"endpoint", endpoint}}, &cancelled, &data, &code, &message),
               "browser open")) {
        std::fprintf(stderr, "%s %s\n", qPrintable(code), qPrintable(message));
        return 1;
    }
    if (!check(data.value("endpoint").toString() == endpoint, "browser open endpoint")) return 1;
    data = {};
    code.clear();
    message.clear();
    if (!check(!browser.open("remote", {{"endpoint", "http://example.com:9222"}},
                             &cancelled, &data, &code, &message) &&
               code == "INVALID_ARGUMENT",
               "browser endpoint loopback-only")) return 1;

    data = {};
    if (!check(browser.targets("s", {{"type", "page"}}, &cancelled, &data, &code, &message),
               "browser targets")) return 1;
    if (!check(data.value("count").toInt() == 1, "browser target count")) return 1;

    data = {};
    if (!check(browser.snapshot("s", {{"name", "Query"}, {"match", "exact"}}, &cancelled,
                                &data, &code, &message), "browser snapshot")) {
        std::fprintf(stderr, "%s %s\n", qPrintable(code), qPrintable(message));
        return 1;
    }
    if (!check(data.value("count").toInt() == 1, "browser snapshot count")) return 1;
    const QString snapshotId = data.value("snapshot_id").toString();
    const auto elements = data.value("elements").toArray();
    if (!check(elements.size() == 1 && elements.first().toObject().value("element") == "#1",
               "browser snapshot element")) return 1;
    const auto row = elements.first().toObject();
    if (!check(row.value("parent").toString() == "#0" &&
               row.value("path").toArray().size() == 2,
               "browser snapshot hierarchy")) return 1;
    if (!check(data.value("tree").toArray().size() == 1 &&
               data.value("hierarchy_complete").toBool(),
               "browser snapshot tree")) return 1;

    data = {};
    if (!check(browser.act("s", {{"snapshot_id", snapshotId}, {"element", "#1"},
                                 {"action", "set_value"}, {"value", "new query"}},
                           &cancelled, &data, &code, &message), "browser act")) {
        std::fprintf(stderr, "%s %s\n", qPrintable(code), qPrintable(message));
        return 1;
    }
    if (!check(data.value("delivered").toBool() && data.value("verified").toBool(),
               "browser act verified")) return 1;
    data = {};
    code.clear();
    message.clear();
    if (!check(!browser.act("s", {{"snapshot_id", snapshotId}, {"element", "#1"},
                                 {"action", "click"}},
                            &cancelled, &data, &code, &message) &&
               code == "STALE_ELEMENT",
               "browser snapshot single-use")) return 1;
    std::puts("Browser CDP OK");
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    return test();
}

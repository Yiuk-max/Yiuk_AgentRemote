#include "cdpclient.h"

#include <QAbstractSocket>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace yiuk::browser::detail {

QString normalizeEndpoint(const QString &raw) {
    QString value = raw.trimmed();
    if (value.isEmpty()) return {};
    if (value.startsWith(QStringLiteral("ws://"), Qt::CaseInsensitive))
        value.replace(0, 5, QStringLiteral("http://"));
    else if (value.startsWith(QStringLiteral("wss://"), Qt::CaseInsensitive))
        value.replace(0, 6, QStringLiteral("https://"));
    else if (!value.contains(QStringLiteral("://")))
        value.prepend(QStringLiteral("http://"));
    QUrl url(value);
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") ||
        url.host().isEmpty() || url.port(0) <= 0)
        return {};
    const QString host = url.host().toLower();
    if (host != "localhost" && host != "127.0.0.1" && host != "::1")
        return {};
    url.setPath(QString());
    url.setQuery(QString());
    url.setFragment(QString());
    return url.toString(QUrl::RemovePassword | QUrl::FullyEncoded);
}

QString endpointUrl(const QString &endpoint, const QString &path) {
    QString base = normalizeEndpoint(endpoint);
    if (base.isEmpty()) return {};
    return base + path;
}

bool fetchJson(const QString &url, QJsonValue *value, QString *code, QString *message,
               const std::atomic_bool *cancelled) {
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
    QNetworkAccessManager manager;
    QNetworkReply *reply = manager.get(QNetworkRequest(QUrl(url)));
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool abortedByCancel = false;
    QTimer cancelPoll;
    if (cancelled) {
        cancelPoll.setInterval(50);
        QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&]() {
            if (cancelledNow(cancelled)) {
                abortedByCancel = true;
                reply->abort();
                loop.quit();
            }
        });
        cancelPoll.start();
    }
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(kTimeoutMs);
    loop.exec();
    cancelPoll.stop();
    if (abortedByCancel || cancelledNow(cancelled)) {
        reply->abort();
        reply->deleteLater();
        return fail(code, message, "CANCELLED", "浏览器操作已取消");
    }
    if (!timer.isActive()) {
        reply->abort();
        reply->deleteLater();
        return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器 CDP HTTP 端点超时");
    }

    timer.stop();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
        const QString detail = reply->errorString();
        reply->deleteLater();
        return fail(code, message, "BROWSER_CONNECT_FAILED",
                    QStringLiteral("无法读取浏览器 CDP 端点：%1").arg(detail));
    }
    QJsonParseError parse{};
    const auto document = QJsonDocument::fromJson(reply->readAll(), &parse);
    reply->deleteLater();
    if (parse.error != QJsonParseError::NoError || document.isNull()) {
        return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器 CDP 端点返回了无效 JSON");
    }
    if (value) *value = document.isArray() ? QJsonValue(document.array()) : QJsonValue(document.object());
    return true;
}

bool localWebSocket(const QString &raw) {
    QUrl url(raw);
    if (!url.isValid() || (url.scheme() != "ws" && url.scheme() != "wss") ||
        url.port(0) <= 0)
        return false;
    const QString host = url.host().toLower();
    return host == "localhost" || host == "127.0.0.1" || host == "::1";
}

CdpClient::CdpClient(const QString &wsUrl, int timeoutMs, const std::atomic_bool *cancelled)
    : url_(wsUrl), timeoutMs_(qMax(1, timeoutMs)), cancelled_(cancelled) {}

bool CdpClient::connect(QString *code, QString *message) {
    if (cancelledNow(cancelled_)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
    QEventLoop loop;
    bool connected = false;
    bool abortedByCancel = false;
    QString error;
    QObject::connect(&socket_, &QWebSocket::connected, &loop, [&]() {
        connected = true;
        loop.quit();
    });
    QObject::connect(&socket_, &QWebSocket::errorOccurred, &loop, [&](QAbstractSocket::SocketError) {
        error = socket_.errorString();
        loop.quit();
    });
    QObject::connect(&socket_, &QWebSocket::disconnected, &loop, [&]() {
        if (!connected && error.isEmpty()) error = QStringLiteral("连接在握手完成前断开");
        loop.quit();
    });
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QTimer cancelPoll;
    if (cancelled_) {
        cancelPoll.setInterval(50);
        QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&]() {
            if (cancelledNow(cancelled_)) {
                abortedByCancel = true;
                socket_.abort();
                loop.quit();
            }
        });
        cancelPoll.start();
    }
    timer.start(timeoutMs_);
    socket_.open(QUrl(url_));
    loop.exec();
    cancelPoll.stop();
    if (abortedByCancel || cancelledNow(cancelled_)) {
        socket_.abort();
        return fail(code, message, "CANCELLED", "浏览器操作已取消");
    }
    if (!connected) {
        socket_.abort();
        return fail(code, message, "BROWSER_CONNECT_FAILED",
                    error.isEmpty() ? QStringLiteral("浏览器 CDP WebSocket 连接超时") :
                                     QStringLiteral("浏览器 CDP WebSocket 连接失败：%1").arg(error));
    }
    return true;
}

bool CdpClient::call(const QString &method, const QJsonObject &params, QJsonObject *result,
                     QString *code, QString *message) {
    if (cancelledNow(cancelled_)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
    if (socket_.state() != QAbstractSocket::ConnectedState)
        return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器 CDP WebSocket 已断开");
    const int id = ++nextId_;
    QJsonObject request{{"id", id}, {"method", method}, {"params", params}};
    QEventLoop loop;
    QJsonObject response;
    bool finished = false;
    bool abortedByCancel = false;
    QString error;
    auto msgConn = QObject::connect(&socket_, &QWebSocket::textMessageReceived, &loop,
        [&](const QString &text) {
            QJsonParseError parse{};
            const auto document = QJsonDocument::fromJson(text.toUtf8(), &parse);
            if (parse.error != QJsonParseError::NoError || !document.isObject()) return;
            const auto object = document.object();
            if (object.value("id").toInt() != id) return;
            response = object;
            finished = true;
            loop.quit();
        });
    auto discConn = QObject::connect(&socket_, &QWebSocket::disconnected, &loop, [&]() {
        if (!finished && error.isEmpty())
            error = QStringLiteral("浏览器 CDP WebSocket 在执行 %1 时断开").arg(method);
        loop.quit();
    });
    auto errConn = QObject::connect(&socket_, &QWebSocket::errorOccurred, &loop, [&](QAbstractSocket::SocketError) {
        if (!finished && error.isEmpty()) error = socket_.errorString();
        loop.quit();
    });
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        error = QStringLiteral("CDP 方法 %1 超时").arg(method);
        loop.quit();
    });
    QTimer cancelPoll;
    if (cancelled_) {
        cancelPoll.setInterval(50);
        QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&]() {
            if (cancelledNow(cancelled_)) {
                abortedByCancel = true;
                socket_.abort();
                loop.quit();
            }
        });
        cancelPoll.start();
    }
    timer.start(timeoutMs_);
    socket_.sendTextMessage(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)));
    loop.exec();
    cancelPoll.stop();
    QObject::disconnect(msgConn);
    QObject::disconnect(discConn);
    QObject::disconnect(errConn);
    if (abortedByCancel || cancelledNow(cancelled_)) {
        socket_.abort();
        return fail(code, message, "CANCELLED", "浏览器操作已取消");
    }
    if (!finished) {
        return fail(code, message, "BROWSER_OPERATION_FAILED", error);
    }
    if (response.contains("error")) {
        const auto detail = response.value("error").toObject();
        return fail(code, message, "BROWSER_OPERATION_FAILED",
                    detail.value("message").toString("CDP 方法失败"));
    }
    if (result) *result = response.value("result").toObject();
    return true;
}

}  // namespace yiuk::browser::detail

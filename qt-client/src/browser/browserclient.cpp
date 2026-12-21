#include "browserclient.h"

#include "vision/textlocator.h"

#include <QAbstractSocket>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTimer>
#include <QThread>
#include <QUuid>
#include <QUrl>
#include <QWebSocket>

namespace yiuk::browser {
namespace {

constexpr int kTimeoutMs = 5000;
constexpr int kPageLimit = 100;
const QRegularExpression snapshotPattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));

bool fail(QString *code, QString *message, const QString &failureCode, const QString &failureMessage) {
    if (code) *code = failureCode;
    if (message) *message = failureMessage;
    return false;
}

bool cancelledNow(const std::atomic_bool *flag) { return flag && flag->load(); }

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

bool fetchJson(const QString &url, QJsonValue *value, QString *code, QString *message) {
    QNetworkAccessManager manager;
    QNetworkReply *reply = manager.get(QNetworkRequest(QUrl(url)));
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(kTimeoutMs);
    loop.exec();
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

class CdpClient {
public:
    explicit CdpClient(const QString &wsUrl, int timeoutMs = kTimeoutMs)
        : url_(wsUrl), timeoutMs_(qMax(1, timeoutMs)) {}

    bool connect(QString *code, QString *message) {
        QEventLoop loop;
        bool connected = false;
        QString error;
        QObject::connect(&socket_, &QWebSocket::connected, &loop, [&]() {
            connected = true;
            loop.quit();
        });
        QObject::connect(&socket_, &QWebSocket::errorOccurred, &loop, [&](QAbstractSocket::SocketError) {
            error = socket_.errorString();
            loop.quit();
        });
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        timer.start(timeoutMs_);
        socket_.open(QUrl(url_));
        loop.exec();
        if (!connected) {
            socket_.abort();
            return fail(code, message, "BROWSER_CONNECT_FAILED",
                        error.isEmpty() ? QStringLiteral("浏览器 CDP WebSocket 连接超时") :
                                         QStringLiteral("浏览器 CDP WebSocket 连接失败：%1").arg(error));
        }
        return true;
    }

    bool call(const QString &method, const QJsonObject &params, QJsonObject *result,
              QString *code, QString *message) {
        const int id = ++nextId_;
        QJsonObject request{{"id", id}, {"method", method}, {"params", params}};
        QEventLoop loop;
        QJsonObject response;
        bool finished = false;
        QString error;
        auto connection = QObject::connect(&socket_, &QWebSocket::textMessageReceived, &loop,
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
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
            error = QStringLiteral("CDP 方法 %1 超时").arg(method);
            loop.quit();
        });
        timer.start(timeoutMs_);
        socket_.sendTextMessage(QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)));
        loop.exec();
        QObject::disconnect(connection);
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

private:
    QString url_;
    int timeoutMs_ = kTimeoutMs;
    QWebSocket socket_;
    int nextId_ = 0;
};

QString findBrowserExecutable(const QString &requested) {
    if (!requested.isEmpty() && QFileInfo::exists(requested)) return requested;
    const QStringList names{"msedge.exe", "chrome.exe", "chromium.exe"};
    for (const QString &name : names) {
        const QString found = QStandardPaths::findExecutable(name);
        if (!found.isEmpty()) return found;
    }
    const QStringList roots{
        qEnvironmentVariable("PROGRAMFILES(X86)"),
        qEnvironmentVariable("PROGRAMFILES"),
        qEnvironmentVariable("LOCALAPPDATA"),
    };
    for (const QString &root : roots) {
        if (root.isEmpty()) continue;
        const QStringList candidates{
            root + "/Microsoft/Edge/Application/msedge.exe",
            root + "/Google/Chrome/Application/chrome.exe",
            root + "/Chromium/Application/chrome.exe",
        };
        for (const QString &candidate : candidates)
            if (QFileInfo::exists(candidate)) return candidate;
    }
    return {};
}

int freePort() {
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 0;
    return server.serverPort();
}

QString randomId() {
    return QUuid::createUuid().toString(QUuid::Id128);
}

QString normalized(const QString &value) { return yiuk::vision::normalizeText(value); }

bool selectorMatches(const QJsonObject &node, const QString &query, const QString &name,
                     const QString &role, const QString &match) {
    const auto field = [&](const QString &key) {
        return normalized(node.value(key).toString());
    };
    const auto matches = [&](const QString &value, const QString &needle) {
        return match == "exact" ? value == needle : value.contains(needle);
    };
    if (!query.isEmpty()) {
        bool found = false;
        for (const char *key : {"name", "role", "description", "value"})
            found = found || matches(field(key), query);
        if (!found) return false;
    }

    if (!name.isEmpty() && !matches(field("name"), name)) return false;
    if (!role.isEmpty() && !matches(field("role"), role)) return false;
    return true;
}

QJsonArray buildTree(const QVector<QString> &refs, const QHash<QString, int> &pageIndex,
                     const QVector<int> &parents) {
    QHash<QString, QJsonObject> treeNodes;
    QHash<QString, QString> parentRefs;
    QHash<QString, int> depths;
    for (const QString &ref : refs) {
        treeNodes.insert(ref, QJsonObject{{"element", ref}, {"children", QJsonArray()}});
        const int nodeIndexValue = pageIndex.value(ref);
        const int parentIndex = parents.at(nodeIndexValue);
        const QString parentRef = parentIndex >= 0 ? pageIndex.key(parentIndex, QString()) : QString();
        parentRefs.insert(ref, parentRef);
        int depth = 0;
        QString cursor = parentRef;
        QSet<QString> seen;
        while (!cursor.isEmpty() && !seen.contains(cursor)) {
            seen.insert(cursor);
            cursor = parentRefs.value(cursor);
            ++depth;
        }
        depths.insert(ref, depth);
    }
    for (int depth = 64; depth >= 0; --depth) {
        for (const QString &ref : refs) {
            if (depths.value(ref) != depth) continue;
            QJsonArray children;
            for (const QString &childRef : refs) {
                if (parentRefs.value(childRef) == ref)
                    children.append(treeNodes.value(childRef));
            }
            treeNodes.insert(ref, QJsonObject{{"element", ref}, {"children", children}});
        }
    }
    QJsonArray rootChildren;
    for (const QString &ref : refs) {
        if (parentRefs.value(ref).isEmpty()) rootChildren.append(treeNodes.value(ref));
    }
    return QJsonArray{QJsonObject{{"element", "#0"}, {"children", rootChildren}}};
}

QString axValue(const QJsonObject &node, const QString &key) {
    const auto object = node.value(key).toObject();
    return object.value("value").toVariant().toString();
}

QJsonObject targetSummary(const QJsonObject &target) {
    return {
        {"target_id", target.value("id").toString()},
        {"title", target.value("title").toString()},
        {"url", target.value("url").toString()},
        {"type", target.value("type").toString()},
        {"web_socket_url", target.value("webSocketDebuggerUrl").toString()},
    };
}

bool validKeys(const QJsonObject &args, const QStringList &allowed) {
    for (auto i = args.begin(); i != args.end(); ++i)
        if (!allowed.contains(i.key())) return false;
    return true;
}

bool validSelector(const QJsonObject &args, QString *code, QString *message) {
    const QString query = args.value("query").toString();
    const QString name = args.value("name").toString();
    const QString role = args.value("role").toString();
    const QString match = args.value("match").toString("contains");
    if ((args.contains("query") && normalized(query).isEmpty()) ||
        (args.contains("name") && normalized(name).isEmpty()) ||
        (args.contains("role") && normalized(role).isEmpty()) ||
        (match != "contains" && match != "exact") ||
        query.toUcs4().size() > 200 || name.toUcs4().size() > 200 ||
        role.toUcs4().size() > 64 ||
        (args.contains("match") && !args.contains("query") && !args.contains("name") &&
         !args.contains("role")))
        return fail(code, message, "INVALID_ARGUMENT", "浏览器语义查询参数无效");
    return true;
}

}  // namespace

bool BrowserClient::endpointFor(const QString &session, const QJsonObject &args, QString *endpoint,
                                QString *code, QString *message) const {
    if (args.contains("endpoint")) {
        QString value = normalizeEndpoint(args.value("endpoint").toString());
        if (value.isEmpty())
            return fail(code, message, "INVALID_ARGUMENT", "endpoint 必须是有效的 http/https 地址");
        *endpoint = value;
        return true;
    }
    QMutexLocker lock(&mutex_);
    const auto sessionState = sessions_.constFind(session);
    if (sessionState == sessions_.cend() || sessionState->endpoint.isEmpty())
        return fail(code, message, "BROWSER_UNAVAILABLE", "此会话尚未打开或连接浏览器，请先 browser_open");
    *endpoint = sessionState->endpoint;
    return true;
}

bool BrowserClient::selectTarget(const QString &endpoint, const QString &targetId,
                                 QJsonObject *target, QString *code, QString *message,
                                 bool requireFocused) const {
    QJsonValue raw;
    if (!fetchJson(endpointUrl(endpoint, "/json/list"), &raw, code, message))
        return false;
    if (!raw.isArray())
        return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器目标列表格式无效");
    const auto targets = raw.toArray();
    QVector<QJsonObject> pages;
    for (const auto &item : targets) {
        const auto object = item.toObject();
        if (!targetId.isEmpty() && object.value("id").toString() != targetId) continue;
        if (object.value("type").toString() == "page") {
            if (!localWebSocket(object.value("webSocketDebuggerUrl").toString()))
                return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器 page 目标不是本机 CDP WebSocket");
            if (!targetId.isEmpty()) {
                *target = object;
                return true;
            }
            pages.append(object);
        }
    }
    if (requireFocused) {
        QElapsedTimer scanTimer;
        scanTimer.start();
        for (const auto &page : pages) {
            if (scanTimer.elapsed() >= 5000) break;
            CdpClient cdp(page.value("webSocketDebuggerUrl").toString(), 250);
            QString ignoredCode, ignoredMessage;
            if (!cdp.connect(&ignoredCode, &ignoredMessage)) continue;
            QJsonObject result;
            if (!cdp.call("Runtime.evaluate",
                          {{"expression", "document.visibilityState === 'visible' && document.hasFocus()"},
                           {"returnByValue", true}},
                          &result, &ignoredCode, &ignoredMessage))
                continue;
            if (result.value("result").toObject().value("value").toBool(false)) {
                *target = page;
                return true;
            }
        }
        return fail(code, message, "BROWSER_TARGET_UNAVAILABLE",
                    "未找到当前有焦点的浏览器标签页；为避免操作错误页面，未执行自动路由");
    }
    if (!pages.isEmpty()) {
        *target = pages.first();
        return true;
    }
    return fail(code, message, "NOT_FOUND",
                targetId.isEmpty() ? "浏览器没有可操作的 page 目标" : "指定的浏览器 page 目标不存在");
}

bool BrowserClient::open(const QString &session, const QJsonObject &args,
                         const std::atomic_bool *cancelled, QJsonObject *data,
                         QString *code, QString *message) {
    const QStringList allowed{"endpoint", "executable", "user_data_dir", "headless", "url"};
    if (!validKeys(args, allowed) || (args.contains("headless") && !args.value("headless").isBool()) ||
        (args.contains("url") && !args.value("url").isString()))
        return fail(code, message, "INVALID_ARGUMENT", "browser_open 参数无效");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器打开已取消");
    bool endpointProvided = args.contains("endpoint");
    QString endpoint = normalizeEndpoint(args.value("endpoint").toString());
    if (endpointProvided && endpoint.isEmpty())
        return fail(code, message, "INVALID_ARGUMENT", "endpoint 必须是有效的 http/https 地址");
    QString browserId = randomId();
    if (endpoint.isEmpty()) {
        const int port = freePort();
        if (!port) return fail(code, message, "BROWSER_UNAVAILABLE", "无法分配浏览器调试端口");
        endpoint = QStringLiteral("http://127.0.0.1:%1").arg(port);
        const QString executable = findBrowserExecutable(args.value("executable").toString());
        if (executable.isEmpty())
            return fail(code, message, "BROWSER_UNAVAILABLE", "未找到 Chrome/Edge/Chromium 可执行文件");
        QString profile = args.value("user_data_dir").toString();
        if (profile.isEmpty()) {
            profile = QStandardPaths::writableLocation(QStandardPaths::TempLocation) +
                      "/yiuk-cdp/" + browserId;
        }
        QDir().mkpath(profile);
        QStringList launch{
            QStringLiteral("--remote-debugging-address=127.0.0.1"),
            QStringLiteral("--remote-debugging-port=%1").arg(port),
            QStringLiteral("--user-data-dir=%1").arg(profile),
            QStringLiteral("--no-first-run"),
            QStringLiteral("--no-default-browser-check"),
            QStringLiteral("--disable-popup-blocking"),
            QStringLiteral("--disable-background-networking"),
            QStringLiteral("--disable-features=Translate"),
            QStringLiteral("--disable-component-update"),
            QStringLiteral("--disable-sync"),
            QStringLiteral("--metrics-recording-only"),
            QStringLiteral("--password-store=basic"),
        };
        if (args.value("headless").toBool(false)) launch.append(QStringLiteral("--headless=new"));
        const QString url = args.value("url").toString("about:blank");
        launch.append(url);
        if (!QProcess::startDetached(executable, launch))
            return fail(code, message, "BROWSER_UNAVAILABLE", "无法启动受控浏览器");
        QElapsedTimer timer;
        timer.start();
        QJsonValue targets;
        while (timer.elapsed() < 10000) {
            if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器打开已取消");
            if (fetchJson(endpointUrl(endpoint, "/json/list"), &targets, code, message)) break;
            QThread::msleep(200);
        }
        if (!targets.isArray())
            return fail(code, message, "BROWSER_CONNECT_FAILED", "受控浏览器未在时限内开启 CDP");
    } else {
        QJsonValue version;
        if (!fetchJson(endpointUrl(endpoint, "/json/version"), &version, code, message))
            return false;
        if (!version.isObject())
            return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器版本响应格式无效");
    }
    QJsonObject target;
    if (!selectTarget(endpoint, QString(), &target, code, message)) return false;
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器打开已取消");
    {
        QMutexLocker lock(&mutex_);
        Session &state = sessions_[session];
        state.endpoint = endpoint;
        state.browserId = browserId;
    }
    *data = {
        {"browser_id", browserId}, {"endpoint", endpoint}, {"target", targetSummary(target)}
    };
    return true;
}

bool BrowserClient::targets(const QString &session, const QJsonObject &args,
                            const std::atomic_bool *cancelled, QJsonObject *data,
                            QString *code, QString *message) {
    if (!validKeys(args, {"endpoint", "type"}) || (args.contains("type") &&
        args.value("type").toString() != "page" && args.value("type").toString() != "all"))
        return fail(code, message, "INVALID_ARGUMENT", "browser_list 参数无效");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器目标读取已取消");
    QString endpoint;
    if (!endpointFor(session, args, &endpoint, code, message)) return false;
    QJsonValue raw;
    if (!fetchJson(endpointUrl(endpoint, "/json/list"), &raw, code, message)) return false;
    if (!raw.isArray()) return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器目标列表格式无效");
    const QString type = args.value("type").toString("all");
    QJsonArray items;
    for (const auto &item : raw.toArray()) {
        const auto object = item.toObject();
        if (type == "page" && object.value("type").toString() != "page") continue;
        if (!localWebSocket(object.value("webSocketDebuggerUrl").toString())) continue;
        items.append(targetSummary(object));
    }
    *data = {{"endpoint", endpoint}, {"targets", items}, {"count", items.size()}};
    return true;
}

bool BrowserClient::snapshot(const QString &session, const QJsonObject &args,
                             const std::atomic_bool *cancelled, QJsonObject *data,
                             QString *code, QString *message) {
    const QStringList allowed{"endpoint", "target_id", "query", "name", "role", "match", "limit", "offset",
                              "require_focused_target"};
    if (!validKeys(args, allowed) || !validSelector(args, code, message) ||
        (args.contains("require_focused_target") && !args.value("require_focused_target").isBool()) ||
        (args.contains("limit") && (args.value("limit").toInt() < 1 || args.value("limit").toInt() > kPageLimit)) ||
        (args.contains("offset") && (args.value("offset").toInt() < 0 || args.value("offset").toInt() > 5000)))
        return fail(code, message, "INVALID_ARGUMENT", "browser_snapshot 参数无效");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器快照已取消");
    QString endpoint;
    if (!endpointFor(session, args, &endpoint, code, message)) return false;
    QJsonObject target;
    if (!selectTarget(endpoint, args.value("target_id").toString(), &target, code, message,
                      args.value("require_focused_target").toBool(false))) return false;
    const QString wsUrl = target.value("webSocketDebuggerUrl").toString();
    if (wsUrl.isEmpty()) return fail(code, message, "BROWSER_CONNECT_FAILED", "目标没有 CDP WebSocket 地址");
    CdpClient cdp(wsUrl);
    if (!cdp.connect(code, message)) return false;
    QJsonObject result;
    if (!cdp.call("Accessibility.getFullAXTree", {}, &result, code, message)) return false;
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器快照已取消");

    const QString query = normalized(args.value("query").toString());
    const QString name = normalized(args.value("name").toString());
    const QString role = normalized(args.value("role").toString());
    const QString match = args.value("match").toString("contains");
    const int limit = args.contains("limit") ? args.value("limit").toInt() : kPageLimit;
    const int offset = args.contains("offset") ? args.value("offset").toInt() : 0;
    Snapshot snapshot;
    snapshot.id = randomId();
    snapshot.targetId = target.value("id").toString();
    snapshot.targetWs = wsUrl;
    snapshot.expiry = QDeadlineTimer(60000);
    QHash<QString, int> byNode;
    for (const auto &raw : result.value("nodes").toArray()) {
        const auto object = raw.toObject();
        Node node;
        node.nodeId = object.value("nodeId").toString();
        node.role = axValue(object, "role");
        node.name = axValue(object, "name");
        node.description = axValue(object, "description");
        node.value = axValue(object, "value");
        node.backendNodeId = object.value("backendDOMNodeId").toVariant().toString();
        node.enabled = true;
        for (const auto &property : object.value("properties").toArray()) {
            const auto propertyObject = property.toObject();
            if (propertyObject.value("name").toString() == "disabled" &&
                propertyObject.value("value").toObject().value("value").toBool(false))
                node.enabled = false;
        }
        node.ignored = object.value("ignored").toBool(false);
        for (const auto &child : object.value("childIds").toArray())
            node.childIds.append(child.toString());
        if (node.nodeId.isEmpty() || node.ignored) continue;
        byNode.insert(node.nodeId, snapshot.nodes.size());
        snapshot.nodes.append(node);
    }
    snapshot.nodeIndex = byNode;
    QJsonArray elements;
    QHash<QString, int> pageIndex;
    QVector<QString> pageRefs;
    QHash<QString, QString> refToBackend;
    QVector<int> parents(snapshot.nodes.size(), -1);
    for (int i = 0; i < snapshot.nodes.size(); ++i) {
        for (const QString &child : snapshot.nodes.at(i).childIds) {
            const int childIndex = snapshot.nodeIndex.value(child, -1);
            if (childIndex >= 0) parents[childIndex] = i;
        }
    }
    int total = 0;
    int bytes = 0;
    bool truncated = false;
    for (int i = 0; i < snapshot.nodes.size(); ++i) {
        const auto &node = snapshot.nodes.at(i);
        QJsonObject row{{"name", node.name}, {"role", node.role},
                        {"description", node.description}, {"value", node.value}};
        if (!selectorMatches(row, query, name, role, match)) continue;
        const int matchIndex = total++;
        if (matchIndex < offset || matchIndex >= offset + limit) continue;
        const QString ref = QStringLiteral("#%1").arg(pageIndex.size() + 1);
        QJsonObject visible{
            {"element", ref}, {"role", node.role}, {"name", node.name},
            {"description", node.description}, {"value", node.value},
            {"enabled", node.enabled}, {"backend_node_id", node.backendNodeId},
        };
        bytes += QJsonDocument(visible).toJson(QJsonDocument::Compact).size() + 1;
        if (bytes > 21 * 1024) {
            truncated = true;
            continue;
        }
        pageIndex.insert(ref, i);
        pageRefs.append(ref);
        if (!node.backendNodeId.isEmpty()) refToBackend.insert(ref, node.backendNodeId);
    }
    snapshot.pageIndex = pageIndex;
    snapshot.pageRefs = pageRefs;
    snapshot.refToBackend = refToBackend;
    for (const QString &ref : pageRefs) {
        const int nodeIndex = pageIndex.value(ref);
        const auto &node = snapshot.nodes.at(nodeIndex);
        QJsonArray path{"#0"};
        int cursor = nodeIndex;
        QSet<int> seen;
        QVector<int> chain;
        while (cursor >= 0 && !seen.contains(cursor)) {
            seen.insert(cursor);
            chain.prepend(cursor);
            cursor = parents.at(cursor);
        }
        for (int index : chain) {
            const QString parentRef = pageIndex.key(index, QString());
            if (!parentRef.isEmpty()) path.append(parentRef);
        }
        QJsonArray children;
        for (const QString &child : node.childIds) {
            const int childIndex = snapshot.nodeIndex.value(child, -1);
            const QString childRef = pageIndex.key(childIndex, QString());
            if (!childRef.isEmpty()) children.append(childRef);
        }
        const QString parentRef = parents.at(nodeIndex) >= 0 ?
                                  pageIndex.key(parents.at(nodeIndex), QString()) : QString();
        elements.append(QJsonObject{
            {"element", ref}, {"role", node.role}, {"name", node.name},
            {"description", node.description}, {"value", node.value},
            {"enabled", node.enabled}, {"backend_node_id", node.backendNodeId},
            {"parent", parentRef.isEmpty() ? QStringLiteral("#0") : parentRef},
            {"children", children}, {"path", path},
        });
    }
    QJsonArray tree = buildTree(pageRefs, pageIndex, parents);
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器快照已取消");
    {
        QMutexLocker lock(&mutex_);
        sessions_[session].snapshots.insert(snapshot.id, snapshot);
    }
    *data = {
        {"snapshot_id", snapshot.id}, {"target_id", snapshot.targetId},
        {"target_url", target.value("url").toString()},
        {"elements", elements}, {"tree", tree}, {"count", elements.size()},
        {"offset", offset}, {"total_count", total}, {"has_more", offset + elements.size() < total},
        {"next_offset", offset + elements.size()}, {"truncated", truncated || offset + elements.size() < total},
        {"hierarchy_complete", !truncated && offset == 0 && offset + elements.size() >= total},
        {"coordinate_space", "browser"},
    };
    return true;
}

bool BrowserClient::consume(const QString &session, const QString &id,
                            const std::atomic_bool *cancelled, Snapshot *snapshot,
                            QString *code, QString *message) {
    QMutexLocker lock(&mutex_);
    auto sessionState = sessions_.find(session);
    if (sessionState == sessions_.end()) return fail(code, message, "STALE_ELEMENT", "浏览器快照已失效");
    auto current = sessionState->snapshots.find(id);
    if (current == sessionState->snapshots.end() || current->expiry.hasExpired() || current->consumed)
        return fail(code, message, "STALE_ELEMENT", "浏览器快照已失效，请重新 browser_snapshot");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
    current->consumed = true;
    *snapshot = current.value();
    return true;
}

bool BrowserClient::act(const QString &session, const QJsonObject &args,
                        const std::atomic_bool *cancelled, QJsonObject *data,
                        QString *code, QString *message) {
    const QString action = args.value("action").toString();
    const QStringList allowed{"action", "snapshot_id", "element", "value", "key", "modifiers", "url", "target_id"};
    if (!validKeys(args, allowed) || (action != "click" && action != "set_value" &&
        action != "press" && action != "navigate"))
        return fail(code, message, "INVALID_ARGUMENT", "browser_act 操作无效");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
    if (action == "navigate") {
        const QString url = args.value("url").toString();
        QUrl parsed(url);
        if (!parsed.isValid() || (parsed.scheme() != "http" && parsed.scheme() != "https"))
            return fail(code, message, "INVALID_ARGUMENT", "navigate 需要有效的 http/https URL");
        QString endpoint;
        if (!endpointFor(session, args, &endpoint, code, message)) return false;
        QJsonObject target;
        if (!selectTarget(endpoint, args.value("target_id").toString(), &target, code, message)) return false;
        CdpClient cdp(target.value("webSocketDebuggerUrl").toString());
        if (!cdp.connect(code, message)) return false;
        QJsonObject result;
        if (!cdp.call("Page.navigate", {{"url", url}}, &result, code, message)) return false;
        *data = {{"target_id", target.value("id").toString()}, {"url", url},
                 {"delivered", true}, {"verified", false}};
        return true;
    }
    const QString id = args.value("snapshot_id").toString();
    const QString element = args.value("element").toString();
    if (!snapshotPattern.match(id).hasMatch() || !QRegularExpression("^#[1-9][0-9]*$").match(element).hasMatch())
        return fail(code, message, "INVALID_ARGUMENT", "browser_act 快照或元素引用无效");
    Snapshot snapshot;
    if (!consume(session, id, cancelled, &snapshot, code, message)) return false;
    const QString backendNode = snapshot.refToBackend.value(element);
    if (backendNode.isEmpty())
        return fail(code, message, "STALE_ELEMENT", "此元素没有可操作的 DOM 节点，请重新 browser_snapshot");
    CdpClient cdp(snapshot.targetWs);
    if (!cdp.connect(code, message)) return false;
    QJsonObject resolved;
    if (!cdp.call("DOM.resolveNode", {{"backendNodeId", backendNode.toLongLong()}}, &resolved, code, message))
        return false;
    const QString objectId = resolved.value("object").toObject().value("objectId").toString();
    if (objectId.isEmpty()) return fail(code, message, "STALE_ELEMENT", "DOM 节点已失效，请重新 browser_snapshot");
    bool verified = false;
    if (action == "click") {
        QJsonObject result;
        if (!cdp.call("Runtime.callFunctionOn",
                      {{"objectId", objectId}, {"functionDeclaration", "function(){if(!this||typeof this.click!==\"function\")throw new Error(\"not clickable\");this.click();return true;}"},
                       {"returnByValue", true}}, &result, code, message)) return false;
        verified = result.value("result").toObject().value("value").toBool(false);
    } else if (action == "set_value") {
        const QString value = args.value("value").toString();
        if (!args.contains("value") || value.contains(QChar::Null))
            return fail(code, message, "INVALID_ARGUMENT", "set_value 必须提供有效 value");
        QJsonObject result;
        if (!cdp.call("Runtime.callFunctionOn",
                      {{"objectId", objectId}, {"functionDeclaration", "function(value){if(!this)throw new Error(\"missing element\");if(\"value\" in this)this.value=value;else if(this.isContentEditable)this.textContent=value;else throw new Error(\"not editable\");this.dispatchEvent(new Event(\"input\",{bubbles:true}));this.dispatchEvent(new Event(\"change\",{bubbles:true}));return this.value!==undefined?this.value:this.textContent;}"},
                       {"arguments", QJsonArray{QJsonObject{{"value", value}}}}, {"returnByValue", true}},
                      &result, code, message)) return false;
        verified = result.value("result").toObject().value("value").toString() == value;
    } else {
        const QString key = args.value("key").toString();
        if (key.isEmpty() || key.size() > 64)
            return fail(code, message, "INVALID_ARGUMENT", "press 必须提供 1..64 个字符的 key");
        QJsonObject focus;
        if (!cdp.call("Runtime.callFunctionOn",
                      {{"objectId", objectId}, {"functionDeclaration", "function(){if(!this||typeof this.focus!==\"function\")throw new Error(\"not focusable\");this.focus();return true;}"},
                       {"returnByValue", true}}, &focus, code, message)) return false;
        const int modifiers = args.value("modifiers").toInt();
        QJsonObject result;
        if (!cdp.call("Input.dispatchKeyEvent",
                      {{"type", "keyDown"}, {"key", key}, {"text", key}, {"modifiers", modifiers}},
                      &result, code, message)) return false;
        if (!cdp.call("Input.dispatchKeyEvent",
                      {{"type", "keyUp"}, {"key", key}, {"modifiers", modifiers}},
                      &result, code, message)) return false;
    }
    *data = {{"snapshot_id", id}, {"element", element}, {"action", action},
             {"delivered", true}, {"verified", verified}};
    return true;
}

void BrowserClient::forgetSession(const QString &session) {
    QMutexLocker lock(&mutex_);
    sessions_.remove(session);
}

void BrowserClient::discardSnapshot(const QString &session, const QString &snapshotId) {
    if (snapshotId.isEmpty()) return;
    QMutexLocker lock(&mutex_);
    auto current = sessions_.find(session);
    if (current != sessions_.end()) current->snapshots.remove(snapshotId);
}

bool BrowserClient::hasSession(const QString &session) const {
    QMutexLocker lock(&mutex_);
    const auto current = sessions_.constFind(session);
    return current != sessions_.cend() && !current->endpoint.isEmpty();
}

void BrowserClient::forgetAll() {
    QMutexLocker lock(&mutex_);
    sessions_.clear();
}

}  // namespace yiuk::browser

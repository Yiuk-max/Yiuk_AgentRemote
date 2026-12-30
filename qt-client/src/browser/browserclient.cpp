#include "browserclient.h"

#include "vision/textlocator.h"

#include <QAbstractSocket>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QFile>
#include <QDir>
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
#include <QtMath>
#include <QUuid>
#include <QUrl>
#include <QWebSocket>
#include <algorithm>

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

bool fetchJson(const QString &url, QJsonValue *value, QString *code, QString *message,
               const std::atomic_bool *cancelled = nullptr) {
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

class CdpClient {
public:
    explicit CdpClient(const QString &wsUrl, int timeoutMs = kTimeoutMs,
                       const std::atomic_bool *cancelled = nullptr)
        : url_(wsUrl), timeoutMs_(qMax(1, timeoutMs)), cancelled_(cancelled) {}

    bool connect(QString *code, QString *message) {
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

    bool call(const QString &method, const QJsonObject &params, QJsonObject *result,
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

private:
    QString url_;
    int timeoutMs_ = kTimeoutMs;
    const std::atomic_bool *cancelled_ = nullptr;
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

QString defaultProfileDirectory(const QString &executable) {
    const bool edge = QFileInfo(executable).fileName().contains(QStringLiteral("edge"), Qt::CaseInsensitive);
#ifdef Q_OS_WIN
    const QString root = qEnvironmentVariable("LOCALAPPDATA");
    return root + (edge ? QStringLiteral("/Microsoft/Edge/User Data") : QStringLiteral("/Google/Chrome/User Data"));
#elif defined(Q_OS_MACOS)
    return QDir::homePath() + (edge ? QStringLiteral("/Library/Application Support/Microsoft Edge") :
                                      QStringLiteral("/Library/Application Support/Google/Chrome"));
#else
    return QDir::homePath() + (edge ? QStringLiteral("/.config/microsoft-edge") :
                                      QStringLiteral("/.config/google-chrome"));
#endif
}

bool runningProfileEndpoint(const QString &profile, QString *endpoint) {
    QFile activePort(QDir(profile).filePath(QStringLiteral("DevToolsActivePort")));
    if (!activePort.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    bool ok = false;
    const int port = QString::fromLatin1(activePort.readLine()).trimmed().toInt(&ok);
    if (!ok || port < 1 || port > 65535) return false;
    *endpoint = QStringLiteral("http://127.0.0.1:%1").arg(port);
    return true;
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
                                 bool requireFocused, const std::atomic_bool *cancelled) const {
    QJsonValue raw;
    if (!fetchJson(endpointUrl(endpoint, "/json/list"), &raw, code, message, cancelled))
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
            if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
            if (scanTimer.elapsed() >= 5000) break;
            CdpClient cdp(page.value("webSocketDebuggerUrl").toString(), 250, cancelled);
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
    const QStringList allowed{"endpoint", "executable", "user_data_dir", "reuse_user_profile", "headless", "url"};
    if (!validKeys(args, allowed) || (args.contains("headless") && !args.value("headless").isBool()) ||
        (args.contains("reuse_user_profile") && !args.value("reuse_user_profile").isBool()) ||
        (args.contains("url") && !args.value("url").isString()))
        return fail(code, message, "INVALID_ARGUMENT", "browser_open 参数无效");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器打开已取消");
    bool endpointProvided = args.contains("endpoint");
    QString endpoint = normalizeEndpoint(args.value("endpoint").toString());
    if (endpointProvided && endpoint.isEmpty())
        return fail(code, message, "INVALID_ARGUMENT", "endpoint 必须是有效的 http/https 地址");
    QString browserId = randomId();
    const bool reuseUserProfile = args.value("reuse_user_profile").toBool(false);
    QString profileMode;
    if (reuseUserProfile && (endpointProvided || args.contains("user_data_dir")))
        return fail(code, message, "INVALID_ARGUMENT", "reuse_user_profile 不能与 endpoint 或 user_data_dir 同时使用");
    if (endpoint.isEmpty()) {
        const QString executable = findBrowserExecutable(args.value("executable").toString());
        if (executable.isEmpty())
            return fail(code, message, "BROWSER_UNAVAILABLE", "未找到 Chrome/Edge/Chromium 可执行文件");
        QString profile = reuseUserProfile ? defaultProfileDirectory(executable) : args.value("user_data_dir").toString();
        if (reuseUserProfile && !QFileInfo(profile).isDir())
            return fail(code, message, "BROWSER_PROFILE_NOT_FOUND", "未找到该浏览器的默认用户 profile");
        if (reuseUserProfile) {
            QString activeEndpoint;
            if (runningProfileEndpoint(profile, &activeEndpoint)) {
                QJsonValue version;
                QString endpointCode, endpointMessage;
                if (fetchJson(endpointUrl(activeEndpoint, "/json/version"), &version,
                              &endpointCode, &endpointMessage, cancelled) && version.isObject()) {
                    endpoint = activeEndpoint;
                    profileMode = "attached_existing_profile";
                }
            }
        }
        if (profileMode != "attached_existing_profile") {
            const int port = freePort();
            if (!port) return fail(code, message, "BROWSER_UNAVAILABLE", "无法分配浏览器调试端口");
            endpoint = QStringLiteral("http://127.0.0.1:%1").arg(port);
            if (profile.isEmpty()) {
                profile = QStandardPaths::writableLocation(QStandardPaths::TempLocation) +
                          "/yiuk-cdp/" + browserId;
            }
            QDir().mkpath(profile);
            QStringList launch{
                QStringLiteral("--remote-debugging-address=127.0.0.1"),
                QStringLiteral("--remote-debugging-port=%1").arg(port),
                QStringLiteral("--user-data-dir=%1").arg(profile),
            };
            if (!reuseUserProfile) {
                launch << QStringLiteral("--no-first-run") << QStringLiteral("--no-default-browser-check")
                       << QStringLiteral("--disable-popup-blocking") << QStringLiteral("--disable-background-networking")
                       << QStringLiteral("--disable-features=Translate") << QStringLiteral("--disable-component-update")
                       << QStringLiteral("--disable-sync") << QStringLiteral("--metrics-recording-only")
                       << QStringLiteral("--password-store=basic");
            }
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
                if (fetchJson(endpointUrl(endpoint, "/json/list"), &targets, code, message, cancelled)) break;
                QThread::msleep(200);
            }
            if (!targets.isArray() && reuseUserProfile)
                return fail(code, message, "BROWSER_PROFILE_IN_USE",
                            "默认 profile 仍被普通浏览器进程占用，或该浏览器不允许为默认 profile 启用 CDP；Edge 可在 edge://inspect 中允许当前浏览器远程调试后重试，当前页面未被接管");
            if (!targets.isArray())
                return fail(code, message, "BROWSER_CONNECT_FAILED", "受控浏览器未在时限内开启 CDP");
        }
        if (reuseUserProfile && profileMode.isEmpty()) profileMode = "launched_existing_profile";
    } else {
        QJsonValue version;
        if (!fetchJson(endpointUrl(endpoint, "/json/version"), &version, code, message, cancelled))
            return false;
        if (!version.isObject())
            return fail(code, message, "BROWSER_CONNECT_FAILED", "浏览器版本响应格式无效");
    }
    QJsonObject target;
    if (!selectTarget(endpoint, QString(), &target, code, message, reuseUserProfile, cancelled)) {
        if (cancelledNow(cancelled) || !reuseUserProfile ||
            !selectTarget(endpoint, QString(), &target, code, message, false, cancelled)) return false;
        if (code) code->clear();
        if (message) message->clear();
    }
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器打开已取消");
    {
        QMutexLocker lock(&mutex_);
        Session &state = sessions_[session];
        state.endpoint = endpoint;
        state.browserId = browserId;
        state.lastTargetId = target.value("id").toString();
    }
    *data = {
        {"browser_id", browserId}, {"endpoint", endpoint}, {"target", targetSummary(target)}
    };
    if (!profileMode.isEmpty()) data->insert("profile_mode", profileMode);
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
    if (!fetchJson(endpointUrl(endpoint, "/json/list"), &raw, code, message, cancelled)) return false;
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
    const bool requireFocused = args.value("require_focused_target").toBool(false);
    QString preferredTarget = args.value("target_id").toString();
    if (preferredTarget.isEmpty() && !requireFocused) {
        QMutexLocker lock(&mutex_);
        preferredTarget = sessions_.value(session).lastTargetId;
    }
    if (!preferredTarget.isEmpty() && !selectTarget(endpoint, preferredTarget, &target, code, message, false, cancelled)) {
        if (cancelledNow(cancelled)) return false;
        preferredTarget.clear();
        if (code) code->clear();
        if (message) message->clear();
    }
    if (target.isEmpty() && !selectTarget(endpoint, args.value("target_id").toString(), &target, code, message,
                                          requireFocused, cancelled)) return false;
    const QString wsUrl = target.value("webSocketDebuggerUrl").toString();
    if (wsUrl.isEmpty()) return fail(code, message, "BROWSER_CONNECT_FAILED", "目标没有 CDP WebSocket 地址");
    CdpClient cdp(wsUrl, kTimeoutMs, cancelled);
    if (!cdp.connect(code, message)) return false;
    QJsonObject result;
    if (!cdp.call("Accessibility.getFullAXTree", {}, &result, code, message)) return false;
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器快照已取消");
    QJsonObject domState;
    QString domCode, domMessage;
    const bool domAvailable = cdp.call("DOM.enable", {}, &domState, &domCode, &domMessage);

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
        bool protectedValue = false;
        for (const auto &property : object.value("properties").toArray()) {
            const auto propertyObject = property.toObject();
            const QString propertyName = propertyObject.value("name").toString();
            const QJsonValue propertyValue = propertyObject.value("value").toObject().value("value");
            if (propertyName == "disabled" && propertyValue.toBool(false)) node.enabled = false;
            else if (propertyName == "focused") node.focused = propertyValue.toBool(false);
            else if (propertyName == "selected") { node.hasSelected = true; node.selected = propertyValue.toBool(false); }
            else if (propertyName == "checked") { node.hasChecked = true; node.checked = propertyValue.toBool(false); }
            else if (propertyName == "protected") protectedValue = propertyValue.toBool(false);
        }
        if (protectedValue) node.value.clear();
        node.ignored = object.value("ignored").toBool(false);
        for (const auto &child : object.value("childIds").toArray())
            node.childIds.append(child.toString());
        if (node.nodeId.isEmpty() || node.ignored) continue;
        byNode.insert(node.nodeId, snapshot.nodes.size());
        snapshot.nodes.append(node);
    }

    // Chromium's AX tree omits some custom modal buttons and inputs. Add visible,
    // interactive DOM controls with a stable selector and their live value/state.
    const auto canonicalRole = [](QString role) {
        role = role.toLower();
        role.remove(QLatin1Char(' '));
        role.remove(QLatin1Char('_'));
        role.remove(QLatin1Char('-'));
        if (role == "textfield") return QStringLiteral("textbox");
        if (role == "radio") return QStringLiteral("radiobutton");
        return role;
    };
    QJsonObject domResult;
    const QString domExpression = QStringLiteral(R"JS((()=>{
      const visible=e=>{const r=e.getBoundingClientRect(),s=getComputedStyle(e);return r.width>0&&r.height>0&&s.display!=='none'&&s.visibility!=='hidden'&&Number(s.opacity)!==0;};
      const esc=s=>window.CSS&&CSS.escape?CSS.escape(s):s.replace(/[^a-zA-Z0-9_-]/g,'\\$&');
      const path=e=>{if(e.id)return '#'+esc(e.id);const p=[];for(let n=e;n&&n.nodeType===1&&n!==document.documentElement;n=n.parentElement){let q=n.localName;if(n.parentElement){const same=[...n.parentElement.children].filter(x=>x.localName===n.localName);if(same.length>1)q+=':nth-of-type('+(same.indexOf(n)+1)+')';}p.unshift(q);}return 'html>'+p.join('>');};
      const text=e=>(e&&((e.innerText||e.textContent)||'')||'').replace(/\\s+/g,' ').trim();
      const role=e=>{const explicit=e.getAttribute('role');if(explicit){const r=explicit.toLowerCase();return r==='radio'?'radiobutton':r;}const t=e.localName,ty=(e.type||'').toLowerCase();if(t==='textarea'||e.isContentEditable)return 'textbox';if(t==='select')return 'combobox';if(t==='button'||(t==='input'&&['button','submit','reset'].includes(ty)))return 'button';if(t==='a'&&e.hasAttribute('href'))return 'link';if(t==='input'&&ty==='checkbox')return 'checkbox';if(t==='input'&&ty==='radio')return 'radiobutton';if(t==='input'&&ty==='search')return 'searchbox';if(t==='input')return 'textbox';if(t==='dialog')return 'dialog';return '';};
      const name=e=>{let x=e.getAttribute('aria-label')||e.getAttribute('title')||'';if(!x&&e.labels)x=[...e.labels].map(text).filter(Boolean).join(' ');if(!x){const ids=(e.getAttribute('aria-labelledby')||'').split(/\\s+/).filter(Boolean);x=ids.map(id=>text(document.getElementById(id))).filter(Boolean).join(' ');}if(!x)x=e.getAttribute('placeholder')||'';if(!x&&['button','link','dialog','alertdialog'].includes(role(e)))x=text(e);if(!x&&e.parentElement){const prev=e.previousElementSibling;if(prev)x=text(prev);if(!x){const siblings=[...e.parentElement.children].filter(x=>x!==e&&!x.querySelector('input,textarea,select,button,[contenteditable=true]'));if(siblings.length===1)x=text(siblings[0]);}}if(!x)x=e.getAttribute('name')||e.id||'';if(!x&&role(e)==='textbox')x='文本输入框';return x.slice(0,200);};
      const out=[];for(const e of document.querySelectorAll('input,textarea,select,button,a[href],[role=button],[role=dialog],[role=alertdialog],[role=alert],[role=textbox],[role=searchbox],[role=combobox],[role=checkbox],[role=radio],[role=menuitem],[role=tab],[contenteditable=true],dialog')){if(!visible(e))continue;const r=role(e);if(!r)continue;const b=e.getBoundingClientRect(),nameText=name(e),type=(e.type||'').toLowerCase(),protectedValue=type==='password';let value='';if(!protectedValue){if('value'in e)value=String(e.value||'');else if(e.isContentEditable)value=text(e);}
        const disabled=!!e.disabled||e.getAttribute('aria-disabled')==='true';const editable=['textbox','searchbox','combobox'].includes(r)&&!disabled;const invoke=['button','link','checkbox','radiobutton','menuitem','tab'].includes(r)&&!disabled;const actions=[];if(editable)actions.push('set_value');if(invoke)actions.push('invoke');if(!actions.length&& !['dialog','alertdialog','alert','region'].includes(r))continue;
        out.push({role:r,name:nameText,description:e.getAttribute('aria-description')||'',value,enabled:!disabled,focused:document.activeElement===e,selected:!!e.selected,checked:('checked'in e)?!!e.checked:undefined,protected:protectedValue,selector:path(e),rect:[Math.floor(b.left),Math.floor(b.top),Math.ceil(b.right),Math.ceil(b.bottom)],actions});if(out.length>=250)break;}
      return out;
    })())JS");
    if (cdp.call("Runtime.evaluate", {{"expression", domExpression}, {"returnByValue", true}},
                 &domResult, &domCode, &domMessage)) {
        QSet<QString> identities;
        for (const Node &node : snapshot.nodes) {
            const QString key = canonicalRole(node.role) + QChar(0x1f) + node.name.toCaseFolded();
            if (!node.name.isEmpty()) identities.insert(key);
        }
        const QJsonValue rawControls = domResult.value("result").toObject().value("value");
        if (rawControls.isArray()) {
            int supplementIndex = 0;
            for (const auto &rawControl : rawControls.toArray()) {
                const QJsonObject control = rawControl.toObject();
                Node node;
                node.nodeId = QStringLiteral("dom-%1").arg(++supplementIndex);
                node.role = control.value("role").toString();
                node.name = control.value("name").toString();
                node.description = control.value("description").toString();
                node.value = control.value("protected").toBool(false) ? QString() : control.value("value").toString();
                node.selector = control.value("selector").toString();
                node.rect = control.value("rect").toArray();
                node.enabled = control.value("enabled").toBool(true);
                node.focused = control.value("focused").toBool(false);
                if (!control.value("checked").isUndefined()) {
                    node.hasChecked = true;
                    node.checked = control.value("checked").toBool(false);
                }
                if (!control.value("selected").isUndefined()) {
                    node.hasSelected = true;
                    node.selected = control.value("selected").toBool(false);
                }
                const QString identity = canonicalRole(node.role) + QChar(0x1f) + node.name.toCaseFolded();
                if (node.selector.isEmpty() || (identities.contains(identity) && !node.name.isEmpty())) continue;
                identities.insert(identity);
                byNode.insert(node.nodeId, snapshot.nodes.size());
                snapshot.nodes.append(node);
            }
        }
    }
    const auto priority = [&canonicalRole](const Node &node) {
        const QString role = canonicalRole(node.role);
        if (role == "textbox" || role == "searchbox" || role == "combobox" || role == "button" ||
            role == "link" || role == "checkbox" || role == "radiobutton" || role == "menuitem" || role == "tab")
            return 0;
        if (role == "dialog" || role == "alertdialog" || role == "alert") return 1;
        return 2;
    };
    std::stable_sort(snapshot.nodes.begin(), snapshot.nodes.end(),
                     [&priority](const Node &left, const Node &right) { return priority(left) < priority(right); });
    byNode.clear();
    for (int i = 0; i < snapshot.nodes.size(); ++i) byNode.insert(snapshot.nodes.at(i).nodeId, i);
    snapshot.nodeIndex = byNode;
    QJsonArray elements;
    QHash<QString, int> pageIndex;
    QVector<QString> pageRefs;
    QHash<QString, QString> refToBackend;
    QHash<QString, QString> refToSelector;
    QHash<QString, QJsonObject> detailsByRef;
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
    QElapsedTimer boxBudget;
    boxBudget.start();
    constexpr qint64 kBoxModelBudgetMs = 4000;
    for (int i = 0; i < snapshot.nodes.size(); ++i) {
        if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器快照已取消");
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
            {"enabled", node.enabled}, {"focused", node.focused}, {"backend_node_id", node.backendNodeId},
        };
        if (node.hasSelected) visible.insert("selected", node.selected);
        if (node.hasChecked) visible.insert("checked", node.checked);
        QJsonArray actions;
        QString normalizedRole = node.role.toLower();
        normalizedRole.remove(QLatin1Char(' '));
        normalizedRole.remove(QLatin1Char('_'));
        normalizedRole.remove(QLatin1Char('-'));
        if (node.enabled && (normalizedRole == "textbox" || normalizedRole == "textfield" ||
                             normalizedRole == "searchbox" || normalizedRole == "combobox"))
            actions.append("set_value");
        if (node.enabled && (normalizedRole == "button" || normalizedRole == "link" || normalizedRole == "checkbox" ||
                             normalizedRole == "radiobutton" || normalizedRole == "menuitem" || normalizedRole == "tab"))
            actions.append("invoke");
        visible.insert("actions", actions);
        const bool wantsBounds = normalizedRole == "textbox" || normalizedRole == "textfield" || normalizedRole == "searchbox" ||
                                 normalizedRole == "combobox" || normalizedRole == "radiobutton" ||
                                 normalizedRole == "checkbox" || normalizedRole == "button";
        if (domAvailable && wantsBounds && !node.backendNodeId.isEmpty() &&
            boxBudget.elapsed() < kBoxModelBudgetMs) {
            QJsonObject box;
            QString ignoredCode, ignoredMessage;
            if (cdp.call("DOM.getBoxModel", {{"backendNodeId", node.backendNodeId.toLongLong()}},
                         &box, &ignoredCode, &ignoredMessage)) {
                const auto quad = box.value("model").toObject().value("content").toArray();
                if (quad.size() == 8) {
                    double left = quad[0].toDouble(), right = left;
                    double top = quad[1].toDouble(), bottom = top;
                    for (int point = 0; point < 8; point += 2) {
                        left = qMin(left, quad[point].toDouble()); right = qMax(right, quad[point].toDouble());
                        top = qMin(top, quad[point + 1].toDouble()); bottom = qMax(bottom, quad[point + 1].toDouble());
                    }
                    visible.insert("rect", QJsonArray{qFloor(left), qFloor(top), qCeil(right), qCeil(bottom)});
                }
            }
        }
        if (!node.rect.isEmpty()) visible.insert("rect", node.rect);
        bytes += QJsonDocument(visible).toJson(QJsonDocument::Compact).size() + 1;
        if (bytes > 21 * 1024) {
            truncated = true;
            continue;
        }
        pageIndex.insert(ref, i);
        pageRefs.append(ref);
        detailsByRef.insert(ref, visible);
        if (!node.backendNodeId.isEmpty()) refToBackend.insert(ref, node.backendNodeId);
        if (!node.selector.isEmpty()) refToSelector.insert(ref, node.selector);
    }
    snapshot.pageIndex = pageIndex;
    snapshot.pageRefs = pageRefs;
    snapshot.refToBackend = refToBackend;
    snapshot.refToSelector = refToSelector;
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
        QJsonObject elementRow{
            {"element", ref}, {"role", node.role}, {"name", node.name},
            {"description", node.description}, {"value", node.value},
            {"enabled", node.enabled}, {"focused", node.focused},
            {"backend_node_id", node.backendNodeId},
            {"parent", parentRef.isEmpty() ? QStringLiteral("#0") : parentRef},
            {"children", children}, {"path", path},
        };
        const QJsonObject details = detailsByRef.value(ref);
        for (const QString &field : {QStringLiteral("actions"), QStringLiteral("rect"), QStringLiteral("selected"),
                                     QStringLiteral("checked")})
            if (details.contains(field)) elementRow.insert(field, details.value(field));
        elements.append(elementRow);
    }
    QJsonArray tree = buildTree(pageRefs, pageIndex, parents);
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器快照已取消");
    {
        QMutexLocker lock(&mutex_);
        auto &sessionState = sessions_[session];
        sessionState.lastTargetId = snapshot.targetId;
        for (auto it = sessionState.snapshots.begin(); it != sessionState.snapshots.end();) {
            if (it->expiry.hasExpired()) it = sessionState.snapshots.erase(it);
            else ++it;
        }
        sessionState.snapshots.insert(snapshot.id, snapshot);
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

bool BrowserClient::consume(const QString &session, const QString &id, const QString &element,
                            const std::atomic_bool *cancelled, Snapshot *snapshot,
                            QString *code, QString *message) {
    QMutexLocker lock(&mutex_);
    auto sessionState = sessions_.find(session);
    if (sessionState == sessions_.end()) return fail(code, message, "STALE_ELEMENT", "浏览器快照已失效");
    auto current = sessionState->snapshots.find(id);
    if (current == sessionState->snapshots.end() || current->expiry.hasExpired() ||
        current->consumedRefs.contains(element))
        return fail(code, message, "STALE_ELEMENT", "浏览器快照已失效，请重新 browser_snapshot");
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器操作已取消");
    current->consumedRefs.insert(element);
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
        if (!selectTarget(endpoint, args.value("target_id").toString(), &target, code, message, false, cancelled)) return false;
        CdpClient cdp(target.value("webSocketDebuggerUrl").toString(), kTimeoutMs, cancelled);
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
    if (!consume(session, id, element, cancelled, &snapshot, code, message)) return false;
    const int originalNodeIndex = snapshot.pageIndex.value(element, -1);
    if (originalNodeIndex < 0) return fail(code, message, "STALE_ELEMENT", "元素不属于此浏览器快照");
    const Node &oldNode = snapshot.nodes.at(originalNodeIndex);
    QString backendNode = snapshot.refToBackend.value(element);
    const QString selector = snapshot.refToSelector.value(element);
    CdpClient cdp(snapshot.targetWs, kTimeoutMs, cancelled);
    if (!cdp.connect(code, message)) return false;
    QJsonObject resolved;
    if (backendNode.isEmpty() && !selector.isEmpty()) {
        const QByteArray encoded = QJsonDocument(QJsonArray{selector}).toJson(QJsonDocument::Compact);
        const QString selectorLiteral = QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
        QJsonObject result;
        if (!cdp.call("Runtime.evaluate", {{"expression", QStringLiteral("document.querySelector(%1)").arg(selectorLiteral)}},
                      &result, code, message)) return false;
        resolved = QJsonObject{{"object", result.value("result")}};
        const QString objectId = resolved.value("object").toObject().value("objectId").toString();
        if (objectId.isEmpty()) return fail(code, message, "STALE_ELEMENT", "DOM 控件已重新渲染，请重新 inspect_window");
        QJsonObject identity;
        const QString verifyScript = QStringLiteral(
            "function(expectedRole,expectedName){if(!this)return false;const e=this;const t=e.localName,ty=(e.type||'').toLowerCase();"
            "let role=e.getAttribute('role');if(role==='radio')role='radiobutton';if(!role){if(t==='textarea'||e.isContentEditable)role='textbox';else if(t==='select')role='combobox';"
            "else if(t==='button'||(t==='input'&&['button','submit','reset'].includes(ty)))role='button';else if(t==='a'&&e.hasAttribute('href'))role='link';"
            "else if(t==='input'&&ty==='checkbox')role='checkbox';else if(t==='input'&&ty==='radio')role='radiobutton';else if(t==='input'&&ty==='search')role='searchbox';else if(t==='input')role='textbox';else if(t==='dialog')role='dialog';}"
            "const txt=x=>((x&&(x.innerText||x.textContent))||'').replace(/\\s+/g,' ').trim();let n=e.getAttribute('aria-label')||e.getAttribute('title')||'';"
            "if(!n&&e.labels)n=[...e.labels].map(txt).filter(Boolean).join(' ');if(!n){const ids=(e.getAttribute('aria-labelledby')||'').split(/\\s+/).filter(Boolean);n=ids.map(id=>txt(document.getElementById(id))).filter(Boolean).join(' ');}"
            "if(!n)n=e.getAttribute('placeholder')||'';if(!n&&['button','link','dialog','alertdialog'].includes(role))n=txt(e);"
            "if(!n&&e.parentElement){if(e.previousElementSibling)n=txt(e.previousElementSibling);if(!n){const siblings=[...e.parentElement.children].filter(x=>x!==e&&!x.querySelector('input,textarea,select,button,[contenteditable=true]'));if(siblings.length===1)n=txt(siblings[0]);}}"
            "if(!n)n=e.getAttribute('name')||e.id||'';if(!n&&role==='textbox')n='文本输入框';return String(role||'').toLowerCase()===String(expectedRole).toLowerCase()&&n.trim().toLowerCase()===String(expectedName).trim().toLowerCase();}");
        if (!cdp.call("Runtime.callFunctionOn",
                      {{"objectId", objectId}, {"functionDeclaration", verifyScript},
                       {"arguments", QJsonArray{QJsonObject{{"value", oldNode.role}}, QJsonObject{{"value", oldNode.name}}}},
                       {"returnByValue", true}}, &identity, code, message)) return false;
        if (!identity.value("result").toObject().value("value").toBool(false))
            return fail(code, message, "STALE_ELEMENT", "DOM 重渲染后此位置对应了不同控件，未执行操作");
    } else if (backendNode.isEmpty()) {
        return fail(code, message, "STALE_ELEMENT", "此元素没有可操作的 DOM 节点，请重新 browser_snapshot");
    } else {
        QString resolveCode, resolveMessage;
        if (!cdp.call("DOM.resolveNode", {{"backendNodeId", backendNode.toLongLong()}},
                      &resolved, &resolveCode, &resolveMessage)) {
        if (normalized(oldNode.name).isEmpty() && normalized(oldNode.description).isEmpty())
            return fail(code, message, "STALE_ELEMENT", "DOM 节点已失效且没有足够的语义信息重新定位");
        QJsonObject tree;
        if (!cdp.call("Accessibility.getFullAXTree", {}, &tree, code, message)) return false;
        QString matchedBackend;
        int matches = 0;
        for (const auto &rawNode : tree.value("nodes").toArray()) {
            const QJsonObject current = rawNode.toObject();
            if (current.value("ignored").toBool(false)) continue;
            const QString currentRole = axValue(current, "role");
            const QString currentName = axValue(current, "name");
            const QString currentDescription = axValue(current, "description");
            if (normalized(currentRole) != normalized(oldNode.role) ||
                normalized(currentName) != normalized(oldNode.name) ||
                normalized(currentDescription) != normalized(oldNode.description)) continue;
            const QString candidate = current.value("backendDOMNodeId").toVariant().toString();
            if (candidate.isEmpty()) continue;
            matchedBackend = candidate;
            ++matches;
        }
        if (matches != 1)
            return fail(code, message, matches == 0 ? "STALE_ELEMENT" : "AMBIGUOUS_ELEMENT",
                        matches == 0 ? "DOM 节点已失效，语义目标不再存在" : "DOM 重渲染后语义目标不唯一，未执行操作");
        backendNode = matchedBackend;
        if (!cdp.call("DOM.resolveNode", {{"backendNodeId", backendNode.toLongLong()}}, &resolved, code, message))
            return fail(code, message, "STALE_ELEMENT", "重新定位后的 DOM 节点已失效");
        }
    }
    const QString objectId = resolved.value("object").toObject().value("objectId").toString();
    if (objectId.isEmpty()) return fail(code, message, "STALE_ELEMENT", "DOM 节点已失效，请重新 browser_snapshot");
    bool verified = false;
    if (action == "click") {
        QJsonObject result;
        if (!cdp.call("Runtime.callFunctionOn",
                      {{"objectId", objectId}, {"functionDeclaration", "function(){if(!this||typeof this.click!==\"function\")throw new Error(\"not clickable\");this.click();return true;}"},
                       {"returnByValue", true}}, &result, code, message)) return false;
        verified = false;
    } else if (action == "set_value") {
        const QString value = args.value("value").toString();
        if (!args.contains("value") || value.contains(QChar::Null))
            return fail(code, message, "INVALID_ARGUMENT", "set_value 必须提供有效 value");
        QJsonObject result;
        if (!cdp.call("Runtime.callFunctionOn",
                      {{"objectId", objectId}, {"functionDeclaration", "function(value){if(!this)throw new Error(\"missing element\");if(\"value\" in this){const p=Object.getPrototypeOf(this),d=Object.getOwnPropertyDescriptor(p,\"value\");if(d&&d.set)d.set.call(this,value);else this.value=value;}else if(this.isContentEditable)this.textContent=value;else throw new Error(\"not editable\");this.dispatchEvent(new Event(\"input\",{bubbles:true}));this.dispatchEvent(new Event(\"change\",{bubbles:true}));return this.value!==undefined?this.value:this.textContent;}"},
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

bool BrowserClient::scroll(const QString &session, const QJsonObject &args,
                           const std::atomic_bool *cancelled, QJsonObject *data,
                           QString *code, QString *message) {
    const QString id = args.value("snapshot_id").toString();
    const QString direction = args.value("direction").toString();
    const int ticks = args.contains("ticks") ? args.value("ticks").toInt() : 3;
    if (!validKeys(args, {"snapshot_id", "direction", "ticks"}) || !snapshotPattern.match(id).hasMatch() ||
        (direction != "up" && direction != "down" && direction != "left" && direction != "right") ||
        ticks < 1 || ticks > 20)
        return fail(code, message, "INVALID_ARGUMENT", "浏览器滚动参数无效");
    Snapshot snapshot;
    {
        QMutexLocker lock(&mutex_);
        const auto sessionState = sessions_.constFind(session);
        if (sessionState == sessions_.cend()) return fail(code, message, "STALE_ELEMENT", "浏览器快照已失效");
        const auto current = sessionState->snapshots.constFind(id);
        if (current == sessionState->snapshots.cend() || current->expiry.hasExpired())
            return fail(code, message, "STALE_ELEMENT", "浏览器快照已失效，请重新 inspect_window");
        snapshot = current.value();
    }
    if (cancelledNow(cancelled)) return fail(code, message, "CANCELLED", "浏览器滚动已取消");
    CdpClient cdp(snapshot.targetWs, kTimeoutMs, cancelled);
    if (!cdp.connect(code, message)) return false;
    const int sign = (direction == "up" || direction == "left") ? -1 : 1;
    const bool horizontal = direction == "left" || direction == "right";
    const QString expression = QStringLiteral(R"JS((()=>{
      const horizontal=%1,sign=%3,ticks=%2,root=document.scrollingElement||document.documentElement,candidates=[],seen=new Set();
      const add=e=>{if(e&&!seen.has(e)){seen.add(e);candidates.push(e);}};
      const addAncestors=e=>{for(;e&&e!==document.body;e=e.parentElement){const s=getComputedStyle(e);if(horizontal?(/(auto|scroll)/.test(s.overflowX)&&e.scrollWidth>e.clientWidth+2):(/(auto|scroll)/.test(s.overflowY)&&e.scrollHeight>e.clientHeight+2))add(e);}};
      addAncestors(document.activeElement);addAncestors(document.elementFromPoint(innerWidth/2,innerHeight/2));
      const others=[...document.querySelectorAll('*')].filter(e=>{const s=getComputedStyle(e);return horizontal?(/(auto|scroll)/.test(s.overflowX)&&e.scrollWidth>e.clientWidth+2):(/(auto|scroll)/.test(s.overflowY)&&e.scrollHeight>e.clientHeight+2);}).sort((a,b)=>b.clientWidth*b.clientHeight-a.clientWidth*a.clientHeight);
      for(const e of others)add(e);add(root);
      for(const e of candidates){const beforeX=e.scrollLeft,beforeY=e.scrollTop,span=horizontal?e.clientWidth:e.clientHeight,amount=Math.max(120,Math.floor(span*0.8))*ticks;
        if(horizontal)e.scrollLeft=beforeX+amount*sign;else e.scrollTop=beforeY+amount*sign;
        const afterX=e.scrollLeft,afterY=e.scrollTop;if(Math.abs((horizontal?afterX-beforeX:afterY-beforeY))>0.5)return {before_x:beforeX,before_y:beforeY,after_x:afterX,after_y:afterY};}
      return {before_x:0,before_y:0,after_x:0,after_y:0};
    })())JS").arg(horizontal ? "true" : "false").arg(ticks).arg(sign);
    QJsonObject result;
    if (!cdp.call("Runtime.evaluate", {{"expression", expression}, {"returnByValue", true}},
                  &result, code, message)) return false;
    const QJsonObject state = result.value("result").toObject().value("value").toObject();
    const double before = horizontal ? state.value("before_x").toDouble() : state.value("before_y").toDouble();
    const double after = horizontal ? state.value("after_x").toDouble() : state.value("after_y").toDouble();
    if (qAbs(after - before) < 0.5)
        return fail(code, message, "BROWSER_SCROLL_NO_MOVEMENT", "CDP 已尝试滚动，但当前页面没有发生滚动；请检查滚动容器或方向");
    *data = {{"snapshot_id", id}, {"direction", direction}, {"ticks", ticks},
             {"delivered", true}, {"verified", true}, {"delta", after - before},
             {"target_id", snapshot.targetId}};
    return true;
}

bool BrowserClient::focusedControl(const QString &session, QJsonObject *data,
                                   QString *code, QString *message,
                                   const std::atomic_bool *cancelled) const {
    QString endpoint;
    if (!endpointFor(session, {}, &endpoint, code, message)) return false;
    QJsonObject target;
    if (!selectTarget(endpoint, QString(), &target, code, message, true, cancelled)) return false;
    CdpClient cdp(target.value("webSocketDebuggerUrl").toString(), 2000, cancelled);
    if (!cdp.connect(code, message)) return false;
    const QString expression = QStringLiteral(R"JS((()=>{
      const e=document.activeElement;if(!e)return {editable:false};const t=e.localName,ty=(e.type||'').toLowerCase();
      const role=e.getAttribute('role')||(t==='textarea'||e.isContentEditable?'textbox':t==='select'?'combobox':t==='input'&&ty==='search'?'searchbox':t==='input'?'textbox':t==='button'?'button':t==='a'?'link':'Document');
      const password=ty==='password'||e.getAttribute('aria-password')==='true';const editable=!password&&(t==='input'||t==='textarea'||t==='select'||e.isContentEditable||role==='textbox'||role==='searchbox'||role==='combobox');
      const txt=x=>((x&&(x.innerText||x.textContent))||'').replace(/\\s+/g,' ').trim();let name=e.getAttribute('aria-label')||e.getAttribute('title')||'';if(!name&&e.labels)name=[...e.labels].map(txt).filter(Boolean).join(' ');if(!name)name=e.getAttribute('placeholder')||'';if(!name&&e.previousElementSibling)name=txt(e.previousElementSibling);if(!name)name=e.getAttribute('name')||e.id||'';
      let value='';if(editable&&!password){if('value'in e)value=String(e.value||'');else value=txt(e);}
      return {name:name.slice(0,200),role:String(role),automation_id:e.id||'',editable,password,value_readable:editable&&!password,value};
    })())JS");
    QJsonObject result;
    if (!cdp.call("Runtime.evaluate", {{"expression", expression}, {"returnByValue", true}},
                  &result, code, message)) return false;
    *data = result.value("result").toObject().value("value").toObject();
    data->insert("target_id", target.value("id").toString());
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

bool BrowserClient::hasSnapshot(const QString &session, const QString &snapshotId) const {
    QMutexLocker lock(&mutex_);
    const auto sessionState = sessions_.constFind(session);
    if (sessionState == sessions_.cend()) return false;
    const auto snapshot = sessionState->snapshots.constFind(snapshotId);
    return snapshot != sessionState->snapshots.cend() && !snapshot->expiry.hasExpired();
}

void BrowserClient::forgetAll() {
    QMutexLocker lock(&mutex_);
    sessions_.clear();
}

}  // namespace yiuk::browser

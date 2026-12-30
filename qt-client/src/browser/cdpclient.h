#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QWebSocket>

#include <atomic>

namespace yiuk::browser::detail {

constexpr int kTimeoutMs = 5000;

inline bool fail(QString *code, QString *message, const QString &failureCode, const QString &failureMessage) {
    if (code) *code = failureCode;
    if (message) *message = failureMessage;
    return false;
}

inline bool cancelledNow(const std::atomic_bool *flag) { return flag && flag->load(); }

QString normalizeEndpoint(const QString &raw);
QString endpointUrl(const QString &endpoint, const QString &path);
bool fetchJson(const QString &url, QJsonValue *value, QString *code, QString *message,
               const std::atomic_bool *cancelled = nullptr);
bool localWebSocket(const QString &raw);

class CdpClient {
public:
    explicit CdpClient(const QString &wsUrl, int timeoutMs = kTimeoutMs,
                       const std::atomic_bool *cancelled = nullptr);

    bool connect(QString *code, QString *message);
    bool call(const QString &method, const QJsonObject &params, QJsonObject *result,
              QString *code, QString *message);

private:
    QString url_;
    int timeoutMs_ = kTimeoutMs;
    const std::atomic_bool *cancelled_ = nullptr;
    QWebSocket socket_;
    int nextId_ = 0;
};

}  // namespace yiuk::browser::detail

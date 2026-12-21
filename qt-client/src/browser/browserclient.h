#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QJsonObject>
#include <QMutex>
#include <QVector>
#include <atomic>

namespace yiuk::browser {

// Device-local Chrome/Edge CDP automation. Browser state is session-bound;
// each request opens a short-lived CDP connection, so no QObject crosses threads.
class BrowserClient {
public:
    bool open(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
              QJsonObject *data, QString *code, QString *message);
    bool targets(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                 QJsonObject *data, QString *code, QString *message);
    bool snapshot(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                  QJsonObject *data, QString *code, QString *message);
    bool act(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
             QJsonObject *data, QString *code, QString *message);
    bool hasSession(const QString &session) const;
    void discardSnapshot(const QString &session, const QString &snapshotId);
    void forgetSession(const QString &session);
    void forgetAll();

private:
    struct Node {
        QString nodeId;
        QString role;
        QString name;
        QString description;
        QString value;
        QString backendNodeId;
        bool enabled = true;
        bool ignored = false;
        QVector<QString> childIds;
    };
    struct Snapshot {
        QString id;
        QString targetId;
        QString targetWs;
        QDeadlineTimer expiry;
        bool consumed = false;
        QVector<Node> nodes;
        QHash<QString, int> nodeIndex;
        QHash<QString, int> pageIndex;
        QVector<QString> pageRefs;
        QHash<QString, QString> refToBackend;
    };
    struct Session {
        QString endpoint;
        QString browserId;
        QHash<QString, Snapshot> snapshots;
    };
    bool endpointFor(const QString &session, const QJsonObject &args, QString *endpoint,
                     QString *code, QString *message) const;
    bool selectTarget(const QString &endpoint, const QString &targetId, QJsonObject *target,
                      QString *code, QString *message, bool requireFocused = false) const;
    bool consume(const QString &session, const QString &id, const std::atomic_bool *cancelled,
                 Snapshot *snapshot, QString *code, QString *message);
    mutable QMutex mutex_;
    QHash<QString, Session> sessions_;
};

}  // namespace yiuk::browser

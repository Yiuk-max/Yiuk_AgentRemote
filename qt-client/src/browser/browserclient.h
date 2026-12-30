#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QSet>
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
    bool scroll(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                QJsonObject *data, QString *code, QString *message);
    bool focusedControl(const QString &session, QJsonObject *data, QString *code, QString *message,
                        const std::atomic_bool *cancelled = nullptr) const;
    bool act(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
             QJsonObject *data, QString *code, QString *message);
    bool hasSession(const QString &session) const;
    bool hasSnapshot(const QString &session, const QString &snapshotId) const;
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
        QString selector;
        QJsonArray rect;
        bool enabled = true;
        bool focused = false;
        bool hasSelected = false;
        bool selected = false;
        bool hasChecked = false;
        bool checked = false;
        bool ignored = false;
        QVector<QString> childIds;
    };
    struct Snapshot {
        QString id;
        QString targetId;
        QString targetWs;
        QDeadlineTimer expiry;
        QSet<QString> consumedRefs;
        QVector<Node> nodes;
        QHash<QString, int> nodeIndex;
        QHash<QString, int> pageIndex;
        QVector<QString> pageRefs;
        QHash<QString, QString> refToBackend;
        QHash<QString, QString> refToSelector;
    };
    struct Session {
        QString endpoint;
        QString browserId;
        QString lastTargetId;
        QHash<QString, Snapshot> snapshots;
    };
    bool endpointFor(const QString &session, const QJsonObject &args, QString *endpoint,
                     QString *code, QString *message) const;
    bool selectTarget(const QString &endpoint, const QString &targetId, QJsonObject *target,
                      QString *code, QString *message, bool requireFocused = false,
                      const std::atomic_bool *cancelled = nullptr) const;
    bool consume(const QString &session, const QString &id, const QString &element,
                 const std::atomic_bool *cancelled,
                 Snapshot *snapshot, QString *code, QString *message);
    mutable QMutex mutex_;
    QHash<QString, Session> sessions_;
};

}  // namespace yiuk::browser

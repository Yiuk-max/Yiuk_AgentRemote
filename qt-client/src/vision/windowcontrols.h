#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QVector>
#include <QRect>
#include <QImage>
#include <QSet>
#include <atomic>
#include <functional>

namespace yiuk::vision {

// UIA references are not screenshot coordinates. Never retain an apartment-bound COM pointer
// between worker calls. Only the latest inspection in a session can authorize an element action.
class WindowControls {
public:
    // The caller serializes inspect/act with VisionService::DeviceLock. Session teardown may
    // run concurrently on the GUI thread, so never hold mutex_ during a provider call.
    bool inspect(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                 QJsonObject *data, QString *code, QString *message);
    bool capture(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                 QJsonObject *data, QImage *image, QString *code, QString *message);
    bool markDesktop(QImage *image, const QRect &frame, const std::atomic_bool *cancelled,
                     QJsonObject *data, QString *code, QString *message);
    bool manage(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                QJsonObject *data, QString *code, QString *message);
    bool scroll(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                QJsonObject *data, QString *code, QString *message);
    bool runSteps(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                  QJsonObject *data, QString *code, QString *message);
    bool act(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
             QJsonObject *data, QString *code, QString *message);
    void forgetSession(const QString &session);
    void forgetAll();

private:
    struct Snapshot {
        QString id, handle, query, name, role, automationId, match;
        QString framework, uiaCoordinateSpace, compatibility;
        quint32 pid = 0;
        quint64 processStart = 0;
        QRect frame;
        QSize imageSize;
        int limit = 0;
        int offset = 0;
        int totalCount = 0;
        double uiaScale = 1.0;
        bool truncated = false;
        bool hierarchyComplete = true;
        bool includeOffscreen = false;
        QSet<QString> consumedRefs;
        QDeadlineTimer expiry;
        // Runtime ids are internal only. Rows contain bounded, displayable metadata, never values.
        QVector<QByteArray> ids;
        QVector<QByteArray> parentIds;
        QVector<QJsonObject> rows;
        QJsonArray hierarchy;
        QJsonArray tree;
        QJsonObject diff(const Snapshot &previous) const;
    };
    bool readWindow(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                    QJsonObject *data, QImage *image, QString *code, QString *message);
    void buildHierarchy(Snapshot *snapshot, const QByteArray &rootId);
    bool executePlan(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                     QJsonObject *data, QString *code, QString *message, bool singleAction);
    static bool deliver(const Snapshot &snapshot, const QJsonObject &step, const std::function<bool()> &active,
                        const std::atomic_bool *cancelled, QJsonObject *data, QString *code, QString *message);
    bool consume(const QString &session, const QString &id, const QStringList &elements,
                 const std::atomic_bool *cancelled,
                 QString *code, QString *message);
    QMutex mutex_;
    QHash<QString, Snapshot> snapshots_;
};

}  // namespace yiuk::vision

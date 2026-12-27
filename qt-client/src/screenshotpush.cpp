#include "mainwindow.h"

#include "vision/snapshotstore.h"
#include "vision/visionservice.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRunnable>
#include <QThreadPool>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

constexpr int kPushChunkBytes = 64 << 10;
constexpr qint64 kPushUnchangedHeartbeatMs = 1000;
constexpr qint64 kPushStaleAfterMs = 3000;

QString hexSha256(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

}  // namespace

MainWindow::~MainWindow() {
    // 退出时等待推流抓屏线程收尾，避免工作线程继续访问即将析构的 VisionService。
    if (pushPool) pushPool->waitForDone(5000);
}

void MainWindow::setupScreenshotPush() {
    if (!pushTimer) {
        pushTimer = new QTimer(this);
        pushTimer->setInterval(50);
        connect(pushTimer, &QTimer::timeout, this, &MainWindow::tickScreenshotPush);
    }
    pushTimer->start();
    if (platform) {
        connect(platform, &PlatformClient::screenPushHint, this,
                [this](const QString &, qint64, const QString &) {
                    // 需求提示后的下一拍即使画面未变也要发一次 unchanged 心跳，不能被心跳节流吞掉。
                    for (auto it = pushStates.begin(); it != pushStates.end(); ++it)
                        it->lastUnchangedAtMs = 0;
                    notifyScreenshotPushDemand();
                });
        connect(platform, &PlatformClient::screenFrameRejected, this,
                [this](const QString &sessionId, const QString &frameId, const QString &, const QString &) {
                    pushScheduler.notifyCongestion(QDateTime::currentMSecsSinceEpoch());
                    // 被拒绝的帧平台没有保存：清掉本地记录，下一拍强制编码重新推送，
                    // 否则未变化心跳会一直引用不存在的 frame_id。
                    auto it = pushStates.find(sessionId);
                    if (it != pushStates.end() && (frameId.isEmpty() || it->lastFrameId == frameId)) {
                        it->lastFrameId.clear();
                        it->lastUnchangedAtMs = 0;
                        it->hintedAtMs = 0;
                        it->confirmedUnchanged = false;
                    }
                });
    }
}

void MainWindow::notifyScreenshotPushDemand() {
    pushScheduler.notifyDemand(QDateTime::currentMSecsSinceEpoch());
    if (pushTimer && !pushTimer->isActive()) pushTimer->start();
}

void MainWindow::forgetScreenshotPushSession(const QString &sessionId) {
    pushStates.remove(sessionId);
    localPushedFrames.remove(sessionId);
}

void MainWindow::tickScreenshotPush() {
    if (pushCaptureInFlight || !vision) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // 本机输入检测：只读 GetLastInputInfo 的 tick，不安装任何钩子。
#ifdef Q_OS_WIN
    LASTINPUTINFO inputInfo;
    inputInfo.cbSize = sizeof(inputInfo);
    if (GetLastInputInfo(&inputInfo)) {
        const quint64 tick = inputInfo.dwTime;
        if (tick != lastPushInputTick) {
            if (lastPushInputTick != 0) pushScheduler.notifyInputEvent(now);
            lastPushInputTick = tick;
        }
    }
#endif

    QStringList platformActive;
    QStringList localActive;
    bool needsInitialFrame = false;
    const QStringList sessionIds = sessions.keys();
    for (const QString &sessionId : sessionIds) {
        QJsonObject session = sessions.value(sessionId);
        const QString status = session.value("status").toString();
        if (status != QLatin1String("active") && status != QLatin1String("approved")) continue;
        const qint64 expiresAt = static_cast<qint64>(session.value("expires_at_ms").toDouble());
        if (expiresAt > 0 && now >= expiresAt) continue;
        const QString source = session.value("source").toString();
        if (source == QLatin1String("local")) {
            localActive.append(sessionId);
            const auto it = localPushedFrames.constFind(sessionId);
            if (it == localPushedFrames.constEnd() || it.value().data.isEmpty()) needsInitialFrame = true;
        } else if (source.startsWith(QLatin1String("platform"))) {
            if (!platform || !platform->isConnected() || !platform->serverSupports(QStringLiteral("screen.push")))
                continue;
            platformActive.append(sessionId);
            const auto it = pushStates.constFind(sessionId);
            if (it == pushStates.constEnd() || it.value().lastFrameId.isEmpty()) needsInitialFrame = true;
        }
    }
    if (platformActive.isEmpty() && localActive.isEmpty()) {
        // 无活动会话：停表，不抓屏不检测输入；下次会话开始时重置调度器。
        if (pushHadActiveSessions) {
            pushScheduler.reset();
            pushHadActiveSessions = false;
        }
        if (pushTimer) pushTimer->stop();
        return;
    }
    pushHadActiveSessions = true;
    // 慢网络背压：待写字节积压时不再产帧，并进入拥塞降速/降质量。
    if (platform && platform->isConnected() && platform->pendingWriteBytes() > (512 << 10)) {
        pushScheduler.notifyCongestion(now);
        return;
    }
    if (!pushScheduler.due(now)) return;

    pushCaptureInFlight = true;
    // 需求窗口内也只在画面变化时编码；首帧（新会话还没有图）强制编码一次。
    const bool forceEncode = needsInitialFrame;
    const int quality = pushScheduler.quality();
    yiuk::vision::VisionService *visionService = vision;
    QPointer<MainWindow> guard(this);
    if (!pushPool) {
        pushPool = new QThreadPool(this);
        pushPool->setMaxThreadCount(1);
    }
    pushPool->start(QRunnable::create([guard, visionService, quality, forceEncode] {
        yiuk::vision::PushCaptureResult result;
        bool ok = false;
        if (visionService) ok = visionService->capturePushFrame(quality, forceEncode, &result);
        if (guard) {
            QMetaObject::invokeMethod(guard.data(), [guard, result, ok] {
                if (guard) guard->onPushCaptureDone(result, ok);
            }, Qt::QueuedConnection);
        }
    }));
}

void MainWindow::onPushCaptureDone(const yiuk::vision::PushCaptureResult &result, bool ok) {
    pushCaptureInFlight = false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!ok) {
        // 锁屏/UAC/设备忙/编码失败：静默退避，不刷活动面板和日志。
        pushScheduler.notifyFailure(now);
        return;
    }

    const QStringList sessionIds = sessions.keys();
    if (result.encoded && !result.imageData.isEmpty() && vision) {
        const QString sha = hexSha256(result.imageData);
        const yiuk::vision::ScreenGeometry &g = result.geometry;
        for (const QString &sessionId : sessionIds) {
            const QJsonObject session = sessions.value(sessionId);
            const QString status = session.value("status").toString();
            if (status != QLatin1String("active") && status != QLatin1String("approved")) continue;
            const qint64 expiresAt = static_cast<qint64>(session.value("expires_at_ms").toDouble());
            if (expiresAt > 0 && now >= expiresAt) continue;
            const QString source = session.value("source").toString();
            const bool local = source == QLatin1String("local");
            const bool platformSession = source.startsWith(QLatin1String("platform"));
            if (!local && !platformSession) continue;
            if (platformSession && (!platform || !platform->isConnected() ||
                                    !platform->serverSupports(QStringLiteral("screen.push"))))
                continue;

            PushSessionState &state = pushStates[sessionId];
            ++state.sequence;
            const QString frameId = yiuk::vision::SnapshotStore::newId();
            state.lastFrameId = frameId;
            state.lastUnchangedAtMs = now;
            state.hintedAtMs = 0;
            state.confirmedUnchanged = false;
            vision->registerPushFrame(sessionId, frameId, g, result.capturedAtMs, result.layoutVersion);

            if (platformSession) {
                platform->sendScreenFrameBegin(sessionId, frameId, state.sequence, QStringLiteral("jpeg"),
                                               g.width, g.height, g.left, g.top, g.screenWidth, g.screenHeight,
                                               result.imageData.size(), sha, result.capturedAtMs);
                for (int offset = 0, index = 0; offset < result.imageData.size();
                     offset += kPushChunkBytes, ++index) {
                    const QByteArray chunk = result.imageData.mid(offset, kPushChunkBytes);
                    const bool eof = offset + chunk.size() >= result.imageData.size();
                    platform->sendScreenFrameChunk(sessionId, frameId, static_cast<quint64>(index),
                                                   QString::fromLatin1(chunk.toBase64()), eof);
                }
            } else {
                LocalPushedFrame frame;
                frame.data = result.imageData;
                frame.verifiedAtMs = now;
                frame.sequence = state.sequence;
                frame.meta = QJsonObject{
                    {QStringLiteral("frame_id"), frameId},
                    {QStringLiteral("sequence"), static_cast<double>(state.sequence)},
                    {QStringLiteral("format"), QStringLiteral("jpeg")},
                    {QStringLiteral("width"), g.width},
                    {QStringLiteral("height"), g.height},
                    {QStringLiteral("screen_left"), g.left},
                    {QStringLiteral("screen_top"), g.top},
                    {QStringLiteral("screen_width"), g.screenWidth},
                    {QStringLiteral("screen_height"), g.screenHeight},
                    {QStringLiteral("scope"), QStringLiteral("desktop")},
                    {QStringLiteral("size_bytes"), static_cast<double>(result.imageData.size())},
                    {QStringLiteral("sha256"), sha},
                    {QStringLiteral("captured_at"), static_cast<double>(result.capturedAtMs)},
                    {QStringLiteral("received_at"), static_cast<double>(now)},
                    {QStringLiteral("verified_at"), static_cast<double>(now)},
                };
                localPushedFrames.insert(sessionId, frame);
            }
        }
    } else if (!result.encoded) {
        // 画面无有效变化：不编码、不上传图像，只发未变化心跳刷新平台验证时间。
        for (const QString &sessionId : sessionIds) {
            const QJsonObject session = sessions.value(sessionId);
            const QString status = session.value("status").toString();
            if (status != QLatin1String("active") && status != QLatin1String("approved")) continue;
            const qint64 expiresAt = static_cast<qint64>(session.value("expires_at_ms").toDouble());
            if (expiresAt > 0 && now >= expiresAt) continue;
            const QString source = session.value("source").toString();
            const auto stateIt = pushStates.find(sessionId);
            if (stateIt == pushStates.end() || stateIt->lastFrameId.isEmpty()) continue;
            if (source.startsWith(QLatin1String("platform"))) {
                if (!platform || !platform->isConnected() ||
                    !platform->serverSupports(QStringLiteral("screen.push"))) continue;
                if (now - stateIt->lastUnchangedAtMs < kPushUnchangedHeartbeatMs) continue;
                platform->sendScreenFrameUnchanged(sessionId, stateIt->lastFrameId, stateIt->sequence,
                                                  result.capturedAtMs);
                stateIt->lastUnchangedAtMs = now;
            } else if (source == QLatin1String("local")) {
                auto localIt = localPushedFrames.find(sessionId);
                if (localIt == localPushedFrames.end() || localIt->data.isEmpty()) continue;
                localIt->verifiedAtMs = now;
                localIt->meta.insert(QStringLiteral("verified_at"), static_cast<double>(now));
                // 只有本机查询先触发了需求提示，下一次查询才允许返回 unchanged。
                if (stateIt->hintedAtMs > 0 && now - stateIt->hintedAtMs <= 5000) {
                    stateIt->confirmedUnchanged = true;
                    stateIt->hintedAtMs = 0;
                }
            }
        }
    }
    pushScheduler.notifyCaptured(now, result.changed);
}

QJsonObject MainWindow::localPushedScreenshotQuery(const QJsonObject &input) {
    const QString sessionId = input.value(QStringLiteral("session_id")).toString();
    expireSessionIfNeeded(sessionId);
    if (!sessions.contains(sessionId)) return localToolErrorResult("SESSION_EXPIRED", "会话不存在或已过期");
    const QJsonObject session = sessions.value(sessionId);
    if (session.value("source").toString() != QLatin1String("local"))
        return localToolErrorResult("PERMISSION_DENIED", "本机桥只服务本机会话");
    const QString sessionStatus = session.value("status").toString();
    if (sessionStatus != QLatin1String("active") && sessionStatus != QLatin1String("approved"))
        return localToolErrorResult("PERMISSION_DENIED", "设备所有者尚未批准此会话");
    if (!session.value("permissions").toArray().contains(QJsonValue(QStringLiteral("read_file"))))
        return localToolErrorResult("PERMISSION_DENIED", "会话未获得 read_file 权限");
    const quint64 after = static_cast<quint64>(input.value(QStringLiteral("after_sequence")).toDouble());
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QJsonObject data;
    const auto it = localPushedFrames.constFind(sessionId);
    if (it == localPushedFrames.constEnd() || it->data.isEmpty()) {
        data.insert(QStringLiteral("status"), QStringLiteral("no_frame"));
        data.insert(QStringLiteral("latest_sequence"), 0);
        PushSessionState &state = pushStates[sessionId];
        state.hintedAtMs = now;
        state.confirmedUnchanged = false;
        notifyScreenshotPushDemand();
        return localToolSuccessResult(data);
    }
    const LocalPushedFrame &frame = *it;
    const qint64 age = qMax<qint64>(0, now - frame.verifiedAtMs);
    const bool stale = age > kPushStaleAfterMs;
    data.insert(QStringLiteral("status"), QStringLiteral("available"));
    data.insert(QStringLiteral("latest_sequence"), static_cast<double>(frame.sequence));
    data.insert(QStringLiteral("age_ms"), static_cast<double>(age));
    data.insert(QStringLiteral("stale"), stale);
    data.insert(QStringLiteral("screenshot"), frame.meta);
    if (after > 0 && frame.sequence <= after) {
        PushSessionState &state = pushStates[sessionId];
        if (state.confirmedUnchanged) {
            state.confirmedUnchanged = false;
            state.hintedAtMs = 0;
            data.insert(QStringLiteral("status"), QStringLiteral("unchanged"));
        } else {
            // 必须先让设备再抓一帧确认；不能把操作前的旧帧直接当成当前画面。
            state.hintedAtMs = now;
            state.confirmedUnchanged = false;
            data.insert(QStringLiteral("status"), QStringLiteral("no_new_frame"));
            notifyScreenshotPushDemand();
        }
    }
    return localToolSuccessResult(data);
}

QJsonObject MainWindow::localPushedScreenshotFetch(const QJsonObject &input) {
    const QString sessionId = input.value(QStringLiteral("session_id")).toString();
    expireSessionIfNeeded(sessionId);
    if (!sessions.contains(sessionId)) return localToolErrorResult("SESSION_EXPIRED", "会话不存在或已过期");
    const QJsonObject session = sessions.value(sessionId);
    if (session.value("source").toString() != QLatin1String("local"))
        return localToolErrorResult("PERMISSION_DENIED", "本机桥只服务本机会话");
    const QString sessionStatus = session.value("status").toString();
    if (sessionStatus != QLatin1String("active") && sessionStatus != QLatin1String("approved"))
        return localToolErrorResult("PERMISSION_DENIED", "设备所有者尚未批准此会话");
    if (!session.value("permissions").toArray().contains(QJsonValue(QStringLiteral("read_file"))))
        return localToolErrorResult("PERMISSION_DENIED", "会话未获得 read_file 权限");
    const auto it = localPushedFrames.constFind(sessionId);
    if (it == localPushedFrames.constEnd() || it->data.isEmpty())
        return localToolErrorResult(QStringLiteral("NO_FRAME"), QStringLiteral("当前没有推送帧"));
    QJsonObject data{
        {QStringLiteral("screenshot"), it->meta},
        {QStringLiteral("data"), QString::fromLatin1(it->data.toBase64())},
    };
    return localToolSuccessResult(data);
}

#include "screenshotpush.h"

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QMutexLocker>

namespace yiuk::vision {

PushScheduler::PushScheduler() : PushScheduler(Options()) {}

PushScheduler::PushScheduler(const Options &options) : options_(options) {
    if (options_.minIntervalMs < 50) options_.minIntervalMs = 50;
    if (options_.maxIntervalMs < options_.minIntervalMs) options_.maxIntervalMs = options_.minIntervalMs;
    if (options_.demandWindowMs < 0) options_.demandWindowMs = 0;
    if (options_.baseQuality < 20 || options_.baseQuality > 100) options_.baseQuality = 70;
    backoffMs_ = options_.minIntervalMs;
}

bool PushScheduler::due(qint64 nowMs) const {
    // 需求窗口只负责让 notifyCaptured 保持 T_min，不能绕过最小间隔；
    // 否则 50ms 定时器会在窗口内把抓屏频率推到 20 fps。
    return immediate_ || nowMs >= nextDueMs_;
}

bool PushScheduler::demandActive(qint64 nowMs) const {
    return nowMs < demandUntilMs_;
}

void PushScheduler::notifyCaptured(qint64 nowMs, bool changed) {
    immediate_ = false;
    const bool congested = nowMs < congestionUntilMs_;
    if (changed) {
        if (!congested) {
            backoffMs_ = options_.minIntervalMs;
            qualityStep_ = 0;
        }
        // 拥塞窗口内即使画面持续变化，也保持降级后的间隔与质量，避免反复触顶。
    } else if (congested) {
        // 拥塞期间保持当前（已加大的）间隔，不因需求窗口回到 T_min。
        backoffMs_ = qBound(options_.minIntervalMs, backoffMs_, options_.maxIntervalMs);
    } else if (demandActive(nowMs)) {
        backoffMs_ = options_.minIntervalMs;
    } else {
        backoffMs_ = qMin(options_.maxIntervalMs, qMax(options_.minIntervalMs, backoffMs_ * 2));
    }
    nextDueMs_ = nowMs + backoffMs_;
}

void PushScheduler::notifyInputEvent(qint64 nowMs) {
    backoffMs_ = options_.minIntervalMs;
    demandUntilMs_ = qMax(demandUntilMs_, nowMs + options_.demandWindowMs);
    immediate_ = true;
    nextDueMs_ = nowMs;
}

void PushScheduler::notifyDemand(qint64 nowMs) { notifyInputEvent(nowMs); }

void PushScheduler::notifyFailure(qint64 nowMs) {
    immediate_ = false;
    backoffMs_ = qMin(options_.maxIntervalMs, qMax(options_.minIntervalMs * 2, backoffMs_ * 2));
    nextDueMs_ = nowMs + backoffMs_;
}

void PushScheduler::notifyCongestion(qint64 nowMs) {
    immediate_ = false;
    if (qualityStep_ < 2) ++qualityStep_;
    congestionUntilMs_ = nowMs + 3000;
    backoffMs_ = qMin(options_.maxIntervalMs, qMax(options_.minIntervalMs * 2, backoffMs_));
    nextDueMs_ = qMax(nextDueMs_, nowMs + backoffMs_);
}

int PushScheduler::quality() const {
    return qMax(30, options_.baseQuality - qualityStep_ * 10);
}

int PushScheduler::currentIntervalMs() const { return backoffMs_; }

void PushScheduler::reset() {
    backoffMs_ = options_.minIntervalMs;
    nextDueMs_ = 0;
    demandUntilMs_ = 0;
    congestionUntilMs_ = 0;
    immediate_ = false;
    qualityStep_ = 0;
}

void PushFrameGeometryTable::remember(const QString &sessionId, const PushFrameGeometry &frame) {
    if (sessionId.isEmpty() || frame.frameId.isEmpty()) return;
    QMutexLocker locker(&mutex_);
    QVector<PushFrameGeometry> &history = bySession_[sessionId];
    // 重复登记同一个 id 时替换旧记录，避免同一帧占两个槽。
    for (int i = 0; i < history.size(); ++i) {
        if (history[i].frameId == frame.frameId) {
            history[i] = frame;
            return;
        }
    }
    history.prepend(frame);
    while (history.size() > kMaxPerSession) history.removeLast();
}

bool PushFrameGeometryTable::find(const QString &sessionId, const QString &frameId,
                                  const QString &layoutVersion, ScreenGeometry *geometry) const {
    if (frameId.isEmpty()) return false;
    QMutexLocker locker(&mutex_);
    const auto it = bySession_.constFind(sessionId);
    if (it == bySession_.constEnd()) return false;
    for (const PushFrameGeometry &frame : it.value()) {
        if (frame.frameId != frameId) continue;
        if (frame.layoutVersion != layoutVersion) return false;
        if (geometry) *geometry = frame.geometry;
        return true;
    }
    return false;
}

bool PushFrameGeometryTable::contains(const QString &sessionId, const QString &frameId) const {
    if (frameId.isEmpty()) return false;
    QMutexLocker locker(&mutex_);
    const auto it = bySession_.constFind(sessionId);
    if (it == bySession_.constEnd()) return false;
    for (const PushFrameGeometry &frame : it.value()) {
        if (frame.frameId == frameId) return true;
    }
    return false;
}

void PushFrameGeometryTable::forgetSession(const QString &sessionId) {
    QMutexLocker locker(&mutex_);
    bySession_.remove(sessionId);
}

void PushFrameGeometryTable::clearAll() {
    QMutexLocker locker(&mutex_);
    bySession_.clear();
}

int PushFrameGeometryTable::count(const QString &sessionId) const {
    QMutexLocker locker(&mutex_);
    return bySession_.value(sessionId).size();
}

bool pushThumbnailChanged(const QImage &previous, const QImage &current, double threshold) {
    if (current.isNull()) return false;
    if (previous.isNull() || previous.size() != current.size()) return true;
    const QImage before = previous.format() == QImage::Format_Grayscale8
        ? previous : previous.convertToFormat(QImage::Format_Grayscale8);
    const QImage after = current.format() == QImage::Format_Grayscale8
        ? current : current.convertToFormat(QImage::Format_Grayscale8);
    const int width = after.width();
    const int height = after.height();
    const int total = width * height;
    if (total <= 0 || before.width() != width || before.height() != height) return true;
    int changed = 0;
    for (int y = 0; y < height; ++y) {
        const uchar *a = before.constScanLine(y);
        const uchar *b = after.constScanLine(y);
        for (int x = 0; x < width; ++x) {
            if (qAbs(int(a[x]) - int(b[x])) > 18) ++changed;
        }
    }
    return static_cast<double>(changed) / static_cast<double>(total) > threshold;
}

}  // namespace yiuk::vision

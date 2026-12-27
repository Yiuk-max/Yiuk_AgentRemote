#pragma once

#include "screengrab.h"

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QString>
#include <QVector>

namespace yiuk::vision {

// 推流截图的调度器：不依赖 Qt 定时器，便于假时钟单测。
//
// 规则（对应 docs/screenshot-push-plan.md）：
//   * 画面有有效变化或处于需求窗口内：回到 T_min（默认 200ms = 5 fps）；
//   * 画面无变化：指数退避到 T_max（默认 1600ms），期间不编码不上传；
//   * 输入/操作事件与平台取图提示会立即触发一帧并打开需求窗口；
//   * 平台拒绝/拥塞时降质量并拉长间隔。
class PushScheduler {
public:
    struct Options {
        int minIntervalMs = 200;
        int maxIntervalMs = 1600;
        int demandWindowMs = 1500;
        int baseQuality = 70;
    };

    PushScheduler();
    explicit PushScheduler(const Options &options);

    // 是否到下一拍（含立即触发）。
    bool due(qint64 nowMs) const;
    // 一次抓取完成；changed 表示画面有有效变化。
    void notifyCaptured(qint64 nowMs, bool changed);
    // 输入/操作事件或平台取图需求：重置退避、打开需求窗口并立即抓一帧。
    void notifyInputEvent(qint64 nowMs);
    void notifyDemand(qint64 nowMs);
    bool demandActive(qint64 nowMs) const;
    // 抓屏失败（锁屏/UAC 等）：退避，不立即重试。
    void notifyFailure(qint64 nowMs);
    // 平台拒绝/积压：降质量并增大间隔。
    void notifyCongestion(qint64 nowMs);
    int quality() const;
    int currentIntervalMs() const;
    void reset();

private:
    Options options_;
    int backoffMs_ = 200;
    qint64 nextDueMs_ = 0;
    qint64 demandUntilMs_ = 0;
    qint64 congestionUntilMs_ = 0;
    bool immediate_ = false;
    int qualityStep_ = 0;
};

// 一帧推送截图的几何记录（不含像素，不会写盘）。
struct PushFrameGeometry {
    QString frameId;
    ScreenGeometry geometry;
    QString layoutVersion;
    qint64 takenAtMs = 0;
};

// 每个会话保留最近 N 帧推送几何，供 click / drag / move_mouse 换算坐标。
// 推流在 5 fps 下更新很快，所以允许使用最近窗口内的 id，而不是只认最新一帧。
class PushFrameGeometryTable {
public:
    static constexpr int kMaxPerSession = 32;

    void remember(const QString &sessionId, const PushFrameGeometry &frame);
    // layoutVersion 必须与当前桌面布局一致；查不到或布局变化返回 false。
    bool find(const QString &sessionId, const QString &frameId, const QString &layoutVersion,
              ScreenGeometry *geometry = nullptr) const;
    bool contains(const QString &sessionId, const QString &frameId) const;
    void forgetSession(const QString &sessionId);
    void clearAll();
    int count(const QString &sessionId) const;

private:
    mutable QMutex mutex_;
    QHash<QString, QVector<PushFrameGeometry>> bySession_;
};

// 抓屏推流的一次结果。encoded=false 表示画面无有效变化、未做 JPEG 编码。
struct PushCaptureResult {
    bool changed = false;
    bool encoded = false;
    QByteArray imageData;
    ScreenGeometry geometry;
    qint64 capturedAtMs = 0;
    int quality = 0;
    QString layoutVersion;
};

// 32x18 灰度缩略图的块级差分：低于阈值视为无意义变化（光标闪烁/时钟等）。
bool pushThumbnailChanged(const QImage &previous, const QImage &current, double threshold = 0.005);

}  // namespace yiuk::vision

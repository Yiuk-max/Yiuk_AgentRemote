#pragma once

#include <QObject>
#include <QString>

#include <atomic>
#include <functional>
#include <thread>

class QTimer;

// ClientWatchdog 提供两层自愈兜底：
//   1. 主线程事件循环心跳监测（独立 std::thread，连续 25s 无响应触发紧急自重启）；
//   2. 原生工作线程卡死兜底（由 NativeOperationDispatcher::workerStuck 触发）。
//
// 重启防风暴保护：5 分钟内最多自动重启 3 次，超限后仅记日志并停止自动重启；
// 支持 YIUK_DISABLE_AUTO_RESTART=1 环境变量（供调试/单测关闭）。
class ClientWatchdog final : public QObject {
    Q_OBJECT
public:
    static constexpr int kHeartbeatIntervalMs = 2000;
    static constexpr qint64 kMainThreadFreezeMs = 25000;
    static constexpr int kMaxAutoRestartsInWindow = 3;
    static constexpr qint64 kRestartWindowMs = 5 * 60 * 1000;

    explicit ClientWatchdog(QObject *parent = nullptr);
    ~ClientWatchdog() override;

    // 登记重启前清理回调（如释放单实例锁、停掉本机模式子进程）。
    // 注意：仅在主线程触发重启时调用；主线程已假死时直接走快速重启。
    void setBeforeRestartCallback(std::function<void()> callback);

    void start();
    void stop();

    // 触发一次自动重启（受 5 分钟 3 次防风暴限流约束）；返回 false 表示被限流或禁用。
    bool requestAutoRestart(const QString &reason);
    // 用户在托盘菜单手动触发重启（不受防风暴限流约束，重启后正常显示窗口）。
    bool requestManualRestart();

    // 写入诊断日志（<data>/watchdog.log），便于事后排查卡死原因。
    static void appendDiagnosticLog(const QString &event, const QString &detail);
    // 启动参数 --wait-pid <pid>：等待上一实例退出，避免单实例锁抢占。
    static void waitForPreviousProcess(qint64 pid, int timeoutMs = 5000);
    // 读取并检查是否允许一次自动重启（纯函数化封装，便于单测验证防风暴逻辑）。
    static bool consumeRestartQuota(const QString &stateFilePath, qint64 nowMs,
                                    int maxInWindow = kMaxAutoRestartsInWindow,
                                    qint64 windowMs = kRestartWindowMs);

signals:
    void restartSuppressed(const QString &reason);

private:
    void launchAndExit(const QString &reason, bool autoRestart, bool fromMainThread);
    void monitorLoop();

    QTimer *heartbeatTimer_ = nullptr;
    std::atomic<qint64> lastHeartbeatMs_{0};
    std::atomic_bool stop_{false};
    std::atomic_bool restarting_{false};
    std::thread monitorThread_;
    std::function<void()> beforeRestart_;
    QString executablePath_;
    QString dataRoot_;
};

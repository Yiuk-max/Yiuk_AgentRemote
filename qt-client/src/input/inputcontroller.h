#pragma once

#include <QPoint>
#include <QImage>
#include <QString>
#include <QVector>

#include <atomic>

namespace yiuk::input {

// 原生鼠标输入。与 scripts.go 里的 PowerShell 路径行为一致：
//   * 坐标已经是物理屏幕坐标（截图坐标由 VisionService::toScreenPoint 换算）；
//   * 鼠标键必须在任何路径上抬起（P4 的 drag 会用同一套 RAII）；
//   * 移动轨迹是**确定性**的：同样的参数得到同样的点序列，不加随机抖动。

// 当前前台窗口标题；拿不到时返回空字符串。
QString foregroundTitle();

// 期望标题与真实标题是否匹配：**子串**匹配、大小写不敏感；期望为空表示不校验。
// 纯函数（不碰系统 API），供单测固定语义，也供投递点与调用方共用同一份判断。
bool matchesForegroundTitle(const QString &actual, const QString &expected);

// 前台窗口断言（todo 27/38）：调用方（MCP 的 expect_window_title /
// expect_foreground_change）把"我以为现在的前台窗口"登记到**当前线程**上，
// 真正的校验发生在最底层的投递点（click / drag 里的 SendInput）之前——
// 只有那里才能保证"不匹配就一个事件都不发"，也才不会因为等设备门期间
// 前台被别的会话换掉而误判。
//
// 用法：在调用输入 API 的作用域里构造，析构时自动撤销。
class ForegroundExpectation final {
public:
    // expectedTitle 为空且 expectChange 为 false 时什么都不做（不校验）。
    ForegroundExpectation(const QString &expectedTitle, bool expectChange);
    ~ForegroundExpectation();
    ForegroundExpectation(const ForegroundExpectation &) = delete;
    ForegroundExpectation &operator=(const ForegroundExpectation &) = delete;

    bool active() const;          // 调用方给了 expect_*：断言生效
    bool expectChange() const;    // 调用方还要看"点完前台有没有变"
    bool checked() const;         // 投递点真的校验过（没走到投递点时为 false）
    bool tripped() const;         // 校验失败：一个输入事件都没发
    QString expectedTitle() const;
    QString actualTitle() const;  // 校验那一刻的前台标题

private:
    bool pushed_ = false;
};

// 投递点（click / drag）在发事件之前调用：断言不匹配就返回 false 并写 error。
// 没有登记断言时恒返回 true。会记录 checked / actualTitle 供调用方回报。
bool foregroundAllowsInput(QString *error);

// 一次按下/抬起的安全保证：析构时如果还按着，就补发抬起。
class ButtonGuard {
public:
    explicit ButtonGuard(const QString &button) : button_(button) {}
    ~ButtonGuard();
    ButtonGuard(const ButtonGuard &) = delete;
    ButtonGuard &operator=(const ButtonGuard &) = delete;
    void release();
    bool held() const { return held_; }

private:
    QString button_;
    bool held_ = true;
};

// 绝对定位并点击（含双击）；返回 false 表示 SendInput 被系统拒绝（锁屏/安全桌面），
// 或者当前线程上的前台断言不匹配（此时一个鼠标事件都不会发出）。
bool click(int screenX, int screenY, const QString &button, int count, const std::atomic_bool *cancelled,
           QString *error);

// 按住左键从起点拖到终点：移动 -> 按下 -> 等 holdMs -> 沿确定性路径移动 -> 抬起。
// 任何可处理路径（成功/取消/系统拒绝）都必须抬起按键，由 ButtonGuard 保证。
bool drag(int fromX, int fromY, int toX, int toY, int durationMs, int holdMs, const std::atomic_bool *cancelled,
          QString *error);

// 移动到目标点。durationMs <= 0 时瞬移；否则按确定性 ease-in-out 分步移动，
// 用于触发依赖中间 mousemove 的悬停菜单 / dock / tooltip。
bool move(int screenX, int screenY, int durationMs, const std::atomic_bool *cancelled, QString *error);

// 原生按键：按 modify→主键→反向抬起发送一轮 chord，再按 repeat/interval 重复。
// vks 是已经解析好的 VK 码数组（Go 侧 parseKeyChord 负责解析，这里不重复规则）。
// 任何可处理路径都保证不把按键留在按下状态；失败/取消时抬起已按下的键。
bool keys(const QVector<int> &vks, int repeat, int intervalMs, const std::atomic_bool *cancelled, QString *error);

// 原生文本输入：method=type 用 KEYEVENTF_UNICODE 逐 UTF-16 单元发送（换行 Shift+Enter，
// 与脚本语义一致）；method=paste 用剪贴板 Ctrl+V 并在结束后恢复原文本；press_enter 最后发 Enter。
// 与 keys 一样，任何 SendInput / 剪贴板动作之前都会先走前台窗口断言。
struct TextInputResult {
    bool sent = false;
    bool focusChecked = false;
    bool focusMismatch = false;
    bool valueReadable = false;
    bool valueVerified = false;
    bool focusChanged = false;
    QString focusName;
    QString focusRole;
    QString focusAutomationId;
    QString valueReadback;
};
bool typeText(const QString &text, const QString &method, bool pressEnter, const std::atomic_bool *cancelled,
              QString *error);
bool typeText(const QString &text, const QString &method, bool pressEnter, const QString &expectedFocusName,
              const QString &expectedAutomationId, const std::atomic_bool *cancelled,
              TextInputResult *result, QString *error);

// 把直线路径拆成 ease-in-out 的中间点（含起点与终点）。
// 纯函数：不碰系统 API，供测试验证端点、单调性与可复现性。
QVector<QPoint> buildPath(int fromX, int fromY, int toX, int toY, int durationMs);

// 采样点击点周围 192x108 的灰度（与原 PowerShell 判据同一块区域、同一判据）。
bool sampleRegion(int centerX, int centerY, QVector<uchar> *gray, QString *error);

// 可取消的等待：点击/移动后的 settle 等待期间取消也要立刻生效。返回 false 表示已取消。
bool waitCancellable(int milliseconds, const std::atomic_bool *cancelled);

struct ChangeMetrics {
    double diffRatio = 0;     // 平均差 / 255
    double changedRatio = 0;  // 变化 >= 24 灰阶的像素占比
};
ChangeMetrics compareSamples(const QVector<uchar> &before, const QVector<uchar> &after);
ChangeMetrics compareImages(const QImage &before, const QImage &after);

// 变化判据（与 Go 侧 desktop_state.go 保持一致）。
constexpr double kChangedPixelRatioThreshold = 0.002;
constexpr double kChangedMeanThreshold = 0.02;

}  // namespace yiuk::input

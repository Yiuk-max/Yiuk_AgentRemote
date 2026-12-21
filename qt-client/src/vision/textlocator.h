#pragma once

#include <atomic>
#include <QHash>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>

namespace yiuk::vision {

// 一条文本命中。rect 是**物理屏幕坐标**（Per-Monitor V2），
// 由 VisionService 换算成截图坐标后才会发给操作者。
struct TextMatch {
    QRect rect;
    QString name;
    QString controlType;
    // UI Automation 的 AutomationId（可能为空）。没有可访问名、只有 AutomationId 的控件
    // 也能按它命中，并把 AutomationId 当作显示名。
    QString automationId;
    QString source = QStringLiteral("uia");
    double score = 0;
    bool enabled = true;
    // 元素支持 InvokePattern：click_target 可以走 UIA 调用，不移动鼠标。
    bool invokable = false;
};

// 解析后的查询：把「搜索按钮」「Search button」「the Search button」这类口语说法
// 拆成可访问名 needle + 控件类型提示 controlTypeId（0 = 不限类型）。
struct ParsedTextQuery {
    QString needle;
    int controlTypeId = 0;
    bool roleStripped = false;
};

// 纯函数：解析口语查询。
//   * explicitControlType 是已知类型时以它为准，只有后缀与它一致才剥离；
//   * 未知的 explicitControlType 不在这里报错（findText 在遍历前拒绝）；
//   * 剥离后 needle 为空（例如只有「按钮」）时不剥离，保留原文。
ParsedTextQuery parseTextQuery(const QString &text, const QString &explicitControlType);

// 一个控件在匹配时用到的字段（给纯匹配函数与小预算遍历共用）。
struct TextElementInfo {
    QString name;
    QString automationId;
    QRect bounds;
    int controlTypeId = 0;
    bool enabled = true;
};

// 纯函数：按归一化后的 Name / AutomationId 打分；0 表示不命中。
// 优先级：Name 完全相同 1.0 / Name 包含 0.9 / AutomationId 相同 0.86 /
// AutomationId 包含 0.80。controlTypeId 非 0 时先按类型过滤。
double textElementMatchScore(const ParsedTextQuery &query, const TextElementInfo &element, bool exact);

struct TextQuery {
    QString text;
    // 定位来源：auto（默认：UIA 找不到再用 OCR）/ uia / ocr。OCR 读不出控件类型，
    // 所以 control_type 只会作用在 UIA 上。
    QString source = QStringLiteral("auto");
    // contains（默认）| exact；大小写与全半角差异都会被归一化掉。
    QString match = QStringLiteral("contains");
    // 可选：按控件类型过滤（"Button" / "Edit" / ...，大小写不敏感）。
    QString controlType;
    // 可选：只在这个矩形内查找（物理屏幕坐标，空 = 全屏）。
    QRect region;
    int limit = 5;
    // 硬上限：不允许无界全树遍历（P0 实测 Edge 746 节点 35ms，5000 节点够用且可控）。
    int maxNodes = 5000;
    // 遍历时间预算：超限就带着已有结果返回，并标记 truncated。
    int timeBudgetMs = 300;
};

struct TextSearchOutcome {
    QVector<TextMatch> matches;
    bool truncated = false;
    int visitedNodes = 0;
    int elapsedMs = 0;
};

// 归一化：全角转半角、去掉所有空白（OCR 的中文结果字间带空格）、统一小写。
// contains / exact 都在归一化后的文本上比较，避免"收藏"与"收 藏"、"Save"与"save"失配。
QString normalizeText(const QString &value);

// 控件类型 id -> 名称（只覆盖常见类型，未知返回空）。
QString controlTypeName(int controlTypeId);
// 名称 -> 控件类型 id；未知返回 0。
int controlTypeId(const QString &name);

// 前台窗口里"附近可用的名字"：给 NOT_FOUND 的现场用。
//
// 场景：调用方用占位符/可见文字当 text，而真实的可访问名不一样（实测 Edge 地址栏的
// 可访问名是「地址和搜索栏」，占位符是「搜索或输入 Web 地址」），这时把区域里实际存在的
// 可访问名回给 Agent，它就能换对参数重试，而不是盲猜。
//
// region 为物理屏幕坐标（空 = 全屏）；返回最多 maxNames 个去重后的名字，
// 有 region 时按到其中心的距离排序。UIA 不可用时返回空列表（不报错，现场信息本来就是尽力而为）。
QStringList nearbyAccessibleNames(const QRect &region, int maxNames = 5);

// 在前台窗口的控件树里按文本查找（UIA，控制视图）。
// 失败写 code：INVALID_ARGUMENT / UIA_UNAVAILABLE（锁屏、无前台窗口、COM 不可用）。
bool findText(const TextQuery &query, TextSearchOutcome *outcome, QString *code, QString *message);

// UIA 元素动作的结果（仅在未投递且模式不可用时允许原有坐标路径）。
enum class InvokeOutcome {
    Invoked,             // InvokePattern.Invoke() 成功
    PatternUnavailable,  // 元素不支持 InvokePattern，尚未发出动作
    Unconfirmed,         // 已调用 Invoke，结果不确定；不得再次点击
    Cancelled,
    Stale,               // 前台窗口已变，或目标元素不在当前前台树里
    UiaUnavailable,      // UIA 初始化或遍历失败
};

// 对 findText 命中的 UIA 元素执行 InvokePattern.Invoke()（不移动鼠标、不发送 SendInput）。
//
// 会在当前前台窗口的控制树里**重新定位同一个元素**（同名/同 AutomationId + 同包围盒），
// 目标过期、取消或投递结果不确定时拒绝坐标补点。
InvokeOutcome invokeTextMatch(const TextMatch &target, QString *message = nullptr,
                              const std::atomic_bool *cancelled = nullptr);

}  // namespace yiuk::vision

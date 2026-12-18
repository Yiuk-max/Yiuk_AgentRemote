#include "failure.h"
#include "textlocator.h"

#include <QElapsedTimer>
#include <QPair>
#include <QSet>

#include <algorithm>
#include <functional>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>

namespace yiuk::vision {

namespace {

// 每个 worker 线程自己 CoInitializeEx，离开作用域就 CoUninitialize；
// UIA 用 MTA 就够（探针里也是这个用法），不需要消息泵。
//
// 注意 RPC_E_CHANGED_MODE：调用线程已经用别的 apartment 初始化过 COM（典型是 Qt 主线程
// 被 OleInitialize 拉成 STA）。这种情况下 CoInitializeEx 失败但 COM **是**可用的，
// UIA 在 STA 线程里照样能当客户端用；把它当“COM 不可用”会让 find/click_target
// 在主线程里直接降级成 UIA_UNAVAILABLE。只在自己初始化成功时才配对 Uninitialize。
struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool owns = SUCCEEDED(result);
    bool usable() const { return owns || result == RPC_E_CHANGED_MODE; }
    ~ComScope() {
        if (owns) CoUninitialize();
    }
};

// 最小的 COM 指针 RAII：任何提前返回都不漏 Release。
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    explicit ComPtr(T *value) : pointer_(value) {}
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr &) = delete;
    ComPtr &operator=(const ComPtr &) = delete;

    T *get() const { return pointer_; }
    T *operator->() const { return pointer_; }
    explicit operator bool() const { return pointer_ != nullptr; }
    void reset(T *value = nullptr) {
        if (pointer_ != nullptr) pointer_->Release();
        pointer_ = value;
    }
    // 只用于 GetElement/GetCurrent* 这类通过输出参数返回新引用（已 AddRef）的接口。
    T **out() {
        reset();
        return &pointer_;
    }

private:
    T *pointer_ = nullptr;
};

QString takeBstr(BSTR value) {
    if (value == nullptr) return QString();
    const QString text = QString::fromWCharArray(value, static_cast<int>(SysStringLen(value)));
    SysFreeString(value);
    return text;
}

const QHash<int, QString> &controlTypeTable() {
    static const QHash<int, QString> table{
        {static_cast<int>(UIA_ButtonControlTypeId), QStringLiteral("Button")},
        {static_cast<int>(UIA_CalendarControlTypeId), QStringLiteral("Calendar")},
        {static_cast<int>(UIA_CheckBoxControlTypeId), QStringLiteral("CheckBox")},
        {static_cast<int>(UIA_ComboBoxControlTypeId), QStringLiteral("ComboBox")},
        {static_cast<int>(UIA_EditControlTypeId), QStringLiteral("Edit")},
        {static_cast<int>(UIA_HyperlinkControlTypeId), QStringLiteral("Hyperlink")},
        {static_cast<int>(UIA_ImageControlTypeId), QStringLiteral("Image")},
        {static_cast<int>(UIA_ListItemControlTypeId), QStringLiteral("ListItem")},
        {static_cast<int>(UIA_ListControlTypeId), QStringLiteral("List")},
        {static_cast<int>(UIA_MenuBarControlTypeId), QStringLiteral("MenuBar")},
        {static_cast<int>(UIA_MenuItemControlTypeId), QStringLiteral("MenuItem")},
        {static_cast<int>(UIA_MenuControlTypeId), QStringLiteral("Menu")},
        {static_cast<int>(UIA_ProgressBarControlTypeId), QStringLiteral("ProgressBar")},
        {static_cast<int>(UIA_RadioButtonControlTypeId), QStringLiteral("RadioButton")},
        {static_cast<int>(UIA_ScrollBarControlTypeId), QStringLiteral("ScrollBar")},
        {static_cast<int>(UIA_SliderControlTypeId), QStringLiteral("Slider")},
        {static_cast<int>(UIA_SpinnerControlTypeId), QStringLiteral("Spinner")},
        {static_cast<int>(UIA_StatusBarControlTypeId), QStringLiteral("StatusBar")},
        {static_cast<int>(UIA_TabItemControlTypeId), QStringLiteral("TabItem")},
        {static_cast<int>(UIA_TabControlTypeId), QStringLiteral("Tab")},
        {static_cast<int>(UIA_TextControlTypeId), QStringLiteral("Text")},
        {static_cast<int>(UIA_ToolBarControlTypeId), QStringLiteral("ToolBar")},
        {static_cast<int>(UIA_ToolTipControlTypeId), QStringLiteral("ToolTip")},
        {static_cast<int>(UIA_TreeItemControlTypeId), QStringLiteral("TreeItem")},
        {static_cast<int>(UIA_TreeControlTypeId), QStringLiteral("Tree")},
        {static_cast<int>(UIA_CustomControlTypeId), QStringLiteral("Custom")},
        {static_cast<int>(UIA_GroupControlTypeId), QStringLiteral("Group")},
        {static_cast<int>(UIA_ThumbControlTypeId), QStringLiteral("Thumb")},
        {static_cast<int>(UIA_DataGridControlTypeId), QStringLiteral("DataGrid")},
        {static_cast<int>(UIA_DataItemControlTypeId), QStringLiteral("DataItem")},
        {static_cast<int>(UIA_DocumentControlTypeId), QStringLiteral("Document")},
        {static_cast<int>(UIA_SplitButtonControlTypeId), QStringLiteral("SplitButton")},
        {static_cast<int>(UIA_WindowControlTypeId), QStringLiteral("Window")},
        {static_cast<int>(UIA_PaneControlTypeId), QStringLiteral("Pane")},
        {static_cast<int>(UIA_HeaderControlTypeId), QStringLiteral("Header")},
        {static_cast<int>(UIA_HeaderItemControlTypeId), QStringLiteral("HeaderItem")},
        {static_cast<int>(UIA_TableControlTypeId), QStringLiteral("Table")},
        {static_cast<int>(UIA_TitleBarControlTypeId), QStringLiteral("TitleBar")},
        {static_cast<int>(UIA_SeparatorControlTypeId), QStringLiteral("Separator")},
    };
    return table;
}

// 口语查询的角色后缀表。长后缀优先（"单选按钮" 必须在 "按钮" 前匹配）。
// 中英文共用同一套 UIA 控件类型；Windows 的开关/Toggle 控件类别仍是 Button。
struct RoleSuffix {
    QString suffix;
    int controlTypeId = 0;
};

const QVector<RoleSuffix> &roleSuffixes() {
    static const QVector<RoleSuffix> suffixes = []() {
        QVector<RoleSuffix> list{
            {QStringLiteral("单选按钮"), static_cast<int>(UIA_RadioButtonControlTypeId)},
            {QStringLiteral("单选框"), static_cast<int>(UIA_RadioButtonControlTypeId)},
            {QStringLiteral("复选框"), static_cast<int>(UIA_CheckBoxControlTypeId)},
            {QStringLiteral("勾选框"), static_cast<int>(UIA_CheckBoxControlTypeId)},
            {QStringLiteral("输入框"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("文本框"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("编辑框"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("标签页"), static_cast<int>(UIA_TabItemControlTypeId)},
            {QStringLiteral("选项卡"), static_cast<int>(UIA_TabItemControlTypeId)},
            {QStringLiteral("组合框"), static_cast<int>(UIA_ComboBoxControlTypeId)},
            {QStringLiteral("下拉框"), static_cast<int>(UIA_ComboBoxControlTypeId)},
            {QStringLiteral("菜单项"), static_cast<int>(UIA_MenuItemControlTypeId)},
            {QStringLiteral("列表项"), static_cast<int>(UIA_ListItemControlTypeId)},
            {QStringLiteral("超链接"), static_cast<int>(UIA_HyperlinkControlTypeId)},
            {QStringLiteral("radiobutton"), static_cast<int>(UIA_RadioButtonControlTypeId)},
            {QStringLiteral("radio button"), static_cast<int>(UIA_RadioButtonControlTypeId)},
            {QStringLiteral("check box"), static_cast<int>(UIA_CheckBoxControlTypeId)},
            {QStringLiteral("combo box"), static_cast<int>(UIA_ComboBoxControlTypeId)},
            {QStringLiteral("text box"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("text field"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("list item"), static_cast<int>(UIA_ListItemControlTypeId)},
            {QStringLiteral("menu item"), static_cast<int>(UIA_MenuItemControlTypeId)},
            {QStringLiteral("checkbox"), static_cast<int>(UIA_CheckBoxControlTypeId)},
            {QStringLiteral("tickbox"), static_cast<int>(UIA_CheckBoxControlTypeId)},
            {QStringLiteral("textbox"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("editbox"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("combobox"), static_cast<int>(UIA_ComboBoxControlTypeId)},
            {QStringLiteral("dropdown"), static_cast<int>(UIA_ComboBoxControlTypeId)},
            {QStringLiteral("hyperlink"), static_cast<int>(UIA_HyperlinkControlTypeId)},
            {QStringLiteral("listitem"), static_cast<int>(UIA_ListItemControlTypeId)},
            {QStringLiteral("menuitem"), static_cast<int>(UIA_MenuItemControlTypeId)},
            {QStringLiteral("tabitem"), static_cast<int>(UIA_TabItemControlTypeId)},
            {QStringLiteral("图片"), static_cast<int>(UIA_ImageControlTypeId)},
            {QStringLiteral("图像"), static_cast<int>(UIA_ImageControlTypeId)},
            {QStringLiteral("图标"), static_cast<int>(UIA_ImageControlTypeId)},
            {QStringLiteral("按钮"), static_cast<int>(UIA_ButtonControlTypeId)},
            {QStringLiteral("按键"), static_cast<int>(UIA_ButtonControlTypeId)},
            {QStringLiteral("开关"), static_cast<int>(UIA_ButtonControlTypeId)},
            {QStringLiteral("链接"), static_cast<int>(UIA_HyperlinkControlTypeId)},
            {QStringLiteral("菜单"), static_cast<int>(UIA_MenuItemControlTypeId)},
            {QStringLiteral("文本"), static_cast<int>(UIA_TextControlTypeId)},
            {QStringLiteral("文字"), static_cast<int>(UIA_TextControlTypeId)},
            {QStringLiteral("button"), static_cast<int>(UIA_ButtonControlTypeId)},
            {QStringLiteral("link"), static_cast<int>(UIA_HyperlinkControlTypeId)},
            {QStringLiteral("edit"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("input"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("field"), static_cast<int>(UIA_EditControlTypeId)},
            {QStringLiteral("radio"), static_cast<int>(UIA_RadioButtonControlTypeId)},
            {QStringLiteral("switch"), static_cast<int>(UIA_ButtonControlTypeId)},
            {QStringLiteral("image"), static_cast<int>(UIA_ImageControlTypeId)},
            {QStringLiteral("icon"), static_cast<int>(UIA_ImageControlTypeId)},
            {QStringLiteral("label"), static_cast<int>(UIA_TextControlTypeId)},
            {QStringLiteral("text"), static_cast<int>(UIA_TextControlTypeId)},
            {QStringLiteral("btn"), static_cast<int>(UIA_ButtonControlTypeId)},
            {QStringLiteral("tab"), static_cast<int>(UIA_TabItemControlTypeId)},
        };
        std::stable_sort(list.begin(), list.end(), [](const RoleSuffix &a, const RoleSuffix &b) {
            return a.suffix.size() > b.suffix.size();
        });
        return list;
    }();
    return suffixes;
}

QString foregroundTitle() {
    const HWND window = GetForegroundWindow();
    if (window == nullptr) return QString();
    wchar_t buffer[512] = {};
    const int length = GetWindowTextW(window, buffer, static_cast<int>(sizeof(buffer) / sizeof(buffer[0])));
    return length > 0 ? QString::fromWCharArray(buffer, length) : QString();
}

bool supportsInvoke(IUIAutomationElement *element) {
    if (element == nullptr) return false;
    IUnknown *raw = nullptr;
    if (FAILED(element->GetCurrentPattern(UIA_InvokePatternId, &raw)) || raw == nullptr) return false;
    IUIAutomationInvokePattern *invoke = nullptr;
    const HRESULT hr =
        raw->QueryInterface(__uuidof(IUIAutomationInvokePattern), reinterpret_cast<void **>(&invoke));
    raw->Release();
    if (FAILED(hr) || invoke == nullptr) return false;
    invoke->Release();
    return true;
}

// 拿到可用的 InvokePattern；没有就返回 nullptr（调用方负责 Release）。
IUIAutomationInvokePattern *invokePattern(IUIAutomationElement *element) {
    if (element == nullptr) return nullptr;
    IUnknown *raw = nullptr;
    if (FAILED(element->GetCurrentPattern(UIA_InvokePatternId, &raw)) || raw == nullptr) return nullptr;
    IUIAutomationInvokePattern *invoke = nullptr;
    const HRESULT hr =
        raw->QueryInterface(__uuidof(IUIAutomationInvokePattern), reinterpret_cast<void **>(&invoke));
    raw->Release();
    if (FAILED(hr) || invoke == nullptr) return nullptr;
    return invoke;
}

}  // namespace

QString normalizeText(const QString &value) {
    QString out;
    out.reserve(value.size());
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        // 全角 ASCII（！..～）与全角空格 -> 半角；CJK 字符本身不动。
        if (code >= 0xFF01 && code <= 0xFF5E) {
            out += QChar(static_cast<ushort>(code - 0xFEE0));
            continue;
        }
        if (code == 0x3000) continue;         // 全角空格
        if (ch.isSpace()) continue;           // 去空白：OCR 的"收 藏"与"收藏"要能匹配
        out += ch;
    }
    return out.toCaseFolded();
}

QString controlTypeName(int controlTypeId) {
    return controlTypeTable().value(controlTypeId);
}

int controlTypeId(const QString &name) {
    if (name.isEmpty()) return 0;
    const QString wanted = name.trimmed().toLower();
    for (auto it = controlTypeTable().constBegin(); it != controlTypeTable().constEnd(); ++it) {
        if (it.value().toLower() == wanted) return it.key();
    }
    return 0;
}

ParsedTextQuery parseTextQuery(const QString &text, const QString &explicitControlType) {
    ParsedTextQuery parsed;
    const QString trimmed = text.trimmed();
    parsed.needle = trimmed;
    parsed.controlTypeId = controlTypeId(explicitControlType);
    const bool hasExplicit = !explicitControlType.trimmed().isEmpty() && parsed.controlTypeId != 0;

    const QString lower = trimmed.toLower();
    // 整句就是角色名（「按钮」「单选按钮」「button」）时不剥离：那多半是控件本身的可见文字。
    for (const RoleSuffix &entry : roleSuffixes()) {
        if (lower == entry.suffix) return parsed;
    }
    for (const RoleSuffix &entry : roleSuffixes()) {
        const QString &suffix = entry.suffix;
        const bool ascii = suffix.at(0).unicode() < 128;
        int cut = -1;
        if (ascii) {
            // 英文后缀必须是一个独立词（前面有空白），避免把 "buttonize" 当按钮。
            if (lower.size() > suffix.size() && lower.endsWith(suffix)) {
                const int before = lower.size() - suffix.size() - 1;
                if (before >= 0 && lower.at(before).isSpace()) cut = before;
            }
        } else {
            if (lower.size() > suffix.size() && lower.endsWith(suffix)) cut = lower.size() - suffix.size();
        }
        if (cut < 0) continue;
        // 显式类型与后缀不一致时不剥离，避免把「编辑按钮」当 Edit 搜。
        if (hasExplicit && parsed.controlTypeId != entry.controlTypeId) continue;
        QString candidate = trimmed.left(cut).trimmed();
        static const QString article = QStringLiteral("the ");
        if (ascii && candidate.toLower().startsWith(article)) candidate = candidate.mid(article.size()).trimmed();
        if (candidate.isEmpty()) continue;
        parsed.needle = candidate;
        if (!hasExplicit) parsed.controlTypeId = entry.controlTypeId;
        parsed.roleStripped = true;
        break;
    }
    return parsed;
}

double textElementMatchScore(const ParsedTextQuery &query, const TextElementInfo &element, bool exact) {
    if (query.controlTypeId != 0 && element.controlTypeId != query.controlTypeId) return 0;
    const QString needle = normalizeText(query.needle);
    if (needle.isEmpty()) return 0;
    const QString name = normalizeText(element.name);
    if (!name.isEmpty()) {
        if (name == needle) return 1.0;
        if (!exact && name.contains(needle)) return 0.9;
    }
    const QString automationId = normalizeText(element.automationId);
    if (!automationId.isEmpty()) {
        if (automationId == needle) return 0.86;
        if (!exact && automationId.contains(needle)) return 0.80;
    }
    return 0;
}

// 在前台窗口的控制视图里遍历"可见、有名字或 AutomationId、落在 region 内"的元素，
// 把每个元素交给 accept。返回 false 表示丢掉这个元素（继续遍历）。
//
// 返回 false 表示遍历本身失败（COM/UIA 不可用、没有前台窗口、FindAll 失败），code/message 已写好；
// 节点/时间预算用尽时正常返回，并把 truncated 置真。
//
// 读的字段来自 Claude/Opensky 的 Windows UIA 清单：Name、ControlType、AutomationId、
// BoundingRectangle（物理屏幕坐标）、IsEnabled、IsOffscreen（+ IsPassword 直接跳过，
// 避免把密码框内容当可访问名回给操作者）。
namespace {

using ControlVisitor = std::function<bool(IUIAutomationElement *element, const TextElementInfo &info)>;

bool forSelectedControls(const QRect &region, int maxNodes, int timeBudgetMs, const ControlVisitor &accept,
                         int *visitedOut, bool *truncatedOut, int *elapsedMsOut, QString *code, QString *message) {
    ComScope com;
    if (!com.usable())
        return failWith(code, message, QStringLiteral("UIA_UNAVAILABLE"),
                        QStringLiteral("UIA 初始化失败（COM 不可用），可能处于受限会话"));

    ComPtr<IUIAutomation> automation;
    const HRESULT created = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                             __uuidof(IUIAutomation),
                                             reinterpret_cast<void **>(automation.out()));
    if (FAILED(created) || !automation)
        return failWith(code, message, QStringLiteral("UIA_UNAVAILABLE"), QStringLiteral("无法创建 UIA 实例"));

    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr)
        return failWith(code, message, QStringLiteral("UIA_UNAVAILABLE"),
                        QStringLiteral("没有前台窗口（桌面可能已锁定）"));

    ComPtr<IUIAutomationElement> root;
    if (FAILED(automation->ElementFromHandle(foreground, root.out())) || !root)
        return failWith(code, message, QStringLiteral("UIA_UNAVAILABLE"),
                        QStringLiteral("无法读取前台窗口 %1 的控件树").arg(foregroundTitle()));

    // 控制视图：比原始树小得多（P0 实测 Edge 746 节点），仍足够覆盖常见控件。
    ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation->get_ControlViewCondition(condition.out())) || !condition)
        return failWith(code, message, QStringLiteral("UIA_UNAVAILABLE"), QStringLiteral("无法获取 UIA 控制视图条件"));

    QElapsedTimer timer;
    timer.start();
    ComPtr<IUIAutomationElementArray> array;
    const HRESULT found = root->FindAll(TreeScope_Descendants, condition.get(), array.out());
    if (FAILED(found) || !array)
        return failWith(code, message, QStringLiteral("UIA_UNAVAILABLE"), QStringLiteral("UIA 遍历前台窗口失败"));

    int length = 0;
    array->get_Length(&length);
    const int budgetNodes = std::max(1, maxNodes);
    const int budgetMs = std::max(1, timeBudgetMs);
    int visited = 0;
    bool truncated = false;
    for (int i = 0; i < length; ++i) {
        if (visited >= budgetNodes || timer.elapsed() > budgetMs) {
            truncated = true;
            break;
        }
        ComPtr<IUIAutomationElement> element;
        if (FAILED(array->GetElement(i, element.out())) || !element) continue;
        ++visited;

        BOOL offscreen = FALSE;
        element->get_CurrentIsOffscreen(&offscreen);
        if (offscreen) continue;
        BOOL password = FALSE;
        element->get_CurrentIsPassword(&password);
        if (password) continue;

        BSTR rawName = nullptr;
        element->get_CurrentName(&rawName);
        const QString elementName = takeBstr(rawName);
        BSTR rawAutomationId = nullptr;
        element->get_CurrentAutomationId(&rawAutomationId);
        const QString automationId = takeBstr(rawAutomationId);
        if (elementName.isEmpty() && automationId.isEmpty()) continue;

        CONTROLTYPEID typeId = 0;
        element->get_CurrentControlType(&typeId);
        BOOL enabled = TRUE;
        element->get_CurrentIsEnabled(&enabled);
        RECT rect{};
        element->get_CurrentBoundingRectangle(&rect);

        const QRect bounds(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
        if (bounds.width() <= 0 || bounds.height() <= 0) continue;
        if (!region.isNull() && !region.intersects(bounds)) continue;

        TextElementInfo info;
        info.name = elementName;
        info.automationId = automationId;
        info.bounds = bounds;
        info.controlTypeId = static_cast<int>(typeId);
        info.enabled = enabled != FALSE;
        accept(element.get(), info);
    }

    if (visitedOut) *visitedOut = visited;
    if (truncatedOut) *truncatedOut = truncated;
    if (elapsedMsOut) *elapsedMsOut = static_cast<int>(timer.elapsed());
    return true;
}

}  // namespace

QStringList nearbyAccessibleNames(const QRect &region, int maxNames) {
    QStringList names;
    if (maxNames <= 0) return names;

    struct Entry {
        QString name;
        QRect bounds;
    };
    QVector<Entry> entries;
    QSet<QString> seen;

    int visited = 0;
    bool truncated = false;
    int elapsedMs = 0;
    QString code;
    QString message;
    // 预算比正常查找大一点（遍历要看完才有"附近"的概念），但仍然有界。
    const bool walked = forSelectedControls(
        region, 1500, 250,
        [&](IUIAutomationElement *, const TextElementInfo &info) {
            if (info.name.isEmpty()) return false;
            const QString key = normalizeText(info.name);
            if (key.isEmpty() || seen.contains(key)) return false;
            seen.insert(key);
            entries.append(Entry{info.name, info.bounds});
            return true;
        },
        &visited, &truncated, &elapsedMs, &code, &message);
    if (!walked || entries.isEmpty()) return names;

    // 有 region 就按到 region 中心的距离排；没有就用遍历顺序（阅读顺序≈树顺序）。
    if (!region.isNull()) {
        const QPoint center = region.center();
        std::stable_sort(entries.begin(), entries.end(), [&center](const Entry &a, const Entry &b) {
            const auto distance = [&center](const QRect &rect) {
                const QPoint delta = rect.center() - center;
                return delta.x() * delta.x() + delta.y() * delta.y();
            };
            return distance(a.bounds) < distance(b.bounds);
        });
    }
    for (const Entry &entry : entries) {
        if (names.size() >= maxNames) break;
        names.append(entry.name);
    }
    return names;
}

bool findText(const TextQuery &query, TextSearchOutcome *outcome, QString *code, QString *message) {
    if (outcome == nullptr)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"), QStringLiteral("outcome 为空"));
    *outcome = TextSearchOutcome{};

    const bool rawNeedleEmpty = normalizeText(query.text).isEmpty();
    if (rawNeedleEmpty)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                        QStringLiteral("text 不能为空（归一化后没有内容）"));
    if (!query.controlType.trimmed().isEmpty() && controlTypeId(query.controlType) == 0)
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                        QStringLiteral("未知的 control_type：%1").arg(query.controlType));

    const ParsedTextQuery parsed = parseTextQuery(query.text, query.controlType);
    const QString needle = normalizeText(parsed.needle);
    if (needle.isEmpty())
        return failWith(code, message, QStringLiteral("INVALID_ARGUMENT"),
                        QStringLiteral("text 不能为空（归一化后没有内容）"));
    const bool exact = query.match.compare(QLatin1String("exact"), Qt::CaseInsensitive) == 0;
    const int limit = std::max(1, query.limit);

    int visited = 0;
    bool truncated = false;
    int elapsedMs = 0;
    QVector<TextMatch> hits;
    const bool walked = forSelectedControls(
        query.region, query.maxNodes, query.timeBudgetMs,
        [&](IUIAutomationElement *element, const TextElementInfo &info) {
            const double score = textElementMatchScore(parsed, info, exact);
            if (score <= 0) return false;
            TextMatch hit;
            hit.rect = info.bounds;
            hit.name = info.name.isEmpty() ? info.automationId : info.name;
            hit.controlType = controlTypeName(info.controlTypeId);
            hit.automationId = info.automationId;
            hit.enabled = info.enabled;
            hit.invokable = info.enabled && supportsInvoke(element);
            hit.score = score;
            hits.append(hit);
            return true;
        },
        &visited, &truncated, &elapsedMs, code, message);
    if (!walked) return false;

    // 阅读顺序：先上后下、再左到右；截断前必须先把歧义判完。
    std::stable_sort(hits.begin(), hits.end(), [](const TextMatch &a, const TextMatch &b) {
        if (a.rect.top() != b.rect.top()) return a.rect.top() < b.rect.top();
        return a.rect.left() < b.rect.left();
    });
    if (hits.size() > limit) {
        hits.resize(limit);
        truncated = true;
    }

    outcome->matches = hits;
    outcome->truncated = truncated;
    outcome->visitedNodes = visited;
    outcome->elapsedMs = elapsedMs;
    return true;
}

InvokeOutcome invokeTextMatch(const TextMatch &target, QString *message) {
    ComScope com;
    if (!com.usable()) {
        if (message) *message = QStringLiteral("UIA 初始化失败（COM 不可用）");
        return InvokeOutcome::UiaUnavailable;
    }

    ComPtr<IUIAutomation> automation;
    const HRESULT created = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                             __uuidof(IUIAutomation),
                                             reinterpret_cast<void **>(automation.out()));
    if (FAILED(created) || !automation) {
        if (message) *message = QStringLiteral("无法创建 UIA 实例");
        return InvokeOutcome::UiaUnavailable;
    }

    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) {
        if (message) *message = QStringLiteral("没有前台窗口");
        return InvokeOutcome::UiaUnavailable;
    }
    ComPtr<IUIAutomationElement> root;
    if (FAILED(automation->ElementFromHandle(foreground, root.out())) || !root) {
        if (message) *message = QStringLiteral("无法读取前台窗口的控件树");
        return InvokeOutcome::UiaUnavailable;
    }
    ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation->get_ControlViewCondition(condition.out())) || !condition) {
        if (message) *message = QStringLiteral("无法获取 UIA 控制视图条件");
        return InvokeOutcome::UiaUnavailable;
    }
    ComPtr<IUIAutomationElementArray> array;
    if (FAILED(root->FindAll(TreeScope_Descendants, condition.get(), array.out())) || !array) {
        if (message) *message = QStringLiteral("UIA 遍历前台窗口失败");
        return InvokeOutcome::UiaUnavailable;
    }

    const QString targetName = normalizeText(target.name);
    const QString targetAutomationId = normalizeText(target.automationId);
    const QString targetType = target.controlType.trimmed().toLower();
    const auto sameRect = [](const QRect &a, const QRect &b) {
        return qAbs(a.left() - b.left()) <= 1 && qAbs(a.top() - b.top()) <= 1 &&
               qAbs(a.width() - b.width()) <= 1 && qAbs(a.height() - b.height()) <= 1;
    };

    int length = 0;
    array->get_Length(&length);
    QElapsedTimer timer;
    timer.start();
    bool sawMatch = false;
    int visited = 0;
    for (int i = 0; i < length && visited < 5000 && timer.elapsed() <= 300; ++i) {
        ComPtr<IUIAutomationElement> element;
        if (FAILED(array->GetElement(i, element.out())) || !element) continue;
        ++visited;

        BOOL offscreen = FALSE;
        element->get_CurrentIsOffscreen(&offscreen);
        if (offscreen) continue;
        BOOL password = FALSE;
        element->get_CurrentIsPassword(&password);
        if (password) continue;

        BSTR rawName = nullptr;
        element->get_CurrentName(&rawName);
        const QString name = takeBstr(rawName);
        BSTR rawAutomationId = nullptr;
        element->get_CurrentAutomationId(&rawAutomationId);
        const QString automationId = takeBstr(rawAutomationId);
        if (name.isEmpty() && automationId.isEmpty()) continue;

        CONTROLTYPEID typeId = 0;
        element->get_CurrentControlType(&typeId);
        RECT rect{};
        element->get_CurrentBoundingRectangle(&rect);
        const QRect bounds(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
        if (bounds.width() <= 0 || bounds.height() <= 0) continue;

        const QString nameNorm = normalizeText(name);
        const QString idNorm = normalizeText(automationId);
        const bool nameMatches = !nameNorm.isEmpty() && nameNorm == targetName;
        const bool idMatches = !idNorm.isEmpty() &&
                               ((idNorm == targetAutomationId && !targetAutomationId.isEmpty()) ||
                                (nameNorm.isEmpty() && idNorm == targetName));
        if (!nameMatches && !idMatches) continue;
        if (!targetType.isEmpty() && controlTypeName(static_cast<int>(typeId)).toLower() != targetType)
            continue;
        if (!sameRect(bounds, target.rect)) continue;

        sawMatch = true;
        BOOL enabled = TRUE;
        element->get_CurrentIsEnabled(&enabled);
        if (!enabled) {
            if (message) *message = QStringLiteral("目标元素已禁用");
            return InvokeOutcome::PatternUnavailable;
        }
        ComPtr<IUIAutomationInvokePattern> invoke(invokePattern(element.get()));
        if (!invoke) {
            if (message) *message = QStringLiteral("目标元素不支持 InvokePattern");
            return InvokeOutcome::PatternUnavailable;
        }
        if (GetForegroundWindow() != foreground) {
            if (message) *message = QStringLiteral("前台窗口已变化");
            return InvokeOutcome::Stale;
        }
        const HRESULT invoked = invoke->Invoke();
        if (FAILED(invoked)) {
            if (message) *message = QStringLiteral("InvokePattern.Invoke() 返回失败");
            return InvokeOutcome::PatternUnavailable;
        }
        return InvokeOutcome::Invoked;
    }

    if (message) *message = sawMatch ? QStringLiteral("目标元素已变化") : QStringLiteral("目标元素已不在前台窗口");
    return InvokeOutcome::Stale;
}

}  // namespace yiuk::vision

#include "windowcontrols.h"
#include "autodismiss.h"
#include "windowimage.h"

#include "failure.h"
#include "framework.h"
#include "textlocator.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>
#include <QThread>
#include <QSet>
#include <QHash>

#include "uiacom.h"

namespace yiuk::vision {
namespace {
using namespace uia;

constexpr int maxNodes = 5000;
constexpr int maxRowBytes = 21 * 1024; // Leave room for diff, metadata and the native envelope.
const QRegularExpression snapshotPattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));

bool cancelledNow(const std::atomic_bool *flag) { return flag && flag->load(); }

bool validKeys(const QJsonObject &args, const QStringList &allowed) {
    for (auto i = args.begin(); i != args.end(); ++i)
        if (!allowed.contains(i.key())) return false;
    return true;
}

// A visible top-level HWND must still belong to the same process instance. No activation,
// restoration, foreground substitution, or access from a locked/non-input desktop.
quint64 windowOwner(HWND window, DWORD pid, bool allowMinimized = false) {
    DWORD owner = 0;
    if (!IsWindowVisible(window) || (!allowMinimized && IsIconic(window)) || GetAncestor(window, GA_ROOT) != window ||
        !GetWindowThreadProcessId(window, &owner) || owner != pid) return 0;
    BOOL input = FALSE;
    if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO,
                                   &input, sizeof(input), nullptr) || !input) return 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return 0;
    FILETIME start{}, exit{}, kernel{}, user{};
    const BOOL ok = GetProcessTimes(process, &start, &exit, &kernel, &user);
    CloseHandle(process);
    return ok ? (quint64(start.dwHighDateTime) << 32) | start.dwLowDateTime : 0;
}

QByteArray runtimeId(IUIAutomationElement *item, bool cached = true) {
    VARIANT v;
    VariantInit(&v);
    QByteArray id;
    const HRESULT got = cached ? item->GetCachedPropertyValue(UIA_RuntimeIdPropertyId, &v) :
                                 item->GetCurrentPropertyValue(UIA_RuntimeIdPropertyId, &v);
    if (SUCCEEDED(got) &&
        v.vt == (VT_ARRAY | VT_I4) && v.parray && SafeArrayGetDim(v.parray) == 1) {
        const ULONG n = v.parray->rgsabound[0].cElements;
        void *raw = nullptr;
        if (n && n <= 128 && SafeArrayGetElemsize(v.parray) == sizeof(LONG) &&
            SUCCEEDED(SafeArrayAccessData(v.parray, &raw))) {
            id = QByteArray(static_cast<const char *>(raw), n * sizeof(LONG));
            SafeArrayUnaccessData(v.parray);
        }
    }
    VariantClear(&v);
    return id;
}

struct Controls {
    ComScope com;
    ComPtr<IUIAutomation> automation;
    ComPtr<IUIAutomationElementArray> array;
    ComPtr<IUIAutomationTreeWalker> walker;
    QByteArray rootId;
    int length = 0;

    // One cross-process cache request, not a dozen synchronous RPCs per control. Do not
    // request Value.Value or TextPattern contents, even for non-password controls.
    bool load(HWND window, DWORD connectionTimeoutMs = 1500, DWORD transactionTimeoutMs = 2500) {
        if (!windowResponds(window, 400)) return false;
        ComPtr<IUIAutomationElement> root;
        ComPtr<IUIAutomationCondition> filter;
        ComPtr<IUIAutomationCacheRequest> cache;
        if (!com.usable() || !createAutomation(&automation, connectionTimeoutMs, transactionTimeoutMs) ||
            FAILED(automation->ElementFromHandle(window, root.out())) || !root ||
            FAILED(automation->get_ControlViewCondition(filter.out())) || !filter ||
            FAILED(automation->CreateCacheRequest(cache.out())) || !cache) return false;
        for (PROPERTYID id : {UIA_RuntimeIdPropertyId, UIA_ControlTypePropertyId, UIA_NamePropertyId,
                UIA_AutomationIdPropertyId, UIA_IsEnabledPropertyId, UIA_IsPasswordPropertyId,
                UIA_IsOffscreenPropertyId, UIA_BoundingRectanglePropertyId, UIA_IsInvokePatternAvailablePropertyId,
                UIA_IsValuePatternAvailablePropertyId, UIA_ValueIsReadOnlyPropertyId,
                UIA_HasKeyboardFocusPropertyId}) {
            if (FAILED(cache->AddProperty(id))) return false;
        }
        if (!SUCCEEDED(root->FindAllBuildCache(TreeScope_Descendants, filter.get(), cache.get(), array.out())) ||
            !array || FAILED(array->get_Length(&length))) return false;
        if (FAILED(automation->get_ControlViewWalker(walker.out())) || !walker) return false;
        rootId = runtimeId(root.get(), false);
        return true;
    }
};

QByteArray parentRuntimeId(IUIAutomationElement *item, IUIAutomationTreeWalker *walker) {
    ComPtr<IUIAutomationElement> parent;
    if (!walker || FAILED(walker->GetParentElement(item, parent.out())) || !parent) return {};
    return runtimeId(parent.get(), false);
}

bool cachedFlag(IUIAutomationElement *item, PROPERTYID property, bool expected = true) {
    VARIANT v;
    VariantInit(&v);
    const bool match = SUCCEEDED(item->GetCachedPropertyValue(property, &v)) && v.vt == VT_BOOL &&
                       (v.boolVal != VARIANT_FALSE) == expected;
    VariantClear(&v);
    return match;
}

QJsonObject describe(IUIAutomationElement *item, bool *partial = nullptr, double scale = 1.0,
                     bool includeOffscreen = false) {
    BOOL password = TRUE, offscreen = TRUE, enabled = FALSE;
    CONTROLTYPEID type = 0;
    RECT rect{};
	if (FAILED(item->get_CachedIsPassword(&password)) || password ||
	    FAILED(item->get_CachedIsOffscreen(&offscreen)) || (offscreen && !includeOffscreen) ||
        FAILED(item->get_CachedControlType(&type)) || FAILED(item->get_CachedIsEnabled(&enabled)) ||
        FAILED(item->get_CachedBoundingRectangle(&rect)) || rect.left >= rect.right || rect.top >= rect.bottom)
        return {};
    BSTR name = nullptr, aid = nullptr;
    item->get_CachedName(&name);
    item->get_CachedAutomationId(&aid);
    const QString label = takeBstr(name), automationId = takeBstr(aid);
    // Reject oversized identity fields instead of truncating to potentially ambiguous prefixes.
    if (label.size() > 512 || automationId.size() > 256) {
        if (partial) *partial = true;
        return {};
    }
    QJsonArray actions;
    if (enabled && cachedFlag(item, UIA_IsInvokePatternAvailablePropertyId)) actions.append("invoke");
    if (enabled && cachedFlag(item, UIA_IsValuePatternAvailablePropertyId) &&
        cachedFlag(item, UIA_ValueIsReadOnlyPropertyId, false)) actions.append("set_value");
    if (actions.isEmpty() && label.isEmpty() && automationId.isEmpty()) return {};
    const QString role = controlTypeName(type);
    const int left = qRound(rect.left * scale), top = qRound(rect.top * scale);
    const int right = qRound(rect.right * scale), bottom = qRound(rect.bottom * scale);
    QJsonObject row{{"name", label}, {"role", role.isEmpty() ? QStringLiteral("Unknown") : role},
                    {"automation_id", automationId}, {"enabled", bool(enabled)}, {"actions", actions},
                    {"focused", cachedFlag(item, UIA_HasKeyboardFocusPropertyId)},
                    {"rect", QJsonArray{left, top, right, bottom}}};
    if (type == UIA_EditControlTypeId || type == UIA_ComboBoxControlTypeId) {
        ComPtr<IUIAutomationValuePattern> valuePattern;
        if (SUCCEEDED(item->GetCurrentPatternAs(UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern),
                                                reinterpret_cast<void **>(valuePattern.out()))) && valuePattern) {
            BSTR value = nullptr;
            if (SUCCEEDED(valuePattern->get_CurrentValue(&value))) {
                const QString text = takeBstr(value);
                row.insert("value", text.left(4000));
                if (text.size() > 4000) row.insert("value_truncated", true);
            }
        }
    }
    ComPtr<IUIAutomationSelectionItemPattern> selection;
    if (SUCCEEDED(item->GetCurrentPatternAs(UIA_SelectionItemPatternId,
            __uuidof(IUIAutomationSelectionItemPattern), reinterpret_cast<void **>(selection.out()))) && selection) {
        BOOL selected = FALSE;
        if (SUCCEEDED(selection->get_CurrentIsSelected(&selected))) row.insert("selected", bool(selected));
    }
    if (type == UIA_CheckBoxControlTypeId || type == UIA_RadioButtonControlTypeId) {
        ComPtr<IUIAutomationTogglePattern> toggle;
        if (SUCCEEDED(item->GetCurrentPatternAs(UIA_TogglePatternId, __uuidof(IUIAutomationTogglePattern),
                                                reinterpret_cast<void **>(toggle.out()))) && toggle) {
            ToggleState state = ToggleState_Off;
            if (SUCCEEDED(toggle->get_CurrentToggleState(&state))) row.insert("checked", state == ToggleState_On);
        }
    }
    return row;
}

struct Selector {
    QString query, name, role, automationId, match;
};

bool fieldMatches(const QString &value, const QString &needle, const QString &match) {
    const QString normalized = normalizeText(value);
    return match == "exact" ? normalized == needle : normalized.contains(needle);
}

bool matches(const QJsonObject &row, const Selector &selector) {
    if (!selector.query.isEmpty()) {
        bool found = false;
        for (const char *key : {"name", "role", "automation_id"})
            found = found || fieldMatches(row.value(key).toString(), selector.query, selector.match);
        if (!found) return false;
    }
    if (!selector.name.isEmpty() && !fieldMatches(row.value("name").toString(), selector.name, selector.match))
        return false;
    if (!selector.role.isEmpty() && !fieldMatches(row.value("role").toString(), selector.role, selector.match))
        return false;
    if (!selector.automationId.isEmpty() &&
        !fieldMatches(row.value("automation_id").toString(), selector.automationId, selector.match))
        return false;
    return true;
}

QString ref(int index) { return QStringLiteral("#%1").arg(index + 1); }

QJsonArray hierarchyPath(const QVector<int> &parents, int index, bool *complete) {
    QVector<int> chain;
    QSet<int> seen;
    int cursor = index;
    while (cursor >= 0 && !seen.contains(cursor)) {
        seen.insert(cursor);
        chain.prepend(cursor);
        cursor = parents.at(cursor);
    }
    if (cursor >= 0) *complete = false;
    QJsonArray path;
    path.append("#0");
    for (int node : chain) path.append(ref(node));
    return path;
}

bool stale(QString *code, QString *message) {
    return failWith(code, message, "STALE_ELEMENT", QStringLiteral("控件或快照已失效，请重新 inspect_window"));
}

struct MarkContext {
    QJsonArray *elements = nullptr;
    QSet<QByteArray> *seen = nullptr;
    int *number = nullptr;
    bool *uiaAvailable = nullptr;
    const std::atomic_bool *cancelled = nullptr;
    QElapsedTimer *budget = nullptr;
    qint64 maxBudgetMs = 3000;
};

BOOL CALLBACK collectMarkWindow(HWND window, LPARAM param) {
    auto *context = reinterpret_cast<MarkContext *>(param);
    if (!context || cancelledNow(context->cancelled)) return FALSE;
    if (context->budget && context->budget->elapsed() >= context->maxBudgetMs) return FALSE;
    if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
    if (!windowResponds(window, 200)) return TRUE;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(window, &pid) || pid == 0) return TRUE;
    const auto framework = detectWindowFramework(quintptr(window), pid);
    const double scale = uiaScaleForWindow(quintptr(window), framework);
    Controls controls;
    if (!controls.load(window, 600, 1000)) return TRUE;
    *context->uiaAvailable = true;
    for (int i = 0; i < qMin(controls.length, maxNodes); ++i) {
        if (cancelledNow(context->cancelled)) return FALSE;
        if (context->budget && context->budget->elapsed() >= context->maxBudgetMs) return FALSE;
        ComPtr<IUIAutomationElement> item;
        if (FAILED(controls.array->GetElement(i, item.out())) || !item) continue;
        const QByteArray id = runtimeId(item.get());
        if (id.isEmpty() || context->seen->contains(id)) continue;
        bool partial = false;
        auto row = describe(item.get(), &partial, scale);
        if (row.isEmpty() || row.value("actions").toArray().isEmpty()) continue;
        context->seen->insert(id);
        row.insert("element", ref(*context->number));
        context->elements->append(row);
        ++*context->number;
    }
    return TRUE;
}

}  // namespace

void WindowControls::buildHierarchy(Snapshot *snapshot, const QByteArray &rootId) {
    const int count = snapshot->ids.size();
    QHash<QByteArray, int> indexes;
    for (int i = 0; i < count; ++i) indexes.insert(snapshot->ids.at(i), i);
    QVector<int> parents(count, -1);
    QVector<int> depths(count, 0);
    QVector<QJsonArray> childRefs(count);
    QJsonArray rootChildren;
    bool complete = !snapshot->truncated;
    for (int i = 0; i < count; ++i) {
        const QByteArray &parentId = snapshot->parentIds.at(i);
        const int parent = indexes.value(parentId, -1);
        if (parent >= 0) {
            parents[i] = parent;
            childRefs[parent].append(ref(i));
        } else if (parentId != rootId) {
            complete = false;
        }
    }
    for (int i = 0; i < count; ++i) {
        int cursor = i;
        int depth = 0;
        QSet<int> seen;
        while (cursor >= 0 && depth < maxNodes && !seen.contains(cursor)) {
            seen.insert(cursor);
            cursor = parents.at(cursor);
            ++depth;
        }
        if (cursor >= 0) complete = false;
        depths[i] = depth;
    }
    QHash<int, QJsonObject> nodes;
    for (int i = 0; i < count; ++i)
        nodes.insert(i, QJsonObject{{"element", ref(i)}, {"children", QJsonArray()}});
    for (int depth = maxNodes; depth >= 0; --depth) {
        for (int i = 0; i < count; ++i) {
            if (depths.at(i) != depth) continue;
            auto node = nodes.value(i);
            const int parent = parents.at(i);
            if (parent >= 0) {
                auto parentNode = nodes.value(parent);
                auto children = parentNode.value("children").toArray();
                children.append(node);
                parentNode.insert("children", children);
                nodes.insert(parent, parentNode);
            } else {
                rootChildren.append(node);
            }
        }
    }
    snapshot->tree = QJsonArray{QJsonObject{{"element", "#0"}, {"children", rootChildren}}};
    snapshot->hierarchyComplete = complete;
    snapshot->hierarchy = QJsonArray();
    for (int i = 0; i < count; ++i) {
        snapshot->hierarchy.append(QJsonObject{
            {"parent", parents.at(i) >= 0 ? ref(parents.at(i)) : QStringLiteral("#0")},
            {"children", childRefs.at(i)},
            {"path", hierarchyPath(parents, i, &complete)},
        });
    }
    snapshot->hierarchyComplete = complete;
}

QJsonObject WindowControls::Snapshot::diff(const Snapshot &previous) const {
    QJsonArray added, changed, removed;
    // Numbering is local to each snapshot; identity comparison uses UIA runtime IDs.
    for (int i = 0; i < ids.size(); ++i) {
        const int old = previous.ids.indexOf(ids.at(i));
        if (old < 0) added.append(ref(i));
        else if (rows.at(i) != previous.rows.at(old) ||
                 hierarchy.at(i) != previous.hierarchy.at(old)) changed.append(ref(i));
    }
    if (!truncated) {
        for (int i = 0; i < previous.ids.size(); ++i)
            if (!ids.contains(previous.ids.at(i))) removed.append(ref(i));
    }
    return {{"added", added}, {"changed", changed}, {"removed", removed},
            {"partial", truncated || previous.truncated}};
}

bool WindowControls::inspect(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                             QJsonObject *data, QString *code, QString *message) {
    return readWindow(session, args, cancelled, data, nullptr, code, message);
}

bool WindowControls::capture(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                             QJsonObject *data, QImage *image, QString *code, QString *message) {
    if (!image) return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("缺少窗口图像输出"));
    return readWindow(session, args, cancelled, data, image, code, message);
}

bool WindowControls::markDesktop(QImage *image, const QRect &frame, const std::atomic_bool *cancelled,
                                 QJsonObject *data, QString *code, QString *message) {
    if (!image || image->isNull() || frame.isEmpty())
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("缺少可标注的桌面图像"));
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("标注已取消"));
    QJsonArray elements;
    QSet<QByteArray> seen;
    int number = 0;
    bool uiaAvailable = false;
    QElapsedTimer budget;
    budget.start();
    MarkContext context{&elements, &seen, &number, &uiaAvailable, cancelled, &budget, 3000};
    EnumWindows(collectMarkWindow, reinterpret_cast<LPARAM>(&context));
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("标注已取消"));
    QJsonArray drawn;
    const int marked = markWindowControls(*image, frame, elements, &drawn);
    *data = {
        {"marks", true}, {"marked_count", marked}, {"uia_available", uiaAvailable},
        {"mark_source", uiaAvailable ? QStringLiteral("uia") : QStringLiteral("none")},
        {"marks_list", drawn},
    };
    return true;
}

bool WindowControls::readWindow(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                                QJsonObject *data, QImage *image, QString *code, QString *message) {
    Snapshot next;
    next.handle = args.value("handle").toString();
    const quintptr handle = next.handle.toULongLong();
    const qint64 pid = args.value("pid").toInteger();
    const QString query = args.value("query").toString();
    const QString name = args.value("name").toString();
    const QString role = args.value("role").toString();
    const QString automationId = args.value("automation_id").toString();
    const QString match = args.value("match").toString("contains");
    const bool includeOffscreen = args.value("include_offscreen").toBool(false);
    next.query = normalizeText(query);
    next.name = normalizeText(name);
    next.role = normalizeText(role);
    next.automationId = normalizeText(automationId);
    next.match = match;
    next.limit = args.contains("limit") ? args.value("limit").toInt() : 100;
    next.offset = args.contains("offset") ? args.value("offset").toInt() : 0;
    next.includeOffscreen = includeOffscreen;
    const QString since = args.value("since").toString();
    QStringList allowed{"handle", "pid", "query", "name", "role", "automation_id", "match", "limit", "offset", "since", "include_offscreen"};
    if (image) allowed << "max_width" << "annotate";
    const int width = args.contains("max_width") ? args.value("max_width").toInt() : 1568;
    const bool annotate = args.value("annotate").toBool(true);
    if (!validKeys(args, allowed) || !handle || width < 320 || width > 4096 ||
        (args.contains("annotate") && !args.value("annotate").isBool()) ||
        (args.contains("include_offscreen") && !args.value("include_offscreen").isBool()) ||
        QString::number(handle) != next.handle || pid < 1 || pid > 0xffffffffLL ||
        next.limit < 1 || next.limit > 100 || next.offset < 0 || next.offset > 5000 ||
        (args.contains("query") && next.query.isEmpty()) ||
        (args.contains("name") && next.name.isEmpty()) || (args.contains("role") && next.role.isEmpty()) ||
        (args.contains("automation_id") && next.automationId.isEmpty()) ||
        query.toUcs4().size() > 200 || name.toUcs4().size() > 200 || role.toUcs4().size() > 64 ||
        automationId.toUcs4().size() > 256 || (match != "contains" && match != "exact") ||
        (args.contains("match") && !args.contains("query") && !args.contains("name") &&
         !args.contains("role") && !args.contains("automation_id")) ||
        (args.contains("since") && !snapshotPattern.match(since).hasMatch()))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("窗口句柄、进程号或查询参数无效"));
    if (session.isEmpty()) return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("会话不能为空"));
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("读取已取消"));
    next.pid = quint32(pid);
    const auto window = reinterpret_cast<HWND>(handle);
    const auto framework = detectWindowFramework(handle, next.pid);
    next.framework = frameworkName(framework);
    next.uiaCoordinateSpace = uiaCoordinateSpace(framework);
    next.compatibility = compatibilityFor(framework);
    next.uiaScale = uiaScaleForWindow(handle, framework);
    next.processStart = windowOwner(window, next.pid, true);
    if (!next.processStart)
        return failWith(code, message, "WINDOW_UNAVAILABLE", QStringLiteral("指定窗口不可见或不属于该进程"));
    if (image && IsIconic(window))
        return failWith(code, message, "WINDOW_MINIMIZED", QStringLiteral("最小化窗口无法捕获窗口图；可不带 screenshot 读取 UIA"));
    next.frame = windowFrame(handle);
    if (next.frame.isEmpty()) return failWith(code, message, "WINDOW_UNAVAILABLE", QStringLiteral("窗口尺寸无效或过大"));
    if (image) {
        *image = renderWindow(handle, next.frame, width);
        if (image->isNull()) return failWith(code, message, "SCREENSHOT_FAILED", QStringLiteral("无法单独捕获此窗口；未回退到桌面截图"));
        next.imageSize = image->size();
    }
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("读取已取消"));
    Controls controls;
    const bool treeAvailable = controls.load(window);
    if (!treeAvailable && !image)
        return failWith(code, message, "UIA_UNAVAILABLE", QStringLiteral("无法读取指定窗口的控件"));
    QJsonArray elements;
    int bytes = 0;
    next.truncated = !treeAvailable || controls.length > maxNodes;
    bool pageFull = false;
    Selector selector{next.query, next.name, next.role, next.automationId, next.match};
    QElapsedTimer walkBudget;
    walkBudget.start();
    constexpr qint64 kReadWindowWalkBudgetMs = 6000;
    for (int i = 0; treeAvailable && i < qMin(controls.length, maxNodes); ++i) {
        if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("读取已取消"));
        if (walkBudget.elapsed() >= kReadWindowWalkBudgetMs) {
            next.truncated = true;
            break;
        }
        ComPtr<IUIAutomationElement> item;
        if (FAILED(controls.array->GetElement(i, item.out())) || !item) {
            next.truncated = true;
            continue;
        }
        auto row = describe(item.get(), &next.truncated, next.uiaScale, IsIconic(window) || includeOffscreen);
        if (row.isEmpty() || !matches(row, selector)) continue;
        const int matchIndex = next.totalCount++;
        if (matchIndex < next.offset || matchIndex >= next.offset + next.limit || pageFull) continue;
        const QByteArray id = runtimeId(item.get());
        if (id.isEmpty() || next.ids.contains(id)) {
            next.truncated = true;
            continue;
        }
        auto visible = row;
        visible.insert("element", ref(next.ids.size()));
        bytes += QJsonDocument(visible).toJson(QJsonDocument::Compact).size() + 1;
        if (bytes > maxRowBytes) {
            next.truncated = true;
            pageFull = true;
            continue;
        }
        next.ids.append(id);
        next.parentIds.append(parentRuntimeId(item.get(), controls.walker.get()));
        next.rows.append(row);
        elements.append(visible);
    }
    next.truncated = next.truncated || next.offset + elements.size() < next.totalCount;
    buildHierarchy(&next, controls.rootId);
    if (windowOwner(window, next.pid, true) != next.processStart || next.frame != windowFrame(handle)) return stale(code, message);
    next.id = QUuid::createUuid().toString(QUuid::Id128);
    next.expiry = QDeadlineTimer(60000);
    for (int i = 0; i < next.rows.size(); ++i) {
        auto visible = elements.at(i).toObject();
        const auto hierarchy = next.hierarchy.at(i).toObject();
        visible.insert("parent", hierarchy.value("parent"));
        visible.insert("children", hierarchy.value("children"));
        visible.insert("path", hierarchy.value("path"));
        elements[i] = visible;
    }
    QJsonObject result{{"snapshot_id", next.id}, {"handle", next.handle}, {"pid", pid},
                       {"coordinate_space", "screen"}, {"elements", elements}, {"tree", next.tree},
                       {"hierarchy_complete", next.hierarchyComplete},
                       {"framework", next.framework}, {"uia_coordinate_space", next.uiaCoordinateSpace},
                       {"compatibility", next.compatibility}, {"pixel_fallback", true},
                       {"count", elements.size()}, {"offset", next.offset}, {"total_count", next.totalCount},
                       {"has_more", next.offset + elements.size() < next.totalCount},
                       {"next_offset", next.offset + elements.size()}, {"truncated", next.truncated}};
    if (image) {
        result.insert("image_coordinate_space", "window");
        result.insert("width", image->width());
        result.insert("height", image->height());
        result.insert("format", "png");
        result.insert("annotate", annotate);
        result.insert("uia_available", treeAvailable);
        result.insert("marked_count", annotate ? markWindowControls(*image, next.frame, elements) : 0);
        result.insert("window_rect", QJsonArray{next.frame.left(), next.frame.top(),
                                                next.frame.right() + 1, next.frame.bottom() + 1});
    }
    QMutexLocker lock(&mutex_);
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("读取已取消"));
    snapshots_.removeIf([](auto entry) { return entry.value().expiry.hasExpired(); });
    if (!since.isEmpty()) {
        const auto old = snapshots_.value(session);
        if (old.id != since || old.handle != next.handle || old.pid != next.pid || old.processStart != next.processStart ||
            old.query != next.query || old.name != next.name || old.role != next.role ||
            old.automationId != next.automationId || old.match != next.match || old.limit != next.limit ||
            old.offset != next.offset || old.includeOffscreen != next.includeOffscreen)
            return stale(code, message);
        result.insert("diff", next.diff(old));
    }
    snapshots_.insert(session, next);
    *data = result;
    return true;
}

bool WindowControls::act(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                         QJsonObject *data, QString *code, QString *message) {
    if (!validKeys(args, {"snapshot_id", "element", "action", "value"}))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("控件操作参数无效"));
    QJsonObject step = args;
    const auto id = step.take("snapshot_id");
    QJsonObject batch;
    if (!executePlan(session, {{"snapshot_id", id}, {"steps", QJsonArray{step}}}, cancelled, &batch, code, message, true))
        return false;
    *data = batch.value("results").toArray().first().toObject();
    return true;
}

bool WindowControls::runSteps(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                              QJsonObject *data, QString *code, QString *message) {
    return executePlan(session, args, cancelled, data, code, message, false);
}

bool WindowControls::executePlan(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                                 QJsonObject *data, QString *code, QString *message, bool singleAction) {
    const auto id = args.value("snapshot_id").toString();
    const auto steps = args.value("steps").toArray();
    const bool autoDismiss = args.value("auto_dismiss").toBool(false);
    if (!validKeys(args, {"snapshot_id", "steps", "observe", "auto_dismiss"}) || !snapshotPattern.match(id).hasMatch() ||
        (args.contains("observe") && !args.value("observe").isBool()) ||
        (args.contains("auto_dismiss") && !args.value("auto_dismiss").isBool()) ||
        steps.isEmpty() || steps.size() > 8)
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("请提供有效快照及 1 至 8 个步骤"));
    Snapshot snapshot;
    {
        QMutexLocker lock(&mutex_);
        snapshot = snapshots_.value(session);
    }
    if (snapshot.id != id || snapshot.expiry.hasExpired()) return stale(code, message);
    // Validate the entire plan before the first action. Numeric #N resolve against the original
    // snapshot; optional steps skip ONLY on NOT_FOUND/STALE_ELEMENT, never on ambiguity/permission.
    QSet<int> used;
    const auto matchesSelector = [&](const QJsonObject &row, const QJsonObject &sel) {
        const QString sName = normalizeText(sel.value("name").toString());
        const QString sRole = normalizeText(sel.value("role").toString());
        const QString sAid = sel.value("automation_id").toString();
        const bool exact = sel.value("match").toString("contains") == QLatin1String("exact");
        if (!sName.isEmpty()) {
            const QString rName = normalizeText(row.value("name").toString());
            if (exact ? (rName != sName) : !rName.contains(sName)) return false;
        }
        if (!sRole.isEmpty()) {
            const QString rRole = normalizeText(row.value("role").toString());
            if (exact ? (rRole != sRole) : !rRole.contains(sRole)) return false;
        }
        if (!sAid.isEmpty() && row.value("automation_id").toString() != sAid) return false;
        return true;
    };
    const auto resolveSelectorRef = [&](const QJsonObject &sel, QString *outCode, QString *outMsg) -> int {
        QVector<int> hits;
        for (int idx = 0; idx < snapshot.rows.size(); ++idx) {
            if (matchesSelector(snapshot.rows.at(idx), sel)) hits.append(idx + 1);
        }
        if (hits.isEmpty()) {
            failWith(outCode, outMsg, "NOT_FOUND", QStringLiteral("未找到匹配 selector 的控件"));
            return -1;
        }
        if (sel.contains("index")) {
            const int want = sel.value("index").toInt(-1);
            if (want < 0 || want >= hits.size()) {
                failWith(outCode, outMsg, "NOT_FOUND", QStringLiteral("selector index 越界"));
                return -1;
            }
            return hits.at(want);
        }
        if (hits.size() > 1) {
            failWith(outCode, outMsg, "AMBIGUOUS_TARGET", QStringLiteral("多个控件匹配 selector，请补充 role/automation_id 或 index"));
            return -2;
        }
        return hits.first();
    };
    for (const auto &v : steps) {
        const auto step = v.toObject();
        const QString element = step.value("element").toString();
        const QString rawAction = step.value("action").toString();
        const QString action = rawAction == QLatin1String("click") ? QStringLiteral("invoke")
                             : rawAction == QLatin1String("type")  ? QStringLiteral("set_value")
                                                                   : rawAction;
        const bool optional = step.value("optional").toBool(false);
        const bool isRead = action == QLatin1String("read");
        const bool isWait = action == QLatin1String("wait");
        const bool isScroll = action == QLatin1String("scroll");
        const bool write = action == QLatin1String("set_value");
        const bool hasSelector = step.contains("selector");
        if (!validKeys(step, {"element", "selector", "action", "value", "wait_for", "expect", "optional", "direction", "ticks", "timeout_ms", "submit"}) ||
            (!write && action != QLatin1String("invoke") && !isRead && !isWait && !isScroll) ||
            (write ? !step.value("value").isString() : step.contains("value")) ||
            step.value("value").toString().toUcs4().size() > 4000 || step.value("value").toString().contains(QChar::Null))
            return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("控件动作无效或参数不匹配"));
        if (!isRead && !isWait && !isScroll) {
            int n = 0;
            if (hasSelector && !element.isEmpty())
                return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("element 与 selector 互斥"));
            if (!hasSelector) {
                n = element.mid(1).toInt();
                if (n < 1 || n > 100 || element != ref(n - 1) || used.contains(n))
                    return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("控件编号无效或重复"));
                if (n > snapshot.rows.size()) {
                    if (!optional) return stale(code, message);
                } else if (!snapshot.rows.at(n - 1).value("actions").toArray().contains(action)) {
                    return failWith(code, message, "UNSUPPORTED_ACTION", QStringLiteral("此控件不支持该操作"));
                }
                used.insert(n);
            }
        }
        for (const auto key : {"wait_for", "expect"}) {
            if (!step.contains(key)) continue;
            const auto val = step.value(key);
            if (val.isString()) {
                const auto name = val.toString();
                if (normalizeText(name).isEmpty() || name.toUcs4().size() > 200)
                    return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("断言必须是有效的控件名称"));
            } else if (!val.isObject()) {
                return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("断言必须是控件名字符串或条件对象"));
            }
        }
    }
    const QDeadlineTimer deadline(20000);
    const auto active = [&]() {
        if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("步骤已取消"));
        if (deadline.hasExpired()) return failWith(code, message, "STEP_TIMEOUT", QStringLiteral("步骤总时限已到"));
        QMutexLocker lock(&mutex_);
        const auto current = snapshots_.constFind(session);
        if (current == snapshots_.cend() || current->id != id || current->expiry.hasExpired()) return stale(code, message);
        return true;
    };
    QJsonArray autoDismissed;
    int dismissBudget = 3;
    const auto checkExpectation = [&](const QJsonValue &cond, int timeoutMs) {
        if (cond.isUndefined() || cond.isNull()) return true;
        if (cond.isString() && cond.toString().isEmpty()) return true;
        const auto window = reinterpret_cast<HWND>(snapshot.handle.toULongLong());
        const QDeadlineTimer until(qBound(100, timeoutMs > 0 ? timeoutMs : 1500, 10000));
        do {
            if (!active()) return false;
            if (windowOwner(window, snapshot.pid, true) != snapshot.processStart) return stale(code, message);
            Controls current;
            if (!current.load(window)) return failWith(code, message, "UIA_UNAVAILABLE", QStringLiteral("无法读取断言目标窗口"));
            QJsonArray liveRows;
            for (int j = 0; j < qMin(current.length, maxNodes); ++j) {
                ComPtr<IUIAutomationElement> item;
                if (SUCCEEDED(current.array->GetElement(j, item.out())) && item)
                    liveRows.append(describe(item.get(), nullptr, 1.0, IsIconic(window)));
            }
            bool matched = false;
            if (cond.isString()) {
                const QString wanted = normalizeText(cond.toString());
                for (const auto &r : liveRows) {
                    if (normalizeText(r.toObject().value("name").toString()) == wanted) { matched = true; break; }
                }
            } else {
                const auto obj = cond.toObject();
                matched = true;
                if (obj.contains("title")) {
                    wchar_t buf[512] = {};
                    GetWindowTextW(window, buf, 511);
                    if (!QString::fromWCharArray(buf).contains(obj.value("title").toString(), Qt::CaseInsensitive))
                        matched = false;
                }
                if (matched && obj.contains("exists")) {
                    const QString wanted = normalizeText(obj.value("exists").toString());
                    bool found = false;
                    for (const auto &r : liveRows)
                        if (normalizeText(r.toObject().value("name").toString()) == wanted) { found = true; break; }
                    matched = found;
                }
                if (matched && obj.contains("gone")) {
                    const QString wanted = normalizeText(obj.value("gone").toString());
                    for (const auto &r : liveRows)
                        if (normalizeText(r.toObject().value("name").toString()) == wanted) { matched = false; break; }
                }
            }
            if (matched) return active();
            // P1.4: 可选白名单弹窗自动关闭（唯一、非敏感、invoke-only，且最多 3 次）。
            if (autoDismiss && dismissBudget > 0 && !IsIconic(window)) {
                QString label;
                const int dIdx = findUniqueSafeDismissIndex(liveRows, &label);
                if (dIdx >= 0 && dIdx < current.length) {
                    ComPtr<IUIAutomationElement> dItem;
                    ComPtr<IUIAutomationInvokePattern> dInvoke;
                    if (SUCCEEDED(current.array->GetElement(dIdx, dItem.out())) && dItem &&
                        SUCCEEDED(dItem->GetCurrentPatternAs(UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern),
                                                             reinterpret_cast<void **>(dInvoke.out()))) && dInvoke) {
                        if (SUCCEEDED(dInvoke->Invoke())) {
                            --dismissBudget;
                            autoDismissed.append(label);
                        }
                    }
                }
            }
            if (!until.hasExpired()) QThread::msleep(100);
        } while (!until.hasExpired());
        return failWith(code, message, "CONDITION_NOT_MET", QStringLiteral("可见控件名称或条件未满足断言"));
    };
    QJsonArray results;
    for (int i = 0; i < steps.size(); ++i) {
        auto step = steps.at(i).toObject();
        const QString rawAction = step.value("action").toString();
        const QString action = rawAction == QLatin1String("click") ? QStringLiteral("invoke")
                             : rawAction == QLatin1String("type")  ? QStringLiteral("set_value")
                                                                   : rawAction;
        const bool optional = step.value("optional").toBool(false);
        const int waitMs = step.value("timeout_ms").toInt(0);
        const auto stop = [&](const char *phase) {
            QJsonObject env{{"snapshot_id", id}, {"completed", i}, {"failed_step", i + 1}, {"phase", phase}, {"results", results}};
            if (!autoDismissed.isEmpty()) env.insert("auto_dismissed", autoDismissed);
            *data = env;
            return false;
        };
        if (!active() || !checkExpectation(step.value("wait_for"), waitMs)) return stop("wait_for");
        if (action == QLatin1String("read")) {
            results.append(QJsonObject{{"action", "read"}, {"delivered", true}, {"verified", true}});
            continue;
        }
        if (action == QLatin1String("wait")) {
            if (!checkExpectation(step.value("expect"), waitMs)) return stop("expect");
            results.append(QJsonObject{{"action", "wait"}, {"delivered", true}, {"verified", true}});
            continue;
        }
        if (action == QLatin1String("scroll")) {
            QJsonObject sArgs{{"snapshot_id", id}, {"direction", step.value("direction").toString("down")}};
            if (step.contains("ticks")) sArgs.insert("ticks", step.value("ticks").toInt(3));
            QJsonObject sOut;
            if (!scroll(session, sArgs, cancelled, &sOut, code, message)) return stop("action");
            results.append(sOut);
            if (!checkExpectation(step.value("expect"), waitMs)) return stop("expect");
            continue;
        }
        if (step.contains("selector")) {
            QString sCode, sMsg;
            const int resolved = resolveSelectorRef(step.value("selector").toObject(), &sCode, &sMsg);
            if (resolved < 0) {
                if (resolved == -1 && optional) {
                    results.append(QJsonObject{{"action", rawAction}, {"skipped", true}, {"reason", sCode}, {"delivered", false}, {"verified", false}});
                    continue;
                }
                if (code) *code = sCode;
                if (message) *message = sMsg;
                return stop("resolve");
            }
            step.insert("element", ref(resolved - 1));
            step.insert("action", action);
        } else {
            step.insert("action", action);
        }
        if (!consume(session, id, {step.value("element").toString()}, cancelled, code, message)) {
            if (optional && code && (*code == QLatin1String("STALE_ELEMENT") || *code == QLatin1String("NOT_FOUND"))) {
                results.append(QJsonObject{{"element", step.value("element")}, {"action", rawAction}, {"skipped", true}, {"reason", *code}, {"delivered", false}, {"verified", false}});
                continue;
            }
            return stop("consume");
        }
        QJsonObject report;
        if (!deliver(snapshot, step, active, cancelled, &report, code, message)) {
            if (optional && code && (*code == QLatin1String("STALE_ELEMENT") || *code == QLatin1String("NOT_FOUND"))) {
                results.append(QJsonObject{{"element", step.value("element")}, {"action", rawAction}, {"skipped", true}, {"reason", *code}, {"delivered", false}, {"verified", false}});
                continue;
            }
            return stop("action");
        }
        if (rawAction != action) report.insert("action", rawAction);
        results.append(report);
        if (action == "set_value" && !report.value("verified").toBool() && !singleAction) {
            failWith(code, message, "VALUE_UNVERIFIED", QStringLiteral("已提交但没有确认写入值，后续步骤已停止"));
            return stop("readback");
        }
        if (!checkExpectation(step.value("expect"), waitMs)) return stop("expect");
    }
    *data = {{"snapshot_id", id}, {"completed", steps.size()}, {"results", results}};
    if (!autoDismissed.isEmpty()) data->insert("auto_dismissed", autoDismissed);
    if (args.value("observe").toBool()) {
        // A failed post-read must never disguise completed actions as a retryable failure.
        QJsonObject query{{"handle", snapshot.handle}, {"pid", qint64(snapshot.pid)},
                          {"limit", snapshot.limit}, {"since", id}};
        if (!snapshot.query.isEmpty()) query.insert("query", snapshot.query);
        QJsonObject observation;
        QString reason, detail;
        if (cancelledNow(cancelled) || deadline.hasExpired()) reason = QStringLiteral("OBSERVATION_UNAVAILABLE");
        else if (inspect(session, query, cancelled, &observation, &reason, &detail))
            data->insert("observation", observation);
        if (!reason.isEmpty()) data->insert("observation_error", reason);
    }
    return true;
}

bool WindowControls::deliver(const Snapshot &snapshot, const QJsonObject &step, const std::function<bool()> &active,
                             const std::atomic_bool *cancelled, QJsonObject *data, QString *code, QString *message) {
    const QString element = step.value("element").toString(), action = step.value("action").toString();
    const QString value = step.value("value").toString();
    const int number = element.mid(1).toInt();
    const bool write = action == "set_value";
    const auto &row = snapshot.rows.at(number - 1);
    const auto window = reinterpret_cast<HWND>(snapshot.handle.toULongLong());
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("操作已取消"));
    if (windowOwner(window, snapshot.pid, true) != snapshot.processStart) return stale(code, message);
    Controls controls;
    if (!controls.load(window)) return stale(code, message);
    ComPtr<IUIAutomationElement> target;
    const auto sameIdentity = [&](const QJsonObject &currentRow) {
        return !currentRow.isEmpty() && currentRow.value("name") == row.value("name") &&
               currentRow.value("role") == row.value("role") &&
               currentRow.value("automation_id") == row.value("automation_id");
    };
    const bool hasSemanticIdentity = !row.value("name").toString().isEmpty() ||
                                     !row.value("automation_id").toString().isEmpty();
    int semanticCandidates = 0;
    bool runtimeMatched = false;
    for (int i = 0; i < qMin(controls.length, maxNodes); ++i) {
        if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("操作已取消"));
        ComPtr<IUIAutomationElement> item;
        if (FAILED(controls.array->GetElement(i, item.out())) || !item) return stale(code, message);
        const bool runtimeIdMatches = runtimeId(item.get()) == snapshot.ids.at(number - 1);
        const auto currentRow = describe(item.get(), nullptr, snapshot.uiaScale,
                                         IsIconic(window) || snapshot.includeOffscreen);
        if (runtimeIdMatches) {
            if (runtimeMatched || !sameIdentity(currentRow)) return stale(code, message);
            runtimeMatched = true;
            target.reset();
            item->AddRef();
            target.reset(item.get());
            continue;
        }
        if (!runtimeMatched && hasSemanticIdentity && sameIdentity(currentRow)) {
            ++semanticCandidates;
            if (semanticCandidates == 1) {
                item->AddRef();
                target.reset(item.get());
            }
        }
    }
    if (!runtimeMatched && semanticCandidates != 1) {
        target.reset();
    }
    if (!target) return stale(code, message);
    ComPtr<IUIAutomationInvokePattern> invoke;
    ComPtr<IUIAutomationValuePattern> edit;
    BOOL readOnly = TRUE, password = TRUE, enabled = FALSE, offscreen = TRUE;
    if (write) {
        if (FAILED(target->GetCurrentPatternAs(UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern),
                reinterpret_cast<void **>(edit.out()))) || !edit ||
            FAILED(edit->get_CurrentIsReadOnly(&readOnly)) || readOnly) return stale(code, message);
    } else if (FAILED(target->GetCurrentPatternAs(UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern),
                   reinterpret_cast<void **>(invoke.out()))) || !invoke) return stale(code, message);
    if (FAILED(target->get_CurrentIsEnabled(&enabled)) || !enabled ||
        FAILED(target->get_CurrentIsOffscreen(&offscreen)) || (offscreen && !IsIconic(window) && !snapshot.includeOffscreen) ||
        FAILED(target->get_CurrentIsPassword(&password)) || password ||
        windowOwner(window, snapshot.pid, true) != snapshot.processStart) return stale(code, message);
    if (!write && IsIconic(window))
        return failWith(code, message, "BACKGROUND_ACTION_UNAVAILABLE",
                        QStringLiteral("最小化窗口的 UIA Invoke 可能恢复窗口；未执行。浏览器请使用已连接的 CDP 元素操作"));
    if (!active()) return false;
    bool verified = false;
    bool selectedAvailable = false, selected = false, checkedAvailable = false, checked = false;
    QString readback;
    HRESULT hr;
    if (write) {
        BSTR input = SysAllocStringLen(reinterpret_cast<const wchar_t *>(value.utf16()), UINT(value.size()));
        if (!input) return failWith(code, message, "INPUT_FAILED", QStringLiteral("无法分配文本缓冲区"));
        hr = edit->SetValue(input);
        SysFreeString(input);
        if (SUCCEEDED(hr) && !cancelledNow(cancelled) && SUCCEEDED(target->get_CurrentIsPassword(&password)) && !password) {
            BSTR actual = nullptr;
            const HRESULT read = edit->get_CurrentValue(&actual);
            readback = takeBstr(actual);
            verified = SUCCEEDED(read) && readback == value;
        }
    } else {
        hr = invoke->Invoke();
        if (SUCCEEDED(hr) && !cancelledNow(cancelled)) {
            ComPtr<IUIAutomationSelectionItemPattern> selection;
            if (SUCCEEDED(target->GetCurrentPatternAs(UIA_SelectionItemPatternId,
                    __uuidof(IUIAutomationSelectionItemPattern), reinterpret_cast<void **>(selection.out()))) && selection) {
                BOOL state = FALSE;
                if (SUCCEEDED(selection->get_CurrentIsSelected(&state))) {
                    selectedAvailable = true;
                    selected = state != FALSE;
                    verified = selected;
                }
            }
            ComPtr<IUIAutomationTogglePattern> toggle;
            if (SUCCEEDED(target->GetCurrentPatternAs(UIA_TogglePatternId, __uuidof(IUIAutomationTogglePattern),
                    reinterpret_cast<void **>(toggle.out()))) && toggle) {
                ToggleState state = ToggleState_Off;
                if (SUCCEEDED(toggle->get_CurrentToggleState(&state))) {
                    checkedAvailable = true;
                    checked = state == ToggleState_On;
                    verified = true;
                }
            }
        }
    }
    if (FAILED(hr)) return failWith(code, message, "RESULT_UNKNOWN", QStringLiteral("UIA 未确认操作结果，请检查界面，不要自动重试"));
    *data = {{"snapshot_id", snapshot.id}, {"element", element}, {"action", action},
             {"delivered", true}, {"verified", verified}};
    if (write) data->insert("value_readback", readback);
    if (selectedAvailable) data->insert("selected", selected);
    if (checkedAvailable) data->insert("checked", checked);
    return true;
}

bool WindowControls::consume(const QString &session, const QString &id, const QStringList &elements,
                             const std::atomic_bool *cancelled,
                             QString *code, QString *message) {
    QMutexLocker lock(&mutex_);
    auto active = snapshots_.find(session);
    if (active == snapshots_.end() || active->id != id || active->expiry.hasExpired())
        return stale(code, message);
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("操作已取消"));
    for (const QString &element : elements)
        if (active->consumedRefs.contains(element)) return stale(code, message);
    for (const QString &element : elements) active->consumedRefs.insert(element);
    return true;
}

bool WindowControls::manage(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                            QJsonObject *data, QString *code, QString *message) {
    const QString handle = args.value("handle").toString(), action = args.value("action").toString();
    const quintptr address = handle.toULongLong();
    const qint64 pid = args.value("pid").toInteger();
    const HWND window = reinterpret_cast<HWND>(address);
    QStringList keys{"handle", "pid", "action"};
    const bool frame = action == "frame";
    if (frame) keys << "x" << "y" << "width" << "height";
    if (!address || QString::number(address) != handle || pid < 1 || pid > 0xffffffffLL ||
        !validKeys(args, keys) || (!frame && action != "minimize" && action != "maximize" && action != "restore"))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("窗口操作参数无效"));
    const quint64 owner = windowOwner(window, DWORD(pid), true);
    // A generic window action must not alter the system desktop or the shell.
    if (!owner || window == GetDesktopWindow() || window == GetShellWindow() || !IsWindowEnabled(window))
        return failWith(code, message, "WINDOW_UNAVAILABLE", QStringLiteral("窗口不可用或进程归属已改变"));
    QRect requested;
    if (frame) {
        const int x = args.value("x").toInt(32768), y = args.value("y").toInt(32768);
        const int w = args.value("width").toInt(), h = args.value("height").toInt();
        if (x < -32768 || x > 32767 || y < -32768 || y > 32767 || w < 64 || w > 16384 || h < 64 || h > 16384 ||
            qint64(w) * h > 24 * 1024 * 1024 || IsZoomed(window) || IsIconic(window))
            return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("请先还原窗口并指定有效的 x/y/width/height"));
        RECT corner{x, y, x + 64, y + 32};
        if (!MonitorFromRect(&corner, MONITOR_DEFAULTTONULL))
            return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("窗口左上角必须位于显示器内"));
        requested = QRect(x, y, w, h);
    }
    if (cancelledNow(cancelled)) return failWith(code, message, "CANCELLED", QStringLiteral("操作已取消"));
    forgetSession(session);
    // Queue one bounded operation. Never force foreground or retry an uncertain request.
    if (frame) {
        if (!SetWindowPos(window, nullptr, requested.x(), requested.y(), requested.width(), requested.height(),
                          SWP_NOACTIVATE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS | SWP_NOOWNERZORDER))
            return failWith(code, message, "WINDOW_ACTION_FAILED", QStringLiteral("窗口拒绝移动或缩放"));
    } else {
        const int command = action == "minimize" ? SW_SHOWMINNOACTIVE : action == "maximize" ? SW_MAXIMIZE : SW_SHOWNOACTIVATE;
        if (!ShowWindowAsync(window, command))
            return failWith(code, message, "WINDOW_ACTION_FAILED", QStringLiteral("无法提交窗口状态变更"));
    }
    bool verified = false;
    QRect actual, previous;
    // Windows may update IsIconic before the animation has restored the real geometry.
    // Do not report verified until two successive samples agree on a usable frame.
    for (int i = 0; i <= 25; ++i) {
        if (windowOwner(window, DWORD(pid), true) != owner)
            return failWith(code, message, "RESULT_UNKNOWN", QStringLiteral("操作后目标窗口已变化"));
        actual = windowFrame(address);
        const bool stateMatches = frame ? actual == requested : action == "minimize" ? IsIconic(window) :
                                  action == "maximize" ? IsZoomed(window) : !IsIconic(window) && !IsZoomed(window);
        verified = stateMatches && !actual.isEmpty() && actual == previous &&
                   (action == "minimize" || (actual.left() != -32000 && actual.top() != -32000));
        if (verified || cancelledNow(cancelled) || i == 25) break;
        previous = actual;
        QThread::msleep(20);
    }
    *data = {{"handle", handle}, {"pid", pid}, {"action", action}, {"delivered", true}, {"verified", verified},
             {"minimized", bool(IsIconic(window))}, {"maximized", bool(IsZoomed(window))}, {"coordinate_space", "screen"}};
    if (!actual.isEmpty()) data->insert("rect", QJsonArray{actual.left(), actual.top(), actual.right()+1, actual.bottom()+1});
    return true;
}

bool WindowControls::scroll(const QString &session, const QJsonObject &args, const std::atomic_bool *cancelled,
                            QJsonObject *data, QString *code, QString *message) {
    const QString id = args.value("snapshot_id").toString(), direction = args.value("direction").toString();
    const bool horizontal = direction == "left" || direction == "right";
    const int ticks = args.contains("ticks") ? args.value("ticks").toInt() : 3;
    const bool point = args.contains("x");
    if (!validKeys(args, {"snapshot_id", "direction", "ticks", "x", "y"}) || !snapshotPattern.match(id).hasMatch() ||
        (!horizontal && direction != "up" && direction != "down") || ticks < 1 || ticks > 20 || point != args.contains("y"))
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("滚动方向、档数或坐标无效"));
    Snapshot snapshot;
    {
        QMutexLocker lock(&mutex_);
        snapshot = snapshots_.value(session);
    }
    if (id != snapshot.id || snapshot.expiry.hasExpired()) return stale(code, message);
    const auto handle = quintptr(snapshot.handle.toULongLong());
    const HWND root = reinterpret_cast<HWND>(handle);
    if (IsIconic(root))
        return failWith(code, message, "BACKGROUND_ACTION_UNAVAILABLE",
                        QStringLiteral("最小化窗口不会处理 Win32 滚轮消息；未执行。浏览器请使用 CDP scroll"));
    RECT client{};
    if (windowOwner(root, snapshot.pid, true) != snapshot.processStart || windowFrame(handle) != snapshot.frame ||
        !GetClientRect(root, &client) || !IsWindowEnabled(root)) return stale(code, message);
    POINT screen{client.right / 2, client.bottom / 2};
    if (point) {
        const int x = args.value("x").toInt(-1), y = args.value("y").toInt(-1);
        if (snapshot.imageSize.isEmpty() || x < 0 || y < 0 || x >= snapshot.imageSize.width() || y >= snapshot.imageSize.height())
            return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("坐标必须在此快照的窗口图像内"));
        screen.x = snapshot.frame.x() + qint64(x) * snapshot.frame.width() / snapshot.imageSize.width();
        screen.y = snapshot.frame.y() + qint64(y) * snapshot.frame.height() / snapshot.imageSize.height();
    } else if (!ClientToScreen(root, &screen)) return stale(code, message);
    if (screen.x < -32768 || screen.x > 32767 || screen.y < -32768 || screen.y > 32767)
        return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("坐标超出滚轮消息的范围"));
    // Descend only through the specified HWND. WindowFromPoint can pick an unrelated overlay.
    HWND receiver = root;
    for (int depth = 0; depth < 32; ++depth) {
        POINT local = screen;
        if (!ScreenToClient(receiver, &local) || !GetClientRect(receiver, &client) || !PtInRect(&client, local))
            return failWith(code, message, "INVALID_ARGUMENT", QStringLiteral("滚动点不在窗口客户区"));
        HWND child = ChildWindowFromPointEx(receiver, local, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
        if (!child || child == receiver) break;
        receiver = child;
    }
    DWORD owner = 0;
    if (GetAncestor(receiver, GA_ROOT) != root || !IsWindowEnabled(receiver) ||
        !GetWindowThreadProcessId(receiver, &owner) || owner != snapshot.pid ||
        windowOwner(root, snapshot.pid, true) != snapshot.processStart || windowFrame(handle) != snapshot.frame)
        return stale(code, message);
    const int delta = ticks * WHEEL_DELTA * ((direction == "up" || direction == "right") ? 1 : -1);
    DWORD_PTR reply = 0;
    if (!SendMessageTimeoutW(receiver, horizontal ? WM_MOUSEHWHEEL : WM_MOUSEWHEEL,
                             MAKEWPARAM(0, WORD(delta)), MAKELPARAM(screen.x, screen.y),
                             SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 1500, &reply))
        return failWith(code, message, "RESULT_UNKNOWN", QStringLiteral("窗口未确认接收滚轮消息，请检查界面，不要自动重试"));
    *data = {{"snapshot_id", id}, {"direction", direction}, {"ticks", ticks}, {"delivered", true}, {"verified", false}};
    return true;
}

void WindowControls::forgetSession(const QString &session) {
    QMutexLocker lock(&mutex_);
    snapshots_.remove(session);
}

void WindowControls::forgetAll() {
    QMutexLocker lock(&mutex_);
    snapshots_.clear();
}

}  // namespace yiuk::vision

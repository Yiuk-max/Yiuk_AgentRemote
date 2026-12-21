#include "windowenum.h"
#include "vision/framework.h"

#include <QJsonArray>
#include <QRect>
#include <QVector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

namespace yiuk::window {

namespace {

#ifdef Q_OS_WIN

QString windowTitle(HWND hwnd) {
    const int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) return QString();
    QVector<wchar_t> buffer(length + 1);
    const int written = GetWindowTextW(hwnd, buffer.data(), buffer.size());
    if (written <= 0) return QString();
    return QString::fromWCharArray(buffer.constData(), written);
}

QString windowClassName(HWND hwnd) {
    wchar_t buffer[256];
    const int length = GetClassNameW(hwnd, buffer, 256);
    if (length <= 0) return QString();
    return QString::fromWCharArray(buffer, length);
}

// 优先 DWMWA_EXTENDED_FRAME_BOUNDS（真实可见边框），回退 GetWindowRect。
QRect windowRect(HWND hwnd) {
    RECT rect{0, 0, 0, 0};
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect)))) {
        return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
    }
    if (GetWindowRect(hwnd, &rect)) {
        return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
    }
    return QRect();
}

// 进程名：QueryFullProcessImageNameW 取 basename；打不开进程给空串而不是失败。
QString processNameFor(quint32 pid) {
    if (pid == 0) return QString();
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return QString();
    wchar_t path[MAX_PATH];
    DWORD size = MAX_PATH;
    QString result;
    if (QueryFullProcessImageNameW(process, 0, path, &size) && size > 0) {
        const QString full = QString::fromWCharArray(path, int(size));
        const int separator = full.lastIndexOf(QLatin1Char('\\'));
        result = separator >= 0 ? full.mid(separator + 1) : full;
    }
    CloseHandle(process);
    return result;
}

struct WindowRecord {
    HWND handle = nullptr;
    QString title;
    QString className;
    quint32 pid = 0;
    QString processName;
    QString framework;
    QString uiaCoordinateSpace;
    QString compatibility;
    QRect rect;
    bool minimized = false;
    bool visible = false;
    bool foreground = false;
};

WindowRecord describeWindow(HWND hwnd) {
    WindowRecord record;
    record.handle = hwnd;
    record.title = windowTitle(hwnd);
    record.className = windowClassName(hwnd);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    record.pid = quint32(pid);
    record.processName = processNameFor(record.pid);
    const auto framework = yiuk::vision::detectWindowFramework(quintptr(hwnd), record.pid);
    record.framework = yiuk::vision::frameworkName(framework);
    record.uiaCoordinateSpace = yiuk::vision::uiaCoordinateSpace(framework);
    record.compatibility = yiuk::vision::compatibilityFor(framework);
    record.rect = windowRect(hwnd);
    record.minimized = IsIconic(hwnd) != FALSE;
    record.visible = IsWindowVisible(hwnd) != FALSE;
    record.foreground = GetForegroundWindow() == hwnd;
    return record;
}

QJsonObject recordToJson(const WindowRecord &record) {
    return QJsonObject{
        {QStringLiteral("handle"), QString::number(reinterpret_cast<qulonglong>(record.handle))},
        {QStringLiteral("title"), record.title},
        {QStringLiteral("class"), record.className},
        {QStringLiteral("pid"), qint64(record.pid)},
        {QStringLiteral("process_name"), record.processName},
        {QStringLiteral("framework"), record.framework},
        {QStringLiteral("uia_coordinate_space"), record.uiaCoordinateSpace},
        {QStringLiteral("compatibility"), record.compatibility},
        {QStringLiteral("pixel_fallback"), true},
        {QStringLiteral("rect"), QJsonArray{record.rect.left(), record.rect.top(),
                                            record.rect.left() + record.rect.width(),
                                            record.rect.top() + record.rect.height()}},
        {QStringLiteral("minimized"), record.minimized},
        {QStringLiteral("visible"), record.visible},
        {QStringLiteral("foreground"), record.foreground},
    };
}

struct EnumContext {
    QVector<WindowRecord> windows;
    int limit = 200;
    bool includeHidden = false;
    bool includeAuxiliary = false;
    QString processNameFilter;
    QString titleFilter;
    bool truncated = false;
};

BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto *context = reinterpret_cast<EnumContext *>(lParam);
    if (!context) return FALSE;
    if (!context->includeHidden && !IsWindowVisible(hwnd)) return TRUE;
    if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) return TRUE;
    const WindowRecord record = describeWindow(hwnd);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!context->includeAuxiliary && (record.rect.width() <= 0 || record.rect.height() <= 0 ||
                                      (style & WS_EX_TOOLWINDOW))) return TRUE;
    if (!context->processNameFilter.isEmpty() &&
        !record.processName.contains(context->processNameFilter, Qt::CaseInsensitive)) return TRUE;
    if (!context->titleFilter.isEmpty() &&
        !record.title.contains(context->titleFilter, Qt::CaseInsensitive)) return TRUE;
    if (context->windows.size() >= context->limit) {
        context->truncated = true;
        return FALSE;
    }
    context->windows.append(record);
    return TRUE;
}

#endif  // Q_OS_WIN

}  // namespace

QJsonObject listTopLevelWindows(bool includeHidden, bool includeAuxiliary, int limit,
                                const QString &processNameFilter, const QString &titleFilter) {
    QJsonObject data;
    QJsonArray windows;
    bool truncated = false;
#ifdef Q_OS_WIN
    EnumContext context;
    context.includeHidden = includeHidden;
    context.includeAuxiliary = includeAuxiliary;
    context.limit = limit;
    context.processNameFilter = processNameFilter.trimmed();
    context.titleFilter = titleFilter.trimmed();
    EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&context));
    for (const WindowRecord &record : context.windows) windows.append(recordToJson(record));
    truncated = context.truncated;
#endif
    data.insert(QStringLiteral("windows"), windows);
    data.insert(QStringLiteral("count"), windows.size());
    data.insert(QStringLiteral("truncated"), truncated);
    data.insert(QStringLiteral("coordinate_space"), QStringLiteral("screen"));
    return data;
}

QJsonObject windowAtPoint(int screenX, int screenY) {
#ifdef Q_OS_WIN
    POINT point{screenX, screenY};
    HWND hwnd = WindowFromPoint(point);
    if (hwnd) {
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        if (root) hwnd = root;
    }
    if (!hwnd) return QJsonObject();
    return recordToJson(describeWindow(hwnd));
#else
    Q_UNUSED(screenX)
    Q_UNUSED(screenY)
    return QJsonObject();
#endif
}

}  // namespace yiuk::window

#include "framework.h"

#include <QFileInfo>
#include <QSettings>
#include <QStringList>

#include <windows.h>
#include <psapi.h>

namespace yiuk::vision {
namespace {

QString processName(quint32 pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    QString result;
    if (QueryFullProcessImageNameW(process, 0, path, &size) && size)
        result = QFileInfo(QString::fromWCharArray(path, int(size))).fileName();
    CloseHandle(process);
    return result.toLower();
}

QStringList processModules(quint32 pid) {
    QStringList modules;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) return modules;
    HMODULE values[256]{};
    DWORD needed = 0;
    if (EnumProcessModulesEx(process, values, sizeof(values), &needed, LIST_MODULES_ALL)) {
        const DWORD count = qMin<DWORD>(needed / sizeof(HMODULE), 256);
        for (DWORD i = 0; i < count; ++i) {
            wchar_t name[MAX_PATH]{};
            if (GetModuleBaseNameW(process, values[i], name, MAX_PATH))
                modules.append(QString::fromWCharArray(name).toLower());
        }
    }
    CloseHandle(process);
    return modules;
}

QString windowClass(quintptr handle) {
    wchar_t buffer[256]{};
    const int length = GetClassNameW(reinterpret_cast<HWND>(handle), buffer, 256);
    return length > 0 ? QString::fromWCharArray(buffer, length).toLower() : QString();
}

bool startsWith(const QString &value, const QString &prefix) {
    return value.startsWith(prefix, Qt::CaseInsensitive);
}

}  // namespace

WindowFramework detectWindowFramework(quintptr handle, quint32 pid) {
    const QString className = windowClass(handle);
    if (startsWith(className, "cef") || startsWith(className, "cefbrowserwindow"))
        return WindowFramework::Cef;
    if (startsWith(className, "qwidget") || startsWith(className, "qt5qwindowicon") ||
        startsWith(className, "qt6qwindowicon"))
        return WindowFramework::Qt;
    const QStringList modules = processModules(pid);
    if (modules.contains("libcef.dll")) return WindowFramework::Cef;
    if (modules.contains("node.dll") && modules.contains("chrome_elf.dll"))
        return WindowFramework::Electron;
    if (modules.contains("chrome.dll") || modules.contains("chromium.dll"))
        return WindowFramework::Chromium;
    if (processName(pid) == "electron.exe") return WindowFramework::Electron;
    if (startsWith(className, "chrome_widgetwin") ||
        startsWith(className, "chrome_renderwidget"))
        return WindowFramework::Chromium;
    return WindowFramework::Unknown;
}

QString frameworkName(WindowFramework framework) {
    switch (framework) {
    case WindowFramework::Qt: return "qt";
    case WindowFramework::Electron: return "electron";
    case WindowFramework::Cef: return "cef";
    case WindowFramework::Chromium: return "chromium";
    default: return "unknown";
    }
}

QString uiaCoordinateSpace(WindowFramework framework) {
    return framework == WindowFramework::Qt ? "logical" :
           framework == WindowFramework::Unknown ? "unknown" : "physical";
}

QString compatibilityFor(WindowFramework framework) {
    switch (framework) {
    case WindowFramework::Qt: return "uia";
    case WindowFramework::Electron:
    case WindowFramework::Cef:
    case WindowFramework::Chromium: return "uia-or-cdp";
    default: return "pixel";
    }
}

double uiaScaleForDpi(WindowFramework framework, uint dpi) {
    if (framework != WindowFramework::Qt || dpi == 0) return 1.0;
    return double(dpi) / 96.0;
}

double uiaScaleForWindow(quintptr handle, WindowFramework framework) {
    if (framework != WindowFramework::Qt) return 1.0;
    const HWND window = reinterpret_cast<HWND>(handle);
    const uint dpi = GetDpiForWindow(window);
    return uiaScaleForDpi(framework, dpi ? dpi : GetDpiForSystem());
}

QString foregroundProcessName() {
    const HWND window = GetForegroundWindow();
    if (window == nullptr) return {};
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(window, &pid) || pid == 0) return {};
    return processName(pid);
}

QString applicationInteractionMode(const QString &name) {
    const QString executable = QFileInfo(name.trimmed()).fileName().toLower();
    if (executable.isEmpty()) return QStringLiteral("auto");
    QSettings settings;
    settings.beginGroup(QStringLiteral("routing/applicationModes"));
    const QString mode = settings.value(executable, QStringLiteral("auto")).toString().trimmed().toLower();
    if (mode == QLatin1String("structured") || mode == QLatin1String("visual") ||
        mode == QLatin1String("pixel")) return mode;
    return QStringLiteral("auto");
}

}  // namespace yiuk::vision

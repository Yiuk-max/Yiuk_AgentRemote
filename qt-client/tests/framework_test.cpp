#include "vision/framework.h"
#include "vision/screengrab.h"

#include <QCoreApplication>
#include <cstdio>
#include <windows.h>

using yiuk::vision::WindowFramework;

namespace {

bool check(bool condition, const char *what) {
    if (!condition) std::fprintf(stderr, "FAIL %s\n", what);
    return condition;
}

int test() {
    if (!check(yiuk::vision::frameworkName(WindowFramework::Qt) == "qt", "qt framework name")) return 1;
    if (!check(yiuk::vision::frameworkName(WindowFramework::Cef) == "cef", "cef framework name")) return 1;
    if (!check(yiuk::vision::frameworkName(WindowFramework::Electron) == "electron",
               "electron framework name")) return 1;
    if (!check(yiuk::vision::uiaCoordinateSpace(WindowFramework::Qt) == "logical",
               "qt UIA coordinate space")) return 1;
    if (!check(yiuk::vision::uiaCoordinateSpace(WindowFramework::Cef) == "physical",
               "cef UIA coordinate space")) return 1;
    if (!check(yiuk::vision::compatibilityFor(WindowFramework::Qt) == "uia",
               "qt compatibility")) return 1;
    if (!check(yiuk::vision::compatibilityFor(WindowFramework::Electron) == "uia-or-cdp",
               "electron compatibility")) return 1;
    if (!check(yiuk::vision::compatibilityFor(WindowFramework::Unknown) == "pixel",
               "unknown compatibility")) return 1;
    if (!check(yiuk::vision::uiaScaleForDpi(WindowFramework::Qt, 120) == 1.25,
               "qt DPI scale")) return 1;
    if (!check(yiuk::vision::uiaScaleForDpi(WindowFramework::Cef, 120) == 1.0,
               "cef DPI scale")) return 1;
    QImage wide(2000, 1000, QImage::Format_RGB32);
    const QImage scaled = yiuk::vision::scaleToLongestEdge(wide, 1280);
    if (!check(scaled.width() == 1280 && scaled.height() == 640,
               "fixed longest-edge scale")) return 1;
    const DWORD pid = GetCurrentProcessId();
    const wchar_t *classes[] = {L"Qt6QWindowIcon", L"CefBrowserWindow", L"Chrome_WidgetWin_1"};
    const WindowFramework expected[] = {WindowFramework::Qt, WindowFramework::Cef,
                                         WindowFramework::Chromium};
    for (int i = 0; i < 3; ++i) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = classes[i];
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(0, classes[i], L"framework", WS_OVERLAPPEDWINDOW,
                                      0, 0, 32, 32, nullptr, nullptr, wc.hInstance, nullptr);
        if (!check(window != nullptr, "framework fixture create")) return 1;
        if (!check(yiuk::vision::detectWindowFramework(quintptr(window), pid) == expected[i],
                   "framework class detection")) {
            DestroyWindow(window);
            UnregisterClassW(classes[i], wc.hInstance);
            return 1;
        }
        DestroyWindow(window);
        UnregisterClassW(classes[i], wc.hInstance);
    }
    std::puts("Framework compatibility OK");
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    return test();
}

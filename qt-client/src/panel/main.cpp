// yiuk-activity-panel：极简悬浮 Dock（独立进程）
//
// 采用 WS_POPUP + DWM Acrylic 毛玻璃 + DirectComposition / Direct2D / DirectWrite 硬件合成自绘。
// 父客户端通过 stdin 写入协议行；用户点击终止会话按钮时通过 stdout 回传 STOP。
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <memory>
#include <string>

#include "panelwindow.h"

namespace {

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

void EnableDpiAwareness() {
    using SetContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (auto setContext =
            reinterpret_cast<SetContextFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                                          "SetProcessDpiAwarenessContext"))) {
        if (setContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
    }
    SetProcessDPIAware();
}

std::wstring Decode(const wchar_t* text) {
    return text ? std::wstring(text) : std::wstring();
}

yiuk::SessionState ParseState(const std::wstring& token) {
    if (token == L"active") return yiuk::SessionState::Active;
    if (token == L"pending") return yiuk::SessionState::Pending;
    if (token == L"closed") return yiuk::SessionState::Closed;
    return yiuk::SessionState::None;
}

yiuk::PanelParams ParseArguments() {
    yiuk::PanelParams params;
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) return params;
    for (int i = 1; i + 1 < count; i += 2) {
        const std::wstring flag = argv[i];
        const std::wstring value = Decode(argv[i + 1]);
        if (flag == L"--title") params.title = value;
        else if (flag == L"--label") params.label = value;
        else if (flag == L"--status") params.status = value;
        else if (flag == L"--state") params.state = ParseState(value);
        else if (flag == L"--border-style") params.borderStyle = yiuk::ParseBorderStyle(value);
    }
    LocalFree(argv);
    return params;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
    EnableDpiAwareness();
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int exitCode = 0;
    {
        auto panel = std::make_unique<yiuk::PanelWindow>(ParseArguments());
        if (!panel->Create(instance)) {
            if (SUCCEEDED(comHr)) CoUninitialize();
            return 1;
        }
        exitCode = panel->RunMessageLoop();
    }
    if (SUCCEEDED(comHr)) CoUninitialize();
    return exitCode;
}

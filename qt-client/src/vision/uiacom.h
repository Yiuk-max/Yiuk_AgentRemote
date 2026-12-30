#pragma once

#include <QString>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>

namespace yiuk::vision::uia {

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

inline QString takeBstr(BSTR value) {
    if (value == nullptr) return QString();
    const QString text = QString::fromWCharArray(value, static_cast<int>(SysStringLen(value)));
    SysFreeString(value);
    return text;
}

// 在发起跨进程 UIA / PrintWindow 调用前快速探测目标窗口消息循环是否存活，
// 避免单个无响应窗口（如卡顿的投屏、模态弹窗或挂起进程）无限期拖住原生工作线程。
inline bool windowResponds(HWND window, UINT timeoutMs = 400) {
    if (window == nullptr || !IsWindow(window) || IsHungAppWindow(window)) return false;
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, timeoutMs, &result) != 0;
}

// 创建带硬超时上限的 UIA 客户端（优先 CUIAutomation8 + IUIAutomation2），
// 防止默认的 20s+ 跨进程 COM/RPC 超时把原生工作线程与 DeviceGate 长时间卡死。
inline bool createAutomation(ComPtr<IUIAutomation> *out, DWORD connectionTimeoutMs = 1500,
                             DWORD transactionTimeoutMs = 2500) {
    if (out == nullptr) return false;
    out->reset();
    HRESULT hr = CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IUIAutomation), reinterpret_cast<void **>(out->out()));
    if (FAILED(hr) || !(*out)) {
        hr = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                              __uuidof(IUIAutomation), reinterpret_cast<void **>(out->out()));
    }
    if (FAILED(hr) || !(*out)) return false;
    ComPtr<IUIAutomation2> automation2;
    if (SUCCEEDED((*out)->QueryInterface(__uuidof(IUIAutomation2),
                                         reinterpret_cast<void **>(automation2.out()))) &&
        automation2) {
        automation2->put_ConnectionTimeout(connectionTimeoutMs);
        automation2->put_TransactionTimeout(transactionTimeoutMs);
    }
    return true;
}

}  // namespace yiuk::vision::uia

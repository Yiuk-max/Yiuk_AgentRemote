#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>

#include <cstdint>
#include <string>

#include "paneltypes.h"

namespace yiuk {

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            Reset();
            ptr = other.ptr;
            other.ptr = nullptr;
        }
        return *this;
    }

    void Reset() {
        if (ptr) {
            ptr->Release();
            ptr = nullptr;
        }
    }

    T* Get() const { return ptr; }
    T* operator->() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
    T** Put() {
        Reset();
        return &ptr;
    }

private:
    T* ptr = nullptr;
};

// 极简磨砂玻璃悬浮 Dock：
// - WS_POPUP + WS_EX_NOREDIRECTIONBITMAP + WS_EX_TOPMOST
// - DWM Acrylic 实时毛玻璃 + DWMWA_WINDOW_CORNER_PREFERENCE 原生平滑圆角与默认阴影
// - DirectComposition + Direct2D + DirectWrite 预乘 Alpha 自绘（细微磨砂噪点 + 玻璃高光边 + | 分隔 + 圆中有方终止按钮）
class PanelWindow {
public:
    explicit PanelWindow(PanelParams params);
    ~PanelWindow();

    PanelWindow(const PanelWindow&) = delete;
    PanelWindow& operator=(const PanelWindow&) = delete;

    bool Create(HINSTANCE instance);
    int RunMessageLoop();

private:
    struct Line {
        Kind kind = Kind::Info;
        std::wstring text;
        bool valid = false;
    };

    struct MorphLayout {
        D2D1_RECT_F pill{};
        float ballCx = 0.0f;
        float radius = 0.0f;
        float capsuleAlpha = 0.0f;
        float expandFactor = 0.0f;
        float contentAlpha = 0.0f;
        float stopAlpha = 0.0f;
    };

    static LRESULT CALLBACK WndProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam);

    void HandleProtocolLine(const std::wstring& line);
    void ApplySessionState(SessionState nextState);
    void AppendEntry(Kind kind, const std::wstring& text);
    void SendToParent(const std::wstring& line) const;

    void StartExpand();
    void BeginClose();
    void EnsureFastTimer();

    void ConfigureWindowFrame();
    bool InitGraphics();
    bool ResizeSwapChain();
    bool EnsureTextResources();
    void ReleaseDeviceResources();

    void UpdateMetrics();
    float S(float value) const { return value * scale; }
    D2D1_RECT_F FullPillRect() const;
    MorphLayout ComputeMorphLayout() const;
    D2D1_RECT_F PillRect() const;
    D2D1_RECT_F StopRect() const;
    bool InPill(POINT point) const;
    bool InStop(POINT point) const;
    bool SessionActive() const { return params.state == SessionState::Active; }
    bool BorderAnimRunning() const {
        return !closing && SessionActive() && params.borderStyle != BorderStyle::None;
    }

    void Tick();
    bool Present();
    void Draw();
    void DrawCapsule(const MorphLayout& layout);
    void DrawBorderEffect(const MorphLayout& layout);
    void DrawFeed(const MorphLayout& layout);
    void DrawFeedLine(const Line& line, float left, float right, float centerY, float alpha);
    void DrawDivider(const MorphLayout& layout);
    void DrawStop(const MorphLayout& layout);

    void ShowContextMenu();
    void ResetPosition();
    void LoadState();
    void SaveState();
    void DefaultPosition(POINT* point) const;
    void ClampPosition(int* x, int* y) const;
    bool FindTopCenterSnapTarget(int x, int y, POINT* outTarget) const;
    void StartSnapAnimation(int targetX, int targetY);
    void CancelSnapAnimation();
    bool IsInBottomRightQuadrant() const;

    HWND window = nullptr;
    PanelParams params;
    int dpi = 96;
    float scale = 1.0f;
    int width = 0;
    int visualHeight = 0;
    int height = 0;

    Line current;
    Line previous;
    uint64_t transitionStart = 0;
    uint64_t now = 0;
    uint64_t lastActionAt = 0;
    uint64_t sessionEndedAt = 0;
    double borderAnimOriginMs = 0.0;
    float morphProgress = 0.0f;
    float morphFrom = 0.0f;
    float morphTarget = 1.0f;
    uint64_t morphStart = 0;
    bool closing = false;
    bool entranceRise = false;
    bool readyToDestroy = false;
    bool fastTimer = false;

    bool hoverStop = false;
    bool pressedStop = false;
    bool dragging = false;
    bool dragMoved = false;
    bool inSnapZoneDuringDrag = false;
    bool snapAnimActive = false;
    POINT snapFrom{};
    POINT snapTo{};
    POINT snapLastPos{};
    double snapStartMs = 0.0;
    double snapDurationMs = 340.0;
    POINT dragOrigin{};
    RECT dragRect{};
    bool trackingMouse = false;
    POINT initialPos{};

    // Direct3D / DXGI / DirectComposition / Direct2D / DirectWrite
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2dContext;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID2D1Bitmap1> targetBitmap;
    ComPtr<IDCompositionDevice> dcompDevice;
    ComPtr<IDCompositionTarget> dcompTarget;
    ComPtr<IDCompositionVisual> dcompVisual;
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<IDWriteTextFormat> textFormat;
    float cachedFontPx = 0.0f;
    int swapWidth = 0;
    int swapHeight = 0;
};

}  // namespace yiuk

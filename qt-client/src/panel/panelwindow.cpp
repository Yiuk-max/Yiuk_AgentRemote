#include "panelwindow.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

#include "panelpipe.h"
#include "resource.h"

namespace yiuk {
namespace {

const wchar_t* kWindowClass = L"YiukActivityDock";
constexpr UINT_PTR kTimerTick = 1;
constexpr UINT kMenuResetPos = 1;
constexpr UINT kMenuClose = 2;

constexpr uint64_t kTransitionMs = 220;
constexpr uint64_t kEntranceDurationMs = 540;
constexpr uint64_t kMorphDurationMs = 340;
constexpr uint64_t kIdleThinkingDelayMs = 30000;
constexpr uint64_t kAutoCloseAfterEndMs = 20000;
constexpr double kWhiteCometPeriodMs = 2800.0;
constexpr double kRainbowPeriodMs = 2800.0;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kBallPhaseSplit = 0.28f;
constexpr float kEntranceAppearEnd = 0.24f;
constexpr float kEntranceRiseEnd = 0.56f;
constexpr int kFastIntervalMs = 8;
constexpr int kIdleIntervalMs = 250;

// 与 Codex 悬浮胶囊一致的比例（96 DPI 基准）：两侧完整半圆胶囊圆角（radius = kPillHeight / 2）
constexpr float kPillWidth = 186.0f;
constexpr float kPillHeight = 36.0f;
constexpr float kMarginSide = 6.0f;
constexpr float kMarginTop = 2.0f;
constexpr float kMarginBottom = 6.0f;
constexpr float kRiseTravel = 34.0f;

#ifndef DWMWA_NCRENDERING_POLICY
#define DWMWA_NCRENDERING_POLICY 2
#endif
#ifndef DWMNCRP_DISABLED
#define DWMNCRP_DISABLED 1
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_DONOTROUND
#define DWMWCP_DONOTROUND 1
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_NONE
#define DWMWA_COLOR_NONE 0xFFFFFFFEu
#endif

D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, std::max(0.0f, std::min(1.0f, a)));
}

D2D1_COLOR_F Hsva(float hue, float sat, float val, float alpha) {
    float h = hue - std::floor(hue);
    const float h6 = h * 6.0f;
    const int sector = static_cast<int>(std::floor(h6)) % 6;
    const float f = h6 - std::floor(h6);
    const float p = val * (1.0f - sat);
    const float q = val * (1.0f - f * sat);
    const float t = val * (1.0f - (1.0f - f) * sat);
    float r = val, g = t, b = p;
    switch (sector) {
        case 0: r = val; g = t;   b = p;   break;
        case 1: r = q;   g = val; b = p;   break;
        case 2: r = p;   g = val; b = t;   break;
        case 3: r = p;   g = q;   b = val; break;
        case 4: r = t;   g = p;   b = val; break;
        case 5: r = val; g = p;   b = q;   break;
    }
    return D2D1::ColorF(r, g, b, std::max(0.0f, std::min(1.0f, alpha)));
}

// 沿胶囊外框按归一化弧长 s ∈ [0, 1) 顺时针采样坐标（起点为顶部直边左端）
D2D1_POINT_2F SampleCapsulePerimeter(float left, float top, float right, float bottom, float r, float s) {
    s -= std::floor(s);
    const float w = std::max(0.0f, right - left);
    const float h = std::max(0.0f, bottom - top);
    const float radius = std::min(r, std::min(w, h) * 0.5f);
    const float straight = std::max(0.0f, w - 2.0f * radius);
    const float arc = kPi * radius;
    const float perimeter = 2.0f * straight + 2.0f * arc;
    if (perimeter <= 1e-4f) {
        return D2D1::Point2F((left + right) * 0.5f, (top + bottom) * 0.5f);
    }

    float d = s * perimeter;
    const float cy = (top + bottom) * 0.5f;

    // 1. 顶部直边：左 -> 右（顺时针）
    if (d < straight) {
        return D2D1::Point2F(left + radius + d, top);
    }
    d -= straight;

    // 2. 右侧半圆：-pi/2 -> +pi/2（顺时针）
    if (d < arc) {
        const float angle = -kPi * 0.5f + (radius > 1e-4f ? (d / radius) : 0.0f);
        return D2D1::Point2F((right - radius) + radius * std::cos(angle),
                             cy + radius * std::sin(angle));
    }
    d -= arc;

    // 3. 底部直边：右 -> 左（顺时针）
    if (d < straight) {
        return D2D1::Point2F(right - radius - d, bottom);
    }
    d -= straight;

    // 4. 左侧半圆：+pi/2 -> +3*pi/2（顺时针）
    const float angle = kPi * 0.5f + (radius > 1e-4f ? (d / radius) : 0.0f);
    return D2D1::Point2F((left + radius) + radius * std::cos(angle),
                         cy + radius * std::sin(angle));
}

// 严格收敛为 pi dark 主题的 7 色体系：白色、浅白(#dee0e1)、灰色(#9da5a9)、蓝色(#69add0)、紫色(#a798d7)、黄色(#cd9a22)、红色(#ea7f81)
D2D1_COLOR_F KindInk(Kind kind, float alpha = 1.0f) {
    switch (kind) {
        case Kind::Execute:  return Rgba(244, 245, 246, alpha);  // 白色：执行命令
        case Kind::Success:  return Rgba(222, 224, 225, alpha);  // 浅白 (pi text #dee0e1)：完成
        case Kind::Session:  return Rgba(167, 152, 215, alpha);  // 紫色 (pi violet #a798d7)：会话
        case Kind::Read:
        case Kind::Download: return Rgba(105, 173, 208, alpha);  // 蓝色 (pi blue #69add0)：读取 / 下载
        case Kind::Upload:   return Rgba(205, 154,  34, alpha);  // 黄色 (pi yellow #cd9a22)：上传 / 写入
        case Kind::Error:    return Rgba(234, 127, 129, alpha);  // 红色 (pi red #ea7f81)：错误
        case Kind::Output:
        case Kind::Info:
        default:             return Rgba(157, 165, 169, alpha);  // 灰色 (pi muted #9da5a9)：输出 / 常规信息
    }
}

float EaseOutCubic(float t) {
    const float inv = 1.0f - std::max(0.0f, std::min(1.0f, t));
    return 1.0f - inv * inv * inv;
}

float Clamp01(float v) {
    return std::max(0.0f, std::min(1.0f, v));
}

float CubicBezier(float x1, float y1, float x2, float y2, float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    const auto sample = [](float a1, float a2, float s) {
        const float inv = 1.0f - s;
        return 3.0f * inv * inv * s * a1 + 3.0f * inv * s * s * a2 + s * s * s;
    };
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 14; ++i) {
        const float mid = 0.5f * (lo + hi);
        if (sample(x1, x2, mid) < t) lo = mid;
        else hi = mid;
    }
    return sample(y1, y2, 0.5f * (lo + hi));
}

// 退场离开曲线（Exit / Leave Curve）：cubic-bezier(0.4, 0.0, 1.0, 1.0)
float ExitLeaveCurve(float t) {
    return CubicBezier(0.4f, 0.0f, 1.0f, 1.0f, t);
}

// 临界阻尼弹簧曲线：初速度平滑启动、中段快速磁吸、末段无过冲丝滑归位（适合脱手吸附贴顶）
float CriticallyDampedSpring(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    constexpr float kOmega = 7.5f;
    static const float kNorm = 1.0f - (1.0f + kOmega) * std::exp(-kOmega);
    const float raw = 1.0f - (1.0f + kOmega * t) * std::exp(-kOmega * t);
    return Clamp01(raw / kNorm);
}

double HighResNowMs() {
    static const double invFreqMs = [] {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        return freq.QuadPart > 0 ? (1000.0 / static_cast<double>(freq.QuadPart)) : 0.0;
    }();
    if (invFreqMs <= 0.0) return static_cast<double>(GetTickCount64());
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) * invFreqMs;
}

std::wstring Unescape(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\\' && i + 1 < text.size()) {
            const wchar_t next = text[++i];
            if (next == L'n' || next == L'r' || next == L't') out.push_back(L' ');
            else out.push_back(next);
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::wstring CompactSingleLine(const std::wstring& text) {
    std::wstring out;
    out.reserve(std::min<size_t>(text.size(), 120));
    bool lastSpace = true;
    for (const wchar_t ch : text) {
        const bool ws = (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n');
        if (ws) {
            if (!lastSpace && !out.empty()) out.push_back(L' ');
            lastSpace = true;
        } else {
            out.push_back(ch);
            lastSpace = false;
        }
        if (out.size() >= 120) break;
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

std::vector<std::wstring> SplitFields(const std::wstring& line, size_t limit) {
    std::vector<std::wstring> fields;
    size_t start = 0;
    while (fields.size() + 1 < limit) {
        const size_t bar = line.find(L'|', start);
        if (bar == std::wstring::npos) break;
        fields.push_back(line.substr(start, bar - start));
        start = bar + 1;
    }
    fields.push_back(line.substr(start));
    return fields;
}

std::wstring ToLower(std::wstring s) {
    for (wchar_t& ch : s) ch = static_cast<wchar_t>(towlower(ch));
    return s;
}

bool Contains(const std::wstring& haystack, const wchar_t* needle) {
    return haystack.find(needle) != std::wstring::npos;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n' ||
                            s[a] == L'"' || s[a] == L'\'')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n' ||
                     s[b - 1] == L'"' || s[b - 1] == L'\'' || s[b - 1] == L';')) --b;
    return s.substr(a, b - a);
}

std::wstring BaseName(const std::wstring& raw) {
    std::wstring s = Trim(raw);
    const size_t q = s.find(L'(');
    if (q != std::wstring::npos) s = Trim(s.substr(0, q));
    const size_t q2 = s.find(L'（');
    if (q2 != std::wstring::npos) s = Trim(s.substr(0, q2));
    const size_t slash = s.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash + 1 < s.size()) s = s.substr(slash + 1);
    const size_t sp = s.find(L' ');
    if (sp != std::wstring::npos) s = s.substr(0, sp);
    if (s.size() > 18) s = s.substr(0, 15) + L"...";
    return s;
}

bool HasNonAscii(const std::wstring& s) {
    for (const wchar_t ch : s) {
        if (static_cast<unsigned int>(ch) > 0x7Eu) return true;
    }
    return false;
}

// 从命令串中拆出空格分词（支持引号）
std::vector<std::wstring> Tokenize(const std::wstring& cmd) {
    std::vector<std::wstring> tokens;
    size_t i = 0;
    while (i < cmd.size() && tokens.size() < 8) {
        while (i < cmd.size() && (cmd[i] == L' ' || cmd[i] == L'\t')) ++i;
        if (i >= cmd.size()) break;
        if (cmd[i] == L'|' || cmd[i] == L';') break;
        wchar_t quote = 0;
        if (cmd[i] == L'"' || cmd[i] == L'\'') quote = cmd[i++];
        std::wstring tok;
        while (i < cmd.size()) {
            if (quote && cmd[i] == quote) { ++i; break; }
            if (!quote && (cmd[i] == L' ' || cmd[i] == L'\t' || cmd[i] == L'|' || cmd[i] == L';')) break;
            tok.push_back(cmd[i++]);
        }
        if (!tok.empty()) tokens.push_back(tok);
    }
    return tokens;
}

std::wstring FirstTargetArg(const std::vector<std::wstring>& tokens) {
    for (size_t i = 1; i < tokens.size(); ++i) {
        const std::wstring& t = tokens[i];
        if (t.empty() || t[0] == L'-' || t[0] == L'/') continue;
        return BaseName(t);
    }
    return std::wstring();
}

std::wstring ExtractCoords(const std::wstring& s) {
    // 提取形如 (123, 456) 或 123,456 的坐标
    for (size_t i = 0; i < s.size(); ++i) {
        if (!iswdigit(s[i])) continue;
        size_t j = i;
        while (j < s.size() && iswdigit(s[j])) ++j;
        if (j - i > 5 || j >= s.size()) { i = j; continue; }
        size_t k = j;
        while (k < s.size() && s[k] == L' ') ++k;
        if (k >= s.size() || (s[k] != L',' && s[k] != L'，')) { i = j; continue; }
        ++k;
        while (k < s.size() && s[k] == L' ') ++k;
        size_t m = k;
        while (m < s.size() && iswdigit(s[m])) ++m;
        if (m > k && m - k <= 5) {
            return s.substr(i, j - i) + L"," + s.substr(k, m - k);
        }
        i = m;
    }
    return std::wstring();
}

std::wstring SummarizeCommand(Kind& kind, const std::wstring& rawCmd) {
    std::wstring cmd = Trim(rawCmd);
    // 跳过多行脚本前面的空行/注释
    size_t pos = 0;
    while (pos < cmd.size()) {
        size_t eol = cmd.find(L'\n', pos);
        if (eol == std::wstring::npos) eol = cmd.size();
        std::wstring line = Trim(cmd.substr(pos, eol - pos));
        if (!line.empty() && line[0] != L'#') {
            cmd = line;
            break;
        }
        pos = eol + 1;
    }
    const auto tokens = Tokenize(cmd);
    if (tokens.empty()) return L"run cmd";

    const std::wstring firstRaw = BaseName(tokens[0]);
    const std::wstring first = ToLower(firstRaw);
    const std::wstring arg = FirstTargetArg(tokens);
    const auto withArg = [&](const wchar_t* verb) {
        return arg.empty() ? std::wstring(verb) : (std::wstring(verb) + L" " + arg);
    };

    if (first == L"remove-item" || first == L"rm" || first == L"del" || first == L"erase" ||
        first == L"rmdir" || first == L"rd" || first == L"ri") {
        kind = Kind::Upload;
        return withArg(L"delete");
    }
    if (first == L"start-process" || first == L"invoke-item" || first == L"explorer" ||
        first == L"explorer.exe" || first == L"start" || first == L"ii") {
        kind = Kind::Execute;
        return withArg(L"open");
    }
    if (first == L"get-content" || first == L"cat" || first == L"type" || first == L"gc" ||
        first == L"head" || first == L"tail" || first == L"more") {
        kind = Kind::Read;
        return withArg(L"read");
    }
    if (first == L"get-childitem" || first == L"ls" || first == L"dir" || first == L"gci") {
        kind = Kind::Read;
        return withArg(L"list");
    }
    if (first == L"set-content" || first == L"out-file" || first == L"add-content" ||
        first == L"new-item" || first == L"mkdir" || first == L"md" || first == L"sc" || first == L"ni") {
        kind = Kind::Upload;
        return withArg(L"write");
    }
    if (first == L"copy-item" || first == L"cp" || first == L"copy" || first == L"xcopy" || first == L"robocopy") {
        kind = Kind::Upload;
        return withArg(L"copy");
    }
    if (first == L"move-item" || first == L"mv" || first == L"move" || first == L"rename-item" || first == L"ren") {
        kind = Kind::Upload;
        return withArg(L"move");
    }
    if (first == L"stop-process" || first == L"taskkill" || first == L"kill" || first == L"spps") {
        kind = Kind::Execute;
        return withArg(L"kill");
    }
    if (first == L"compress-archive" || first == L"tar" || first == L"zip" || first == L"7z") {
        kind = Kind::Upload;
        return withArg(L"pack");
    }
    if (first == L"expand-archive" || first == L"unzip") {
        kind = Kind::Execute;
        return withArg(L"unzip");
    }
    if (first == L"invoke-webrequest" || first == L"invoke-restmethod" || first == L"curl" ||
        first == L"curl.exe" || first == L"wget" || first == L"iwr" || first == L"irm") {
        kind = Kind::Download;
        return withArg(L"fetch");
    }
    if (first == L"start-sleep" || first == L"sleep" || first == L"timeout") {
        kind = Kind::Info;
        return L"waiting...";
    }
    if (first == L"git" || first == L"git.exe") {
        kind = Kind::Execute;
        return arg.empty() ? L"git" : (L"git " + ToLower(arg));
    }
    if (first == L"cmake" || first == L"ninja" || first == L"make" || first == L"cargo" ||
        first == L"msbuild") {
        kind = Kind::Execute;
        return withArg(L"build");
    }
    if (first == L"go" || first == L"python" || first == L"python.exe" || first == L"py" ||
        first == L"node" || first == L"npm" || first == L"pwsh" || first == L"powershell") {
        kind = Kind::Execute;
        return arg.empty() ? (L"run " + first) : (first + L" " + arg);
    }

    kind = Kind::Execute;
    return firstRaw.empty() ? L"run cmd" : (L"run " + firstRaw);
}

std::wstring SummarizeNativeOp(Kind& kind, const std::wstring& opRaw, const std::wstring& fullText) {
    const std::wstring op = ToLower(Trim(opRaw));
    const std::wstring coords = ExtractCoords(fullText);

    if (Contains(op, L"click_target") || Contains(op, L"click")) {
        kind = Kind::Execute;
        return coords.empty() ? L"click" : (L"click " + coords);
    }
    if (Contains(op, L"drag")) { kind = Kind::Execute; return L"drag"; }
    if (Contains(op, L"type_text") || Contains(op, L"type")) { kind = Kind::Execute; return L"type text"; }
    if (Contains(op, L"press_keys") || Contains(op, L"key")) { kind = Kind::Execute; return L"press keys"; }
    if (Contains(op, L"screenshot")) { kind = Kind::Read; return L"screenshot"; }
    if (Contains(op, L"list_windows")) { kind = Kind::Read; return L"list windows"; }
    if (Contains(op, L"inspect_window") || Contains(op, L"inspect")) { kind = Kind::Read; return L"read ui"; }
    if (Contains(op, L"find_image") || Contains(op, L"find")) { kind = Kind::Read; return L"find screen"; }
    if (Contains(op, L"save_template")) { kind = Kind::Upload; return L"save template"; }
    if (Contains(op, L"wait")) { kind = Kind::Info; return L"waiting..."; }
    if (Contains(op, L"browser.open") || op == L"open") { kind = Kind::Execute; return L"open browser"; }
    if (Contains(op, L"browser.targets")) { kind = Kind::Read; return L"list tabs"; }
    if (Contains(op, L"browser.snapshot")) { kind = Kind::Read; return L"read page"; }
    if (Contains(op, L"browser.act")) { kind = Kind::Execute; return L"browser act"; }
    if (Contains(op, L"act_on_element")) { kind = Kind::Execute; return L"act ui"; }
    if (Contains(op, L"window_action")) { kind = Kind::Execute; return L"window act"; }

    const size_t dot = op.find_last_of(L'.');
    const std::wstring shortOp = (dot != std::wstring::npos && dot + 1 < op.size()) ? op.substr(dot + 1) : op;
    kind = Kind::Execute;
    return shortOp.empty() ? L"action" : shortOp;
}

// 过滤噪音并把原始协议日志浓缩为简洁的 "动作 内容"
bool SummarizeActivity(Kind& kind, const std::wstring& rawText, std::wstring& outText) {
    std::wstring text = Trim(rawText);
    if (text.empty()) return false;
    const std::wstring lower = ToLower(text);

    // 1. 噪音过滤：跳过重复启动行
    if (Contains(text, L"本机已启动 PowerShell 任务")) return false;

    // 2. 会话生命周期
    if (Contains(text, L"正在终止")) { kind = Kind::Info; outText = L"stopping..."; return true; }
    if (Contains(text, L"用户已批准") || Contains(text, L"直接连接") || Contains(text, L"会话已连接")) {
        kind = Kind::Session; outText = L"start session"; return true;
    }
    if (Contains(text, L"收到 Agent 协助请求") || Contains(lower, L"pending_approval")) {
        kind = Kind::Session; outText = L"waiting..."; return true;
    }
    if (Contains(text, L"用户询问结束")) { kind = Kind::Info; outText = L"reply sent"; return true; }
    if (Contains(text, L"用户询问")) { kind = Kind::Session; outText = L"waiting reply..."; return true; }
    if (Contains(text, L"用户已拒绝")) { kind = Kind::Error; outText = L"failed auth"; return true; }
    if (Contains(text, L"会话已断开") || Contains(text, L"会话中断") || Contains(text, L"会话已过期") ||
        Contains(text, L"结束会话")) {
        kind = Kind::Info; outText = L"closed session"; return true;
    }
    if (Contains(text, L"平台会话状态：")) return false;

    // 3. 文件下载（read）
    if (Contains(text, L"文件下载")) {
        if (Contains(text, L"失败") || Contains(text, L"被拒绝") || Contains(text, L"已停止")) {
            kind = Kind::Error; outText = L"failed read"; return true;
        }
        if (Contains(text, L"取消")) {
            kind = Kind::Info; outText = L"cancel read"; return true;
        }
        if (Contains(text, L"完成")) {
            kind = Kind::Success; outText = L"read done"; return true;
        }
    }
    constexpr std::wstring_view kDownloadPrefix = L"Agent 请求下载文件 ";
    if (const size_t p = text.find(kDownloadPrefix); p != std::wstring::npos) {
        kind = Kind::Download;
        const std::wstring name = BaseName(text.substr(p + kDownloadPrefix.size()));
        outText = (name.empty() || HasNonAscii(name)) ? L"read file" : (L"read " + name);
        return true;
    }

    // 4. 文件上传（upload / write）
    if (Contains(text, L"文件上传")) {
        if (Contains(text, L"失败") || Contains(text, L"被拒绝") || Contains(text, L"已停止")) {
            kind = Kind::Error; outText = L"failed upload"; return true;
        }
        if (Contains(text, L"取消")) {
            kind = Kind::Info; outText = L"cancel upload"; return true;
        }
        if (Contains(text, L"完成")) {
            kind = Kind::Success; outText = L"upload done"; return true;
        }
    }
    constexpr std::wstring_view kUploadPrefix = L"Agent 开始上传文件 ";
    if (const size_t p = text.find(kUploadPrefix); p != std::wstring::npos) {
        kind = Kind::Upload;
        const std::wstring name = BaseName(text.substr(p + kUploadPrefix.size()));
        outText = (name.empty() || HasNonAscii(name)) ? L"upload file" : (L"upload " + name);
        return true;
    }

    // 5. PowerShell 命令执行
    if (const size_t ps = text.find(L"PowerShell>"); ps != std::wstring::npos) {
        outText = SummarizeCommand(kind, text.substr(ps + 11));
        return true;
    }
    if (Contains(text, L"已超时")) { kind = Kind::Error; outText = L"failed timeout"; return true; }
    if (Contains(text, L"Agent 请求停止任务")) { kind = Kind::Info; outText = L"stop task"; return true; }

    // 6. 原生操作
    if (const size_t p = text.find(L"Agent 请求原生操作 "); p != std::wstring::npos) {
        outText = SummarizeNativeOp(kind, text.substr(p + 13), text);
        return true;
    }
    if (const size_t p = text.find(L"原生操作 "); p != std::wstring::npos) {
        if (Contains(text, L"\"ok\":false")) {
            kind = Kind::Error; outText = L"failed action"; return true;
        }
        if (Contains(text, L"已完成 ") && Contains(text, L" 步")) {
            kind = Kind::Success; outText = L"done steps"; return true;
        }
        if (Contains(text, L"已读取 ") && Contains(text, L" 个控件")) {
            kind = Kind::Read; outText = L"read ui"; return true;
        }
        // 过滤掉完成后的长 JSON 回包，避免把当前动作顶没
        return false;
    }

    // 7. 跳过纯命令行大段输出噪音
    if (kind == Kind::Output) return false;

    // 8. 通用失败 / 动作兜底
    if (Contains(text, L"失败") || Contains(text, L"被拒绝") || Contains(text, L"错误") ||
        Contains(lower, L"failed") || Contains(lower, L"error")) {
        kind = Kind::Error;
        if (Contains(text, L"打开")) outText = L"failed open";
        else if (Contains(text, L"执行")) outText = L"failed run";
        else if (Contains(text, L"读取")) outText = L"failed read";
        else if (Contains(text, L"删除")) outText = L"failed delete";
        else outText = L"failed";
        return true;
    }

    // 原生操作分发器发出的简短摘要（如 click/type/open）
    if (Contains(lower, L"click")) {
        const std::wstring coords = ExtractCoords(text);
        kind = Kind::Execute;
        outText = coords.empty() ? L"click" : (L"click " + coords);
        return true;
    }
    if (Contains(lower, L"think")) { kind = Kind::Info; outText = L"thinking..."; return true; }
    if (Contains(lower, L"wait")) { kind = Kind::Info; outText = L"waiting..."; return true; }

    // 兜底：保证悬浮栏统一输出简洁英文，不残留半截中文
    std::wstring clean = CompactSingleLine(text);
    if (HasNonAscii(clean)) {
        switch (kind) {
            case Kind::Upload:   outText = L"upload file"; break;
            case Kind::Download: outText = L"read file"; break;
            case Kind::Read:     outText = L"read"; break;
            case Kind::Execute:  outText = L"run task"; break;
            case Kind::Success:  outText = L"done"; break;
            case Kind::Error:    outText = L"failed"; break;
            case Kind::Session:  outText = L"session"; break;
            default:             outText = L"working..."; break;
        }
        return true;
    }
    if (clean.size() > 26) clean = clean.substr(0, 23) + L"...";
    outText = clean;
    return !outText.empty();
}
Kind ParseKind(const std::wstring& token) {
    if (token == L"session") return Kind::Session;
    if (token == L"exec") return Kind::Execute;
    if (token == L"out") return Kind::Output;
    if (token == L"err") return Kind::Error;
    if (token == L"read") return Kind::Read;
    if (token == L"file") return Kind::Download;
    if (token == L"upload") return Kind::Upload;
    if (token == L"ok") return Kind::Success;
    return Kind::Info;
}

SessionState ParseState(const std::wstring& token) {
    if (token == L"active") return SessionState::Active;
    if (token == L"pending") return SessionState::Pending;
    if (token == L"closed") return SessionState::Closed;
    return SessionState::None;
}

UINT QueryDpi(HWND window) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static auto getDpiForWindow =
        reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (getDpiForWindow && window) return getDpiForWindow(window);
    HDC dc = GetDC(nullptr);
    const UINT dpi = dc ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX)) : 96u;
    if (dc) ReleaseDC(nullptr, dc);
    return dpi ? dpi : 96u;
}

std::wstring StatePath() {
    wchar_t module[MAX_PATH] = {0};
    if (GetModuleFileNameW(nullptr, module, MAX_PATH) == 0) return std::wstring();
    std::wstring directory = module;
    const size_t slash = directory.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::wstring();
    directory = directory.substr(0, slash) + L"\\data";
    CreateDirectoryW(directory.c_str(), nullptr);
    directory += L"\\activity-dock.state";
    return directory;
}

}  // namespace

PanelWindow::PanelWindow(PanelParams panelParams) : params(std::move(panelParams)) {}

PanelWindow::~PanelWindow() {
    ReleaseDeviceResources();
}

void PanelWindow::ReleaseDeviceResources() {
    targetBitmap.Reset();
    dcompVisual.Reset();
    dcompTarget.Reset();
    dcompDevice.Reset();
    swapChain.Reset();
    d2dContext.Reset();
    d2dDevice.Reset();
    d3dDevice.Reset();
    swapWidth = 0;
    swapHeight = 0;
}

bool PanelWindow::Create(HINSTANCE instance) {
    dpi = static_cast<int>(QueryDpi(nullptr));
    scale = static_cast<float>(dpi) / 96.0f;
    UpdateMetrics();
    LoadState();

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof cls;
    cls.style = CS_DBLCLKS;
    cls.lpfnWndProc = &PanelWindow::WndProc;
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_YIUK_APP));
    cls.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_YIUK_APP),
        IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = nullptr;
    cls.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    window = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kWindowClass,
        params.title.c_str(),
        WS_POPUP,
        initialPos.x, initialPos.y, width, height,
        nullptr, nullptr, instance, this);
    if (!window) return false;

    dpi = static_cast<int>(QueryDpi(window));
    scale = static_cast<float>(dpi) / 96.0f;
    UpdateMetrics();
    int clampedX = initialPos.x;
    int clampedY = initialPos.y;
    ClampPosition(&clampedX, &clampedY);
    initialPos = POINT{clampedX, clampedY};
    SetWindowPos(window, HWND_TOPMOST, initialPos.x, initialPos.y, width, height, SWP_NOACTIVATE);

    ConfigureWindowFrame();
    if (!InitGraphics()) return false;

    now = GetTickCount64();
    const SessionState initialState = params.state;
    params.state = SessionState::None;
    ApplySessionState(initialState);
    entranceRise = true;
    morphProgress = 0.0f;
    morphFrom = 0.0f;
    morphTarget = 1.0f;
    morphStart = now;
    fastTimer = true;
    Present();
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetTimer(window, kTimerTick, kFastIntervalMs, nullptr);

    StartStdinReader(window);
    return true;
}

// 禁用 DWM 外层矩形边框与外层阴影，使胶囊半圆外侧 100% 透明且仅由 Direct2D 绘制完整半圆胶囊
void PanelWindow::ConfigureWindowFrame() {
    if (!window) return;
    DWORD ncrp = DWMNCRP_DISABLED;
    DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &ncrp, sizeof(ncrp));
    DWORD corner = DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    COLORREF noBorder = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &noBorder, sizeof(noBorder));
}

bool PanelWindow::InitGraphics() {
    if (!d2dFactory) {
        D2D1_FACTORY_OPTIONS options{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                     __uuidof(ID2D1Factory1), &options,
                                     reinterpret_cast<void**>(d2dFactory.Put())))) {
            return false;
        }
    }
    if (!dwriteFactory) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                       __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwriteFactory.Put())))) {
            return false;
        }
    }

    ReleaseDeviceResources();

    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                                   d3dDevice.Put(), nullptr, nullptr);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                               levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                               d3dDevice.Put(), nullptr, nullptr);
        if (FAILED(hr)) return false;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice->QueryInterface(__uuidof(IDXGIDevice),
                                         reinterpret_cast<void**>(dxgiDevice.Put())))) {
        return false;
    }

    if (FAILED(d2dFactory->CreateDevice(dxgiDevice.Get(), d2dDevice.Put()))) return false;
    if (FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dContext.Put()))) return false;
    d2dContext->SetDpi(96.0f, 96.0f);
    d2dContext->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(adapter.Put()))) return false;
    ComPtr<IDXGIFactory2> dxgiFactory;
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2),
                                  reinterpret_cast<void**>(dxgiFactory.Put())))) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(std::max(1, width));
    desc.Height = static_cast<UINT>(std::max(1, height));
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SampleDesc.Count = 1;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(dxgiFactory->CreateSwapChainForComposition(dxgiDevice.Get(), &desc, nullptr, swapChain.Put()))) {
        return false;
    }
    swapWidth = width;
    swapHeight = height;

    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(IDXGISurface),
                                    reinterpret_cast<void**>(surface.Put())))) {
        return false;
    }

    const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (FAILED(d2dContext->CreateBitmapFromDxgiSurface(surface.Get(), &bp, targetBitmap.Put()))) {
        return false;
    }
    d2dContext->SetTarget(targetBitmap.Get());

    if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), __uuidof(IDCompositionDevice),
                                        reinterpret_cast<void**>(dcompDevice.Put())))) {
        return false;
    }
    if (FAILED(dcompDevice->CreateTargetForHwnd(window, TRUE, dcompTarget.Put()))) return false;
    if (FAILED(dcompDevice->CreateVisual(dcompVisual.Put()))) return false;
    if (FAILED(dcompVisual->SetContent(swapChain.Get()))) return false;
    if (FAILED(dcompTarget->SetRoot(dcompVisual.Get()))) return false;
    if (FAILED(dcompDevice->Commit())) return false;

    EnsureTextResources();
    return true;
}

bool PanelWindow::ResizeSwapChain() {
    if (!swapChain || !d2dContext) return InitGraphics();
    if (swapWidth == width && swapHeight == height && targetBitmap) return true;

    d2dContext->SetTarget(nullptr);
    targetBitmap.Reset();

    const HRESULT hr = swapChain->ResizeBuffers(
        2, static_cast<UINT>(std::max(1, width)), static_cast<UINT>(std::max(1, height)),
        DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    if (FAILED(hr)) return InitGraphics();

    swapWidth = width;
    swapHeight = height;

    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(IDXGISurface),
                                    reinterpret_cast<void**>(surface.Put())))) {
        return false;
    }
    const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (FAILED(d2dContext->CreateBitmapFromDxgiSurface(surface.Get(), &bp, targetBitmap.Put()))) {
        return false;
    }
    d2dContext->SetTarget(targetBitmap.Get());
    EnsureTextResources();
    return true;
}

bool PanelWindow::EnsureTextResources() {
    if (!dwriteFactory) return false;
    const float fontPx = S(12.2f);
    if (textFormat && std::abs(fontPx - cachedFontPx) < 0.05f) return true;

    textFormat.Reset();
    if (FAILED(dwriteFactory->CreateTextFormat(
            L"Microsoft YaHei UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            fontPx, L"zh-CN", textFormat.Put()))) {
        return false;
    }
    textFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    textFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    textFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(dwriteFactory->CreateEllipsisTrimmingSign(textFormat.Get(), ellipsis.Put()))) {
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        textFormat->SetTrimming(&trimming, ellipsis.Get());
    }
    cachedFontPx = fontPx;
    return true;
}

int PanelWindow::RunMessageLoop() {
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK PanelWindow::WndProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    PanelWindow* self = nullptr;
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<PanelWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->window = window;
    } else {
        self = reinterpret_cast<PanelWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    return self->Handle(message, wparam, lparam);
}

LRESULT PanelWindow::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_NCHITTEST: {
            if (closing || morphProgress < 0.15f) return HTTRANSPARENT;
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(window, &point);
            return InPill(point) ? HTCLIENT : HTTRANSPARENT;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            ValidateRect(window, nullptr);
            Present();
            return 0;
        case WM_TIMER:
            if (wparam == kTimerTick) Tick();
            return 0;
        case WM_MOUSEMOVE: {
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (!trackingMouse) {
                TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, window, 0};
                trackingMouse = TrackMouseEvent(&track) != FALSE;
            }
            if (dragging) {
                POINT cur{};
                GetCursorPos(&cur);
                const int dx = cur.x - dragOrigin.x;
                const int dy = cur.y - dragOrigin.y;
                if (std::abs(dx) > 2 || std::abs(dy) > 2) dragMoved = true;
                int nx = dragRect.left + dx;
                int ny = dragRect.top + dy;
                ClampPosition(&nx, &ny);
                SetWindowPos(window, HWND_TOPMOST, nx, ny, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE);
                const bool nextInZone = FindTopCenterSnapTarget(nx, ny, nullptr);
                if (nextInZone != inSnapZoneDuringDrag) {
                    inSnapZoneDuringDrag = nextInZone;
                    Present();
                }
                return 0;
            }
            const bool nextStop = InStop(point);
            if (nextStop != hoverStop) {
                hoverStop = nextStop;
                Present();
            }
            SetCursor(LoadCursorW(nullptr, hoverStop ? IDC_HAND : IDC_SIZEALL));
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse = false;
            if (hoverStop) {
                hoverStop = false;
                Present();
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (closing) return 0;
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (morphProgress > 0.7f && InStop(point)) {
                pressedStop = true;
                SetCapture(window);
                Present();
                return 0;
            }
            if (InPill(point)) {
                CancelSnapAnimation();
                dragging = true;
                dragMoved = false;
                GetCursorPos(&dragOrigin);
                GetWindowRect(window, &dragRect);
                SetCapture(window);
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (pressedStop) {
                pressedStop = false;
                ReleaseCapture();
                if (!closing && InStop(point)) {
                    if (SessionActive()) {
                        SendToParent(L"STOP");
                        AppendEntry(Kind::Session, L"正在终止…");
                    } else {
                        BeginClose();
                        return 0;
                    }
                }
                Present();
                return 0;
            }
            if (dragging) {
                dragging = false;
                const bool hadZoneGlow = inSnapZoneDuringDrag;
                inSnapZoneDuringDrag = false;
                ReleaseCapture();
                if (hadZoneGlow) Present();
                if (dragMoved) {
                    RECT curRect{};
                    GetWindowRect(window, &curRect);
                    POINT snapTarget{};
                    if (FindTopCenterSnapTarget(curRect.left, curRect.top, &snapTarget)) {
                        StartSnapAnimation(snapTarget.x, snapTarget.y);
                    } else {
                        SaveState();
                    }
                }
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (closing) return 0;
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (InPill(point) && !InStop(point)) {
                SendToParent(L"SHOW");
            }
            return 0;
        }
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            ShowContextMenu();
            return 0;
        case WM_DPICHANGED: {
            dpi = static_cast<int>(HIWORD(wparam));
            scale = static_cast<float>(dpi) / 96.0f;
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            UpdateMetrics();
            int nx = suggested->left;
            int ny = suggested->top;
            ClampPosition(&nx, &ny);
            SetWindowPos(window, HWND_TOPMOST, nx, ny, width, height,
                         SWP_NOACTIVATE);
            ConfigureWindowFrame();
            ResizeSwapChain();
            Present();
            return 0;
        }
        case WM_CAPTURECHANGED: {
            const bool hadZoneGlow = inSnapZoneDuringDrag;
            dragging = false;
            inSnapZoneDuringDrag = false;
            pressedStop = false;
            if (hadZoneGlow) Present();
            return 0;
        }
        case kMessageLine: {
            auto* payload = reinterpret_cast<std::wstring*>(wparam);
            if (payload) {
                HandleProtocolLine(*payload);
                delete payload;
            }
            return 0;
        }
        case kMessageClosed:
            BeginClose();
            return 0;
        case WM_CLOSE:
            if (!readyToDestroy) {
                BeginClose();
                return 0;
            }
            KillTimer(window, kTimerTick);
            SaveState();
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            ReleaseDeviceResources();
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void PanelWindow::ApplySessionState(SessionState nextState) {
    const uint64_t ts = GetTickCount64();
    const bool wasOpen = (params.state == SessionState::Active || params.state == SessionState::Pending);
    params.state = nextState;

    if (nextState == SessionState::Active) {
        if (lastActionAt == 0 || !wasOpen) lastActionAt = ts;
        if (borderAnimOriginMs <= 0.0 || !wasOpen) borderAnimOriginMs = HighResNowMs();
        sessionEndedAt = 0;
        if (closing && !readyToDestroy) StartExpand();
        if (params.borderStyle != BorderStyle::None) EnsureFastTimer();
    } else if (nextState == SessionState::Pending) {
        sessionEndedAt = 0;
        if (closing && !readyToDestroy) StartExpand();
    } else if (nextState == SessionState::Closed) {
        lastActionAt = 0;
        if (wasOpen || sessionEndedAt == 0) sessionEndedAt = ts;
    } else {
        lastActionAt = 0;
        if (wasOpen) sessionEndedAt = ts;
    }
}

void PanelWindow::EnsureFastTimer() {
    if (!fastTimer && window) {
        fastTimer = true;
        SetTimer(window, kTimerTick, kFastIntervalMs, nullptr);
    }
}

void PanelWindow::StartExpand() {
    now = GetTickCount64();
    closing = false;
    readyToDestroy = false;
    if (morphProgress >= 0.999f && morphTarget == 1.0f && morphStart == 0) return;
    entranceRise = (morphProgress <= 0.05f);
    morphFrom = morphProgress;
    morphTarget = 1.0f;
    morphStart = now;
    EnsureFastTimer();
    Present();
}

void PanelWindow::BeginClose() {
    if (readyToDestroy || closing) return;
    now = GetTickCount64();
    closing = true;
    entranceRise = false;
    CancelSnapAnimation();
    hoverStop = false;
    pressedStop = false;
    if (dragging) {
        dragging = false;
        inSnapZoneDuringDrag = false;
        ReleaseCapture();
    }
    if (morphProgress <= 0.005f) {
        readyToDestroy = true;
        if (window) PostMessageW(window, WM_CLOSE, 0, 0);
        return;
    }
    morphFrom = morphProgress;
    morphTarget = 0.0f;
    morphStart = now;
    EnsureFastTimer();
    Present();
}

void PanelWindow::HandleProtocolLine(const std::wstring& line) {
    if (line.empty()) return;
    const std::vector<std::wstring> fields = SplitFields(line, 5);
    switch (line[0]) {
        case L'H':
            if (fields.size() >= 5) {
                if (!fields[1].empty()) params.title = fields[1];
                params.label = fields[2];
                ApplySessionState(ParseState(fields[3]));
                params.status = fields[4];
            }
            Present();
            return;
        case L'S':
            if (fields.size() >= 3) {
                ApplySessionState(ParseState(fields[1]));
                params.status = fields[2];
            }
            Present();
            return;
        case L'R':
            current = Line{};
            previous = Line{};
            transitionStart = 0;
            if (SessionActive()) lastActionAt = GetTickCount64();
            Present();
            return;
        case L'E':
            if (fields.size() >= 4) {
                AppendEntry(ParseKind(fields[1]), Unescape(fields[3]));
            }
            return;
        case L'A':
            if (params.state == SessionState::Closed) sessionEndedAt = GetTickCount64();
            ShowWindow(window, SW_SHOWNOACTIVATE);
            SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            if (closing && !readyToDestroy) StartExpand();
            else Present();
            return;
        case L'B':
            if (fields.size() >= 2) {
                params.borderStyle = ParseBorderStyle(fields[1]);
                if (BorderAnimRunning()) {
                    if (borderAnimOriginMs <= 0.0) borderAnimOriginMs = HighResNowMs();
                    EnsureFastTimer();
                }
                Present();
            }
            return;
        default:
            return;
    }
}

void PanelWindow::AppendEntry(Kind kind, const std::wstring& rawText) {
    now = GetTickCount64();
    if (SessionActive() && !rawText.empty()) lastActionAt = now;
    std::wstring clean;
    if (!SummarizeActivity(kind, rawText, clean)) return;
    previous = current.valid ? current : Line{};
    transitionStart = now;
    current.kind = kind;
    current.text = clean;
    current.valid = true;

    EnsureFastTimer();
    Present();
}

void PanelWindow::SendToParent(const std::wstring& line) const {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    const int needed = WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return;
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
                        utf8.data(), needed, nullptr, nullptr);
    utf8.push_back('\n');
    DWORD written = 0;
    WriteFile(out, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

void PanelWindow::Tick() {
    now = GetTickCount64();
    bool needRedraw = false;
    bool needFast = false;

    if (morphStart > 0) {
        const uint64_t duration = (entranceRise && !closing) ? kEntranceDurationMs : kMorphDurationMs;
        const uint64_t elapsed = now >= morphStart ? (now - morphStart) : duration;
        if (elapsed < duration) {
            const float raw = static_cast<float>(elapsed) / static_cast<float>(duration);
            const float eased = (entranceRise && !closing) ? raw : ExitLeaveCurve(raw);
            morphProgress = morphFrom + (morphTarget - morphFrom) * eased;
            needRedraw = true;
            needFast = true;
        } else {
            morphStart = 0;
            morphProgress = morphTarget;
            entranceRise = false;
            needRedraw = true;
            if (closing && morphTarget <= 0.0f) {
                Present();
                readyToDestroy = true;
                if (window) PostMessageW(window, WM_CLOSE, 0, 0);
                return;
            }
        }
    }

    if (snapAnimActive && window) {
        const double nowMs = HighResNowMs();
        const double elapsedMs = nowMs >= snapStartMs ? (nowMs - snapStartMs) : snapDurationMs;
        if (elapsedMs < snapDurationMs) {
            const float raw = static_cast<float>(elapsedMs / snapDurationMs);
            const float p = CriticallyDampedSpring(raw);
            const int cx = static_cast<int>(std::lround(
                static_cast<double>(snapFrom.x) + static_cast<double>(snapTo.x - snapFrom.x) * p));
            const int cy = static_cast<int>(std::lround(
                static_cast<double>(snapFrom.y) + static_cast<double>(snapTo.y - snapFrom.y) * p));
            if (cx != snapLastPos.x || cy != snapLastPos.y) {
                snapLastPos = POINT{cx, cy};
                SetWindowPos(window, HWND_TOPMOST, cx, cy, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            }
            needFast = true;
        } else {
            snapAnimActive = false;
            snapLastPos = snapTo;
            SetWindowPos(window, HWND_TOPMOST, snapTo.x, snapTo.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            SaveState();
        }
    }

    if (transitionStart > 0) {
        const uint64_t elapsed = now >= transitionStart ? (now - transitionStart) : kTransitionMs;
        if (elapsed < kTransitionMs) {
            needRedraw = true;
            needFast = true;
        } else {
            transitionStart = 0;
            previous = Line{};
            needRedraw = true;
        }
    }

    // 会话进行中距离上次动作超过 30s 自动切换显示 thinking...
    if (!closing && SessionActive() && lastActionAt > 0 && now >= lastActionAt &&
        (now - lastActionAt) >= kIdleThinkingDelayMs) {
        lastActionAt = now;
        if (!current.valid) {
            current.kind = Kind::Info;
            current.text = L"thinking...";
            current.valid = true;
            needRedraw = true;
        } else if (current.text != L"thinking...") {
            previous = current;
            transitionStart = now;
            current.kind = Kind::Info;
            current.text = L"thinking...";
            current.valid = true;
            needRedraw = true;
            needFast = true;
        }
    }

    // 结束会话后 20s 自动触发收起动画并关闭
    if (!closing && !SessionActive() && params.state != SessionState::Pending &&
        sessionEndedAt > 0 && now >= sessionEndedAt &&
        (now - sessionEndedAt) >= kAutoCloseAfterEndMs) {
        sessionEndedAt = 0;
        BeginClose();
        return;
    }

    if (BorderAnimRunning()) {
        needFast = true;
        needRedraw = true;
    }

    if (needFast != fastTimer && window) {
        fastTimer = needFast;
        SetTimer(window, kTimerTick, fastTimer ? kFastIntervalMs : kIdleIntervalMs, nullptr);
    }

    if (needRedraw) Present();
}

void PanelWindow::UpdateMetrics() {
    width = static_cast<int>(std::lround(S(kPillWidth + kMarginSide * 2.0f)));
    visualHeight = static_cast<int>(std::lround(S(kPillHeight + kMarginTop + kMarginBottom)));
    height = static_cast<int>(std::lround(S(kPillHeight + kMarginTop + kRiseTravel + kMarginBottom)));
}

D2D1_RECT_F PanelWindow::FullPillRect() const {
    const float mx = S(kMarginSide);
    const float mt = S(kMarginTop);
    return D2D1::RectF(mx, mt, static_cast<float>(width) - mx, mt + S(kPillHeight));
}

PanelWindow::MorphLayout PanelWindow::ComputeMorphLayout() const {
    MorphLayout out;
    const D2D1_RECT_F full = FullPillRect();
    const float fullH = full.bottom - full.top;
    const float fullR = fullH * 0.5f;
    // 默认从中间球形展开/收起；仅当位于屏幕右下角 1/4 区域时向右收起/展开
    const bool rightAnchor = IsInBottomRightQuadrant();
    const float ballCx = rightAnchor ? (full.right - fullR) : ((full.left + full.right) * 0.5f);
    const float ballCy = (full.top + full.bottom) * 0.5f;
    out.ballCx = ballCx;
    const float u = Clamp01(morphProgress);

    if (u <= 0.002f) {
        const float startCy = (entranceRise && !closing) ? (ballCy + S(kRiseTravel)) : ballCy;
        out.pill = D2D1::RectF(ballCx, startCy, ballCx, startCy);
        return out;
    }

    if (entranceRise && !closing) {
        const float travel = S(kRiseTravel);
        constexpr float kPi = 3.14159265f;
        const float pressSpreadMax = S(3.0f);

        // 阶段 1：先在下方浮现出正圆球形
        if (u < kEntranceAppearEnd) {
            const float b = u / kEntranceAppearEnd;
            const float curR = fullR * EaseOutCubic(b);
            const float cy = ballCy + travel;
            out.pill = D2D1::RectF(ballCx - curR, cy - curR, ballCx + curR, cy + curR);
            out.radius = curR;
            out.capsuleAlpha = Clamp01(b * 1.45f);
            out.expandFactor = 0.0f;
            out.contentAlpha = 0.0f;
            out.stopAlpha = 0.0f;
            return out;
        }

        // 阶段 2：球形向上顶，顶到顶部极限并轻微压扁蓄力后触发展开
        if (u < kEntranceRiseEnd) {
            const float r = (u - kEntranceAppearEnd) / (kEntranceRiseEnd - kEntranceAppearEnd);
            constexpr float kImpactSplit = 0.82f;
            if (r < kImpactSplit) {
                const float moveT = r / kImpactSplit;
                const float push = CubicBezier(0.28f, 0.0f, 0.78f, 1.0f, moveT);
                const float cy = ballCy + travel * (1.0f - push);
                out.pill = D2D1::RectF(ballCx - fullR, cy - fullR, ballCx + fullR, cy + fullR);
                out.radius = fullR;
                out.capsuleAlpha = 1.0f;
                out.expandFactor = 0.0f;
                out.contentAlpha = 0.0f;
                out.stopAlpha = 0.0f;
                return out;
            }
            const float pressT = (r - kImpactSplit) / (1.0f - kImpactSplit);
            const float squishH = std::sin(pressT * kPi) * S(2.4f);
            const float spreadW = EaseOutCubic(pressT) * pressSpreadMax;
            const float curBottom = full.bottom - squishH;
            const float curLeft = std::max(full.left, ballCx - fullR - spreadW);
            const float curRight = std::min(full.right, ballCx + fullR + spreadW);
            out.pill = D2D1::RectF(curLeft, full.top, curRight, curBottom);
            out.radius = (curBottom - full.top) * 0.5f;
            out.capsuleAlpha = 1.0f;
            out.expandFactor = 0.0f;
            out.contentAlpha = 0.0f;
            out.stopAlpha = 0.0f;
            return out;
        }

        // 阶段 3：顶到不能继续上移后，横向展开为完整胶囊
        const float expand = EaseOutCubic((u - kEntranceRiseEnd) / (1.0f - kEntranceRiseEnd));
        const float left0 = std::max(full.left, ballCx - fullR - pressSpreadMax);
        const float right0 = std::min(full.right, ballCx + fullR + pressSpreadMax);
        const float curLeft = left0 + (full.left - left0) * expand;
        const float curRight = right0 + (full.right - right0) * expand;
        out.pill = D2D1::RectF(curLeft, full.top, curRight, full.bottom);
        out.radius = fullR;
        out.capsuleAlpha = 1.0f;
        out.expandFactor = expand;
        out.contentAlpha = Clamp01((expand - 0.22f) / 0.52f);
        out.stopAlpha = Clamp01((expand - 0.10f) / 0.42f);
        return out;
    }

    if (u < kBallPhaseSplit) {
        // 球形出现 / 缩小消失阶段：保持严格正圆（width == height == 2 * curR）
        const float b = u / kBallPhaseSplit;
        const float curR = fullR * b;
        out.pill = D2D1::RectF(ballCx - curR, ballCy - curR, ballCx + curR, ballCy + curR);
        out.radius = curR;
        out.capsuleAlpha = Clamp01(b * 1.15f);
        out.expandFactor = 0.0f;
        out.contentAlpha = 0.0f;
        out.stopAlpha = 0.0f;
        return out;
    }

    // 胶囊横向展开 / 收拢阶段：居中锚点时向两侧对称展开/向中心收拢，右下角 1/4 时右端固定向右收拢
    const float expand = (u - kBallPhaseSplit) / (1.0f - kBallPhaseSplit);
    const float left0 = ballCx - fullR;
    const float right0 = ballCx + fullR;
    const float curLeft = left0 + (full.left - left0) * expand;
    const float curRight = right0 + (full.right - right0) * expand;
    out.pill = D2D1::RectF(curLeft, full.top, curRight, full.bottom);
    out.radius = fullR;
    out.capsuleAlpha = 1.0f;
    out.expandFactor = expand;
    out.contentAlpha = Clamp01((expand - 0.18f) / 0.52f);
    out.stopAlpha = Clamp01((expand - 0.08f) / 0.42f);
    return out;
}

D2D1_RECT_F PanelWindow::PillRect() const {
    return ComputeMorphLayout().pill;
}

D2D1_RECT_F PanelWindow::StopRect() const {
    const D2D1_RECT_F full = FullPillRect();
    const MorphLayout layout = ComputeMorphLayout();
    const float d = S(22.0f);
    const float fullStopCx = full.right - S(7.5f) - d * 0.5f;
    const float cx = layout.ballCx + (fullStopCx - layout.ballCx) * layout.expandFactor;
    const float y = full.top + ((full.bottom - full.top) - d) * 0.5f;
    return D2D1::RectF(cx - d * 0.5f, y, cx + d * 0.5f, y + d);
}

bool PanelWindow::InPill(POINT point) const {
    const D2D1_RECT_F p = PillRect();
    const float r = (p.bottom - p.top) * 0.5f;
    if (point.x < p.left || point.x > p.right || point.y < p.top || point.y > p.bottom) return false;
    const float cy = (p.top + p.bottom) * 0.5f;
    if (point.x < p.left + r) {
        const float dx = static_cast<float>(point.x) - (p.left + r);
        const float dy = static_cast<float>(point.y) - cy;
        return dx * dx + dy * dy <= r * r;
    }
    if (point.x > p.right - r) {
        const float dx = static_cast<float>(point.x) - (p.right - r);
        const float dy = static_cast<float>(point.y) - cy;
        return dx * dx + dy * dy <= r * r;
    }
    return true;
}

bool PanelWindow::InStop(POINT point) const {
    const D2D1_RECT_F r = StopRect();
    return point.x >= r.left && point.x <= r.right &&
           point.y >= r.top && point.y <= r.bottom;
}

bool PanelWindow::Present() {
    if (!window || width <= 0 || height <= 0) return false;
    if (!ResizeSwapChain()) return false;

    d2dContext->BeginDraw();
    Draw();
    HRESULT hr = d2dContext->EndDraw();
    if (SUCCEEDED(hr)) {
        hr = swapChain->Present(1, 0);
    }
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (InitGraphics()) {
            d2dContext->BeginDraw();
            Draw();
            d2dContext->EndDraw();
            swapChain->Present(1, 0);
        }
    }
    return true;
}

void PanelWindow::Draw() {
    d2dContext->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    d2dContext->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    const MorphLayout layout = ComputeMorphLayout();
    if (layout.capsuleAlpha <= 0.004f || layout.radius <= 0.2f) return;
    DrawCapsule(layout);
    DrawFeed(layout);
    DrawDivider(layout);
    DrawStop(layout);
}

void PanelWindow::DrawCapsule(const MorphLayout& layout) {
    const D2D1_RECT_F pill = layout.pill;
    const float r = layout.radius;
    const float alpha = layout.capsuleAlpha;

    // 轻微柔和贴底阴影
    for (int i = 3; i >= 1; --i) {
        const float sp = static_cast<float>(i) * S(1.2f);
        const float drop = static_cast<float>(i) * S(0.55f);
        const float a = (4 - i) * 0.06f * alpha;
        ComPtr<ID2D1SolidColorBrush> sb;
        if (SUCCEEDED(d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, a), sb.Put()))) {
            const D2D1_ROUNDED_RECT sr = D2D1::RoundedRect(
                D2D1::RectF(pill.left - sp, pill.top - sp * 0.4f + drop,
                            pill.right + sp, pill.bottom + sp * 0.8f + drop),
                r + sp, r + sp);
            d2dContext->FillRoundedRectangle(sr, sb.Get());
        }
    }

    // Codex 同款纯黑底色 (#141414 = RGB 20,20,20)
    ComPtr<ID2D1SolidColorBrush> fillBrush;
    if (SUCCEEDED(d2dContext->CreateSolidColorBrush(Rgba(20, 20, 20, alpha), fillBrush.Put()))) {
        d2dContext->FillRoundedRectangle(D2D1::RoundedRect(pill, r, r), fillBrush.Get());
    }

    // 拖动进入顶部吸附区时轻度提亮边框并在顶部中央呈现极细微光条，提示松手即吸附贴顶
    const bool hasDynamicBorder = SessionActive() && params.borderStyle != BorderStyle::None && !inSnapZoneDuringDrag;
    const D2D1_COLOR_F borderColor = inSnapZoneDuringDrag
        ? Rgba(170, 212, 255, 0.44f * alpha)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, (hasDynamicBorder ? 0.06f : 0.025f) * alpha);
    const float borderStroke = inSnapZoneDuringDrag ? 1.25f : 1.0f;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    if (SUCCEEDED(d2dContext->CreateSolidColorBrush(borderColor, borderBrush.Put()))) {
        const D2D1_ROUNDED_RECT inset = D2D1::RoundedRect(
            D2D1::RectF(pill.left + 0.5f, pill.top + 0.5f, pill.right - 0.5f, pill.bottom - 0.5f),
            std::max(0.0f, r - 0.5f), std::max(0.0f, r - 0.5f));
        d2dContext->DrawRoundedRectangle(inset, borderBrush.Get(), borderStroke);
    }

    if (hasDynamicBorder) {
        DrawBorderEffect(layout);
    }

    if (inSnapZoneDuringDrag) {
        ComPtr<ID2D1SolidColorBrush> barBrush;
        if (SUCCEEDED(d2dContext->CreateSolidColorBrush(Rgba(206, 232, 255, 0.72f * alpha), barBrush.Put()))) {
            const float cx = (pill.left + pill.right) * 0.5f;
            const float halfW = S(16.0f);
            const float barH = S(2.0f);
            const float barY = pill.top + S(2.2f);
            const D2D1_ROUNDED_RECT bar = D2D1::RoundedRect(
                D2D1::RectF(cx - halfW, barY, cx + halfW, barY + barH),
                barH * 0.5f, barH * 0.5f);
            d2dContext->FillRoundedRectangle(bar, barBrush.Get());
        }
    }
}

void PanelWindow::DrawBorderEffect(const MorphLayout& layout) {
    const float effectAlpha = layout.capsuleAlpha * Clamp01(layout.expandFactor * 1.25f);
    if (effectAlpha <= 0.01f) return;

    const float inset = std::max(0.8f, S(0.95f));
    const float left = layout.pill.left + inset;
    const float top = layout.pill.top + inset;
    const float right = layout.pill.right - inset;
    const float bottom = layout.pill.bottom - inset;
    const float w = right - left;
    const float h = bottom - top;
    if (w <= 2.0f || h <= 2.0f) return;
    const float r = std::min(std::max(0.5f, layout.radius - inset), std::min(w, h) * 0.5f);

    const double elapsedMs = std::max(0.0, HighResNowMs() - borderAnimOriginMs);

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), brush.Put()))) {
        return;
    }

    D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    ComPtr<ID2D1StrokeStyle> roundStroke;
    d2dFactory->CreateStrokeStyle(strokeProps, nullptr, 0, roundStroke.Put());

    if (params.borderStyle == BorderStyle::WhiteComet) {
        const float phase = static_cast<float>(std::fmod(elapsedMs / kWhiteCometPeriodMs, 1.0));
        constexpr float kTrailLen = 0.42f;
        constexpr int kTrailSteps = 56;
        constexpr float kPeakT = 0.88f;

        for (int comet = 0; comet < 2; ++comet) {
            const float headS = phase + 0.5f * static_cast<float>(comet);

            // 先铺一层柔和外晕，再叠一层锐利纯白渐变细线（无圆点，前缘柔化、尾部平滑递减）
            for (int pass = 0; pass < 2; ++pass) {
                for (int i = 0; i < kTrailSteps; ++i) {
                    const float t0 = static_cast<float>(i) / static_cast<float>(kTrailSteps);
                    const float t1 = static_cast<float>(i + 1) / static_cast<float>(kTrailSteps);
                    const float tm = 0.5f * (t0 + t1);
                    const float s0 = headS - kTrailLen * (1.0f - t0);
                    const float s1 = headS - kTrailLen * (1.0f - t1);

                    float env = 0.0f;
                    if (tm <= kPeakT) {
                        const float u = tm / kPeakT;
                        env = u * u * (0.25f + 0.75f * u);
                    } else {
                        const float v = (1.0f - tm) / (1.0f - kPeakT);
                        env = std::sin(v * kPi * 0.5f);
                    }
                    const float passAlpha = (pass == 0) ? 0.18f : 0.94f;
                    const float segAlpha = env * passAlpha * effectAlpha;
                    if (segAlpha <= 0.005f) continue;

                    const D2D1_POINT_2F p0 = SampleCapsulePerimeter(left, top, right, bottom, r, s0);
                    const D2D1_POINT_2F p1 = SampleCapsulePerimeter(left, top, right, bottom, r, s1);
                    const float strokeW = (pass == 0) ? S(2.4f) : S(0.60f + 0.68f * env);
                    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, segAlpha));
                    d2dContext->DrawLine(p0, p1, brush.Get(), strokeW, roundStroke.Get());
                }
            }
        }
        return;
    }

    if (params.borderStyle == BorderStyle::Rainbow) {
        const float phase = static_cast<float>(std::fmod(elapsedMs / kRainbowPeriodMs, 1.0));
        constexpr int kRainbowSteps = 96;
        const float glowStrokeW = S(2.5f);
        const float lineStrokeW = S(1.25f);

        // 先铺一层极轻外晕，再叠一层锐利彩虹细线，整体按顺时针流转
        for (int pass = 0; pass < 2; ++pass) {
            const float strokeW = (pass == 0) ? glowStrokeW : lineStrokeW;
            const float passAlpha = (pass == 0) ? 0.14f : 0.90f;
            for (int i = 0; i < kRainbowSteps; ++i) {
                const float s0 = static_cast<float>(i) / static_cast<float>(kRainbowSteps);
                const float s1 = static_cast<float>(i + 1) / static_cast<float>(kRainbowSteps);
                const float sm = 0.5f * (s0 + s1);

                // hue = sm - phase：随 phase 增大，同色相沿 s 增大方向（顺时针）移动
                const float hue = sm - phase;
                const float shimmer = 0.78f + 0.22f * (0.5f + 0.5f * std::cos(4.0f * kPi * (sm - phase)));
                const D2D1_POINT_2F p0 = SampleCapsulePerimeter(left, top, right, bottom, r, s0);
                const D2D1_POINT_2F p1 = SampleCapsulePerimeter(left, top, right, bottom, r, s1);

                brush->SetColor(Hsva(hue, 0.84f, 1.0f, passAlpha * shimmer * effectAlpha));
                d2dContext->DrawLine(p0, p1, brush.Get(), strokeW, roundStroke.Get());
            }
        }
    }
}

void PanelWindow::DrawDivider(const MorphLayout& layout) {
    if (layout.contentAlpha <= 0.01f) return;
    const D2D1_RECT_F pill = layout.pill;
    const D2D1_RECT_F stop = StopRect();
    const float x = std::floor(stop.left - S(6.5f)) + 0.5f;
    if (pill.left + S(12.0f) >= x) return;
    const float lineH = S(15.0f);
    const float y1 = (pill.top + pill.bottom - lineH) * 0.5f;

    // 与 Codex 中间竖线一致的低对比度细线
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(d2dContext->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f * layout.contentAlpha), brush.Put()))) {
        return;
    }

    D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    ComPtr<ID2D1StrokeStyle> strokeStyle;
    d2dFactory->CreateStrokeStyle(strokeProps, nullptr, 0, strokeStyle.Put());
    d2dContext->DrawLine(D2D1::Point2F(x, y1), D2D1::Point2F(x, y1 + lineH),
                         brush.Get(), 1.0f, strokeStyle.Get());
}

void PanelWindow::DrawFeed(const MorphLayout& layout) {
    if (layout.contentAlpha <= 0.01f) return;
    if (!EnsureTextResources() || !textFormat) return;

    const D2D1_RECT_F full = FullPillRect();
    const D2D1_RECT_F pill = layout.pill;
    const D2D1_RECT_F stop = StopRect();
    const float fullStopLeft = full.right - S(7.5f) - S(22.0f);
    const float textLeft = full.left + S(15.0f);
    const float textRight = fullStopLeft - S(12.5f);
    const float clipLeft = std::max(textLeft, pill.left + S(12.0f));
    const float clipRight = std::min(textRight, stop.left - S(12.5f));
    if (clipRight <= clipLeft + S(6.0f)) return;

    const D2D1_RECT_F clip = D2D1::RectF(clipLeft, pill.top + S(3.0f), clipRight, pill.bottom - S(3.0f));
    d2dContext->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    const float centerY = (pill.top + pill.bottom) * 0.5f;
    const float travel = (pill.bottom - pill.top) * 0.90f;
    const float baseAlpha = layout.contentAlpha;

    if (!current.valid) {
        Line idle;
        idle.kind = Kind::Info;
        idle.text = SessionActive() ? L"thinking..." : L"waiting...";
        idle.valid = true;
        DrawFeedLine(idle, textLeft, textRight, centerY, 0.72f * baseAlpha);
        d2dContext->PopAxisAlignedClip();
        return;
    }

    if (transitionStart > 0) {
        const float raw = static_cast<float>(now >= transitionStart ? (now - transitionStart) : kTransitionMs)
                          / static_cast<float>(kTransitionMs);
        const float p = EaseOutCubic(raw);
        if (previous.valid) {
            DrawFeedLine(previous, textLeft, textRight, centerY - travel * p, (1.0f - p) * baseAlpha);
        }
        DrawFeedLine(current, textLeft, textRight, centerY + travel * (1.0f - p), p * baseAlpha);
    } else {
        DrawFeedLine(current, textLeft, textRight, centerY, baseAlpha);
    }

    d2dContext->PopAxisAlignedClip();
}

void PanelWindow::DrawFeedLine(const Line& line, float left, float right, float centerY, float alpha) {
    if (alpha <= 0.01f || line.text.empty()) return;
    const D2D1_RECT_F full = FullPillRect();
    const float halfH = (full.bottom - full.top) * 0.5f;

    ComPtr<ID2D1SolidColorBrush> textBrush;
    if (SUCCEEDED(d2dContext->CreateSolidColorBrush(KindInk(line.kind, alpha), textBrush.Put()))) {
        const D2D1_RECT_F rect = D2D1::RectF(left, centerY - halfH, right, centerY + halfH);
        d2dContext->DrawText(line.text.c_str(), static_cast<UINT32>(line.text.size()),
                             textFormat.Get(), rect, textBrush.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void PanelWindow::DrawStop(const MorphLayout& layout) {
    if (layout.stopAlpha <= 0.01f) return;
    const D2D1_RECT_F r = StopRect();
    const float cx = (r.left + r.right) * 0.5f;
    const float cy = (r.top + r.bottom) * 0.5f;
    const float radius = (r.right - r.left) * 0.5f;
    const float a = layout.stopAlpha;
    const bool active = SessionActive();

    if (active) {
        // 圆中有方：悬停与按下仅变为稍白/提亮，不变红
        const D2D1_COLOR_F circleColor = pressedStop ? Rgba(76, 76, 80, a)
                                       : (hoverStop ? Rgba(60, 60, 64, a)
                                                    : Rgba(40, 40, 42, a));
        ComPtr<ID2D1SolidColorBrush> circleBrush;
        if (SUCCEEDED(d2dContext->CreateSolidColorBrush(circleColor, circleBrush.Put()))) {
            d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), circleBrush.Get());
        }

        const float halfSq = S(3.6f);
        const D2D1_ROUNDED_RECT sq = D2D1::RoundedRect(
            D2D1::RectF(cx - halfSq, cy - halfSq, cx + halfSq, cy + halfSq),
            S(1.4f), S(1.4f));
        const D2D1_COLOR_F sqColor = pressedStop ? Rgba(255, 255, 255, a)
                                   : (hoverStop ? Rgba(245, 245, 247, a)
                                                : Rgba(206, 206, 208, a));
        ComPtr<ID2D1SolidColorBrush> sqBrush;
        if (SUCCEEDED(d2dContext->CreateSolidColorBrush(sqColor, sqBrush.Put()))) {
            d2dContext->FillRoundedRectangle(sq, sqBrush.Get());
        }
    } else {
        const D2D1_COLOR_F circleColor = pressedStop ? Rgba(72, 72, 76, a)
                                       : (hoverStop ? Rgba(56, 56, 60, a)
                                                    : Rgba(34, 34, 36, a));
        ComPtr<ID2D1SolidColorBrush> circleBrush;
        if (SUCCEEDED(d2dContext->CreateSolidColorBrush(circleColor, circleBrush.Put()))) {
            d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), circleBrush.Get());
        }

        ComPtr<ID2D1SolidColorBrush> xBrush;
        if (SUCCEEDED(d2dContext->CreateSolidColorBrush(
                hoverStop ? Rgba(240, 240, 242, a) : Rgba(180, 180, 184, a), xBrush.Put()))) {
            D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
            ComPtr<ID2D1StrokeStyle> ss;
            d2dFactory->CreateStrokeStyle(sp, nullptr, 0, ss.Put());
            const float s = S(3.5f);
            d2dContext->DrawLine(D2D1::Point2F(cx - s, cy - s), D2D1::Point2F(cx + s, cy + s),
                                 xBrush.Get(), S(1.5f), ss.Get());
            d2dContext->DrawLine(D2D1::Point2F(cx + s, cy - s), D2D1::Point2F(cx - s, cy + s),
                                 xBrush.Get(), S(1.5f), ss.Get());
        }
    }
}

void PanelWindow::ShowContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kMenuResetPos, L"重置位置到顶部居中");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuClose, L"关闭悬浮栏");
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(window);
    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
    PostMessageW(window, WM_NULL, 0, 0);
    if (cmd == kMenuResetPos) ResetPosition();
    else if (cmd == kMenuClose) PostMessageW(window, WM_CLOSE, 0, 0);
}

void PanelWindow::ResetPosition() {
    DefaultPosition(&initialPos);
    StartSnapAnimation(initialPos.x, initialPos.y);
}

void PanelWindow::DefaultPosition(POINT* point) const {
    MONITORINFO info{};
    info.cbSize = sizeof info;
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &info);
    const RECT work = info.rcWork;
    int x = work.left + ((work.right - work.left) - width) / 2;
    int y = work.top;
    ClampPosition(&x, &y);
    point->x = x;
    point->y = y;
}

void PanelWindow::ClampPosition(int* x, int* y) const {
    if (!x || !y) return;
    const int w = std::max(1, width);
    const int h = std::max(1, visualHeight > 0 ? visualHeight : height);
    const POINT corners[4] = {
        {*x, *y},
        {*x + w - 1, *y},
        {*x, *y + h - 1},
        {*x + w - 1, *y + h - 1},
    };
    bool allOnScreen = true;
    for (const POINT& corner : corners) {
        if (!MonitorFromPoint(corner, MONITOR_DEFAULTTONULL)) {
            allOnScreen = false;
            break;
        }
    }
    if (allOnScreen) return;

    const POINT center{*x + w / 2, *y + h / 2};
    MONITORINFO info{};
    info.cbSize = sizeof info;
    const HMONITOR mon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &info)) return;
    const RECT bounds = info.rcMonitor;
    const int minX = bounds.left;
    const int maxX = std::max<int>(minX, bounds.right - w);
    const int minY = bounds.top;
    const int maxY = std::max<int>(minY, bounds.bottom - h);
    *x = std::max(minX, std::min(maxX, *x));
    *y = std::max(minY, std::min(maxY, *y));
}

bool PanelWindow::FindTopCenterSnapTarget(int x, int y, POINT* outTarget) const {
    const int w = std::max(1, width);
    const int h = std::max(1, visualHeight > 0 ? visualHeight : height);
    const POINT center{x + w / 2, y + h / 2};
    MONITORINFO info{};
    info.cbSize = sizeof info;
    const HMONITOR mon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &info)) return false;
    const RECT work = info.rcWork;
    const int snapX = work.left + ((work.right - work.left) - w) / 2;
    const int snapY = work.top;
    const int dx = std::abs(x - snapX);
    const int dy = std::abs(y - snapY);
    // 顶部居中吸附区域：336x210（16:10 长方形，面积为原 280x84 的 3 倍），横向居中、纵向贴顶
    const int zoneX = static_cast<int>(std::lround(S(168.0f)));
    const int zoneY = static_cast<int>(std::lround(S(210.0f)));
    if (dx <= zoneX && dy <= zoneY) {
        if (outTarget) *outTarget = POINT{snapX, snapY};
        return true;
    }
    return false;
}

void PanelWindow::StartSnapAnimation(int targetX, int targetY) {
    if (!window) return;
    ClampPosition(&targetX, &targetY);
    RECT curRect{};
    GetWindowRect(window, &curRect);
    const double dx = static_cast<double>(targetX - curRect.left);
    const double dy = static_cast<double>(targetY - curRect.top);
    const double distLogical = std::hypot(dx, dy) / std::max(0.5, static_cast<double>(scale));
    if (distLogical < 1.5) {
        snapAnimActive = false;
        SetWindowPos(window, HWND_TOPMOST, targetX, targetY, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        SaveState();
        return;
    }
    snapFrom = POINT{curRect.left, curRect.top};
    snapTo = POINT{targetX, targetY};
    snapLastPos = snapFrom;
    snapStartMs = HighResNowMs();
    snapDurationMs = std::max(280.0, std::min(480.0, 260.0 + distLogical * 0.95));
    snapAnimActive = true;
    EnsureFastTimer();
}

void PanelWindow::CancelSnapAnimation() {
    snapAnimActive = false;
}

bool PanelWindow::IsInBottomRightQuadrant() const {
    const int vh = visualHeight > 0 ? visualHeight : height;
    RECT wndRect{initialPos.x, initialPos.y, initialPos.x + width, initialPos.y + vh};
    if (window && IsWindow(window)) {
        GetWindowRect(window, &wndRect);
    }
    const POINT center{wndRect.left + width / 2, wndRect.top + vh / 2};
    MONITORINFO info{};
    info.cbSize = sizeof info;
    const HMONITOR mon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &info)) return false;
    const LONG midX = (info.rcMonitor.left + info.rcMonitor.right) / 2;
    const LONG midY = (info.rcMonitor.top + info.rcMonitor.bottom) / 2;
    return center.x >= midX && center.y >= midY;
}

void PanelWindow::LoadState() {
    DefaultPosition(&initialPos);
    const std::wstring path = StatePath();
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    char buffer[64] = {0};
    DWORD read = 0;
    ReadFile(file, buffer, sizeof buffer - 1, &read, nullptr);
    CloseHandle(file);
    int x = 0, y = 0;
    // v3 标识贴顶居中默认值启用后的坐标记录，避免旧版自动保存的偏下坐标覆盖新默认位置
    if (sscanf(buffer, "v3 %d %d", &x, &y) != 2) return;
    ClampPosition(&x, &y);
    initialPos = POINT{x, y};
}

void PanelWindow::SaveState() {
    if (!window) return;
    RECT rect{};
    GetWindowRect(window, &rect);
    int x = rect.left;
    int y = rect.top;
    ClampPosition(&x, &y);
    const std::wstring path = StatePath();
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    char buffer[64] = {0};
    const int length = snprintf(buffer, sizeof buffer, "v3 %d %d\n", x, y);
    DWORD written = 0;
    if (length > 0) WriteFile(file, buffer, static_cast<DWORD>(length), &written, nullptr);
    CloseHandle(file);
}

}  // namespace yiuk

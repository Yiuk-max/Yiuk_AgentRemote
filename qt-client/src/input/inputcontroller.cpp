#include "inputcontroller.h"
#include "../vision/uiacom.h"

#include <QThread>

#include <windows.h>

#include <dwmapi.h>

#include <cmath>
#include <cstring>

namespace yiuk::input {

namespace {

constexpr int kSampleWidth = 192;
constexpr int kSampleHeight = 108;
constexpr int kStepMs = 12;  // 8–16ms 之间，兼顾平滑与系统消息队列
constexpr uchar kStrongPixelDelta = 24;

// SendInput 的绝对坐标是 0..65535 的虚拟桌面归一化值。
int normalizeAxis(int value, int origin, int size) {
    if (size <= 1) return 0;
    const double ratio = (value - origin) * 65535.0 / (size - 1);
    if (ratio < 0) return 0;
    if (ratio > 65535) return 65535;
    return static_cast<int>(std::lround(ratio));
}

struct ButtonFlags {
    DWORD down;
    DWORD up;
};

ButtonFlags buttonFlags(const QString &button) {
    if (button.compare(QLatin1String("right"), Qt::CaseInsensitive) == 0)
        return {MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP};
    if (button.compare(QLatin1String("middle"), Qt::CaseInsensitive) == 0)
        return {MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP};
    return {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP};
}

bool isCancelled(const std::atomic_bool *cancelled) {
    return cancelled != nullptr && cancelled->load();
}

bool fail(QString *error, const QString &message) {
    if (error) *error = message;
    return false;
}

// 可取消的睡眠：长等待不能吞掉取消。
bool sleepCancellable(int ms, const std::atomic_bool *cancelled) {
    int remaining = ms;
    while (remaining > 0) {
        if (isCancelled(cancelled)) return false;
        const int slice = qMin(remaining, 10);
        QThread::msleep(static_cast<unsigned long>(slice));
        remaining -= slice;
    }
    return !isCancelled(cancelled);
}

bool sendMouse(DWORD flags, int screenX, int screenY) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    input.mi.dx = normalizeAxis(screenX, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_CXVIRTUALSCREEN));
    input.mi.dy = normalizeAxis(screenY, GetSystemMetrics(SM_YVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

bool moveTo(int screenX, int screenY) {
    return sendMouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, screenX, screenY);
}

// ---- 键盘与剪贴板底层投递 ----

INPUT makeKeyInput(WORD vk, DWORD flags) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.wScan = 0;
    input.ki.dwFlags = flags;
    return input;
}

bool sendKey(WORD vk, DWORD flags) {
    INPUT input = makeKeyInput(vk, flags);
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

bool pressKey(WORD vk) {
    return sendKey(vk, 0) && sendKey(vk, KEYEVENTF_KEYUP);
}

bool chord(WORD modifier, WORD key) {
    INPUT inputs[4] = {
        makeKeyInput(modifier, 0),
        makeKeyInput(key, 0),
        makeKeyInput(key, KEYEVENTF_KEYUP),
        makeKeyInput(modifier, KEYEVENTF_KEYUP),
    };
    return SendInput(4, inputs, sizeof(INPUT)) == 4;
}

bool sendUnicodeChar(ushort code) {
    INPUT inputs[2] = {
        makeKeyInput(0, KEYEVENTF_UNICODE),
        makeKeyInput(0, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP),
    };
    inputs[0].ki.wScan = code;
    inputs[1].ki.wScan = code;
    return SendInput(2, inputs, sizeof(INPUT)) == 2;
}

// 读剪贴板 CF_UNICODETEXT；剪贴板为空或不是文本时返回 false（不写 out）。
bool readClipboardText(QString *out) {
    if (!OpenClipboard(nullptr)) return false;
    bool ok = false;
    const HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (data != nullptr) {
        const auto *text = static_cast<const wchar_t *>(GlobalLock(data));
        if (text != nullptr) {
            if (out != nullptr) *out = QString::fromWCharArray(text);
            GlobalUnlock(data);
            ok = true;
        }
    }
    CloseClipboard();
    return ok;
}

bool writeClipboardText(const QString &text) {
    if (!OpenClipboard(nullptr)) return false;
    if (!EmptyClipboard()) {
        CloseClipboard();
        return false;
    }
    const SIZE_T byteSize = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, byteSize);
    if (handle == nullptr) {
        CloseClipboard();
        return false;
    }
    void *locked = GlobalLock(handle);
    if (locked == nullptr) {
        GlobalFree(handle);
        CloseClipboard();
        return false;
    }
    memcpy(locked, text.utf16(), byteSize);
    GlobalUnlock(handle);
    if (SetClipboardData(CF_UNICODETEXT, handle) == nullptr) {
        GlobalFree(handle);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

struct FocusDetails {
    QString name;
    QString automationId;
    QString role;
    QString value;
    bool password = false;
    bool valueReadable = false;
};

bool readFocusedControl(FocusDetails *details) {
    if (!details) return false;
    using namespace yiuk::vision::uia;
    ComScope com;
    if (!com.usable()) return false;
    ComPtr<IUIAutomation> automation;
    ComPtr<IUIAutomationElement> element;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
            __uuidof(IUIAutomation), reinterpret_cast<void **>(automation.out()))) || !automation ||
        FAILED(automation->GetFocusedElement(element.out())) || !element) return false;
    BSTR name = nullptr, automationId = nullptr;
    CONTROLTYPEID controlType = 0;
    BOOL password = TRUE;
    bool valueControl = false;
    if (SUCCEEDED(element->get_CurrentName(&name))) details->name = takeBstr(name);
    if (SUCCEEDED(element->get_CurrentAutomationId(&automationId))) details->automationId = takeBstr(automationId);
    if (SUCCEEDED(element->get_CurrentControlType(&controlType))) {
        if (controlType == UIA_EditControlTypeId) { details->role = QStringLiteral("Edit"); valueControl = true; }
        else if (controlType == UIA_ComboBoxControlTypeId) { details->role = QStringLiteral("ComboBox"); valueControl = true; }
        else if (controlType == UIA_DocumentControlTypeId) details->role = QStringLiteral("Document");
        else if (controlType == UIA_TextControlTypeId) details->role = QStringLiteral("Text");
        else details->role = QString::number(controlType);
    }
    if (FAILED(element->get_CurrentIsPassword(&password)) || password) {
        details->password = true;
        return true;
    }
    if (!valueControl) return true;
    ComPtr<IUIAutomationValuePattern> valuePattern;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern),
            reinterpret_cast<void **>(valuePattern.out()))) && valuePattern) {
        BSTR value = nullptr;
        if (SUCCEEDED(valuePattern->get_CurrentValue(&value))) {
            details->value = takeBstr(value);
            details->valueReadable = details->value.size() <= 4000;
            if (!details->valueReadable) details->value.clear();
        }
    }
    return true;
}

}  // namespace

QString foregroundTitle() {
    HWND window = GetForegroundWindow();
    if (window == nullptr) return QString();
    wchar_t buffer[512] = {};
    const int length = GetWindowTextW(window, buffer, static_cast<int>(sizeof(buffer) / sizeof(buffer[0])));
    if (length <= 0) return QString();
    return QString::fromWCharArray(buffer, length);
}

bool matchesForegroundTitle(const QString &actual, const QString &expected) {
    // 空期望 = 不校验；调用方传了期望就只接受"包含"（大小写不敏感）。
    if (expected.isEmpty()) return true;
    return actual.contains(expected, Qt::CaseInsensitive);
}

namespace {

// 当前线程登记的前台断言。原生操作在 worker 线程上是串行的，用栈是为了
// 万一将来出现嵌套（例如拖拽里再点一下）也不会互相覆盖。
struct ExpectationState {
    QString expectedTitle;
    bool expectChange = false;
    bool checked = false;
    bool tripped = false;
    QString actualTitle;
};

thread_local QVector<ExpectationState> tlsExpectations;

ExpectationState *currentExpectation() {
    if (tlsExpectations.isEmpty()) return nullptr;
    return &tlsExpectations.last();
}

}  // namespace

ForegroundExpectation::ForegroundExpectation(const QString &expectedTitle, bool expectChange) {
    if (expectedTitle.isEmpty() && !expectChange) return;
    ExpectationState state;
    state.expectedTitle = expectedTitle;
    state.expectChange = expectChange;
    tlsExpectations.append(state);
    pushed_ = true;
}

ForegroundExpectation::~ForegroundExpectation() {
    if (pushed_ && !tlsExpectations.isEmpty()) tlsExpectations.removeLast();
    pushed_ = false;
}

bool ForegroundExpectation::active() const {
    const ExpectationState *state = currentExpectation();
    return pushed_ && state != nullptr;
}

bool ForegroundExpectation::expectChange() const {
    const ExpectationState *state = currentExpectation();
    return pushed_ && state != nullptr && state->expectChange;
}

bool ForegroundExpectation::checked() const {
    const ExpectationState *state = currentExpectation();
    return pushed_ && state != nullptr && state->checked;
}

bool ForegroundExpectation::tripped() const {
    const ExpectationState *state = currentExpectation();
    return pushed_ && state != nullptr && state->tripped;
}

QString ForegroundExpectation::expectedTitle() const {
    const ExpectationState *state = currentExpectation();
    return state != nullptr ? state->expectedTitle : QString();
}

QString ForegroundExpectation::actualTitle() const {
    const ExpectationState *state = currentExpectation();
    return state != nullptr ? state->actualTitle : QString();
}

bool foregroundAllowsInput(QString *error) {
    ExpectationState *state = currentExpectation();
    if (state == nullptr) return true;
    const QString actual = foregroundTitle();
    state->checked = true;
    state->actualTitle = actual;
    if (matchesForegroundTitle(actual, state->expectedTitle)) return true;
    state->tripped = true;
    if (error != nullptr) {
        *error = QStringLiteral("前台窗口\"%1\"与期望\"%2\"不匹配：没有发送任何输入事件")
                     .arg(actual, state->expectedTitle);
    }
    return false;
}

ButtonGuard::~ButtonGuard() { release(); }

void ButtonGuard::release() {
    if (!held_) return;
    held_ = false;
    // 无论因为异常、取消还是超时离开作用域，都不能把鼠标键留在按下状态。
    sendMouse(buttonFlags(button_).up, 0, 0);
}

bool click(int screenX, int screenY, const QString &button, int count, const std::atomic_bool *cancelled,
           QString *error) {
    const int presses = qMax(1, count);
    // 前台断言必须在移动鼠标之前：不匹配时连指针都不动（todo 27/38）。
    if (!foregroundAllowsInput(error)) return false;
    if (!moveTo(screenX, screenY)) {
        return fail(error, QStringLiteral("无法移动鼠标：桌面可能已锁定或处于安全桌面"));
    }
    if (!sleepCancellable(50, cancelled)) {
        return fail(error, QStringLiteral("操作已被取消"));
    }
    for (int i = 0; i < presses; ++i) {
        if (isCancelled(cancelled)) {
            return fail(error, QStringLiteral("操作已被取消"));
        }
        ButtonGuard guard(button);
        if (!sendMouse(buttonFlags(button).down, screenX, screenY)) {
            return fail(error, QStringLiteral("鼠标按下被系统拒绝：桌面可能已锁定或处于安全桌面"));
        }
        guard.release();
        if (i + 1 < presses && !sleepCancellable(80, cancelled)) {
            return fail(error, QStringLiteral("操作已被取消"));
        }
    }
    return true;
}

QVector<QPoint> buildPath(int fromX, int fromY, int toX, int toY, int durationMs) {
    QVector<QPoint> points;
    points.append(QPoint(fromX, fromY));
    if (durationMs <= 0 || (fromX == toX && fromY == toY)) {
        if (fromX != toX || fromY != toY) points.append(QPoint(toX, toY));
        return points;
    }
    const int steps = qMax(1, durationMs / kStepMs);
    points.reserve(steps + 1);
    for (int i = 1; i <= steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        // ease-in-out（cubic）：起步与收尾都慢，中间快；确定性，无随机。
        const double eased = t < 0.5 ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3) / 2;
        const int x = fromX + static_cast<int>(std::lround((toX - fromX) * eased));
        const int y = fromY + static_cast<int>(std::lround((toY - fromY) * eased));
        const QPoint point(x, y);
        if (points.last() != point) points.append(point);
    }
    // 终点必须精确，不能因为取整停在离目标 1px 的地方。
    if (points.last() != QPoint(toX, toY)) points.append(QPoint(toX, toY));
    return points;
}

bool drag(int fromX, int fromY, int toX, int toY, int durationMs, int holdMs, const std::atomic_bool *cancelled,
          QString *error) {
    // 拖动同样只向当前前台窗口投递；断言失败时连按下都不发。
    if (!foregroundAllowsInput(error)) return false;
    if (!moveTo(fromX, fromY)) {
        return fail(error, QStringLiteral("无法移动鼠标到拖动起点：桌面可能已锁定或处于安全桌面"));
    }
    if (!sleepCancellable(50, cancelled)) {
        return fail(error, QStringLiteral("操作已被取消"));
    }
    ButtonGuard guard(QStringLiteral("left"));
    if (!sendMouse(MOUSEEVENTF_LEFTDOWN, fromX, fromY)) {
        return fail(error, QStringLiteral("鼠标按下被系统拒绝：桌面可能已锁定或处于安全桌面"));
    }
    if (holdMs > 0 && !sleepCancellable(holdMs, cancelled)) {
        return fail(error, QStringLiteral("操作已被取消"));  // guard 在这里抬起按键
    }
    const QVector<QPoint> path = buildPath(fromX, fromY, toX, toY, durationMs);
    for (int i = 1; i < path.size(); ++i) {
        if (isCancelled(cancelled)) {
            return fail(error, QStringLiteral("操作已被取消"));  // guard 抬起按键，不会把窗口/滑块留在拖动状态
        }
        const QPoint &point = path.at(i);
        if (!moveTo(point.x(), point.y())) {
            return fail(error, QStringLiteral("拖动过程中无法移动鼠标"));
        }
        QThread::msleep(kStepMs);
    }
    guard.release();
    return true;
}

bool move(int screenX, int screenY, int durationMs, const std::atomic_bool *cancelled, QString *error) {
    if (durationMs <= 0) {
        if (!moveTo(screenX, screenY)) {
            return fail(error, QStringLiteral("无法移动鼠标：桌面可能已锁定或处于安全桌面"));
        }
        return true;
    }
    POINT current{};
    if (!GetCursorPos(&current)) current = POINT{screenX, screenY};
    const QVector<QPoint> path = buildPath(current.x, current.y, screenX, screenY, durationMs);
    for (int i = 1; i < path.size(); ++i) {
        if (isCancelled(cancelled)) {
            return fail(error, QStringLiteral("操作已被取消"));
        }
        const QPoint &point = path.at(i);
        if (!moveTo(point.x(), point.y())) {
            return fail(error, QStringLiteral("无法移动鼠标：桌面可能已锁定或处于安全桌面"));
        }
        QThread::msleep(kStepMs);
    }
    return true;
}

bool keys(const QVector<int> &vks, int repeat, int intervalMs, const std::atomic_bool *cancelled, QString *error) {
    if (vks.isEmpty()) {
        return fail(error, QStringLiteral("keys 不能为空"));
    }
    // 前台断言必须在任何按键之前：不匹配时一个事件都不发。
    if (!foregroundAllowsInput(error)) return false;

    const int times = qMax(1, repeat);
    for (int round = 0; round < times; ++round) {
        QVector<WORD> pressed;
        pressed.reserve(vks.size());
        bool failed = false;
        for (int vk : vks) {
            if (isCancelled(cancelled)) {
                failed = true;
                break;
            }
            const WORD code = static_cast<WORD>(vk);
            if (!sendKey(code, 0)) {
                failed = true;
                break;
            }
            pressed.append(code);
        }
        if (failed) {
            // 无论失败还是取消，都不能把已经按下的键留在按下状态。
            for (int i = pressed.size() - 1; i >= 0; --i) sendKey(pressed.at(i), KEYEVENTF_KEYUP);
            return fail(error, isCancelled(cancelled)
                                   ? QStringLiteral("操作已被取消")
                                   : QStringLiteral("按键被系统拒绝：桌面可能已锁定或处于安全桌面"));
        }
        QThread::msleep(25);
        for (int i = pressed.size() - 1; i >= 0; --i) sendKey(pressed.at(i), KEYEVENTF_KEYUP);
        if (round + 1 < times && intervalMs > 0 && !sleepCancellable(intervalMs, cancelled)) {
            return fail(error, QStringLiteral("操作已被取消"));
        }
    }
    return true;
}

bool typeText(const QString &text, const QString &method, bool pressEnter, const std::atomic_bool *cancelled,
              QString *error) {
	TextInputResult result;
	return typeText(text, method, pressEnter, {}, {}, cancelled, &result, error);
}

bool typeText(const QString &text, const QString &method, bool pressEnter, const QString &expectedFocusName,
              const QString &expectedAutomationId, const std::atomic_bool *cancelled,
              TextInputResult *result, QString *error) {
    // 前台断言必须在任何 SendInput / 剪贴板动作之前。
    if (!foregroundAllowsInput(error)) return false;
	TextInputResult localResult;
	if (!result) result = &localResult;
	FocusDetails before;
	const bool hasBefore = readFocusedControl(&before);
	result->focusChecked = hasBefore;
	if (hasBefore) {
		result->focusName = before.name;
		result->focusRole = before.role;
		result->focusAutomationId = before.automationId;
	}
	if ((!expectedFocusName.isEmpty() || !expectedAutomationId.isEmpty()) &&
	    (!hasBefore || before.password ||
	     (!expectedFocusName.isEmpty() && !before.name.contains(expectedFocusName, Qt::CaseInsensitive)) ||
	     (!expectedAutomationId.isEmpty() && before.automationId != expectedAutomationId))) {
		result->focusMismatch = true;
		return true;
	}

    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    if (method.compare(QLatin1String("paste"), Qt::CaseInsensitive) == 0) {
        QString previous;
        const bool hadPrevious = readClipboardText(&previous);
        if (!writeClipboardText(normalized)) {
            return fail(error, QStringLiteral("无法写入剪贴板：桌面可能已锁定或剪贴板被占用"));
        }
        if (!chord(0x11, 0x56)) {
            if (hadPrevious) writeClipboardText(previous);
            return fail(error, QStringLiteral("无法发送 Ctrl+V：桌面可能已锁定或处于安全桌面"));
        }
        QThread::msleep(500);
        if (hadPrevious) writeClipboardText(previous);
    } else {
        for (int i = 0; i < normalized.size(); ++i) {
            if (isCancelled(cancelled)) {
                return fail(error, QStringLiteral("操作已被取消"));
            }
            const QChar ch = normalized.at(i);
            if (ch == QLatin1Char('\n')) {
                if (!chord(0x10, 0x0D)) {
                    return fail(error, QStringLiteral("按键被系统拒绝：桌面可能已锁定或处于安全桌面"));
                }
            } else if (!sendUnicodeChar(static_cast<ushort>(ch.unicode()))) {
                return fail(error, QStringLiteral("文本输入被系统拒绝：桌面可能已锁定或处于安全桌面"));
            }
            QThread::msleep(3);
        }
    }

    FocusDetails after;
	if (readFocusedControl(&after) && !after.password) {
		result->valueReadable = after.valueReadable;
		result->valueReadback = after.value.left(4000);
		result->focusChanged = hasBefore &&
			(before.name != after.name || before.automationId != after.automationId || before.role != after.role);
		if (after.valueReadable) {
			const QString expected = normalized;
			result->valueVerified = !expected.isEmpty() && after.value.contains(expected);
		}
	}
	result->sent = true;

	if (pressEnter) {
        QThread::msleep(150);
        if (!pressKey(0x0D)) {
            return fail(error, QStringLiteral("无法发送 Enter：桌面可能已锁定或处于安全桌面"));
        }
    }
    return true;
}

bool waitCancellable(int milliseconds, const std::atomic_bool *cancelled) {
    return sleepCancellable(milliseconds, cancelled);
}

bool sampleRegion(int centerX, int centerY, QVector<uchar> *gray, QString *error) {
    if (gray == nullptr) return false;
    // 等 DWM 把最近的绘制合成到桌面：点击后立刻 BitBlt 可能拿到上一帧，
    // 那样"该变的地方"会被误判成没变。锁屏/无合成时 DwmFlush 会失败，忽略即可。
    DwmFlush();
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width < kSampleWidth || height < kSampleHeight) {
        return fail(error, QStringLiteral("虚拟桌面小于变化检测采样区域"));
    }
    const int sx = qBound(left, centerX - kSampleWidth / 2, left + width - kSampleWidth);
    const int sy = qBound(top, centerY - kSampleHeight / 2, top + height - kSampleHeight);

    HDC screenDc = GetDC(nullptr);
    if (screenDc == nullptr) {
        return fail(error, QStringLiteral("无法获取桌面设备上下文"));
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = kSampleWidth;
    info.bmiHeader.biHeight = -kSampleHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    HDC memoryDc = CreateCompatibleDC(screenDc);
    HBITMAP bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (memoryDc == nullptr || bitmap == nullptr || bits == nullptr) {
        if (bitmap) DeleteObject(bitmap);
        if (memoryDc) DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);
        return fail(error, QStringLiteral("无法创建变化检测位图"));
    }
    HGDIOBJ previous = SelectObject(memoryDc, bitmap);
    const BOOL copied = BitBlt(memoryDc, 0, 0, kSampleWidth, kSampleHeight, screenDc, sx, sy, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    QVector<uchar> values;
    if (copied) {
        values.resize(kSampleWidth * kSampleHeight);
        const auto *pixels = static_cast<const uchar *>(bits);
        for (int i = 0; i < values.size(); ++i) {
            const uchar *pixel = pixels + i * 4;
            // BGRA -> 灰度（与 PowerShell 的 (R+G+B)/3 同量级）
            values[i] = static_cast<uchar>((pixel[2] + pixel[1] + pixel[0]) / 3);
        }
    }
    SelectObject(memoryDc, previous);
    DeleteObject(bitmap);
    DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);
    if (!copied) {
        return fail(error, QStringLiteral("采样点击区域失败：桌面可能已锁定或处于安全桌面"));
    }
    if (gray) *gray = values;
    return true;
}

ChangeMetrics compareSamples(const QVector<uchar> &before, const QVector<uchar> &after) {
    ChangeMetrics metrics;
    if (before.isEmpty() || before.size() != after.size()) return metrics;
    qint64 difference = 0;
    qint64 strongPixels = 0;
    for (int i = 0; i < before.size(); ++i) {
        const int delta = qAbs(static_cast<int>(before.at(i)) - static_cast<int>(after.at(i)));
        difference += delta;
        if (delta >= kStrongPixelDelta) ++strongPixels;
    }

    metrics.diffRatio = std::round(static_cast<double>(difference) / (before.size() * 255.0) * 10000.0) / 10000.0;
    metrics.changedRatio = std::round(static_cast<double>(strongPixels) / before.size() * 10000.0) / 10000.0;
    return metrics;
}

ChangeMetrics compareImages(const QImage &before, const QImage &after) {
    if (before.isNull() || after.isNull() || before.size() != after.size())
        return {};
    const QImage beforeGray = before.convertToFormat(QImage::Format_Grayscale8);
    const QImage afterGray = after.convertToFormat(QImage::Format_Grayscale8);
    QVector<uchar> beforeValues(beforeGray.width() * beforeGray.height());
    QVector<uchar> afterValues(afterGray.width() * afterGray.height());
    for (int y = 0; y < beforeGray.height(); ++y) {
        const uchar *beforeRow = beforeGray.constScanLine(y);
        const uchar *afterRow = afterGray.constScanLine(y);
        std::memcpy(beforeValues.data() + y * beforeGray.width(), beforeRow, beforeGray.width());
        std::memcpy(afterValues.data() + y * afterGray.width(), afterRow, afterGray.width());
    }
    return compareSamples(beforeValues, afterValues);
}

}  // namespace yiuk::input

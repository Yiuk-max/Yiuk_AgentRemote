package agenttools

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"math"
	"strconv"
	"strings"
)

const (
	pressKeysTimeoutSeconds = 30
	moveMouseTimeoutSeconds = 15
)

// 修饰键与命名键只接受白名单，脚本里最终只出现数字 VK 码。
var modifierKeyCodes = map[string]uint16{
	"ctrl":  0x11,
	"shift": 0x10,
	"alt":   0x12,
	"win":   0x5B,
}

var namedKeyCodes = map[string]uint16{
	"enter": 0x0D, "return": 0x0D, "esc": 0x1B, "tab": 0x09, "space": 0x20,
	"backspace": 0x08, "delete": 0x2E, "insert": 0x2D, "home": 0x24, "end": 0x23,
	"pageup": 0x21, "pagedown": 0x22, "printscreen": 0x2C,
	"up": 0x26, "down": 0x28, "left": 0x25, "right": 0x27,
}

func init() {
	for i := 1; i <= 24; i++ {
		namedKeyCodes["f"+strconv.Itoa(i)] = uint16(0x6F + i)
	}
}

// parseKeyChord 把 "ctrl+shift+o" 解析成正序按下的 VK 码。
// 规则：1-4 段；最后一段必须是主键，前面只能是修饰键且不得重复。
func parseKeyChord(spec string) ([]uint16, error) {
	if spec == "" || len(spec) > 64 {
		return nil, fmt.Errorf("keys must contain 1-4 parts")
	}
	parts := strings.Split(spec, "+")
	if len(parts) < 1 || len(parts) > 4 {
		return nil, fmt.Errorf("keys must contain 1-4 parts")
	}
	var modifiers []uint16
	seen := map[string]bool{}
	for _, raw := range parts[:len(parts)-1] {
		name := strings.ToLower(strings.TrimSpace(raw))
		code, ok := modifierKeyCodes[name]
		if !ok {
			return nil, fmt.Errorf("%q is not a modifier (ctrl, shift, alt, win) or is not allowed before the main key", raw)
		}
		if seen[name] {
			return nil, fmt.Errorf("modifier %q is repeated", name)
		}
		seen[name] = true
		modifiers = append(modifiers, code)
	}
	main := strings.ToLower(strings.TrimSpace(parts[len(parts)-1]))
	code, ok := keyCode(main)
	if !ok {
		return nil, fmt.Errorf("%q is not a supported key", parts[len(parts)-1])
	}
	return append(modifiers, code), nil
}

func keyCode(name string) (uint16, bool) {
	if code, ok := namedKeyCodes[name]; ok {
		return code, true
	}
	if len(name) == 1 {
		switch {
		case name >= "a" && name <= "z":
			return uint16(name[0] - 'a' + 'A'), true
		case name >= "0" && name <= "9":
			return uint16(name[0]), true
		}
	}
	return 0, false
}

// 前台窗口断言（todo 27/38）：press_keys / type_text / click / click_target 共用。
//
// 语义：expect_window_title 与真实标题做子串匹配、大小写不敏感；空值 = 不校验。
// 校验必须发生在**投递点之前**（脚本里的"读标题→发按键"，客户端里的
// SendInput 之前），否则"不匹配就不发按键"只是句口号。

// foregroundMismatchError 是「前台窗口不是调用方以为的那个」的唯一构造点。
// 能走到这里说明校验已经在投递点上做过，所以 sent=false 是确定的，不是推测。
func foregroundMismatchError(tool, expected, actual string) *Error {
	return &Error{
		Code:    "FOREGROUND_MISMATCH",
		Message: fmt.Sprintf("%s: 前台窗口 %q 与 expect_window_title %q 不匹配；没有发送任何输入事件", tool, actual, expected),
		Hint:    "先用 wait_for(window_title=…) 或 click 激活目标窗口再重试；本次没有发送按键/鼠标事件",
		Data: map[string]any{
			"foreground_title":    actual,
			"expect_window_title": expected,
			"sent":                false,
		},
	}
}

// foregroundUnverifiedError：调用方要求了校验，但设备没有确认校验过。
// 必须失败，不能当成"通过"：旧客户端会静默忽略 expect_* 参数，
// 把"没校验"回报成"已校验"正是 11-30 那次事故的同一种危险。
func foregroundUnverifiedError(tool, expected, actual string) *Error {
	return &Error{
		Code:    "FOREGROUND_UNVERIFIED",
		Message: tool + ": 设备没有确认前台窗口断言，不能当作已校验",
		Hint:    "设备端客户端可能过旧（不认识 expect_window_title）；先 take_screenshot 核对当前画面，升级客户端后再重试",
		Data: map[string]any{
			"foreground_title":    actual,
			"expect_window_title": expected,
			"verified":            false,
		},
	}
}

// unsupportedClient 是「设备不支持某原生操作」的唯一构造点。
func unsupportedClient(operation, hint string) *Error {
	return &Error{
		Code:    "UNSUPPORTED_CLIENT",
		Message: "device does not support " + operation,
		Hint:    hint,
	}
}

// applyForegroundAssertion 把设备回报的前台断言应用到工具结果；
// 调用方要求了校验而设备没有确认时返回错误，绝不把「没校验」当成通过。
func applyForegroundAssertion(result map[string]any, tool, expectTitle string, expectChange bool,
	verified *bool, actual, after string, changed *bool) error {
	if expectTitle == "" && !expectChange {
		return nil
	}
	if verified == nil || !*verified {
		return foregroundUnverifiedError(tool, expectTitle, actual)
	}
	result["foreground_verified"] = true
	result["verified"] = true
	if expectTitle != "" {
		result["expect_window_title"] = expectTitle
	}
	if expectChange {
		if changed == nil {
			return foregroundUnverifiedError(tool, expectTitle, actual)
		}
		result["foreground_after"] = after
		result["foreground_changed"] = *changed
		result["verified"] = *changed
	}
	return nil
}

// screenPoint 把「最近一次截图」的像素坐标换算成物理屏幕坐标，click 与 move_mouse 共用。
func (c *Core) screenPoint(sessionID string, x, y int) (int, int, screenGeometry, error) {
	ref, ok := c.desktop.latest(sessionID)
	if !ok {
		return 0, 0, screenGeometry{}, &Error{Code: "SCREENSHOT_REQUIRED", Message: "call take_screenshot for this session first; coordinates are pixels in the latest screenshot"}
	}
	geometry := ref.Geometry
	if x < 0 || y < 0 || x >= geometry.Width || y >= geometry.Height {
		return 0, 0, screenGeometry{}, &Error{Code: "INVALID_ARGUMENT", Message: fmt.Sprintf("x/y must be inside the latest screenshot (%dx%d)", geometry.Width, geometry.Height)}
	}
	// 放大截图的最后一个像素四舍五入后可能恰好越过右/下边界，与 Qt 侧一致地限位。
	screenX := geometry.Left + min(geometry.ScreenWidth-1, int(math.Round(float64(x)*float64(geometry.ScreenWidth)/float64(geometry.Width))))
	screenY := geometry.Top + min(geometry.ScreenHeight-1, int(math.Round(float64(y)*float64(geometry.ScreenHeight)/float64(geometry.Height))))
	return screenX, screenY, geometry, nil
}

// pressKeysInput 是 press_keys 的入参；原生分支与脚本分支都要把它传给结果构造函数。
type pressKeysInput struct {
	SessionID         string `json:"session_id"`
	Keys              string `json:"keys"`
	Repeat            int    `json:"repeat"`
	IntervalMS        int    `json:"interval_ms"`
	ExpectWindowTitle string `json:"expect_window_title"`
}

func (c *Core) pressKeys(ctx context.Context, raw json.RawMessage) (any, error) {
	var input pressKeysInput
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	if input.Repeat == 0 {
		input.Repeat = 1
	}
	if input.IntervalMS == 0 {
		input.IntervalMS = 60
	}
	codes, err := parseKeyChord(input.Keys)
	if err != nil {
		return nil, &Error{Code: "INVALID_ARGUMENT", Message: err.Error()}
	}
	expectTitle := strings.TrimSpace(input.ExpectWindowTitle)

	// 原生优先：parseKeyChord 已经把 chord 解析成 VK 码，这里直接传数组，
	// 不再在设备端重复解析规则；repeat / interval_ms 原样透传。
	nativeCodes := make([]int, len(codes))
	for i, code := range codes {
		nativeCodes[i] = int(code)
	}
	arguments := map[string]any{
		"keys":        nativeCodes,
		"repeat":      input.Repeat,
		"interval_ms": input.IntervalMS,
	}
	if expectTitle != "" {
		arguments["expect_window_title"] = expectTitle
	}
	if nativeRaw, nativeErr := c.invokeNative(ctx, input.SessionID, nativeKeysOperation, arguments,
		nativeInputTimeoutSeconds); nativeErr == nil {
		return c.nativePressKeysResult(input, expectTitle, nativeRaw)
	} else if !isUnsupportedNative(nativeErr) {
		return nil, nativeErr
	}

	parts := make([]string, len(codes))
	for i, code := range codes {
		parts[i] = fmt.Sprintf("0x%02X", code)
	}
	// 期望标题同样走 base64：标题里可能有引号、反引号或中文，不能被当成代码。
	script := strings.NewReplacer(
		"{{VKS}}", strings.Join(parts, ","),
		"{{REPEAT}}", strconv.Itoa(input.Repeat),
		"{{INTERVAL}}", strconv.Itoa(input.IntervalMS),
		"{{EXPECT_BASE64}}", base64.StdEncoding.EncodeToString([]byte(expectTitle)),
	).Replace(pressKeysScript)
	var pressed struct {
		Foreground string `json:"foreground"`
		Mismatch   bool   `json:"mismatch"`
	}
	if err := c.runDesktopJSON(ctx, input.SessionID, script, pressKeysTimeoutSeconds, &pressed); err != nil {
		return nil, err
	}
	if pressed.Mismatch {
		return nil, foregroundMismatchError(PressKeys, expectTitle, pressed.Foreground)
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"keys":             input.Keys,
		"repeat":           input.Repeat,
		"sent":             true,
		"foreground_title": pressed.Foreground,
	}
	verified := true
	if err := applyForegroundAssertion(result, PressKeys, expectTitle, false, &verified, pressed.Foreground, "", nil); err != nil {
		return nil, err
	}
	return result, nil
}

// moveMouseInput 单独命名：原生分支与脚本分支都要把它传给结果构造函数。
type moveMouseInput struct {
	SessionID string `json:"session_id"`
	X         int    `json:"x"`
	Y         int    `json:"y"`
	SettleMS  int    `json:"settle_ms"`
	// DurationMS > 0 时走确定性平滑路径（需要客户端支持 input.move 的 duration_ms）。
	DurationMS   int    `json:"duration_ms"`
	ScreenshotID string `json:"screenshot_id"`
}

func (c *Core) moveMouse(ctx context.Context, raw json.RawMessage) (any, error) {
	var input moveMouseInput
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	if err := c.requireFreshScreenshot(input.SessionID, input.ScreenshotID); err != nil {
		return nil, err
	}
	screenX, screenY, _, err := c.screenPoint(input.SessionID, input.X, input.Y)
	if err != nil {
		return nil, err
	}
	latest, _ := c.desktop.latest(input.SessionID)

	// 原生优先：duration_ms 原样透传（0 = 瞬移，>0 = 确定性平滑移动）。
	arguments := map[string]any{
		"x":             input.X,
		"y":             input.Y,
		"screenshot_id": latest.ID,
		"duration_ms":   input.DurationMS,
		"settle_ms":     input.SettleMS,
	}
	if nativeRaw, nativeErr := c.invokeNative(ctx, input.SessionID, nativeMoveOperation, arguments,
		nativeInputTimeoutSeconds); nativeErr == nil {
		return c.nativeMoveResult(input, latest.ID, screenX, screenY, latest.Geometry, nativeRaw)
	} else if !isUnsupportedNative(nativeErr) {
		return nil, nativeErr
	}

	script := strings.NewReplacer(
		"{{X}}", strconv.Itoa(screenX), "{{Y}}", strconv.Itoa(screenY),
		"{{SETTLE}}", strconv.Itoa(input.SettleMS),
	).Replace(moveMouseScript)
	var moved struct {
		Foreground string `json:"foreground"`
	}
	if err := c.runDesktopJSON(ctx, input.SessionID, script, moveMouseTimeoutSeconds, &moved); err != nil {
		return nil, err
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"x":                input.X,
		"y":                input.Y,
		"screen_x":         screenX,
		"screen_y":         screenY,
		"settle_ms":        input.SettleMS,
		"screenshot_id":    latest.ID,
		"foreground_title": moved.Foreground,
		"input_source":     "script",
	}
	latest.Geometry.annotateCoordinates(result)
	return result, nil
}

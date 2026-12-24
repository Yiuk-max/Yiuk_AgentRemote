package agenttools

import (
	"encoding/json"
	"unicode/utf8"
)

// 原生输入操作的名称与超时。与 screen.capture 一样，这些是协议层的内部操作，
// 不直接暴露给 Agent；工具层（click / move_mouse）负责参数与回退策略。
const (
	nativeClickOperation = "input.click"
	nativeMoveOperation  = "input.move"
	nativeKeysOperation  = "input.keys"
	nativeTypeOperation  = "input.type"

	// 一次点击包含"移动 → 按下 → 抬起 → settle"，给足余量但不超过平台 25 秒硬限制。
	nativeInputTimeoutSeconds = 20
)

// nativeInputResult 是 input.click / input.move 返回的业务数据。
type nativeInputResult struct {
	X            int     `json:"x"`
	Y            int     `json:"y"`
	ScreenX      int     `json:"screen_x"`
	ScreenY      int     `json:"screen_y"`
	Button       string  `json:"button"`
	Double       bool    `json:"double"`
	DurationMS   int     `json:"duration_ms"`
	SettleMS     int     `json:"settle_ms"`
	Foreground   string  `json:"foreground_title"`
	DiffRatio    float64 `json:"diff_ratio"`
	ChangedRatio float64 `json:"changed_ratio"`
	// 前台断言的回执（todo 27/38）：客户端在 SendInput 之前校验并回报。
	// 用指针区分"没这个字段"与"false"——旧客户端不会给这个字段。
	ForegroundVerified *bool  `json:"foreground_verified"`
	ForegroundAfter    string `json:"foreground_after"`
	ForegroundChanged  *bool  `json:"foreground_changed"`
}

// nativeClickResult 把原生点击的业务信封转换成与脚本路径一致的响应字段。
// 坐标用 Go 侧校验过的值（screenX/screenY），不信任设备回显。
func (c *Core) nativeClickResult(input clickInput, screenshotID string, screenX, screenY int,
	geometry screenGeometry, raw json.RawMessage) (any, error) {
	var clicked nativeInputResult
	if err := json.Unmarshal(raw, &clicked); err != nil {
		return nil, &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "device returned an unexpected native click result"}
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"x":                input.resolvedX,
		"y":                input.resolvedY,
		"screen_x":         screenX,
		"screen_y":         screenY,
		"button":           input.Button,
		"double":           input.Double,
		"screenshot_id":    screenshotID,
		"foreground_title": clicked.Foreground,
		"input_source":     "native",
	}
	if input.Mark > 0 {
		result["clicked_mark"] = input.Mark
	}
	if input.DetectChange {
		// 判据与脚本路径、客户端采样保持一致：强变化像素占比，或整体平均差。
		result["changed"] = clicked.ChangedRatio >= changedPixelRatioThreshold || clicked.DiffRatio >= changedMeanThreshold
		result["diff_ratio"] = clicked.DiffRatio
		result["changed_ratio"] = clicked.ChangedRatio
		result["settle_ms"] = input.SettleMS
	}
	if err := applyForegroundAssertion(result, Click, input.ExpectWindowTitle, input.ExpectForegroundChange,
		clicked.ForegroundVerified, clicked.Foreground, clicked.ForegroundAfter, clicked.ForegroundChanged); err != nil {
		return nil, err
	}
	geometry.annotateCoordinates(result)
	return result, nil
}

// nativeKeysResult 是 input.keys 返回的业务数据。
type nativeKeysResult struct {
	Foreground string `json:"foreground_title"`
	// 前台断言的回执（todo 27/38）：客户端在 SendInput 之前校验并回报。
	// 用指针区分"没这个字段"与"false"——旧客户端不会给这个字段。
	ForegroundVerified *bool `json:"foreground_verified"`
}

// nativeTypeResult 是 input.type 返回的业务数据。
type nativeTypeResult struct {
	Foreground         string `json:"foreground_title"`
	ForegroundVerified *bool  `json:"foreground_verified"`
	Sent               *bool  `json:"sent"`
	FocusChecked       bool   `json:"focus_checked"`
	FocusMismatch      bool   `json:"focus_mismatch"`
	FocusName          string `json:"focused_name"`
	FocusRole          string `json:"focused_role"`
	FocusAutomationID  string `json:"focused_automation_id"`
	FocusChanged       bool   `json:"focus_changed"`
	ValueReadable      bool   `json:"value_readable"`
	ValueVerified      bool   `json:"value_verified"`
	ValueReadback      string `json:"value_readback"`
}

// nativePressKeysResult 把原生按键业务信封转换成与脚本路径一致的响应字段。
func (c *Core) nativePressKeysResult(input pressKeysInput, expectTitle string, raw json.RawMessage) (any, error) {
	var pressed nativeKeysResult
	if err := json.Unmarshal(raw, &pressed); err != nil {
		return nil, &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "device returned an unexpected native input.keys result"}
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"keys":             input.Keys,
		"repeat":           input.Repeat,
		"sent":             true,
		"foreground_title": pressed.Foreground,
		"input_source":     "native",
	}
	if err := applyForegroundAssertion(result, PressKeys, expectTitle, false,
		pressed.ForegroundVerified, pressed.Foreground, "", nil); err != nil {
		return nil, err
	}
	return result, nil
}

// nativeTypeTextResult 同理：字符数按 UTF-8 rune 计算，与脚本路径的契约一致。
func (c *Core) nativeTypeTextResult(input typeTextInput, expectTitle string, raw json.RawMessage) (any, error) {
	var typed nativeTypeResult
	if err := json.Unmarshal(raw, &typed); err != nil {
		return nil, &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "device returned an unexpected native input.type result"}
	}
	sent := typed.Sent == nil || *typed.Sent
	focusData := map[string]any{
		"sent": sent, "focus_checked": typed.FocusChecked,
		"focused_name": typed.FocusName, "focused_role": typed.FocusRole,
		"focused_automation_id": typed.FocusAutomationID, "focus_changed": typed.FocusChanged,
		"value_readable": typed.ValueReadable, "value_verified": typed.ValueVerified,
	}
	if typed.ValueReadable {
		focusData["value_readback"] = typed.ValueReadback
	}
	if typed.FocusMismatch {
		return nil, &Error{Code: "FOCUS_MISMATCH", Message: "the focused control did not match the requested target; no text was sent", Data: focusData}
	}
	if typed.Sent != nil && !*typed.Sent {
		return nil, &Error{Code: "INPUT_FAILED", Message: "the device did not send text", Data: focusData}
	}
	if (input.ExpectedFocusName != "" || input.ExpectedAutomationID != "") && !typed.FocusChecked {
		return nil, &Error{Code: "FOCUS_VERIFICATION_UNAVAILABLE", Message: "the device did not confirm the requested focus before typing; text may have been sent, inspect the page before retrying", Hint: "do not resend blindly", Data: focusData}
	}
	if typed.ValueReadable && !typed.ValueVerified {
		return nil, &Error{Code: "TEXT_INPUT_NOT_ACCEPTED", Message: "text events were sent, but the focused control did not read back the requested text; inspect the page before retrying", Hint: "the action may have partially succeeded; do not resend blindly", Data: focusData}
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"characters":       utf8.RuneCountInString(input.Text),
		"method":           input.Method,
		"press_enter":      input.PressEnter,
		"foreground_title": typed.Foreground,
		"input_source":     "native",
		"input_sent":       sent,
		"verified":         typed.ValueReadable && typed.ValueVerified,
		"value_readable":   typed.ValueReadable,
		"focus_changed":    typed.FocusChanged,
		"focused_name":     typed.FocusName,
		"focused_role":     typed.FocusRole,
	}
	if typed.FocusAutomationID != "" {
		result["focused_automation_id"] = typed.FocusAutomationID
	}
	if typed.ValueReadable {
		result["value_readback"] = typed.ValueReadback
	}
	if err := applyForegroundAssertion(result, TypeText, expectTitle, false,
		typed.ForegroundVerified, typed.Foreground, "", nil); err != nil {
		return nil, err
	}
	return result, nil
}

// nativeMoveResult 同理：移动没有变化检测，只回报坐标、时长与前台窗口。
func (c *Core) nativeMoveResult(input moveMouseInput, screenshotID string, screenX, screenY int,
	geometry screenGeometry, raw json.RawMessage) (any, error) {
	var moved nativeInputResult
	if err := json.Unmarshal(raw, &moved); err != nil {
		return nil, &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "device returned an unexpected native move result"}
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"x":                input.X,
		"y":                input.Y,
		"screen_x":         screenX,
		"screen_y":         screenY,
		"duration_ms":      moved.DurationMS,
		"settle_ms":        input.SettleMS,
		"screenshot_id":    screenshotID,
		"foreground_title": moved.Foreground,
		"input_source":     "native",
	}
	geometry.annotateCoordinates(result)
	return result, nil
}

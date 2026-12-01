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
		"x":                input.X,
		"y":                input.Y,
		"screen_x":         screenX,
		"screen_y":         screenY,
		"button":           input.Button,
		"double":           input.Double,
		"screenshot_id":    screenshotID,
		"foreground_title": clicked.Foreground,
		"input_source":     "native",
	}
	if input.DetectChange {
		// 判据与脚本路径、客户端采样保持一致：强变化像素占比，或整体平均差。
		result["changed"] = clicked.ChangedRatio >= changedPixelRatioThreshold || clicked.DiffRatio >= changedMeanThreshold
		result["diff_ratio"] = clicked.DiffRatio
		result["changed_ratio"] = clicked.ChangedRatio
		result["settle_ms"] = input.SettleMS
	}
	// expect_* 是新加的契约：设备没有回报"校验过"就不能当成校验通过。
	// 旧客户端会静默忽略未知参数（照样点了），所以这里必须失败而不是放行。
	if input.ExpectWindowTitle != "" || input.ExpectForegroundChange {
		if clicked.ForegroundVerified == nil || !*clicked.ForegroundVerified {
			return nil, foregroundUnverifiedError(Click, input.ExpectWindowTitle, clicked.Foreground)
		}
		result["foreground_verified"] = true
		result["verified"] = true
		if input.ExpectWindowTitle != "" {
			result["expect_window_title"] = input.ExpectWindowTitle
		}
		if input.ExpectForegroundChange {
			if clicked.ForegroundChanged == nil {
				return nil, foregroundUnverifiedError(Click, input.ExpectWindowTitle, clicked.Foreground)
			}
			result["foreground_after"] = clicked.ForegroundAfter
			result["foreground_changed"] = *clicked.ForegroundChanged
			result["verified"] = *clicked.ForegroundChanged
		}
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
	// expect_window_title 是新加的契约：设备没有回报"校验过"就不能当成校验通过。
	if expectTitle != "" {
		if pressed.ForegroundVerified == nil || !*pressed.ForegroundVerified {
			return nil, foregroundUnverifiedError(PressKeys, expectTitle, pressed.Foreground)
		}
		result["expect_window_title"] = expectTitle
		result["foreground_verified"] = true
	}
	return result, nil
}

// nativeTypeTextResult 同理：字符数按 UTF-8 rune 计算，与脚本路径的契约一致。
func (c *Core) nativeTypeTextResult(input typeTextInput, expectTitle string, raw json.RawMessage) (any, error) {
	var typed nativeTypeResult
	if err := json.Unmarshal(raw, &typed); err != nil {
		return nil, &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "device returned an unexpected native input.type result"}
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"characters":       utf8.RuneCountInString(input.Text),
		"method":           input.Method,
		"press_enter":      input.PressEnter,
		"foreground_title": typed.Foreground,
		"input_source":     "native",
	}
	if expectTitle != "" {
		if typed.ForegroundVerified == nil || !*typed.ForegroundVerified {
			return nil, foregroundUnverifiedError(TypeText, expectTitle, typed.Foreground)
		}
		result["expect_window_title"] = expectTitle
		result["foreground_verified"] = true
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

package agenttools

import (
	"context"
	"encoding/json"
	"strings"
)

// list_windows / window_at：设备端窗口枚举与坐标查窗口。
//
// 两者都只走原生通道（window.list / window.at）：窗口枚举是设备本地能力，
// 物理屏幕坐标、进程名、前台/最小化状态只能从设备端拿，脚本做不到。
// 旧客户端返回 UNSUPPORTED_CLIENT，不回退假装"没有窗口"。

const (
	nativeListWindowsOperation = "window.list"
	nativeWindowAtOperation    = "window.at"
	// 窗口枚举是本地快照，不碰输入，给一个宽松但仍受平台 25 秒上限约束的超时。
	nativeWindowTimeoutSeconds = 15
)

// windowEntry 是 list_windows 的每个元素，也是 window_at 返回的窗口描述。
type windowEntry struct {
	Handle      string `json:"handle"`
	Title       string `json:"title"`
	Class       string `json:"class"`
	PID         int64  `json:"pid"`
	ProcessName string `json:"process_name"`
	Rect        []int  `json:"rect"`
	Minimized   bool   `json:"minimized"`
	Visible     bool   `json:"visible"`
	Foreground  bool   `json:"foreground"`
}

func (c *Core) listWindows(ctx context.Context, raw json.RawMessage) (any, error) {
	var input struct {
		SessionID     string `json:"session_id"`
		IncludeHidden bool   `json:"include_hidden"`
		Limit         int    `json:"limit"`
	}
	if err := json.Unmarshal(raw, &input); err != nil {
		return nil, &Error{Code: "INVALID_ARGUMENT", Message: "invalid arguments"}
	}
	if input.Limit == 0 {
		input.Limit = 200
	}
	arguments := map[string]any{
		"include_hidden": input.IncludeHidden,
		"limit":          input.Limit,
	}
	rawResult, err := c.invokeNative(ctx, input.SessionID, nativeListWindowsOperation, arguments,
		nativeWindowTimeoutSeconds)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, &Error{
				Code:    "UNSUPPORTED_CLIENT",
				Message: "device does not support window.list",
				Hint:    "该设备的客户端还不支持窗口枚举；请设备所有者升级 Qt 客户端（其他工具不受影响）",
			}
		}
		return nil, err
	}
	var result struct {
		Windows   []windowEntry `json:"windows"`
		Truncated bool          `json:"truncated"`
	}
	if err := json.Unmarshal(rawResult, &result); err != nil {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed window.list result",
			Hint:    "客户端与 MCP 的版本可能不匹配；升级到同一发布批次后重试"}
	}
	for _, window := range result.Windows {
		if len(window.Rect) != 4 {
			return nil, &Error{Code: "NATIVE_RESULT_INVALID",
				Message: "window.list returned a window with a malformed rect"}
		}
	}
	return map[string]any{
		"session_id":       input.SessionID,
		"windows":          result.Windows,
		"count":            len(result.Windows),
		"truncated":        result.Truncated,
		"coordinate_space": "screen",
	}, nil
}

func (c *Core) windowAt(ctx context.Context, raw json.RawMessage) (any, error) {
	var input struct {
		SessionID    string `json:"session_id"`
		X            int    `json:"x"`
		Y            int    `json:"y"`
		ScreenshotID string `json:"screenshot_id"`
	}
	if err := json.Unmarshal(raw, &input); err != nil {
		return nil, &Error{Code: "INVALID_ARGUMENT", Message: "invalid arguments"}
	}
	arguments := map[string]any{
		"x": input.X,
		"y": input.Y,
	}
	if id := strings.TrimSpace(input.ScreenshotID); id != "" {
		arguments["screenshot_id"] = id
	}
	rawResult, err := c.invokeNative(ctx, input.SessionID, nativeWindowAtOperation, arguments,
		nativeWindowTimeoutSeconds)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, &Error{
				Code:    "UNSUPPORTED_CLIENT",
				Message: "device does not support window.at",
				Hint:    "该设备的客户端还不支持窗口定位；请设备所有者升级 Qt 客户端（其他工具不受影响）",
			}
		}
		return nil, err
	}
	var result struct {
		windowEntry
		ScreenX int `json:"screen_x"`
		ScreenY int `json:"screen_y"`
	}
	if err := json.Unmarshal(rawResult, &result); err != nil {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed window.at result",
			Hint:    "客户端与 MCP 的版本可能不匹配；升级到同一发布批次后重试"}
	}
	if result.Handle == "" || len(result.Rect) != 4 {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "window.at did not return a usable window"}
	}
	response := map[string]any{
		"session_id":       input.SessionID,
		"x":                input.X,
		"y":                input.Y,
		"screen_x":         result.ScreenX,
		"screen_y":         result.ScreenY,
		"handle":           result.Handle,
		"title":            result.Title,
		"class":            result.Class,
		"pid":              result.PID,
		"process_name":     result.ProcessName,
		"rect":             result.Rect,
		"minimized":        result.Minimized,
		"visible":          result.Visible,
		"foreground":       result.Foreground,
		"coordinate_space": "screen",
	}
	if id := strings.TrimSpace(input.ScreenshotID); id != "" {
		response["screenshot_id"] = id
	}
	return response, nil
}

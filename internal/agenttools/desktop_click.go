package agenttools

import (
	"context"
	"encoding/json"
	"strconv"
	"strings"
)

// clickInput 是 click 的入参；单独命名是因为原生分支需要把它整份传给结果构造函数。
type clickInput struct {
	SessionID    string `json:"session_id"`
	X            *int   `json:"x"`
	Y            *int   `json:"y"`
	Mark         int    `json:"mark"`
	Button       string `json:"button"`
	Double       bool   `json:"double"`
	ScreenshotID string `json:"screenshot_id"`
	DetectChange bool   `json:"detect_change"`
	SettleMS     int    `json:"settle_ms"`
	// 前台断言（todo 38）：不传 = 不校验，保持旧行为。
	ExpectWindowTitle      string `json:"expect_window_title"`
	ExpectForegroundChange bool   `json:"expect_foreground_change"`
	resolvedX              int
	resolvedY              int
}

func (c *Core) click(ctx context.Context, raw json.RawMessage) (any, error) {
	var input clickInput
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	if input.Button == "" {
		input.Button = "left"
	}
	if input.DetectChange && input.SettleMS == 0 {
		input.SettleMS = 250
	}
	if !input.DetectChange {
		input.SettleMS = 0
	}
	input.ExpectWindowTitle = strings.TrimSpace(input.ExpectWindowTitle)
	expectTitle := input.ExpectWindowTitle
	if err := c.requireFreshScreenshot(input.SessionID, input.ScreenshotID); err != nil {
		return nil, err
	}
	latest, hasLatest := c.desktop.latest(input.SessionID)
	hasXY := input.X != nil || input.Y != nil
	if input.Mark > 0 {
		if hasXY {
			return nil, &Error{Code: "INVALID_ARGUMENT", Message: "give either mark or x,y coordinates, not both"}
		}
		if !hasLatest {
			return nil, &Error{Code: "SCREENSHOT_REQUIRED", Message: "call screenshot(marks=true) first before clicking by mark"}
		}
		var found *screenMark
		for i := range latest.Marks {
			m := &latest.Marks[i]
			if m.Mark == input.Mark && len(m.Center) == 2 {
				found = m
				break
			}
		}
		if found == nil {
			return nil, &Error{
				Code:    "MARK_NOT_FOUND",
				Message: "mark #" + strconv.Itoa(input.Mark) + " is not in the latest screenshot",
				Hint:    "call screenshot(marks=true) and pick a mark number from marks_compact",
			}
		}
		input.resolvedX, input.resolvedY = found.Center[0], found.Center[1]
	} else {
		if input.X == nil || input.Y == nil {
			return nil, &Error{Code: "INVALID_ARGUMENT", Message: "provide either mark or both x and y"}
		}
		input.resolvedX, input.resolvedY = *input.X, *input.Y
	}
	screenX, screenY, _, err := c.screenPoint(input.SessionID, input.resolvedX, input.resolvedY)
	if err != nil {
		return nil, err
	}

	// 坐标换算、SendInput、点击后的局部变化采样都在设备内部完成。
	arguments := map[string]any{
		"x":             input.resolvedX,
		"y":             input.resolvedY,
		"screenshot_id": latest.ID,
		"button":        input.Button,
		"double":        input.Double,
		"detect_change": input.DetectChange,
		"settle_ms":     input.SettleMS,
	}
	// expect_* 只在显式要求时下发。
	if expectTitle != "" {
		arguments["expect_window_title"] = expectTitle
	}
	if input.ExpectForegroundChange {
		arguments["expect_foreground_change"] = true
	}
	nativeRaw, nativeErr := c.invokeNative(ctx, input.SessionID, nativeClickOperation, arguments,
		nativeInputTimeoutSeconds)
	if nativeErr != nil {
		if isUnsupportedNative(nativeErr) {
			return nil, unsupportedClient(nativeClickOperation, "该设备的客户端不支持原生点击；请升级 Qt 客户端")
		}
		return nil, nativeErr
	}
	return c.nativeClickResult(input, latest.ID, screenX, screenY, latest.Geometry, nativeRaw)
}

// typeTextInput 是 type_text 的入参；原生分支与脚本分支都要把它传给结果构造函数。
type typeTextInput struct {
	SessionID            string `json:"session_id"`
	Text                 string `json:"text"`
	Method               string `json:"method"`
	PressEnter           bool   `json:"press_enter"`
	ExpectWindowTitle    string `json:"expect_window_title"`
	ExpectedFocusName    string `json:"expected_focus_name"`
	ExpectedAutomationID string `json:"expected_automation_id"`
}

func (c *Core) typeText(ctx context.Context, raw json.RawMessage) (any, error) {
	var input typeTextInput
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	if input.Method == "" {
		input.Method = "type"
	}
	expectTitle := strings.TrimSpace(input.ExpectWindowTitle)
	input.ExpectedFocusName = strings.TrimSpace(input.ExpectedFocusName)
	input.ExpectedAutomationID = strings.TrimSpace(input.ExpectedAutomationID)

	// 设备用 KEYEVENTF_UNICODE 逐 UTF-16 单元发送（换行 Shift+Enter），
	// paste 走剪贴板 Ctrl+V 并恢复原文。
	arguments := map[string]any{
		"text":        input.Text,
		"method":      input.Method,
		"press_enter": input.PressEnter,
	}
	if input.ExpectedFocusName != "" {
		arguments["expected_focus_name"] = input.ExpectedFocusName
	}
	if input.ExpectedAutomationID != "" {
		arguments["expected_automation_id"] = input.ExpectedAutomationID
	}
	if expectTitle != "" {
		arguments["expect_window_title"] = expectTitle
	}
	nativeRaw, nativeErr := c.invokeNative(ctx, input.SessionID, nativeTypeOperation, arguments,
		nativeInputTimeoutSeconds)
	if nativeErr != nil {
		if isUnsupportedNative(nativeErr) {
			return nil, unsupportedClient(nativeTypeOperation, "该设备的客户端不支持原生文本输入；请升级 Qt 客户端")
		}
		return nil, nativeErr
	}
	return c.nativeTypeTextResult(input, expectTitle, nativeRaw)
}

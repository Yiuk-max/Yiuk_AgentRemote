package agenttools

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"strconv"
	"strings"
	"unicode/utf8"
)

const typeTextTimeoutSeconds = 120

var mouseButtonFlags = map[string][2]int{
	"left":   {0x0002, 0x0004},
	"right":  {0x0008, 0x0010},
	"middle": {0x0020, 0x0040},
}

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
	guarded := expectTitle != "" || input.ExpectForegroundChange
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

	// 新客户端优先走原生点击：坐标换算、SendInput、点击后的局部变化采样都在设备内部完成，
	// 不再为一次点击启动 PowerShell。设备没有该能力时才退回脚本路径。
	arguments := map[string]any{
		"x":             input.resolvedX,
		"y":             input.resolvedY,
		"screenshot_id": latest.ID,
		"button":        input.Button,
		"double":        input.Double,
		"detect_change": input.DetectChange,
		"settle_ms":     input.SettleMS,
	}
	// expect_* 只在显式要求时下发：不带这两个参数的请求与旧客户端逐字节一致。
	if expectTitle != "" {
		arguments["expect_window_title"] = expectTitle
	}
	if input.ExpectForegroundChange {
		arguments["expect_foreground_change"] = true
	}
	if nativeRaw, nativeErr := c.invokeNative(ctx, input.SessionID, nativeClickOperation, arguments,
		nativeInputTimeoutSeconds); nativeErr == nil {
		return c.nativeClickResult(input, latest.ID, screenX, screenY, latest.Geometry, nativeRaw)
	} else if !isUnsupportedNative(nativeErr) {
		return nil, nativeErr
	}

	count := 1
	if input.Double {
		count = 2
	}
	flags := mouseButtonFlags[input.Button]
	template := clickScript
	if input.DetectChange {
		template = clickWithChangeScript
		release, err := c.acquireScreenshotSlot(ctx, input.SessionID)
		if err != nil {
			return nil, err
		}
		defer release()
	}
	script := strings.NewReplacer(
		"{{X}}", strconv.Itoa(screenX), "{{Y}}", strconv.Itoa(screenY), "{{COUNT}}", strconv.Itoa(count),
		"{{DOWN}}", strconv.Itoa(flags[0]), "{{UP}}", strconv.Itoa(flags[1]),
		"{{SETTLE}}", strconv.Itoa(input.SettleMS),
		"{{EXPECT_BASE64}}", base64.StdEncoding.EncodeToString([]byte(expectTitle)),
	).Replace(template)
	var clicked struct {
		Foreground      string  `json:"foreground"`
		ForegroundAfter string  `json:"foreground_after"`
		Mismatch        bool    `json:"mismatch"`
		DiffRatio       float64 `json:"diff_ratio"`
		ChangedRatio    float64 `json:"changed_ratio"`
	}
	if err := c.runDesktopJSON(ctx, input.SessionID, script, clickTimeoutSeconds, &clicked); err != nil {
		return nil, err
	}
	if clicked.Mismatch {
		return nil, foregroundMismatchError(Click, expectTitle, clicked.Foreground)
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"x":                input.resolvedX,
		"y":                input.resolvedY,
		"screen_x":         screenX,
		"screen_y":         screenY,
		"button":           input.Button,
		"double":           input.Double,
		"screenshot_id":    latest.ID,
		"foreground_title": clicked.Foreground,
		"input_source":     "script",
	}
	if input.Mark > 0 {
		result["clicked_mark"] = input.Mark
	}
	if input.DetectChange {
		// 判据两条：明显变色的像素占比，或整体平均差。文字/按钮状态变化
		// 只占画面很小一块，所以必须看“强变化像素”，而不是平均亮度。
		result["changed"] = clicked.ChangedRatio >= changedPixelRatioThreshold || clicked.DiffRatio >= changedMeanThreshold
		result["diff_ratio"] = clicked.DiffRatio
		result["changed_ratio"] = clicked.ChangedRatio
		result["settle_ms"] = input.SettleMS
	}
	if guarded {
		// 断言就在脚本里：这里能拿到结果，就说明校验过程了。
		verified := true
		changed := clicked.ForegroundAfter != clicked.Foreground
		if err := applyForegroundAssertion(result, Click, expectTitle, input.ExpectForegroundChange,
			&verified, clicked.Foreground, clicked.ForegroundAfter, &changed); err != nil {
			return nil, err
		}
	}
	latest.Geometry.annotateCoordinates(result)
	return result, nil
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

	// 原生优先：设备用 KEYEVENTF_UNICODE 逐 UTF-16 单元发送（换行 Shift+Enter），
	// paste 走剪贴板 Ctrl+V 并恢复原文。旧客户端回退脚本。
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
	if nativeRaw, nativeErr := c.invokeNative(ctx, input.SessionID, nativeTypeOperation, arguments,
		nativeInputTimeoutSeconds); nativeErr == nil {
		return c.nativeTypeTextResult(input, expectTitle, nativeRaw)
	} else if !isUnsupportedNative(nativeErr) {
		return nil, nativeErr
	} else if input.ExpectedFocusName != "" || input.ExpectedAutomationID != "" {
		return nil, unsupportedClient(nativeTypeOperation,
			"指定目标控件需要设备端 UIA 焦点校验；升级 Qt 客户端后重试，当前不回退到无目标的键盘输入")
	}

	script := strings.NewReplacer(
		"{{TEXT_BASE64}}", base64.StdEncoding.EncodeToString([]byte(input.Text)),
		"{{METHOD}}", input.Method,
		"{{PRESS_ENTER}}", strconv.FormatBool(input.PressEnter),
		"{{EXPECT_BASE64}}", base64.StdEncoding.EncodeToString([]byte(expectTitle)),
	).Replace(typeTextScript)
	var typed struct {
		Foreground string `json:"foreground"`
		Mismatch   bool   `json:"mismatch"`
	}
	if err := c.runDesktopJSON(ctx, input.SessionID, script, typeTextTimeoutSeconds, &typed); err != nil {
		return nil, err
	}
	if typed.Mismatch {
		return nil, foregroundMismatchError(TypeText, expectTitle, typed.Foreground)
	}
	result := map[string]any{
		"session_id":       input.SessionID,
		"characters":       utf8.RuneCountInString(input.Text),
		"method":           input.Method,
		"press_enter":      input.PressEnter,
		"foreground_title": typed.Foreground,
		"input_sent":       true,
		"verified":         false,
		"value_readable":   false,
		"verification":     "unavailable_on_legacy_client",
	}
	verified := true
	if err := applyForegroundAssertion(result, TypeText, expectTitle, false, &verified, typed.Foreground, "", nil); err != nil {
		return nil, err
	}
	return result, nil
}

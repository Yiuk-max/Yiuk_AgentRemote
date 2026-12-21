package agenttools

import (
	"context"
	"encoding/json"
	"strings"
	"time"
)

// 本文件：组合工具的公共骨架——超时参数、分发与脚本执行。

const (
	defaultScreenshotMaxWidth = 1568
	screenshotTimeoutSeconds  = 60
	clickTimeoutSeconds       = 30
	commandPollInterval       = 500 * time.Millisecond
)

// 组合工具：都不新增协议帧，靠 execute_command + get_command_result 在设备上跑
// scripts.go 里的 PowerShell。它们和 wait 的区别是需要后端，所以登记在单独的表里。
//
// 加一个组合工具 = 目录里加一条 schema + 这里加一行；TestEveryToolHasExactlyOneHandler
// 会检查两边没有漏项。
type composedHandler func(*Core, context.Context, json.RawMessage) (any, []Image, error)

// noImages 适配只返回 JSON 数据的组合工具，图片结果由 take_screenshot / inspect_window 单独返回。
func noImages(handler func(*Core, context.Context, json.RawMessage) (any, error)) composedHandler {
	return func(core *Core, ctx context.Context, raw json.RawMessage) (any, []Image, error) {
		data, err := handler(core, ctx, raw)
		return data, nil, err
	}
}

var composedTools = map[string]composedHandler{
	TakeScreenshot:  (*Core).takeScreenshot,
	Screenshot:      (*Core).screenshot,
	SaveTemplate:    noImages((*Core).saveTemplate),
	FindOnScreen:    findOnScreenWithPixelFallback,
	FindImage:       noImages((*Core).findImage),
	ClickTarget:     noImages((*Core).clickTarget),
	Click:           noImages((*Core).click),
	TypeText:        noImages((*Core).typeText),
	PressKeys:       noImages((*Core).pressKeys),
	Drag:            noImages((*Core).dragOnScreen),
	MoveMouse:       noImages((*Core).moveMouse),
	ListWindows:     noImages((*Core).listWindows),
	WindowAt:        noImages((*Core).windowAt),
	InspectWindow:   (*Core).inspectWindow,
	Scroll:          noImages((*Core).scroll),
	WindowAction:    noImages((*Core).windowAction),
	RunSteps:        noImages((*Core).runSteps),
	ActOnElement:    noImages((*Core).actOnElement),
	BrowserOpen:     noImages((*Core).browserOpen),
	BrowserTargets:  noImages((*Core).browserTargets),
	BrowserSnapshot: noImages((*Core).browserSnapshot),
	BrowserAct:      noImages((*Core).browserAct),
	WaitFor:         noImages((*Core).waitFor),
	WaitForChange:   noImages((*Core).waitForChange),
	WaitUntilStable: noImages((*Core).waitUntilStable),
	ReadColor:       noImages((*Core).readColor),
	ReadProgress:    noImages((*Core).readProgress),
	ListDir:         noImages((*Core).listDir),
	StatPath:        noImages((*Core).statPath),
}

// findOnScreenWithPixelFallback appends a current screenshot when the device's
// structured and visual lookup paths cannot resolve the requested target. The marker
// is private to the Go implementation and never appears in the model response.
func findOnScreenWithPixelFallback(core *Core, ctx context.Context, raw json.RawMessage) (any, []Image, error) {
	data, err := core.findOnScreen(ctx, raw)
	if err != nil {
		return nil, nil, err
	}
	result, ok := data.(map[string]any)
	if !ok || (result["__pixel_fallback"] != true && result["__browser_match"] != true) {
		return data, nil, nil
	}
	browserMatch := result["__browser_match"] == true
	delete(result, "__pixel_fallback")
	delete(result, "__pixel_only")
	delete(result, "__browser_match")
	var input struct {
		SessionID string `json:"session_id"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, nil, err
	}
	screenshot, images, shotErr := core.screenshot(ctx, mustJSON(map[string]any{
		"session_id": input.SessionID,
		"marks":      false,
	}))
	if shotErr != nil {
		if browserMatch {
			result["target_found"] = true
			result["hint"] = "The target was found. Call screenshot to inspect the current screen and use its screenshot_id with click or drag coordinates."
		} else {
			result["hint"] = "No matching control was found. Call screenshot to inspect the current screen and use its screenshot_id with click or drag."
		}
		return result, nil, nil
	}
	if shot, ok := screenshot.(map[string]any); ok {
		for key, value := range shot {
			result[key] = value
		}
	}
	if browserMatch {
		result["target_found"] = true
		result["hint"] = "The target was found. Use the attached screenshot to identify its location, then pass the screenshot_id with click or drag coordinates."
	} else {
		result["matches"] = []map[string]any{}
		result["count"] = 0
		result["hint"] = "Use the attached screenshot to identify the target, then pass its screenshot_id with click or drag coordinates."
	}
	return result, images, nil
}

// decodeArguments 解析工具原始 JSON 参数。
func decodeArguments(raw json.RawMessage, out any) error {
	if err := json.Unmarshal(raw, out); err != nil {
		return &Error{Code: "INVALID_ARGUMENT", Message: "invalid arguments"}
	}
	return nil
}

// runDesktopJSON 运行组合脚本，并把 stdout 最后一行解析到 out。
// 所有输入类工具共用，避免每个 handler 重复“解析失败就报 DESKTOP_COMMAND_FAILED”。
func (c *Core) runDesktopJSON(ctx context.Context, sessionID, script string, timeoutSeconds int, out any) error {
	output, err := c.runDesktopScript(ctx, sessionID, script, timeoutSeconds)
	if err != nil {
		return err
	}
	if out == nil {
		return nil
	}
	if err := json.Unmarshal([]byte(output), out); err != nil {
		return &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "device returned an unexpected script result"}
	}
	return nil
}

// runDesktopScript 提交脚本并等待结束，返回 stdout 最后一个非空行。
func (c *Core) runDesktopScript(ctx context.Context, sessionID, script string, timeoutSeconds int) (string, error) {
	submitted, err := c.backend.Invoke(ctx, Request{Name: ExecuteCommand, Input: mustJSON(map[string]any{
		"session_id": sessionID, "command": script, "timeout_seconds": timeoutSeconds,
	})})
	if err != nil {
		return "", err
	}
	var task struct {
		RequestID string `json:"request_id"`
	}
	if err := decodeResult(submitted, &task); err != nil || task.RequestID == "" {
		return "", &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "command submission returned no request_id"}
	}

	deadline := time.Now().Add(time.Duration(timeoutSeconds)*time.Second + 15*time.Second)
	query := mustJSON(map[string]any{"session_id": sessionID, "request_id": task.RequestID})
	for {
		raw, err := c.backend.Invoke(ctx, Request{Name: GetCommandResult, Input: query})
		if err != nil {
			return "", err
		}
		var result struct {
			Status string `json:"status"`
			Stdout string `json:"stdout"`
			Stderr string `json:"stderr"`
			Chunks []struct {
				Stream string `json:"stream"`
				Data   string `json:"data"`
			} `json:"chunks"`
		}
		if err := decodeResult(raw, &result); err != nil {
			return "", &Error{Code: "DESKTOP_COMMAND_FAILED", Message: "unexpected command result"}
		}
		for _, chunk := range result.Chunks {
			if chunk.Stream == "stderr" {
				result.Stderr += chunk.Data
			} else {
				result.Stdout += chunk.Data
			}
		}
		switch result.Status {
		case "", "queued", "running":
		case "succeeded":
			return lastNonEmptyLine(result.Stdout), nil
		default:
			return "", &Error{Code: "DESKTOP_COMMAND_FAILED", Message: result.Status + ": " + truncateText(strings.TrimSpace(result.Stderr), 800)}
		}
		if time.Now().After(deadline) {
			return "", &Error{Code: "DESKTOP_COMMAND_TIMEOUT", Message: "timed out waiting for the device"}
		}
		timer := time.NewTimer(commandPollInterval)
		select {
		case <-ctx.Done():
			timer.Stop()
			return "", &Error{Code: "CANCELLED", Message: "tool call was cancelled"}
		case <-timer.C:
		}
	}
}

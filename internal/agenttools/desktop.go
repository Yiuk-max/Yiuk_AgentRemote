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
	SaveTemplate:    noImages((*Core).saveTemplate),
	FindOnScreen:    noImages((*Core).findOnScreen),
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
	ListDir:         noImages((*Core).listDir),
	StatPath:        noImages((*Core).statPath),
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

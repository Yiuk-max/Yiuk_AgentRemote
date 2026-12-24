package agenttools

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"time"
)

// find_on_screen：按应用默认模式路由文本 / 图像定位（P4）。
//
// 定位在设备本地执行；未命中时由组合层附上截图，让调用方能继续用画面坐标定位。
// 旧客户端没有原生文本定位能力时仍明确返回 UNSUPPORTED_CLIENT，不用脚本结果冒充控件语义。

const (
	nativeFindOperation = "vision.find"
	// UIA 查询本身有 300ms 预算，加上设备门与一次可能的坐标基准抓屏，留足余量。
	nativeFindTimeoutSeconds = 20
	// 等待目标出现时每轮之间的间隔：与客户端的抓屏节流（500ms）对齐。
	defaultFindPollInterval = 500 * time.Millisecond
	// 单次工具调用的预算（合约上是 30 秒）：等到 dead line 就带现场返回，不拖到宿主超时。
	maxFindWaitSeconds = 25
)

// findPollInterval 是变量而非常量：测试里调到 1ms，不然每个等待用例真等半秒。
var findPollInterval = defaultFindPollInterval

// hasMatches 只看"这一轮有没有命中"，不复用完整解码：等待循环只需要这个布尔值。
func hasFindMatches(raw json.RawMessage) bool {
	var probe struct {
		Matches         []json.RawMessage `json:"matches"`
		BrowserSnapshot json.RawMessage   `json:"browser_snapshot"`
		PixelOnly       bool              `json:"pixel_only"`
	}
	if err := json.Unmarshal(raw, &probe); err != nil {
		return false
	}
	return len(probe.Matches) > 0 || len(probe.BrowserSnapshot) > 0 || probe.PixelOnly
}

func (c *Core) findOnScreen(ctx context.Context, raw json.RawMessage) (any, error) {
	var input locateTargetInput
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	arguments, err := buildLocateArguments(input)
	if err != nil {
		return nil, err
	}

	// 等待目标出现：每轮一个原生调用（每轮自己取/放设备门），轮间放回去睡 500ms。
	// 这样既不会拿着设备门 20 秒，也不会因为一次没命中就让 Agent 自己去轮询。
	waitSeconds := 0
	if input.WaitUntilFound {
		waitSeconds = input.TimeoutSeconds
		if waitSeconds == 0 {
			waitSeconds = 10
		}
		if waitSeconds < 1 || waitSeconds > maxFindWaitSeconds {
			return nil, &Error{Code: "INVALID_ARGUMENT",
				Message: fmt.Sprintf("timeout_seconds must be between 1 and %d", maxFindWaitSeconds)}
		}
	}
	started := time.Now()
	deadline := started.Add(time.Duration(waitSeconds) * time.Second)
	attempts := 0
	timedOut := false
	var rawResult json.RawMessage
	for {
		attempts++
		attempt, err := c.invokeNative(ctx, input.SessionID, nativeFindOperation, arguments,
			nativeFindTimeoutSeconds)
		if err != nil {
			if isUnsupportedNative(err) {
				return nil, unsupportedClient(nativeFindOperation,
					"该设备的客户端还没有文本定位能力；请设备所有者升级 Qt 客户端（旧工具不受影响）")
			}
			return nil, err
		}
		rawResult = attempt
		if !input.WaitUntilFound || hasFindMatches(attempt) {
			break
		}
		if !time.Now().Before(deadline) {
			// 到点仍然没有：把这一轮的现场（可能是空）返回给 Agent，并在结果里标 timed_out。
			timedOut = true
			break
		}
		wait := findPollInterval
		if remaining := time.Until(deadline); remaining < wait {
			wait = remaining
		}
		timer := time.NewTimer(wait)
		select {
		case <-timer.C:
		case <-ctx.Done():
			timer.Stop()
			return nil, &Error{Code: "CANCELLED",
				Message: "tool call was cancelled while waiting for the target"}
		}
		timer.Stop()
	}

	var browserRoute struct {
		Snapshot map[string]any `json:"browser_snapshot"`
	}
	if json.Unmarshal(rawResult, &browserRoute) == nil && len(browserRoute.Snapshot) > 0 {
		elements, elementsOK := browserRoute.Snapshot["elements"].([]any)
		if !elementsOK || !validBrowserSnapshotResult(map[string]any{}, browserRoute.Snapshot) {
			return nil, &Error{Code: "NATIVE_RESULT_INVALID", Message: "device returned a malformed browser route result"}
		}
		compact := formatCompactSnapshot(browserRoute.Snapshot)
		browserRoute.Snapshot["compact"] = compact
		return map[string]any{
			"session_id":       input.SessionID,
			"browser_snapshot": browserRoute.Snapshot,
			"snapshot_id":      browserRoute.Snapshot["snapshot_id"],
			"target_id":        browserRoute.Snapshot["target_id"],
			"coordinate_space": "browser",
			"compact":          compact,
			"count":            len(elements),
			"timed_out":        timedOut,
			"attempts":         attempts,
			"waited_ms":        int(time.Since(started).Milliseconds()),
			"wait_until_found": input.WaitUntilFound,
			"hint":             fmt.Sprintf("use browser_act with snapshot_id=%v and the chosen element (#N)", browserRoute.Snapshot["snapshot_id"]),
		}, nil
	}

	var result struct {
		locateGeometry
		Matches       []locateMatch `json:"matches"`
		Truncated     bool          `json:"truncated"`
		VisitedNodes  int           `json:"visited_nodes"`
		ElapsedMS     int           `json:"elapsed_ms"`
		Source        string        `json:"source"`
		PixelFallback bool          `json:"pixel_fallback"`
		PixelOnly     bool          `json:"pixel_only"`
		// OCR 兜底的现场：用了哪个语言包、auto 模式下为什么没用上。
		RequestedSource string `json:"requested_source"`
		OcrLanguage     string `json:"ocr_language"`
		OcrNote         string `json:"ocr_note"`
	}
	if err := json.Unmarshal(rawResult, &result); err != nil {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed vision.find result",
			Hint:    "客户端与 MCP 的版本可能不匹配；升级到同一发布批次后重试"}
	}
	if result.PixelFallback {
		// desktop.go consumes this private marker and attaches the screenshot as an
		// image. The route itself stays internal to the tool implementation.
		return map[string]any{
			"__pixel_fallback": true,
			"__pixel_only":     result.PixelOnly,
			"session_id":       input.SessionID,
			"timed_out":        timedOut,
			"attempts":         attempts,
			"waited_ms":        int(time.Since(started).Milliseconds()),
			"wait_until_found": input.WaitUntilFound,
		}, nil
	}
	if !result.valid() {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "vision.find did not return a usable coordinate base"}
	}

	geometry := c.rememberLocateGeometry(input.SessionID, result.locateGeometry)
	matches := locateMatchesJSON(result.Matches)

	response := map[string]any{
		"session_id":       input.SessionID,
		"screenshot_id":    result.ScreenshotID,
		"matches":          matches,
		"count":            len(matches),
		"truncated":        result.Truncated,
		"source":           firstNonEmpty(result.Source, "uia"),
		"requested_source": firstNonEmpty(result.RequestedSource, "auto"),
		"ocr_language":     result.OcrLanguage,
		"ocr_note":         result.OcrNote,
		"visited_nodes":    result.VisitedNodes,
		"elapsed_ms":       result.ElapsedMS,
		// 等待语义的现场：attempts=查了几轮，timed_out=预算用完仍未命中（不是错误）。
		"timed_out":        timedOut,
		"attempts":         attempts,
		"waited_ms":        int(time.Since(started).Milliseconds()),
		"wait_until_found": input.WaitUntilFound,
		"width":            result.Width,
		"height":           result.Height,
		"screen_left":      result.ScreenLeft,
		"screen_top":       result.ScreenTop,
		"screen_width":     result.ScreenWidth,
		"screen_height":    result.ScreenHeight,
		// 明确的下一步：把 center 直接喂给 click，坐标基准就是 screenshot_id。
		"hint": fmt.Sprintf("click or drag with screenshot_id=%s and the center of the chosen match", result.ScreenshotID),
	}
	geometry.annotateCoordinates(response)
	return response, nil
}

func firstNonEmpty(values ...string) string {
	for _, value := range values {
		if strings.TrimSpace(value) != "" {
			return value
		}
	}
	return ""
}

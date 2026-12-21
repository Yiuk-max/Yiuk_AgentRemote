package agenttools

import (
	"context"
	"encoding/json"
)

const (
	nativeWaitForChangeOperation   = "vision.wait_change"
	nativeWaitUntilStableOperation = "vision.wait_stable"
	nativeWaitTimeoutSeconds       = 25
)

func (c *Core) waitForChange(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.waitForPixel(ctx, raw, nativeWaitForChangeOperation, true)
}

func (c *Core) waitUntilStable(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.waitForPixel(ctx, raw, nativeWaitUntilStableOperation, false)
}

func (c *Core) waitForPixel(ctx context.Context, raw json.RawMessage, operation string,
	change bool) (any, error) {
	var input struct {
		SessionID string `json:"session_id"`
		Region    []int  `json:"region"`
		Timeout   int    `json:"timeout_seconds"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	if input.Timeout == 0 {
		input.Timeout = 10
	}
	reply, err := c.invokeNative(ctx, input.SessionID, operation, map[string]any{
		"region": input.Region, "timeout_seconds": input.Timeout,
	}, nativeWaitTimeoutSeconds)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(operation,
				"该设备客户端不支持通用像素等待；请升级 Qt 客户端")
		}
		return nil, err
	}
	var data map[string]any
	if json.Unmarshal(reply, &data) != nil ||
		!validPixelWaitResult(data, input.Timeout, change) {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed " + operation + " result",
			Hint:    "客户端与 MCP 的版本可能不匹配；升级到同一发布批次后重试"}
	}
	data["session_id"] = input.SessionID
	return data, nil
}

func validPixelWaitResult(data map[string]any, timeout int, change bool) bool {
	elapsed, elapsedOK := data["elapsed_ms"].(float64)
	frames, framesOK := data["frames"].(float64)
	diff, diffOK := data["diff_ratio"].(float64)
	changedRatio, changedOK := data["changed_ratio"].(float64)
	id, idOK := data["screenshot_id"].(string)
	region, regionOK := data["region"].([]any)
	if !elapsedOK || !framesOK || !diffOK || !changedOK || !idOK || !regionOK ||
		elapsed < 0 || frames < 1 || diff < 0 || diff > 1 ||
		changedRatio < 0 || changedRatio > 1 || len(region) != 4 ||
		data["timeout_seconds"] != float64(timeout) {
		return false
	}
	for _, raw := range region {
		value, ok := raw.(float64)
		if !ok || value != float64(int(value)) || value < 0 {
			return false
		}
	}
	if !validScreenshotID(id) {
		return false
	}
	if change {
		changed, changedOK := data["changed"].(bool)
		timedOut, timedOutOK := data["timed_out"].(bool)
		return changedOK && timedOutOK && changed != timedOut
	}
	stable, stableOK := data["stable"].(bool)
	timedOut, timedOutOK := data["timed_out"].(bool)
	stableFrames, stableFramesOK := data["stable_frames"].(float64)
	return stableOK && timedOutOK && stableFramesOK && stable != timedOut &&
		(!stable || stableFrames >= 3)
}

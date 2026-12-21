package agenttools

import (
	"context"
	"encoding/json"
)

const (
	nativeReadColorOperation    = "vision.read_color"
	nativeReadProgressOperation = "vision.read_progress"
	nativeReadPixelTimeout      = 25
)

func (c *Core) readColor(ctx context.Context, raw json.RawMessage) (any, error) {
	var input struct {
		SessionID    string `json:"session_id"`
		X            int    `json:"x"`
		Y            int    `json:"y"`
		ScreenshotID string `json:"screenshot_id"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	args := map[string]any{"x": input.X, "y": input.Y}
	if input.ScreenshotID != "" {
		args["screenshot_id"] = input.ScreenshotID
	}
	reply, err := c.invokeNative(ctx, input.SessionID, nativeReadColorOperation, args,
		nativeReadPixelTimeout)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(nativeReadColorOperation,
				"该设备客户端不支持像素读取；请升级 Qt 客户端")
		}
		return nil, err
	}
	var data map[string]any
	if json.Unmarshal(reply, &data) != nil || !validReadColorResult(data) {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed read_color result"}
	}
	data["session_id"] = input.SessionID
	return data, nil
}

func (c *Core) readProgress(ctx context.Context, raw json.RawMessage) (any, error) {
	var input struct {
		SessionID   string `json:"session_id"`
		Region      []int  `json:"region"`
		Orientation string `json:"orientation"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	args := map[string]any{"region": input.Region}
	if input.Orientation != "" {
		args["orientation"] = input.Orientation
	}
	reply, err := c.invokeNative(ctx, input.SessionID, nativeReadProgressOperation, args,
		nativeReadPixelTimeout)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(nativeReadProgressOperation,
				"该设备客户端不支持进度读取；请升级 Qt 客户端")
		}
		return nil, err
	}
	var data map[string]any
	if json.Unmarshal(reply, &data) != nil || !validReadProgressResult(data) {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed read_progress result"}
	}
	data["session_id"] = input.SessionID
	return data, nil
}

func validReadColorResult(data map[string]any) bool {
	for _, key := range []string{"r", "g", "b", "a"} {
		value, ok := data[key].(float64)
		if !ok || value < 0 || value > 255 {
			return false
		}
	}
	id, ok := data["screenshot_id"].(string)
	return ok && validScreenshotID(id) && data["coordinate_space"] == "screenshot"
}

func validReadProgressResult(data map[string]any) bool {
	progress, progressOK := data["progress"].(float64)
	confidence, confidenceOK := data["confidence"].(float64)
	orientation, orientationOK := data["orientation"].(string)
	id, idOK := data["screenshot_id"].(string)
	region, regionOK := data["region"].([]any)
	if !progressOK || !confidenceOK || !orientationOK || !idOK || !regionOK ||
		progress < 0 || progress > 100 || confidence < 0 || confidence > 1 ||
		(orientation != "horizontal" && orientation != "vertical") ||
		!validScreenshotID(id) || len(region) != 4 {
		return false
	}
	return true
}

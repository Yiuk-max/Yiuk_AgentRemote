package agenttools

import (
	"context"
	"encoding/json"
	"strings"
)

const (
	nativeFindImageOperation = "vision.find_image"
	nativeFindImageTimeout   = 25
)

func (c *Core) findImage(ctx context.Context, raw json.RawMessage) (any, error) {
	var input struct {
		SessionID    string `json:"session_id"`
		TemplateName string `json:"template_name"`
		Region       []int  `json:"region"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	reply, err := c.invokeNative(ctx, input.SessionID, nativeFindImageOperation, map[string]any{
		"template_name": input.TemplateName,
		"region":        input.Region,
	}, nativeFindImageTimeout)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(nativeFindImageOperation,
				"该设备客户端不支持模板名称查找；请升级 Qt 客户端")
		}
		return nil, err
	}
	var data map[string]any
	if json.Unmarshal(reply, &data) != nil || !validFindImageResult(data, input.TemplateName) {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed find_image result",
			Hint:    "客户端与 MCP 的版本可能不匹配；升级到同一发布批次后重试"}
	}
	for _, key := range []string{
		"source", "requested_source", "threshold", "max_score", "uniform_area", "area_stddev",
		"roi_cached", "searched_area", "search_area", "truncated", "visited_nodes", "elapsed_ms",
	} {
		delete(data, key)
	}
	if matches, ok := data["matches"].([]any); ok {
		data["count"] = len(matches)
		for _, rawMatch := range matches {
			if match, ok := rawMatch.(map[string]any); ok {
				delete(match, "source")
			}
		}
		if len(matches) == 0 {
			data["hint"] = "No matching template was found in the current screenshot."
		}
	}
	data["session_id"] = input.SessionID
	return data, nil
}

func validFindImageResult(data map[string]any, templateName string) bool {
	templateID, idOK := data["template_id"].(string)
	if data["template_name"] != strings.TrimSpace(templateName) || !idOK ||
		!validScreenshotID(templateID) || data["source"] != "opencv" {
		return false
	}
	matches, ok := data["matches"].([]any)
	if !ok || len(matches) > 1 {
		return false
	}
	if rawCount, present := data["count"]; present {
		count, countOK := rawCount.(float64)
		if !countOK || count != float64(len(matches)) {
			return false
		}
	}
	if len(matches) == 0 {
		return true
	}
	match, ok := matches[0].(map[string]any)
	if !ok {
		return false
	}
	bbox, bboxOK := match["bbox"].([]any)
	center, centerOK := match["center"].([]any)
	score, scoreOK := match["score"].(float64)
	scale, scaleOK := match["scale"].(float64)
	if !bboxOK || len(bbox) != 4 || !centerOK || len(center) != 2 || !scoreOK || !scaleOK {
		return false
	}
	return score >= 0 && score <= 1 && scale > 0
}

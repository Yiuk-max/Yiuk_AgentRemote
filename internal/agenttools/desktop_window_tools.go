package agenttools

import (
	"bytes"
	"context"
	"encoding/json"
	"image/png"
	"regexp"
	"strconv"
	"strings"
)

// list_windows / window_at：设备端窗口枚举与坐标查窗口。
//
// 两者都只走原生通道（window.list / window.at）：窗口枚举是设备本地能力，
// 物理屏幕坐标、进程名、前台/最小化状态只能从设备端拿，脚本做不到。
// 设备不支持时返回 UNSUPPORTED_CLIENT，不回退假装"没有窗口"。

const (
	nativeListWindowsOperation   = "window.list"
	nativeWindowAtOperation      = "window.at"
	nativeInspectWindowOperation = "window.inspect"
	nativeWindowCaptureOperation = "window.capture"
	nativeWindowScrollOperation  = "window.scroll"
	nativeWindowManageOperation  = "window.manage"
	nativeWindowStepsOperation   = "window.steps"
	nativeActOnElementOperation  = "window.act"
	// 窗口枚举是本地快照，不碰输入，给一个宽松但仍受平台 25 秒上限约束的超时。
	// 元素树快照与单元素动作同属设备本地只读/轻量事务，沿用同一超时预算。
	nativeWindowTimeoutSeconds = 15
)

// windowEntry 是 list_windows 的每个元素，也是 window_at 返回的窗口描述。
type windowEntry struct {
	Handle             string `json:"handle"`
	Title              string `json:"title"`
	Class              string `json:"class"`
	PID                int64  `json:"pid"`
	ProcessName        string `json:"process_name"`
	Framework          string `json:"framework"`
	UIACoordinateSpace string `json:"uia_coordinate_space"`
	Compatibility      string `json:"compatibility"`
	PixelFallback      bool   `json:"pixel_fallback"`
	Rect               []int  `json:"rect"`
	Minimized          bool   `json:"minimized"`
	Visible            bool   `json:"visible"`
	Foreground         bool   `json:"foreground"`
}

func (c *Core) listWindows(ctx context.Context, raw json.RawMessage) (any, error) {
	var input struct {
		SessionID        string `json:"session_id"`
		IncludeHidden    bool   `json:"include_hidden"`
		IncludeAuxiliary bool   `json:"include_auxiliary"`
		ProcessName      string `json:"process_name"`
		Title            string `json:"title"`
		Limit            int    `json:"limit"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
	}
	if input.Limit == 0 {
		input.Limit = 200
	}
	arguments := map[string]any{
		"include_hidden":    input.IncludeHidden,
		"include_auxiliary": input.IncludeAuxiliary,
		"limit":             input.Limit,
	}
	if strings.TrimSpace(input.ProcessName) != "" {
		arguments["process_name"] = strings.TrimSpace(input.ProcessName)
	}
	if strings.TrimSpace(input.Title) != "" {
		arguments["title"] = strings.TrimSpace(input.Title)
	}
	rawResult, err := c.invokeNative(ctx, input.SessionID, nativeListWindowsOperation, arguments,
		nativeWindowTimeoutSeconds)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(nativeListWindowsOperation,
				"该设备的客户端还不支持窗口枚举；请设备所有者升级 Qt 客户端（其他工具不受影响）")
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
	if err := decodeArguments(raw, &input); err != nil {
		return nil, err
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
			return nil, unsupportedClient(nativeWindowAtOperation,
				"该设备的客户端还不支持窗口定位；请设备所有者升级 Qt 客户端（其他工具不受影响）")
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
		"session_id":           input.SessionID,
		"x":                    input.X,
		"y":                    input.Y,
		"screen_x":             result.ScreenX,
		"screen_y":             result.ScreenY,
		"handle":               result.Handle,
		"title":                result.Title,
		"class":                result.Class,
		"pid":                  result.PID,
		"process_name":         result.ProcessName,
		"framework":            result.Framework,
		"uia_coordinate_space": result.UIACoordinateSpace,
		"compatibility":        result.Compatibility,
		"pixel_fallback":       result.PixelFallback,
		"rect":                 result.Rect,
		"minimized":            result.Minimized,
		"visible":              result.Visible,
		"foreground":           result.Foreground,
		"coordinate_space":     "screen",
	}
	if id := strings.TrimSpace(input.ScreenshotID); id != "" {
		response["screenshot_id"] = id
	}
	return response, nil
}

// 控件编号只对这次快照有效。窗口操作不回退脚本、桌面坐标或自动重试。
var snapshotIDPattern = regexp.MustCompile("^[0-9a-f]{32}$")

func (c *Core) inspectWindow(ctx context.Context, raw json.RawMessage) (any, []Image, error) {
	data, err := c.windowControls(ctx, raw, nativeInspectWindowOperation)
	if err != nil {
		return nil, nil, err
	}
	if compact := formatCompactSnapshot(data); compact != "" {
		data["compact"] = compact
	}
	path, _ := data["path"].(string)
	if path == "" {
		return data, nil, nil
	}
	session := data["session_id"].(string)
	delete(data, "path")
	defer c.releaseNativeScreenshotAsync(session, path)
	pixels, err := c.downloadScreenshot(ctx, session, path)
	if err != nil {
		return nil, nil, err
	}
	config, err := png.DecodeConfig(bytes.NewReader(pixels))
	if err != nil || data["width"] != float64(config.Width) || data["height"] != float64(config.Height) {
		return nil, nil, &Error{Code: "SCREENSHOT_FAILED", Message: "window PNG does not match the reported dimensions"}
	}
	data["size_bytes"] = len(pixels)
	return data, []Image{{MIMEType: "image/png", Data: pixels}}, nil
}

func (c *Core) runSteps(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.windowControls(ctx, raw, nativeWindowStepsOperation)
}

func (c *Core) windowAction(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.windowControls(ctx, raw, nativeWindowManageOperation)
}

func (c *Core) scroll(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.windowControls(ctx, raw, nativeWindowScrollOperation)
}

func (c *Core) actOnElement(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.windowControls(ctx, raw, nativeActOnElementOperation)
}

// MCP 和设备的入参契约除 session_id 外相同；schema 已检查条件必填和字段范围。
func (c *Core) windowControls(ctx context.Context, raw json.RawMessage, operation string) (map[string]any, error) {
	var args map[string]any
	if err := decodeArguments(raw, &args); err != nil {
		return nil, err
	}
	session, _ := args["session_id"].(string)
	delete(args, "session_id")
	if operation == nativeInspectWindowOperation {
		if args["limit"] == nil {
			args["limit"] = float64(100)
		}
		if args["screenshot"] == true {
			operation = nativeWindowCaptureOperation
			if args["annotate"] == nil {
				args["annotate"] = true
			}
			if args["max_width"] == nil {
				args["max_width"] = float64(defaultScreenshotMaxWidth)
			}
		}
		delete(args, "screenshot")
	} else if operation == nativeWindowScrollOperation && args["ticks"] == nil {
		args["ticks"] = float64(3)
	}
	timeout := nativeWindowTimeoutSeconds
	if operation == nativeWindowStepsOperation {
		timeout = 25
		seen := map[string]bool{}
		steps, _ := args["steps"].([]any)
		for _, rawStep := range steps {
			step, _ := rawStep.(map[string]any)
			element, _ := step["element"].(string)
			if element != "" {
				if seen[element] {
					return nil, &Error{Code: "INVALID_ARGUMENT", Message: "use each element only once per sequence"}
				}
				seen[element] = true
			}
		}
	}
	reply, err := c.invokeNative(ctx, session, operation, args, timeout)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(operation, "该设备不支持此控件操作；请升级平台和 Qt 客户端")
		}
		return nil, err
	}
	var data map[string]any
	if json.Unmarshal(reply, &data) != nil || !validControlResult(operation, args, data) {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID", Message: "device returned a malformed " + operation + " result",
			Hint: "客户端返回的窗口或控件信息不匹配；请检查版本并重新读取窗口，不要重复提交动作"}
	}
	data["session_id"] = session
	if operation == nativeWindowStepsOperation {
		if obs, ok := data["observation"].(map[string]any); ok {
			if compact := formatCompactDiff(obs); compact != "" {
				obs["compact"] = formatCompactSnapshot(obs)
				data["observation_compact"] = compact
			}
		}
	}
	return data, nil
}

// 校验回包归属。仍保留 diff 等扩展字段，不把其它窗口或快照的结果当作本次成功。
func validControlResult(operation string, args, data map[string]any) bool {
	if operation == nativeWindowCaptureOperation {
		path, _ := data["path"].(string)
		if path == "" || data["format"] != "png" || data["annotate"] != args["annotate"] || data["image_coordinate_space"] != "window" {
			return false
		}
	} else if _, present := data["path"]; present {
		return false
	}
	if operation == nativeWindowStepsOperation {
		steps, _ := args["steps"].([]any)
		results, _ := data["results"].([]any)
		if data["snapshot_id"] != args["snapshot_id"] || len(results) != len(steps) || data["completed"] != float64(len(steps)) {
			return false
		}
		for i, step := range steps {
			row, _ := results[i].(map[string]any)
			target, _ := step.(map[string]any)
			if row["action"] != target["action"] {
				return false
			}
			if row["skipped"] == true && target["optional"] == true {
				continue
			}
			if target["element"] != nil && row["element"] != target["element"] {
				return false
			}
			if row["delivered"] != true {
				return false
			}
		}
		if args["observe"] == true {
			if reason, _ := data["observation_error"].(string); reason != "" {
				return true
			}
			observation, _ := data["observation"].(map[string]any)
			if observation["snapshot_id"] == args["snapshot_id"] {
				return false
			}
			return observation["path"] == nil && validWindowObservation(observation, 100)
		}
		return true
	}
	if operation == nativeWindowManageOperation {
		_, verified := data["verified"].(bool)
		return verified && data["handle"] == args["handle"] && data["pid"] == args["pid"] && data["action"] == args["action"] && data["delivered"] == true
	}
	if operation == nativeWindowScrollOperation {
		return data["snapshot_id"] == args["snapshot_id"] && data["direction"] == args["direction"] && data["ticks"] == args["ticks"] && data["delivered"] == true
	}
	if operation == nativeActOnElementOperation {
		_, verified := data["verified"].(bool)
		return verified && data["delivered"] == true && data["snapshot_id"] == args["snapshot_id"] &&
			data["element"] == args["element"] && data["action"] == args["action"]
	}
	limit, _ := args["limit"].(float64)
	return data["handle"] == args["handle"] && data["pid"] == args["pid"] && validWindowObservation(data, limit)
}

func validWindowObservation(data map[string]any, limit float64) bool {
	id, _ := data["snapshot_id"].(string)
	handle, _ := data["handle"].(string)
	pid, _ := data["pid"].(float64)
	if handle == "" || pid < 1 || pid != float64(uint32(pid)) {
		return false
	}
	elements, ok := data["elements"].([]any)
	_, truncated := data["truncated"].(bool)
	coordinateSpace, _ := data["coordinate_space"].(string)
	if !ok || !truncated || !snapshotIDPattern.MatchString(id) || (coordinateSpace != "screen" && coordinateSpace != "browser") ||
		data["count"] != float64(len(elements)) || float64(len(elements)) > limit {
		return false
	}
	framework, frameworkOK := data["framework"].(string)
	uiaSpace, uiaSpaceOK := data["uia_coordinate_space"].(string)
	compatibility, compatibilityOK := data["compatibility"].(string)
	_, pixelFallbackOK := data["pixel_fallback"].(bool)
	if !frameworkOK || !uiaSpaceOK || !compatibilityOK || !pixelFallbackOK ||
		framework == "" || uiaSpace == "" || compatibility == "" {
		return false
	}
	if coordinateSpace == "browser" && (framework != "chromium" && framework != "electron" && framework != "cef" || compatibility != "uia-or-cdp") {
		return false
	}
	for i, raw := range elements {
		row, _ := raw.(map[string]any)
		rect, rectOK := row["rect"].([]any)
		actions, actionsOK := row["actions"].([]any)
		_, enabledOK := row["enabled"].(bool)
		if row["element"] != "#"+strconv.Itoa(i+1) || !actionsOK || !enabledOK ||
			(coordinateSpace == "screen" && (!rectOK || len(rect) != 4)) ||
			(rectOK && len(rect) != 4) || (!rectOK && row["rect"] != nil) {
			return false
		}
		for _, n := range rect {
			v, ok := n.(float64)
			if !ok || v != float64(int32(v)) {
				return false
			}
		}
		for _, action := range actions {
			if action != "invoke" && action != "set_value" {
				return false
			}
		}
		if parent, present := row["parent"]; present {
			ref, ok := parent.(string)
			if !ok || !validHierarchyRef(ref, true) {
				return false
			}
		}
		if children, present := row["children"]; present {
			items, ok := children.([]any)
			if !ok {
				return false
			}
			for _, child := range items {
				ref, ok := child.(string)
				if !ok || !validHierarchyRef(ref, false) {
					return false
				}
			}
		}
		if path, present := row["path"]; present {
			items, ok := path.([]any)
			if !ok {
				return false
			}
			for _, node := range items {
				ref, ok := node.(string)
				if !ok || !validHierarchyRef(ref, true) {
					return false
				}
			}
		}
		if offset, present := data["offset"]; present {
			value, ok := offset.(float64)
			if !ok || value != float64(int(value)) || value < 0 || value > 5000 {
				return false
			}
		}
		if total, present := data["total_count"]; present {
			value, ok := total.(float64)
			if !ok || value != float64(int(value)) || value < float64(len(elements)) {
				return false
			}
		}
		if next, present := data["next_offset"]; present {
			value, ok := next.(float64)
			if !ok || value != float64(int(value)) || value < 0 {
				return false
			}
		}
		if hasMore, present := data["has_more"]; present {
			if _, ok := hasMore.(bool); !ok {
				return false
			}
		}
		if offset, offsetPresent := data["offset"].(float64); offsetPresent {
			if next, nextPresent := data["next_offset"].(float64); nextPresent && next != offset+float64(len(elements)) {
				return false
			}
			if total, totalPresent := data["total_count"].(float64); totalPresent {
				if next, nextPresent := data["next_offset"].(float64); nextPresent {
					if hasMore, hasPresent := data["has_more"].(bool); hasPresent && hasMore != (next < total) {
						return false
					}
				}
			}
		}
	}
	if hierarchy, present := data["hierarchy_complete"]; present {
		if _, ok := hierarchy.(bool); !ok {
			return false
		}
	}
	if tree, present := data["tree"]; present {
		if !validHierarchyTree(tree) {
			return false
		}
	}
	return true
}

func validHierarchyRef(ref string, allowRoot bool) bool {
	if allowRoot && ref == "#0" {
		return true
	}
	if len(ref) < 2 || ref[0] != '#' {
		return false
	}
	n, err := strconv.Atoi(ref[1:])
	return err == nil && n >= 1 && n <= 100
}

func validHierarchyTree(raw any) bool {
	return validHierarchyTreeLevel(raw, true, 0)
}

func validHierarchyTreeLevel(raw any, allowRoot bool, depth int) bool {
	if depth > 64 {
		return false
	}
	nodes, ok := raw.([]any)
	if !ok {
		return false
	}
	for _, rawNode := range nodes {
		node, ok := rawNode.(map[string]any)
		if !ok {
			return false
		}
		ref, ok := node["element"].(string)
		if !ok || !validHierarchyRef(ref, allowRoot) {
			return false
		}
		children, ok := node["children"].([]any)
		if !ok || !validHierarchyTreeLevel(children, false, depth+1) {
			return false
		}
	}
	return true
}

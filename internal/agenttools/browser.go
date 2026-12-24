package agenttools

import (
	"context"
	"encoding/json"
	"strconv"
)

const (
	nativeBrowserOpenOperation     = "browser.open"
	nativeBrowserTargetsOperation  = "browser.targets"
	nativeBrowserSnapshotOperation = "browser.snapshot"
	nativeBrowserActOperation      = "browser.act"
	nativeBrowserTimeoutSeconds    = 15
)

func (c *Core) browserOpen(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.browserNative(ctx, raw, nativeBrowserOpenOperation, validBrowserOpenResult)
}

func (c *Core) browserTargets(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.browserNative(ctx, raw, nativeBrowserTargetsOperation, validBrowserTargetsResult)
}

func (c *Core) browserSnapshot(ctx context.Context, raw json.RawMessage) (any, error) {
	data, err := c.browserNative(ctx, raw, nativeBrowserSnapshotOperation, validBrowserSnapshotResult)
	if err != nil {
		return nil, err
	}
	if m, ok := data.(map[string]any); ok {
		if compact := formatCompactSnapshot(m); compact != "" {
			m["compact"] = compact
		}
	}
	return data, nil
}

func (c *Core) browserAct(ctx context.Context, raw json.RawMessage) (any, error) {
	return c.browserNative(ctx, raw, nativeBrowserActOperation, validBrowserActResult)
}

func (c *Core) browserNative(ctx context.Context, raw json.RawMessage, operation string,
	valid func(map[string]any, map[string]any) bool) (any, error) {
	var args map[string]any
	if err := decodeArguments(raw, &args); err != nil {
		return nil, err
	}
	session, _ := args["session_id"].(string)
	delete(args, "session_id")
	reply, err := c.invokeNative(ctx, session, operation, args, nativeBrowserTimeoutSeconds)
	if err != nil {
		if isUnsupportedNative(err) {
			return nil, unsupportedClient(operation, "该设备不支持浏览器 CDP 操作；请升级 Qt 客户端")
		}
		return nil, err
	}
	var data map[string]any
	if json.Unmarshal(reply, &data) != nil || !valid(args, data) {
		return nil, &Error{Code: "NATIVE_RESULT_INVALID",
			Message: "device returned a malformed " + operation + " result",
			Hint:    "客户端与 MCP 版本可能不匹配；升级到同一发布批次后重试"}
	}
	data["session_id"] = session
	return data, nil
}

func validBrowserOpenResult(args, data map[string]any) bool {
	browserID, _ := data["browser_id"].(string)
	endpoint, _ := data["endpoint"].(string)
	target, _ := data["target"].(map[string]any)
	return browserID != "" && endpoint != "" && target["target_id"] != nil &&
		target["web_socket_url"] != nil
}

func validBrowserTargetsResult(args, data map[string]any) bool {
	endpoint, _ := data["endpoint"].(string)
	targets, ok := data["targets"].([]any)
	if endpoint == "" || !ok || data["count"] != float64(len(targets)) {
		return false
	}
	for _, raw := range targets {
		target, _ := raw.(map[string]any)
		if target["target_id"] == nil || target["web_socket_url"] == nil {
			return false
		}
	}
	return true
}

func validBrowserSnapshotResult(args, data map[string]any) bool {
	id, _ := data["snapshot_id"].(string)
	target, _ := data["target_id"].(string)
	elements, ok := data["elements"].([]any)
	if !snapshotIDPattern.MatchString(id) || target == "" || !ok ||
		data["count"] != float64(len(elements)) || data["coordinate_space"] != "browser" {
		return false
	}
	for i, raw := range elements {
		row, _ := raw.(map[string]any)
		if row["element"] != "#"+strconv.Itoa(i+1) || row["backend_node_id"] == nil {
			return false
		}
		if parent, present := row["parent"]; present {
			ref, ok := parent.(string)
			if !ok || !validHierarchyRef(ref, true) {
				return false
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
	}
	if tree, present := data["tree"]; present && !validHierarchyTree(tree) {
		return false
	}
	return true
}

func validBrowserActResult(args, data map[string]any) bool {
	action, _ := args["action"].(string)
	if data["action"] != action || data["delivered"] != true {
		return false
	}
	if action == "navigate" {
		return data["url"] == args["url"] && data["target_id"] != nil
	}
	return data["snapshot_id"] == args["snapshot_id"] && data["element"] == args["element"] &&
		data["verified"] != nil
}

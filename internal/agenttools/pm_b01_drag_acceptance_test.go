package agenttools

import (
	"context"
	"encoding/json"
	"strings"
	"testing"
)

// 本文件是 b01/T-45 的独立验收测试（Tester 专属，不并入 Worker 单测）。
// 只针对 desktop_drag.go 的前台断言接线契约，全部用进程内 mock，不触碰真实设备。

// pmDragCore 直接登记一张截图并让 nativeImpl 只处理 input.drag，
// 供前台断言与拖动的用例复用（不需要真的抓屏）。
func pmDragCore(t *testing.T, impl func(operation string, arguments json.RawMessage) (json.RawMessage, error)) (*Core, *nativeBackend) {
	t.Helper()
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		return impl(operation, arguments)
	}
	core := NewCore(backend)
	core.desktop.remember("s1", screenshotRef{ID: "0123456789ab", Geometry: screenGeometry{
		ScreenWidth: 1000, ScreenHeight: 800, Width: 1000, Height: 800,
	}})
	return core, backend
}

const pmDragSuccess = `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true}`
const pmDragGuardedSuccess = `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true,"foreground_changed":true,"foreground_after":"无标题 - 记事本","foreground_title":"记事本"}`

// --- B1：schema 与 catalog 校验入口 ---

func TestPMDragSchemaContainsGuardFields(t *testing.T) {
	var dragSpec *ToolSpec
	for _, spec := range NewCore(nil).Tools() {
		if spec.Name == Drag {
			dragSpec = &spec
			break
		}
	}
	if dragSpec == nil {
		t.Fatal("drag tool spec not found")
	}
	var schema struct {
		Properties map[string]json.RawMessage `json:"properties"`
	}
	if err := json.Unmarshal(dragSpec.InputSchema, &schema); err != nil {
		t.Fatalf("decode drag schema: %v", err)
	}

	title, ok := schema.Properties["expect_window_title"]
	if !ok {
		t.Fatalf("drag schema missing expect_window_title: %#v", schema.Properties)
	}
	var titleSchema struct {
		Type      string `json:"type"`
		Pattern   string `json:"pattern"`
		MinLength int    `json:"minLength"`
		MaxLength int    `json:"maxLength"`
	}
	if err := json.Unmarshal(title, &titleSchema); err != nil {
		t.Fatalf("decode expect_window_title schema: %v", err)
	}
	if titleSchema.Type != "string" || titleSchema.Pattern != `\S` || titleSchema.MinLength != 1 || titleSchema.MaxLength != 200 {
		t.Fatalf("expect_window_title schema wrong: %+v", titleSchema)
	}

	change, ok := schema.Properties["expect_foreground_change"]
	if !ok {
		t.Fatalf("drag schema missing expect_foreground_change: %#v", schema.Properties)
	}
	var changeSchema struct {
		Type string `json:"type"`
	}
	if err := json.Unmarshal(change, &changeSchema); err != nil {
		t.Fatalf("decode expect_foreground_change schema: %v", err)
	}
	if changeSchema.Type != "boolean" {
		t.Fatalf("expect_foreground_change type = %q, want boolean", changeSchema.Type)
	}
}

func TestPMDragRejectsInvalidGuardViaCatalogNoNativeCall(t *testing.T) {
	longTitle := strings.Repeat("a", 201)
	cases := []struct {
		name  string
		field string
	}{
		{"blank title", `"expect_window_title":"   "`},
		{"overlong title", `"expect_window_title":"` + longTitle + `"`},
		{"title wrong type", `"expect_window_title":123`},
		{"change wrong type", `"expect_foreground_change":"yes"`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(_ string, _ string, _ json.RawMessage) (json.RawMessage, error) {
				t.Fatal("native channel must not be reached when catalog validation rejects")
				return nil, nil
			}
			core := NewCore(backend)
			core.desktop.remember("s1", screenshotRef{ID: "0123456789ab", Geometry: screenGeometry{
				ScreenWidth: 1000, ScreenHeight: 800, Width: 1000, Height: 800,
			}})
			response := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400],`+tc.field+`}`))
			if response.OK || response.Code != "INVALID_ARGUMENT" {
				t.Fatalf("got %#v, want INVALID_ARGUMENT", response)
			}
			if backend.nativeCalls != 0 || backend.commands != 0 {
				t.Fatalf("catalog rejection must not reach backend: native=%d commands=%d", backend.nativeCalls, backend.commands)
			}
		})
	}
}

// --- B2：trim / true 精确下发，省略 / false 不新增参数 ---

func TestPMDragForwardGuardExactly(t *testing.T) {
	cases := []struct {
		name         string
		request      string
		wantTitle    string
		wantChange   any // nil = key must be absent
		titleAbsent  bool
		changeAbsent bool
	}{
		{"title trimmed", `,"expect_window_title":" 记事本 "`, "记事本", nil, false, true},
		{"change true", `,"expect_foreground_change":true`, "", true, true, false},
		{"omitted", ``, "", nil, true, true},
		{"change false omitted", `,"expect_foreground_change":false`, "", nil, true, true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			var forwarded map[string]any
			core, _ := pmDragCore(t, func(operation string, arguments json.RawMessage) (json.RawMessage, error) {
				if operation != nativeDragOperation {
					t.Fatalf("unexpected operation %q", operation)
				}
				if err := json.Unmarshal(arguments, &forwarded); err != nil {
					t.Fatalf("arguments not JSON: %v", err)
				}
				return json.RawMessage(pmDragGuardedSuccess), nil
			})
			response := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400]`+tc.request+`}`))
			if !response.OK {
				t.Fatalf("drag failed: %#v", response)
			}
			if tc.titleAbsent {
				if _, has := forwarded["expect_window_title"]; has {
					t.Fatalf("expect_window_title must be absent: %#v", forwarded)
				}
			} else if forwarded["expect_window_title"] != tc.wantTitle {
				t.Fatalf("expect_window_title = %#v, want %q", forwarded["expect_window_title"], tc.wantTitle)
			}
			if tc.changeAbsent {
				if _, has := forwarded["expect_foreground_change"]; has {
					t.Fatalf("expect_foreground_change must be absent: %#v", forwarded)
				}
			} else if forwarded["expect_foreground_change"] != tc.wantChange {
				t.Fatalf("expect_foreground_change = %#v, want %v", forwarded["expect_foreground_change"], tc.wantChange)
			}
		})
	}
}

// --- B3：FOREGROUND_MISMATCH 不被包装成成功，data/hint 原样透传 ---

func TestPMDragMismatchPreservesDataAndHint(t *testing.T) {
	core, backend := pmDragCore(t, func(operation string, _ json.RawMessage) (json.RawMessage, error) {
		if operation != nativeDragOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		return nil, &Error{
			Code:    "FOREGROUND_MISMATCH",
			Message: "前台窗口不匹配，没有发送任何输入事件",
			Hint:    "先用 wait_for(window_title=…) 或 click 激活目标窗口",
			Data:    map[string]any{"foreground_title": "Windows PowerShell", "sent": false},
		}
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
	if response.OK || response.Code != "FOREGROUND_MISMATCH" {
		t.Fatalf("got %#v, want FOREGROUND_MISMATCH", response)
	}
	if response.Hint == "" {
		t.Fatalf("hint must be preserved: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["sent"] != false {
		t.Fatalf("mismatch must report sent=false: %#v", data)
	}
	if data["foreground_title"] != "Windows PowerShell" {
		t.Fatalf("foreground_title must be preserved: %#v", data)
	}
	if backend.commands != 0 {
		t.Fatalf("drag must not fall back to scripts: %d scripts", backend.commands)
	}
}

// --- B4：foreground_verified 缺失/false 与 change 回执缺失均失败封闭 ---

func TestPMDragUnverifiedFailsClosed(t *testing.T) {
	cases := []struct {
		name     string
		envelope string
	}{
		{"verified absent", pmDragSuccess},
		{"verified false", `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":false}`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(tc.envelope), nil
			})
			response := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
			if response.OK || response.Code != "FOREGROUND_UNVERIFIED" {
				t.Fatalf("got %#v, want FOREGROUND_UNVERIFIED", response)
			}
			data, _ := response.Data.(map[string]any)
			if data["verified"] != false || data["expect_window_title"] != "记事本" {
				t.Fatalf("unverified must say so explicitly: %#v", data)
			}
		})
	}
}

func TestPMDragChangeReceiptAbsentFailsClosed(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true}`), nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_foreground_change":true}`))
	if response.OK || response.Code != "FOREGROUND_UNVERIFIED" {
		t.Fatalf("got %#v, want FOREGROUND_UNVERIFIED (change receipt absent)", response)
	}
}

// --- B5：请求 expect_foreground_change 与回执 foreground_changed 区分 ---

func TestPMDragGuardedChangeReportsForegroundTitle(t *testing.T) {
	// docs/mcp-tools.md 契约：expect_foreground_change 成功响应须附
	// foreground_title（操作前）与 foreground_after（操作后）。
	cases := []struct {
		name     string
		changed  bool
		envelope string
	}{
		{"unchanged", false, `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true,"foreground_changed":false,"foreground_after":"记事本","foreground_title":"记事本"}`},
		{"changed", true, `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true,"foreground_changed":true,"foreground_after":"无标题 - 记事本","foreground_title":"记事本"}`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(tc.envelope), nil
			})
			response := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_foreground_change":true}`))
			if !response.OK {
				t.Fatalf("guarded change drag failed: %#v", response)
			}
			data, _ := response.Data.(map[string]any)
			if data["foreground_changed"] != tc.changed || data["verified"] != tc.changed {
				t.Fatalf("changed/verified = %v/%v, want %v", data["foreground_changed"], data["verified"], tc.changed)
			}
			if _, ok := data["foreground_after"]; !ok {
				t.Fatalf("foreground_after（操作后）missing: %#v", data)
			}
			if got, ok := data["foreground_title"].(string); !ok || got != "记事本" {
				t.Fatalf("契约违反：guarded change 响应缺失/错误 foreground_title（操作前）; got %#v（期望 \"记事本\"）", data["foreground_title"])
			}
		})
	}
}

func TestPMDragTitleOnlyGuardDoesNotRequireChangeReceipt(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true}`), nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
	if !response.OK {
		t.Fatalf("title-only guard drag failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["foreground_verified"] != true || data["verified"] != true || data["expect_window_title"] != "记事本" {
		t.Fatalf("guarded success fields wrong: %#v", data)
	}
	if _, has := data["foreground_changed"]; has {
		t.Fatalf("no change requested, foreground_changed must be absent: %#v", data)
	}
	if _, has := data["foreground_after"]; has {
		t.Fatalf("no change requested, foreground_after must be absent: %#v", data)
	}
}

func TestPMDragNoGuardKeepsLegacyResponse(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(pmDragSuccess), nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400]}`))
	if !response.OK {
		t.Fatalf("unguarded drag failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	for _, field := range []string{"foreground_verified", "verified", "expect_window_title", "foreground_changed", "foreground_after"} {
		if _, has := data[field]; has {
			t.Fatalf("unguarded legacy response must not contain %q: %#v", field, data)
		}
	}
	if data["released"] != true {
		t.Fatalf("released missing/wrong: %#v", data)
	}
}

// --- B6：release 保证、畸形、陈旧截图、越界、无能力、坐标/时长保留 ---

func TestPMDragGuardDoesNotBypassRelease(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"from":[100,200],"to":[300,400],"duration_ms":800,"hold_ms":120,"released":false,"foreground_verified":true,"foreground_changed":true,"foreground_after":"X"}`), nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
	if response.OK || response.Code != "DRAG_NOT_RELEASED" {
		t.Fatalf("got %#v, want DRAG_NOT_RELEASED (guard must not bypass release)", response)
	}
}

func TestPMDragRejectsMalformedResult(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`not-json`), nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400]}`))
	if response.OK || response.Code != "NATIVE_RESULT_INVALID" {
		t.Fatalf("got %#v, want NATIVE_RESULT_INVALID", response)
	}
}

func TestPMDragStaleScreenshotRejected(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		t.Fatal("stale screenshot must be rejected before any native call")
		return nil, nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"screenshot_id":"deadbeefcafe"}`))
	if response.OK || response.Code != "STALE_SCREENSHOT" {
		t.Fatalf("got %#v, want STALE_SCREENSHOT", response)
	}
}

func TestPMDragRequiresScreenshot(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, _ string, _ json.RawMessage) (json.RawMessage, error) {
		t.Fatal("missing screenshot must be rejected before any native call")
		return nil, nil
	}
	core := NewCore(backend)
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400]}`))
	if response.OK || response.Code != "SCREENSHOT_REQUIRED" {
		t.Fatalf("got %#v, want SCREENSHOT_REQUIRED", response)
	}
}

func TestPMDragOutOfBoundsRejected(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		t.Fatal("out-of-bounds coordinates must be rejected before any native call")
		return nil, nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[99999,400]}`))
	if response.OK || response.Code != "INVALID_ARGUMENT" {
		t.Fatalf("got %#v, want INVALID_ARGUMENT", response)
	}
}

func TestPMDragUnsupportedNoScriptFallback(t *testing.T) {
	core, backend := pmDragCore(t, func(operation string, _ json.RawMessage) (json.RawMessage, error) {
		if operation != nativeDragOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise " + operation}
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400]}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" || response.Hint == "" {
		t.Fatalf("got %#v, want UNSUPPORTED_CLIENT with hint", response)
	}
	if backend.commands != 0 {
		t.Fatalf("drag must not fall back to scripts: %d scripts", backend.commands)
	}
}

func TestPMDragPreservesCoordsAndTimings(t *testing.T) {
	core, _ := pmDragCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(pmDragSuccess), nil
	})
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"duration_ms":800,"hold_ms":120}`))
	if !response.OK {
		t.Fatalf("drag failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["released"] != true || data["input_source"] != "native" {
		t.Fatalf("unexpected result: %#v", data)
	}
	if data["duration_ms"] != 800 || data["hold_ms"] != 120 {
		t.Fatalf("timings missing/wrong: %#v", data)
	}
	if from, ok := data["from"].([]int); !ok || len(from) != 2 {
		t.Fatalf("from missing: %#v", data["from"])
	}
	if screenFrom, ok := data["screen_from"].([]int); !ok || len(screenFrom) != 2 {
		t.Fatalf("screen_from missing: %#v", data["screen_from"])
	}
}

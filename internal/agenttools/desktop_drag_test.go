package agenttools

import (
	"context"
	"encoding/json"
	"strings"
	"testing"
)

// drag：原生拖动（按住左键 -> 移动 -> 抬起）。前台断言（expect_window_title /
// expect_foreground_change）的接线用 dragForegroundCore + 表驱动覆盖，不再每例重复几十行 setup。

// 前台断言用例共用的成功回执。
const (
	dragOkEnvelope       = `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true}`
	dragVerifiedEnvelope = `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true,"foreground_changed":true,"foreground_title":"记事本","foreground_after":"无标题 - 记事本"}`
)

func TestDragUsesNativeChannel(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var dragArguments map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		switch operation {
		case nativeScreenshotOperation:
			return captureEnvelope(), nil
		case nativeDragOperation:
			if err := json.Unmarshal(arguments, &dragArguments); err != nil {
				t.Fatalf("drag arguments are not JSON: %v", err)
			}
			return json.RawMessage(dragOkEnvelope), nil
		}
		t.Fatalf("unexpected native operation %q", operation)
		return nil, nil
	}
	core := NewCore(backend)

	if shot := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`)); !shot.OK {
		t.Fatalf("screenshot failed: %#v", shot)
	}
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"duration_ms":800,"hold_ms":120}`))
	if !response.OK {
		t.Fatalf("drag failed: %#v", response)
	}
	if backend.commands != 0 {
		t.Fatalf("drag ran %d scripts, want 0", backend.commands)
	}
	if dragArguments["screenshot_id"] != "0123456789ab" {
		t.Fatalf("screenshot_id was not forwarded: %#v", dragArguments)
	}
	if duration, _ := dragArguments["duration_ms"].(float64); duration != 800 {
		t.Fatalf("duration_ms was not forwarded: %#v", dragArguments["duration_ms"])
	}
	if hold, _ := dragArguments["hold_ms"].(float64); hold != 120 {
		t.Fatalf("hold_ms was not forwarded: %#v", dragArguments["hold_ms"])
	}

	data, _ := response.Data.(map[string]any)
	if data["released"] != true || data["input_source"] != "native" {
		t.Fatalf("unexpected drag result %#v", data)
	}
	if data["duration_ms"] != 800 || data["hold_ms"] != 120 {
		t.Fatalf("timings missing from the result: %#v", data)
	}
	// 坐标必须回显截图坐标与物理坐标两套，agent 才能自己核对。
	if from, ok := data["from"].([]int); !ok || len(from) != 2 {
		t.Fatalf("from missing: %#v", data["from"])
	}
	if screenFrom, ok := data["screen_from"].([]int); !ok || len(screenFrom) != 2 {
		t.Fatalf("screen_from missing: %#v", data["screen_from"])
	}
	// T-25：drag 结果同样带统一坐标空间标注（1568/3840 → scale=0.4083）。
	if data["scale"] != 0.4083 || data["coordinate_space"] != "screenshot" {
		t.Fatalf("coordinate fields missing from drag result: scale=%#v space=%#v", data["scale"], data["coordinate_space"])
	}
	if note, _ := data["coordinate_note"].(string); note == "" {
		t.Fatal("coordinate_note must be present in drag result")
	}
}

func TestDragRequiresClientSupport(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
		if operation == nativeScreenshotOperation {
			return captureEnvelope(), nil
		}
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise " + operation}
	}
	core := NewCore(backend)
	if shot := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`)); !shot.OK {
		t.Fatalf("screenshot failed: %#v", shot)
	}
	commandsBefore := backend.commands
	response := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[1,2],"to":[3,4]}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" || response.Hint == "" {
		t.Fatalf("got %#v, want UNSUPPORTED_CLIENT with a hint", response)
	}
	if backend.commands != commandsBefore {
		t.Fatal("drag must not fall back to scripts")
	}
}

func TestDragRejectsBadArgumentsAndMissingRelease(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
		if operation == nativeScreenshotOperation {
			return captureEnvelope(), nil
		}
		// 设备说拖动跑完了，但没确认抬起：不能报成功。
		return json.RawMessage(`{"from":[1,2],"to":[3,4],"duration_ms":400,"hold_ms":50,"released":false}`), nil
	}
	core := NewCore(backend)
	if shot := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`)); !shot.OK {
		t.Fatalf("screenshot failed: %#v", shot)
	}

	same := core.Call(context.Background(), Drag, json.RawMessage(`{"session_id":"s1","from":[5,5],"to":[5,5]}`))
	if same.OK || same.Code != "INVALID_ARGUMENT" {
		t.Fatalf("got %#v, want INVALID_ARGUMENT for a zero-length drag", same)
	}
	outOfBounds := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[1,2],"to":[99999,4]}`))
	if outOfBounds.OK || outOfBounds.Code != "INVALID_ARGUMENT" {
		t.Fatalf("got %#v, want INVALID_ARGUMENT for out-of-screenshot coordinates", outOfBounds)
	}
	notReleased := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[1,2],"to":[30,40]}`))
	if notReleased.OK || notReleased.Code != "DRAG_NOT_RELEASED" {
		t.Fatalf("got %#v, want DRAG_NOT_RELEASED", notReleased)
	}

	// 没有截图就不能拖：坐标基准必须先建立（过期 id 是 STALE_SCREENSHOT，另一条路径）。
	fresh := NewCore(backend)
	missing := fresh.Call(context.Background(), Drag, json.RawMessage(`{"session_id":"s2","from":[1,2],"to":[3,4]}`))
	if missing.OK || missing.Code != "SCREENSHOT_REQUIRED" {
		t.Fatalf("got %#v, want SCREENSHOT_REQUIRED", missing)
	}
}

func TestMoveMouseForwardsDuration(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var moveArguments map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		switch operation {
		case nativeScreenshotOperation:
			return captureEnvelope(), nil
		case nativeMoveOperation:
			_ = json.Unmarshal(arguments, &moveArguments)
			return json.RawMessage(`{"x":4,"y":5,"screen_x":10,"screen_y":8,"duration_ms":700,` +
				`"foreground_title":"桌面"}`), nil
		}
		t.Fatalf("unexpected native operation %q", operation)
		return nil, nil
	}
	core := NewCore(backend)
	if shot := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`)); !shot.OK {
		t.Fatalf("screenshot failed: %#v", shot)
	}
	response := core.Call(context.Background(), MoveMouse, json.RawMessage(
		`{"session_id":"s1","x":4,"y":5,"duration_ms":700}`))
	if !response.OK {
		t.Fatalf("move failed: %#v", response)
	}
	if duration, _ := moveArguments["duration_ms"].(float64); duration != 700 {
		t.Fatalf("duration_ms was not forwarded: %#v", moveArguments["duration_ms"])
	}
	data, _ := response.Data.(map[string]any)
	if data["input_source"] != "native" {
		t.Fatalf("input_source = %#v", data["input_source"])
	}
}

// dragForegroundCore 直接登记一张截图并让 nativeImpl 只处理 input.drag（不真的抓屏）。
func dragForegroundCore(t *testing.T, impl func(operation string, arguments json.RawMessage) (json.RawMessage, error)) (*Core, *nativeBackend) {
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

// TestDragGuardRejectedAtCatalog：非法 guard 在 catalog 校验即拒，不触达 native。
func TestDragGuardRejectedAtCatalog(t *testing.T) {
	longTitle := strings.Repeat("a", 201)
	cases := []struct{ name, field string }{
		{"blank title", `"expect_window_title":"   "`},
		{"overlong title", `"expect_window_title":"` + longTitle + `"`},
		{"title wrong type", `"expect_window_title":123`},
		{"change wrong type", `"expect_foreground_change":"yes"`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
				t.Fatal("catalog rejection must not reach native")
				return nil, nil
			}
			core := NewCore(backend)
			resp := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400],`+tc.field+`}`))
			if resp.OK || resp.Code != "INVALID_ARGUMENT" {
				t.Fatalf("got %#v, want INVALID_ARGUMENT", resp)
			}
			if backend.nativeCalls != 0 || backend.commands != 0 {
				t.Fatalf("must not reach backend: native=%d commands=%d", backend.nativeCalls, backend.commands)
			}
		})
	}
}

// TestDragGuardForwarding：title trim / change=true 精确下发，false/省略不新增参数。
func TestDragGuardForwarding(t *testing.T) {
	cases := []struct {
		name         string
		request      string
		wantTitle    string
		titleAbsent  bool
		changeAbsent bool
	}{
		{"title trimmed", `,"expect_window_title":" 记事本 "`, "记事本", false, true},
		{"change true", `,"expect_foreground_change":true`, "", true, false},
		{"omitted", ``, "", true, true},
		{"change false", `,"expect_foreground_change":false`, "", true, true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			var forwarded map[string]any
			core, _ := dragForegroundCore(t, func(operation string, arguments json.RawMessage) (json.RawMessage, error) {
				if operation != nativeDragOperation {
					t.Fatalf("unexpected operation %q", operation)
				}
				_ = json.Unmarshal(arguments, &forwarded)
				return json.RawMessage(dragVerifiedEnvelope), nil
			})
			if resp := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400]`+tc.request+`}`)); !resp.OK {
				t.Fatalf("drag failed: %#v", resp)
			}
			if tc.titleAbsent {
				if _, has := forwarded["expect_window_title"]; has {
					t.Fatalf("title must be absent: %#v", forwarded)
				}
			} else if forwarded["expect_window_title"] != tc.wantTitle {
				t.Fatalf("title = %#v, want %q", forwarded["expect_window_title"], tc.wantTitle)
			}
			if tc.changeAbsent {
				if _, has := forwarded["expect_foreground_change"]; has {
					t.Fatalf("change must be absent: %#v", forwarded)
				}
			} else if forwarded["expect_foreground_change"] != true {
				t.Fatalf("change = %#v, want true", forwarded["expect_foreground_change"])
			}
		})
	}
}

// TestDragGuardFailsClosed：foreground_verified 缺失/false、change 回执缺失都失败封闭，
// 区分 true / false / absent，不把旧客户端静默忽略当通过。
func TestDragGuardFailsClosed(t *testing.T) {
	cases := []struct {
		name      string
		request   string
		envelope  string
		wantTitle string
	}{
		{"verified absent", `,"expect_window_title":"记事本"`, dragOkEnvelope, "记事本"},
		{"verified false", `,"expect_window_title":"记事本"`, `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":false}`, "记事本"},
		{"change receipt absent", `,"expect_foreground_change":true`, `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true}`, ""},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(tc.envelope), nil
			})
			resp := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400]`+tc.request+`}`))
			if resp.OK || resp.Code != "FOREGROUND_UNVERIFIED" {
				t.Fatalf("got %#v, want FOREGROUND_UNVERIFIED", resp)
			}
			data, _ := resp.Data.(map[string]any)
			if data["verified"] != false || data["expect_window_title"] != tc.wantTitle {
				t.Fatalf("unverified must say so explicitly: %#v", data)
			}
		})
	}
}

// TestDragGuardChangeResult：change=true 回执 false→verified=false、true→verified=true，
// 并保留操作前非空标题（抓 Go 缺字段）与操作后标题。
func TestDragGuardChangeResult(t *testing.T) {
	cases := []struct {
		name     string
		changed  bool
		after    string
		envelope string
	}{
		{"unchanged", false, "记事本", `{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true,"foreground_changed":false,"foreground_title":"记事本","foreground_after":"记事本"}`},
		{"changed", true, "无标题 - 记事本", dragVerifiedEnvelope},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(tc.envelope), nil
			})
			resp := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_foreground_change":true}`))
			if !resp.OK {
				t.Fatalf("guarded change drag failed: %#v", resp)
			}
			data, _ := resp.Data.(map[string]any)
			if data["foreground_changed"] != tc.changed || data["verified"] != tc.changed {
				t.Fatalf("changed/verified = %v/%v, want %v", data["foreground_changed"], data["verified"], tc.changed)
			}
			if data["foreground_title"] != "记事本" {
				t.Fatalf("foreground_title（操作前）= %#v, want 记事本", data["foreground_title"])
			}
			if data["foreground_after"] != tc.after {
				t.Fatalf("foreground_after（操作后）= %#v, want %q", data["foreground_after"], tc.after)
			}
		})
	}
}

// TestDragGuardMismatchPreservesData：FOREGROUND_MISMATCH 的 code/hint/data 原样透传，无脚本回退。
func TestDragGuardMismatchPreservesData(t *testing.T) {
	core, backend := dragForegroundCore(t, func(operation string, _ json.RawMessage) (json.RawMessage, error) {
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
	resp := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
	if resp.OK || resp.Code != "FOREGROUND_MISMATCH" || resp.Hint == "" {
		t.Fatalf("got %#v, want FOREGROUND_MISMATCH with hint", resp)
	}
	data, _ := resp.Data.(map[string]any)
	if data["sent"] != false || data["foreground_title"] != "Windows PowerShell" {
		t.Fatalf("mismatch must preserve data (sent=false, foreground_title): %#v", data)
	}
	if backend.commands != 0 {
		t.Fatalf("drag must not fall back to scripts: %d scripts", backend.commands)
	}
}

// TestDragGuardTitleOnly：仅 title guard 成功时不强要 change 回执，也不回 change 字段。
func TestDragGuardTitleOnly(t *testing.T) {
	core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"from":[100,200],"to":[300,400],"screen_from":[163,326],"screen_to":[490,653],"duration_ms":800,"hold_ms":120,"released":true,"foreground_verified":true}`), nil
	})
	resp := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
	if !resp.OK {
		t.Fatalf("title-only guard drag failed: %#v", resp)
	}
	data, _ := resp.Data.(map[string]any)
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

func TestDragGuardReleaseNotBypassed(t *testing.T) {
	cases := []struct {
		name     string
		envelope string
	}{
		{"released false", `{"from":[100,200],"to":[300,400],"duration_ms":800,"hold_ms":120,"released":false,` +
			`"foreground_verified":true,"foreground_changed":true,"foreground_after":"X"}`},
		{"released missing", `{"from":[100,200],"to":[300,400],"duration_ms":800,"hold_ms":120,` +
			`"foreground_verified":true,"foreground_changed":true,"foreground_after":"X"}`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(tc.envelope), nil
			})
			resp := core.Call(context.Background(), Drag, json.RawMessage(
				`{"session_id":"s1","from":[100,200],"to":[300,400],"expect_window_title":"记事本"}`))
			if resp.OK || resp.Code != "DRAG_NOT_RELEASED" {
				t.Fatalf("got %#v, want DRAG_NOT_RELEASED (guard must not bypass release)", resp)
			}
		})
	}
}

func TestDragStaleScreenshotRejected(t *testing.T) {
	core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		t.Fatal("stale screenshot must be rejected before any native call")
		return nil, nil
	})
	resp := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400],"screenshot_id":"deadbeefcafe"}`))
	if resp.OK || resp.Code != "STALE_SCREENSHOT" {
		t.Fatalf("got %#v, want STALE_SCREENSHOT (过期 id 与无截图 SCREENSHOT_REQUIRED 不同)", resp)
	}
}

func TestDragNoGuardKeepsLegacyResponse(t *testing.T) {
	core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(dragOkEnvelope), nil
	})
	resp := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400]}`))
	if !resp.OK {
		t.Fatalf("drag failed: %#v", resp)
	}
	data, _ := resp.Data.(map[string]any)
	for _, field := range []string{"foreground_title", "foreground_verified", "verified", "foreground_after", "foreground_changed", "expect_window_title"} {
		if _, has := data[field]; has {
			t.Fatalf("un-guarded response must not contain %s: %#v", field, data)
		}
	}
	if data["released"] != true {
		t.Fatalf("released missing/wrong: %#v", data)
	}
}

func TestDragRejectsMalformedResult(t *testing.T) {
	core, _ := dragForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`not-json`), nil
	})
	resp := core.Call(context.Background(), Drag, json.RawMessage(
		`{"session_id":"s1","from":[100,200],"to":[300,400]}`))
	if resp.OK || resp.Code != "NATIVE_RESULT_INVALID" {
		t.Fatalf("got %#v, want NATIVE_RESULT_INVALID", resp)
	}
}

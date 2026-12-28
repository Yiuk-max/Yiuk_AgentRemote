package agenttools

import (
	"context"
	"encoding/json"
	"testing"
)

func clickForegroundCore(t *testing.T, impl func(operation string, arguments json.RawMessage) (json.RawMessage, error)) (*Core, *nativeBackend) {
	t.Helper()
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		return impl(operation, arguments)
	}
	core := NewCore(backend)
	// 直接登记一张截图：这些用例只关心前台断言，不需要真的抓屏。
	core.desktop.remember("s1", screenshotRef{ID: "0123456789ab", Geometry: screenGeometry{
		ScreenWidth: 1000, ScreenHeight: 800, Width: 1000, Height: 800,
	}})
	return core, backend
}

func TestClickForwardsExpectationAndPropagatesMismatch(t *testing.T) {
	var forwarded map[string]any
	core, backend := clickForegroundCore(t, func(operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeClickOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		_ = json.Unmarshal(arguments, &forwarded)
		return nil, &Error{
			Code:    "FOREGROUND_MISMATCH",
			Message: "前台窗口不匹配，没有发送任何输入事件",
			Data:    map[string]any{"foreground_title": "Windows PowerShell", "sent": false},
		}
	})

	response := core.Call(context.Background(), Click, json.RawMessage(
		`{"session_id":"s1","x":10,"y":10,"expect_window_title":" 记事本 "}`))
	if response.OK || response.Code != "FOREGROUND_MISMATCH" {
		t.Fatalf("got %#v, want FOREGROUND_MISMATCH", response)
	}
	if forwarded["expect_window_title"] != "记事本" {
		t.Fatalf("expect_window_title was not forwarded (trimmed): %#v", forwarded)
	}
	if _, sent := forwarded["expect_foreground_change"]; sent {
		t.Fatalf("expect_foreground_change must not be invented when omitted: %#v", forwarded)
	}
	if backend.commands != 0 {
		t.Fatalf("mismatch triggered %d scripts, want 0", backend.commands)
	}
}

func TestClickExpectationWithoutDeviceConfirmationFailsClosed(t *testing.T) {
	core, backend := clickForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"x":10,"y":10,"screen_x":10,"screen_y":10,"foreground_title":"记事本"}`), nil
	})

	response := core.Call(context.Background(), Click, json.RawMessage(
		`{"session_id":"s1","x":10,"y":10,"expect_window_title":"记事本"}`))
	if response.OK || response.Code != "FOREGROUND_UNVERIFIED" {
		t.Fatalf("got %#v, want FOREGROUND_UNVERIFIED (silently ignoring the guard is not acceptable)", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["verified"] != false || data["expect_window_title"] != "记事本" {
		t.Fatalf("unverified error must say so explicitly: %#v", data)
	}
	if backend.commands != 0 {
		t.Fatalf("must not retry the click through a script: %d scripts", backend.commands)
	}
}

func TestClickExpectForegroundChangeReportsUnchanged(t *testing.T) {
	core, _ := clickForegroundCore(t, func(string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"x":10,"y":10,"screen_x":10,"screen_y":10,"foreground_title":"记事本",` +
			`"foreground_verified":true,"foreground_changed":false,"foreground_after":"记事本"}`), nil
	})

	response := core.Call(context.Background(), Click, json.RawMessage(
		`{"session_id":"s1","x":10,"y":10,"expect_foreground_change":true}`))
	if !response.OK {
		t.Fatalf("an unchanged foreground is still ok: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["foreground_changed"] != false || data["verified"] != false {
		t.Fatalf("unchanged foreground must report changed=false / verified=false: %#v", data)
	}
	if data["foreground_title"] != "记事本" || data["foreground_after"] != "记事本" {
		t.Fatalf("both titles must be reported: %#v", data)
	}
}

func TestClickTargetForwardsExpectationAndFailsWhenUnverified(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeClickTargetOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		_ = json.Unmarshal(arguments, &forwarded)
		return clickTargetEnvelope(), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), ClickTarget, json.RawMessage(
		`{"session_id":"s1","text":"收藏","expect_window_title":"记事本","expect_foreground_change":true}`))
	if response.OK || response.Code != "FOREGROUND_UNVERIFIED" {
		t.Fatalf("got %#v, want FOREGROUND_UNVERIFIED", response)
	}
	if forwarded["expect_window_title"] != "记事本" || forwarded["expect_foreground_change"] != true {
		t.Fatalf("expectation was not forwarded: %#v", forwarded)
	}
}

func TestClickTargetReportsVerifiedForegroundChange(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, _ string, _ json.RawMessage) (json.RawMessage, error) {
		var envelope map[string]any
		_ = json.Unmarshal(clickTargetEnvelope(), &envelope)
		envelope["foreground_verified"] = true
		envelope["foreground_after"] = "无标题 - 记事本"
		envelope["foreground_changed"] = true
		return json.Marshal(envelope)
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), ClickTarget, json.RawMessage(
		`{"session_id":"s1","text":"收藏","expect_foreground_change":true}`))
	if !response.OK {
		t.Fatalf("click_target failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["foreground_changed"] != true || data["verified"] != true {
		t.Fatalf("changed foreground must be reported as verified: %#v", data)
	}
	if data["foreground_after"] != "无标题 - 记事本" {
		t.Fatalf("foreground_after = %#v", data["foreground_after"])
	}
}

func TestClickTargetWithoutExpectationAcceptsPlainEnvelope(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return clickTargetEnvelope(), nil
	}
	core := NewCore(backend)
	response := core.Call(context.Background(), ClickTarget, json.RawMessage(`{"session_id":"s1","text":"收藏"}`))
	if !response.OK {
		t.Fatalf("click_target failed: %#v", response)
	}
}

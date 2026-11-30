package agenttools

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"strings"
	"testing"
)

// 前台窗口断言（todo 27 / 38）：
//
//   * press_keys / type_text 走脚本，校验必须排在**第一个按键之前**，否则出现
//     2026-11-30 那次事故（win+r 没生效，文字被打进了无关的终端窗口）；
//   * click / click_target 走原生通道时，校验由客户端的 SendInput 之前完成，
//     MCP 只认设备回报的 foreground_verified，没回报就失败（旧客户端会静默忽略参数）。

// foregroundScriptBackend 记录提交的脚本，并按 stdout 回放脚本结果。
func foregroundScriptBackend(scripts *[]string, stdout string) Backend {
	return backendFunc(func(_ context.Context, req Request) (any, error) {
		if req.Name == ExecuteCommand {
			var input struct {
				Command string `json:"command"`
			}
			_ = json.Unmarshal(req.Input, &input)
			*scripts = append(*scripts, input.Command)
			return map[string]any{"request_id": "r1"}, nil
		}
		return map[string]any{"status": "succeeded", "chunks": []map[string]any{
			{"stream": "stdout", "data": stdout + "\r\n"},
		}}, nil
	})
}

// guardBefore 断言 script 里的前台校验出现在第一个投递点之前，且不匹配时直接结束脚本。
func guardBefore(t *testing.T, script, deliveryPoint string) {
	t.Helper()
	guard := strings.Index(script, "OrdinalIgnoreCase")
	// 投递点只算**调用**：类定义（public static void TypeText(...)）在 prelude 里。
	delivery := strings.LastIndex(script, deliveryPoint)
	if guard < 0 || delivery < 0 {
		t.Fatalf("script is missing the foreground guard (%d) or the delivery point %q (%d)", guard,
			deliveryPoint, delivery)
	}
	if guard > delivery {
		t.Fatalf("foreground guard at %d runs after %q at %d; keys would already have been sent",
			guard, deliveryPoint, delivery)
	}
	if !strings.Contains(script[guard:delivery], "exit 0") {
		t.Fatalf("guard does not stop the script before %q:\n%s", deliveryPoint, script[guard:delivery])
	}
}

func TestPressKeysRejectsMismatchedForegroundWithoutSendingKeys(t *testing.T) {
	var scripts []string
	core := NewCore(foregroundScriptBackend(&scripts,
		`{"sent":false,"mismatch":true,"foreground":"Windows PowerShell"}`))

	response := core.Call(context.Background(), PressKeys, json.RawMessage(
		`{"session_id":"s1","keys":"win+r","expect_window_title":"记事本"}`))
	if response.OK || response.Code != "FOREGROUND_MISMATCH" {
		t.Fatalf("got %#v, want FOREGROUND_MISMATCH", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["foreground_title"] != "Windows PowerShell" || data["expect_window_title"] != "记事本" {
		t.Fatalf("mismatch must report both titles: %#v", data)
	}
	if data["sent"] != false {
		t.Fatalf("nothing was sent, but the error claims otherwise: %#v", data)
	}
	if len(scripts) != 1 {
		t.Fatalf("expected exactly one script, got %d", len(scripts))
	}
	guardBefore(t, scripts[0], "[YiukDesktop]::PressCombo(")
	// 期望标题不能以明文进脚本：PowerShell 5.1 读非 ASCII 脚本要看编码，标题还可能带引号。
	if strings.Contains(scripts[0], "记事本") {
		t.Fatalf("expected title must be base64-encoded, not inlined:\n%s", scripts[0])
	}
	if !strings.Contains(scripts[0], base64.StdEncoding.EncodeToString([]byte("记事本"))) {
		t.Fatalf("script does not carry the expected title")
	}
}

func TestPressKeysWithoutExpectationKeepsOldBehaviour(t *testing.T) {
	var scripts []string
	core := NewCore(foregroundScriptBackend(&scripts, `{"sent":true,"foreground":"记事本"}`))

	response := core.Call(context.Background(), PressKeys, json.RawMessage(`{"session_id":"s1","keys":"ctrl+a"}`))
	if !response.OK {
		t.Fatalf("press_keys failed: %#v", response)
	}
	if !strings.Contains(scripts[0], "FromBase64String('')") {
		t.Fatalf("empty expectation must reach the script as an empty string:\n%s", scripts[0])
	}
	data, _ := response.Data.(map[string]any)
	if data["foreground_title"] != "记事本" {
		t.Fatalf("foreground_title = %#v", data["foreground_title"])
	}
	if _, has := data["foreground_verified"]; has {
		t.Fatalf("no expectation was given, nothing to verify: %#v", data)
	}
}

func TestTypeTextRejectsMismatchedForegroundBeforeTyping(t *testing.T) {
	var scripts []string
	core := NewCore(foregroundScriptBackend(&scripts,
		`{"characters":0,"typed":false,"mismatch":true,"foreground":"Windows PowerShell"}`))

	response := core.Call(context.Background(), TypeText, json.RawMessage(
		`{"session_id":"s1","text":"https://www.bilibili.com","expect_window_title":"Chrome"}`))
	if response.OK || response.Code != "FOREGROUND_MISMATCH" {
		t.Fatalf("got %#v, want FOREGROUND_MISMATCH", response)
	}
	guardBefore(t, scripts[0], "[YiukDesktop]::TypeText(")
	// paste 分支也不能先动剪贴板：校验必须排在整个投递流程之前。
	if strings.Contains(scripts[0][:strings.Index(scripts[0], "OrdinalIgnoreCase")], "Set-Clipboard") {
		t.Fatalf("clipboard was touched before the foreground guard:\n%s", scripts[0])
	}
}

func TestTypeTextVerifiedReportsExpectation(t *testing.T) {
	var scripts []string
	core := NewCore(foregroundScriptBackend(&scripts, `{"characters":3,"foreground":"记事本"}`))
	response := core.Call(context.Background(), TypeText, json.RawMessage(
		`{"session_id":"s1","text":"abc","expect_window_title":"记事"}`))
	if !response.OK {
		t.Fatalf("type_text failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["foreground_verified"] != true || data["expect_window_title"] != "记事" {
		t.Fatalf("a matched expectation must be reported as verified: %#v", data)
	}
}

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
	// 设备已经拦下了：不能再跑脚本补一次点击。
	if backend.commands != 0 {
		t.Fatalf("mismatch triggered %d scripts, want 0", backend.commands)
	}
}

func TestClickExpectationOnOldClientFailsClosed(t *testing.T) {
	// 旧客户端不认识 expect_*：回一个没有 foreground_verified 的成功结果。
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
		t.Fatalf("must not retry the click through the script path: %d scripts", backend.commands)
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

func TestClickScriptPathEnforcesExpectation(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var scripts []string
	backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise " + operation}
	}
	backend.commands = 0
	core := NewCore(&scriptFallbackBackend{nativeBackend: backend, scripts: &scripts})
	core.desktop.remember("s1", screenshotRef{ID: "0123456789ab", Geometry: screenGeometry{
		ScreenWidth: 1000, ScreenHeight: 800, Width: 1000, Height: 800,
	}})

	response := core.Call(context.Background(), Click, json.RawMessage(
		`{"session_id":"s1","x":10,"y":10,"expect_window_title":"记事本"}`))
	if response.OK || response.Code != "FOREGROUND_MISMATCH" {
		t.Fatalf("got %#v, want FOREGROUND_MISMATCH", response)
	}
	if len(scripts) != 1 {
		t.Fatalf("expected exactly one script, got %d", len(scripts))
	}
	guardBefore(t, scripts[0], "[YiukDesktop]::SetCursorPos(")
}

// scriptFallbackBackend 让原生通道总是不可用，并把脚本回放成"前台不匹配"。
type scriptFallbackBackend struct {
	*nativeBackend
	scripts *[]string
}

func (b *scriptFallbackBackend) Invoke(ctx context.Context, req Request) (any, error) {
	if req.Name == ExecuteCommand {
		var input struct {
			Command string `json:"command"`
		}
		_ = json.Unmarshal(req.Input, &input)
		*b.scripts = append(*b.scripts, input.Command)
		return map[string]any{"request_id": "r1"}, nil
	}
	return map[string]any{"status": "succeeded", "chunks": []map[string]any{
		{"stream": "stdout", "data": `{"x":10,"y":10,"clicked":false,"mismatch":true,` +
			`"foreground":"Windows PowerShell","foreground_after":"Windows PowerShell"}` + "\r\n"},
	}}, nil
}

func TestClickTargetForwardsExpectationAndFailsOnOldClient(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeClickTargetOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		_ = json.Unmarshal(arguments, &forwarded)
		// 旧客户端的成功信封：没有 foreground_verified。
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
	// 不带 expect_* 时，旧客户端的信封（没有 foreground_verified）必须照旧可用。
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

package agenttools

import (
	"context"
	"encoding/json"
	"testing"
)

// list_windows / window_at：设备端窗口枚举与坐标查窗口的 MCP 侧行为。
// 复用 desktop_screenshot_native_test.go 的 nativeBackend 假后端，不另造设施。

func listWindowsEnvelope() json.RawMessage {
	return json.RawMessage(`{"windows":[{"handle":"123456","title":"记事本","class":"Notepad",` +
		`"pid":1234,"process_name":"notepad.exe","rect":[0,0,800,600],"minimized":false,` +
		`"visible":true,"foreground":true,"framework":"unknown","uia_coordinate_space":"unknown",` +
		`"compatibility":"pixel","pixel_fallback":true}],"truncated":false,"coordinate_space":"screen"}`)
}

func windowAtEnvelope() json.RawMessage {
	return json.RawMessage(`{"handle":"123456","title":"记事本","class":"Notepad","pid":1234,` +
		`"process_name":"notepad.exe","rect":[0,0,800,600],"minimized":false,"visible":true,` +
		`"foreground":true,"framework":"unknown","uia_coordinate_space":"unknown",` +
		`"compatibility":"pixel","pixel_fallback":true,"x":100,"y":200,"screen_x":163,"screen_y":326,"coordinate_space":"screen"}`)
}

func TestListWindowsForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeListWindowsOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("list_windows arguments are not JSON: %v", err)
		}
		return listWindowsEnvelope(), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), ListWindows, json.RawMessage(
		`{"session_id":"s1","include_hidden":true,"limit":3}`))
	if !response.OK {
		t.Fatalf("list_windows failed: %#v", response)
	}
	if backend.commands != 0 {
		t.Fatalf("list_windows ran %d scripts, want 0", backend.commands)
	}
	if forwarded["include_hidden"] != true || forwarded["limit"] != float64(3) {
		t.Fatalf("include_hidden/limit were not forwarded: %#v", forwarded)
	}
	data, _ := response.Data.(map[string]any)
	if data["coordinate_space"] != "screen" || data["truncated"] != false {
		t.Fatalf("coordinate_space/truncated wrong: %#v", data)
	}
	windows, ok := data["windows"].([]windowEntry)
	if !ok || len(windows) != 1 {
		t.Fatalf("unexpected windows %#v", data["windows"])
	}
	if windows[0].Handle != "123456" || windows[0].Title != "记事本" || windows[0].ProcessName != "notepad.exe" {
		t.Fatalf("window fields were not mapped: %#v", windows[0])
	}
	if len(windows[0].Rect) != 4 || windows[0].Foreground != true {
		t.Fatalf("rect/foreground were not mapped: %#v", windows[0])
	}
	if count, _ := data["count"].(int); count != 1 {
		t.Fatalf("count = %#v, want 1", data["count"])
	}

	// 省略 limit 时补默认 200，而不是把 0 当成"只要 0 个"。
	forwarded = nil
	response = core.Call(context.Background(), ListWindows, json.RawMessage(`{"session_id":"s1"}`))
	if !response.OK {
		t.Fatalf("list_windows without limit failed: %#v", response)
	}
	if forwarded["limit"] != float64(200) {
		t.Fatalf("default limit = %#v, want 200", forwarded["limit"])
	}
	if _, sent := forwarded["include_hidden"]; sent && forwarded["include_hidden"] != false {
		t.Fatalf("include_hidden default must be false: %#v", forwarded)
	}
}

func TestListWindowsRejectsMalformedRect(t *testing.T) {
	cases := map[string]string{
		"rect missing": `{"windows":[{"handle":"1","rect":[]}],"truncated":false}`,
		"rect wrong length": `{"windows":[{"handle":"1","title":"x","class":"y","pid":1,` +
			`"process_name":"p","rect":[0,0,800],"minimized":false,"visible":true,"foreground":false}],"truncated":false}`,
	}
	for name, payload := range cases {
		t.Run(name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(payload), nil
			}
			response := NewCore(backend).Call(context.Background(), ListWindows,
				json.RawMessage(`{"session_id":"s1"}`))
			if response.OK || response.Code != "NATIVE_RESULT_INVALID" {
				t.Fatalf("got %#v, want NATIVE_RESULT_INVALID", response)
			}
		})
	}
}

func TestWindowsToolsRequireClientSupport(t *testing.T) {
	cases := []struct {
		name  string
		tool  string
		input string
	}{
		{"list_windows", ListWindows, `{"session_id":"s1"}`},
		{"window_at", WindowAt, `{"session_id":"s1","x":10,"y":20}`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
				return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise " + operation}
			}
			core := NewCore(backend)
			commandsBefore := backend.commands
			response := core.Call(context.Background(), tc.tool, json.RawMessage(tc.input))
			if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
				t.Fatalf("got %#v, want UNSUPPORTED_CLIENT", response)
			}
			if response.Hint == "" {
				t.Fatal("UNSUPPORTED_CLIENT must tell the operator to upgrade the client")
			}
			if backend.commands != commandsBefore {
				t.Fatal("window tools must not fall back to scripts")
			}
		})
	}
}

func TestWindowAtForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeWindowAtOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("window_at arguments are not JSON: %v", err)
		}
		return windowAtEnvelope(), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), WindowAt, json.RawMessage(
		`{"session_id":"s1","x":100,"y":200,"screenshot_id":"0123456789ab"}`))
	if !response.OK {
		t.Fatalf("window_at failed: %#v", response)
	}
	if backend.commands != 0 {
		t.Fatalf("window_at ran %d scripts, want 0", backend.commands)
	}
	if forwarded["x"] != float64(100) || forwarded["y"] != float64(200) || forwarded["screenshot_id"] != "0123456789ab" {
		t.Fatalf("x/y/screenshot_id were not forwarded: %#v", forwarded)
	}
	data, _ := response.Data.(map[string]any)
	if data["screen_x"] != 163 || data["screen_y"] != 326 {
		t.Fatalf("screen coordinates wrong: %#v", data)
	}
	if data["handle"] != "123456" || data["title"] != "记事本" || data["process_name"] != "notepad.exe" {
		t.Fatalf("window fields were not mapped: %#v", data)
	}
	rect, _ := data["rect"].([]int)
	if len(rect) != 4 || rect[2] != 800 || rect[3] != 600 {
		t.Fatalf("rect was not mapped: %#v", data["rect"])
	}
	if data["coordinate_space"] != "screen" || data["screenshot_id"] != "0123456789ab" {
		t.Fatalf("coordinate_space/screenshot_id wrong: %#v", data)
	}
}

func TestWindowAtRejectsMalformedResult(t *testing.T) {
	cases := map[string]string{
		"handle empty": `{"handle":"","title":"x","class":"y","pid":1,"process_name":"p",` +
			`"rect":[0,0,800,600],"minimized":false,"visible":true,"foreground":false,"screen_x":1,"screen_y":2}`,
		"rect wrong length": `{"handle":"1","title":"x","class":"y","pid":1,"process_name":"p",` +
			`"rect":[0,0],"minimized":false,"visible":true,"foreground":false,"screen_x":1,"screen_y":2}`,
	}
	for name, payload := range cases {
		t.Run(name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(payload), nil
			}
			response := NewCore(backend).Call(context.Background(), WindowAt,
				json.RawMessage(`{"session_id":"s1","x":10,"y":20}`))
			if response.OK || response.Code != "NATIVE_RESULT_INVALID" {
				t.Fatalf("got %#v, want NATIVE_RESULT_INVALID", response)
			}
		})
	}
}

package agenttools

import (
	"context"
	"encoding/json"
	"errors"
	"strings"
	"testing"
)

type backendFunc func(context.Context, Request) (any, error)

func (f backendFunc) Invoke(ctx context.Context, req Request) (any, error) { return f(ctx, req) }

func TestToolCatalog(t *testing.T) {
	core := NewCore(nil)
	tools := core.Tools()
	if len(tools) != 46 {
		t.Fatalf("got %d tools, want 46", len(tools))
	}

	seen := map[string]bool{}
	for _, tool := range tools {
		if tool.Name == "" || seen[tool.Name] {
			t.Fatalf("empty or duplicate tool name %q", tool.Name)
		}

		seen[tool.Name] = true
		var schema map[string]any
		if err := json.Unmarshal(tool.InputSchema, &schema); err != nil {
			t.Fatalf("%s schema is invalid JSON: %v", tool.Name, err)
		}
		if schema["type"] != "object" || schema["additionalProperties"] != false {
			t.Fatalf("%s schema must be a strict object", tool.Name)
		}
		var outputSchema map[string]any
		if err := json.Unmarshal(tool.OutputSchema, &outputSchema); err != nil {
			t.Fatalf("%s output schema is invalid JSON: %v", tool.Name, err)
		}
		if outputSchema["type"] != "object" {
			t.Fatalf("%s output schema must be an object", tool.Name)
		}
	}
	if !seen[DownloadFile] {
		t.Fatal("download_file tool is missing")
	}
	for _, spec := range tools {
		if spec.Name == ListDevices && !spec.Annotations.ReadOnly {
			t.Fatal("list_devices should be read-only")
		}
		if spec.Name == ExecuteCommand && spec.Annotations.Destructive == nil {
			t.Fatal("execute_command should declare a destructive hint")
		}
	}
}

func TestToolProfiles(t *testing.T) {
	core := NewCore(nil)
	full, err := core.ToolsForProfile(ToolProfileFull)
	if err != nil || len(full) != 46 {
		t.Fatalf("full profile: tools=%d err=%v", len(full), err)
	}
	for _, profile := range []string{ToolProfileComputerUse, ToolProfileMinimal} {
		tools, err := core.ToolsForProfile(profile)
		if err != nil {
			t.Fatalf("%s profile: %v", profile, err)
		}
		if len(tools) != 33 {
			t.Fatalf("%s profile: got %d tools, want 33", profile, len(tools))
		}
		seen := map[string]bool{}
		for _, spec := range tools {
			seen[spec.Name] = true
		}
		for _, name := range []string{Screenshot, InspectWindow, ActOnElement, ClickTarget, SaveTemplate,
			WaitFor, WaitForChange, FindImage, ReadColor, ReadProgress, BrowserAct, AskUser} {
			if !seen[name] {
				t.Fatalf("%s profile missing %s", profile, name)
			}
		}
		for _, name := range []string{TakeScreenshot, MoveMouse, BrowserTargets} {
			if seen[name] {
				t.Fatalf("%s profile unexpectedly exposes %s", profile, name)
			}
		}
	}
	if _, err := core.ToolsForProfile("unknown"); err == nil {
		t.Fatal("unknown profile must fail")
	}
}

func TestCallRejectsInvalidInputBeforeBackend(t *testing.T) {
	called := false
	core := NewCore(backendFunc(func(context.Context, Request) (any, error) {
		called = true
		return nil, nil
	}))
	cases := []struct {
		name  string
		input string
	}{
		{GetDeviceStatus, `{}`},
		{ExecuteCommand, `{"session_id":"s","command":"   "}`},
		{RequestConnection, `{"device_id":"d","purpose":"help","permissions":["admin"]}`},
		{RequestConnection, `{"device_id":"d","purpose":"help","permissions":["read_file","read_file"],"temporary_password":"0123456789abcdef0123456789abcdef"}`},
		{CloseSession, `{"session_id":"s","extra":true}`},
		{ExecuteCommand, `{"session_id":"s","command":"whoami","timeout_seconds":0}`},
		{DownloadFile, `{"session_id":"s"}`},
		{TakeScreenshot, `{"session_id":"s","format":"bmp"}`},
		{TakeScreenshot, `{"session_id":"s","max_width":10}`},
		{TakeScreenshot, `{"session_id":"s","scale":5.0}`},
		{TakeScreenshot, `{"session_id":"s","scale":0.05}`},
		{TakeScreenshot, `{"session_id":"s","region":[0,0,10]}`},
		{TakeScreenshot, `{"session_id":"s","region":[0,0,10,-1]}`},
		{SaveTemplate, `{"session_id":"s","region":[0,0,10,10],"auto_tighten":"yes"}`},
		{Click, `{"session_id":"s","x":1}`},
		{Click, `{"session_id":"s","x":-1,"y":1}`},
		{Click, `{"session_id":"s","x":1,"y":1,"button":"back"}`},
		{TypeText, `{"session_id":"s"}`},
		{TypeText, `{"session_id":"s","text":"hi","method":"sendkeys"}`},
		{TypeText, `{"session_id":"s","text":"` + strings.Repeat("字", 4001) + `"}`},
	}
	for _, tc := range cases {
		t.Run(tc.name+tc.input, func(t *testing.T) {
			response := core.Call(context.Background(), tc.name, json.RawMessage(tc.input))
			if response.OK || response.Code != "INVALID_ARGUMENT" {
				t.Fatalf("got %#v, want INVALID_ARGUMENT", response)
			}
		})
	}
	if called {
		t.Fatal("backend called for invalid input")
	}
}

func TestRequestConnectionNeedsNoPermissions(t *testing.T) {
	core := NewCore(backendFunc(func(_ context.Context, req Request) (any, error) {
		if req.Name != RequestConnection {
			t.Fatalf("unexpected tool %q", req.Name)
		}
		return map[string]any{"session_id": "s1", "status": "approved"}, nil
	}))
	response := core.Call(context.Background(), RequestConnection, json.RawMessage(
		`{"device_id":"device-1","purpose":"read logs","temporary_password":"0123456789abcdef0123456789abcdef"}`))
	if !response.OK || response.Code != "OK" {
		t.Fatalf("got %#v, want a request without permissions to be accepted", response)
	}
	// 批准即全权，permissions 已从工具契约中移除；旧调用方带上它必须被明确拒绝，
	// 而不是静默忽略，否则调用方会以为细粒度授权仍然生效。
	stale := core.Call(context.Background(), RequestConnection, json.RawMessage(
		`{"device_id":"device-1","purpose":"read logs","permissions":["read_file"]}`))
	if stale.OK || stale.Code != "INVALID_ARGUMENT" {
		t.Fatalf("got %#v, want permissions to be rejected as an unknown field", stale)
	}
}

func TestCallStructuredResponses(t *testing.T) {
	core := NewCore(backendFunc(func(_ context.Context, req Request) (any, error) {
		if req.Name != GetDeviceStatus {
			t.Fatalf("backend received unexpected tool %q", req.Name)
		}
		return map[string]any{"device_id": "device-1", "online": true}, nil
	}))
	response := core.Call(context.Background(), GetDeviceStatus, json.RawMessage(`{"device_id":"device-1"}`))
	if !response.OK || response.Code != "OK" {
		t.Fatalf("got %#v, want OK", response)
	}

	core = NewCore(backendFunc(func(context.Context, Request) (any, error) {
		return nil, &Error{Code: "DEVICE_OFFLINE", Message: "device is offline"}
	}))
	response = core.Call(context.Background(), GetDeviceStatus, json.RawMessage(`{"device_id":"device-1"}`))
	if response.OK || response.Code != "DEVICE_OFFLINE" {
		t.Fatalf("got %#v, want DEVICE_OFFLINE", response)
	}

	core = NewCore(backendFunc(func(context.Context, Request) (any, error) {
		return nil, errors.New("secret internal details")
	}))
	response = core.Call(context.Background(), GetDeviceStatus, json.RawMessage(`{"device_id":"device-1"}`))
	if response.Code != "INTERNAL" || response.Message != "tool request failed" {
		t.Fatalf("internal error leaked or mapped incorrectly: %#v", response)
	}
}

func TestMissingBackendIsExplicit(t *testing.T) {
	response := NewCore(nil).Call(context.Background(), ListDevices, json.RawMessage(`{}`))
	if response.OK || response.Code != "NOT_CONFIGURED" {
		t.Fatalf("got %#v, want NOT_CONFIGURED", response)
	}
}

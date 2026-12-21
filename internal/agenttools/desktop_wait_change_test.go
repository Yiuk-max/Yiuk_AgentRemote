package agenttools

import (
	"context"
	"encoding/json"
	"testing"
)

func TestWaitForChangeForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeWaitForChangeOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("arguments are not JSON: %v", err)
		}
		return json.RawMessage(`{"changed":true,"timed_out":false,"elapsed_ms":250,"frames":2,` +
			`"diff_ratio":0.04,"changed_ratio":0.02,"screenshot_id":"0123456789ab",` +
			`"region":[10,20,110,120],"timeout_seconds":10}`), nil
	}
	response := NewCore(backend).Call(context.Background(), WaitForChange,
		json.RawMessage(`{"session_id":"s","region":[10,20,110,120],"timeout_seconds":10}`))
	if !response.OK {
		t.Fatalf("wait_for_change failed: %#v", response)
	}
	if forwarded["timeout_seconds"] != float64(10) {
		t.Fatalf("timeout was not forwarded: %#v", forwarded)
	}
	data, _ := response.Data.(map[string]any)
	if data["session_id"] != "s" || data["changed"] != true || data["timed_out"] != false {
		t.Fatalf("wait_for_change result wrong: %#v", data)
	}
}

func TestWaitUntilStableForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
		if operation != nativeWaitUntilStableOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		return json.RawMessage(`{"stable":true,"timed_out":false,"elapsed_ms":750,"frames":4,` +
			`"stable_frames":3,"diff_ratio":0.0005,"changed_ratio":0.0002,` +
			`"screenshot_id":"0123456789ab","region":[0,0,640,480],"timeout_seconds":10}`), nil
	}
	response := NewCore(backend).Call(context.Background(), WaitUntilStable,
		json.RawMessage(`{"session_id":"s","region":[0,0,640,480]}`))
	if !response.OK {
		t.Fatalf("wait_until_stable failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["stable"] != true || data["stable_frames"] != float64(3) ||
		data["timed_out"] != false {
		t.Fatalf("wait_until_stable result wrong: %#v", data)
	}
}

func TestWaitPixelRequiresNativeChannel(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "old client"}
	}
	for _, tool := range []string{WaitForChange, WaitUntilStable} {
		response := NewCore(backend).Call(context.Background(), tool,
			json.RawMessage(`{"session_id":"s","region":[0,0,640,480]}`))
		if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
			t.Fatalf("%s got %#v, want UNSUPPORTED_CLIENT", tool, response)
		}
	}
	if backend.commands != 0 {
		t.Fatal("pixel wait must not fall back to scripts")
	}
}

func TestWaitPixelSchema(t *testing.T) {
	for _, tool := range []string{WaitForChange, WaitUntilStable} {
		for _, input := range []string{
			`{"session_id":"s","region":[0,0,640,480]}`,
			`{"session_id":"s","region":[0,0,640,480],"timeout_seconds":25}`,
		} {
			if err := validateInput(json.RawMessage(input), tool); err != nil {
				t.Fatalf("%s accepted input rejected: %v: %s", tool, err, input)
			}
		}
		for _, input := range []string{
			`{"session_id":"s"}`,
			`{"session_id":"s","region":[0,0,640]}`,
			`{"session_id":"s","region":[0,0,640,480],"timeout_seconds":26}`,
		} {
			if err := validateInput(json.RawMessage(input), tool); err == nil {
				t.Fatalf("%s rejected input accepted: %s", tool, input)
			}
		}
	}
}

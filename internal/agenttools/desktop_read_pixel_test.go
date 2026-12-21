package agenttools

import (
	"context"
	"encoding/json"
	"testing"
)

func TestReadColorForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeReadColorOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("arguments are not JSON: %v", err)
		}
		return json.RawMessage(`{"x":10,"y":20,"r":255,"g":128,"b":64,"a":255,` +
			`"hex":"#ff8040","screenshot_id":"0123456789ab","coordinate_space":"screenshot"}`), nil
	}
	response := NewCore(backend).Call(context.Background(), ReadColor,
		json.RawMessage(`{"session_id":"s","x":10,"y":20,"screenshot_id":"0123456789ab"}`))
	if !response.OK {
		t.Fatalf("read_color failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["session_id"] != "s" || data["r"] != float64(255) || data["hex"] != "#ff8040" {
		t.Fatalf("read_color result wrong: %#v", data)
	}
}

func TestReadProgressForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeReadProgressOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("arguments are not JSON: %v", err)
		}
		return json.RawMessage(`{"progress":75,"confidence":0.9,"orientation":"horizontal",` +
			`"filled_pixels":750,"total_pixels":1000,"screenshot_id":"0123456789ab",` +
			`"region":[0,0,100,20],"coordinate_space":"screenshot"}`), nil
	}
	response := NewCore(backend).Call(context.Background(), ReadProgress,
		json.RawMessage(`{"session_id":"s","region":[0,0,100,20],"orientation":"horizontal"}`))
	if !response.OK {
		t.Fatalf("read_progress failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["progress"] != float64(75) || data["orientation"] != "horizontal" {
		t.Fatalf("read_progress result wrong: %#v", data)
	}
}

func TestReadPixelSchema(t *testing.T) {
	for _, tc := range []struct {
		name, tool, input string
	}{
		{"color", ReadColor, `{"session_id":"s","x":10,"y":20}`},
		{"progress", ReadProgress, `{"session_id":"s","region":[0,0,100,20],"orientation":"horizontal"}`},
	} {
		if err := validateInput(json.RawMessage(tc.input), tc.tool); err != nil {
			t.Fatalf("%s accepted input rejected: %v", tc.name, err)
		}
	}
	for _, tc := range []struct {
		name, tool, input string
	}{
		{"color", ReadColor, `{"session_id":"s","x":-1,"y":20}`},
		{"progress", ReadProgress, `{"session_id":"s","region":[0,0,100]}`},
		{"progress orientation", ReadProgress, `{"session_id":"s","region":[0,0,100,20],"orientation":"diagonal"}`},
	} {
		if err := validateInput(json.RawMessage(tc.input), tc.tool); err == nil {
			t.Fatalf("%s rejected input accepted", tc.name)
		}
	}
}

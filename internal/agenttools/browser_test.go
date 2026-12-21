package agenttools

import (
	"context"
	"encoding/json"
	"testing"
)

func TestBrowserToolsForwardNativeOperations(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var calls []string
	backend.nativeImpl = func(sessionID, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		calls = append(calls, operation)
		switch operation {
		case nativeBrowserOpenOperation:
			return json.RawMessage(`{"browser_id":"browser-1","endpoint":"http://127.0.0.1:9222","target":{"target_id":"page-1","web_socket_url":"ws://127.0.0.1:9222/devtools/page/page-1"}}`), nil
		case nativeBrowserTargetsOperation:
			return json.RawMessage(`{"endpoint":"http://127.0.0.1:9222","targets":[{"target_id":"page-1","web_socket_url":"ws://127.0.0.1:9222/devtools/page/page-1"}],"count":1}`), nil
		case nativeBrowserSnapshotOperation:
			return json.RawMessage(`{"snapshot_id":"` + testSnapshotID + `","target_id":"page-1","elements":[{"element":"#1","role":"button","name":"Save","backend_node_id":"7","parent":"#0","children":[],"path":["#0","#1"]}],"tree":[{"element":"#0","children":[{"element":"#1","children":[]}]}],"count":1,"coordinate_space":"browser"}`), nil
		case nativeBrowserActOperation:
			return json.RawMessage(`{"snapshot_id":"` + testSnapshotID + `","element":"#1","action":"click","delivered":true,"verified":false}`), nil
		default:
			t.Fatalf("unexpected operation %q", operation)
			return nil, nil
		}
	}
	core := NewCore(backend)

	cases := []struct {
		name, tool, input, operation string
	}{
		{"open", BrowserOpen, `{"session_id":"s","endpoint":"http://127.0.0.1:9222"}`, nativeBrowserOpenOperation},
		{"targets", BrowserTargets, `{"session_id":"s","type":"page"}`, nativeBrowserTargetsOperation},
		{"snapshot", BrowserSnapshot, `{"session_id":"s","role":"button","match":"exact"}`, nativeBrowserSnapshotOperation},
		{"act", BrowserAct, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"click"}`, nativeBrowserActOperation},
	}
	for _, tc := range cases {
		response := core.Call(context.Background(), tc.tool, json.RawMessage(tc.input))
		if !response.OK {
			t.Fatalf("%s failed: %#v", tc.name, response)
		}
		if tc.name == "open" && response.Data.(map[string]any)["session_id"] != "s" {
			t.Fatalf("%s did not add session_id", tc.name)
		}
	}
	if len(calls) != len(cases) {
		t.Fatalf("native calls = %v", calls)
	}
	for i, tc := range cases {
		if calls[i] != tc.operation {
			t.Fatalf("call %d operation = %q, want %q", i, calls[i], tc.operation)
		}
	}
}

func TestBrowserActSchema(t *testing.T) {
	accepted := []string{
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"click"}`,
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"set_value","value":""}`,
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"press","key":"Enter"}`,
		`{"session_id":"s","action":"navigate","url":"https://example.com"}`,
	}
	for _, input := range accepted {
		if err := validateInput(json.RawMessage(input), BrowserAct); err != nil {
			t.Fatalf("accepted input rejected: %v: %s", err, input)
		}
	}
	rejected := []string{
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"set_value"}`,
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"press"}`,
		`{"session_id":"s","action":"navigate"}`,
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"click","value":"x"}`,
		`{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"click","modifiers":1}`,
	}
	for _, input := range rejected {
		if err := validateInput(json.RawMessage(input), BrowserAct); err == nil {
			t.Fatalf("rejected input accepted: %s", input)
		}
	}
}

func TestBrowserSnapshotMatchRequiresSelector(t *testing.T) {
	if err := validateInput(json.RawMessage(
		`{"session_id":"s","match":"exact"}`), BrowserSnapshot); err == nil {
		t.Fatal("match without a selector must be rejected")
	}
	if err := validateInput(json.RawMessage(
		`{"session_id":"s","role":"button","match":"exact"}`), BrowserSnapshot); err != nil {
		t.Fatalf("role selector with exact match rejected: %v", err)
	}
}

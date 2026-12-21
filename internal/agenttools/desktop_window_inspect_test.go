package agenttools

import (
	"context"
	"encoding/json"
	"strconv"
	"strings"
	"testing"
)

// inspect_window / act_on_element：窗口元素树快照与元素级动作的 MCP 侧行为。
// 复用 desktop_screenshot_native_test.go 的 nativeBackend 假后端，不另造设施。

const testSnapshotID = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"

func inspectEnvelope() json.RawMessage {
	return json.RawMessage(`{"handle":"123456","pid":1234,"snapshot_id":"` + testSnapshotID +
		`","elements":[{"element":"#1","role":"button","name":"确定","automation_id":"btn_ok",` +
		`"enabled":true,"actions":["invoke"],"rect":[0,0,80,30],"parent":"#0","children":[],"path":["#0","#1"]},` +
		`{"element":"#2","role":"edit","name":"输入框","automation_id":"txt","enabled":true,` +
		`"actions":["set_value"],"rect":[0,40,200,70],"parent":"#0","children":[],"path":["#0","#2"]}],` +
		`"tree":[{"element":"#0","children":[{"element":"#1","children":[]},{"element":"#2","children":[]}]}],` +
		`"hierarchy_complete":true,"count":2,"truncated":false,` +
		`"coordinate_space":"screen","framework":"qt","uia_coordinate_space":"logical",` +
		`"compatibility":"uia","pixel_fallback":true}`)
}

func actEnvelope(element, action string) json.RawMessage {
	return json.RawMessage(`{"snapshot_id":"` + testSnapshotID + `","element":"` + element + `","action":"` +
		action + `","delivered":true,"verified":` + strconv.FormatBool(action == "set_value") + `}`)
}

func TestInspectWindowForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeInspectWindowOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("inspect_window arguments are not JSON: %v", err)
		}
		return inspectEnvelope(), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), InspectWindow, json.RawMessage(
		`{"session_id":"s1","handle":"123456","pid":1234,"query":"确定","limit":50,"offset":1,"since":"`+testSnapshotID+`"}`))
	if !response.OK {
		t.Fatalf("inspect_window failed: %#v", response)
	}
	if backend.commands != 0 {
		t.Fatalf("inspect_window ran %d scripts, want 0", backend.commands)
	}
	if forwarded["handle"] != "123456" || forwarded["pid"] != float64(1234) ||
		forwarded["query"] != "确定" || forwarded["limit"] != float64(50) ||
		forwarded["offset"] != float64(1) || forwarded["since"] != testSnapshotID {
		t.Fatalf("arguments were not forwarded correctly: %#v", forwarded)
	}
	if _, present := forwarded["session_id"]; present {
		t.Fatalf("session_id must not be sent to the native operation: %#v", forwarded)
	}

	data, _ := response.Data.(map[string]any)
	if data["session_id"] != "s1" || data["handle"] != "123456" || data["pid"] != float64(1234) {
		t.Fatalf("session_id/handle/pid wrong: %#v", data)
	}
	if data["snapshot_id"] != testSnapshotID || data["coordinate_space"] != "screen" {
		t.Fatalf("snapshot_id/coordinate_space wrong: %#v", data)
	}
	if data["count"] != float64(2) || data["truncated"] != false {
		t.Fatalf("count/truncated wrong: %#v", data)
	}
	if data["hierarchy_complete"] != true {
		t.Fatalf("hierarchy_complete wrong: %#v", data)
	}
	if data["framework"] != "qt" || data["uia_coordinate_space"] != "logical" ||
		data["compatibility"] != "uia" || data["pixel_fallback"] != true {
		t.Fatalf("framework compatibility fields wrong: %#v", data)
	}
	elements, ok := data["elements"].([]any)
	if !ok || len(elements) != 2 {
		t.Fatalf("elements not preserved: %#v", data["elements"])
	}
	first, ok := elements[0].(map[string]any)
	if !ok || first["element"] != "#1" || first["role"] != "button" || first["name"] != "确定" {
		t.Fatalf("element fields were not mapped: %#v", first)
	}
	actions, _ := first["actions"].([]any)
	if len(actions) != 1 || actions[0] != "invoke" {
		t.Fatalf("actions were not preserved: %#v", first["actions"])
	}
	if first["parent"] != "#0" {
		t.Fatalf("parent was not preserved: %#v", first)
	}
	path, _ := first["path"].([]any)
	if len(path) != 2 || path[0] != "#0" || path[1] != "#1" {
		t.Fatalf("path was not preserved: %#v", first["path"])
	}
}

func TestInspectWindowDefaultsLimit(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("inspect_window arguments are not JSON: %v", err)
		}
		return inspectEnvelope(), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), InspectWindow,
		json.RawMessage(`{"session_id":"s1","handle":"123456","pid":1234}`))
	if !response.OK {
		t.Fatalf("inspect_window without limit failed: %#v", response)
	}
	if forwarded["limit"] != float64(100) {
		t.Fatalf("default limit = %#v, want 100", forwarded["limit"])
	}
	if _, sent := forwarded["query"]; sent {
		t.Fatalf("query must be omitted when empty: %#v", forwarded)
	}
	if _, sent := forwarded["since"]; sent {
		t.Fatalf("since must be omitted when empty: %#v", forwarded)
	}
}

func TestInspectWindowRejectsMalformedResult(t *testing.T) {
	cases := map[string]string{
		"bad snapshot id": `"handle":"123456","pid":1234,"snapshot_id":"not-hex","elements":[{"element":"#1","rect":[0,0,80,30]}],"count":1`,
		"rect wrong length": `"handle":"123456","pid":1234,"snapshot_id":"` + testSnapshotID +
			`","elements":[{"element":"#1","rect":[0,0,80]}],"count":1`,
		"count mismatch": `"handle":"123456","pid":1234,"snapshot_id":"` + testSnapshotID +
			`","elements":[{"element":"#1","rect":[0,0,80,30]}],"count":2`,
		"element id empty": `"handle":"123456","pid":1234,"snapshot_id":"` + testSnapshotID +
			`","elements":[{"element":"","rect":[0,0,80,30]}],"count":1`,
		"no elements": `"handle":"123456","pid":1234,"snapshot_id":"` + testSnapshotID + `","count":0`,
		"no pid": `"handle":"123456","snapshot_id":"` + testSnapshotID +
			`","elements":[{"element":"#1","rect":[0,0,80,30]}],"count":1`,
	}
	for name, payload := range cases {
		t.Run(name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(`{` + payload + `}`), nil
			}
			response := NewCore(backend).Call(context.Background(), InspectWindow,
				json.RawMessage(`{"session_id":"s1","handle":"123456","pid":1234}`))
			if response.OK || response.Code != "NATIVE_RESULT_INVALID" {
				t.Fatalf("got %#v, want NATIVE_RESULT_INVALID", response)
			}
		})
	}
}

func TestInspectWindowRequiresClientSupport(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise " + operation}
	}
	core := NewCore(backend)
	commandsBefore := backend.commands
	response := core.Call(context.Background(), InspectWindow,
		json.RawMessage(`{"session_id":"s1","handle":"123456","pid":1234}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("got %#v, want UNSUPPORTED_CLIENT", response)
	}
	if response.Hint == "" {
		t.Fatal("UNSUPPORTED_CLIENT must tell the operator to upgrade the client")
	}
	if backend.commands != commandsBefore {
		t.Fatal("inspect_window must not fall back to scripts")
	}
}

func TestActOnElementForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeActOnElementOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("act_on_element arguments are not JSON: %v", err)
		}
		return actEnvelope("#1", "invoke"), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), ActOnElement, json.RawMessage(
		`{"session_id":"s1","snapshot_id":"`+testSnapshotID+`","element":"#1","action":"invoke"}`))
	if !response.OK {
		t.Fatalf("act_on_element failed: %#v", response)
	}
	if backend.commands != 0 {
		t.Fatalf("act_on_element ran %d scripts, want 0", backend.commands)
	}
	if forwarded["snapshot_id"] != testSnapshotID || forwarded["element"] != "#1" || forwarded["action"] != "invoke" {
		t.Fatalf("arguments were not forwarded correctly: %#v", forwarded)
	}
	if _, present := forwarded["session_id"]; present {
		t.Fatalf("session_id must not be sent to the native operation: %#v", forwarded)
	}
	if _, present := forwarded["value"]; present {
		t.Fatalf("value must not be sent for invoke: %#v", forwarded)
	}

	data, _ := response.Data.(map[string]any)
	if data["session_id"] != "s1" || data["snapshot_id"] != testSnapshotID ||
		data["element"] != "#1" || data["action"] != "invoke" {
		t.Fatalf("response fields wrong: %#v", data)
	}
	if data["delivered"] != true || data["verified"] != false {
		t.Fatalf("delivered/verified wrong: %#v", data)
	}
}

func TestActOnElementSetValue(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, _ string, arguments json.RawMessage) (json.RawMessage, error) {
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("act_on_element arguments are not JSON: %v", err)
		}
		return actEnvelope("#2", "set_value"), nil
	}
	core := NewCore(backend)

	// 空串也是合法 value（清空控件），必须被下发，不能被当成缺参。
	response := core.Call(context.Background(), ActOnElement, json.RawMessage(
		`{"session_id":"s1","snapshot_id":"`+testSnapshotID+`","element":"#2","action":"set_value","value":""}`))
	if !response.OK {
		t.Fatalf("act_on_element set_value with empty value failed: %#v", response)
	}
	if v, present := forwarded["value"]; !present || v != "" {
		t.Fatalf("empty value must be forwarded: %#v", forwarded)
	}

	response = core.Call(context.Background(), ActOnElement, json.RawMessage(
		`{"session_id":"s1","snapshot_id":"`+testSnapshotID+`","element":"#2","action":"set_value","value":"hello"}`))
	if !response.OK {
		t.Fatalf("act_on_element set_value failed: %#v", response)
	}
	if forwarded["value"] != "hello" {
		t.Fatalf("value was not forwarded: %#v", forwarded)
	}
}

func TestActOnElementValidatesValue(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		t.Fatal("backend must not be called for invalid value combinations")
		return nil, nil
	}
	core := NewCore(backend)

	cases := []struct {
		name  string
		input string
	}{
		{"set_value missing value", `{"session_id":"s1","snapshot_id":"` + testSnapshotID + `","element":"#2","action":"set_value"}`},
		{"invoke with value", `{"session_id":"s1","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"invoke","value":"x"}`},
		{"set_value with NUL", `{"session_id":"s1","snapshot_id":"` + testSnapshotID + `","element":"#2","action":"set_value","value":"a\u0000b"}`},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			response := core.Call(context.Background(), ActOnElement, json.RawMessage(tc.input))
			if response.OK || response.Code != "INVALID_ARGUMENT" {
				t.Fatalf("got %#v, want INVALID_ARGUMENT", response)
			}
		})
	}
}

func TestActOnElementRequiresClientSupport(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(_ string, operation string, _ json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise " + operation}
	}
	core := NewCore(backend)
	commandsBefore := backend.commands
	response := core.Call(context.Background(), ActOnElement, json.RawMessage(
		`{"session_id":"s1","snapshot_id":"`+testSnapshotID+`","element":"#1","action":"invoke"}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("got %#v, want UNSUPPORTED_CLIENT", response)
	}
	if response.Hint == "" {
		t.Fatal("UNSUPPORTED_CLIENT must tell the operator to upgrade the client")
	}
	if backend.commands != commandsBefore {
		t.Fatal("act_on_element must not fall back to scripts")
	}
}

func TestActOnElementRejectsMalformedResult(t *testing.T) {
	cases := map[string]string{
		"wrong target":       `{"snapshot_id":"` + testSnapshotID + `","element":"#2","action":"invoke","delivered":true,"verified":false}`,
		"missing delivered":  `{"snapshot_id":"` + testSnapshotID + `","element":"#1","action":"invoke","verified":true}`,
		"wrong action":       `{"snapshot_id":"` + testSnapshotID + `","element":"#1","action":"set_value","delivered":true,"verified":true}`,
		"missing snapshot":   `{"element":"#1","action":"invoke","delivered":true,"verified":true}`,
		"bad element":        `{"snapshot_id":"` + testSnapshotID + `","element":"x","action":"invoke","delivered":true,"verified":true}`,
		"delivered not bool": `{"snapshot_id":"` + testSnapshotID + `","element":"#1","action":"invoke","delivered":"yes","verified":true}`,
	}
	for name, payload := range cases {
		t.Run(name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(payload), nil
			}
			response := NewCore(backend).Call(context.Background(), ActOnElement, json.RawMessage(
				`{"session_id":"s1","snapshot_id":"`+testSnapshotID+`","element":"#1","action":"invoke"}`))
			if response.OK || response.Code != "NATIVE_RESULT_INVALID" {
				t.Fatalf("got %#v, want NATIVE_RESULT_INVALID", response)
			}
		})
	}
}

// 额外字段（例如 inspect 的 diff）必须原样透传，不能被结构体解码丢掉。
func TestInspectWindowPreservesExtraFields(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"handle":"123456","pid":1234,"snapshot_id":"` + testSnapshotID +
			`","elements":[{"element":"#1","role":"Button","name":"OK","enabled":true,"actions":["invoke"],"rect":[0,0,80,30]}],"count":1,"truncated":false,` +
			`"coordinate_space":"screen","framework":"unknown","uia_coordinate_space":"unknown",` +
			`"compatibility":"pixel","pixel_fallback":true,"diff":{"added":["#2"],"changed":[],"removed":[],"partial":false}}`), nil
	}
	core := NewCore(backend)
	response := core.Call(context.Background(), InspectWindow,
		json.RawMessage(`{"session_id":"s1","handle":"123456","pid":1234}`))
	if !response.OK {
		t.Fatalf("inspect_window failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	diff, ok := data["diff"].(map[string]any)
	if !ok {
		t.Fatalf("diff extra field was dropped: %#v", data)
	}
	added, _ := diff["added"].([]any)
	if len(added) != 1 || added[0] != "#2" {
		t.Fatalf("diff.added was not preserved: %#v", diff)
	}
}

// schema 边界必须真在生效（handle/pid/element/snapshot_id/value 的长度与范围），
// 不能只写给人看。校验完全由 schema 驱动，所以这里直接对 validateInput 断言。
func TestInspectAndActSchemaBounds(t *testing.T) {
	accepted := []struct{ name, input string }{
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"invoke"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#100","action":"invoke"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#2","action":"set_value","value":""}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#2","action":"set_value","value":"` + strings.Repeat("字", 4000) + `"}`},
		{InspectWindow, `{"session_id":"s","handle":"` + strings.Repeat("9", 20) + `","pid":4294967295}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"query":"q","limit":1,"since":"` + testSnapshotID + `"}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"limit":100,"offset":5000}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"role":"button","name":"Save","automation_id":"btn_save","match":"exact"}`},
	}
	for _, tc := range accepted {
		if err := validateInput(json.RawMessage(tc.input), tc.name); err != nil {
			t.Fatalf("%s should be accepted: %v", tc.name, err)
		}
	}

	rejected := []struct{ name, input string }{
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#0","action":"invoke"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#101","action":"invoke"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"1","action":"invoke"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"short","element":"#1","action":"invoke"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#1","action":"click"}`},
		{ActOnElement, `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","element":"#2","action":"set_value","value":"` + strings.Repeat("字", 4001) + `"}`},
		{InspectWindow, `{"session_id":"s","handle":"","pid":1}`},
		{InspectWindow, `{"session_id":"s","handle":"abc","pid":1}`},
		{InspectWindow, `{"session_id":"s","handle":"0","pid":1}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":0}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":4294967296}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"query":"  "}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"limit":0}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"limit":101}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"offset":-1}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"offset":5001}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"since":"` + testSnapshotID + `0"}`},
		{InspectWindow, `{"session_id":"s","handle":"1","pid":1,"role":"  "}`},
	}
	for _, tc := range rejected {
		if err := validateInput(json.RawMessage(tc.input), tc.name); err == nil {
			t.Fatalf("%s should be rejected: %s", tc.name, tc.input)
		}
	}
}

package agenttools

import (
	"bytes"
	"context"
	"encoding/json"
	"image"
	"image/png"
	"os"
	"testing"
)

func TestWindowImageAndDesktopAreSeparate(t *testing.T) {
	b := nativeBackendWithImage(t)
	var pngBytes bytes.Buffer
	if err := png.Encode(&pngBytes, image.NewRGBA(image.Rect(0, 0, 40, 20))); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(b.imagePath, pngBytes.Bytes(), 0600); err != nil {
		t.Fatal(err)
	}
	b.nativeImpl = func(session, op string, raw json.RawMessage) (json.RawMessage, error) {
		var args map[string]any
		if json.Unmarshal(raw, &args) != nil || op != "window.capture" || session != "s" || args["annotate"] != true || args["max_width"] != float64(1568) || args["screenshot"] != nil {
			t.Fatalf("unexpected call %s %s %s", session, op, raw)
		}
		var data map[string]any
		if err := json.Unmarshal(inspectEnvelope(), &data); err != nil {
			t.Fatal(err)
		}
		data["format"] = "png"
		data["path"] = "window.png"
		data["width"] = 40
		data["height"] = 20
		data["annotate"] = true
		data["image_coordinate_space"] = "window"
		return json.Marshal(data)
	}
	c := NewCore(b)
	c.desktop.remember("s", screenshotRef{ID: "1234567890ab"})
	r := c.Call(context.Background(), InspectWindow, json.RawMessage(`{"session_id":"s","handle":"123456","pid":1234,"screenshot":true}`))
	screenshotReleaseWait.Wait()
	if !r.OK || len(r.Images) != 1 || r.Images[0].MIMEType != "image/png" || !bytes.Equal(r.Images[0].Data, pngBytes.Bytes()) {
		t.Fatalf("unexpected result %#v", r)
	}
	data := r.Data.(map[string]any)
	if data["path"] != nil || data["screenshot_id"] != nil || data["snapshot_id"] != testSnapshotID || b.releases != 1 || b.releasedPath != "window.png" {
		t.Fatalf("bad metadata/release %#v", data)
	}
	if shot, ok := c.desktop.latest("s"); !ok || shot.ID != "1234567890ab" {
		t.Fatal("window image changed desktop geometry")
	}
}

func TestWindowToolsRejectBadCombinations(t *testing.T) {
	b := nativeBackendWithImage(t)
	b.nativeImpl = func(_, op string, _ json.RawMessage) (json.RawMessage, error) {
		t.Fatalf("unexpected call %s", op)
		return nil, nil
	}
	c := NewCore(b)
	const inspect = `{"session_id":"s","handle":"1","pid":1,`
	const wheel = `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","direction":"down",`
	for _, tc := range []struct{ tool, raw string }{
		{InspectWindow, inspect + `"annotate":true}`}, {InspectWindow, inspect + `"screenshot":false,"max_width":500}`},
		{InspectWindow, inspect + `"screenshot":true,"max_width":4097}`},
		{Scroll, wheel + `"ticks":0}`}, {Scroll, wheel + `"ticks":21}`}, {Scroll, wheel + `"x":1}`}, {Scroll, wheel + `"y":0}`},
		{WindowAction, inspect + `"action":"close"}`}, {WindowAction, inspect + `"action":"frame","x":20}`},
		{WindowAction, inspect + `"action":"minimize","x":0}`},
	} {
		if r := c.Call(context.Background(), tc.tool, json.RawMessage(tc.raw)); r.OK || r.Code != "INVALID_ARGUMENT" {
			t.Errorf("%s: %#v", tc.raw, r)
		}
	}
}

func TestWindowToolsNoDesktopFallback(t *testing.T) {
	for _, tc := range []struct{ tool, op, raw string }{
		{InspectWindow, "window.capture", `{"session_id":"s","handle":"1","pid":1,"screenshot":true,"annotate":false}`},
		{Scroll, "window.scroll", `{"session_id":"s","snapshot_id":"` + testSnapshotID + `","direction":"down"}`},
		{WindowAction, "window.manage", `{"session_id":"s","handle":"1","pid":1,"action":"restore"}`},
	} {
		b := nativeBackendWithImage(t)
		b.nativeImpl = func(_, op string, _ json.RawMessage) (json.RawMessage, error) {
			if op != tc.op {
				t.Fatalf("unexpected fallback %s", op)
			}
			return nil, &Error{Code: "UNSUPPORTED_OPERATION"}
		}
		r := NewCore(b).Call(context.Background(), tc.tool, json.RawMessage(tc.raw))
		if r.OK || r.Code != "UNSUPPORTED_CLIENT" || b.nativeCalls != 1 || b.commands != 0 || b.downloads != 0 {
			t.Errorf("%s: %#v", tc.tool, r)
		}
	}
}

func TestRunStepsValidatesPlanAndPreservesFailure(t *testing.T) {
	b := nativeBackendWithImage(t)
	c := NewCore(b)
	call := func(steps string) Response {
		return c.Call(context.Background(), RunSteps, json.RawMessage(`{"session_id":"s","snapshot_id":"`+testSnapshotID+`","steps":`+steps+`}`))
	}
	const fill = `{"element":"#1","action":"set_value","value":"设备","wait_for":"Ready"}`
	const push = `{"element":"#2","action":"invoke","expect":"Saved"}`
	b.nativeImpl = func(_, op string, raw json.RawMessage) (json.RawMessage, error) {
		if op != "window.steps" || !bytes.Contains(raw, []byte("设备")) {
			t.Fatal(op, string(raw))
		}
		return nil, &Error{Code: "CONDITION_NOT_MET", Data: map[string]any{"completed": 1, "phase": "expect"}}
	}
	for _, bad := range []string{`[]`, `[` + fill + `,` + fill + `]`, `[{"element":"#1","action":"set_value"}]`, `[{"element":"#1","action":"invoke","value":""}]`, `[{"element":"#1","action":"other"}]`} {
		if r := call(bad); r.OK || r.Code != "INVALID_ARGUMENT" || b.nativeCalls != 0 {
			t.Fatalf("unexpected dispatch: %#v", r)
		}
	}
	plan := `[` + fill + `,` + push + `]`
	r := call(plan)
	if r.OK || r.Code != "CONDITION_NOT_MET" || r.Data.(map[string]any)["completed"] != 1 || b.nativeCalls != 1 {
		t.Fatalf("lost progress or retried: %#v", r)
	}
	b.nativeImpl = func(_, op string, raw json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"snapshot_id":"` + testSnapshotID + `","completed":2,"results":[{"element":"#1","action":"set_value","delivered":true,"verified":true},{"element":"#2","action":"invoke","delivered":true,"verified":false}]}`), nil
	}
	if r = call(plan); !r.OK || b.nativeCalls != 2 {
		t.Fatalf("unexpected result: %#v", r)
	}
}

func TestScrollAndWindowAction(t *testing.T) {
	b := nativeBackendWithImage(t)
	b.nativeImpl = func(_, op string, raw json.RawMessage) (json.RawMessage, error) {
		var args map[string]any
		if err := json.Unmarshal(raw, &args); err != nil {
			t.Fatal(err)
		}
		if _, ok := args["session_id"]; ok {
			t.Fatal("session leaked into native args")
		}
		switch op {
		case "window.scroll":
			if args["ticks"] != float64(3) || args["x"] != float64(0) || args["y"] != float64(15) {
				t.Fatal(args)
			}
		case "window.manage":
			if args["x"] != float64(-800) || args["height"] != float64(500) {
				t.Fatal(args)
			}
		default:
			t.Fatal(op)
		}
		args["delivered"] = true
		args["verified"] = false
		return json.Marshal(args)
	}
	c := NewCore(b)
	r := c.Call(context.Background(), Scroll, json.RawMessage(`{"session_id":"s","snapshot_id":"`+testSnapshotID+`","direction":"right","x":0,"y":15}`))
	if !r.OK || r.Data.(map[string]any)["session_id"] != "s" {
		t.Fatalf("scroll: %#v", r)
	}
	r = c.Call(context.Background(), WindowAction, json.RawMessage(`{"session_id":"s","handle":"123","pid":1,"action":"frame","x":-800,"y":0,"width":800,"height":500}`))
	if !r.OK || r.Data.(map[string]any)["verified"] != false {
		t.Fatalf("frame: %#v", r)
	}
}

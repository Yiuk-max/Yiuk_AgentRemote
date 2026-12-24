package agenttools

import (
	"context"
	"encoding/json"
	"strings"
	"testing"
)

func TestFindOnScreenKeepsBrowserSnapshot(t *testing.T) {
	backend := nativeBackendWithImage(t)
	snapID := strings.Repeat("a", 32)
	screenshotCalls := 0
	backend.nativeImpl = func(_ string, op string, _ json.RawMessage) (json.RawMessage, error) {
		if op == nativeScreenshotOperation {
			screenshotCalls++
			t.Fatal("browser route match must not discard snapshot and fall back to screenshot")
		}
		if op != nativeFindOperation {
			t.Fatalf("unexpected op %s", op)
		}
		return json.RawMessage(`{"browser_snapshot":{` +
			`"snapshot_id":"` + snapID + `",` +
			`"target_id":"tab-1",` +
			`"coordinate_space":"browser",` +
			`"count":1,` +
			`"elements":[{"element":"#1","role":"button","name":"登录","backend_node_id":42,"actions":["click"]}]` +
			`}}`), nil
	}
	resp := NewCore(backend).Call(context.Background(), FindOnScreen,
		json.RawMessage(`{"session_id":"s1","text":"登录"}`))
	if !resp.OK {
		t.Fatalf("expected OK, got %#v", resp)
	}
	if len(resp.Images) != 0 || screenshotCalls != 0 {
		t.Fatalf("expected no screenshot fallback, images=%d calls=%d", len(resp.Images), screenshotCalls)
	}
	data, _ := resp.Data.(map[string]any)
	if data["snapshot_id"] != snapID || data["coordinate_space"] != "browser" {
		t.Fatalf("missing browser snapshot metadata: %#v", data)
	}
	if data["browser_snapshot"] == nil {
		t.Fatalf("browser_snapshot missing: %#v", data)
	}
	compact, _ := data["compact"].(string)
	if !strings.Contains(compact, `#1 button "登录"`) {
		t.Fatalf("unexpected compact text: %q", compact)
	}
}

func TestScreenshotMarksAndClickByMark(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var clickedArgs struct {
		X int `json:"x"`
		Y int `json:"y"`
	}
	backend.nativeImpl = func(_ string, op string, arguments json.RawMessage) (json.RawMessage, error) {
		switch op {
		case nativeScreenshotOperation:
			return json.RawMessage(`{"screenshot_id":"0123456789ab","path":"C:\\temp\\m.png","format":"png",` +
				`"width":1280,"height":720,"screen_left":0,"screen_top":0,"screen_width":2560,"screen_height":1440,` +
				`"marks":true,"marked_count":2,"uia_available":true,"mark_source":"uia",` +
				`"marks_list":[` +
				`{"mark":1,"element":"#1","role":"button","name":"保存","center":[320,180],"actions":["invoke"]},` +
				`{"mark":2,"element":"#2","role":"edit","name":"搜索","center":[640,90],"actions":["set_value"]}` +
				`]}`), nil
		case nativeClickOperation:
			if err := json.Unmarshal(arguments, &clickedArgs); err != nil {
				t.Fatal(err)
			}
			return json.RawMessage(`{"foreground_title":"Demo"}`), nil
		default:
			return json.RawMessage(`{}`), nil
		}
	}
	core := NewCore(backend)
	shotResp := core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":true}`))
	if !shotResp.OK {
		t.Fatalf("screenshot failed: %#v", shotResp)
	}
	shotData := shotResp.Data.(map[string]any)
	marksCompact, _ := shotData["marks_compact"].(string)
	if !strings.Contains(marksCompact, `#1 button "保存" @320,180 [invoke]`) {
		t.Fatalf("unexpected marks_compact: %q", marksCompact)
	}

	// Mixing mark and coordinates must fail cleanly.
	mixResp := core.Call(context.Background(), Click,
		json.RawMessage(`{"session_id":"s1","screenshot_id":"0123456789ab","mark":1,"x":10,"y":20}`))
	if mixResp.OK || mixResp.Code != "INVALID_ARGUMENT" {
		t.Fatalf("expected INVALID_ARGUMENT for mixing mark and x/y, got %#v", mixResp)
	}

	// Unknown mark must fail explicitly.
	missingResp := core.Call(context.Background(), Click,
		json.RawMessage(`{"session_id":"s1","screenshot_id":"0123456789ab","mark":99}`))
	if missingResp.OK || missingResp.Code != "MARK_NOT_FOUND" {
		t.Fatalf("expected MARK_NOT_FOUND, got %#v", missingResp)
	}

	// Valid mark clicks exact center.
	clickResp := core.Call(context.Background(), Click,
		json.RawMessage(`{"session_id":"s1","screenshot_id":"0123456789ab","mark":2}`))
	if !clickResp.OK {
		t.Fatalf("click by mark failed: %#v", clickResp)
	}
	if clickedArgs.X != 640 || clickedArgs.Y != 90 {
		t.Fatalf("clicked wrong coords: got (%d,%d), want (640,90)", clickedArgs.X, clickedArgs.Y)
	}
	clickData := clickResp.Data.(map[string]any)
	if clickData["clicked_mark"] != 2 {
		t.Fatalf("expected clicked_mark=2, got %#v", clickData)
	}
}

func TestCompactResponseTextOmitsRawElements(t *testing.T) {
	resp := Response{
		OK:   true,
		Code: "OK",
		Data: map[string]any{
			"session_id":  "s1",
			"snapshot_id": strings.Repeat("b", 32),
			"count":       1,
			"compact":     "#1 button \"OK\" [invoke]",
			"elements":    []any{map[string]any{"huge": "payload_should_not_appear"}},
			"tree":        []any{map[string]any{"nested": "noise_should_not_appear"}},
		},
	}
	text, ok := CompactResponseText(resp)
	if !ok {
		t.Fatal("expected compact output")
	}
	if strings.Contains(text, "payload_should_not_appear") || strings.Contains(text, "noise_should_not_appear") {
		t.Fatalf("compact text leaked raw elements/tree: %s", text)
	}
	if !strings.Contains(text, `#1 button "OK" [invoke]`) {
		t.Fatalf("compact text missing element line: %s", text)
	}
}

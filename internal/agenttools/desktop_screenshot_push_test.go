package agenttools

import (
	"context"
	"encoding/json"
	"errors"
	"testing"
)

type fakePushedBackend struct {
	queries  int
	status   string
	frame    *PushedScreenshotMeta
	data     []byte
	meta     PushedScreenshotMeta
	queryErr error
	fetchErr error
}

func (f *fakePushedBackend) Invoke(context.Context, Request) (any, error) {
	return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "no native channel"}
}

func (f *fakePushedBackend) QueryPushedScreenshot(context.Context, string, uint64) (PushedScreenshotSnapshot, error) {
	f.queries++
	if f.queryErr != nil {
		return PushedScreenshotSnapshot{}, f.queryErr
	}
	status := f.status
	if status == "" {
		status = "available"
	}
	if status == "no_frame" {
		return PushedScreenshotSnapshot{Status: status}, nil
	}
	return PushedScreenshotSnapshot{Status: status, LatestSequence: 4, AgeMS: 120, Frame: f.frame}, nil
}

func (f *fakePushedBackend) FetchPushedScreenshot(context.Context, string) (PushedScreenshotMeta, []byte, error) {
	if f.fetchErr != nil {
		return PushedScreenshotMeta{}, nil, f.fetchErr
	}
	return f.meta, f.data, nil
}

func testPushedMeta() PushedScreenshotMeta {
	return PushedScreenshotMeta{
		FrameID: "abcdef012345", Sequence: 4, Format: "jpeg",
		Width: 1280, Height: 720, ScreenWidth: 2560, ScreenHeight: 1440,
		ScreenLeft: -1920, ScreenTop: 0, SizeBytes: 4, SHA256: "abc", CapturedAt: 100, VerifiedAt: 101,
	}
}

func TestScreenshotMarksFalseUsesPushedFrame(t *testing.T) {
	meta := testPushedMeta()
	backend := &fakePushedBackend{
		frame: &meta, data: []byte("jpeg"), meta: meta,
	}
	core := NewCore(backend)
	response := core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":false}`))
	if !response.OK {
		t.Fatalf("screenshot marks=false failed: %#v", response)
	}
	if len(response.Images) != 1 || response.Images[0].MIMEType != "image/jpeg" || string(response.Images[0].Data) != "jpeg" {
		t.Fatalf("unexpected images: %#v", response.Images)
	}
	result := response.Data.(map[string]any)
	if result["screenshot_id"] != "abcdef012345" || result["sequence"] != uint64(4) {
		t.Fatalf("unexpected result: %#v", result)
	}
	if result["screen_left"] != -1920 || result["coordinate_space"] != "screenshot" {
		t.Fatalf("geometry/coordinate fields missing: %#v", result)
	}
	latest, ok := core.desktop.latest("s1")
	if !ok || latest.ID != "abcdef012345" || latest.Geometry.Left != -1920 || latest.Geometry.Width != 1280 {
		t.Fatalf("geometry not remembered: %#v %v", latest, ok)
	}
}

func TestScreenshotMarksFalsePropagatesFrameUnavailable(t *testing.T) {
	meta := testPushedMeta()
	backend := &fakePushedBackend{
		frame: &meta, meta: meta,
		fetchErr: &Error{Code: "FRAME_UNAVAILABLE", Message: "pushed screenshot checksum does not match"},
	}
	core := NewCore(backend)
	response := core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":false}`))
	if response.OK || response.Code != "FRAME_UNAVAILABLE" {
		t.Fatalf("checksum failure must be reported: %#v", response)
	}
}

func TestScreenshotMarksFalseFallsBackWhenPushUnavailable(t *testing.T) {
	core := NewCore(backendFunc(func(context.Context, Request) (any, error) {
		return nil, errors.New("should not be called")
	}))
	// 后端未实现 PushedScreenshotFetcher：回退到原生抓屏路径，再因测试后端没有原生通道而报 UNSUPPORTED_CLIENT。
	response := core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":false}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("expected fallback to live path, got %#v", response)
	}
	// 旧设备/旧平台同样回退。
	old := &fakePushedBackend{queryErr: &Error{Code: "UNSUPPORTED_CLIENT", Message: "old device"}}
	core = NewCore(old)
	response = core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":false}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("old device should fall back to live path: %#v", response)
	}
	unknown := &fakePushedBackend{queryErr: &Error{Code: "UNKNOWN_MESSAGE", Message: "unsupported message type"}}
	core = NewCore(unknown)
	response = core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":false}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("old platform should fall back to live path: %#v", response)
	}
	// 暂无推送帧同样回退到实时抓屏。
	noFrame := &fakePushedBackend{status: "no_frame"}
	core = NewCore(noFrame)
	response = core.Call(context.Background(), Screenshot, json.RawMessage(`{"session_id":"s1","marks":false}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("no pushed frame should fall back to live path: %#v", response)
	}
}

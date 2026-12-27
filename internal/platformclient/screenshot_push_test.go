package platformclient_test

import (
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"testing"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/protocol"
)

func TestPlatformClientReadsPushedScreenshotWithoutDownload(t *testing.T) {
	address := startPlatform(t)
	device := dialFakeDevice(t, address)
	device.registerWithCapabilities("device-1", []string{protocol.CapabilityScreenPush})
	backend := newNativeBackend(t, address)
	sessionID := newNativeSession(t, backend, device)

	data := []byte("pushed-jpeg-bytes")
	sum := sha256.Sum256(data)
	frameID := "abcdef012345"
	meta := &protocol.ScreenshotFrame{
		FrameID: frameID, Sequence: 1, Format: "jpeg", Width: 1280, Height: 720,
		ScreenLeft: -1920, ScreenTop: 0, ScreenWidth: 2560, ScreenHeight: 1440,
		Scope: "desktop", SizeBytes: int64(len(data)), SHA256: hex.EncodeToString(sum[:]), CapturedAt: 123,
	}
	device.send(protocol.Message{Type: protocol.TypeScreenFrameBegin, SessionID: sessionID, Screenshot: meta})
	mid := len(data) / 2
	device.send(protocol.Message{Type: protocol.TypeScreenFrameChunk, SessionID: sessionID, FrameID: frameID,
		Sequence: 0, Data: base64.StdEncoding.EncodeToString(data[:mid])})
	device.send(protocol.Message{Type: protocol.TypeScreenFrameChunk, SessionID: sessionID, FrameID: frameID,
		Sequence: 1, Data: base64.StdEncoding.EncodeToString(data[mid:]), EOF: true})

	// 等平台处理完三帧：查询可能第一次还没到，轮询到 available。
	ctx := context.Background()
	var snapshot agenttools.PushedScreenshotSnapshot
	for i := 0; i < 20; i++ {
		got, err := backend.QueryPushedScreenshot(ctx, sessionID, 0)
		if err != nil {
			t.Fatalf("QueryPushedScreenshot: %v", err)
		}
		snapshot = got
		if got.Status == "available" {
			break
		}
	}
	if snapshot.Status != "available" || snapshot.Frame == nil || snapshot.Frame.FrameID != frameID ||
		snapshot.Frame.Sequence != 1 || snapshot.Frame.ScreenLeft != -1920 {
		t.Fatalf("unexpected snapshot: %#v", snapshot)
	}

	meta2, fetched, err := backend.FetchPushedScreenshot(ctx, sessionID)
	if err != nil {
		t.Fatalf("FetchPushedScreenshot: %v", err)
	}
	if meta2.FrameID != frameID || meta2.Sequence != 1 || string(fetched) != string(data) {
		t.Fatalf("unexpected fetched frame: meta=%#v data=%q", meta2, fetched)
	}

	// after_sequence 查询先返回 no_new_frame，并触发平台向设备发 screen_push_hint。
	waiting, err := backend.QueryPushedScreenshot(ctx, sessionID, 1)
	if err != nil {
		t.Fatalf("waiting QueryPushedScreenshot: %v", err)
	}
	if waiting.Status != "no_new_frame" {
		t.Fatalf("waiting query status = %q, want no_new_frame", waiting.Status)
	}
	hint := device.recv(protocol.TypeScreenPushHint)
	if hint.SessionID != sessionID || hint.HorizonMS <= 0 {
		t.Fatalf("unexpected hint: %#v", hint)
	}
	// 设备确认画面未变化后，查询返回 unchanged。
	device.send(protocol.Message{Type: protocol.TypeScreenFrameUnchanged, SessionID: sessionID,
		FrameID: frameID, Sequence: 1, CapturedAt: 200})
	time.Sleep(50 * time.Millisecond)
	var confirmed agenttools.PushedScreenshotSnapshot
	for i := 0; i < 20; i++ {
		got, err := backend.QueryPushedScreenshot(ctx, sessionID, 1)
		if err != nil {
			t.Fatalf("confirm QueryPushedScreenshot: %v", err)
		}
		confirmed = got
		if got.Status == "unchanged" {
			break
		}
		// 每次等待查询都会重新触发提示；给设备一点处理时间后继续。
		device.send(protocol.Message{Type: protocol.TypeScreenFrameUnchanged, SessionID: sessionID,
			FrameID: frameID, Sequence: 1, CapturedAt: 201})
		time.Sleep(25 * time.Millisecond)
	}
	if confirmed.Status != "unchanged" {
		t.Fatalf("confirmed status = %q, want unchanged", confirmed.Status)
	}
}

func TestPlatformClientScreenshotMarksFalseReturnsPushedImage(t *testing.T) {
	address := startPlatform(t)
	device := dialFakeDevice(t, address)
	device.registerWithCapabilities("device-1", []string{protocol.CapabilityScreenPush})
	backend := newNativeBackend(t, address)
	sessionID := newNativeSession(t, backend, device)
	data := []byte("tool-jpeg")
	sum := sha256.Sum256(data)
	frameID := "123456abcdef"
	device.send(protocol.Message{Type: protocol.TypeScreenFrameBegin, SessionID: sessionID,
		Screenshot: &protocol.ScreenshotFrame{FrameID: frameID, Sequence: 3, Format: "jpeg",
			Width: 1280, Height: 720, ScreenWidth: 1280, ScreenHeight: 720, Scope: "desktop",
			SizeBytes: int64(len(data)), SHA256: hex.EncodeToString(sum[:])}})
	device.send(protocol.Message{Type: protocol.TypeScreenFrameChunk, SessionID: sessionID,
		FrameID: frameID, Sequence: 0, Data: base64.StdEncoding.EncodeToString(data), EOF: true})

	core := agenttools.NewCore(backend)
	var response agenttools.Response
	for i := 0; i < 20; i++ {
		response = core.Call(context.Background(), agenttools.Screenshot,
			[]byte(`{"session_id":"`+sessionID+`","marks":false}`))
		if response.OK && len(response.Images) == 1 {
			break
		}
	}
	if !response.OK || len(response.Images) != 1 || string(response.Images[0].Data) != string(data) {
		t.Fatalf("tool response = %#v", response)
	}
	if response.Images[0].MIMEType != "image/jpeg" {
		t.Fatalf("mime = %q", response.Images[0].MIMEType)
	}
	result := response.Data.(map[string]any)
	if result["status"] != "updated" || result["screenshot_id"] != frameID {
		t.Fatalf("result = %#v", result)
	}
}

package platformclient_test

import (
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"testing"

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
		got, err := backend.QueryPushedScreenshot(ctx, sessionID)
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
	if result["screenshot_id"] != frameID {
		t.Fatalf("result = %#v", result)
	}
}

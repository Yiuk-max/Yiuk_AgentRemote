package core

import (
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"io"
	"log/slog"
	"testing"

	"agentremote/internal/platform/config"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/screenshotpush"
)

func newScreenshotPushService(t *testing.T) (*Service, *recordingLink, *Caller, *Caller, string) {
	t.Helper()
	return newScreenshotPushServiceCaps(t, []string{"screen.capture", protocol.CapabilityScreenPush})
}

func newScreenshotPushServiceCaps(t *testing.T, capabilities []string) (*Service, *recordingLink, *Caller, *Caller, string) {
	t.Helper()
	cfg := config.Default()
	cfg.Listen = "127.0.0.1:29564"
	cfg.AllowInsecure = true
	cfg.AutoApprove = true
	cfg.OperatorPassword = "Yiuk29564"
	if err := cfg.Validate(); err != nil {
		t.Fatalf("validate config: %v", err)
	}
	link := newRecordingLink()
	svc := New(cfg, slog.New(slog.NewTextHandler(io.Discard, nil)), link)
	deviceCaller := &Caller{ConnectionID: "dev-conn", RemoteAddr: "127.0.0.1:10001"}
	opCaller := &Caller{ConnectionID: "op-conn", RemoteAddr: "127.0.0.1:10002"}
	handle := func(caller *Caller, message protocol.Message) []protocol.Message {
		frame, err := svc.codec.Encode(message)
		if err != nil {
			t.Fatal(err)
		}
		before := len(link.messagesFor(caller.ConnectionID))
		if err := svc.Handle(caller, frame); err != nil {
			t.Fatalf("handle %s: %v", message.Type, err)
		}
		msgs := link.messagesFor(caller.ConnectionID)
		return msgs[before:]
	}
	for _, caller := range []*Caller{deviceCaller, opCaller} {
		replies := handle(caller, protocol.Message{
			Version: protocol.Version, BusinessType: protocol.BusinessAgentAssist,
			Type: protocol.TypeAuthenticateOperator, IdentityType: "player",
			OperatorPassword: cfg.OperatorPassword,
		})
		if len(replies) == 0 || replies[0].Type != protocol.TypeAuthenticated {
			t.Fatalf("authenticate %s: %#v", caller.ConnectionID, replies)
		}
		if caller == deviceCaller && !supportsCapability(replies[0].ServerCapabilities, protocol.CapabilityScreenPush) {
			t.Fatalf("authenticated response missing server capabilities: %#v", replies[0].ServerCapabilities)
		}
	}
	regReplies := handle(deviceCaller, protocol.Message{
		Version: protocol.Version, BusinessType: protocol.BusinessAgentAssist,
		Type: protocol.TypeRegisterDevice, DeviceID: "123456789", DeviceName: "dev",
		Platform: "windows", TemporaryPassword: "0123456789abcdef0123456789abcdef",
		PasswordVersion: 1, Capabilities: capabilities,
	})
	if len(regReplies) == 0 || regReplies[0].Type != protocol.TypeDeviceRegistered {
		t.Fatalf("register device: %#v", regReplies)
	}
	if !supportsCapability(regReplies[0].ServerCapabilities, protocol.CapabilityScreenPush) {
		t.Fatalf("device_registered missing server capabilities: %#v", regReplies[0].ServerCapabilities)
	}
	created := handle(opCaller, protocol.Message{
		Version: protocol.Version, BusinessType: protocol.BusinessAgentAssist,
		Type: protocol.TypeRequestSession, CorrelationID: "req", DeviceID: "123456789",
		Purpose: "screenshot push test",
	})
	var sessionID string
	for _, m := range created {
		if m.Type == protocol.TypeSessionCreated && m.Session != nil {
			sessionID = m.Session.SessionID
		}
	}
	if sessionID == "" {
		t.Fatalf("no session created: %#v", created)
	}
	return svc, link, deviceCaller, opCaller, sessionID
}

func sendDeviceFrame(t *testing.T, svc *Service, caller *Caller, link *recordingLink, message protocol.Message) []protocol.Message {
	t.Helper()
	frame, err := svc.codec.Encode(message)
	if err != nil {
		t.Fatal(err)
	}
	before := len(link.messagesFor(caller.ConnectionID))
	if err := svc.Handle(caller, frame); err != nil {
		t.Fatalf("handle %s: %v", message.Type, err)
	}
	msgs := link.messagesFor(caller.ConnectionID)
	return msgs[before:]
}

func sendOperatorFrame(t *testing.T, svc *Service, caller *Caller, link *recordingLink, message protocol.Message) []protocol.Message {
	t.Helper()
	return sendDeviceFrame(t, svc, caller, link, message)
}

func TestScreenshotPushEndToEnd(t *testing.T) {
	svc, link, deviceCaller, opCaller, sessionID := newScreenshotPushService(t)
	data := []byte("fake-jpeg-bytes-for-test")
	sum := sha256.Sum256(data)
	frameID := "abcdef012345"
	meta := &protocol.ScreenshotFrame{
		FrameID: frameID, Sequence: 1, Format: "jpeg", Width: 1280, Height: 720,
		ScreenLeft: -1920, ScreenTop: 0, ScreenWidth: 2560, ScreenHeight: 1440,
		Scope: "desktop", SizeBytes: int64(len(data)), SHA256: hex.EncodeToString(sum[:]),
		CapturedAt: 100,
	}
	rejected := sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameBegin, SessionID: sessionID, Screenshot: meta,
	})
	if len(rejected) != 0 {
		t.Fatalf("unexpected rejection on begin: %#v", rejected)
	}
	// 分两块发送：第一块 eof=false，第二块 eof=true。
	mid := len(data) / 2
	sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameChunk, SessionID: sessionID,
		FrameID: frameID, Sequence: 0, Data: base64.StdEncoding.EncodeToString(data[:mid]),
	})
	rejected = sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameChunk, SessionID: sessionID,
		FrameID: frameID, Sequence: 1, Data: base64.StdEncoding.EncodeToString(data[mid:]), EOF: true,
	})
	if len(rejected) != 0 {
		t.Fatalf("unexpected rejection on chunk: %#v", rejected)
	}
	// 操作者查询元数据。
	queried := sendOperatorFrame(t, svc, opCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeGetPushedScreenshot,
		SessionID: sessionID, CorrelationID: "q1", AfterSequence: 0,
	})
	var statusMsg *protocol.Message
	for i := range queried {
		if queried[i].Type == protocol.TypePushedScreenshot && queried[i].CorrelationID == "q1" {
			statusMsg = &queried[i]
		}
	}
	if statusMsg == nil || statusMsg.Status != "available" || statusMsg.Screenshot == nil ||
		statusMsg.Screenshot.FrameID != frameID || statusMsg.Screenshot.Sequence != 1 ||
		statusMsg.Screenshot.ScreenLeft != -1920 {
		t.Fatalf("unexpected query response: %#v", statusMsg)
	}
	// 操作者从平台内存取图。
	fetched := sendOperatorFrame(t, svc, opCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeFetchPushedScreenshot,
		SessionID: sessionID, RequestID: "fetch-1", CorrelationID: "f1",
	})
	var chunks []byte
	var result *protocol.Message
	for i := range fetched {
		switch fetched[i].Type {
		case protocol.TypePushedScreenshotChunk:
			decoded, err := base64.StdEncoding.DecodeString(fetched[i].Data)
			if err != nil {
				t.Fatalf("chunk base64: %v", err)
			}
			chunks = append(chunks, decoded...)
		case protocol.TypePushedScreenshotResult:
			msg := fetched[i]
			result = &msg
		}
	}
	if result == nil || result.Status != "succeeded" || result.FileSize != int64(len(data)) ||
		result.Screenshot == nil || result.Screenshot.FrameID != frameID {
		t.Fatalf("unexpected fetch result: %#v", result)
	}
	if string(chunks) != string(data) {
		t.Fatalf("fetched bytes mismatch: %q", chunks)
	}
	// 同一帧的 after_sequence 查询先返回 no_new_frame，并向设备发需求提示；
	// 设备确认未变化后才返回 unchanged。
	queryReply := func(correlation string) *protocol.Message {
		msgs := sendOperatorFrame(t, svc, opCaller, link, protocol.Message{
			Version: protocol.Version, Type: protocol.TypeGetPushedScreenshot,
			SessionID: sessionID, CorrelationID: correlation, AfterSequence: 1,
		})
		for i := range msgs {
			if msgs[i].Type == protocol.TypePushedScreenshot && msgs[i].CorrelationID == correlation {
				return &msgs[i]
			}
		}
		return nil
	}
	if first := queryReply("q2"); first == nil || first.Status != "no_new_frame" {
		t.Fatalf("first after_sequence query should be no_new_frame: %#v", first)
	}
	// 设备应已收到 screen_push_hint。
	var sawHint bool
	for _, m := range link.messagesFor(deviceCaller.ConnectionID) {
		if m.Type == protocol.TypeScreenPushHint && m.SessionID == sessionID {
			sawHint = true
		}
	}
	if !sawHint {
		t.Fatal("waiting operator query should send screen_push_hint to device")
	}
	if replies := sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameUnchanged,
		SessionID: sessionID, FrameID: frameID, Sequence: 1,
	}); len(replies) != 0 {
		t.Fatalf("unchanged heartbeat should be accepted: %#v", replies)
	}
	if after := queryReply("q2b"); after == nil || after.Status != "unchanged" {
		t.Fatalf("expected unchanged status after device confirmation, got %#v", after)
	}
	// 关闭会话后缓存立即清空。
	sendOperatorFrame(t, svc, opCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeCloseSession, SessionID: sessionID, CorrelationID: "c1",
	})
	afterClose := sendOperatorFrame(t, svc, opCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeGetPushedScreenshot,
		SessionID: sessionID, CorrelationID: "q3",
	})
	var afterMsg *protocol.Message
	for i := range afterClose {
		if afterClose[i].Type == protocol.TypePushedScreenshot && afterClose[i].CorrelationID == "q3" {
			afterMsg = &afterClose[i]
		}
	}
	if afterMsg == nil || afterMsg.Status != "no_frame" {
		t.Fatalf("closed session frame should be cleared: %#v", afterMsg)
	}
}

func TestScreenshotPushRejectsInvalidAndUnauthorized(t *testing.T) {
	svc, link, deviceCaller, opCaller, sessionID := newScreenshotPushService(t)
	// 操作者不能冒充设备推送。
	replies := sendOperatorFrame(t, svc, opCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameBegin, SessionID: sessionID,
		Screenshot: &protocol.ScreenshotFrame{FrameID: "abcdef012345", Sequence: 1},
	})
	if len(replies) == 0 || replies[0].Type != protocol.TypeScreenFrameRejected || replies[0].Code != "NOT_DEVICE" {
		t.Fatalf("operator push should be rejected: %#v", replies)
	}
	// 设备推送到不存在的会话：拒绝帧，不是致命错误。
	replies = sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameBegin, SessionID: "missing-session",
		Screenshot: &protocol.ScreenshotFrame{FrameID: "abcdef012345", Sequence: 1},
	})
	if len(replies) == 0 || replies[0].Type != protocol.TypeScreenFrameRejected || replies[0].Code != "SESSION_NOT_FOUND" {
		t.Fatalf("unknown session push should be rejected: %#v", replies)
	}
	// 元数据非法（大写 FrameID）。
	replies = sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameBegin, SessionID: sessionID,
		Screenshot: &protocol.ScreenshotFrame{FrameID: "ABCDEF012345", Sequence: 1, Format: "jpeg",
			Width: 10, Height: 10, ScreenWidth: 10, ScreenHeight: 10, SizeBytes: 4,
			SHA256: "0000000000000000000000000000000000000000000000000000000000000000"},
	})
	if len(replies) == 0 || replies[0].Type != protocol.TypeScreenFrameRejected || replies[0].Code != "INVALID_ARGUMENT" {
		t.Fatalf("invalid frame metadata should be rejected: %#v", replies)
	}
	// 校验和错误：拒绝且不产生缓存帧。
	data := []byte("abcdef")
	replies = sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameBegin, SessionID: sessionID,
		Screenshot: &protocol.ScreenshotFrame{FrameID: "abcdef012345", Sequence: 1, Format: "jpeg",
			Width: 10, Height: 10, ScreenWidth: 10, ScreenHeight: 10, SizeBytes: int64(len(data)),
			SHA256: "0000000000000000000000000000000000000000000000000000000000000000"},
	})
	if len(replies) != 0 {
		t.Fatalf("begin should pass before chunk checksum validation: %#v", replies)
	}
	replies = sendDeviceFrame(t, svc, deviceCaller, link, protocol.Message{
		Version: protocol.Version, Type: protocol.TypeScreenFrameChunk, SessionID: sessionID,
		FrameID: "abcdef012345", Sequence: 0, Data: base64.StdEncoding.EncodeToString(data), EOF: true,
	})
	if len(replies) == 0 || replies[0].Type != protocol.TypeScreenFrameRejected || replies[0].Code != "CHECKSUM_MISMATCH" {
		t.Fatalf("checksum mismatch should be rejected: %#v", replies)
	}
	if _, _, err := svc.screenshots.Fetch(sessionID); err != screenshotpush.ErrNoFrame {
		t.Fatalf("corrupt frame must not replace cache: %v", err)
	}
	// 设备断线：半帧被清理。
	if err := svc.screenshots.Begin(deviceCaller.ConnectionID, sessionID, protocol.ScreenshotFrame{
		FrameID: "111111111111", Sequence: 2, Format: "jpeg", Width: 10, Height: 10,
		ScreenWidth: 10, ScreenHeight: 10, SizeBytes: 4,
		SHA256: "0000000000000000000000000000000000000000000000000000000000000000",
	}); err != nil {
		t.Fatal(err)
	}
	svc.Detach(deviceCaller)
	if _, _, staging := svc.screenshots.Stats(); staging != 0 {
		t.Fatalf("staging should be cleaned on disconnect: %d", staging)
	}
	_ = json.Valid // keep import used if edited later
}

func TestScreenshotPushOldDeviceQueryReturnsUnsupportedClient(t *testing.T) {
	svc, link, _, opCaller, sessionID := newScreenshotPushServiceCaps(t, []string{"screen.capture"})
	frame, err := svc.codec.Encode(protocol.Message{
		Version: protocol.Version, Type: protocol.TypeGetPushedScreenshot,
		SessionID: sessionID, CorrelationID: "q-old",
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(opCaller, frame); err != nil {
		t.Fatalf("handle query: %v", err)
	}
	for _, m := range link.messagesFor(opCaller.ConnectionID) {
		if m.Type == protocol.TypeError && m.CorrelationID == "q-old" {
			if m.Code != "UNSUPPORTED_CLIENT" {
				t.Fatalf("old device error code = %q, want UNSUPPORTED_CLIENT", m.Code)
			}
			return
		}
	}
	t.Fatal("expected UNSUPPORTED_CLIENT error for device without screen.push capability")
}

package core

import (
	"encoding/json"
	"io"
	"log/slog"
	"sync"
	"testing"

	"agentremote/internal/platform/config"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/session"
)

type recordingLink struct {
	mu     sync.Mutex
	frames map[string][]protocol.Message
}

func newRecordingLink() *recordingLink {
	return &recordingLink{frames: make(map[string][]protocol.Message)}
}

func (l *recordingLink) Deliver(connectionID string, frame []byte) error {
	var msg protocol.Message
	if err := json.Unmarshal(frame, &msg); err != nil {
		return err
	}
	l.mu.Lock()
	l.frames[connectionID] = append(l.frames[connectionID], msg)
	l.mu.Unlock()
	return nil
}

func (l *recordingLink) Alive(string) bool { return true }

func (l *recordingLink) messagesFor(connectionID string) []protocol.Message {
	l.mu.Lock()
	defer l.mu.Unlock()
	out := make([]protocol.Message, len(l.frames[connectionID]))
	copy(out, l.frames[connectionID])
	return out
}

func newTestServiceWithAutoApprove(t *testing.T, autoApprove bool) (*Service, *recordingLink, *Caller, *Caller) {
	t.Helper()
	cfg := config.Default()
	cfg.Listen = "127.0.0.1:29564"
	cfg.AllowInsecure = true
	cfg.AutoApprove = autoApprove
	cfg.OperatorPassword = "Yiuk29564"
	if err := cfg.Validate(); err != nil {
		t.Fatalf("validate config: %v", err)
	}

	link := newRecordingLink()
	svc := New(cfg, slog.New(slog.NewTextHandler(io.Discard, nil)), link)

	deviceCaller := &Caller{ConnectionID: "dev-conn", RemoteAddr: "127.0.0.1:10001"}
	opCaller := &Caller{ConnectionID: "op-conn", RemoteAddr: "127.0.0.1:10002"}

	for _, c := range []*Caller{deviceCaller, opCaller} {
		frame, err := svc.codec.Encode(protocol.Message{
			Version:          protocol.Version,
			BusinessType:     protocol.BusinessAgentAssist,
			Type:             protocol.TypeAuthenticateOperator,
			IdentityType:     "player",
			OperatorPassword: cfg.OperatorPassword,
		})
		if err != nil {
			t.Fatal(err)
		}
		if err := svc.Handle(c, frame); err != nil {
			t.Fatalf("auth caller %s: %v", c.ConnectionID, err)
		}
	}

	regFrame, err := svc.codec.Encode(protocol.Message{
		Version:           protocol.Version,
		BusinessType:      protocol.BusinessAgentAssist,
		Type:              protocol.TypeRegisterDevice,
		DeviceID:          "123456789",
		DeviceName:        "local-dev",
		Platform:          "windows",
		TemporaryPassword: "0123456789abcdef0123456789abcdef",
		PasswordVersion:   1,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(deviceCaller, regFrame); err != nil {
		t.Fatalf("register device: %v", err)
	}
	return svc, link, deviceCaller, opCaller
}

func TestAutoApproveSessionWithoutPassword(t *testing.T) {
	svc, link, deviceCaller, opCaller := newTestServiceWithAutoApprove(t, true)

	reqFrame, err := svc.codec.Encode(protocol.Message{
		Version:       protocol.Version,
		BusinessType:  protocol.BusinessAgentAssist,
		Type:          protocol.TypeRequestSession,
		CorrelationID: "req-1",
		DeviceID:      "123456789",
		Purpose:       "local mode test",
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(opCaller, reqFrame); err != nil {
		t.Fatalf("request_session: %v", err)
	}

	var created *protocol.Message
	for _, m := range link.messagesFor(opCaller.ConnectionID) {
		if m.Type == protocol.TypeSessionCreated {
			msg := m
			created = &msg
			break
		}
	}
	if created == nil {
		t.Fatal("expected session_created message for operator")
	}
	if created.Status != string(session.StatusApproved) {
		t.Fatalf("created session status = %q, want %q", created.Status, session.StatusApproved)
	}

	var sawStatusApproved bool
	for _, m := range link.messagesFor(deviceCaller.ConnectionID) {
		if m.Type == protocol.TypeSessionRequest {
			t.Fatalf("device should not receive session_request when auto_approve is enabled: %#v", m)
		}
		if m.Type == protocol.TypeSessionStatus && m.Status == string(session.StatusApproved) {
			sawStatusApproved = true
		}
	}
	if !sawStatusApproved {
		t.Fatal("expected device to receive session_status with approved status")
	}
}

func TestAutoApproveStillRejectsWrongTemporaryPassword(t *testing.T) {
	svc, link, deviceCaller, opCaller := newTestServiceWithAutoApprove(t, true)

	reqFrame, err := svc.codec.Encode(protocol.Message{
		Version:           protocol.Version,
		BusinessType:      protocol.BusinessAgentAssist,
		Type:              protocol.TypeRequestSession,
		CorrelationID:     "req-bad-pw",
		DeviceID:          "123456789",
		Purpose:           "wrong password test",
		TemporaryPassword: "wrong-password-should-be-rejected",
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(opCaller, reqFrame); err != nil {
		t.Fatalf("request_session: %v", err)
	}

	var sawError bool
	for _, m := range link.messagesFor(opCaller.ConnectionID) {
		if m.Type == protocol.TypeError && m.CorrelationID == "req-bad-pw" {
			sawError = true
		}
		if m.Type == protocol.TypeSessionCreated {
			t.Fatalf("unexpected session_created when temporary password was wrong: %#v", m)
		}
	}
	if !sawError {
		t.Fatal("expected protocol error for wrong temporary password")
	}
	for _, m := range link.messagesFor(deviceCaller.ConnectionID) {
		if m.Type == protocol.TypeSessionRequest || m.Type == protocol.TypeSessionStatus {
			t.Fatalf("device should not receive session notification on rejected password: %#v", m)
		}
	}
}

func TestRequestSessionAttachesDeviceHardwareInfo(t *testing.T) {
	svc, link, deviceCaller, opCaller := newTestServiceWithAutoApprove(t, true)

	// Refresh device registration with hardware summary (same password, offline first).
	svc.devices.ForceOffline("123456789")
	deviceCaller.Role = RoleOperator
	deviceCaller.DeviceID = ""
	regFrame, err := svc.codec.Encode(protocol.Message{
		Version:           protocol.Version,
		BusinessType:      protocol.BusinessAgentAssist,
		Type:              protocol.TypeRegisterDevice,
		DeviceID:          "123456789",
		DeviceName:        "dev-pc",
		Platform:          "windows",
		TemporaryPassword: "0123456789abcdef0123456789abcdef",
		PasswordVersion:   2,
		OSVersion:         "Windows 11 Pro",
		MemorySize:        "32 GB",
		GPUModel:          "NVIDIA GeForce RTX 4070",
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(deviceCaller, regFrame); err != nil {
		t.Fatalf("re-register device: %v", err)
	}

	reqFrame, err := svc.codec.Encode(protocol.Message{
		Version:       protocol.Version,
		BusinessType:  protocol.BusinessAgentAssist,
		Type:          protocol.TypeRequestSession,
		CorrelationID: "req-hw",
		DeviceID:      "123456789",
		Purpose:       "check hardware info",
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(opCaller, reqFrame); err != nil {
		t.Fatalf("request_session: %v", err)
	}

	var created protocol.Message
	for _, m := range link.messagesFor(opCaller.ConnectionID) {
		if m.Type == protocol.TypeSessionCreated && m.CorrelationID == "req-hw" {
			created = m
		}
	}
	if created.Session == nil {
		t.Fatalf("expected session_created with session payload")
	}
	if created.Session.OSVersion != "Windows 11 Pro" || created.Session.MemorySize != "32 GB" || created.Session.GPUModel != "NVIDIA GeForce RTX 4070" {
		t.Fatalf("unexpected hardware info on session_created: %+v", created.Session)
	}
}

package platformclient_test

import (
	"context"
	"encoding/json"
	"net"
	"strings"
	"sync"
	"testing"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/transport"
)

// b01/T-24 的独立验收测试（Tester 专属）。用受控内存回环平台（非真实平台/设备）。
// 验证客户端把 SESSION_EXPIRED 转成带 request_connection 提示的结构化错误、
// 不自动重放原操作、且非过期错误不被误标。

// pmWaitExpired 轮询 get_session_status 直到会话被 janitor 终态化为 expired。
// 用轮询而不是固定 sleep，尽早返回并避免 CI 抖动导致的偶发超时。
func pmWaitExpired(t *testing.T, backend interface {
	Invoke(context.Context, agenttools.Request) (any, error)
}, sessionID string) {
	t.Helper()
	deadline := time.Now().Add(20 * time.Second)
	for time.Now().Before(deadline) {
		raw, _ := json.Marshal(map[string]any{"session_id": sessionID})
		data, err := backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.GetSessionStatus, Input: raw})
		if err != nil {
			t.Fatalf("get_session_status: %v", err)
		}
		m, _ := data.(map[string]any)
		if status, _ := m["status"].(string); status == protocol.StatusExpired {
			return
		}
		time.Sleep(250 * time.Millisecond)
	}
	t.Fatal("session did not expire before deadline")
}

// TestPMSessionExpiredHintAndNoReplay 验证过期后：
//   - execute_command 返回 SESSION_EXPIRED 且 Hint 提示 request_connection；
//   - 不自动重放/恢复：再次调用同一会话仍是 SESSION_EXPIRED。
func TestPMSessionExpiredHintAndNoReplay(t *testing.T) {
	address := startShortTTLPlatform(t)
	device := dialFakeDevice(t, address)
	device.register("device-1")
	backend := newNativeBackend(t, address)

	session := invoke(t, backend, agenttools.RequestConnection, map[string]any{
		"device_id": "device-1", "purpose": "expire me", "temporary_password": devicePassword,
	}).(map[string]any)
	sessionID, _ := session["session_id"].(string)
	if sessionID == "" {
		t.Fatalf("no session id: %#v", session)
	}
	device.recv(protocol.TypeSessionStatus)

	pmWaitExpired(t, backend, sessionID)

	for attempt := 0; attempt < 2; attempt++ {
		raw, err := json.Marshal(map[string]any{"session_id": sessionID, "command": "whoami"})
		if err != nil {
			t.Fatal(err)
		}
		_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
		toolErr := asToolError(t, err)
		if toolErr.Code != "SESSION_EXPIRED" {
			t.Fatalf("attempt %d: code = %s, want SESSION_EXPIRED", attempt, toolErr.Code)
		}
		if !strings.Contains(toolErr.Hint, "request_connection") {
			t.Fatalf("attempt %d: hint should mention request_connection, got %q", attempt, toolErr.Hint)
		}
	}
}

// TestPMSessionNotFoundNotMislabeled 验证不存在的会话仍是 SESSION_NOT_FOUND，
// 且不带重申请提示（非过期错误不得被误标）。
func TestPMSessionNotFoundNotMislabeled(t *testing.T) {
	address := startShortTTLPlatform(t)
	backend := newNativeBackend(t, address)

	raw, err := json.Marshal(map[string]any{"session_id": "no-such-session", "command": "whoami"})
	if err != nil {
		t.Fatal(err)
	}
	_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
	toolErr := asToolError(t, err)
	if toolErr.Code != "SESSION_NOT_FOUND" {
		t.Fatalf("code = %s, want SESSION_NOT_FOUND", toolErr.Code)
	}
	if toolErr.Hint != "" {
		t.Fatalf("non-expired error must not carry a hint, got %q", toolErr.Hint)
	}
}

// TestPMPermissionDeniedNotMislabeled 验证他人会话被拒是 PERMISSION_DENIED，
// 且不带重申请提示。
func TestPMPermissionDeniedNotMislabeled(t *testing.T) {
	address := startShortTTLPlatform(t)
	device := dialFakeDevice(t, address)
	device.register("device-1")

	owner := newNativeBackend(t, address)
	session := invoke(t, owner, agenttools.RequestConnection, map[string]any{
		"device_id": "device-1", "purpose": "mine", "temporary_password": devicePassword,
	}).(map[string]any)
	sessionID, _ := session["session_id"].(string)
	if sessionID == "" {
		t.Fatalf("no session id: %#v", session)
	}
	device.recv(protocol.TypeSessionStatus)

	intruder := newNativeBackend(t, address)
	raw, err := json.Marshal(map[string]any{"session_id": sessionID, "command": "whoami"})
	if err != nil {
		t.Fatal(err)
	}
	_, err = intruder.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
	toolErr := asToolError(t, err)
	if toolErr.Code != "PERMISSION_DENIED" {
		t.Fatalf("code = %s, want PERMISSION_DENIED", toolErr.Code)
	}
	if toolErr.Hint != "" {
		t.Fatalf("non-expired error must not carry a hint, got %q", toolErr.Hint)
	}
}

// --- 补强：受控 mock 协议服务端精确计数，证明不自动重放、不隐式恢复 ---

// pmCountingMock 是一个最小协议 mock 服务端，精确计数操作端发出的业务帧并回放
// 预置错误码；不转发到任何设备。这是 Tester 测试专用，不改 production 或 Worker harness。
type pmCountingMock struct {
	t     *testing.T
	ln    net.Listener
	ws    *transport.WebSocketListener
	codec protocol.Codec

	mu              sync.Mutex
	executeCommands int
	requestSessions int
	executeCode     string
}

func pmStartCountingMock(t *testing.T, executeCode string) *pmCountingMock {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	ws := transport.ServeWebSocketListener(ln, protocol.DefaultMaxMessageBytes)
	m := &pmCountingMock{
		t: t, ln: ln, ws: ws,
		codec:       protocol.NewCodec(protocol.DefaultMaxMessageBytes),
		executeCode: executeCode,
	}
	go m.serve()
	t.Cleanup(func() { _ = ws.Close() })
	return m
}

func (m *pmCountingMock) addr() string { return "ws://" + m.ln.Addr().String() }

func (m *pmCountingMock) serve() {
	conn, err := m.ws.Accept()
	if err != nil {
		return
	}
	defer conn.Close()
	for {
		_ = conn.SetReadDeadline(time.Now().Add(30 * time.Second))
		data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		msg, err := m.codec.Decode(data)
		if err != nil {
			return
		}
		m.handle(conn, msg)
	}
}

func (m *pmCountingMock) handle(conn transport.Conn, msg protocol.Message) {
	m.mu.Lock()
	switch msg.Type {
	case protocol.TypeExecuteCommand:
		m.executeCommands++
	case protocol.TypeRequestSession:
		m.requestSessions++
	}
	code := m.executeCode
	m.mu.Unlock()

	resp := protocol.Message{Version: protocol.Version, BusinessType: protocol.BusinessAgentAssist, CorrelationID: msg.CorrelationID}
	switch msg.Type {
	case protocol.TypeAuthenticateOperator:
		resp.Type = protocol.TypeAuthenticated
		resp.ConnectionID = "mock-conn"
	case protocol.TypeRequestSession:
		resp.Type = protocol.TypeError
		resp.Code = "INVALID_ARGUMENT"
		resp.Message = "unexpected request_session in counting mock"
	case protocol.TypeExecuteCommand:
		resp.Type = protocol.TypeError
		resp.Code = code
		resp.Message = "mock " + code
	case protocol.TypePing:
		resp.Type = protocol.TypePong
		resp.CorrelationID = ""
	default:
		return
	}
	if data, err := m.codec.Encode(resp); err == nil {
		_ = conn.WriteMessage(data)
	}
}

func (m *pmCountingMock) counts() (executeCommands, requestSessions int) {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.executeCommands, m.requestSessions
}

// TestPMExecuteCommandSendsExactlyOneFrameNoImplicitRecovery 证明每次显式调用
// 只发送 1 个业务请求、SESSION_EXPIRED 不触发隐式 request_connection 恢复。
func TestPMExecuteCommandSendsExactlyOneFrameNoImplicitRecovery(t *testing.T) {
	mock := pmStartCountingMock(t, "SESSION_EXPIRED")
	backend := newNativeBackend(t, mock.addr())

	for attempt := 0; attempt < 2; attempt++ {
		raw, err := json.Marshal(map[string]any{"session_id": "s-expired", "command": "whoami"})
		if err != nil {
			t.Fatal(err)
		}
		_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
		toolErr := asToolError(t, err)
		if toolErr.Code != "SESSION_EXPIRED" {
			t.Fatalf("attempt %d: code = %s, want SESSION_EXPIRED", attempt, toolErr.Code)
		}
		if !strings.Contains(toolErr.Hint, "request_connection") {
			t.Fatalf("attempt %d: hint missing request_connection: %q", attempt, toolErr.Hint)
		}
	}

	exec, req := mock.counts()
	if exec != 2 {
		t.Fatalf("execute_command frames = %d, want 2 (each explicit call sends exactly one)", exec)
	}
	if req != 0 {
		t.Fatalf("request_session frames = %d, want 0 (no implicit request_connection recovery)", req)
	}
}

// TestPMInvalidSessionStateNoExpiryHint 验证 INVALID_SESSION_STATE 不附带过期提示。
func TestPMInvalidSessionStateNoExpiryHint(t *testing.T) {
	mock := pmStartCountingMock(t, "INVALID_SESSION_STATE")
	backend := newNativeBackend(t, mock.addr())

	raw, err := json.Marshal(map[string]any{"session_id": "s-pending", "command": "whoami"})
	if err != nil {
		t.Fatal(err)
	}
	_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
	toolErr := asToolError(t, err)
	if toolErr.Code != "INVALID_SESSION_STATE" {
		t.Fatalf("code = %s, want INVALID_SESSION_STATE", toolErr.Code)
	}
	if toolErr.Hint != "" {
		t.Fatalf("INVALID_SESSION_STATE must not carry the expiry hint, got %q", toolErr.Hint)
	}
}

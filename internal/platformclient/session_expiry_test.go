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

// countingMock 是最小受控协议服务端：认证后对 execute_command 只回执一个固定错误码，
// 精确计数业务帧，不执行任何命令、不转发到设备、不隐式恢复会话。
type countingMock struct {
	ln    net.Listener
	ws    *transport.WebSocketListener
	codec protocol.Codec

	mu              sync.Mutex
	executeCommands int
	requestSessions int
	errCode         string
}

func newCountingMock(t *testing.T, errCode string) *countingMock {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	ws := transport.ServeWebSocketListener(ln, protocol.DefaultMaxMessageBytes)
	m := &countingMock{
		ln: ln, ws: ws,
		codec:   protocol.NewCodec(protocol.DefaultMaxMessageBytes),
		errCode: errCode,
	}
	go m.serve()
	t.Cleanup(func() { _ = m.ws.Close() })
	return m
}

func (m *countingMock) addr() string { return "ws://" + m.ln.Addr().String() }

func (m *countingMock) serve() {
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

func (m *countingMock) handle(conn transport.Conn, msg protocol.Message) {
	m.mu.Lock()
	switch msg.Type {
	case protocol.TypeExecuteCommand:
		m.executeCommands++
	case protocol.TypeRequestSession:
		m.requestSessions++
	}
	errCode := m.errCode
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
		resp.Code = errCode
		resp.Message = "mock " + errCode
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

func (m *countingMock) counts() (executeCommands, requestSessions int) {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.executeCommands, m.requestSessions
}

// 客户端把各错误码正确转成结构化错误并给出对应恢复提示；每次显式调用只发
// 1 个 execute_command 帧，且绝无隐式 request_session 恢复。
func TestExecuteCommandErrorMappingAndNoImplicitRecovery(t *testing.T) {
	cases := []struct {
		errCode          string
		wantHintContains string
	}{
		{"SESSION_EXPIRED", "request_connection"},
		{"SESSION_ORPHANED", "list_sessions and takeover_session"},
		{"INVALID_SESSION_STATE", ""},
		{"SESSION_NOT_FOUND", ""},
		{"PERMISSION_DENIED", ""},
	}
	for _, tc := range cases {
		t.Run(tc.errCode, func(t *testing.T) {
			mock := newCountingMock(t, tc.errCode)
			backend := newNativeBackend(t, mock.addr())

			for attempt := 0; attempt < 2; attempt++ {
				raw, err := json.Marshal(map[string]any{"session_id": "s-1", "command": "whoami"})
				if err != nil {
					t.Fatal(err)
				}
				_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
				toolErr := asToolError(t, err)
				if toolErr.Code != tc.errCode {
					t.Fatalf("attempt %d: code = %s, want %s", attempt, toolErr.Code, tc.errCode)
				}
				if tc.wantHintContains != "" && !strings.Contains(toolErr.Hint, tc.wantHintContains) {
					t.Fatalf("attempt %d: hint = %q, want it to contain %q", attempt, toolErr.Hint, tc.wantHintContains)
				}
				if tc.wantHintContains == "" && toolErr.Hint != "" {
					t.Fatalf("attempt %d: hint = %q, want no hint", attempt, toolErr.Hint)
				}
			}

			execute, requestSession := mock.counts()
			if execute != 2 {
				t.Fatalf("execute_command frames = %d, want 2", execute)
			}
			if requestSession != 0 {
				t.Fatalf("request_session frames = %d, want 0 (no implicit recovery)", requestSession)
			}
		})
	}
}

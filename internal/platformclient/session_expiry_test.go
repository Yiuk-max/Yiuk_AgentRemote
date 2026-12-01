package platformclient_test

import (
	"context"
	"encoding/json"
	"io"
	"log/slog"
	"net"
	"strings"
	"testing"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/config"
	"agentremote/internal/platform/core"
	"agentremote/internal/platform/gateway"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/transport"
)

// startShortTTLPlatform 用最小合法会话 TTL 起一个内存平台，让 janitor 尽快把会话过期。
func startShortTTLPlatform(t *testing.T) string {
	t.Helper()
	cfg := config.Default()
	cfg.Listen = "127.0.0.1:0"
	cfg.AllowInsecure = true
	cfg.OperatorPassword = playerPassword
	cfg.MaxOutputBytes = 1 << 20
	cfg.HeartbeatTimeoutSec = 30
	cfg.SessionTimeoutSec = 10
	cfg.ApprovalTimeoutSec = 10
	if err := cfg.Validate(); err != nil {
		t.Fatal(err)
	}
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	wsListener := transport.ServeWebSocketListener(ln, cfg.MaxFrameBytes)
	logger := slog.New(slog.NewTextHandler(io.Discard, nil))
	gw := gateway.NewWithListener(cfg, logger, wsListener, nil)
	coreSvc := core.New(cfg, logger, gw)
	gw.Bind(coreSvc)
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan struct{})
	go func() { defer close(done); _ = gw.Run(ctx) }()
	go func() { _ = coreSvc.Run(ctx) }()
	t.Cleanup(func() { cancel(); gw.Close(); <-done })
	return "ws://" + ln.Addr().String()
}

// TestSessionExpiredErrorCarriesRequestConnectionHint 验证客户端把 SESSION_EXPIRED
// 转成带 request_connection 提示的结构化错误，且不把其它错误误标成过期。
func TestSessionExpiredErrorCarriesRequestConnectionHint(t *testing.T) {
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

	// 等 janitor 把会话终态化为 expired。
	time.Sleep(12 * time.Second)

	raw, err := json.Marshal(map[string]any{"session_id": sessionID, "command": "whoami"})
	if err != nil {
		t.Fatal(err)
	}
	_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
	toolErr := asToolError(t, err)
	if toolErr.Code != "SESSION_EXPIRED" {
		t.Fatalf("code = %s, want SESSION_EXPIRED", toolErr.Code)
	}
	if !strings.Contains(toolErr.Hint, "request_connection") {
		t.Fatalf("hint should mention request_connection, got %q", toolErr.Hint)
	}

	// 非过期错误不能被误标：不存在的会话仍是 SESSION_NOT_FOUND，且不带重申请提示。
	raw, err = json.Marshal(map[string]any{"session_id": "no-such-session", "command": "whoami"})
	if err != nil {
		t.Fatal(err)
	}
	_, err = backend.Invoke(context.Background(), agenttools.Request{Name: agenttools.ExecuteCommand, Input: raw})
	notExpired := asToolError(t, err)
	if notExpired.Code != "SESSION_NOT_FOUND" {
		t.Fatalf("missing session code = %s, want SESSION_NOT_FOUND", notExpired.Code)
	}
	if notExpired.Hint != "" {
		t.Fatalf("non-expired error must not carry a hint, got %q", notExpired.Hint)
	}
}

package platformclient_test

import (
	"context"
	"encoding/json"
	"strings"
	"testing"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/protocol"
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

package platformclient_test

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platformclient"
)

type savedCredentialFile struct {
	Devices map[string]string `json:"devices"`
}

func readSavedPasswords(t *testing.T, path string) map[string]string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		return map[string]string{}
	}
	var file savedCredentialFile
	if err := json.Unmarshal(data, &file); err != nil {
		t.Fatalf("parse %s: %v", path, err)
	}
	if file.Devices == nil {
		return map[string]string{}
	}
	return file.Devices
}

func newCredentialClient(t *testing.T, address, storePath string) *platformclient.Client {
	t.Helper()
	backend, err := platformclient.New(platformclient.Config{
		Address: address, OperatorPassword: playerPassword, AllowPlaintext: true,
		TimeoutSeconds: 5, CredentialStorePath: storePath,
	})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = backend.Close() })
	return backend
}

// 第一次不带密码 → 审批；批准返回的临时密码自动落盘；模拟 MCP 重启后
// 不带密码申请会话应自动带上已保存密码，直接 approved。
func TestCredentialStoreAutoAttachesAndPersistsApprovedPassword(t *testing.T) {
	address := startPlatform(t)
	device := dialFakeDevice(t, address)
	device.register("device-cred")

	storePath := filepath.Join(t.TempDir(), "device-passwords.json")
	backend := newCredentialClient(t, address, storePath)

	first := invoke(t, backend, agenttools.RequestConnection, map[string]any{
		"device_id": "device-cred", "purpose": "first connection",
	}).(map[string]any)
	sessionID, _ := first["session_id"].(string)
	if sessionID == "" || first["status"] != protocol.StatusPendingApproval {
		t.Fatalf("first request should need approval: %#v", first)
	}
	device.recv(protocol.TypeSessionRequest)

	device.send(protocol.Message{
		Type: protocol.TypeApproveSession, SessionID: sessionID, TemporaryPassword: devicePassword,
	})
	device.recv(protocol.TypeSessionStatus)

	status := invoke(t, backend, agenttools.GetSessionStatus, map[string]any{
		"session_id": sessionID, "wait_seconds": 3,
	}).(map[string]any)
	if status["status"] != protocol.StatusApproved || status["temporary_password"] != devicePassword {
		t.Fatalf("unexpected approved status: %#v", status)
	}
	if saved := readSavedPasswords(t, storePath); saved["device-cred"] != devicePassword {
		t.Fatalf("approved temporary password was not saved: %#v", saved)
	}

	// 新客户端实例模拟 MCP 进程重启，仍然不传 temporary_password。
	restarted := newCredentialClient(t, address, storePath)
	second := invoke(t, restarted, agenttools.RequestConnection, map[string]any{
		"device_id": "device-cred", "purpose": "reconnect after restart",
	}).(map[string]any)
	if second["status"] != protocol.StatusApproved {
		t.Fatalf("stored password should be auto-attached and approve directly: %#v", second)
	}
}

// 本地保存的密码已被设备轮换（服务端返回 BAD_TEMPORARY_PASSWORD）时，
// 应清掉旧缓存并自动回退为无密码审批申请，批准后保存新密码。
func TestCredentialStoreStalePasswordFallsBackToApproval(t *testing.T) {
	address := startPlatform(t)
	device := dialFakeDevice(t, address)
	device.register("device-stale")

	storePath := filepath.Join(t.TempDir(), "device-passwords.json")
	stalePassword := strings.Repeat("f", 32)
	raw, _ := json.Marshal(savedCredentialFile{Devices: map[string]string{"device-stale": stalePassword}})
	if err := os.WriteFile(storePath, raw, 0o600); err != nil {
		t.Fatal(err)
	}

	backend := newCredentialClient(t, address, storePath)

	// 调用方不传密码；MCP 自动带上已过期的缓存密码，被拒后回退到审批。
	first := invoke(t, backend, agenttools.RequestConnection, map[string]any{
		"device_id": "device-stale", "purpose": "connection with stale saved password",
	}).(map[string]any)
	sessionID, _ := first["session_id"].(string)
	if sessionID == "" || first["status"] != protocol.StatusPendingApproval {
		t.Fatalf("stale stored password should fall back to pending approval: %#v", first)
	}
	if saved := readSavedPasswords(t, storePath); saved["device-stale"] != "" {
		t.Fatalf("stale password should be cleared from store: %#v", saved)
	}
	device.recv(protocol.TypeSessionRequest)

	device.send(protocol.Message{
		Type: protocol.TypeApproveSession, SessionID: sessionID, TemporaryPassword: devicePassword,
	})
	device.recv(protocol.TypeSessionStatus)

	status := invoke(t, backend, agenttools.GetSessionStatus, map[string]any{
		"session_id": sessionID, "wait_seconds": 3,
	}).(map[string]any)
	if status["status"] != protocol.StatusApproved || status["temporary_password"] != devicePassword {
		t.Fatalf("unexpected approved status: %#v", status)
	}
	if saved := readSavedPasswords(t, storePath); saved["device-stale"] != devicePassword {
		t.Fatalf("new password should replace stale entry: %#v", saved)
	}

	second := invoke(t, backend, agenttools.RequestConnection, map[string]any{
		"device_id": "device-stale", "purpose": "reconnect with refreshed password",
	}).(map[string]any)
	if second["status"] != protocol.StatusApproved {
		t.Fatalf("refreshed password should approve directly: %#v", second)
	}
}

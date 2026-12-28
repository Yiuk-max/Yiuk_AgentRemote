package platformclient

import (
	"testing"

	"agentremote/internal/platform/protocol"
)

func TestSessionToolResultPrunesUnnecessaryFieldsAndIncludesHardwareInfo(t *testing.T) {
	msg := protocol.Message{
		Type:              protocol.TypeSessionStatus,
		TemporaryPassword: "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567",
		Session: &protocol.SessionInfo{
			SessionID:      "sess-1",
			DeviceID:       "123456789",
			Operator:       "op-name",
			OperatorDevice: "127.0.0.1:12345",
			Purpose:        "debug",
			Status:         protocol.StatusApproved,
			CreatedAt:      1700000000,
			ExpiresAt:      1700003600,
			CloseReason:    "",
			OSVersion:      "Windows 11 Pro",
			MemorySize:     "32 GB",
			GPUModel:       "NVIDIA GeForce RTX 4070",
		},
	}

	got := sessionToolResult(msg)

	for _, removed := range []string{"operator", "operator_device", "purpose", "created_at", "close_reason"} {
		if _, exists := got[removed]; exists {
			t.Fatalf("expected field %q to be omitted, got %#v", removed, got)
		}
	}
	if got["session_id"] != "sess-1" || got["device_id"] != "123456789" || got["status"] != protocol.StatusApproved {
		t.Fatalf("missing core session fields: %#v", got)
	}
	if got["expires_at"] != int64(1700003600) {
		t.Fatalf("unexpected expires_at: %#v", got["expires_at"])
	}
	if got["temporary_password"] != "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567" {
		t.Fatalf("unexpected temporary_password: %#v", got["temporary_password"])
	}
	if got["os_version"] != "Windows 11 Pro" || got["memory_size"] != "32 GB" || got["gpu_model"] != "NVIDIA GeForce RTX 4070" {
		t.Fatalf("unexpected hardware info: %#v", got)
	}
}

func TestSessionToolResultAllowsMissingHardwareInfoAndIncludesCloseReason(t *testing.T) {
	msg := protocol.Message{
		Type: protocol.TypeSessionStatus,
		Session: &protocol.SessionInfo{
			SessionID:   "sess-2",
			DeviceID:    "123456789",
			Status:      protocol.StatusClosed,
			CloseReason: "closed_by_operator",
		},
	}

	got := sessionToolResult(msg)

	for _, absent := range []string{"expires_at", "os_version", "memory_size", "gpu_model", "temporary_password"} {
		if _, exists := got[absent]; exists {
			t.Fatalf("expected optional field %q to be omitted, got %#v", absent, got)
		}
	}
	if got["close_reason"] != "closed_by_operator" {
		t.Fatalf("expected close_reason to be present when non-empty, got %#v", got["close_reason"])
	}
}

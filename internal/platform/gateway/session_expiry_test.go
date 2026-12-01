package gateway_test

import (
	"encoding/json"
	"testing"
	"time"

	"agentremote/internal/platform/config"
	"agentremote/internal/platform/protocol"
)

// waitSessionExpired 轮询会话状态，直到 janitor 把会话终态化为 expired。
// 直接用固定等待也行，但轮询能尽早返回，也避免 CI 抖动导致的偶发超时。
func waitSessionExpired(t *testing.T, operator *testClient, sessionID string) {
	t.Helper()
	deadline := time.Now().Add(20 * time.Second)
	for time.Now().Before(deadline) {
		operator.send(protocol.Message{Type: protocol.TypeSessionStatus, SessionID: sessionID, CorrelationID: "poll-expiry"})
		status := operator.recvWhere(protocol.TypeSessionStatus, func(m protocol.Message) bool {
			return m.CorrelationID == "poll-expiry"
		})
		if status.Status == protocol.StatusExpired {
			return
		}
		time.Sleep(250 * time.Millisecond)
	}
	t.Fatal("session did not expire before deadline")
}

// 同一所有者使用过期会话时，在 janitor 清理前后都稳定得到 SESSION_EXPIRED；
// execute_command / execute_native / upload / download 四类操作都被拒绝，
// 设备侧没有任何业务转发。
func TestExpiredSessionRejectsOperationsWithoutForwarding(t *testing.T) {
	address, _ := startServer(t, func(cfg *config.Config) {
		cfg.SessionTimeoutSec = 10
		cfg.ApprovalTimeoutSec = 10
	})
	device := dialClient(t, address)
	device.auth(testOperatorPassword)
	device.register("device-expiry", testDevicePassword)

	operator := dialClient(t, address)
	operator.auth(testOperatorPassword)
	operator.send(protocol.Message{
		Type: protocol.TypeRequestSession, DeviceID: "device-expiry", TemporaryPassword: testDevicePassword,
		Purpose: "expire me", Permissions: []string{"execute_command"},
	})
	created := operator.recv(protocol.TypeSessionCreated)
	if created.Status != protocol.StatusApproved {
		t.Fatalf("direct status = %s, want approved", created.Status)
	}
	sessionID := created.SessionID
	device.recv(protocol.TypeSessionStatus)

	// janitor 终态化后，设备会先收到 close_session，再收到 status 通知。
	waitSessionExpired(t, operator, sessionID)
	device.recv(protocol.TypeCloseSession)
	device.recv(protocol.TypeSessionStatus)

	attempts := []protocol.Message{
		{Type: protocol.TypeExecuteCommand, SessionID: sessionID, RequestID: "cmd", Command: "whoami"},
		{Type: protocol.TypeExecuteNative, SessionID: sessionID, RequestID: "native", Operation: "input.move", Arguments: json.RawMessage(`{}`)},
		{Type: protocol.TypeDownloadFile, SessionID: sessionID, RequestID: "dl", RemotePath: "C:\\x.txt"},
		{Type: protocol.TypeUploadFile, SessionID: sessionID, RequestID: "ul", RemotePath: "C:\\y.txt", FileName: "y.txt", FileSHA256: "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", FileSize: 1},
	}
	for _, message := range attempts {
		operator.send(message)
		errMsg := operator.recv(protocol.TypeError)
		if errMsg.Code != "SESSION_EXPIRED" {
			t.Fatalf("%s code = %s, want SESSION_EXPIRED", message.Type, errMsg.Code)
		}
	}
	device.expectNone(150 * time.Millisecond)
}

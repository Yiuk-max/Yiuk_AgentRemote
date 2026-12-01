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

// 重连后旧会话 → SESSION_ORPHANED，以及真正的跨操作者（持有者仍在线）→ PERMISSION_DENIED。
// 孤儿状态用 ForgetConnection 复现「socket 已断开、Detach 还没收敛会话」的窗口：
// 会话仍是 approved/active，但持有它的连接已不在网关连接表里。
func TestOrphanedSessionReconnectAndCrossOperator(t *testing.T) {
	address, gw := startServer(t, nil)
	device := dialClient(t, address)
	device.auth(testOperatorPassword)
	device.register("device-orphan", testDevicePassword)

	// 记下操作者连接进入之前的连接集合，用来在之后反推出操作者的连接 ID。
	before := map[string]bool{}
	for _, id := range gw.ConnectionIDs() {
		before[id] = true
	}

	operator1 := dialClient(t, address)
	operator1.auth(testOperatorPassword)
	operator1.send(protocol.Message{
		Type: protocol.TypeRequestSession, DeviceID: "device-orphan", TemporaryPassword: testDevicePassword,
		Purpose: "orphan me", Permissions: []string{"execute_command"},
	})
	created := operator1.recv(protocol.TypeSessionCreated)
	if created.Status != protocol.StatusApproved {
		t.Fatalf("direct status = %s, want approved", created.Status)
	}
	sessionID := created.SessionID
	device.recv(protocol.TypeSessionStatus)

	var ownerConn string
	for _, id := range gw.ConnectionIDs() {
		if !before[id] {
			ownerConn = id
		}
	}
	if ownerConn == "" {
		t.Fatal("operator connection not found in the gateway table")
	}

	// 分支 1：持有者仍在线 → 真正的跨操作者访问，保持 PERMISSION_DENIED。
	operator2 := dialClient(t, address)
	operator2.auth(testOperatorPassword)
	operator2.send(protocol.Message{Type: protocol.TypeExecuteCommand, SessionID: sessionID, RequestID: "steal", Command: "whoami"})
	if errMsg := operator2.recv(protocol.TypeError); errMsg.Code != "PERMISSION_DENIED" {
		t.Fatalf("cross-operator code = %s, want PERMISSION_DENIED", errMsg.Code)
	}

	// 分支 2：旧连接离开连接表但会话仍是 approved/active → SESSION_ORPHANED。
	gw.ForgetConnection(ownerConn)
	operator2.send(protocol.Message{Type: protocol.TypeExecuteCommand, SessionID: sessionID, RequestID: "orphan", Command: "whoami"})
	orphan := operator2.recv(protocol.TypeError)
	if orphan.Code != "SESSION_ORPHANED" {
		t.Fatalf("orphan code = %s, want SESSION_ORPHANED", orphan.Code)
	}
	device.expectNone(150 * time.Millisecond)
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

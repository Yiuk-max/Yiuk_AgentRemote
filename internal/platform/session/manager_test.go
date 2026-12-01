package session

import (
	"errors"
	"fmt"
	"testing"
	"time"
)

func newTestManager(now *time.Time) *Manager {
	return newManager(4, 2, 10*time.Minute, 2*time.Minute, func() time.Time { return *now })
}

// 批准即全权：未指定权限的会话必须同时获得执行 / 读 / 写三项能力。
// 设备端（Qt）会独立校验 read_file / write_file，所以这里不能只是“不拦”，而必须真的有。
func TestSessionWithoutRequestedPermissionsGrantsAll(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)

	sessionRecord, err := m.Create("all", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", PasswordVerified: true,
	})
	if err != nil {
		t.Fatal(err)
	}
	for _, permission := range []string{PermissionExecuteCommand, PermissionReadFile, PermissionWriteFile} {
		if !sessionRecord.HasPermission(permission) {
			t.Fatalf("session missing default permission %q: %v", permission, sessionRecord.PermissionList())
		}
		if _, err := m.Authorize("all", "op1", permission); err != nil {
			t.Fatalf("authorize %q: %v", permission, err)
		}
	}

	// 显式请求部分权限仍然被尊重（兼容旧客户端与旧会话）。
	limited, err := m.Create("limited", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	})
	if err != nil {
		t.Fatal(err)
	}
	if limited.HasPermission(PermissionReadFile) {
		t.Fatal("explicit permission list should not be widened")
	}
}

func TestDirectAndApprovalSessionLifecycle(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)

	direct, err := m.Create("direct", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	})
	if err != nil {
		t.Fatal(err)
	}
	if direct.Status != StatusApproved {
		t.Fatalf("direct status = %s, want approved", direct.Status)
	}
	if _, err := m.Authorize("direct", "op1", PermissionExecuteCommand); err != nil {
		t.Fatalf("direct session should authorize: %v", err)
	}

	pending, err := m.Create("pending", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op2", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: false,
	})
	if err != nil {
		t.Fatal(err)
	}
	if pending.Status != StatusPendingApproval {
		t.Fatalf("pending status = %s, want pending_approval", pending.Status)
	}
	if _, err := m.Authorize("pending", "op2", PermissionExecuteCommand); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("pending authorize got %v, want ErrInvalidState", err)
	}
	if _, err := m.Approve("pending", "wrong-device", ""); !errors.Is(err, ErrNotOwner) {
		t.Fatalf("wrong approver got %v, want ErrNotOwner", err)
	}
	approved, err := m.Approve("pending", "dev1", "")
	if err != nil {
		t.Fatal(err)
	}
	if approved.Status != StatusApproved {
		t.Fatalf("approved status = %s", approved.Status)
	}
	if _, err := m.Approve("pending", "dev1", ""); err != nil {
		t.Fatalf("approve should be idempotent: %v", err)
	}
	active, err := m.Activate("pending", "op2")
	if err != nil {
		t.Fatal(err)
	}
	if active.Status != StatusActive {
		t.Fatalf("active status = %s", active.Status)
	}
	closed, err := m.Close("pending", "done")
	if err != nil {
		t.Fatal(err)
	}
	if closed.Status != StatusClosed {
		t.Fatalf("closed status = %s", closed.Status)
	}
	if _, err := m.Close("pending", "again"); err != nil {
		t.Fatalf("close should be idempotent: %v", err)
	}
}

func TestAuthorizeBindsOperatorPermissionAndExpiry(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.Authorize("s", "op2", PermissionExecuteCommand); !errors.Is(err, ErrNotOwner) {
		t.Fatalf("wrong operator got %v, want ErrNotOwner", err)
	}
	if _, err := m.Authorize("s", "op1", "admin"); !errors.Is(err, ErrNoPermission) {
		t.Fatalf("wrong permission got %v, want ErrNoPermission", err)
	}
	now = now.Add(11 * time.Minute)
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("expired got %v, want ErrExpired", err)
	}
	expired := m.Expire()
	if len(expired) != 1 || expired[0].Status != StatusExpired {
		t.Fatalf("unexpected expired sessions: %#v", expired)
	}
}

func TestLimitsInterruptAndRevoke(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	for i, id := range []string{"a", "b"} {
		if _, err := m.Create(id, CreateRequest{
			DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
			Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
		}); err != nil {
			t.Fatalf("create %d: %v", i, err)
		}
	}
	if _, err := m.Create("c", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); !errors.Is(err, ErrSessionLimit) {
		t.Fatalf("got %v, want ErrSessionLimit", err)
	}
	interrupted := m.InterruptByOperator("op1", "operator_disconnected")
	if len(interrupted) != 2 {
		t.Fatalf("interrupted %d sessions, want 2", len(interrupted))
	}
	for _, s := range interrupted {
		if s.Status != StatusInterrupted {
			t.Fatalf("status = %s, want interrupted", s.Status)
		}
	}
	if len(m.InterruptByOperator("op1", "again")) != 0 {
		t.Fatal("terminal sessions must not be interrupted twice")
	}
}

func TestRejectAndRevoke(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("p", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: false,
	}); err != nil {
		t.Fatal(err)
	}
	rejected, err := m.Reject("p", "dev1", "no")
	if err != nil {
		t.Fatal(err)
	}
	if rejected.Status != StatusRejected {
		t.Fatalf("status = %s", rejected.Status)
	}
	if _, err := m.Authorize("p", "op1", PermissionExecuteCommand); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("rejected authorize got %v", err)
	}
}

func TestApproveAndRejectRejectExpiredPendingSession(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("p1", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: false,
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.Create("p2", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: false,
	}); err != nil {
		t.Fatal(err)
	}
	now = now.Add(3 * time.Minute)
	if _, err := m.Approve("p1", "dev1", ""); !errors.Is(err, ErrExpired) {
		t.Fatalf("approve expired got %v, want ErrExpired", err)
	}
	if s, ok := m.Get("p1"); !ok || s.Status != StatusExpired {
		t.Fatalf("expired session state: %#v", s)
	}
	if _, err := m.Reject("p2", "dev1", "no"); !errors.Is(err, ErrExpired) {
		t.Fatalf("reject expired got %v, want ErrExpired", err)
	}
}

// 配额只数「还没结束」的会话：终态记录会留着供查询，但不能把配额吃光。
// 旧实现数的是 len(sessions)，创建满 max_sessions 次之后就再也开不了会话。
func TestSessionQuotaCountsOnlyOpenSessions(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newManager(2, 8, 10*time.Minute, 2*time.Minute, func() time.Time { return now })

	create := func(id string) error {
		_, err := m.Create(id, CreateRequest{
			DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
			Purpose: "help", PasswordVerified: true,
		})
		return err
	}

	// 连开连关 5 次：终态记录留在内存里，但配额不该被它们占住。
	for i := 0; i < 5; i++ {
		id := fmt.Sprintf("s%d", i)
		if err := create(id); err != nil {
			t.Fatalf("create %s: %v", id, err)
		}
		if _, err := m.Close(id, "done"); err != nil {
			t.Fatalf("close %s: %v", id, err)
		}
	}

	// 并发配额本身仍然有效：同时开 2 个可以，第 3 个必须被拦。
	if err := create("open1"); err != nil {
		t.Fatalf("create open1: %v", err)
	}
	if err := create("open2"); err != nil {
		t.Fatalf("create open2: %v", err)
	}
	if err := create("open3"); !errors.Is(err, ErrSessionLimit) {
		t.Fatalf("third concurrent session got %v, want ErrSessionLimit", err)
	}
}

// 批准的临时密码与 approved 状态一起写入，任何看到 approved 的一方也能看到它；
// 会话进入终态后清空，避免记录继续携带凭据。
func TestApproveRecordsOperatorPassword(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("p", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", PasswordVerified: false,
	}); err != nil {
		t.Fatal(err)
	}

	approved, err := m.Approve("p", "dev1", "0123456789abcdef0123456789abcdef")
	if err != nil {
		t.Fatal(err)
	}
	if approved.Status != StatusApproved || approved.OperatorPassword == "" {
		t.Fatalf("approve must record the password together with the status: %#v", approved)
	}

	// 幂等重放：设备再批准一次时带上新密码也能更新。
	if _, err := m.Approve("p", "dev1", "ffffffffffffffffffffffffffffffff"); err != nil {
		t.Fatal(err)
	}
	stored, _ := m.Get("p")
	if stored.OperatorPassword != "ffffffffffffffffffffffffffffffff" {
		t.Fatalf("replayed approve should refresh the password, got %q", stored.OperatorPassword)
	}

	// 关闭之后不再携带。
	if _, err := m.Close("p", "done"); err != nil {
		t.Fatal(err)
	}
	closed, _ := m.Get("p")
	if closed.OperatorPassword != "" {
		t.Fatalf("closed session must clear the password, got %q", closed.OperatorPassword)
	}
}

// 过期会话对本人在 janitor 清理前后都稳定返回 ErrExpired，而不是 ErrInvalidState：
// 操作者需要知道重新 request_connection，而不是把错误误判成“状态不对”。
func TestAuthorizeExpiredSessionConsistentAcrossExpire(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	// TTL 之前授权正常。
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); err != nil {
		t.Fatalf("before TTL: %v", err)
	}
	// 等于 TTL 的边界即过期（未到 Expire() 之前仍是 approved 状态）。
	now = now.Add(10 * time.Minute)
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("at TTL got %v, want ErrExpired", err)
	}
	expired := m.Expire()
	if len(expired) != 1 || expired[0].Status != StatusExpired {
		t.Fatalf("unexpected expired sessions: %#v", expired)
	}
	// Expire() 之后（StatusExpired）以及重复调用结果一致。
	for i := 0; i < 2; i++ {
		if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
			t.Fatalf("after expire (call %d) got %v, want ErrExpired", i, err)
		}
	}
}

// 所有权检查保持在最先：过期会话对其他操作者仍 ErrNotOwner，不泄露状态、不恢复授权。
func TestAuthorizeExpiredSessionOwnershipAndMissing(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	now = now.Add(11 * time.Minute)
	m.Expire()
	if _, err := m.Authorize("s", "op2", PermissionExecuteCommand); !errors.Is(err, ErrNotOwner) {
		t.Fatalf("wrong owner on expired got %v, want ErrNotOwner", err)
	}
	if _, err := m.Authorize("missing", "op1", PermissionExecuteCommand); !errors.Is(err, ErrNotFound) {
		t.Fatalf("missing got %v, want ErrNotFound", err)
	}
}

// 权限不足仍需先判定为有效会话；过期与无权限是两回事，不能混成 expired。
func TestAuthorizeValidSessionMissingPermission(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.Authorize("s", "op1", PermissionReadFile); !errors.Is(err, ErrNoPermission) {
		t.Fatalf("missing permission got %v, want ErrNoPermission", err)
	}
}

// pending/rejected/closed/interrupted 保持 ErrInvalidState，不因 ExpiresAt 已过去而统称 expired。
func TestAuthorizeTerminalAndPendingStatesStayInvalidState(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)

	mustCreate := func(id string, passwordVerified bool) {
		t.Helper()
		if _, err := m.Create(id, CreateRequest{
			DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
			Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: passwordVerified,
		}); err != nil {
			t.Fatal(err)
		}
	}

	mustCreate("pending", false)
	mustCreate("rej", false)
	if _, err := m.Reject("rej", "dev1", "no"); err != nil {
		t.Fatal(err)
	}
	mustCreate("closed", true)
	if _, err := m.Close("closed", "done"); err != nil {
		t.Fatal(err)
	}
	// interrupted 放独立设备，避免 InterruptByDevice 扫到同设备其它会话。
	if _, err := m.Create("intr", CreateRequest{
		DeviceID: "d2", OperatorConnectionID: "op1", DeviceConnectionID: "dev2",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	m.InterruptByDevice("d2", "device_disconnected")

	now = now.Add(11 * time.Minute)
	for _, id := range []string{"pending", "rej", "closed", "intr"} {
		if _, err := m.Authorize(id, "op1", PermissionExecuteCommand); !errors.Is(err, ErrInvalidState) {
			t.Fatalf("%s authorize got %v, want ErrInvalidState", id, err)
		}
	}
}

// Expire 仍返回待清理会话，保留 close_reason=expired 并清除凭据；授权错误不能吞掉清理。
func TestExpireClearsOperatorPasswordAndSetsCloseReason(t *testing.T) {
	now := time.Unix(1000, 0)
	m := newTestManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", PasswordVerified: false,
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := m.Approve("s", "dev1", "0123456789abcdef0123456789abcdef"); err != nil {
		t.Fatal(err)
	}
	now = now.Add(11 * time.Minute)
	expired := m.Expire()
	if len(expired) != 1 {
		t.Fatalf("Expire returned %d sessions, want 1", len(expired))
	}
	record := expired[0]
	if record.Status != StatusExpired || record.CloseReason != "expired" || record.ClosedAt.IsZero() {
		t.Fatalf("unexpected expired record: %#v", record)
	}
	if record.OperatorPassword != "" {
		t.Fatalf("expired session must clear the password, got %q", record.OperatorPassword)
	}
	// 终态后 Expire 不再重复返回；授权返回 ErrExpired 不影响清理收敛。
	if again := m.Expire(); len(again) != 0 {
		t.Fatalf("second Expire returned %d sessions, want 0", len(again))
	}
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("authorize after expire got %v, want ErrExpired", err)
	}
}

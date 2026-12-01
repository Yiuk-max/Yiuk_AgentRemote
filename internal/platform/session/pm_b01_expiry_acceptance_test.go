package session

import (
	"errors"
	"testing"
	"time"
)

// b01/T-24 的独立验收测试（Tester 专属）。全部使用假时钟与内存状态机，无真实设备。
// 验证 Authorize 对过期会话的语义：TTL 边界、wrong-owner 优先、终态语义不变、
// Authorize 不抢先终态化、Expire 仍返回并清理凭据。

// pmManager 用可控假时钟构造 Manager；now 由调用方推进。
func pmManager(now *time.Time) *Manager {
	return newManager(4, 2, 10*time.Minute, 2*time.Minute, func() time.Time { return *now })
}

// --- A1：TTL 边界与 Expire 前后稳定 ---

func TestPMAuthorizeExpiredTTLBoundaryAndConsistency(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)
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
	// 等于 TTL：边界即过期（仍未 Expire，状态仍是 approved）。
	now = now.Add(10 * time.Minute)
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("at TTL got %v, want ErrExpired", err)
	}
	// 之后（TTL 已过但未 Expire）。
	now = now.Add(time.Minute)
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("after TTL got %v, want ErrExpired", err)
	}

	// Expire() 之后（StatusExpired）以及重复调用结果一致。
	if expired := m.Expire(); len(expired) != 1 || expired[0].Status != StatusExpired {
		t.Fatalf("Expire returned %#v, want 1 expired session", expired)
	}
	for i := 0; i < 2; i++ {
		if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
			t.Fatalf("after expire (call %d) got %v, want ErrExpired", i, err)
		}
	}
}

// --- A2：wrong-owner 最先、unknown、其它终态、权限不足语义不变 ---

func TestPMAuthorizeExpiredOwnershipCheckedFirst(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	now = now.Add(11 * time.Minute)
	m.Expire()

	// 过期会话对其他操作者仍 ErrNotOwner（不泄露过期状态、不恢复授权）。
	if _, err := m.Authorize("s", "op2", PermissionExecuteCommand); !errors.Is(err, ErrNotOwner) {
		t.Fatalf("wrong owner on expired got %v, want ErrNotOwner", err)
	}
	if _, err := m.Authorize("missing", "op1", PermissionExecuteCommand); !errors.Is(err, ErrNotFound) {
		t.Fatalf("missing got %v, want ErrNotFound", err)
	}
}

func TestPMAuthorizeTerminalStatesStayInvalidState(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)

	create := func(id string, passwordVerified bool) {
		t.Helper()
		if _, err := m.Create(id, CreateRequest{
			DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
			Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: passwordVerified,
		}); err != nil {
			t.Fatal(err)
		}
	}
	create("pending", false)
	create("rej", false)
	if _, err := m.Reject("rej", "dev1", "no"); err != nil {
		t.Fatal(err)
	}
	create("closed", true)
	if _, err := m.Close("closed", "done"); err != nil {
		t.Fatal(err)
	}
	// interrupted 独立设备，避免 InterruptByDevice 扫到同设备其它会话。
	if _, err := m.Create("intr", CreateRequest{
		DeviceID: "d2", OperatorConnectionID: "op1", DeviceConnectionID: "dev2",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	m.InterruptByDevice("d2", "device_disconnected")

	// 即使 ExpiresAt 已过去，这些状态仍 ErrInvalidState，不统称 expired。
	now = now.Add(11 * time.Minute)
	for _, id := range []string{"pending", "rej", "closed", "intr"} {
		if _, err := m.Authorize(id, "op1", PermissionExecuteCommand); !errors.Is(err, ErrInvalidState) {
			t.Fatalf("%s authorize got %v, want ErrInvalidState", id, err)
		}
	}
}

func TestPMAuthorizeValidSessionMissingPermission(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	// 会话未过期、权限不足：仍是 ErrNoPermission，不是 ErrExpired。
	if _, err := m.Authorize("s", "op1", PermissionReadFile); !errors.Is(err, ErrNoPermission) {
		t.Fatalf("missing permission got %v, want ErrNoPermission", err)
	}
}

// --- A3：Authorize 不抢先终态化，Expire 仍返回并清凭据 ---

func TestPMAuthorizeDoesNotTerminalizeAndExpireStillCleans(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)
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
	// 授权返回过期错误，但不得抢先终态化：状态仍是 approved，凭据仍未清除。
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("authorize got %v, want ErrExpired", err)
	}
	record, ok := m.Get("s")
	if !ok {
		t.Fatal("session missing after authorize error")
	}
	if record.Status != StatusApproved {
		t.Fatalf("Authorize must not pre-terminalize: status = %s, want approved", record.Status)
	}
	if record.OperatorPassword == "" {
		t.Fatal("Authorize must not clear OperatorPassword; janitor owns credential cleanup")
	}

	// janitor 路径仍能拿到并清理该会话。
	expired := m.Expire()
	if len(expired) != 1 {
		t.Fatalf("Expire returned %d sessions, want 1 (janitor cleanup must not be swallowed)", len(expired))
	}
	got := expired[0]
	if got.Status != StatusExpired || got.CloseReason != "expired" || got.ClosedAt.IsZero() {
		t.Fatalf("unexpected expired record: %#v", got)
	}
	if got.OperatorPassword != "" {
		t.Fatalf("expired session must clear password, got %q", got.OperatorPassword)
	}
	if again := m.Expire(); len(again) != 0 {
		t.Fatalf("second Expire returned %d, want 0", len(again))
	}
}

// --- 补强：active 状态 TTL 边界与 Expire 前后 ---

func TestPMAuthorizeActiveStateTTLBoundary(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	// approved → active
	if _, err := m.Activate("s", "op1"); err != nil {
		t.Fatal(err)
	}
	// TTL 之前授权正常。
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); err != nil {
		t.Fatalf("active before TTL: %v", err)
	}
	// ==TTL 边界即过期。
	now = now.Add(10 * time.Minute)
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("active at TTL got %v, want ErrExpired", err)
	}
	// 之后。
	now = now.Add(time.Minute)
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("active after TTL got %v, want ErrExpired", err)
	}
	// Expire 后一致。
	if expired := m.Expire(); len(expired) != 1 || expired[0].Status != StatusExpired {
		t.Fatalf("Expire returned %#v, want 1 expired", expired)
	}
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("active after expire got %v, want ErrExpired", err)
	}
}

// --- 补强：wrong-owner 在 janitor 之前（TTL 已过、仍未 Expire）同样优先 ---

func TestPMAuthorizeWrongOwnerBeforeJanitor(t *testing.T) {
	now := time.Unix(1000, 0)
	m := pmManager(&now)
	if _, err := m.Create("s", CreateRequest{
		DeviceID: "d1", OperatorConnectionID: "op1", DeviceConnectionID: "dev1",
		Purpose: "help", Permissions: []string{PermissionExecuteCommand}, PasswordVerified: true,
	}); err != nil {
		t.Fatal(err)
	}
	// TTL 已过但 janitor 尚未运行：状态仍是 approved。
	now = now.Add(11 * time.Minute)
	if _, err := m.Authorize("s", "op2", PermissionExecuteCommand); !errors.Is(err, ErrNotOwner) {
		t.Fatalf("wrong owner before janitor got %v, want ErrNotOwner", err)
	}
	// 本人仍是过期（不是 ErrNotOwner）。
	if _, err := m.Authorize("s", "op1", PermissionExecuteCommand); !errors.Is(err, ErrExpired) {
		t.Fatalf("owner before janitor got %v, want ErrExpired", err)
	}
}

// session 包负责内存中的会话授权状态机。
// 一个会话绑定一个设备、一个操作员连接、一个权限集和一个过期时间。
// 后端重启后会话直接丢失
package session

import (
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

// session lifecycle state.
type Status string

const (
	StatusRequested       Status = "requested"
	StatusPendingApproval Status = "pending_approval"
	StatusApproved        Status = "approved"
	StatusActive          Status = "active"
	StatusClosed          Status = "closed"
	StatusRejected        Status = "rejected"
	StatusExpired         Status = "expired"
	StatusInterrupted     Status = "interrupted"
)

// 会话权限：批准即授予全部三项能力（执行命令 / 读文件 / 写文件）。
// 能力边界由会话时效、所有者随时终止和活动面板可视化来约束，不再靠细分权限。
// 显式请求部分权限仍被尊重，以便兼容旧客户端。

const (
	PermissionExecuteCommand = "execute_command"
	PermissionReadFile       = "read_file"
	PermissionWriteFile      = "write_file"
)

var (
	ErrNotFound       = errors.New("session not found")
	ErrSessionLimit   = errors.New("session limit reached")
	ErrInvalidState   = errors.New("invalid session state transition")
	ErrInvalidPurpose = errors.New("purpose is required")
	ErrNoPermission   = errors.New("session does not grant the requested permission")
	ErrExpired        = errors.New("session has expired")
	ErrNotOwner       = errors.New("connection does not own the session")
)

// NotOwnerError 说明请求的连接不持有该会话，并携带平台层判断「孤儿会话」所需的
// 上下文：会话是否仍处于 approved/active，以及持有它的操作者连接 ID。
// 它包装 ErrNotOwner，因此 errors.Is(err, ErrNotOwner) 仍然成立。
//
// 平台层据此区分两种拒绝：持有者连接已不在线（孤儿会话，重连即失效 → SESSION_ORPHANED）
// 与持有者仍在线（真正的跨操作者访问 → PERMISSION_DENIED）。
type NotOwnerError struct {
	SessionID         string
	OwnerConnectionID string
	// LiveSession 表示会话仍处于 approved/active；为 false 时会话已进入终态或尚未批准，
	// 此时不应把它当成孤儿会话。
	LiveSession bool
}

func (e *NotOwnerError) Error() string { return ErrNotOwner.Error() }
func (e *NotOwnerError) Unwrap() error { return ErrNotOwner }

// Session 是服务进程内存中的会话记录；平台重启后记录会丢失，不写入持久化存储。
type Session struct {
	ID                   string              // 会话唯一 ID；用于关联授权、命令任务和文件传输
	DeviceID             string              // DeviceID 目标设备的设备码
	OperatorConnectionID string              //创建会话的操作者连接 ID，用于校验会话归属和回传结果
	DeviceConnectionID   string              //会话创建时目标设备的连接 ID，确保请求只路由到该设备连接
	OperatorLabel        string              //展示给设备所有者的操作者标识
	OperatorSource       string              //记录的操作者IP地址，供所有者查看
	Purpose              string              //操作者提交的会话用途说明，会显示在授权请求中。
	Permissions          map[string]struct{} //本会话获准的权限集合；命令执行、文件读取和文件写入分别授权
	Status               Status              //会话生命周期状态
	CreatedAt            time.Time           //会话创建时间
	ExpiresAt            time.Time           // 会话过期时间；审批等待阶段和批准后的会话使用各自的时限
	ApprovedAt           time.Time           // 所有者批准会话的时间
	ClosedAt             time.Time           // 会话进入关闭、拒绝、过期或中断等终态的时间
	CloseReason          string              // 记录会话结束原因
	LastActivity         time.Time           // 最近一次会话活动时间
	// OperatorPassword 是设备所有者批准时交出的当前临时密码，用来让操作者在
	// 密码有效期内直接重连。只回传给操作者本人，会话进入终态即清空，不进日志。
	OperatorPassword string // 批准时转交的临时密码
}

// Clone 返回一个副本，调用者可以在不持有管理器锁的情况下读取
func (s *Session) Clone() *Session {
	if s == nil {
		return nil
	}
	snapshot := *s
	snapshot.Permissions = make(map[string]struct{}, len(s.Permissions))
	for permission := range s.Permissions {
		snapshot.Permissions[permission] = struct{}{}
	}
	return &snapshot
}

// HasPermission 报告会话是否授予某个权限。
func (s *Session) HasPermission(permission string) bool {
	if s == nil {
		return false
	}
	_, ok := s.Permissions[permission]
	return ok
}

// PermissionList 返回权限名切片；顺序不确定（map 遍历）。
func (s *Session) PermissionList() []string {
	permissions := make([]string, 0, len(s.Permissions))
	for permission := range s.Permissions {
		permissions = append(permissions, permission)
	}
	sort.Strings(permissions)
	return permissions
}

// 会话创建远程协助请求
type CreateRequest struct {
	DeviceID             string
	OperatorConnectionID string
	DeviceConnectionID   string
	OperatorLabel        string
	OperatorSource       string
	Purpose              string
	Permissions          []string
	// PasswordVerified 报告调用方已用设备当前临时密码证明过身份。
	// 为真时会话直接进入 approved（不必再等所有者批准）；为假则进入 pending_approval。
	// 判定放在调用方，因为它才是刚验过密码的那一方。
	PasswordVerified bool
}

// Manager 拥有所有会话的状态
type Manager struct {
	mu                   sync.Mutex
	sessions             map[string]*Session
	maxSessions          int
	maxSessionsPerDevice int
	sessionTTL           time.Duration //TTL->存活时间
	approvalTTL          time.Duration
	now                  func() time.Time
}

func NewManager(maxSessions, maxSessionsPerDevice int, sessionTTL, approvalTTL time.Duration) *Manager {
	return newManager(maxSessions, maxSessionsPerDevice, sessionTTL, approvalTTL, time.Now)
}

func newManager(maxSessions, maxSessionsPerDevice int, sessionTTL, approvalTTL time.Duration, now func() time.Time) *Manager {
	if maxSessions < 1 {
		maxSessions = 1
	}
	if maxSessionsPerDevice < 1 {
		maxSessionsPerDevice = 1
	}
	if sessionTTL <= 0 {
		sessionTTL = 10 * time.Minute
	}
	if approvalTTL <= 0 {
		approvalTTL = 2 * time.Minute
	}
	return &Manager{
		sessions:             make(map[string]*Session),
		maxSessions:          maxSessions,
		maxSessionsPerDevice: maxSessionsPerDevice,
		sessionTTL:           sessionTTL,
		approvalTTL:          approvalTTL,
		now:                  now,
	}
}

// Create 创建会话：密码已验证的请求直接进入 approved，否则进入 pending_approval。
func (m *Manager) Create(sessionID string, request CreateRequest) (*Session, error) {
	if request.Purpose == "" {
		return nil, ErrInvalidPurpose
	}
	permissions, err := validateAndCollectPermissions(request.Permissions) //检查权限格式和内容
	if err != nil {
		return nil, err
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	// 只数「还没结束」的会话。终态记录会一直留在内存里供查询，
	// 如果把它们也算进配额，进程创建满 max_sessions 次之后就再也开不了会话。
	openSessions := 0
	openSessionsForDevice := 0 //设备当前还没结束的会话数量
	for _, sessionRecord := range m.sessions {
		if isTerminal(sessionRecord.Status) {
			continue
		}
		openSessions++
		if sessionRecord.DeviceID == request.DeviceID {
			openSessionsForDevice++
		}
	}
	if openSessions >= m.maxSessions {
		return nil, ErrSessionLimit
	}
	if openSessionsForDevice >= m.maxSessionsPerDevice {
		return nil, ErrSessionLimit
	}

	now := m.now()
	sessionRecord := &Session{
		ID:                   sessionID,
		DeviceID:             request.DeviceID,
		OperatorConnectionID: request.OperatorConnectionID,
		DeviceConnectionID:   request.DeviceConnectionID,
		OperatorLabel:        request.OperatorLabel,
		OperatorSource:       request.OperatorSource,
		Purpose:              request.Purpose,
		Permissions:          permissions,
		Status:               StatusRequested,
		CreatedAt:            now,
		LastActivity:         now,
	}
	if request.PasswordVerified {
		sessionRecord.Status = StatusApproved
		sessionRecord.ApprovedAt = now
		sessionRecord.ExpiresAt = now.Add(m.sessionTTL)
	} else {
		sessionRecord.Status = StatusPendingApproval
		sessionRecord.ExpiresAt = now.Add(m.approvalTTL)
	}
	m.sessions[sessionID] = sessionRecord //加入manager管理
	return sessionRecord.Clone(), nil
}

// 批准会将待处理的会话转为已批准
// Approve 把待批准会话转为已批准。
//
// operatorPassword 是设备所有者在批准时交出的当前临时密码（可以为空）：
// 它与状态变更在同一把锁里写入，所以任何看到 approved 的一方也能同时看到它，
// 不会出现“已批准但还没记下密码”的窗口。
func (m *Manager) Approve(sessionID, deviceConnectionID, operatorPassword string) (*Session, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionRecord, err := m.sessionByID(sessionID)
	if err != nil {
		return nil, err
	}
	if sessionRecord.DeviceConnectionID != deviceConnectionID {
		return nil, ErrNotOwner
	}
	switch sessionRecord.Status {
	case StatusApproved, StatusActive:
		// 幂等重放：设备再次批准时带上密码也照样记下。
		if operatorPassword != "" {
			sessionRecord.OperatorPassword = operatorPassword
		}
		return sessionRecord.Clone(), nil
	case StatusPendingApproval:
		now := m.now()
		if !now.Before(sessionRecord.ExpiresAt) { //同意时间过期了
			sessionRecord.Status = StatusExpired
			sessionRecord.ClosedAt = now
			sessionRecord.CloseReason = "expired"
			sessionRecord.OperatorPassword = "" // 终态不再携带凭据
			return nil, ErrExpired
		}
		sessionRecord.Status = StatusApproved
		sessionRecord.ApprovedAt = now
		sessionRecord.ExpiresAt = now.Add(m.sessionTTL)
		sessionRecord.OperatorPassword = operatorPassword
		return sessionRecord.Clone(), nil
	default:
		return nil, ErrInvalidState
	}
}

func (m *Manager) Reject(sessionID, deviceConnectionID, reason string) (*Session, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionRecord, err := m.sessionByID(sessionID)
	if err != nil {
		return nil, err
	}
	if sessionRecord.DeviceConnectionID != deviceConnectionID {
		return nil, ErrNotOwner
	}
	switch sessionRecord.Status {
	case StatusRejected:
		return sessionRecord.Clone(), nil
	case StatusPendingApproval:
		now := m.now()
		if !now.Before(sessionRecord.ExpiresAt) {
			sessionRecord.Status = StatusExpired
			sessionRecord.ClosedAt = now
			sessionRecord.CloseReason = "expired"
			sessionRecord.OperatorPassword = "" // 终态不再携带凭据
			return nil, ErrExpired
		}
		sessionRecord.Status = StatusRejected
		sessionRecord.ClosedAt = now
		sessionRecord.CloseReason = reason
		sessionRecord.OperatorPassword = "" // 终态不再携带凭据
		return sessionRecord.Clone(), nil
	default:
		return nil, ErrInvalidState
	}
}

// Authorize verifies that the operator connection owns an approved/active,
// unexpired session with the requested permission.
// 授权会验证操作员连接是否拥有一个已批准/有效且未过期的请求权限会话。
//
// TODO(薄弱点 #4，见 docs/key-architecture.md §4)：会话没有滑动续期，
// 这里只写 LastActivity 不读它。timeout_seconds 最大 3600，但 janitor 按
// session_timeout_sec（默认 600s）硬杀，长命令会在中途被切断。
func (m *Manager) Authorize(sessionID, operatorConnectionID, permission string) (*Session, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionRecord, err := m.sessionByID(sessionID)
	if err != nil {
		return nil, err
	}
	if sessionRecord.OperatorConnectionID != operatorConnectionID {
		return nil, &NotOwnerError{
			SessionID:         sessionRecord.ID,
			OwnerConnectionID: sessionRecord.OperatorConnectionID,
			LiveSession:       sessionRecord.Status == StatusApproved || sessionRecord.Status == StatusActive,
		}
	}
	// 已被 janitor 终态化的会话对本人明确报过期，而不是「状态不对」：
	// 操作者需要知道要重新 request_connection，而不是改状态去撞运气。
	if sessionRecord.Status == StatusExpired {
		return nil, ErrExpired
	}
	if sessionRecord.Status != StatusApproved && sessionRecord.Status != StatusActive {
		return nil, ErrInvalidState
	}
	if !m.now().Before(sessionRecord.ExpiresAt) {
		return nil, ErrExpired
	}
	if !sessionRecord.HasPermission(permission) {
		return nil, ErrNoPermission
	}
	return sessionRecord.Clone(), nil
}

// Activate marks an approved session active. It is idempotent.
// Activate 标记已批准的会话为活跃状态
func (m *Manager) Activate(sessionID, operatorConnectionID string) (*Session, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionRecord, err := m.sessionByID(sessionID)
	if err != nil {
		return nil, err
	}
	if sessionRecord.OperatorConnectionID != operatorConnectionID {
		return nil, ErrNotOwner
	}
	switch sessionRecord.Status {
	case StatusActive:
		sessionRecord.LastActivity = m.now()
		return sessionRecord.Clone(), nil
	case StatusApproved:
		if !m.now().Before(sessionRecord.ExpiresAt) {
			return nil, ErrExpired
		}
		sessionRecord.Status = StatusActive
		sessionRecord.LastActivity = m.now()
		return sessionRecord.Clone(), nil
	default:
		return nil, ErrInvalidState
	}
}

// Close terminates a session. Already terminal sessions are returned
// unchanged so callers can safely retry a close.
// Close 会终止一个会话。已经是终止状态的会话会原样返回，所以可以安全地重试关闭操作
func (m *Manager) Close(sessionID, reason string) (*Session, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionRecord, err := m.sessionByID(sessionID)
	if err != nil {
		return nil, err
	}
	if isTerminal(sessionRecord.Status) {
		return sessionRecord.Clone(), nil
	}
	sessionRecord.Status = StatusClosed
	sessionRecord.ClosedAt = m.now()
	sessionRecord.CloseReason = reason
	sessionRecord.OperatorPassword = "" // 终态不再携带凭据
	return sessionRecord.Clone(), nil
}

// Get returns a session clone.
// 获取会话信息的副本
func (m *Manager) Get(sessionID string) (*Session, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionRecord, ok := m.sessions[sessionID]
	if !ok {
		return nil, false
	}
	return sessionRecord.Clone(), true
}

// List returns clones of all sessions.
// 会话列表
func (m *Manager) List() []*Session {
	m.mu.Lock()
	defer m.mu.Unlock()
	sessionSnapshots := make([]*Session, 0, len(m.sessions))
	for _, sessionRecord := range m.sessions {
		sessionSnapshots = append(sessionSnapshots, sessionRecord.Clone())
	}
	return sessionSnapshots
}

// CountOpenByDevice 统计设备尚未结束的会话，包括待审批、已批准和活跃状态。
func (m *Manager) CountOpenByDevice(deviceID string) int {
	m.mu.Lock()
	defer m.mu.Unlock()
	count := 0
	for _, sessionRecord := range m.sessions {
		if sessionRecord.DeviceID == deviceID && !isTerminal(sessionRecord.Status) {
			count++
		}
	}
	return count
}

// InterruptByOperator interrupts every live session owned by a disconnected
// operator connection.
// InterruptByOperator 操作员已断开连接，中断每个操作员拥有的实时会话
func (m *Manager) InterruptByOperator(connectionID, reason string) []*Session {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.interruptMatchingSessions(func(sessionRecord *Session) bool {
		return sessionRecord.OperatorConnectionID == connectionID && !isTerminal(sessionRecord.Status)
	}, reason)
}

// InterruptByDevice interrupts every live session for a disconnected device.
// 设备owner中断会话，自动中断所有会话
func (m *Manager) InterruptByDevice(deviceID, reason string) []*Session {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.interruptMatchingSessions(func(sessionRecord *Session) bool {
		return sessionRecord.DeviceID == deviceID && !isTerminal(sessionRecord.Status)
	}, reason)
}

// RevokeByDevice closes every live session after the device rotates or revokes
// its temporary password.
// 设备更换或撤销临时密码后关闭所有活跃会话。
func (m *Manager) RevokeByDevice(deviceID, reason string) []*Session {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.interruptMatchingSessions(func(sessionRecord *Session) bool {
		return sessionRecord.DeviceID == deviceID && !isTerminal(sessionRecord.Status)
	}, reason)
}

// interruptMatchingSessions 中断匹配的会话并返回副本；调用方须持有 m.mu。
func (m *Manager) interruptMatchingSessions(matchesSession func(*Session) bool, reason string) []*Session {
	now := m.now()
	var interruptedSessions []*Session
	for _, sessionRecord := range m.sessions {
		if !matchesSession(sessionRecord) {
			continue
		}
		sessionRecord.Status = StatusInterrupted
		sessionRecord.ClosedAt = now
		sessionRecord.CloseReason = reason
		sessionRecord.OperatorPassword = "" // 终态不再携带凭据
		interruptedSessions = append(interruptedSessions, sessionRecord.Clone())
	}
	return interruptedSessions
}

// Expire transitions timed-out sessions to a terminal state and returns them.
func (m *Manager) Expire() []*Session {
	m.mu.Lock()
	defer m.mu.Unlock()
	now := m.now()
	var expiredSessions []*Session
	for _, sessionRecord := range m.sessions {
		if isTerminal(sessionRecord.Status) || sessionRecord.ExpiresAt.IsZero() || now.Before(sessionRecord.ExpiresAt) {
			continue
		}
		sessionRecord.Status = StatusExpired
		sessionRecord.ClosedAt = now
		sessionRecord.CloseReason = "expired"
		sessionRecord.OperatorPassword = "" // 终态不再携带凭据
		expiredSessions = append(expiredSessions, sessionRecord.Clone())
	}
	return expiredSessions
}

// sessionByID 返回可修改的会话记录；调用方须持有 m.mu。
func (m *Manager) sessionByID(sessionID string) (*Session, error) {
	sessionRecord, ok := m.sessions[sessionID]
	if !ok {
		return nil, ErrNotFound
	}
	return sessionRecord, nil
}

func isTerminal(status Status) bool {
	switch status {
	case StatusClosed, StatusRejected, StatusExpired, StatusInterrupted:
		return true
	default:
		return false
	}
}

// validateAndCollectPermissions 校验权限名称并构建去重后的权限集合。
// 未指定权限时默认授予全部三项（“批准即全权”）；指定时逐项校验，非法名称仍拒绝。
func validateAndCollectPermissions(requestedPermissions []string) (map[string]struct{}, error) {
	if len(requestedPermissions) == 0 {
		return allPermissions(), nil
	}
	permissionSet := make(map[string]struct{}, len(requestedPermissions))
	for _, permission := range requestedPermissions {
		if permission != PermissionExecuteCommand && permission != PermissionReadFile && permission != PermissionWriteFile {
			return nil, fmt.Errorf("%w: %q", ErrNoPermission, permission)
		}
		permissionSet[permission] = struct{}{}
	}
	return permissionSet, nil
}

// allPermissions 返回批准会话默认获得的完整权限集。
func allPermissions() map[string]struct{} {
	return map[string]struct{}{
		PermissionExecuteCommand: {},
		PermissionReadFile:       {},
		PermissionWriteFile:      {},
	}
}

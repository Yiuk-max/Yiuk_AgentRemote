// Package screenshotpush 保存设备主动推送的最新一张截图（仅内存、不含历史）。
//
// 设备按 screen_frame_begin / screen_frame_chunk 分块上传一帧，收齐并通过
// 大小与 SHA-256 校验后才原子替换该会话的最新帧；操作者从本管理器查询元数据
// 与读取字节，不再访问设备。所有状态都是临时的，会话结束或设备断线即清理。
package screenshotpush

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"strings"
	"sync"
	"time"

	"agentremote/internal/platform/protocol"
)

var (
	ErrInvalidFrame  = errors.New("invalid screenshot frame")
	ErrFrameTooLarge = errors.New("screenshot frame is too large")
	ErrRateLimited   = errors.New("screenshot push rate limit exceeded")
	ErrStaleSequence = errors.New("screenshot frame sequence is not newer than the stored frame")
	ErrChunkSequence = errors.New("screenshot chunk sequence is not contiguous")
	ErrChunkTooLarge = errors.New("screenshot chunk exceeds the configured size")
	ErrChunkLimit    = errors.New("screenshot frame exceeds the maximum chunk count")
	ErrChecksum      = errors.New("screenshot frame checksum does not match")
	ErrSizeMismatch  = errors.New("screenshot frame size does not match")
	ErrNoFrame       = errors.New("no pushed screenshot frame")
)

const (
	// 允许操作事件/需求提示带来的小突发，避免首张即时帧被平均帧率拒绝。
	defaultBurstTokens = 2.0
	stagingTTL         = 2 * time.Second
	hintInterval       = 500 * time.Millisecond
)

// Options 是缓存管理器的边界配置，全部来自平台 Config。
type Options struct {
	MaxFPS        int
	MaxFrameBytes int
	ChunkBytes    int
	CacheBytes    int
	StaleAfter    time.Duration
	Now           func() time.Time
}

// Snapshot 是一次元数据查询的结果。
type Snapshot struct {
	Status         string // available / no_new_frame / no_frame
	LatestSequence uint64
	Frame          *protocol.ScreenshotFrame // nil 表示当前没有帧
	AgeMS          int64
	Stale          bool
}

type entry struct {
	meta         protocol.ScreenshotFrame
	data         []byte
	connectionID string
	verifiedAt   time.Time
}

type pending struct {
	connectionID string
	sessionID    string
	meta         protocol.ScreenshotFrame
	nextChunk    uint64
	data         []byte
	startedAt    time.Time
}

type bucket struct {
	tokens float64
	last   time.Time
}

// Manager 按会话保存最新帧与未完成的半帧，线程安全。
type Manager struct {
	mu           sync.Mutex
	opts         Options
	now          func() time.Time
	frames       map[string]*entry
	staging      map[string]*pending // key: 设备连接 ID（每个连接只允许一个未完成帧）
	buckets      map[string]*bucket
	hints        map[string]time.Time
	hintedAt     map[string]time.Time
	confirmed    map[string]bool
	storedBytes  int
	stagingBytes int
	maxChunks    uint64
}

// New 创建管理器；参数非法时回落到安全默认值。
func New(opts Options) *Manager {
	if opts.MaxFPS <= 0 {
		opts.MaxFPS = 5
	}
	if opts.MaxFrameBytes <= 0 {
		opts.MaxFrameBytes = 1 << 20
	}
	if opts.ChunkBytes <= 0 {
		opts.ChunkBytes = 64 << 10
	}
	if opts.ChunkBytes > opts.MaxFrameBytes {
		opts.ChunkBytes = opts.MaxFrameBytes
	}
	if opts.CacheBytes < opts.MaxFrameBytes {
		opts.CacheBytes = opts.MaxFrameBytes
	}
	if opts.StaleAfter <= 0 {
		opts.StaleAfter = 3 * time.Second
	}
	now := opts.Now
	if now == nil {
		now = time.Now
	}
	return &Manager{
		opts:      opts,
		now:       now,
		frames:    make(map[string]*entry),
		staging:   make(map[string]*pending),
		buckets:   make(map[string]*bucket),
		hints:     make(map[string]time.Time),
		hintedAt:  make(map[string]time.Time),
		confirmed: make(map[string]bool),
		maxChunks: uint64(opts.MaxFrameBytes/opts.ChunkBytes) + 1,
	}
}

// ValidFrameID 校验设备生成的截图 ID：12 位小写十六进制，与现有 screenshot_id 一致。
func ValidFrameID(id string) bool {
	if len(id) != 12 {
		return false
	}
	for i := 0; i < len(id); i++ {
		c := id[i]
		if (c < '0' || c > '9') && (c < 'a' || c > 'f') {
			return false
		}
	}
	return true
}

func validSHA256(value string) bool {
	if len(value) != 64 {
		return false
	}
	for i := 0; i < len(value); i++ {
		c := value[i]
		if (c < '0' || c > '9') && (c < 'a' || c > 'f') {
			return false
		}
	}
	return true
}

func (m *Manager) validateMeta(meta protocol.ScreenshotFrame) (protocol.ScreenshotFrame, error) {
	if !ValidFrameID(meta.FrameID) || meta.Sequence == 0 {
		return meta, ErrInvalidFrame
	}
	meta.Format = strings.ToLower(strings.TrimSpace(meta.Format))
	if meta.Format != "png" && meta.Format != "jpeg" {
		return meta, ErrInvalidFrame
	}
	if meta.Width <= 0 || meta.Height <= 0 || meta.ScreenWidth <= 0 || meta.ScreenHeight <= 0 {
		return meta, ErrInvalidFrame
	}
	if meta.Scope == "" {
		meta.Scope = "desktop"
	}
	if meta.Scope != "desktop" {
		return meta, ErrInvalidFrame
	}
	if meta.SizeBytes <= 0 {
		return meta, ErrInvalidFrame
	}
	if meta.SizeBytes > int64(m.opts.MaxFrameBytes) {
		return meta, ErrFrameTooLarge
	}
	meta.SHA256 = strings.ToLower(strings.TrimSpace(meta.SHA256))
	if !validSHA256(meta.SHA256) {
		return meta, ErrInvalidFrame
	}
	return meta, nil
}

// consumeToken 按会话消耗一个帧率令牌；调用方须持有 m.mu。
func (m *Manager) consumeToken(sessionID string, now time.Time) bool {
	b := m.buckets[sessionID]
	if b == nil {
		b = &bucket{tokens: defaultBurstTokens, last: now}
		m.buckets[sessionID] = b
	}
	elapsed := now.Sub(b.last).Seconds()
	if elapsed > 0 {
		b.tokens += elapsed * float64(m.opts.MaxFPS)
		if b.tokens > defaultBurstTokens {
			b.tokens = defaultBurstTokens
		}
	}
	b.last = now
	if b.tokens < 1 {
		return false
	}
	b.tokens--
	return true
}

// Begin 开始一帧上传：校验元数据、帧率与序号，并丢弃该连接上未完成的旧半帧。
func (m *Manager) Begin(connectionID, sessionID string, meta protocol.ScreenshotFrame) error {
	if connectionID == "" || sessionID == "" {
		return ErrInvalidFrame
	}
	validated, err := m.validateMeta(meta)
	if err != nil {
		return err
	}
	now := m.now()
	m.mu.Lock()
	defer m.mu.Unlock()
	if existing := m.frames[sessionID]; existing != nil && validated.Sequence <= existing.meta.Sequence {
		return ErrStaleSequence
	}
	// 同连接旧半帧直接丢弃：新 begin 优先。
	if old := m.staging[connectionID]; old != nil {
		m.stagingBytes -= len(old.data)
		if m.stagingBytes < 0 {
			m.stagingBytes = 0
		}
		delete(m.staging, connectionID)
	}
	if !m.consumeToken(sessionID, now) {
		return ErrRateLimited
	}
	validated.ReceivedAt = now.Unix()
	validated.VerifiedAt = now.Unix()
	m.staging[connectionID] = &pending{
		connectionID: connectionID,
		sessionID:    sessionID,
		meta:         validated,
		startedAt:    now,
	}
	return nil
}

// Chunk 追加一个分块。分块序号从 0 开始且必须连续；eof 时校验总大小与 SHA-256 后提交。
func (m *Manager) Chunk(connectionID, sessionID, frameID string, sequence uint64, data []byte, eof bool) error {
	now := m.now()
	m.mu.Lock()
	defer m.mu.Unlock()
	p := m.staging[connectionID]
	if p == nil || p.sessionID != sessionID || p.meta.FrameID != frameID {
		return ErrInvalidFrame
	}
	if sequence != p.nextChunk {
		return ErrChunkSequence
	}
	if len(data) == 0 {
		return ErrInvalidFrame
	}
	if int64(len(data)) > int64(m.opts.ChunkBytes) {
		return ErrChunkTooLarge
	}
	if sequence+1 > m.maxChunks {
		return ErrChunkLimit
	}
	if int64(len(p.data)+len(data)) > p.meta.SizeBytes {
		return ErrSizeMismatch
	}
	if !m.ensureBudgetLocked(len(data)) {
		return ErrFrameTooLarge
	}
	p.data = append(p.data, data...)
	p.nextChunk++
	m.stagingBytes += len(data)
	if !eof {
		return nil
	}
	if int64(len(p.data)) != p.meta.SizeBytes {
		m.dropStagingLocked(connectionID)
		return ErrSizeMismatch
	}
	sum := sha256.Sum256(p.data)
	if hex.EncodeToString(sum[:]) != p.meta.SHA256 {
		m.dropStagingLocked(connectionID)
		return ErrChecksum
	}
	m.commitLocked(p, now)
	return nil
}

// commitLocked 把完整半帧原子替换为该会话最新帧；调用方须持有 m.mu。
func (m *Manager) commitLocked(p *pending, now time.Time) {
	sessionID := p.sessionID
	m.stagingBytes -= len(p.data)
	if m.stagingBytes < 0 {
		m.stagingBytes = 0
	}
	delete(m.staging, p.connectionID)
	if old := m.frames[sessionID]; old != nil {
		m.storedBytes -= len(old.data)
		delete(m.frames, sessionID)
	}
	meta := p.meta
	meta.ReceivedAt = now.Unix()
	meta.VerifiedAt = now.Unix()
	m.frames[sessionID] = &entry{meta: meta, data: p.data, connectionID: p.connectionID, verifiedAt: now}
	delete(m.confirmed, sessionID)
	delete(m.hintedAt, sessionID)
	m.storedBytes += len(p.data)
	// 提交后可能仍超出全局预算：淘汰最久未验证的其他会话帧。
	for m.storedBytes > m.opts.CacheBytes && len(m.frames) > 1 {
		if !m.evictOldestLocked(sessionID) {
			break
		}
	}
}

func (m *Manager) dropStagingLocked(connectionID string) {
	if p := m.staging[connectionID]; p != nil {
		m.stagingBytes -= len(p.data)
		if m.stagingBytes < 0 {
			m.stagingBytes = 0
		}
		delete(m.staging, connectionID)
	}
}

// ensureBudgetLocked 为新到的分块腾出预算：淘汰 verifiedAt 最旧的其他会话帧。
func (m *Manager) ensureBudgetLocked(extra int) bool {
	if extra > m.opts.CacheBytes {
		return false
	}
	for m.storedBytes+m.stagingBytes+extra > m.opts.CacheBytes {
		if !m.evictOldestLocked("") {
			return false
		}
	}
	return true
}

func (m *Manager) evictOldestLocked(protectSession string) bool {
	var oldestID string
	var oldestEntry *entry
	for id, e := range m.frames {
		if id == protectSession {
			continue
		}
		if oldestEntry == nil || e.verifiedAt.Before(oldestEntry.verifiedAt) {
			oldestID, oldestEntry = id, e
		}
	}
	if oldestEntry == nil {
		return false
	}
	m.storedBytes -= len(oldestEntry.data)
	delete(m.frames, oldestID)
	return true
}

// Unchanged 是设备空闲差分确认画面未变的心跳：只刷新当前帧的验证时间。
func (m *Manager) Unchanged(connectionID, sessionID, frameID string, sequence uint64) error {
	now := m.now()
	m.mu.Lock()
	defer m.mu.Unlock()
	e := m.frames[sessionID]
	if e == nil || e.meta.FrameID != frameID || e.meta.Sequence != sequence {
		return ErrNoFrame
	}
	if e.connectionID != connectionID {
		return ErrInvalidFrame
	}
	e.meta.VerifiedAt = now.Unix()
	e.verifiedAt = now
	// 只有设备在收到平台需求提示之后确认“未变化”，才允许等待中的查询返回 unchanged。
	// 否则一个刚推送不久的旧帧会被误当成操作后的当前画面。
	if hinted, ok := m.hintedAt[sessionID]; ok && now.Sub(hinted) <= 5*time.Second {
		m.confirmed[sessionID] = true
	}
	return nil
}

// FinalizeStaging 丢弃某设备连接上未完成的半帧（断线/被替换时调用）。
func (m *Manager) FinalizeStaging(connectionID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.dropStagingLocked(connectionID)
}

// Snapshot 返回该会话最新帧的元数据与查询状态。
func (m *Manager) Snapshot(sessionID string, afterSequence uint64) Snapshot {
	now := m.now()
	m.mu.Lock()
	defer m.mu.Unlock()
	e := m.frames[sessionID]
	if e == nil {
		return Snapshot{Status: "no_frame"}
	}
	meta := e.meta
	age := now.Sub(e.verifiedAt)
	if age < 0 {
		age = 0
	}
	stale := age > m.opts.StaleAfter
	snap := Snapshot{
		Status:         "available",
		LatestSequence: meta.Sequence,
		Frame:          &meta,
		AgeMS:          age.Milliseconds(),
		Stale:          stale,
	}
	if afterSequence > 0 && meta.Sequence <= afterSequence {
		// 设备已在收到需求提示后确认当前帧未变化，才返回 unchanged；
		// 每次确认只消费一次，下一次等待仍需要重新提示与确认。
		if m.confirmed[sessionID] {
			snap.Status = "unchanged"
			delete(m.confirmed, sessionID)
		} else {
			snap.Status = "no_new_frame"
		}
	}
	return snap
}

// Fetch 返回该会话最新帧的元数据与图像字节副本；无帧时返回 ErrNoFrame。
func (m *Manager) Fetch(sessionID string) (protocol.ScreenshotFrame, []byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	e := m.frames[sessionID]
	if e == nil {
		return protocol.ScreenshotFrame{}, nil, ErrNoFrame
	}
	return e.meta, append([]byte(nil), e.data...), nil
}

// AllowHint 对同一会话的平台→设备取图需求提示限频。
func (m *Manager) AllowHint(sessionID string) bool {
	now := m.now()
	m.mu.Lock()
	defer m.mu.Unlock()
	if last, ok := m.hints[sessionID]; ok && now.Sub(last) < hintInterval {
		return false
	}
	m.hints[sessionID] = now
	m.hintedAt[sessionID] = now
	delete(m.confirmed, sessionID)
	return true
}

// Reap 清理超过 stagingTTL 的未完成半帧与过期提示记录。
func (m *Manager) Reap() {
	now := m.now()
	m.mu.Lock()
	defer m.mu.Unlock()
	for id, p := range m.staging {
		if now.Sub(p.startedAt) > stagingTTL {
			m.dropStagingLocked(id)
		}
	}
	for id, at := range m.hints {
		if now.Sub(at) > time.Minute {
			delete(m.hints, id)
		}
	}
}

// ForgetSession 清理会话的最新帧、半帧、限流与提示状态。
func (m *Manager) ForgetSession(sessionID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if e := m.frames[sessionID]; e != nil {
		m.storedBytes -= len(e.data)
		delete(m.frames, sessionID)
	}
	if m.storedBytes < 0 {
		m.storedBytes = 0
	}
	for id, p := range m.staging {
		if p.sessionID == sessionID {
			m.dropStagingLocked(id)
		}
	}
	delete(m.buckets, sessionID)
	delete(m.hints, sessionID)
	delete(m.hintedAt, sessionID)
	delete(m.confirmed, sessionID)
}

// ForgetConnection 清理设备连接上未完成的半帧（连接断开时调用）。
func (m *Manager) ForgetConnection(connectionID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.dropStagingLocked(connectionID)
}

// Stats 供测试与诊断使用。
func (m *Manager) Stats() (frames int, storedBytes int, stagingBytes int) {
	m.mu.Lock()
	defer m.mu.Unlock()
	return len(m.frames), m.storedBytes, m.stagingBytes
}

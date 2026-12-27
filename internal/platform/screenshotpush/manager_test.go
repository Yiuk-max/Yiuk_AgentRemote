package screenshotpush

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"testing"
	"time"

	"agentremote/internal/platform/protocol"
)

type testClock struct{ now time.Time }

func (c *testClock) Now() time.Time          { return c.now }
func (c *testClock) Advance(d time.Duration) { c.now = c.now.Add(d) }

func frameMeta(id string, sequence uint64, data []byte) protocol.ScreenshotFrame {
	sum := sha256.Sum256(data)
	return protocol.ScreenshotFrame{
		FrameID: id, Sequence: sequence, Format: "jpeg",
		Width: 1280, Height: 720, ScreenWidth: 2560, ScreenHeight: 1440,
		Scope: "desktop", SizeBytes: int64(len(data)), SHA256: hex.EncodeToString(sum[:]),
	}
}

func pushFrame(t *testing.T, m *Manager, conn, session string, meta protocol.ScreenshotFrame, data []byte, chunk int) {
	t.Helper()
	if err := m.Begin(conn, session, meta); err != nil {
		t.Fatalf("Begin: %v", err)
	}
	for offset, seq := 0, uint64(0); offset < len(data); offset, seq = offset+chunk, seq+1 {
		end := offset + chunk
		if end > len(data) {
			end = len(data)
		}
		if err := m.Chunk(conn, session, meta.FrameID, seq, data[offset:end], end >= len(data)); err != nil {
			t.Fatalf("Chunk %d: %v", seq, err)
		}
	}
}

func newTestManager(clock *testClock) *Manager {
	return New(Options{
		MaxFPS: 5, MaxFrameBytes: 8 << 10, ChunkBytes: 2 << 10, CacheBytes: 32 << 10,
		StaleAfter: 3 * time.Second, Now: clock.Now,
	})
}

func TestPushAssembleFetchAndStale(t *testing.T) {
	clock := &testClock{now: time.Unix(1000, 0)}
	m := newTestManager(clock)
	data := []byte("0123456789abcdef")
	meta := frameMeta("aaaaaaaaaaaa", 1, data)
	pushFrame(t, m, "dev", "s1", meta, data, 4)

	snap := m.Snapshot("s1", 0)
	if snap.Status != "available" || snap.Frame == nil || snap.Frame.FrameID != "aaaaaaaaaaaa" || snap.Stale {
		t.Fatalf("snapshot = %#v", snap)
	}
	got, bytes, err := m.Fetch("s1")
	if err != nil || got.FrameID != "aaaaaaaaaaaa" || string(bytes) != string(data) {
		t.Fatalf("fetch = %#v %q %v", got, bytes, err)
	}
	clock.Advance(4 * time.Second)
	snap = m.Snapshot("s1", 0)
	if !snap.Stale || snap.AgeMS < 4000 {
		t.Fatalf("expected stale snapshot, got %#v", snap)
	}
}

func TestUnchangedRefreshesVerificationAndAfterSequence(t *testing.T) {
	clock := &testClock{now: time.Unix(2000, 0)}
	m := newTestManager(clock)
	data := []byte("frame-one-data")
	meta := frameMeta("bbbbbbbbbbbb", 7, data)
	pushFrame(t, m, "dev", "s1", meta, data, 64)

	// 没有需求提示与设备确认时，同一序号帧只是 no_new_frame（不能把操作前的旧帧当当前画面）。
	if snap := m.Snapshot("s1", 7); snap.Status != "no_new_frame" {
		t.Fatalf("same sequence without hint must be no_new_frame: %#v", snap)
	}
	if err := m.Unchanged("dev", "s1", "bbbbbbbbbbbb", 7); err != nil {
		t.Fatalf("Unchanged: %v", err)
	}
	if snap := m.Snapshot("s1", 7); snap.Status != "no_new_frame" {
		t.Fatalf("unchanged without prior hint must not confirm: %#v", snap)
	}
	if !m.AllowHint("s1") {
		t.Fatal("hint should be allowed")
	}
	clock.Advance(2 * time.Second)
	if err := m.Unchanged("other-conn", "s1", "bbbbbbbbbbbb", 7); err == nil {
		t.Fatal("unchanged from another connection should fail")
	}
	if err := m.Unchanged("dev", "s1", "bbbbbbbbbbbb", 7); err != nil {
		t.Fatalf("Unchanged after hint: %v", err)
	}
	clock.Advance(1 * time.Second)
	snap := m.Snapshot("s1", 7)
	if snap.Status != "unchanged" || snap.Stale || snap.AgeMS != 1000 {
		t.Fatalf("confirmed unchanged heartbeat should refresh verifiedAt: %#v", snap)
	}
	// 一次确认只消费一次。
	if snap := m.Snapshot("s1", 7); snap.Status != "no_new_frame" {
		t.Fatalf("unchanged confirmation must be single-use: %#v", snap)
	}
	clock.Advance(4 * time.Second)
	if snap := m.Snapshot("s1", 7); snap.Status != "no_new_frame" || !snap.Stale {
		t.Fatalf("stale same-sequence frame should be no_new_frame: %#v", snap)
	}
}

func TestChunkValidationAndChecksumFailure(t *testing.T) {
	clock := &testClock{now: time.Unix(3000, 0)}
	m := newTestManager(clock)
	data := []byte("invalid-checksum-data")
	meta := frameMeta("cccccccccccc", 1, data)
	meta.SHA256 = hex.EncodeToString(make([]byte, 32))
	if err := m.Begin("dev", "s1", meta); err != nil {
		t.Fatal(err)
	}
	if err := m.Chunk("dev", "s1", "cccccccccccc", 1, data[:4], false); !errors.Is(err, ErrChunkSequence) {
		t.Fatalf("want chunk sequence error, got %v", err)
	}
	if err := m.Chunk("dev", "s1", "cccccccccccc", 0, data, true); !errors.Is(err, ErrChecksum) {
		t.Fatalf("want checksum error, got %v", err)
	}
	if _, _, err := m.Fetch("s1"); !errors.Is(err, ErrNoFrame) {
		t.Fatalf("failed frame must not be committed: %v", err)
	}
	// 失败后可以重新 Begin 同一序号。
	good := frameMeta("cccccccccccc", 1, data)
	pushFrame(t, m, "dev", "s1", good, data, 64)
	if snap := m.Snapshot("s1", 0); snap.Status != "available" {
		t.Fatalf("snapshot after retry = %#v", snap)
	}
}

func TestStaleSequenceAndForgetSession(t *testing.T) {
	clock := &testClock{now: time.Unix(4000, 0)}
	m := newTestManager(clock)
	data := []byte("newer-frame")
	meta := frameMeta("dddddddddddd", 5, data)
	pushFrame(t, m, "dev", "s1", meta, data, 64)
	older := frameMeta("eeeeeeeeeeee", 4, []byte("older-frame"))
	if err := m.Begin("dev", "s1", older); !errors.Is(err, ErrStaleSequence) {
		t.Fatalf("want stale sequence error, got %v", err)
	}
	m.ForgetSession("s1")
	if snap := m.Snapshot("s1", 0); snap.Status != "no_frame" {
		t.Fatalf("session frame not forgotten: %#v", snap)
	}
	if _, _, err := m.Fetch("s1"); !errors.Is(err, ErrNoFrame) {
		t.Fatalf("fetch after forget = %v", err)
	}
}

func TestRateLimitAndChunkLimit(t *testing.T) {
	clock := &testClock{now: time.Unix(5000, 0)}
	m := newTestManager(clock)
	data := []byte("rate-limit-frame")
	meta1 := frameMeta("111111111111", 1, data)
	meta2 := frameMeta("222222222222", 2, data)
	meta3 := frameMeta("333333333333", 3, data)
	pushFrame(t, m, "dev", "s1", meta1, data, 64)
	pushFrame(t, m, "dev", "s1", meta2, data, 64)
	if err := m.Begin("dev", "s1", meta3); !errors.Is(err, ErrRateLimited) {
		t.Fatalf("third immediate frame should be rate limited, got %v", err)
	}
	clock.Advance(500 * time.Millisecond)
	if err := m.Begin("dev", "s1", meta3); err != nil {
		t.Fatalf("after refill should accept: %v", err)
	}
	// 分块过大被拒绝。
	if err := m.Chunk("dev", "s1", meta3.FrameID, 0, make([]byte, 3<<10), false); !errors.Is(err, ErrChunkTooLarge) {
		t.Fatalf("want chunk too large, got %v", err)
	}
}

func TestCacheBudgetEvictsOldestSession(t *testing.T) {
	clock := &testClock{now: time.Unix(6000, 0)}
	m := New(Options{MaxFPS: 20, MaxFrameBytes: 4 << 10, ChunkBytes: 2 << 10, CacheBytes: 8 << 10,
		StaleAfter: 3 * time.Second, Now: clock.Now})
	payload := make([]byte, 4<<10)
	for i := range payload {
		payload[i] = byte(i)
	}
	for _, session := range []string{"s1", "s2", "s3"} {
		clock.Advance(100 * time.Millisecond)
		pushFrame(t, m, "dev-"+session, session, frameMeta("aaaaaaaaaaaa", 1, payload), payload, 2<<10)
	}
	if snap := m.Snapshot("s1", 0); snap.Status != "no_frame" {
		t.Fatalf("oldest frame should have been evicted: %#v", snap)
	}
	if snap := m.Snapshot("s2", 0); snap.Status != "available" {
		t.Fatalf("s2 should remain: %#v", snap)
	}
	frames, stored, staging := m.Stats()
	if frames != 2 || stored > 8<<10 || staging != 0 {
		t.Fatalf("stats frames=%d stored=%d staging=%d", frames, stored, staging)
	}
}

func TestStagingTTLAndHintRateLimit(t *testing.T) {
	clock := &testClock{now: time.Unix(7000, 0)}
	m := newTestManager(clock)
	data := []byte("partial-frame-data")
	meta := frameMeta("ffffffffffff", 1, data)
	if err := m.Begin("dev", "s1", meta); err != nil {
		t.Fatal(err)
	}
	if err := m.Chunk("dev", "s1", meta.FrameID, 0, data[:4], false); err != nil {
		t.Fatal(err)
	}
	clock.Advance(3 * time.Second)
	m.Reap()
	if _, _, st := m.Stats(); st != 0 {
		t.Fatalf("stale staging not reaped: %d", st)
	}
	if !m.AllowHint("s1") || m.AllowHint("s1") {
		t.Fatal("hint should be rate limited per session")
	}
	clock.Advance(600 * time.Millisecond)
	if !m.AllowHint("s1") {
		t.Fatal("hint should be allowed after interval")
	}
}

func TestInvalidMetadata(t *testing.T) {
	m := New(Options{})
	base := protocol.ScreenshotFrame{
		FrameID: "aaaaaaaaaaaa", Sequence: 1, Format: "jpeg",
		Width: 10, Height: 10, ScreenWidth: 10, ScreenHeight: 10,
		Scope: "desktop", SizeBytes: 10, SHA256: hex.EncodeToString(make([]byte, 32)),
	}
	cases := []func(*protocol.ScreenshotFrame){
		func(f *protocol.ScreenshotFrame) { f.FrameID = "bad" },
		func(f *protocol.ScreenshotFrame) { f.Sequence = 0 },
		func(f *protocol.ScreenshotFrame) { f.Format = "gif" },
		func(f *protocol.ScreenshotFrame) { f.Width = 0 },
		func(f *protocol.ScreenshotFrame) { f.Scope = "window" },
		func(f *protocol.ScreenshotFrame) { f.SizeBytes = 0 },
		func(f *protocol.ScreenshotFrame) { f.SHA256 = "xyz" },
	}
	for i, mutate := range cases {
		meta := base
		mutate(&meta)
		if err := m.Begin("dev", "s1", meta); !errors.Is(err, ErrInvalidFrame) {
			t.Fatalf("case %d: want invalid frame, got %v", i, err)
		}
	}
	tooBig := base
	tooBig.SHA256 = hex.EncodeToString(make([]byte, 32))
	tooBig.SizeBytes = 2 << 20
	if err := m.Begin("dev", "s1", tooBig); !errors.Is(err, ErrFrameTooLarge) {
		t.Fatalf("want frame too large, got %v", err)
	}
}

package agenttools

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSkillStoreLifecycleAndMatching(t *testing.T) {
	dir := t.TempDir()
	store, err := NewSkillStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	raw := `---
name: app-edge-search
display: Edge 搜索
description: 在地址栏输入关键词并回车
apps: [msedge.exe, chrome.exe]
status: pending
---

## 入口
确认 Edge 已打开。`

	skill, err := ParseAppSkill(raw)
	if err != nil {
		t.Fatal(err)
	}
	if err := store.Save(skill); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(dir, "app-edge-search.md")); err != nil {
		t.Fatalf("skill file missing: %v", err)
	}
	// Pending skill is not injected automatically.
	if got := store.MatchForProcess("msedge.exe", 5); len(got) != 0 {
		t.Fatalf("pending skill should not match: %#v", got)
	}
	// Accept -> trial -> visible.
	if !store.Accept("app-edge-search") {
		t.Fatal("accept failed")
	}
	if got := store.MatchForProcess(`C:\Program Files\msedge.exe`, 5); len(got) != 1 || got[0].Status != SkillTrial {
		t.Fatalf("expected trial skill match, got %#v", got)
	}
	// One success promotes trial -> trusted.
	if st, ok := store.RecordOutcome("app-edge-search", true); !ok || st != SkillTrusted {
		t.Fatalf("expected trusted, got %q ok=%v", st, ok)
	}
	// Two consecutive failures disable it.
	if st, _ := store.RecordOutcome("app-edge-search", false); st != SkillTrusted {
		t.Fatalf("expected still trusted after 1 failure, got %q", st)
	}
	if st, _ := store.RecordOutcome("app-edge-search", false); st != SkillDisabled {
		t.Fatalf("expected disabled after 2 failures, got %q", st)
	}
	if got := store.MatchForProcess("msedge.exe", 5); len(got) != 0 {
		t.Fatalf("disabled skill should not match: %#v", got)
	}
}

func TestFormatCompactDiffAndOptionalRunSteps(t *testing.T) {
	obs := map[string]any{
		"snapshot_id": strings.Repeat("c", 32),
		"elements": []any{
			map[string]any{"element": "#1", "role": "button", "name": "已保存"},
			map[string]any{"element": "#2", "role": "edit", "name": "标题", "value": "新值"},
		},
		"diff": map[string]any{
			"added":   []any{"#1"},
			"changed": []any{"#2"},
			"removed": []any{"#3"},
			"partial": false,
		},
	}
	text := formatCompactDiff(obs)
	if !strings.Contains(text, "diff: +1 ~1 -1") ||
		!strings.Contains(text, `#1 button "已保存"`) ||
		!strings.Contains(text, `val="新值"`) ||
		!strings.Contains(text, "removed: #3") {
		t.Fatalf("unexpected diff summary: %q", text)
	}
}

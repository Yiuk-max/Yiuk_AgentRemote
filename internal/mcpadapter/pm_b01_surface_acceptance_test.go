package mcpadapter

import (
	"testing"
)

// b01/T-45 的独立 surface 验收测试（Tester 专属）。
// 验证 drag 的前台断言字段已同步到硬编码契约表，且删除任一字段会被检测。

func pmRemoveField(fields []string, target string) []string {
	out := make([]string, 0, len(fields))
	for _, f := range fields {
		if f != target {
			out = append(out, f)
		}
	}
	return out
}

func pmHasString(haystack []string, needle string) bool {
	for _, item := range haystack {
		if item == needle {
			return true
		}
	}
	return false
}

func TestPMDragSurfaceListsGuardFields(t *testing.T) {
	// 硬编码契约表：drag 必须登记两个 guard 字段。
	var dragWant ToolSurface
	found := false
	for _, want := range ExpectedToolSurface {
		if want.Name == "drag" {
			dragWant = want
			found = true
			break
		}
	}
	if !found {
		t.Fatal("drag not registered in ExpectedToolSurface")
	}
	if !pmHasString(dragWant.RequiredFields, "expect_window_title") || !pmHasString(dragWant.RequiredFields, "expect_foreground_change") {
		t.Fatalf("drag contract table missing guard fields: %#v", dragWant.RequiredFields)
	}

	// 真实广告出来的工具面（经 MCP 客户端）也必须带这两个字段。
	advertised := listAdvertisedTools(t)
	dragProps, ok := advertised["drag"]
	if !ok {
		t.Fatal("drag not advertised by MCP surface")
	}
	if !pmHasString(dragProps, "expect_window_title") || !pmHasString(dragProps, "expect_foreground_change") {
		t.Fatalf("advertised drag surface missing guard fields: %#v", dragProps)
	}
}

func TestPMDragSurfaceFieldRemovalDetected(t *testing.T) {
	advertised := listAdvertisedTools(t)
	for _, field := range []string{"expect_window_title", "expect_foreground_change"} {
		mutated := make(map[string][]string, len(advertised))
		for name, props := range advertised {
			mutated[name] = props
		}
		mutated["drag"] = pmRemoveField(advertised["drag"], field)
		report := CompareSurface(mutated)
		if !pmHasString(report.MissingFields["drag"], field) {
			t.Fatalf("removing drag.%s must be reported as missing; got %v", field, report.MissingFields["drag"])
		}
	}
}

func TestPMDragSurfaceToolCountUnchanged(t *testing.T) {
	if ExpectedToolCount() != 26 {
		t.Fatalf("ExpectedToolCount() = %d, want 26", ExpectedToolCount())
	}
	advertised := listAdvertisedTools(t)
	if len(advertised) != 26 {
		t.Fatalf("advertised tool count = %d, want 26", len(advertised))
	}
}

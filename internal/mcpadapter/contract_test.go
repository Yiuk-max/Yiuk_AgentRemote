package mcpadapter

import (
	"context"
	"encoding/json"
	"fmt"
	"sort"
	"strings"
	"testing"

	"agentremote/internal/agenttools"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

// listAdvertisedTools 走一遍真实的 MCP 客户端连接，拿到服务端广告出来的工具面。
// 用客户端而不是直接读 catalog：这样适配层（schema 转换、AddTool）也在断言范围内。
func listAdvertisedTools(t *testing.T) map[string][]string {
	t.Helper()
	core := agenttools.NewCore(nil)
	server := NewServer(core)
	clientTransport, serverTransport := mcp.NewInMemoryTransports()
	serverSession, err := server.Connect(context.Background(), serverTransport, nil)
	if err != nil {
		t.Fatalf("connect server: %v", err)
	}
	t.Cleanup(func() { _ = serverSession.Close() })

	client := mcp.NewClient(&mcp.Implementation{Name: "surface-contract", Version: "test"}, nil)
	clientSession, err := client.Connect(context.Background(), clientTransport, nil)
	if err != nil {
		t.Fatalf("connect client: %v", err)
	}
	t.Cleanup(func() { _ = clientSession.Close() })

	surface := map[string][]string{}
	for tool, err := range clientSession.Tools(context.Background(), nil) {
		if err != nil {
			t.Fatalf("list tools: %v", err)
		}
		if strings.TrimSpace(tool.Description) == "" {
			t.Errorf("%s has an empty description", tool.Name)
		}
		if tool.OutputSchema == nil {
			t.Errorf("%s is missing an output schema", tool.Name)
		}
		surface[tool.Name] = schemaProperties(t, tool.Name, tool.InputSchema)
	}
	return surface
}

// schemaProperties 从工具的 inputSchema 里取出 properties 的键。
// 客户端的 InputSchema 是 map[string]any（服务端的 json.RawMessage 经 JSON 往返而来）。
func schemaProperties(t *testing.T, name string, schema any) []string {
	t.Helper()
	if schema == nil {
		return nil
	}
	encoded, err := json.Marshal(schema)
	if err != nil {
		t.Fatalf("marshal %s input schema: %v", name, err)
	}
	var decoded struct {
		Properties map[string]json.RawMessage `json:"properties"`
	}
	if err := json.Unmarshal(encoded, &decoded); err != nil {
		t.Fatalf("decode %s input schema: %v", name, err)
	}
	keys := make([]string, 0, len(decoded.Properties))
	for key := range decoded.Properties {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}

// TestToolSurfaceMatchesContract 钉死工具面：数量、名字、关键工具的必需入参字段。
//
// 历史教训：本机装的是旧二进制时，save_template / template_id / pick / source /
// wait_until_found 全都不在工具面里，整条视觉链路被误判成"设备不支持"。
// 这条测试保证"代码里有的工具与字段，一个都不能少"。
func TestToolSurfaceMatchesContract(t *testing.T) {
	surface := listAdvertisedTools(t)
	report := CompareSurface(surface)
	if report.OK() {
		return
	}
	var lines []string
	if n := ExpectedToolCount(); report.ActualCount != n {
		lines = append(lines, fmt.Sprintf("工具数量: 实际 %d, 期望 %d", report.ActualCount, n))
	}
	if len(report.Missing) > 0 {
		lines = append(lines, "缺少工具: "+strings.Join(report.Missing, ", "))
	}
	if len(report.Unexpected) > 0 {
		sort.Strings(report.Unexpected)
		lines = append(lines, "多出未登记的工具: "+strings.Join(report.Unexpected, ", "))
	}
	names := make([]string, 0, len(report.MissingFields))
	for name := range report.MissingFields {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, name := range names {
		lines = append(lines, fmt.Sprintf("%s 缺少入参字段: %s", name, strings.Join(report.MissingFields[name], ", ")))
	}
	t.Fatalf("MCP 工具面与契约不一致（docs/mcp-tools.md / internal/mcpadapter/surface.go）:\n  %s",
		strings.Join(lines, "\n  "))
}

// TestToolSurfaceCoversEveryCatalogEntry 防止只改 catalog 不改契约表：
// 目录里新增的工具必须在 surface.go 里登记，否则测试直接失败。
func TestToolSurfaceCoversEveryCatalogEntry(t *testing.T) {
	registered := make(map[string]bool, len(ExpectedToolSurface))
	for _, want := range ExpectedToolSurface {
		if registered[want.Name] {
			t.Fatalf("%s 在契约表里重复登记", want.Name)
		}
		registered[want.Name] = true
	}
	for _, spec := range agenttools.NewCore(nil).Tools() {
		if !registered[spec.Name] {
			t.Fatalf("工具 %q 已实现但未登记到 internal/mcpadapter/surface.go 的契约表", spec.Name)
		}
	}
}

// TestDragGuardFieldRemovalIsDetected 把 drag 的任一前台断言字段从工具面删掉，
// CompareSurface 必须报缺——防止 surface.go 与 catalog 一起漂移后反而“看起来一致”。
func TestDragGuardFieldRemovalIsDetected(t *testing.T) {
	full := listAdvertisedTools(t)
	// 硬编码契约表（surface.go）的 drag RequiredFields 也必须包含两个 guard 字段。
	for _, want := range ExpectedToolSurface {
		if want.Name != "drag" {
			continue
		}
		if !containsString(want.RequiredFields, "expect_window_title") || !containsString(want.RequiredFields, "expect_foreground_change") {
			t.Fatalf("hardcoded drag RequiredFields missing guard fields: %#v", want.RequiredFields)
		}
	}
	// 实际广告出来的 drag 工具面必须含两个 guard 字段（与 surface.go 契约表一致）。
	if !containsString(full["drag"], "expect_window_title") || !containsString(full["drag"], "expect_foreground_change") {
		t.Fatalf("advertised drag surface missing guard fields: %#v", full["drag"])
	}
	for _, field := range []string{"expect_window_title", "expect_foreground_change"} {
		mutated := make(map[string][]string, len(full))
		for name, props := range full {
			mutated[name] = props
		}
		mutated["drag"] = removeField(full["drag"], field)
		report := CompareSurface(mutated)
		if !containsString(report.MissingFields["drag"], field) {
			t.Fatalf("删除 drag.%s 应被报为缺失字段，实际 %v", field, report.MissingFields["drag"])
		}
	}
	// guard 字段只是新增参数，不是新增工具：工具总数仍由目录决定。
	if len(full) != ExpectedToolCount() || ExpectedToolCount() != 43 {
		t.Fatalf("工具总数漂移：实际 %d，期望 43", len(full))
	}
}

func removeField(fields []string, target string) []string {
	out := make([]string, 0, len(fields))
	for _, f := range fields {
		if f != target {
			out = append(out, f)
		}
	}
	return out
}

func containsString(haystack []string, needle string) bool {
	for _, item := range haystack {
		if item == needle {
			return true
		}
	}
	return false
}

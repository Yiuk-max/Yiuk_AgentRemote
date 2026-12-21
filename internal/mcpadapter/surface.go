package mcpadapter

// 本文件：MCP 工具面的"契约"——工具名集合与关键工具的必需入参字段。
//
// 为什么要有它：2026-11-30 真机测试时，本机安装的 yiuk-mcp.exe 是旧构建，
// 缺少代码里早已实现的 save_template / click_target / template_id / pick /
// source / wait_until_found，整条视觉链路被误判成"设备不支持"。
// 代码对、装的是旧二进制，这种事只能靠"把工具面钉死"来发现。
//
// 这里的清单是**独立于 catalog 的硬编码**（故意不从未自 catalog 生成，
// 否则两边一起漂移就永远不会报错）：
//   - 单测（contract_test.go）拿它校验代码；
//   - cmd/mcp-surface 拿它校验任意一个已构建的二进制。

// ToolSurface 描述一个工具的必需入参字段。
type ToolSurface struct {
	Name           string
	RequiredFields []string // 必须出现在 inputSchema.properties 里的字段
}

// ExpectedToolSurface 是当前 46 个工具及其关键字段的期望值。
// 新增/删除工具、或给关键工具加/改参数时，必须同步本表与 docs/mcp-tools.md。
var ExpectedToolSurface = []ToolSurface{
	// 设备与会话
	{Name: "list_devices"},
	{Name: "get_device_status"},
	{Name: "request_connection", RequiredFields: []string{"purpose"}},
	{Name: "get_session_status", RequiredFields: []string{"session_id"}},
	{Name: "list_sessions"},
	{Name: "takeover_session", RequiredFields: []string{"session_id"}},
	{Name: "close_my_sessions"},
	{Name: "close_session", RequiredFields: []string{"session_id"}},

	// 命令
	{Name: "run_command", RequiredFields: []string{"command"}},
	{Name: "execute_command", RequiredFields: []string{"session_id", "command"}},
	{Name: "get_command_result", RequiredFields: []string{"session_id", "request_id"}},
	{Name: "cancel_command", RequiredFields: []string{"session_id", "request_id"}},

	// 文件
	{Name: "download_file", RequiredFields: []string{"session_id", "remote_path"}},
	{Name: "upload_file", RequiredFields: []string{"session_id", "local_path"}},
	{Name: "list_dir", RequiredFields: []string{"session_id", "path"}},
	{Name: "stat_path", RequiredFields: []string{"session_id", "path"}},

	// 桌面
	{Name: "take_screenshot", RequiredFields: []string{"session_id"}},
	{Name: "screenshot", RequiredFields: []string{"session_id", "region", "marks"}},
	{Name: "click", RequiredFields: []string{"session_id", "x", "y"}},
	{Name: "move_mouse", RequiredFields: []string{"session_id", "x", "y"}},
	{Name: "drag", RequiredFields: []string{"session_id", "from", "to", "expect_window_title", "expect_foreground_change"}},
	{Name: "list_windows", RequiredFields: []string{"session_id", "include_hidden", "include_auxiliary", "process_name", "title", "limit"}},
	{Name: "window_at", RequiredFields: []string{"session_id", "x", "y", "screenshot_id"}},
	{Name: "inspect_window", RequiredFields: []string{"session_id", "handle", "pid", "query", "limit", "since", "include_offscreen", "screenshot", "annotate", "max_width"}},
	{Name: "window_action", RequiredFields: []string{"session_id", "handle", "pid", "action", "x", "y", "width", "height"}},
	{Name: "run_steps", RequiredFields: []string{"session_id", "snapshot_id", "steps", "observe"}},
	{Name: "scroll", RequiredFields: []string{"session_id", "snapshot_id", "direction", "ticks", "x", "y"}},
	{Name: "act_on_element", RequiredFields: []string{"session_id", "snapshot_id", "element", "action", "value"}},
	{Name: "browser_open", RequiredFields: []string{"session_id", "endpoint", "executable", "user_data_dir", "reuse_user_profile", "headless", "url"}},
	{Name: "browser_targets", RequiredFields: []string{"session_id", "endpoint", "type"}},
	{Name: "browser_snapshot", RequiredFields: []string{"session_id", "endpoint", "target_id", "query", "name", "role", "match", "limit", "offset"}},
	{Name: "browser_act", RequiredFields: []string{"session_id", "action", "snapshot_id", "element", "value", "key", "modifiers", "url", "target_id"}},
	{Name: "press_keys", RequiredFields: []string{"session_id", "keys"}},
	{Name: "type_text", RequiredFields: []string{"session_id", "text", "expected_focus_name", "expected_automation_id"}},

	// 视觉：这一组是历史事故的重灾区，字段必须齐全
	{Name: "find_on_screen", RequiredFields: []string{
		"session_id", "template_id", "source", "wait_until_found", "threshold", "region",
	}},
	{Name: "find_image", RequiredFields: []string{"session_id", "template_name", "region"}},
	{Name: "click_target", RequiredFields: []string{
		"session_id", "template_id", "pick", "detect_change", "settle_ms", "source",
	}},
	{Name: "save_template", RequiredFields: []string{"session_id", "region", "screenshot_id", "name"}},

	// 等待
	{Name: "wait", RequiredFields: []string{"ms"}},
	{Name: "wait_for", RequiredFields: []string{"session_id", "condition", "value"}},
	{Name: "wait_for_change", RequiredFields: []string{"session_id", "region", "timeout_seconds"}},
	{Name: "wait_until_stable", RequiredFields: []string{"session_id", "region", "timeout_seconds"}},
	{Name: "read_color", RequiredFields: []string{"session_id", "x", "y", "screenshot_id"}},
	{Name: "read_progress", RequiredFields: []string{"session_id", "region", "orientation"}},

	// 交互
	{Name: "ask_user", RequiredFields: []string{"session_id", "question"}},
	{Name: "get_user_reply", RequiredFields: []string{"session_id", "request_id"}},
}

// ExpectedToolCount 便于在报告里直接引用。
func ExpectedToolCount() int { return len(ExpectedToolSurface) }

// SurfaceReport 描述一次工具面比对的结果。
type SurfaceReport struct {
	ActualCount   int
	Missing       []string // 期望有、实际没有
	Unexpected    []string // 实际有、期望没有
	MissingFields map[string][]string
}

// OK 表示工具面与期望完全一致。
func (r SurfaceReport) OK() bool {
	return len(r.Missing) == 0 && len(r.Unexpected) == 0 && len(r.MissingFields) == 0
}

// CompareSurface 把"实际工具名 → inputSchema.properties 的键"与期望表比对。
func CompareSurface(actual map[string][]string) SurfaceReport {
	report := SurfaceReport{
		ActualCount:   len(actual),
		MissingFields: map[string][]string{},
	}
	expected := make(map[string]ToolSurface, len(ExpectedToolSurface))
	for _, want := range ExpectedToolSurface {
		expected[want.Name] = want
		if _, ok := actual[want.Name]; !ok {
			report.Missing = append(report.Missing, want.Name)
		}
	}
	for name := range actual {
		if _, ok := expected[name]; !ok {
			report.Unexpected = append(report.Unexpected, name)
		}
	}
	// 按期望表顺序输出缺失字段，报告更稳定。
	for _, want := range ExpectedToolSurface {
		properties, ok := actual[want.Name]
		if !ok {
			continue
		}
		have := make(map[string]bool, len(properties))
		for _, p := range properties {
			have[p] = true
		}
		for _, field := range want.RequiredFields {
			if !have[field] {
				report.MissingFields[want.Name] = append(report.MissingFields[want.Name], field)
			}
		}
	}
	return report
}

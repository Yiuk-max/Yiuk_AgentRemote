# 本 agent 自己的提示词（Self-assignment）

> 角色：唯一能接触真机（设备 `349443020` / `-Yiuk-`，Windows 2560×1600）的人，
> 同时负责一条编码线。文件归属见 [`../agent-tasks.md`](../agent-tasks.md) §2。
> 并行中的额外 agent 拿的是 `27 → 38`（输入层），文件集与本线不重叠。

## M1 工具面契约测试（`todo 39`）— 先做

背景：本地 `~/.pi/agent/bin/yiuk-mcp.exe` 曾是旧构建，缺 `save_template` /
`click_target` / `template_id` / `pick` / `source` / `wait_until_found`，
导致整段工具链被误判成"设备不支持"，白折腾半小时。

要做：

1. `internal/mcpadapter/server_test.go` 增加 golden 断言：
   - 工具名集合恰好 26 个（显式清单，顺序无关）；
   - `find_on_screen` 必须含 `template_id`、`source`、`wait_until_found`、`threshold`、`region`；
     `click_target` 必须含 `pick`、`template_id`、`detect_change`、`settle_ms`；
     `save_template` 必须含 `region`、`screenshot_id`；
   - 失败信息要指名"少了哪个工具/字段"。
2. 新增 `cmd/mcp-surface/main.go`（标准库，零依赖）：对任意 MCP 二进制发
   `initialize` → `notifications/initialized` → `tools/list`，打印工具数、
   缺失的工具名、关键 schema 字段是否齐全；退出码非 0 表示不达标。
   用途：换二进制、打包、CI 后自检。
3. `docs/development.md` 的「提交前检查」补两行命令说明。

验收：`go test ./internal/mcpadapter` 绿；`go run ./cmd/mcp-surface` 输出
`26 tools, surface OK`；故意用旧二进制（`~/.pi/agent/bin/yiuk-mcp.exe.bak-20261130`）
跑一次，必须报出缺失项并以非 0 退出。

## P2 视觉一致性（`todo 42 → 43`）

真机事实（可复现）：

- `click_target(text="哔哩哔哩", source="ocr", region=[0,120,400,180])` →
  `NOT_FOUND`，且 `data.source` 仍是 `uia`、没有 `requested_source`；
  同一帧 `find_on_screen(text="必应", source="ocr")` 能正常返回 `source=ocr`。
- `click_target(text="搜索或输入 Web 地址", control_type="Edit")` 查不到，
  正确可访问名是「地址和搜索栏」——hint 里没有任何现场线索，只能盲试。

要做：

1. `42`：让 `click_target` 与 `find_on_screen` 共用同一套 source 解析与回退
   （`vision/requestparser.cpp` 负责解析，`visionservice.cpp` 负责定位，
   `platformevents_vision.cpp` 负责信封）；响应补 `requested_source`，
   data 里说明最终使用的 source。
2. `43`：`NOT_FOUND` / `AMBIGUOUS_TARGET` 的 hint 附现场候选：
   同帧 UIA 命中的可访问名（≤5 个，按距离排序）、OCR 命中前 3 条；
   一行一条，不要把 UIA 树倒进去。
3. 单测：`qt-client/tests/vision_test.cpp` / `click_target_test.cpp` 覆盖
   "传入 ocr → 结果 source 必须是 ocr"、"查不到时 hint 含候选"。
4. 同步 `docs/mcp-tools.md` 的 `find_on_screen` / `click_target` 两段。

红线：0.03 歧义窗口、`threshold` 0.88、`STALE_SCREENSHOT` 语义、原生通道，
以及"一个 down 都不发"都不能动。

## M2 真机验收 runbook（`todo 29`、`40` 的前置）

把 11-30 那次手工链路写成可复跑的检查表 `docs/manual-acceptance.md`：

| 步骤 | 工具调用 | 期望 |
| --- | --- | --- |
| 1 | `list_devices` | 目标设备 online，capabilities 含 `vision.save_template` |
| 2 | `request_connection` | approved，TTL 写明 |
| 3 | `take_screenshot(max_width=2560)` | 1:1 坐标，返回 `screenshot_id` |
| 4 | `save_template(region 紧裁图标, screenshot_id)` | 返回 `template_id`，尺寸小于 region（M1 之后的紧裁能力） |
| 5 | `find_on_screen(template_id)` | 第一名分数 ≥0.9，第二名差值 >0.03 |
| 6 | `click_target(template_id, pick=unique)` | `clicked:true`，`changed:true` |
| 7 | `type_text` + `wait_for(window_title)` | 标题命中（如 哔哩哔哩） |

要求：每步记录实际返回的关键字段，失败时记错误码 + hint，附在 `todo.md` 旁边。

## M3 dock 点击排查（`todo 28`）

现象：MyDockFinder 的 dock 图标单击本应打开应用，但有一次 OpenCV 精确命中并点击后
窗口未出现（tooltip 证明点在图标上）；之后 Edge 处于"进程 22 个、无主窗口"的僵死态。
要做：

1. 复现：用 `click_target(template_id=dock 图标)` 连点 30 次，记录每次
   `foreground_title` / `changed_ratio` 与实际窗口；
2. 判定是输入注入（SendInput vs PostMessage）还是外部程序状态问题；
3. 结论写进 `handoff.md §7 踩过的坑`，需要改代码则回填 `todo.md`。

## M4 复验（等额外 agent 交付后）

- `expect_window_title` 不匹配时：鼠标未动、无按键、错误码 `FOREGROUND_MISMATCH`；
- `click_target(source=ocr)` 的 `data.source` 与 `requested_source` 一致；
- `NOT_FOUND` hint 能看到「地址和搜索栏」；
- 会话过期 → `SESSION_EXPIRED`；重连后 → 会话可用或 `SESSION_ORPHANED`。

## 完成后

更新 [`../agent-tasks.md`](..) §1 的状态列，把真机证据（截图/返回片段）附在提交说明里，
新发现的问题追加到 `todo.md`。

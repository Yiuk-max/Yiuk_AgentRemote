# 任务分工（2026-11-30，两人配置）

本文件是**唯一的任务看板**。缺陷编号对应仓库根 `todo.md`（24–44）。

可用人力：**本 agent（有真机）+ 1 个额外 agent**。因此不做五路并行，只切两刀：
额外的 agent 拿一条完全独立、文件不重叠的编码线；本 agent 拿"需要真机"的线 + 另一条编码线。

提示词（可直接整段交给 agent）：

- 额外 agent → [`prompts/for-other-agent.md`](prompts/for-other-agent.md)
- 本 agent → [`prompts/for-me.md`](prompts/for-me.md)

## 1. 分工总表

| 角色 | 任务线 | 编号 | 状态 |
| --- | --- | --- | --- |
| **额外 agent** | 输入与前台断言 | `27` → `38` | 已提交（`a2be3d5`），待 M4 真机复验 |
| **额外 agent** | 会话生命周期 + 上传幂等 | `24` → `44` → `41` → `26` | **已派发**（[prompts/for-other-agent-2.md](prompts/for-other-agent-2.md)） |
| 本 agent | 工具面契约测试 | `39`（M1） | **已完成**（`internal/mcpadapter/surface.go` + `contract_test.go` + `cmd/mcp-surface`；旧二进制实测报 24 个工具、缺 `click_target`/`save_template`/`find_on_screen` 三字段） |
| 本 agent | 视觉一致性 | `42` → `43` | 已提交（`b8a8633` 之后一笔），单测全绿；真机复验待 M4。注：`yiuk-click-target-test` 的等待用例偶发失败（前台被抢），需在安静桌面重跑 |
| 本 agent | 真机验收 runbook | `29`、`40`（M2） | 待开始 |
| 本 agent | dock 点击排查 | `28`（M3） | 待开始 |
| 本 agent | 对外交付复验 | `24`、`27`、`42`（M4） | 待开始（等对方交付后） |
| 额外 agent（第三批） | 精简与 E2E | `C1`/`C2`/`C3`/`C4`、`40` | 排队：等本 agent 的 `42→43` 合入后再开始 |

**为什么这样切**：三条线按"改哪一批文件"切开，互不重叠，可以同时改、各自提交、不用 rebase：

| 线 | 文件集 |
| --- | --- |
| 输入（已交付） | `qt-client/src/input/*`、`desktop_input.go`、`desktop_click.go` |
| 视觉（本 agent 在做） | `qt-client/src/vision/*`、`desktop_vision.go`、`desktop_screenshot.go`、`desktop_template.go` |
| 会话/上传（已派发） | `internal/platformclient/*`、`platform/core/handler*.go`、`sessionflow.cpp`、`activitypanel.cpp` |

提示词版本：[第一批 for-other-agent.md](prompts/for-other-agent.md)、
[第二批 for-other-agent-2.md](prompts/for-other-agent-2.md)、
[本 agent for-me.md](prompts/for-me.md)。

## 2. 文件归属（硬边界，越界前先问）

| 文件 | 所有者 | 说明 |
| --- | --- | --- |
| `qt-client/src/input/inputcontroller.{h,cpp}` | 额外 agent | 输入注入唯一入口 |
| `internal/agenttools/desktop_input.go`、`desktop_click.go` | 额外 agent | press_keys / type_text / click 的 handler |
| `internal/agenttools/desktop_click_target.go` | 额外 agent | 只为加 `expect_*` 参数；**不要动定位/歧义逻辑** |
| `qt-client/src/vision/*` | 本 agent | 含 `templatematcher.cpp`、`visionservice.cpp`、`requestparser.cpp` |
| `internal/agenttools/desktop_vision.go`、`desktop_screenshot.go`、`desktop_template.go` | 本 agent | 视觉/截图/模板 handler |
| `internal/mcpadapter/*` | 本 agent（M1） | 契约测试；额外 agent 只读 |
| `internal/agenttools/catalog.go` | **先到先得** | 谁加字段谁改，改完在 PR 说明里写一句；不得同时提交 |
| `docs/mcp-tools.md` | **先到先得** | 同上，按小节改（视觉段 / 输入段互不重叠） |
| `internal/platformclient/*`、`platform/core/*` | 谁先进队列谁拿 | 目前排队，未启动 |

## 3. 验收门禁（两份提示词里都写了一遍，这里只列一次）

```bash
gofmt -l internal cmd            # 必须为空
go vet ./... && go build ./...
go test -count=1 ./...
go run ./cmd/mcp-surface         # 26 个工具 + 关键字段（M1 交付后可用）

cmake --build qt-client/build-qt
qt-client/build-qt/yiuk-vision-test.exe
qt-client/build-qt/yiuk-nativeops-test.exe
qt-client/build-qt/yiuk-input-test.exe
```

真机验收（本 agent 负责，额外 agent 若具备 MCP 工具也可自测）：
`list_devices → request_connection → take_screenshot → save_template → find_on_screen /
click_target(template_id) → type_text`，并核对 `foreground_title`、`capture_source`、
`input_source`、`source`、`requested_source`。

## 4. 提交与汇报

一条任务线一次提交，中文提交信息：

```text
fix(input): press_keys/type_text 增加前台窗口断言

- 新增可选参数 expect_window_title，未命中返回 FOREGROUND_MISMATCH 且不发按键（todo 27）
- click / click_target 增加 expect_window_title / expect_foreground_change（todo 38）
- 同步 docs/mcp-tools.md「输入只发给前台窗口」段

验收：go test ./... 全绿；yiuk-input-test.exe 全绿；真机待 M4 复验
```

汇报必须包含：改了哪些文件、对应编号、验证了什么、**没验证什么及原因**、
发现的新问题（写进 `todo.md`，不要静默留着）。

## 5. 明令不要做的事

- 不放宽 `pick=unique` 的 0.03 歧义窗口、`threshold` 默认 0.88、模板配额上限。
- 不把视觉/输入退回 PowerShell 脚本路径（`find_on_screen`/`click_target`/`save_template` 必须原生）。
- 不用新抓的一张截图冒充旧 `screenshot_id`（`STALE_SCREENSHOT` 是契约）。
- 不在错误信息里塞窗口内容（标题可以，内容不行）。
- 不提交 `build/`、`Release/`、`tmp-*`、`platform-client.json`、`bin/*.exe`。
- 不改 `docs/archive/` 下的归档文档来"对齐现状"。

# worker-a 收件箱（append-only）

> PM 唯一写者；原文件无历史消息。本轮所有指令以此主工作树快照为准。

### b01-worker-a-001

```text
id: b01-worker-a-001
type: assign
task: T-24
owner: worker-a
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b01/worker-a
base: 4874521642539c89e93489341681c09fa9817542
commit: none
phase: 模型预检 → PM 确认后编码
```

## 目标与设计裁定

T-24：同一所有者使用过期会话时，在 janitor 清理前后稳定返回 `SESSION_EXPIRED`，明确提示重新 `request_connection`。根因已由 PM 核对：`session.Manager.Authorize` 在 TTL 检查之前拒绝非 approved/active 状态，导致 `Expire()` 已标记 expired 后变为 `ErrInvalidState`；`core/errors.go` 已有 ErrExpired 映射，无需另创错误码。

- 所有权检查保持最先；其他操作者访问过期会话仍是 `PERMISSION_DENIED`，不泄露状态、不恢复授权。
- 在 Authorize 状态判断中明确处理 `StatusExpired → ErrExpired`；approved/active 的 TTL 边界继续拒绝。
- 不在 Authorize 中抢先终态化，否则可能绕过 janitor 的通知、任务终止与凭据清理。
- 保持 pending/rejected/closed/interrupted 的既有错误语义，不因 ExpiresAt 已过去而统称 expired。
- `core/errors.go` 的过期文案明确说明重新申请会话；`platformclient/client.go` 收到 `SESSION_EXPIRED` 时可增加专用 Hint（重申请，不自动重放）。其他错误不受影响。
- 非目标：T-44 重连所有权、T-41 Qt UI、滑动续期、上传、宽泛状态机重构；不修改 Activate/Approve/Reject，若发现关联缺陷单独上报。

## 文件归属

只可写：
- `internal/platform/session/manager.go`（Authorize 小节）与 `manager_test.go`；
- `internal/platform/core/errors.go`（ErrExpired 文案）及新建 `errors_session_expiry_test.go`；
- `internal/platformclient/client.go`（sendStreamingRequest 错误转换小节），新建 `session_expiry_test.go`；
- 新建 `internal/platform/gateway/session_expiry_test.go`（复用现有网关模拟 harness，无真实设备）。

其余文件只读；新增需求先向 PM 申请。不改 catalog、docs、todo、其他角色测试。

## 验收断言

1. 可控时钟：TTL 之前授权正常，等于 TTL 和之后均 ErrExpired；Expire 前/后及重复调用一致。
2. 过期后 wrong-owner 仍 ErrNotOwner；不存在仍 ErrNotFound；pending/rejected/closed/interrupted 仍 ErrInvalidState；有效会话权限不足仍 ErrNoPermission。
3. Expire 仍返回待清理会话，保留 closed_at/close_reason=expired、清除 OperatorPassword；授权错误不能吞掉 janitor 清理。
4. 模拟平台协议层至少覆盖 execute_command / execute_native / upload / download 的过期拒绝，设备侧没有任何业务转发；使用项目已有 harness，无新部署或真实平台连接。
5. MCP/backend 可见 SESSION_EXPIRED 且提示 request_connection；不自动重新执行原操作，非过期错误不误标。

## 自测与交付

预检阶段仅检查分支/基线、阅读角色与任务，返回 ready/blocked，不编码、不测试。PM 确认实际运行模型后再 resume。
编码阶段：gofmt 检查本人文件；`go test -count=1 ./internal/platform/session ./internal/platform/core ./internal/platform/gateway ./internal/platformclient`；`go test -race -count=1 ./internal/platform/session ./internal/platformclient`（工具链不足如实阻塞）。任何 Qt/桌面 interop 环境变量必须清空，跳过项单列。
交付仅提交以上具体文件，给精确 SHA、实际命令与结果、未覆盖项与风险。自测不是最终验收。

依赖：与 T-45 无文件重叠；无须先等 B。参考 `todo.md`、`docs/key-architecture.md`、`docs/collab/protocol.md`、`docs/prompts/role-worker.md`、`internal/platform/core/janitor.go`、各 handler 的 Authorize 调用与 gateway 模拟测试。真机/部署/安装/提权均未授权。

### b01-worker-a-002

```text
id: b01-worker-a-002
type: decision
task: T-24
from: conductor
to: worker-a
base: 4874521642539c89e93489341681c09fa9817542
commit: none
summary: 已处理预检 ready；PM 已核对实际子会话 model_change 与 assistant 模型均为 deepseek/deepseek-v4-pro。已通过 Agent resume 批准范围内编码、自测与精确提交。
verified: clean branch/HEAD 由角色预检核对；PM 读取子会话模型元数据；无 fallback。
unverified: 尚无生产代码交付与验收结果；真机未授权。
need: 按 001 的文件边界/断言执行；交付即结束，不自动连做。
```

### b01-worker-a-003

```text
id: b01-worker-a-003
type: decision
task: T-24
from: conductor
to: worker-a
branch: work/b01/worker-a
base: 4874521642539c89e93489341681c09fa9817542
commit: 64db79048f6a8ce0ac888f31ed4a5ae9abd09595
summary: 已处理 A handoff；PM 已核对全部实际 diff，7 文件范围合规，交付冻结，转待验收。
verified: 工作树 clean；diff --check 干净；owner 优先及 Authorize 不抢先终态化保持。Worker gofmt/vet/build/targeted test/race 上报通过，未代替 Tester 验收。
unverified: 尚无独立 M1 结论；真实时钟等待用例待评估抖动风险；Qt/真机未授权未验证。
need: 已纳入 integration=ec88278873d16b9944a73a044ccbf6a2f017b7b3。Tester 先完成冻结版本 5908e3a 的 T-45 M1；PM 保留其测试报告历史后再派 T-24 新候选。A 保持冻结，不自动做后续 todo。
```

### b01-worker-a-004

```text
id: b01-worker-a-004
type: decision
task: T-24
from: conductor
to: worker-a
base: 4874521642539c89e93489341681c09fa9817542
commit: 64db79048f6a8ce0ac888f31ed4a5ae9abd09595
summary: 已处理Tester a688462报告：T24 M1在f88971f离线通过，生产无需打回。
verified: 报告/独立测试三文件实际diff已核对；四包test/vet及两包race通过证据已接收。
unverified: 最新组合候选M2/M3/M4未通过；证据补强交Tester处理。
need: A继续冻结等阶段结论，不自动开展后续todo。
```

### b01-worker-a-005

```text
id: b01-worker-a-005
type: assign
task: T-CLEAN-A
from: conductor
to: worker-a
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b01/worker-a
base: 0480513849eb6e721645234b51659700a6166597
commit: none
summary: 清点已处理，正式派会话测试大幅合并；PM已ff同步独立树至本base。仅session manager_test/pm expiry、platformclient session_expiry/pm expiry、core errors_session_expiry五路径可写。
verified: 四组重复已确认；仅删角色副本不足，须表驱动合并而非保留更长超集。
unverified: 清理未交付；M3最终仍未通过。
need: manager保留approved/active边界/owner/终态/清凭据；client一套紧凑计数mock保留code/Hint/no-replay，去固定12s与重复平台，真实janitor/四操作仍gateway负责。迁完独有断言删两pm副本；目标净减300+，不压缩可读性/丢断言。仅三包test/vet、session/client race，Qt opt-in清空。不改production/Qt/gateway/报告；具体断言、命令已Agent送达，精确SHA/LOC/映射交付。
```

### b01-final-decision

```text
id: b01-final-decision
type: decision
task: T24 / T45 / T-CLEAN-A-B
from: conductor
to: owner / worker-a / worker-b / tester
base: 4874521642539c89e93489341681c09fa9817542
commit: a52fd95d588ba57efbf123d88cb03fe6b334a840
summary: 已处理Tester最终报告fe8f59b；被测49bed1d六Go包/Qt nativeops/受控真机5分支通过，代码测试树一致性核对后已合main，todo同步。
verified: report-only diff核对，main与被测internal/qt-client/cmd/go.mod/go.sum完全一致；PM确认无测试残留进程；设备锁explicit released。最终测试净减844行（Worker合减866后精确断言补回22），删4重复文件。
unverified: 安装发布、外部平台端到端、其他三个旧Qt opt-in及历史T27/T38真机不纳入通过；本轮未重复全仓build/vet/test。
need: 本轮完成，角色停止，分支工作树保留不清理；后续todo重新派工。
```

### b02-worker-a-001

```text
id: b02-worker-a-001
type: assign
task: T-25 / T-44
owner: worker-a
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b02/worker-a
base: b5335fc30e9fa8c9d34d707a9389ad6fe118f98c
commit: none
```

目标（T-25 坐标空间）：
- take_screenshot / find_on_screen / click / click_target / move_mouse / drag 的结果统一带 `scale`（输出像素/物理像素，保留 4 位小数）、`coordinate_space:"screenshot"`、`coordinate_note`；原有几何字段与 screenshot_id 语义不变。
- 统一设备侧视觉抓帧：find / click_target / OCR 兜底抓帧时，若该会话已有最近一张快照，则沿用它的输出宽度（maxWidth），没有快照时才保持物理全宽。这样 bbox/center 与用户看到的那张图同一比例。
- 不改 STALE_SCREENSHOT / SCREENSHOT_REQUIRED 语义，不重抓冒充旧图，不改歧义窗口与模板配额。
- 具体字段形状、四舍五入和 Qt 抓帧入口由你按现有代码风格定；报告里写清楚实际契约。

目标（T-44 孤儿会话）：
- 当前连接已不再拥有一个仍在 approved/active 的会话（典型：平台抖动重连后 connection id 变了）时，返回 `SESSION_ORPHANED`，message 说明会话属于旧连接，hint 要求重新 request_connection；不自动恢复所有权、不改授权。
- 若 owner 连接仍然在线（真正的跨操作者访问）继续 `PERMISSION_DENIED`；SESSION_NOT_FOUND / SESSION_EXPIRED / INVALID_SESSION_STATE 不变。
- 需要新增只读查询（session 状态/owner、连接是否在线），保持并发安全，不泄露会话内容给非 owner。

可写文件（其它一律只读，越界先问 PM）：
- T-25：`internal/agenttools/desktop_state.go`、`desktop_screenshot.go`、`desktop_vision.go`、`desktop_click.go`、`desktop_click_target.go`、`desktop_input.go`、`desktop_input_native.go` 及对应 `_test.go`；`qt-client/src/vision/visionservice.cpp`（及必要的 `.h`）。
- T-44：`internal/platform/session/manager.go` 及 `manager_test.go`；`internal/platform/core/errors.go` 及 `errors_session_expiry_test.go`；`internal/platform/gateway/server.go`、`routes.go`、`session_expiry_test.go`；必要时 `internal/platformclient/client.go` 的 `SESSION_ORPHANED` Hint 与 `session_expiry_test.go`。
- 禁止：`internal/agenttools/catalog.go`、`docs/mcp-tools.md`、`README.md`、`todo.md`、`docs/collab/**`、Qt 的 platformevents / 上传 / 窗口枚举代码（Worker B 范围）。

验收（可实际验证）：
- T-25：响应含上述三字段且 scale 计算正确；find 在有旧快照时仍返回与旧快照同宽的帧（可用单测断言 maxWidth 透传）；旧字段与错误码不回退。
- T-44：gateway 测试覆盖「重连后旧会话 → SESSION_ORPHANED」与「另一在线连接 → PERMISSION_DENIED」两条分支，core 映射表更新；不连接真实平台。
- 自测只需：gofmt、`go build ./...`、`go vet` 改动包、`go test -count=1` 改动包（可含 race 但不必全量）、Qt 只编译（不跑抓屏/真机）。不要求全仓测试。
- 提交精确文件（不 `git add .`），`git diff --check` 干净；交付报告给出 commit SHA、文件、命令与结果、未验证项。

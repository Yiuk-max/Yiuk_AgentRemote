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
base: 87d435c7b30480d2817701e6979e6b17b572e30c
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

### b03-worker-a-001

```text
id: b03-worker-a-001
type: assign
task: T-31 / T-35
owner: worker-a
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b03/worker-a
base: c66aab821488fc5c216f21ffcffe2b738650b2f9
commit: none
```

目标（T-31 `take_screenshot` region + scale）：
- 新增可选 `region`（[left,top,right,bottom]，最新截图坐标，右下开区间）与 `scale`（0.1–4.0，默认 1.0，相对裁剪区物理像素的倍率）。
- 有 region 时：按最近一张快照几何把截图坐标映射为物理矩形 → 抓整屏 → 裁物理矩形 → 按 scale 缩放；返回的截图几何 left/top/screenWidth/screenHeight 必须是裁剪区的物理矩形，width/height 是输出尺寸，这样后续 click/window_at 用新 screenshot_id 能正确换算。
- 没有快照时 region 返回 SCREENSHOT_REQUIRED；region 越界 INVALID_ARGUMENT；region 与 max_width 同时给时明确 INVALID_ARGUMENT（不静默选一个）。没有 region 时保留现有 max_width 行为完全不变。
- 图像裁剪/缩放放在 Qt `vision/visionservice.*` 的 capture 路径，`platformevents.cpp` 的 `screen.capture` 只做参数透传；Go 侧 `internal/agenttools/desktop_screenshot.go` + catalog schema/描述同步。

目标（T-35 `save_template` auto_tighten）：
- 新增可选 `auto_tighten`（bool，默认 false）。为 true 时把裁剪区收缩到非背景包围盒：优先用 alpha 包围盒；无 alpha 时以裁剪区边缘最常见颜色为背景，去掉与背景差异像素占比 <1% 的行/列；至少保留 1×1。
- 返回实际 `region`，并带 `original_region` / `tightened`；配额、旧快照 STALE 语义、2048×2048 与 4 MiB 上限不变（按收缩后的图判断）。默认 false 时行为与现在完全一致。

可写文件：
- Go：`internal/agenttools/desktop_screenshot.go`、`desktop_template.go`、`catalog.go` 及对应 `_test.go`。
- Qt：`qt-client/src/vision/visionservice.{h,cpp}`、`qt-client/src/vision/screengrab.{h,cpp}`（如需裁剪 helper）、`qt-client/src/platformevents.cpp` **仅 `screen.capture` / `vision.save_template` 两个注册 lambda 区块**（不要动其它区块；Worker B 同时在同一文件改上传/close/input 注册）。
- 文档：`docs/mcp-tools.md` 的 `take_screenshot` / `save_template` 小节。
- 禁止：catalog 之外的平台代码、`internal/platform/**`、`internal/mcpadapter/surface.go`（字段不新增工具，由 PM 决定）、`todo.md`、`docs/collab/**`、Qt 视觉之外的文件。

验收：schema 接受新参数且旧参数行为不变；有/无快照的 region 错误码正确；裁剪后几何换算正确（单测可用纯函数级断言）；auto_tighten 在构造图上收缩正确、默认关闭不回退。自测：gofmt、`go build ./...`、`go test -count=1 ./internal/agenttools ./internal/mcpadapter`、Qt 只编译 `yiuk-vision`/`yiuk-device-assist`。不真机、不跑全仓。

### b02-final-decision

```text
id: b02-final-decision
type: decision
task: T-25 / T-44
from: conductor
to: worker-a
base: efa8aa2a8bf8e67984614d6c2c96b2c9f997e299
commit: aa8e13dbaa61817f014df29d515591120189a6ec + a7c1dd617d6f15c1efbc905551f8dbe01cb8a9e5
summary: T-25/T-44 已通过 Tester 独立验收（b02-m1.md 绑定 c80049d），并合入主线。
verified: 6 工具三字段、drag 覆盖、Qt inheritedMaxWidth、SESSION_ORPHANED 离线 owner 与在线跨操作者双分支均有实际单测通过。
unverified: 真机抓屏/点击未跑；不影响本轮离线结论。
need: A 冻结 b02，继续 b03 的 T-31/T-35。
```

### b03-dispatch

```text
id: b03-worker-a-001
type: assign
task: T-31 / T-35
from: conductor
to: worker-a
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b03/worker-a
base: 86b5708ed1cfdb2da58e816c09a4723c0635faef
summary: take_screenshot region+scale；save_template auto_tighten。文件与验收见 inbox 正文。
need: catalog/docs 归 A；platformevents.cpp 只改 screen.capture / vision.save_template 区块；不跑真机。
```

### b03-worker-a-002

```text
id: b03-worker-a-002
type: decision
task: T-31 / T-35
from: conductor
to: worker-a
commit: 45b225b8ab7cf677405e7b281870ff09c995636f + 19c5faa9d2b34f6e3ace64ebadb67d644be99f01
summary: T-31/T-35 已合入 integrate/b03 候选；PM 复核后要求并已完成的 save_template 单一实现去重已生效。
verified: region 物理矩形/缩放几何、auto_tighten 默认关闭与配额、Go 参数与错误分支单测，PM 已跑 build/test。
unverified: 真机抓屏与真实图像收缩未跑，交 Tester 标记未验证。
need: A 冻结，等 Tester 结论；T-32/T-33/T-34 下一轮再派。
```

### b03-final-decision

```text
id: b03-final-decision
type: decision
task: T-31 / T-35
from: conductor
to: worker-a
base: 86b5708ed1cfdb2da58e816c09a4723c0635faef
commit: 45b225b + 19c5faa
summary: T-31/T-35 经 Tester 独立验收通过（b03-m1.md 绑定 36e82bc），已合入主线。
verified: region/scale 参数与几何、auto_tighten 默认关闭/收缩/配额、Qt 合并树编译、四包 test 均通过。
unverified: 真机抓屏与真实图像收缩未跑。
need: A 冻结 b03，等 b04 派工。
```

### b04-worker-a-001

```text
id: b04-worker-a-001
type: assign
task: T-32 / T-33
owner: worker-a
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b04/worker-a
base: 846e9ffc59396a5bcae5e301c8b9909e5f7f473a
commit: none
```

目标（无 schema 变更，行为自动生效）：
- T-33 多尺度：`matchImage` 先按当前 1.0 匹配；若 1.0 的最高分低于阈值，再按 0.75 / 1.25 / 1.5 缩放模板搜索，取归一化最高分。命中项带 `scale`；payload 带 `scales_searched`（如 [1.0] 或 [1.0,0.75,1.25,1.5]）与最终 `matched_scale`。1.0 已达标时不额外搜索，保持现有性能与结果。
- T-32 alpha 掩膜：模板 PNG 的 alpha 有变化（存在 <255 的像素）时，用 alpha 生成 mask 走 `cv::TM_CCORR_NORMED` + mask；无 alpha 变化时保持现有 `TM_CCOEFF_NORMED` 行为完全不变。掩膜路径的阈值语义写进结果/文档说明；纯色/无纹理 hint 逻辑保留。
- Go 侧把 `matches[].scale`（命中缩放）与 `scales_searched` / `matched_scale` 透传到 `find_on_screen` 与 `click_target` 的结果；没有该字段时旧客户端输出不变。

可写文件：
- Qt：`qt-client/src/vision/templatematcher.{h,cpp}`、`qt-client/src/vision/visionservice.cpp` **仅 `matchImage` 及其调用的模板匹配区块**（不要动 `saveTemplate` / `loadTemplate` / 模板索引区块，Worker B 同时改那里）、必要时 `visionservice.h` 的 TemplateOptions/TemplateHit 结构。
- Go：`internal/agenttools/desktop_vision.go`、`desktop_click_target.go` 及对应测试。
- 禁止：catalog.go、docs/**、platformevents*.cpp、todo.md、Worker B 的文件。

验收：1.0 命中路径结果与现在一致；1.0 不达标时多尺度能命中并带回 scale；无 alpha 模板走旧算法；Go 输出字段在旧响应上为加性；单测覆盖多尺度选择与 alpha 掩膜分支（可用构造图/QImage 级纯函数，不依赖真实屏幕）。自测：gofmt、`go build ./...`、`go test -count=1 ./internal/agenttools`、Qt 只编译 `yiuk-vision`（OpenCV 静态库已配置）。不真机、不跑全仓。

### b04-cancelled

```text
id: b04-cancelled
type: decision
task: T-32 / T-33
from: conductor
to: worker-a
summary: 用户要求停止使用子 Agent，b04 取消。A 的工作树未产生提交（未改文件），已切回 work/b03/worker-a；work/b04/worker-a 分支已删除。
need: 不再派工；T-32/T-33 保留在 todo。
```

### b05-worker-a-001

```text
id: b05-worker-a-001
type: assign
task: T-47
owner: worker-a
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-a
branch: work/b05/worker-a
base: a3b50c6e394726836d6332fc431d9c9935092055
commit: none
phase: 编码 → 自测 → 交付
```

## 目标

Qt 客户端连平台时**能发现自己已经掉线**，并且**失败后一定继续重连**；状态机不允许停在
`connecting` 或伪装成 `connected`。用户上报的三个现象见
`docs/collab/b05-bug-diagnosis.md`（PM 已用假平台实测复现 D1、D2，D3 是残留 socket 的静默 return）。

这是**纯客户端**修复，**不改 Go 平台/网关**、不改协议帧格式与消息类型（仍用
`device_heartbeat`，平台本来就会回 `heartbeat_ack`）。

## 必须实现的契约

1. **入站存活检测**：记录"最近一次收到任意平台帧"的时间（任何 type 都算，包括
   `heartbeat_ack`/`pong`/`error`）。心跳照旧每 `heartbeatIntervalMs` 发一次；若超过
   `linkStaleMs` 没有任何入站帧 → 判定链路失效：停心跳、断开 socket、`state` 变
   `disconnected`、排程重连、发一次 `linkLost(reason)`。不允许依赖 TCP 自身超时
   （半开连接上写缓冲区能吞掉很久的心跳）。
2. **重连闭环**：任何一次建连失败（`ConnectionRefusedError`/`HostNotFoundError`/
   `SocketTimeoutError`/`RemoteHostClosedError`/`SslHandshakeFailedError`/WS 握手失败）都必须
   **排程下一次重试**，除非 `reconnectSuppressed_`。指数退避 1→2→4→8→16→30s（封顶 30s），
   连上（`device_registered`）后次数归零。`connecting` 状态不允许无限期悬空。
3. **建连超时**：单次建连（TCP+TLS+WS 握手+认证+注册）超过 `connectTimeoutMs` 未到
   `device_registered` → 主动放弃该 socket 并进入重连。
4. **`connectToPlatform()` 不再静默 return**：有残留 socket 时先清理（abort+deleteLater+
   置空）再建连；不得出现"既不建连也不改状态"的分支。
5. **断开必须可观测**：`disconnectFromPlatform()` 在四种状态（disconnected / connecting /
   authenticating / connected）下都要：停止心跳与重连排程、清空 socket、
   **总是** `emit stateChanged("disconnected")`（即使 `state_` 本来就是 disconnected），
   重复调用安全（不崩、不重复建连）。
6. **状态真实性**：只有"TCP 已连 + WS 握手完成 + 已认证 + 已注册 + 最近 `linkStaleMs` 内有
   入站帧"才是 `connected`；`isConnected()` 与新增 `linkAlive()` 结果必须一致。
7. **可测性**：把时间常量放进 `PlatformClient::Config`，默认值保持现有线上行为：
   `heartbeatIntervalMs=15000`、`linkStaleMs=45000`、`connectTimeoutMs=12000`、
   `reconnectBaseDelayMs=1000`、`reconnectMaxDelayMs=30000`。
   新增只读访问器：`bool linkAlive() const`、`int reconnectAttempts() const`、
   `int reconnectDelaySeconds() const`（无排程返回 0）。
   新增信号：`void linkLost(const QString &reason)`、
   `void reconnectScheduled(int delaySeconds, int attempt)`。

保留既有 `state()` 取值集合（`disconnected` / `connecting` / `authenticating` / `connected`），
不新增状态字符串——UI 侧由另一 Worker 按这四值渲染，PM 已锁定这个契约。

## 文件归属

只可写：

- `qt-client/src/platformclient.h`
- `qt-client/src/platformclient.cpp`
- 新建 `qt-client/tests/platform_link_test.cpp`
- `qt-client/CMakeLists.txt`：**只**在 `if(YIUK_BUILD_TESTS)` 块内新增
  `yiuk-platform-link-test` 目标与 `add_test`；另外用
  `if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform_link_acceptance_test.cpp")`
  守护一个同名模式的目标 `yiuk-platform-link-acceptance-test`（Tester 稍后自己放文件，
  这样 Tester 不必改 CMake）。不改其它 target、不改 install/package 逻辑。

禁止：`qt-client/src/mainwindow.*`、`platformlink.cpp`、`pages_settings.cpp`、
`sessionflow.cpp`（另一 Worker 的文件）；任何 Go 文件；`todo.md`；docs/*。

## 验收断言（离线、可重复、总时长 < 20s）

测试文件内含**进程内假平台**（`QTcpServer` + 手写 WebSocket 握手与帧编解码，QTcpServer 不做
WS 升级，需要自己算 `Sec-WebSocket-Accept`），不依赖外网、不依赖 Go、不碰真实桌面：

- A1 正常：`authenticate_player` → `authenticated`，`register_device` → `device_registered`，
  最终 `state()=="connected"` 且 `linkAlive()` 为 true。
- A2 **平台静默**（注册后停止回任何帧但保持 TCP）：配置
  `heartbeatIntervalMs=200, linkStaleMs=600`，断言 ≤2s 内出现 `state=disconnected`
  且 `linkLost` 被发射、`isConnected()==false`、随后有 `reconnectScheduled`。
  （回归 D1：现在这条永远不触发。）
- A3 **平台拒绝连接**（端口闭着，`connectTimeoutMs`/退避缩短）：断言连续出现
  ≥3 次 `connecting`→失败 循环，且服务端在 t≈1.5s 起来后客户端能自动 `connected`。
  （回归 D2：现在一次失败后就再也不重试。）
- A4 **服务端关闭连接**（注册后 RST）：断言自动重连并重新 `connected`，
  `reconnectAttempts()==0`。
- A5 `disconnectFromPlatform()`：在 connected 与 connecting 下各调用一次 → 立即
  `state=disconnected`；再调用一次仍安全且**再发**一次 `stateChanged`；
  之后 ≥2 个退避周期内不再出现 `connecting`（重连被抑制）。
- A6 `connectToPlatform()` 在残留 socket（失败后未清理）时仍能正常建连，不静默 return。

断言不得写成"等 45s 看结果"；用上面缩短的 Config 值，避免慢测。

## 自测命令（在自己的工作树）

```bash
cd E:/Yiuk_AgentRemote-worker-a
cmake -S qt-client -B build-b05-a -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DYIUK_BUILD_TESTS=ON \
  -DCMAKE_PREFIX_PATH=D:/QT/6.11.1/mingw_64 \
  -DCMAKE_CXX_COMPILER=D:/QT/Tools/mingw1310_64/bin/g++.exe \
  -DCMAKE_MAKE_PROGRAM=D:/QT/Tools/Ninja/ninja.exe
cmake --build build-b05-a --target yiuk-platform-link-test yiuk-device-assist
cd build-b05-a && ctest -R yiuk-platform-link-test --output-on-failure
```

`yiuk-device-assist` 必须能编译链接（证明头文件改动没破坏主程序）。不要提交 `build-*`。

## 交付

分支 `work/b05/worker-a`，只提交上述文件；报告提交 SHA、修改文件、A1–A6 实际输出、
未验证项（真机/真实平台端到端不做）、任何偏离契约的地方。找不到工具链或构建失败照实报阻塞，
不降低断言。不派生子 Agent，不操作真实桌面/平台会话，不改 main/看板。

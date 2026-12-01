# worker-b 收件箱（append-only）

> PM 唯一写者；原文件无历史消息。本轮主工作树快照为权威指令。

### b01-worker-b-001

```text
id: b01-worker-b-001
type: assign
task: T-45
owner: worker-b
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b01/worker-b
base: 4874521642539c89e93489341681c09fa9817542
commit: none
phase: 模型预检 → PM 确认后编码
```

## 目标与设计裁定

T-45：把 drag 的 `expect_window_title` / `expect_foreground_change` 接通 catalog → native arguments → native 回执校验 → MCP 响应。
PM 已读 `desktop_drag.go`、`desktop_input_native.go`、`qt-client/src/nativeops.cpp`：Qt 的 OperationTask 已从所有 operation arguments 登记 ForegroundExpectation，input::drag 投递点已支持断言，因此本切片只改 Go 接线，不改 Qt。

- catalog 新参数与 click 同契约：title 为非空、最长 200 字符；change 为可选 bool；说明 mismatch 不发送 down、change 不发生为 ok + verified=false。
- trim title；参数仅在非空或 change=true 时下发，省略两者的旧 native payload 和返回契约不变。
- 解析回执用指针区分字段缺失/false。显式 guard 时必须拿到 foreground_verified=true；change=true 还必须有 foreground_changed，否则沿用 foregroundUnverifiedError 的失败封闭语义。不把旧客户端沉默当通过，不改已存在的安全承诺。
- 透传 FOREGROUND_MISMATCH 错误及 data/hint；不存在 script fallback。native 返回成功仍必须 released=true，不能为了断言绕过抬起保证。
- 成功 guarded 响应带 foreground_verified、verified、expect_window_title（如有）；change 请求带 foreground_after / foreground_changed；未变化 verified=false，不谎报完成前台切换。
- 非目标：Qt 原生实现、keys/type 原生化、其他工具前台检查重构、视觉、坐标算法。
- 旧客户端可能在忽略 guard 后已执行输入：Go 只能拒绝宣称验证成功，不可在文档声称这能撤销已发生动作；真机安全性质留到获准后验收。

## 文件归属

只可写：
- `internal/agenttools/desktop_drag.go`、`desktop_drag_test.go`；
- `internal/agenttools/catalog.go` 仅 Drag 条目；`catalog_test.go` / `schema_test.go` 仅 drag 新断言（优先放 desktop_drag_test.go 避免扩大 diff）；
- `internal/mcpadapter/surface.go` 仅 drag 的 RequiredFields，以及 `contract_test.go` 仅对应缺字段负例；
- `docs/mcp-tools.md` 仅 drag 使用契约/新增参数说明。

以上公共文件本阶段独占给 B；不得改其他条目或 A 的文件，不改 todo、看板、协议，不创建 Tester 独立测试。

## 验收断言

1. 两字段在工具 schema 与构建后二进制 tools/list 中存在，非法类型、空白/超长 title 按 catalog 校验拒绝且没有 native 调用。
2. 非空 title trim 后精确下发；change=true 下发；省略/false 不新增参数；旧路径其他测试继续通过。
3. FOREGROUND_MISMATCH 不被包装成成功，保留 data 中 sent=false（mock 证据不等于真机零 down）。
4. foreground_verified 缺失/false 与 change 回执缺失均失败封闭；明确区分 true / false / absent。
5. change false → ok + verified=false，change true → ok + verified=true；有 title 且验证过可成功。
6. released=false、畸形结果、陈旧截图、越界、无能力依然拒绝，无脚本回退，不影响原先坐标与时长返回。
7. surface 独立硬编码字段已同步；删除任一 guard 字段的模拟 surface 应被检测出来，工具总数仍 26。

## 自测与交付

预检阶段仅核对分支/基线并阅读任务，返回 ready/blocked，不编码、不测试；PM 确认实际模型后 resume。
编码阶段：gofmt 本人文件；`go test -count=1 ./internal/agenttools ./internal/mcpadapter`；`go build -o bin/yiuk-mcp.exe ./cmd/yiuk-mcp && go run ./cmd/mcp-surface -exe bin/yiuk-mcp.exe -json`，只检测本工作树新构建。不连接平台、不运行桌面/Qt。
仅提交获准文件，交付精确 SHA、实际结果、未验证项。依赖：与 T-24 无重叠；引用 `todo.md`、协议、role-worker、desktop_foreground_test.go 与 nativeops.cpp。任何跨范围需求先提问。

### b01-worker-b-002

```text
id: b01-worker-b-002
type: decision
task: T-45
from: conductor
to: worker-b
base: 4874521642539c89e93489341681c09fa9817542
commit: none
summary: 已处理预检 ready；PM 已核对实际子会话 model_change 与 assistant 模型均为 deepseek/deepseek-v4-pro。已通过 Agent resume 批准范围内编码、自测与精确提交。
verified: clean branch/HEAD 由角色预检核对；PM 读取子会话模型元数据；无 fallback。
unverified: 尚无生产代码交付与验收结果；真机未授权。
need: 按 001 的文件边界/断言执行；交付即结束，不自动连做。
```

### b01-worker-b-003

```text
id: b01-worker-b-003
type: decision
task: T-45
from: conductor
to: worker-b
branch: work/b01/worker-b
base: 4874521642539c89e93489341681c09fa9817542
commit: f390a3af6c92c2145386c614a6aab5d90828dd1d
summary: 已处理 handoff；PM 核对实际 diff 后冻结交付，任务转待验收，已派 Tester M1 候选 5908e3a。
verified: 文件边界合规、工作树 clean、自测证据已接收。
unverified: 独立验收与真机尚未通过。
need: 保持提交冻结；不自行修复/新增任务，收到正式打回后再继续。
```

### b01-worker-b-004

```text
id: b01-worker-b-004
type: assign
task: T-45 R1
from: conductor
to: worker-b
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b01/worker-b
base: cba85273e26fd01e67b922b6fc14e8f278fd33c7
commit: none
summary: M1 正式打回已处理，Tester cba8527 报告及失败断言已核对并保留。PM 已 ff 同步 B 到 cba8527。仅改 desktop_drag.go 在显式 change 成功路径回 foreground_title=result.ForegroundTitle，及 Worker desktop_drag_test.go 回归；不改未 guarded 旧响应、不改独立测试/报告。按 Agent resume 已送达的自测命令交付新 SHA。
verified: git范围/status/diff-check及报告内容已核对；已通过Agent并行派发。
unverified: T24 M1 未出结论，T45 R1 未交付，M2未开始，M3未授权。
need: 仅范围内工作，精确提交与证据交付，不自行合入main。
```

### b01-worker-b-005

```text
id: b01-worker-b-005
type: decision
task: T-45 R1
from: conductor
to: worker-b
branch: work/b01/worker-b
base: cba85273e26fd01e67b922b6fc14e8f278fd33c7
commit: 5814ea8faa6fa6147284b3e16a36712a27d8dba5
summary: 已处理 R1 handoff；PM 核对完整真实 diff，仅获准两文件，独立测试未改，交付转待验收。
verified: clean/diff-check；生产只新增显式 change 分支的 foreground_title 一行；Worker 自测原失败用例/相关包test/vet/gofmt/new surface上报通过。
unverified: 独立R1复验未运行；Qt真机仍未授权。
need: 已纳入集成暂存136f5574a9e8ecb3bb7278ce63aabd0cf0a06cb5；Tester当前T24 M1仍固定f88971f，已steer通知不切版本。等T24报告纳入后再派新候选复验及M2。B保持冻结，不连做新todo。
```

### b01-worker-b-006

```text
id: b01-worker-b-006
type: assign
task: T45 R2
from: conductor
to: worker-b
base: 062f41e310038d9a027ab228ce164fc075db4808
commit: none
summary: M3空标题已真机复现，报告062f41e已核对并ff纳入/B已同步。仅nativeops.cpp checked+expectChange成功分支补foreground_title=actualTitle，及nativeops_test.cpp无输入回归。新构建若耗时只交SHA+未验证；不重建全项目、不跑Go、不操作桌面。
verified: 实际三文件diff与报告已核对，clean/diff-check；PM确认无fixture进程残留。
unverified: M3零down/matching/unchanged未运行，M4未放行。
need: 已通过Agent并行派发；保持文件边界，精确SHA交付，不自宣通过。
```

### b01-cleanup-001

```text
id: b01-cleanup-001
type: assign
task: T-CLEAN-B / T-CLEAN-A准备
from: conductor
to: worker-b / worker-a
base: 0480513849eb6e721645234b51659700a6166597
commit: none
summary: 用户要求大量清理测试。B已派合并desktop_drag与pm独立重复文件、surface与contract重复文件，仅4测试路径可写；A只读清点待后续明确派工。
verified: 清理前约2080行本轮新增测试，重复明显；QtR2 d644b75实际两文件diff已核对纳入，无新真机输入。
unverified: 清理未交付，QtR2仍待独立真机复验。
need: 模块单套永久测试，迁独有断言后删除角色批次重复文件；目标显著减量而非删失败断言。B仅两包test/vet，不跑Go全量/Qt；A不编码。保留所有历史报告提交，清理后统一定向验收。完整文件/断言/命令已Agent派发。
```

### b01-worker-b-007

```text
id: b01-worker-b-007
type: decision
task: T-CLEAN-B
from: conductor
to: worker-b
base: 0480513849eb6e721645234b51659700a6166597
commit: cfec57e362bbef888871c2329286d795de48e312
summary: 已处理交付，4路径合规，删除2份重复验收文件，996→593行净减403；PM已核对保留文件/映射并ff纳入integration。
verified: clean/diff-check，实际code已读；两包test/vet/gofmt自测证据接收。
unverified: 独立清理验收和QtR2真机未运行；标题断言从精确到非空的差异待统一核对，不预称覆盖完全不变。
need: B冻结不再自行扩改；等A后统一定向验收。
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

### b02-worker-b-001

```text
id: b02-worker-b-001
type: assign
task: T-26 / T-36 / T-37
owner: worker-b
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b02/worker-b
base: 87d435c7b30480d2817701e6979e6b17b572e30c
commit: none
```

目标（T-26 上传覆盖偶发失败）：
- 排查 `onPlatformFileUploadRequested` / `onPlatformFileUploadChunk` 的落盘收尾。当前是「先 QFile::remove(target) 再 QFile::rename(temp,target)」，Windows 上目标被占用/只读时会偶发失败，重试才好。
- 改成原子替换（例如 Windows `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)`，或等价实现）并对瞬态共享冲突做有界重试（3 次、间隔 50ms）；失败时保留原目标、删除临时文件并报明确错误，不静默成功。空文件路径复用同一 helper。
- 非 overwrite 的既有拒绝语义、分块序号/校验/配额逻辑不变；不改 Go 侧 upload 契约。

目标（T-36 list_windows）：
- 新增原生操作 `window.list`：EnumWindows 枚举顶层窗口，返回 handle、title、class、pid、process_name、rect（物理屏幕坐标 [left,top,right,bottom]）、minimized、visible、foreground；默认排除不可见窗口，可选 include_hidden、limit（1..500，默认 200）、truncated。
- 新增 Go 工具 `list_windows`（composed，走 NativeInvoker，无脚本回退；旧客户端 UNSUPPORTED_CLIENT），输出 `coordinate_space:"screen"`。

目标（T-37 window_at）：
- 新增原生操作 `window.at`：输入截图坐标 x/y + 可选 screenshot_id，复用最近快照几何换算为物理坐标，WindowFromPoint + GetAncestor(GA_ROOT) 返回该点下的窗口（同上字段）与 screen_x/screen_y；无快照 SCREENSHOT_REQUIRED，坐标越界 INVALID_ARGUMENT。
- 新增 Go 工具 `window_at`，输入与 click 同样的坐标基准（session_id、x、y、可选 screenshot_id），annotations 只读幂等。

可写文件（其它只读）：
- Qt：`qt-client/src/platformevents.cpp`（上传收尾 + 注册两个 window 操作）、新增窗口枚举实现文件（如 `qt-client/src/windowenum.cpp/.h`）、`qt-client/CMakeLists.txt`；需要时可在 `qt-client/tests` 加一个不碰真实桌面的纯函数测试。
- Go：新增 `internal/agenttools/desktop_windows.go` 及测试、`internal/agenttools/catalog.go`、`internal/mcpadapter/surface.go`（期望工具面 28 个与新字段）。
- 文档：`docs/mcp-tools.md` 两个工具小节、`README.md` 工具数量。
- 禁止：Qt 视觉/抓屏/共享上传以外的文件、`todo.md`、`docs/collab/**`、Worker A 的 agenttools 文件。

验收：
- 上传覆盖：同一目标连续 overwrite 上传多次成功；失败路径不破坏原文件；非 overwrite 仍报存在。Qt 客户端可编译。
- 窗口工具：schema 通过 `go test ./internal/agenttools`；`go build ./...`；重新构建当前 SHA 的 `bin/yiuk-mcp.exe` 后 `go run ./cmd/mcp-surface` 报 28 工具且新字段存在；Qt 目标编译通过。无真实键鼠/抓屏/平台测试，不要求真机。
- 提交精确文件，`git diff --check` 干净；报告 commit SHA、文件、命令与结果、未验证项。

### b03-worker-b-001

```text
id: b03-worker-b-001
type: assign
task: T-41 / T-46
owner: worker-b
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b03/worker-b
base: c66aab821488fc5c216f21ffcffe2b738650b2f9
commit: none
```

目标（T-41 设备端会话过期提示）：
- 平台在 janitor 过期时已经发 `close_session`（`code:"SESSION_EXPIRED"`）并推送 `session_status expired`（见 `internal/platform/core/janitor.go` / `delivery.go`，先核实，不重复造协议）。
- Qt 现在 `PlatformClient::closeRequested(sessionId)` 丢掉了 code/message，`onPlatformCloseRequested` 只写一句 activity。改为把 code/message 传到 MainWindow：code 为 `SESSION_EXPIRED` 时把会话标记为 `expired`（不是 closed），`showStatusMessage` + 托盘通知 + activity 明确“会话已过期，远程协助已停止”；`onPlatformSessionUpdated` 收到 `status=expired` 时也要有一次性用户可见提示（不要每次刷新重复弹）。
- 不改会话授权与过期时间；不新增协议帧（除非核实后发现平台确实没发 code）。

目标（T-46 原生键盘/文本通道）：
- 客户端新增原生操作 `input.keys`（参数：`keys` 为 VK 码整数数组，`repeat`、`interval_ms`）与 `input.type`（`text`、`method` type/paste、`press_enter`），注册在 `platformevents.cpp` 的 `setupNativeOperations`；全部在 SendInput/剪贴板之前走 `input::foregroundAllowsInput`，由现有 ForegroundExpectation 自动支持 `expect_window_title`（不匹配一个事件都不发）。
- `input.keys`：按下修饰键→主键→反向抬起，按 repeat/interval 重复；`input.type` method=type 用 `KEYEVENTF_UNICODE` 逐 UTF-16 单元发送（换行按 Shift+Enter，与脚本路径语义一致），method=paste 用剪贴板 Ctrl+V 并在结束后恢复原文本；`press_enter` 最后发 Enter。
- Go：`press_keys` / `type_text` 先走原生（`input.keys` / `input.type`），旧客户端 UNSUPPORTED 时回退现有脚本；结果 `input_source:"native"`，字段与返回契约不变。`internal/platform/core/handler_native.go` 白名单加入两个新操作。press_keys/type_text 的 schema 不变（无需改 catalog）。
- 明确非目标：不改按键解析规则（Go `parseKeyChord` 已是唯一解析），不改 click/drag/move。

可写文件：
- Qt：`qt-client/src/input/inputcontroller.{h,cpp}`、`qt-client/src/platformclient.{h,cpp}`、`qt-client/src/platformevents.cpp`（**仅** `onPlatformCloseRequested` / `onPlatformSessionUpdated` 的过期提示与 `input.*` 注册区块；不要动 `screen.capture` / `vision.save_template` 区块，Worker A 同时改那里）、`qt-client/src/platformlink.cpp`、`qt-client/src/mainwindow.h`（仅函数签名）。
- Go：`internal/agenttools/desktop_input.go`、`desktop_click.go`、`desktop_input_native.go`（如需）及对应测试；`internal/platform/core/handler_native.go`；`internal/platformclient/tools_native.go`（如需）。
- 禁止：catalog.go、docs/mcp-tools.md、README、todo.md、docs/collab/**、视觉捕获/模板/窗口工具代码。

验收：press_keys/type_text 在支持原生能力的设备上 `input_source=native`，旧客户端仍脚本回退；expect_window_title 不匹配时零事件；input.keys/input.type 在平台白名单中。自测：gofmt、`go build ./...`、`go test -count=1 ./internal/agenttools ./internal/platform/core ./internal/platformclient`、Qt 只编译 `yiuk-device-assist`。不真机、不注入真实键鼠。

### b02-final-decision

```text
id: b02-final-decision
type: decision
task: T-26 / T-36 / T-37
from: conductor
to: worker-b
base: efa8aa2a8bf8e67984614d6c2c96b2c9f997e299
commit: 39551f93585c3316a8615a5649fe9f401ddfcfd7 + 1b6f9f8baa544c0ef1613addb19ecadd92c6e9b4 + 91fd72b8837ed50830ca3f1a3ddebc0938b1fc0c
summary: T-36/T-37 首轮因平台白名单缺失打回，修复+补单测后 R1 通过（b02-m1-r1.md 绑定 e677301）；T-26 代码+编译通过。已合入主线。
verified: 三处操作名一致；agenttools/core/gateway 定向 test 通过；上传原子替换路径已核对。
unverified: 上传覆盖实机复现、窗口枚举真机/多显示器 DPI 未验证。
need: B 冻结 b02，继续 b03 的 T-41/T-46。注意 91fd72b 的实际落点是 b03 分支，PM 已 cherry-pick 为 e95678e 纳入 b02 候选。
```

### b03-dispatch

```text
id: b03-worker-b-001
type: assign
task: T-41 / T-46
from: conductor
to: worker-b
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b03/worker-b
base: 86b5708ed1cfdb2da58e816c09a4723c0635faef
summary: 设备端过期提示；原生 input.keys/input.type + 白名单 + 旧客户端脚本回退。
need: 不碰 catalog/docs；platformevents.cpp 只改 close/session-updated 与 input.* 注册区块；QClipboard 恢复；不跑真机。
```

### b03-worker-b-002

```text
id: b03-worker-b-002
type: decision
task: T-41 / T-46
from: conductor
to: worker-b
commit: 6a3d30f768189c82b2a32f7a8912cac82346db9c
summary: T-41/T-46 已合入 integrate/b03 候选；platformevents.cpp 与 Worker A 的改动自动合并无冲突。
verified: closeRequested code/message 透传、expired 去重提示、input.keys/input.type 注册与平台白名单、Go 原生优先+脚本回退均有实际 diff/单测；PM 已跑 build/test。
unverified: 真机键鼠注入与真实平台过期弹窗未跑；剪贴板非文本时不还原为已知行为。
need: B 冻结，等 Tester 结论；注意 91fd72b 属 b02 遗留，已单独记录。
```

### b03-final-decision

```text
id: b03-final-decision
type: decision
task: T-41 / T-46
from: conductor
to: worker-b
base: 86b5708ed1cfdb2da58e816c09a4723c0635faef
commit: 6a3d30f
summary: T-41/T-46 经 Tester 独立验收通过（b03-m1.md 绑定 36e82bc），已合入主线。
verified: 过期 code/message 透传与去重提示、input.keys/input.type 三处一致、前台断言先于输入、脚本回退不重复发送；Qt 合并树编译与四包 test 通过。
unverified: 真机键鼠注入与真实过期弹窗未跑；剪贴板非文本恢复为已知限制。
need: B 冻结 b03，等 b04 派工。
```

### b04-worker-b-001

```text
id: b04-worker-b-001
type: assign
task: T-34
owner: worker-b
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b04/worker-b
base: 846e9ffc59396a5bcae5e301c8b9909e5f7f473a
commit: none
```

目标（T-34 图标资源作为模板来源）：
- `save_template` 增加可选 `icon_path`（设备端绝对路径：.exe / .lnk / .ico），与 `region` 二选一（schema 用 anyOf；region 不再顶层必填；`screenshot_id` 只对 region 有效，与 icon_path 同给返回 INVALID_ARGUMENT）。
- 设备端从文件提取大图标（`SHGetFileInfoW(SHGFI_ICON|SHGFI_LARGEICON)`，.lnk 走 Shell 解析；失败回退 `ExtractIconExW`），HICON→带 alpha 的 QImage→PNG→沿用现有模板目录/索引/配额（100 个/32MiB/单 4MiB/2048×2048）。
- 返回：`template_id`、`width`、`height`、`size_bytes`、`source:"icon"`、`icon_path`；失败码 `ICON_UNAVAILABLE`（带 hint）、`INVALID_ARGUMENT`（路径/组合非法）。图标模板可直接给 `find_on_screen` / `click_target` 当 `template_id` 用。
- `auto_tighten` 只对 region 路径生效；图标路径忽略并明确（不静默当作 true）。

可写文件：
- Qt：`qt-client/src/vision/visionservice.cpp` **仅 `saveTemplate` / 模板保存与索引区块**、`visionservice.h`（新增 icon 方法与 TemplateOutcome 字段）、新增 `qt-client/src/vision/iconloader.{h,cpp}`、`qt-client/CMakeLists.txt`、`qt-client/src/platformevents_vision.cpp`（save_template 入口分发）。
- Go：`internal/agenttools/desktop_template.go`、`catalog.go`（SaveTemplate schema/描述）、对应测试；`internal/mcpadapter/surface.go` 如字段校验涉及则同步。
- 文档：`docs/mcp-tools.md` 的 `save_template` 小节。
- 禁止：templatematcher.*、visionservice 的 matchImage 区块（Worker A 同时改）、todo.md、其它平台/视觉文件。

验收：icon_path 与 region 互斥/必填任一；图标加载失败明确错误；模板配额/路径校验沿用；旧 region 调用完全不变。自测：gofmt、`go build ./...`、`go test -count=1 ./internal/agenttools ./internal/mcpadapter`、Qt 只编译 `yiuk-device-assist`。不真机、不解析真实文件图标。

### b04-cancelled

```text
id: b04-cancelled
type: decision
task: T-34
from: conductor
to: worker-b
summary: 用户要求停止使用子 Agent，b04 取消。B 的未提交改动（catalog.go/desktop_template.go/surface.go）已丢弃，工作树恢复干净并切回 work/b03/worker-b；work/b04/worker-b 分支已删除。
need: 不再派工；T-34 保留在 todo。
```

### b05-worker-b-001

```text
id: b05-worker-b-001
type: assign
task: T-48
owner: worker-b
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-worker-b
branch: work/b05/worker-b
base: a3b50c6e394726836d6332fc431d9c9935092055
commit: none
phase: 编码 → 自测 → 交付
```

## 目标

平台断线后，所有者界面**不能继续自称已连接**，且"断开平台 / 连接平台"按钮**永远不能是
无反应的空点击**；断线时界面要把残留的会话与模态框收干净。根因与实测证据见
`docs/collab/b05-bug-diagnosis.md`。底层"什么时候算掉线"由另一 Worker 在
`PlatformClient` 里修（D1/D2），**你不要动 platformclient.{h,cpp}**：你只保证
`PlatformClient::state()` 一变，界面就一定跟着变，并且按钮行为与状态严格一致。

## 必须实现的契约

1. **单一渲染入口**：新增 `MainWindow::refreshPlatformUi()`（`platformlink.cpp`），
   由 `updatePlatformState(state)`、按钮点击、以及 `platform->stateChanged` 共同调用；
   文案只由 `platform->state()` 决定：
   - `connected` → `平台：已连接`（绿色）/ `设备：平台在线` / 按钮 `断开平台`
   - `connecting` / `authenticating` → `平台：连接中`（灰）/ `设备：未注册` / 按钮 `断开平台`
   - `disconnected` → `平台：未连接`（灰）/ `设备：未注册` / 按钮 `连接平台`
   保留 `updatePlatformState(const QString &state)` 作为对外签名（`platformlink.cpp` 里的
   lambda 在用它），内部改为"记下 state 后调用 `refreshPlatformUi()`"。
2. **按钮永不 no-op**（`pages_settings.cpp`）：
   - 判定用 `platform->state()` + `platform->isConnected()`，与文案完全同源；
   - 两个分支都要给出可见反馈：`showStatusMessage("正在断开平台连接…")` /
     `"正在连接平台…"`；
   - 点击后**无条件**再调用一次 `refreshPlatformUi()`（不要只在状态变了才刷新）；
   - 不允许出现"既没断开也没连接"的路径：若 `state()` 与 `isConnected()` 互相矛盾，
     以"能断开就断开，否则连接"为序，并在状态栏说明。
3. **断线清理**（`sessionflow.cpp`）：
   - 现成的 `interruptPlatformSessions()` 保留语义（把平台会话标 `interrupted`），
     另外在链路失效时**关闭所有仍在 `exec()` 的模态对话框**，否则一个孤儿模态框会吞掉
     主窗口全部点击（这正是"点断开没反应"的一个可达路径：`showApprovalDialog()` 用
     `YiukDialog::exec()`，`certificateUntrusted` 里的证书框同理）。
     做法：把待批准的对话框存进 `QPointer<QDialog>` 成员（`mainwindow.h`）并在
     `exec()` 前后维护，断线时 `reject()`；确保证书框也走同一清理（可在
     `platformlink.cpp` 的 `certificateUntrusted` lambda 里登记/清理）。
     关闭必须**不**产生"用户拒绝了会话"的误导行为：`interruptPlatformSessions()` 已经先把
     状态改成 `interrupted`，`applySessionDecision()` 因此会早退，请保持这个顺序。
   - 断线时给一次可见提示：状态栏 + `trayIcon->setToolTip("Yiuk Device Assist — 平台未连接")`，
     恢复 `connected` 时把 tooltip 改回并刷新；窗口在托盘里时用
     `trayIcon->showMessage(...)` 提示一次（去重，按"每次掉线一次"计）。
4. **不得回退既有行为**：会话审批、活动面板、用户询问、`hasOtherLiveSession()`、
   设备页刷新、密码显示等逻辑不变；不要重构超出本任务的代码。

## 文件归属

只可写：

- `qt-client/src/platformlink.cpp`（`updatePlatformState` / 新增 `refreshPlatformUi` /
  `certificateUntrusted` 的模态登记）
- `qt-client/src/pages_settings.cpp`（平台按钮与相关连接）
- `qt-client/src/mainwindow.h`（新增成员/方法声明）
- `qt-client/src/mainwindow.cpp`（只在需要初始化新成员或托盘提示时）
- `qt-client/src/sessionflow.cpp`（`interruptPlatformSessions` + `showApprovalDialog` 的
  模态登记/清理）

禁止：`qt-client/src/platformclient.{h,cpp}`、`qt-client/tests/*`、`qt-client/CMakeLists.txt`、
任何 Go 文件、`todo.md`、docs/*。**不新增依赖 Worker A 的新 API**（`linkAlive()`、
`reconnectDelaySeconds()` 等本轮不用），只依赖 `state()` / `isConnected()`。

## 自测命令（在自己的工作树）

```bash
cd E:/Yiuk_AgentRemote-worker-b
cmake -S qt-client -B build-b05-b -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=D:/QT/6.11.1/mingw_64 \
  -DCMAKE_CXX_COMPILER=D:/QT/Tools/mingw1310_64/bin/g++.exe \
  -DCMAKE_MAKE_PROGRAM=D:/QT/Tools/Ninja/ninja.exe
cmake --build build-b05-b --target yiuk-device-assist
```

不要提交 `build-*`。不启动 GUI、不操真实桌面、不连真实平台。

## 交付

分支 `work/b05/worker-b`；报告提交 SHA、修改文件、每个契约点对应的代码位置
（文件:行）、构建结果、未验证项（界面观感/真机未验证）、与契约的偏差。
不派生子 Agent，不改 main/看板。

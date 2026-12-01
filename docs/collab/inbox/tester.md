# tester 收件箱（append-only）

> PM 唯一写者；原文件无历史消息。本轮主工作树快照为权威指令。

### b01-tester-001

```text
id: b01-tester-001
type: assign
task: T-24 / T-45（M0）
owner: tester
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-tester
branch: test/b01/tester
base: 4874521642539c89e93489341681c09fa9817542
commit: none
phase: 模型预检 → PM 确认后 M0 计划
```

## 范围与依赖

先只读核对工作树/基线和角色文件并返回 ready/blocked；此预检不写报告、不测试。PM 核对实际模型后 resume 准备 M0。

主工作树任务快照（只读）：
- `E:/Yiuk_AgentRemote/docs/collab/inbox/worker-a.md`：T-24 的设计、可写文件和 5 组断言；
- `E:/Yiuk_AgentRemote/docs/collab/inbox/worker-b.md`：T-45 的设计、可写文件和 7 组断言。

M0 仅在测试工作树新建 `docs/collab/reports/b01-m0-plan.md`，提交报告；不得改生产代码或 Worker 的单测。可读所有源码；独立测试文件预留给后续 M1：`internal/platform/session/pm_b01_expiry_acceptance_test.go`、`internal/platformclient/pm_b01_expiry_acceptance_test.go`、`internal/agenttools/pm_b01_drag_acceptance_test.go`、`internal/mcpadapter/pm_b01_surface_acceptance_test.go`；M0 不提前编写这些测试。

## M0 交付

逐条把任务断言映射为测试手段，区分纯离线、进程内模拟、受控回环测试与真实桌面/平台；列明局限、预期命令、不可被 mock 证明的性质。特别检查 expired 前后、wrong-owner 优先、janitor 仍清理、各种业务不转发；drag 省略兼容、缺回执失败封闭、抬起保证、surface 负例。

报告绑定当前基线，明确它只是计划，不是验收通过。T-45 必要真机项：受控 fixture 里 title mismatch 真正 zero-down、匹配可拖、切换/不切换结果，需用户许可与独占锁后另派，不运行。历史 T-27/T-38 真机项仍未验证，不自动纳入本轮通过。

## 阶段安排

任一 Worker 完整提交后 PM 会给精确 SHA 和同步指令再开展 M1，不等另一人。M0 报告提交会造成测试分支偏离基线，必须上报 SHA；后续由 PM 安排合入或新建阶段分支，禁止 reset 丢报告。
M2 预期 `gofmt -l internal cmd`、`go build ./...`、`go vet ./...`、`go test -count=1 ./...` 与相关 race、新构建 MCP surface，记录 SKIP/环境限制。清空所有桌面 Qt interop opt-in 环境变量；Go 内自建临时 harness 可测试，不连接用户实际平台/设备。

模型为 DeepSeek V4 Pro（不支持图片），不得声称目视验证图片。所有真机抓屏/UIA/输入/安装/提权/外部平台会话均未授权。
交付：报告提交 SHA、检查表摘要、环境风险、必须用户许可的清单。不得自行启动 M1/M2、合入 main 或改看板。

### b01-tester-002

```text
id: b01-tester-002
type: decision
task: T-24 / T-45 M0
from: conductor
to: tester
base: 4874521642539c89e93489341681c09fa9817542
commit: none
summary: 已处理预检 ready；PM 已核对实际子会话 model_change 与 assistant 模型均为 deepseek/deepseek-v4-pro。已通过 Agent resume 批准编写并提交 M0 计划（不测试）。
verified: clean branch/HEAD 由角色预检核对；PM 读取子会话模型元数据；无 fallback。
unverified: 尚无生产代码交付与验收结果；真机未授权。
need: 按 001 的文件边界/断言执行；交付即结束，不自动连做。
```

### b01-tester-003

```text
id: b01-tester-003
type: decision
task: T-24 / T-45 M0
from: conductor
to: tester
branch: test/b01/tester
base: 4874521642539c89e93489341681c09fa9817542
commit: a719b6bdec14708f905b71c01e19f31a9226a172
summary: 已处理 M0 交付；实际仅报告一个文件，clean；integration 已 ff 纳入以保留历史。报告为计划，不是验收结果。
verified: git show/diff-tree/status 与完整报告已核对。
unverified: 无生产候选或测试执行；M3 未授权。
need: 已 resume 修正 5 项表述：B1 用 Core.Call 校验入口；B3 不强求 mismatch=true；B5 区分请求 expect_foreground_change 与回执 foreground_changed；B6 旧截图预期 STALE_SCREENSHOT、无截图才 SCREENSHOT_REQUIRED；风险2不称 Expire 是整个状态机唯一终态入口。仅追加报告提交，不测试。
```

### b01-tester-004

```text
id: b01-tester-004
type: decision
task: T-24 / T-45 M0
from: conductor
to: tester
branch: test/b01/tester
base: 4874521642539c89e93489341681c09fa9817542
commit: 7dde7eb4bc940fe010bfa1b97b86e018540546bb
summary: 已处理 M0 修订交付，5 项实际 diff 均符合裁定；M0 计划确认完成，非代码验收通过。
verified: git show 确认仅报告 5+/5-；测试树 clean；integration 已 ff 纳入至 7dde7eb，完整保留报告历史。
unverified: 生产代码尚无交付与候选；尚未运行验收；M3 未授权。
need: Tester 不自行启动 M1；PM 在首个 Worker 可验收 SHA 到达并核对 diff 后派发精确候选与同步命令。
```

### b01-tester-005

```text
id: b01-tester-005
type: review-request
task: T-45 M1
from: conductor
to: tester
branch: test/b01/tester
base: 4874521642539c89e93489341681c09fa9817542
commit: 5908e3aee55446af1c116e5d289d61e2295a30d1
summary: B 交付 f390a3af6c92c2145386c614a6aab5d90828dd1d 已核对，合入 integration 冻结本候选。Tester 已 resume，不等 A。
verified: B clean，6 文件范围合规，实际 diff 和测试已读，diff --check 干净。Worker 自测 test/vet/gofmt/new MCP surface 上报通过，未视作独立验收。
unverified: M1 尚无结论；Qt 与真机未验证/未授权；guarded success 可能缺文档承诺 foreground_title，须独立断言。
need: 测试树先核对 clean HEAD=7dde7eb，再 merge --ff-only 本候选；仅写 agenttools/pm_b01_drag_acceptance_test.go、mcpadapter/pm_b01_surface_acceptance_test.go 与 reports/b01-m1-t45.md。按修订 M0 B1-B7 跑独立测试/局部 vet/新构建 surface；失败不改生产代码，报告绑定候选。完整执行指令已通过 Agent resume 送达；M3 未授权，不操作真实设备。
```

### b01-tester-006

```text
id: b01-tester-006
type: progress
task: T-24 / T-45 M1
from: conductor
to: tester
base: 4874521642539c89e93489341681c09fa9817542
commit: ec88278873d16b9944a73a044ccbf6a2f017b7b3
summary: A 已交付并纳入集成暂存，但当前 T-45 被测版本仍为 5908e3a，不授权切版本或提前验 A。
verified: A 实际 diff 与范围已核对；已通过 steer 发送保持当前候选的调度指令。
unverified: T-24 M1 / 组合 M2 尚未启动。
need: 先完成并提交 T-45 M1；PM 纳入测试/报告历史后明确派发新候选与 ff-only 同步命令，不 reset 丢提交。
```

### b01-tester-007

```text
id: b01-tester-007
type: review-request
task: T-24 M1
from: conductor
to: tester
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-tester
branch: test/b01/tester
base: f88971f51843dc3675f6ce6a84539c8fb017b040
commit: f88971f51843dc3675f6ce6a84539c8fb017b040
summary: 已处理 T45 打回 cba8527，PM 核对三文件范围/报告/独立用例并合入候选，B 并行修复。先 clean HEAD=cba8527 再 ff-only 到 f88971f；此候选冻结验 A=64db790，不中途同步B。仅 session/platformclient 的 pm_b01_expiry_acceptance_test.go 和 reports/b01-m1-t24.md 可写。按 M0 A1-A5 和 resume 指令执行四包 test/vet、session/platformclient race；纯内存/受控回环，无真实设备许可。已知T45失败不冒充T24新缺陷。
verified: git范围/status/diff-check及报告内容已核对；已通过Agent并行派发。
unverified: T24 M1 未出结论，T45 R1 未交付，M2未开始，M3未授权。
need: 仅范围内工作，精确提交与证据交付，不自行合入main。
```

### b01-tester-008

```text
id: b01-tester-008
type: review-request
task: T-45 R1 M1 / T-24证据补强 / M2
from: conductor
to: tester
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-tester
branch: test/b01/tester
base: 0ccf965c844d34dcb2c232c50413640d04ecb111
commit: 0ccf965c844d34dcb2c232c50413640d04ecb111
summary: 已处理T24 M1 a688462通过报告并核对实际三文件；纳入后冻结本候选，已resume先验T45 R1，通过才M2。
verified: T24报告/test实际内容、范围、clean与diff-check；integration完整保留报告历史。
unverified: R1复验/M2尚无结果，M3未授权；T24 active TTL/无隐式重放精确计数待补强。
need: 测试树clean HEAD=a688462后ff-only本候选。仅改两份Tester expiry独立测试与新建reports/b01-m1-t45-r1.md、b01-m2.md；drag独立测试只读。补active边界、janitor前后owner优先、业务单次发送/无隐式request_connection、INVALID_SESSION_STATE不误标。R1复验后同候选gofmt/build/vet/test全量、platform全包和platformclient race、新构建surface。清空Qt opt-in，记录SKIP，禁止真机/真实平台/生产修改。完整细则已通过Agent送达。新测试提交纳入后须再验最终候选，不自宣M4。
```

### b01-tester-009

```text
id: b01-tester-009
type: review-request
task: T-45 M3
from: conductor
to: tester
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-tester
branch: test/b01/tester
base: 1e380c0aa49285e27333c8c1222ca18243816c6f
commit: 1e380c0aa49285e27333c8c1222ca18243816c6f
summary: 已处理离线收尾交付1e380c0（四文件diff已核对，ff纳入），用户已授权真机，device-session.lock独占给Tester。已resume正式M3：本机受控Qtfixture+真实MainWindow handler+localbridge+Go Core。
verified: T45 R1及Go M2离线通过报告已核对；新增active/owner/帧计数/Hint测试已读。
unverified: 真机零down/匹配drag/change/title尚无结果；Qt空标题风险待真机，生产未合main。
need: 仅userquestion_interop.cpp新增--drag fixture、pm_b01_drag_qt_test.go、新M3报告和M2准确性更正可写；新建Tester build-b01-m3编译当前Qt，不用旧exe。优先复现Qt成功无foreground_title，失败保留证据不修production。M2不得凭非verbose输出声称无SKIP，Qt opt-in默认skip须明记；用户已授权不再误写未授权。操作只限fixture、自有进程/临时bridge，无安装提权外部设备无关应用，恢复清理并上报精确SHA与实际证据。完整命令/范围已Agent送达。
```

### b01-tester-010

```text
id: b01-tester-010
type: assign
task: M3测试准备修订
from: conductor
to: tester
base: 062f41e310038d9a027ab228ce164fc075db4808
commit: none
summary: 已接收062f41e打回，当前不再注入输入；仅现有fixture/pm_b01_drag_qt_test.go及新b01-m3-test-notes.md可写。matching传title、changed显式arm-switch、unchanged、物理up、cursor恢复、窗口避让和子测试错误归属最小修订。准备提交即交回，等B修复后PM再派新候选一次增量定向复验。
verified: 实际三文件diff与报告已核对，clean/diff-check；PM确认无fixture进程残留。
unverified: M3零down/matching/unchanged未运行，M4未放行。
need: 已通过Agent并行派发；保持文件边界，精确SHA交付，不自宣通过。
```

### b01-tester-011

```text
id: b01-tester-011
type: decision
task: T45 M3测试准备
from: conductor
to: tester
base: 062f41e310038d9a027ab228ce164fc075db4808
commit: de36b79ac83b7b3cebc9f76dd94f691561a1e0f9
summary: 已处理准备交付，PM核对三文件完整diff/notes、clean与diff-check并ff纳入integration。未运行新输入，不算M3通过。
verified: controlled arm-switch/matching title/unchanged/物理up/cursor恢复/窗口避让/子测试归属实际修改已读；Worker B R2仍待交付。
unverified: 修复后M3尚未运行；无最终放行。notes关于SKIP时间需注意原M2只有3个Qt opt-in，drag测试是后新增。
need: Tester不自行同步或启动真机；等B精确SHA后PM派一次增量构建和短矩阵，不重复Go全量、不扩设施。
```

### b01-tester-012

```text
id: b01-tester-012
type: review-request
task: T-CLEAN-A/B + T45 R2 M3 focused final
from: conductor
to: tester
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-tester
branch: test/b01/tester
base: a1221b8169d7695cc46a85d0f826ed2d12c4c716
commit: a1221b8169d7695cc46a85d0f826ed2d12c4c716
summary: A1653483净减463+Bcfec57e净减403=866行，四重复文件已删；PM核对范围/完整保留测试/diff-check，合并冻结本候选。已resume单轮定向收尾。
verified: Worker三包test/vet两包race和B两包test/vet上报通过；QtR2生产1行保留。
unverified: 独立清理覆盖和QtR2真机未通过，main未合入。
need: clean从de36b79 ff-only；仅drag/contract现有测试少量精确断言修复，先提交新SHA后测试。六相关Go包一次test、Qt现有build增量两target、nativeops-test及一次5真机分支；不Go全量不扩fixture。仅新final-focused报告；设备锁独占归Tester，严格自有窗口输入/cleanup。完整命令范围已Agent送达，报告-only变化用代码测试tree一致性核对。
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

### b05-tester-001

```text
id: b05-tester-001
type: assign
task: T-49
owner: tester
model: deepseek/deepseek-v4-pro
worktree: E:/Yiuk_AgentRemote-tester
branch: test/b05/tester
base: a3b50c6e394726836d6332fc431d9c9935092055
commit: none
phase: M0 计划 → 等 PM 给出候选 SHA 后 M1
```

## 本轮背景

用户上报：平台断联后 Qt 客户端仍显示"平台：已连接"，点"断开平台"没反应，实际早已断开。
PM 已实测复现并写成 `docs/collab/b05-bug-diagnosis.md`（D1 无入站存活检测、D2 建连失败后零重试、
D3 残留 socket 静默 return + 孤儿模态框）。

- worker-a（T-47，`work/b05/worker-a`）：`qt-client/src/platformclient.{h,cpp}` 存活检测 + 重连闭环
  + `qt-client/tests/platform_link_test.cpp`（进程内假平台，A1–A6）+ CMake 里
  `yiuk-platform-link-test` 与由 `if(EXISTS ...)` 守护的 `yiuk-platform-link-acceptance-test`。
- worker-b（T-48，`work/b05/worker-b`）：`platformlink.cpp` / `pages_settings.cpp` /
  `sessionflow.cpp` / `mainwindow.h` 的界面状态、按钮不可 no-op、断线清理模态框。

## M0：现在就可以准备（不需要候选代码）

产出检查表草稿，列出每条断言与判定方法。契约（PM 锁定，两个 Worker 都以此为准）：

1. `state()` 仍只有 `disconnected|connecting|authenticating|connected`；`connected` ⇒ 链路真的活着；
   `connecting` 不代表存活。
2. 平台静默（TCP 保持打开但不回任何帧）→ 最迟 `heartbeatIntervalMs + linkStaleMs` 内变成
   `disconnected`，并排程重连。
3. 建连失败（端口拒绝/不可达/握手超时）→ 不允许无限期停在 `connecting`，必须按指数退避持续重试；
   服务端恢复后能自动重新 `connected`。
4. `disconnectFromPlatform()` 四种状态下立即 `disconnected`、停心跳与排程、重复调用安全，
   且**即使状态本来就是 disconnected 也要再发一次 `stateChanged`**（UI 刷新依赖它）。
5. 界面文案/按钮只由 `state()` 推导；点击两个分支都有可见反馈，没有"既不断开也不连接"的路径。
6. 断线时：平台会话标 `interrupted`、`exec()` 中的模态框被关闭、托盘提示一次且恢复后复位。

## M1：拿到 PM 给的候选 SHA 后

- 允许新建**独立**测试 `qt-client/tests/platform_link_acceptance_test.cpp`（CMake 目标已由
  worker-a 用 `if(EXISTS ...)` 守护，你只需放文件）。要求：自己的假平台实现（不要复用 A 的
  测试代码），至少覆盖：A) 平台静默 → ≤2s（用缩短的 Config）判定掉线并排程重连；
  B) 端口拒绝后 ≥3 次重试，服务端起来后自动 `connected`；C) `disconnectFromPlatform()`
  在 connected/connecting 下都立即 disconnected、且再发一次 `stateChanged`、之后不再自动重连。
  断言必须看实际发出的信号序列，不许"等一会儿看没崩"。
- 独立跑 worker-a 的 `ctest -R yiuk-platform-link-test`，但**不把 A 的通过当作你的结论**；
  审查 A 的测试是否弱化断言（例如只看最终状态不看 `reconnectScheduled`/`linkLost` 次数）。
- 审查 worker-b 的实际 diff（只读）：文案是否只由 `state()` 推导、按钮是否可能无反应、
  断线清理是否可能误标"用户拒绝"、托盘去重是否正确。给出可复现的代码位置论证。
- Qt 构建：`build-b05-tester`，`cmake --build ... --target yiuk-device-assist
  yiuk-platform-link-test yiuk-platform-link-acceptance-test`。

## 明确不在本轮范围

- 真实平台端到端（Gateway+core+Redis+TLS 证书）、真机界面观感、公网丢包链路。不要自行起平台进程
  或操作真实桌面；这些需要 PM 转达用户许可。未做的项按"未验证"记录，不要写成通过。
- 不修生产代码、不改 Worker 的测试文件、不改看板/main。

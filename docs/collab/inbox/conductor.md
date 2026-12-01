# conductor 收件箱（append-only）

> 只追加，不修改历史条目。一条一个 `### MSG-xxxx` 块，格式见 [../protocol.md](../protocol.md) §4。
> 指挥处理完一轮后，把已处理条目整块移到 `archive/YYYY-MM-DD/conductor.md`。


### b01-conductor-001

```text
id: b01-conductor-001
type: decision
task: T-24 / T-45 / M0
from: conductor
to: owner
base: 4874521642539c89e93489341681c09fa9817542
commit: none
summary: 已处理 A/B/Tester 三份预检 ready；4 个持久工作树已创建；三者实际运行 DeepSeek V4 Pro 已核对并分别 resume。
verified: 主线启动前干净；模型列表含指定模型；子会话 JSONL model_change 和 assistant 模型均匹配，无父模型回退。
unverified: 开发/测试交付尚无；无集成候选；真机未授权。
need: 首个 Worker 交付后 PM 核对 diff/SHA 并派 M1；M0 报告提交保留，不强制 reset 测试分支。
```

### b01-conductor-002

```text
id: b01-conductor-002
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

### b01-conductor-003

```text
id: b01-conductor-003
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

### b01-conductor-004

```text
id: b01-conductor-004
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

### b01-conductor-005

```text
id: b01-conductor-005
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

### b01-conductor-006-worker-b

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

### b01-conductor-006-tester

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

### b01-conductor-007

```text
id: b01-conductor-007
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

### b01-conductor-008

```text
id: b01-conductor-008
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

### b01-conductor-009

```text
id: b01-conductor-009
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

### b01-conductor-010-worker-b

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

### b01-conductor-010-tester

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

### b01-conductor-011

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

### b01-conductor-clean-a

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

### b01-conductor-clean-b-result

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

### b01-conductor-clean-final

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


### b05-conductor-001

```text
id: b05-conductor-001
type: decision
from: owner
to: conductor
base: a3b50c6e394726836d6332fc431d9c9935092055
summary: 不派 Tester、不派新子 Agent；b05 已启动的两个 Worker 保留跑完，本轮验收与集成由 PM 自己完成。
impact: T-49 不派发；PM 自行编写独立断言、构建与测试并给出结论，明确标注"非 Tester 独立验收"。
next: 后续轮次主 Agent 自己写代码，不再启动 worker/tester。
```

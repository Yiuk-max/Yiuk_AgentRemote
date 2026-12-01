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

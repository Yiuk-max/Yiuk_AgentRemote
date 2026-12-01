# 项目经理 / Worker / Tester 协作协议

> 团队：当前主 Agent 任项目经理（PM / Conductor），两个 DeepSeek Worker 分支开发，一个 DeepSeek Tester 阶段验收。
> 分工与阶段定义以 [`../agent-tasks.md`](../agent-tasks.md) 为准；动态状态仅以 [`board.md`](board.md) 为准。

## 1. 角色边界

| 角色 | 职责 | 不得做 |
| --- | --- | --- |
| 用户（Owner） | 确认需求、重大契约/安全决策、真机与危险操作许可 | 不要求用户承担日常协调 |
| PM（Conductor） | 拆任务、定断言、分文件、建分支、协调依赖、收集进度、组织集成、更新看板、汇报 | 代写生产代码、代替 Tester 宣布通过 |
| Worker A/B | 各自在独立分支编写分配范围的代码和单测、自测、提交、修复打回项 | 越界、改看板、合入 main、给自己最终验收 |
| Tester | 独立测试计划、单任务验收、阶段集成回归、报告和补充用例 | 改生产代码、削弱断言、合入 main |

三个子 Agent 的 `.pi/agents/{worker-a,worker-b,tester}.md` 均在 YAML frontmatter 固定 `model: deepseek/deepseek-v4-pro`，由扩展加载，优先于调用参数。该模型已在本机模型列表核实登记可用，未作 API 连通性测试。启动前核对 `/agents` 有效模型与实际运行模型；包可能在模型不可用时回退父模型，本项目禁止继续以该回退运行，必须停止并报告。

## 2. 任务状态机

```text
待办 → 已派发 → 进行中 → 待验收 → 完成
                    ↑       │
                    └─ 打回 ┘
任一非终态 → 阻塞 → 原阶段（条件解除后）
```

- **只有 PM 更新看板状态**。Worker 的提交 + handoff 触发待验收；Tester 的证据触发通过或打回。
- 一个任务同一时刻只有一个开发 owner；Tester 独立验收，不是第二个生产代码作者。
- 任务通过不代表已合入 main；看板另外记录集成候选、测试阶段与主线合入 SHA。
- 阻塞立即上报；任务范围超出一个可验收切片时由 PM 拆小，不让 Worker 无限扩展。

## 3. 派发必填项

```text
task: T-<编号>
owner: worker-a | worker-b | tester
model: deepseek/deepseek-v4-pro（由角色 frontmatter 固定）
worktree: <绝对路径>
branch: <分支>
base: <基线 SHA>
goal: <行为变化与明确的非目标>
files: <可写文件/小节；含单测>
dependencies: <依赖提交/公共文件归属/许可>
acceptance: <可以实际验证的断言>
verification: <自测命令、独立验收与必要真机项>
references: <文档与关键代码路径>
```

缺文件边界、基线或验收标准时不启动编码。PM 读懂任务后再派发，不能只说“找问题并修好”。

## 4. 工作树与集成

具体命名、建树命令见 [`../agent-tasks.md`](../agent-tasks.md) §3。

1. PM 先确认主工作区状态与基线，再创建持久的 Worker A/B、integration、Tester 工作树。
2. 子 Agent 的所有文件读写、命令都指向所分配的绝对工作树；不在主目录写代码。不再额外开启工具自动临时 worktree。
3. Worker 只提交自己的文件。交付后冻结该任务 SHA，下一任务等 PM 指令。
4. PM 核对实际 diff、提交和自测证据，将精确提交按依赖顺序合入 `integrate/<batch>`，不提前合入 main。
5. Tester 在干净测试分支执行 `git merge --ff-only <candidate-sha>` 等 PM 明确给出的同步命令。测试分支已有独立测试/报告提交导致不能快进时，先由 PM 安排合入或新建阶段分支，不使用强制 reset 丢提交。
6. Tester 报告绑定候选 SHA。PM 将补充测试提交纳入新候选后，安排针对新候选复验；只有全部必需门禁通过才合入 main。
7. 冲突由对应 Worker 在分支上解决并重新交付，PM 不临时修改生产代码消冲突。

禁止强推、重写共享历史、整仓 stash、覆盖他人改动、提交构建产物和凭据。清理工作树/分支前确认提交保留，未经许可不删除未提交内容。

## 5. 共享控制面与通信

Git 工作树里的文件是隔离的：**Worker 在自己工作树改 inbox/locks，不会自动同步给其他工作树**。因此采用以下分工：

- 运行时通知：PM 通过普通 `Agent` 启动 Worker A/B；完成通知自动返回，追加指令可用 `steer_subagent`，已结束任务可 resume。不要忙等或循环轮询。
- 持久记录：PM 把任务派发、上报和裁定同步写入**主工作树**的 `docs/collab/`。子 Agent 的最终 handoff/review-result 是权威输入；不能假设本地 inbox 已送达。
- 长任务的中途消息：子 Agent 可向 PM 提供的主工作树绝对路径中、自己唯一写入的 outbox 追加进度；PM 在自然检查点读取。需要答复时结束当前子任务并交付 `blocked/question`，由 PM 回复后 resume，不在原地无限等待。
- 不声称进度消息会自动唤醒 PM；通知工具不可用时，由 PM 在下一检查点读取或由用户转达。

控制文件：

```text
docs/collab/
  board.md                   PM 唯一写者：动态状态
  protocol.md                PM 维护：执行规则
  inbox/
    conductor.md             PM 汇总 Worker/Tester 上报，唯一写者 PM
    worker-a.md              PM 派发与答复，唯一写者 PM
    worker-b.md              PM 派发与答复，唯一写者 PM
    tester.md                PM 派发与答复，唯一写者 PM
    archive/                 历史消息，保留追溯
  outbox/                    运行时按需创建；位于主工作树
    worker-a.md              只由 Worker A 追加
    worker-b.md              只由 Worker B 追加
    tester.md                只由 Tester 追加
  reports/                   Tester 在测试分支提交的验收证据
  locks/                     主工作树的共享资源锁，PM 管理
```

子 Agent 只读任务中给出的当前控制面快照；自己的工作树中旧看板不视为最新指令。禁止多个角色同时追加同一个 inbox 来假设“append 就不会冲突”。

消息格式（派发/交付都包含任务与版本）：

```text
id: <批次-角色-序号>
type: assign | progress | handoff | blocked | question | review-request | review-result | decision
task: T-<编号>
from: worker-a
to: conductor
branch: work/<batch>/worker-a
base: <SHA>
commit: <SHA；无提交写 none>
summary: <做了什么/卡在哪里>
verified: <命令与实际结果>
unverified: <未覆盖与原因>
need: <需要谁做什么>
```

PM 对消息追加“已处理 / 对应裁定 / 新阶段”记录，不悄悄删除历史。

## 6. 资源与文件冲突

- **文件**：派发时分配到具体文件/小节，公共文件每阶段只有一个被批准的 Worker。发现越界需求先停该处修改并提 question；仍可做范围内独立工作。
- **构建**：各工作树使用自己的构建目录、缓存配置和测试二进制；不共用 `qt-client/build-qt`。内存/CPU 不足时 PM 串行排程，不靠并发把机器拖垮。
- **Qt 共享构建（确需时）**：PM 才能批准并登记主控制面 `locks/qt-build.lock`，含 owner、task、开始时间、用途。
- **真机**：PM 获用户许可后登记主控制面 `locks/device-session.lock`，含 owner、task、expires、允许操作范围。Worker 与 Tester 不得同时操作设备。
- 锁超时**只表示需要确认，不自动代表可以抢占**。先确认持有者与进程/会话状态，再由 PM 释放。
- 锁不是许可；截图、UIA、键鼠注入、平台会话、安装卸载、提权均须按用户批准的范围执行。

## 7. 分阶段测试门禁

不按百分比触发，以可验收提交为单位；具体 M0–M4 见 [`../agent-tasks.md`](../agent-tasks.md) §5。

1. **M0**：Tester 先出测试计划，列明哪些是离线、哪些涉及真实桌面或服务。
2. **M1**：任何一个 Worker 完整任务交付后即可先验，不等另一人全部完成。
3. **M2**：PM 冻结组合候选后做全量和跨模块回归。
4. **M3（必要时）**：获准后进行真实 Qt/平台/桌面或发布验收；不能以单测替代。
5. **M4**：最新候选的必要门禁通过后，PM 才组织主线合入。

Worker 自测是交付前置，不是最终通过。偶发失败记失败次数并调查，不通过反复重跑直到某次成功来掩盖问题。环境阻塞、SKIP、未验证都不等于通过。

建议 Go 门禁：

```bash
gofmt -l internal cmd
go build ./...
go vet ./...
go test -count=1 ./...
# 按影响范围补充 go test -race。
# 修改工具面时先构建被测版本，再检测表面契约。
go build -o bin/yiuk-mcp.exe ./cmd/yiuk-mcp
go run ./cmd/mcp-surface
```

Qt 在当前候选对应的独立构建目录构建，按影响范围运行测试；真实输入/抓屏项先获准。报告记录工具链、被测 exe 来源，防止使用旧构建产物冒充验收。

## 8. 交付与 Definition of Done

### Worker 交付

- 变更在获准范围内；有任务对应的生产代码和单测提交。
- 提供分支、基线、精确 SHA、改动文件、自测命令及实际结果。
- 明确未验证项、环境依赖、兼容性和安全风险。
- 新缺陷通过交付上报，由 PM 分配 `todo.md` 写入权，避免多人改同一文件。

### Tester 报告

```markdown
# <批次/阶段> T-<编号> 验收报告

- 被测候选 SHA：...
- Worker 交付 SHA：...
- 测试分支 / 工作树：...
- 环境与二进制来源：...
- 结论：通过 / 打回 / 阻塞

| 断言 | 命令/调用 | 期望 | 实际结果/证据 | 状态 |
| --- | --- | --- | --- | --- |

## 失败与复现
## 未覆盖项及是否阻断交付
## 新发现问题
## 需要 PM / Worker / 用户处理的事项
```

日志只保留必要脱敏片段，不提交临时密码、凭据、完整命令输出或截图隐私。

任务完成需满足：范围合规、实现与单测提交、自测有证据、Tester 对精确候选出具通过报告、必要真机项已完成。主线交付另需记录合入 SHA 与最终候选复验结果。

## 9. PM 裁定与升级

| 场景 | 处理 |
| --- | --- |
| 两任务要改同一文件 | PM 串行分配、拆任务或调整边界，不让 Worker 自行抢占 |
| 实现方案跨模块 / 改工具面或错误语义 | PM 明确设计与验收判据；改变对外/安全承诺需用户确认 |
| 子 Agent 模型不可用 | 报告 DeepSeek 配置阻塞，不替换模型 |
| 真机/安装/提权/凭据/不可逆操作 | 升级用户，没获准不执行 |
| 验收失败 | Tester 给复现证据，PM 派回原 Worker，提交新版本再验 |
| 验收争议 | PM 对照契约与实际证据裁定；仍有分歧交用户 |

PM 每阶段汇报：A/B 进度、被测版本、结论、当前阻塞与下一步；不把计划写成已执行。

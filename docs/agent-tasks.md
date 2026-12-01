# 角色分工与执行计划

> 本文是静态分工与执行约定，不是任务状态表。**动态状态唯一来源：[`collab/board.md`](collab/board.md)**。
> 本轮配置由用户确定：当前主 Agent 任项目经理，两个 DeepSeek Worker 分支开发，一个 DeepSeek Tester 分阶段独立验收。
> 当前仅完成组织与文档准备；未启动开发子 Agent、创建工作树或运行测试。

## 1. 团队与职责

| 角色 | 执行者 / 模型 | 负责 | 不负责 |
| --- | --- | --- | --- |
| 项目经理（PM / Conductor） | 当前主 Agent | 理解需求、拆任务、确定验收标准、分配文件、管理依赖和分支、收集进度、协调冲突、组织集成、向用户汇报 | 不代写业务代码，不代替 Tester 验收，不未经许可操作真机 |
| Worker A（`worker-a`） | DeepSeek 子 Agent | 分配到的任务线，编写生产代码及对应单元测试，提交与自测，修复验收打回项 | 不修改 Worker B 的文件，不自行扩大范围，不自行合入 main |
| Worker B（`worker-b`） | DeepSeek 子 Agent | 与 A 文件不重叠的任务线，编写生产代码及对应单元测试，提交与自测，修复验收打回项 | 不修改 Worker A 的文件，不替自己做最终验收 |
| Tester（`tester`） | DeepSeek 子 Agent | 测试设计、阶段验收、集成回归、补充独立测试、记录证据与复现步骤 | 不修生产代码，不削弱断言，不自行合入 main |

角色提示词：[项目经理](prompts/role-conductor.md) · [Worker A/B 通用](prompts/role-worker.md) · [Tester](prompts/role-tester.md)。
实际可加载的子 Agent 定义： [Worker A](../.pi/agents/worker-a.md) · [Worker B](../.pi/agents/worker-b.md) · [Tester](../.pi/agents/tester.md)。`docs/prompts/` 是操作手册，扩展扫描的是 `.pi/agents/`，不能只在手册正文里声明模型。
执行细则、消息模板与报告模板见 [`collab/protocol.md`](collab/protocol.md)。旧 `for-me.md` / `for-other-agent*.md` 仅供历史追溯，不再作为本轮派发指令。

## 2. 子 Agent 模型约定

- Worker A、Worker B、Tester **均使用 DeepSeek**；PM 保持当前会话模型。
- 三个 `.pi/agents/*.md` 的 YAML frontmatter 均固定 `model: deepseek/deepseek-v4-pro`；此值已通过本机 `pi --list-models deepseek` 核实登记可用（另有 `deepseek/deepseek-flash`）。尚未执行模型 API 连通性测试。
- 根据已安装 `@tintinweb/pi-subagents` README，frontmatter 的 `model` 优先于调用参数。派发使用 `subagent_type: worker-a | worker-b | tester` 即读取各自模型配置，无需在每次调用重复传 `model`；修改模型须修改实际角色 frontmatter，而非只改提示词正文。
- 启动前在 `/agents → Agent types` 检查有效模型，并核对实际运行模型。包在模型不可用时可能回退继承父模型；**这不符合本项目要求**，发现 unavailable/fallback 或实际模型不符须停止并报告，不能把配置写入等同于运行保证。
- 当前 `deepseek-v4-pro` 登记不支持图片输入：Tester 可做代码、文本结果与自动化断言验证，需要目视图片证据时交 PM/用户处理，不冒充完成视觉验收。
- 未配置、不可用或调用失败：报告阻塞，不得静默改用其他模型，不向文档写 API Key。
- Worker A/B 独立工作并行启动；Tester 可先准备测试计划，但在阶段提交冻结前不宣称完成验收。
- 使用普通 `Agent` 子任务与完成通知协调；本轮不要求启动大规模 Workflow。

## 3. Git 分支与工作树

仓库主目录 `E:/Yiuk_AgentRemote` 由 PM 管理。开发子 Agent 不得在这个目录直接写生产代码。
每轮使用新的批次号（`<batch>`，例如 `b01`）；下列是**启动时执行的模板，不表示已经创建**：

```bash
# PM 先确认工作区状态，提交或明确处理本轮文档，记录基线 SHA。
git status --short
git rev-parse HEAD

# <base-sha> 为本轮冻结基线；只在分支和路径均不存在时执行。
git worktree add ../Yiuk_AgentRemote-worker-a -b work/<batch>/worker-a <base-sha>
git worktree add ../Yiuk_AgentRemote-worker-b -b work/<batch>/worker-b <base-sha>
git worktree add ../Yiuk_AgentRemote-integration -b integrate/<batch> <base-sha>
git worktree add ../Yiuk_AgentRemote-tester -b test/<batch>/tester <base-sha>
```

| 角色 | 工作树 | 分支 |
| --- | --- | --- |
| PM | 主目录；集成操作在 `../Yiuk_AgentRemote-integration` | `main` / `integrate/<batch>` |
| Worker A | `../Yiuk_AgentRemote-worker-a` | `work/<batch>/worker-a` |
| Worker B | `../Yiuk_AgentRemote-worker-b` | `work/<batch>/worker-b` |
| Tester | `../Yiuk_AgentRemote-tester` | `test/<batch>/tester` |

- PM 创建持久工作树后，在 Agent 提示词中提供**绝对路径、分支与基线 SHA**；使用普通 Agent，避免再套一层自动临时 worktree。子 Agent 的每条文件/命令操作都须指向指定工作树。
- 不覆盖已有分支或目录；发现已有未提交修改先上报，不使用 `reset --hard`、整仓 `stash` 或强制清理。
- Worker 只提交本任务文件，不执行 `git add .`，不自行 rebase/cherry-pick 他人代码或合并 main。
- PM 按依赖将已交付的精确提交合入集成分支，冻结候选 SHA；**在候选版本通过 Tester 验收之前，不合入 main**。
- Tester 在干净的测试分支、经 PM 指示同步到候选 SHA，独立构建和测试。测试报告及补充用例单独提交。
- 合并冲突涉及生产代码时交回对应 Worker 处理，PM 不凭猜测改代码解决。
- 每轮记录基线、Worker 提交、集成候选与测试报告提交；下一轮只从 PM 确认的基线开始。

## 4. 文件归属与首轮建议

以下是**建议任务包，尚未派发**；启动前 PM 必须核对 `todo.md`、当前代码与历史验收记录。

| 角色 | 建议首个任务包 | 可写范围（派发时可进一步收紧） | 依赖 / 验收重点 |
| --- | --- | --- | --- |
| Worker A | T-24：会话过期错误明确化 | `internal/platform/session/`、`internal/platform/core/errors.go` 及相关会话 handler / 测试；需要 `internal/platformclient/` 时先列明文件 | 过期与拒绝/关闭/无归属等状态正确区分，不扩大会话权限 |
| Worker B | T-45：drag 接入前台断言参数 | `internal/agenttools/desktop_drag.go` 及相关测试、`catalog.go` 的 drag 条目；需要 Qt 接线时逐文件申请 | 不匹配时不得发送 down；省略参数保持兼容；不改定位/歧义逻辑 |
| Tester | 两任务的独立断言 + 阶段回归计划 | `docs/collab/reports/`、按 PM 分配的集成/契约测试文件 | 先出检查表；分别验任务，再验集成候选；真机项另行授权 |

后续候选：Worker A 按顺序处理 T-44 / T-41 / T-26；Worker B 再处理坐标与视觉增强。**不自动连做整条待办线**，每个任务均须重新派发。T-44 若涉及重连恢复授权而非仅明确错误码，先向用户确认安全语义，不自行按连接信息恢复权限。

公共文件规则：

- `internal/agenttools/catalog.go`、`docs/mcp-tools.md`、`todo.md`：同一阶段最多一个 Worker 获准修改，PM 在任务中写明；不是“先抢到谁算谁的”。
- `docs/agent-tasks.md`、`docs/collab/board.md`、角色提示词与协议：PM 维护。
- Worker 可修改自己生产代码对应的单测；Tester 的集成/独立测试文件单独分配，不与 Worker 并发修改。
- 跨范围修改先上报并等待 PM 调整归属，不能以“顺手修复”为由越界。

## 5. 何时让 Tester 测试

**以可验收交付为触发条件，不按模糊的“完成百分比”，也不等两个 Worker 全部做完。**

| 阶段 | 触发条件 | Tester 动作 | 放行条件 |
| --- | --- | --- | --- |
| M0：准备 | PM 给出任务、基线、文件范围和断言 | 阅读契约，准备检查表与复现方法；不运行未交付代码验收 | 验收标准与依赖明确 |
| M1：单任务交付 | 任一 Worker 完成一个完整任务，提交代码并附自测与未覆盖项 | 针对该精确 SHA 独立验证，另一 Worker 可继续开发 | 必需断言通过；否则打回 |
| M2：阶段集成 | 两任务完成或形成一个约定的可交付切片，PM 合入集成分支并冻结候选 SHA | 全量 Go 回归、相关 Qt/契约检查、跨模块联调 | 无未解决阻断项；报告绑定候选 SHA |
| M3：真机 / 发布验收 | 涉及真实桌面、安装卸载或发布，且已获用户许可 | 持独占设备锁运行获准用例；记录实际行为与失败次数 | 需做的真机项有证据；未获准则阶段阻塞，不冒充通过 |
| M4：主线交付 | 最新候选通过所需门禁 | 提供最终结论、报告与剩余风险 | PM 核对分支和报告后合入 main，向用户汇报 |

- Worker 的自测不能代替 Tester 验收；Tester 不必等 A/B 同步交付，先到的任务先验。
- 已验收代码发生变化后，原报告不自动适用于新 SHA，须做影响范围复验；集成候选变化后重跑相应集成门禁。
- 状态结论区分：通过 / 打回 / 阻塞 / 未验证。无法运行的必要用例标阻塞，`SKIP` 不等于通过。

## 6. 验证基线

按任务影响范围执行；环境不满足时记录阻塞，不伪造通过：

```bash
gofmt -l internal cmd          # 应为空
go build ./...
go vet ./...
go test -count=1 ./...

# 工具面改动：必须先构建当前被测版本，不能检测旧 exe 后宣称新代码通过。
go build -o bin/yiuk-mcp.exe ./cmd/yiuk-mcp
go run ./cmd/mcp-surface
```

- 并发/平台变更按需增加 `go test -race`；平台端到端不是单元测试通过即可替代。
- Qt 在自己的工作树建立独立构建目录，不共享其他角色的 `build-qt` 或 exe；具体配置见 [`development.md`](development.md)。
- Qt 抓屏/UIA/输入测试不视为纯离线测试；涉及读取桌面、真实键鼠、平台会话、安装与提权均先说明并获准。
- 锁只防并发，不构成授权。真机测试不得由 Worker 和 Tester 同时抢鼠标。

## 7. 进度与汇报

Worker 每完成一个可提交单元、遇阻塞/跨文件需求、准备交付时主动通知 PM。PM 收到完成事件后推进下一阶段，不让子 Agent 忙等轮询。

每份交付必须包含：任务号、分支、基线、提交 SHA、修改文件、行为变化、自测证据、未验证项与原因、风险和后续依赖。
Tester 交付必须包含：被测 SHA、测试命令/环境、逐条断言实际值、失败复现、未覆盖项、结论及报告路径。

PM 对用户汇报：谁在做什么、已交付什么、测试到哪一阶段、当前阻塞、是否需要用户决定。没有启动或没有执行的动作一律明确说明。

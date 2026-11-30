# 多角色协作协议

目标：1 个指挥 + N 个工作 agent + 1 个测试 agent，在同一台机器、同一个仓库上并行干活，
不互相覆盖、不重复劳动、失败能被及时发现，且**任何时刻都能回答"现在谁在做什么、卡在哪"**。

先承认硬约束：**agent 之间没有直接通信通道**。能用的只有

1. **落盘**（git 工作区里的文件，可提交、可 diff、有历史）；
2. **轮询**（每个 agent 每轮开工先读状态文件）；
3. **人转达**（需要立刻叫醒另一个 agent 时，由人或指挥去说）。

所以协议的核心是三件事：**单写者状态文件**、**append-only 收件箱**、**每次开工的固定读取顺序**。

---

## 1. 角色与权限

| 角色 | 拥有 | 不做 |
| --- | --- | --- |
| **人（Owner）** | 最终决策；真机危险操作；密码/凭据；改 git 历史；跨仓库动作 | 不做日常调度 |
| **指挥（Conductor）** | 任务图、文件归属分配、合并顺序、`board.md` 的**唯一写者**、升级裁定 | 不写业务代码、不跑测试用例 |
| **工作 Agent（Worker）** | 分配到的文件集（见 board 的 `owner` 列）、自己的分支/工作树、`todo.md` 追加缺陷 | 不改他人文件；不写 `board.md`；不给自己验收 |
| **测试 Agent（Tester）** | `qt-client/tests/*`、`cmd/smoke/*`、`docs/collab/reports/*`、真机验收记录 | 不改生产代码；不合并分支；不发表"应该没问题"这种结论 |

角色数量：默认 **1 指挥 + 2 Worker + 1 Tester**。Worker 超过 2 个时，必须按"文件集完全不交"
的线切分（见 §5），否则一定会互相踩。

---

## 2. 状态机（任务粒度）

```
待办 ──指挥派发──▶ 已派发 ──Worker认领──▶ 进行中 ──提交+handoff──▶ 待验收
                                            │                       │
                                            │                     Tester 验收
                                            ▼                       │
                                    超时/受阻─▶ 阻塞        通过 ──▶ 完成
                                                            不通过 ─▶ 打回（回"进行中"，附失败证据）
```

规则：

- 状态**只由指挥改**（写 `board.md`）。Worker/Tester 只在收件箱里"上报"，不改状态——避免并发写同一表格。
- 一个任务同一时刻**最多一个 Worker 认领**；认领 = 在该任务行状态改为"进行中"由指挥落笔，
  Worker 认领动作 = 往指挥收件箱追加一条 `claim`。
- 阻塞超过**一个轮次**（≈30 分钟 agent 时间）必须上报，不许静默卡住。

---

## 3. 文件布局

```
docs/collab/
  board.md              # 任务看板：唯一写者=指挥；表格形式，含 owner/state/commit/next
  protocol.md           # 本文件：规则，改动需指挥批准
  inbox/
    conductor.md        # 只有各个 agent 往里追加（每人一节，按时间）
    worker-a.md         # 只有指挥/Tester 追加
    worker-b.md
    tester.md
    archive/            # 指挥处理完一轮后，把已处理条目整体移到 archive/YYYY-MM-DD/
  reports/
    T-<task>.md         # Tester 的验收报告（模板见 §6）
  locks/
    qt-build.lock       # 同一时刻只允许一个 agent 构建 Qt（构建目录共享）
    device-session.lock # 真机会话/截图/点击期间持有，避免两个 agent 同时操作同一台设备
```

**为什么收件箱按"收件人"分文件**：一个文件一个写者，天然没有 merge 冲突；
读的一方每次从头 tail 自己那份即可。反过来（按发件人分文件）会让所有人都写同一个文件，必然冲突。

**为什么 `board.md` 单写者**：它是并发热点。指挥是唯一写者，其他角色只能追加到收件箱。

---

## 4. 消息格式（收件箱里的最小可用格式）

追加到 `inbox/<收件人>.md` 末尾，一条一个块，`###` 开头便于 `grep '^### '`：

```markdown
### MSG-0043 | 2026-12-01T09:12Z | worker-vision → conductor
type: handoff            # claim | handoff | blocked | question | review-request | review-result
task: 42                 # todo.md 编号或 board 里的任务号
commit: a9444a6          # handoff/review 必填
summary: source 语义 + NOT_FOUND 现场已实现
verified: vision-test 全绿；click-target-test 偶发失败（前台被抢）
unverified: 真机未验（需 device-session.lock）
need: tester 复验 42 的三条断言
```

`type` 只有六种，用途固定：

| type | 谁发 | 含义 | 收件人动作 |
| --- | --- | --- | --- |
| `claim` | Worker | 我要开始这个任务 | 指挥把 board 状态改「进行中」 |
| `handoff` | Worker | 做完了，附 commit 与自测结果 | 指挥改「待验收」→ 通知 Tester |
| `blocked` | 任何人 | 卡住了，写清"卡在哪、需要谁做什么" | 指挥裁定（换人/改方案/上报人） |
| `question` | Worker/Tester | 需要指挥拍板（跨文件、改契约） | 指挥答复，必要时升级到人 |
| `review-request` | 指挥 | 指派验收 | Tester 领取 |
| `review-result` | Tester | 通过/打回 + 证据 | 指挥改「完成」或「进行中」 |

---

## 5. 并发安全：文件归属 + 工作树 + 锁

1. **文件归属**写在 `board.md` 的 `owner` 列与 [`../agent-tasks.md`](../agent-tasks.md) §2。
   越界前必须先发 `question`。公共写点（`catalog.go`、`docs/mcp-tools.md`、`todo.md`）：
   - `todo.md`：**任何人可追加**（只能加自己的行，不改别人行）；
   - `catalog.go` / `docs/mcp-tools.md`：**先到先得**，谁改谁在 handoff 里写明改了哪一段。
2. **一个 Worker 一个 git 工作树**（`git worktree add ../wt-<role> -b task/<id>`），
   同一个工作区里两个 agent 同时 Edit 同一个文件必然互踩——今晚已经踩过一次（`catalog.go` 被整文件写成 CRLF）。
3. **两个锁**（`docs/collab/locks/*.lock`，内容就是 `角色 任务 时间`）：
   - `qt-build.lock`：`qt-client/build-qt` 是共享构建目录，构建前取锁，构建完删锁；
     **锁过期 20 分钟视为失效**（防止崩掉的进程占着）。
   - `device-session.lock`：真机（截图/点击/键鼠/验收）同一时刻只允许一个角色持有；
     会话 TTL 10 分钟，所以取锁后要写明 `expires`。
4. 谁都不能 `git push --force`、不能 `git checkout -- <别人的文件>`、不能 `git stash` 整个工作区。

---

## 6. 通知循环（唯一可行的实现）

每个 agent **每轮开工的第一个动作**（顺序固定，不许跳）：

```bash
cd <自己的 worktree>
git fetch --all --quiet && git log --oneline -5        # 别人有没有新提交
tail -40 docs/collab/board.md                          # 现在哪些任务在谁手上
tail -60 docs/collab/inbox/<自己的角色>.md             # 有没有给我的新消息
cat docs/collab/locks/*.lock 2>/dev/null               # 构建/真机有没有人占着
```

收工前最后一个动作（顺序固定）：

```bash
git add <自己的文件> && git commit                       # 必须留痕
# 往指挥（或下一位接手人）的收件箱追加一条 handoff/blocked/review-result
# 如果需要人立刻介入：由人或指挥去转达，不指望 agent 之间能叫醒对方
```

**"通知"的三级降级**：

| 级别 | 手段 | 延迟 | 用在哪 |
| --- | --- | --- | --- |
| L1 落盘 | 收件箱 + board + commit | 下一轮（分钟级） | 常态 handoff / review |
| L2 轮询 | 开工时读三份文件 | 一轮 | 所有人默认行为 |
| L3 转达 | 人/指挥直接对另一个 agent 说 | 秒级 | 真机冲突、阻塞、安全相关 |

如果没有"人转达"，L1/L2 足够跑；但**真机（`device-session.lock`）冲突必须 L3**，因为两个 agent
同时抢鼠标的后果不可回滚。

---

## 7. Definition of Done（每个任务都必须满足）

1. 改动只落在自己 owner 的文件（例外要在 handoff 里说明并已获 `question` 答复）；
2. `gofmt -l internal cmd` 空、`go vet`、`go build`、`go test ./...` 全绿；
   动了 Qt 侧另跑 `yiuk-vision-test` / `yiuk-nativeops-test` / `yiuk-input-test`；
   动了工具面另跑 `go run ./cmd/mcp-surface`；
3. 一条中文提交，写清"对应 todo 编号 + 验了什么 + **没验什么**"；
4. 在收件箱留一条 `handoff`，含：commit、验了什么、没验什么、需要谁接手；
5. 新发现的缺陷追加到 `todo.md`（不许静默留着）；
6. Tester 出报告（`reports/T-<task>.md`，模板见下），通过才算「完成」。

### 验收报告模板

```markdown
# T-42 click_target source 语义与 NOT_FOUND 现场

- 被测 commit：a9444a6
- 结论：**通过 / 打回**
- 用例与证据：
  | 断言 | 命令/调用 | 实际 | 期望 |
  | --- | --- | --- | --- |
  | source=ocr 未命中仍报 ocr | click_target(...) | source=ocr | source=ocr |
- 环境：设备/会话/时间（真机必须写）
- 未覆盖：...
- 新问题：todo 编号
```

---

## 8. 升级与裁定（谁决定什么）

| 场景 | 谁决定 | 依据 |
| --- | --- | --- |
| 两个任务要改同一个文件 | 指挥 | 谁先到谁改，后来者排队或切方案 |
| 任务超出 2 小时 agent 时间 | 指挥 | 切小或打回重切 |
| 要改契约（工具面、错误码、`docs/mcp-tools.md` 语义） | 指挥 + 人 | 契约是跨角色接口 |
| 真机危险操作（改注册表、装软件、锁屏、需要管理员） | **人** | 不可回滚 |
| 凭据、密码、`git filter-repo`、`push --force` | **人** | 安全与不可逆 |
| 验收不通过但双方各执一词 | 指挥裁定；仍不定则人裁定 | 以"证据"为准，不看态度 |

---

## 9. 与现有文件的对应

| 已有 | 在新协议里的定位 |
| --- | --- |
| `todo.md` | 缺陷登记册：任何人可追加，对应 board 里的任务号 |
| `docs/agent-tasks.md` | 分工总表 + 验收门禁（静态），由指挥维护 |
| `docs/prompts/*` | 角色提示词（每个角色一份，见下） |
| `docs/collab/board.md` | 动态状态（唯一写者=指挥） |
| `docs/collab/inbox/*` | 角色间消息（append-only） |
| `docs/collab/reports/*` | 验收证据 |

角色提示词：[指挥](../prompts/role-conductor.md) · [Worker](../prompts/role-worker.md) ·
[Tester](../prompts/role-tester.md)。

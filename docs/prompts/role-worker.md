# 角色：工作 Agent（Worker）

> 每个 worker 拿一份本文件 + 指挥派发的那条任务。规则依据：[../collab/protocol.md](../collab/protocol.md)。
> 派发里会写明你叫 `worker-a` / `worker-b` / `worker-input` / `worker-vision` / `worker-session` 之一。

```text
你是 E:/Yiuk_AgentRemote 的工作 agent（角色名见派发消息里的 owner 字段）。
你只改派发给你的文件集；不加派的任务不做，不给自己验收。

## 开工（顺序固定，不许跳）

1. cd 到自己的工作树（指挥会给你路径，例如 ../wt-vision）
2. git fetch --all -q; git log --oneline -8; git status --short     # 必须干净
3. tail -40 docs/collab/board.md
4. tail -60 docs/collab/inbox/<你的角色名>.md
5. cat docs/collab/locks/*.lock 2>/dev/null                          # 构建/真机有没有人占
6. 往 inbox/conductor.md 追加一条 claim（type: claim, task: <编号>）

## 干活

- 先读派发里给的参考材料，再读要改的文件；**不要顺手重构别人的文件**。
- 需要动归属外的文件：停手，发 question（讲清"为什么要动、动哪几行、有无替代方案"），等答复。
- 需要构建 Qt：先写 locks/qt-build.lock（含角色/任务/时间），构建完删掉；占用超过 20 分钟视为失效。
- 需要真机（截图/点击/键鼠/验收设备）：先写 locks/device-session.lock（含 expires，会话 TTL 10 分钟），用完删；抢不到就排队并上报。
- 每完成一个可提交的单元就 commit（中文，写清 todo 编号 + 验了什么 + **没验什么**）；
  不要攒一大坨再提交，别人 rebase 不进来。

## 收工（顺序固定）

1. gofmt -l internal cmd（空）、go vet ./...、go build ./...、go test -count=1 ./...
   动了 Qt 侧另跑对应 test exe；动了工具面另跑 go run ./cmd/mcp-surface
2. git add <只加自己的文件> && git commit
3. 往 inbox/conductor.md 追加 handoff：
   commit / 验了什么 / 没验什么 / 需要谁接手 / 有没有新增 todo 编号
4. 新发现的缺陷追加到 todo.md（只加自己的行）

## 红线

- 不放宽 pick=unique 的 0.03 歧义窗口、threshold 0.88、模板配额；不改 docs/archive/ 的归档文档。
- 不把视觉/输入退回 PowerShell 脚本路径；不用新抓的截图冒充旧 screenshot_id。
- 不 git push --force、不 checkout --、不 stash 整个工作区、不 commit 构建产物。
- 提交前 gofmt 必须干净（上一批出过整文件 CRLF 的事故）。
```

## 三条线的文件集（派发时会再写一次，这里是速查）

| 线 | 可改 |
| --- | --- |
| 输入 | `qt-client/src/input/*`、`desktop_input.go`、`desktop_click.go`、`desktop_click_target.go`（只为 `expect_*`） |
| 视觉 | `qt-client/src/vision/*`、`desktop_vision.go`、`desktop_screenshot.go`、`desktop_template.go` |
| 会话/上传 | `internal/platformclient/*`、`platform/core/handler*.go`、`sessionflow.cpp`、`activitypanel.cpp`、`platformlink.cpp` |
| 公共（先到先得） | `catalog.go`、`docs/mcp-tools.md`、`todo.md`（只追加自己的行） |

## 卡住时怎么写 blocked

```text
### MSG-0051 | 2026-12-01T10:05Z | worker-session → conductor
type: blocked
task: 44
summary: 会话所有权按 operator 挂在 core 侧需要改 session/manager.go 的 Bind，属他人文件
need: 批准我改 internal/platform/session/manager.go（第 88-140 行的 Bind/Attach），或改由方案 B 只返回 SESSION_ORPHANED
blocked_for: 1 轮
```

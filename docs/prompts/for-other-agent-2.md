# 交给额外 agent 的第二批任务（复制整段）

> 上一批（`27 → 38` 输入与前台断言）已提交 `a2be3d5`，真机复验由本 agent 的 M4 负责。
> 本批任务线：`todo.md` `24 → 44 → 41 → 26`。文件归属见 [`../agent-tasks.md`](../agent-tasks.md) §2。

```text
你在 E:/Yiuk_AgentRemote 工作。上一批你做的输入线（27→38）已经合入；现在接第二批：
会话生命周期与上传幂等。这一批只动平台侧 + 客户端会话 UI，不要碰视觉与输入模块。

## 背景：三个真机实测到的问题

环境：平台 103.185.248.64:29564，设备 349443020（Windows 11），MCP 客户端在另一台机器上，
通过 pi 的 MCP 工具调用。平台是内存态，客户端 10 分钟会话 TTL。

1. todo 24（会话语义）：会话 TTL 到期后，再调任何依赖会话的工具都返回
   {"code":"INVALID_SESSION_STATE", "message":"session is not in a state that permits this operation"}，
   而 get_session_status 显示 close_reason=expired。
   问题：调用方无法从错误码区分"会话过期要重新申请"和"参数/状态用错了"，
   我当时是先去查 session 状态才明白的。
   期望：过期 → SESSION_EXPIRED，hint 明确写"用 request_connection 重新申请
   （可直接复用设备当前临时密码）"；已关闭/被撤销 → SESSION_CLOSED（或既有码，别混用）。

2. todo 44（重连所有权）：平台网络抖动导致 MCP 侧 WebSocket 重连后，同一 session_id
   所有调用都变成 {"code":"PERMISSION_DENIED","message":"connection does not own the session"}。
   同一时间窗内还有一次 take_screenshot 直接 60 秒超时（MCP 侧请求超时，无部分结果）。
   期望：二选一，先给出判断依据再动手——
     方案 A（优先）：会话所有权挂在 operator 上而不是 connection 上，重连后自动恢复；
     方案 B：明确返回 SESSION_ORPHANED + "重新 request_connection" 的 hint，
             并在 docs 里写清"重连即失效"的语义。
   顺便：take_screenshot 的超时要落到明确错误码（例如 SCREENSHOT_TIMEOUT），
   不要裸超时；超时时如果已经有 geometry/screenshot_id 就带回去。

3. todo 26（上传幂等）：upload_file 目标路径已存在且 overwrite=true 时，
   第一次返回 FILE_UPLOAD_FAILED（status:failed），用同样参数重试一次就成功。
   期望：找出竞态/状态机漏洞（很可能是分片与覆盖写之间的顺序问题），并加测试；
   连续 20 次覆盖上传同一路径必须 0 失败。

4. todo 41（端上提示）：会话过期/被关闭时，设备端 UI 没有任何提示（只有"远程协助已连接"
   的通知）。期望：过期/关闭时在设备端给一条可见提示（活动面板或对话框均可），
   用户能知道"这次会话结束了"，而不是以为还能继续用。

## 分工与文件边界

你可以改：
- internal/platformclient/（client.go、transport.go、dispatch.go、cache.go、config.go）
- internal/platform/core/handler*.go、internal/platform/session/manager.go、device/manager.go
- qt-client/src/sessionflow.cpp、qt-client/src/activitypanel.cpp（+ .h）、platformlink.cpp
- internal/agenttools/errors 相关的错误码映射（如果存在）
- docs/mcp-tools.md 的「错误自带现场」段、docs/user-questions.md（如果状态语义变了）

不要改（正在改/归别人）：
- qt-client/src/vision/*、internal/agenttools/desktop_vision.go、desktop_screenshot.go、
  desktop_template.go（本 agent 正在做 42→43）
- internal/agenttools/desktop_input.go / desktop_click.go / desktop_click_target.go
  （你刚交付的输入线，除非本批必须动，否则别回改）
- internal/mcpadapter/*（工具面契约永远只加不加：本批不新增工具）

## 红线（key-architecture.md 的不变式）

- 已批准会话才可执行；会话绑定 operator 与设备两端；断线不重放已确认的帧；
  结果未知的命令不得当失败重试。
- 平台是内存态：重启丢会话可以，但**不许**写"看起来持久化了一半"的代码。
- 不许为了让测试过而放宽权限校验（尤其"设备连接不能当 operator 发起会话"那条已知薄弱点）。
- 错误信息里不要塞命令正文/文件内容等隐私，窗口标题除外。

## 验收

```bash
gofmt -l internal cmd            # 必须为空（上一批 catalog.go 曾整文件 CRLF，别再犯）
go vet ./... && go build ./... && go test -count=1 ./...
go run ./cmd/mcp-surface         # 26 个工具，本批不应该改变工具面

cmake --build qt-client/build-qt
qt-client/build-qt/yiuk-nativeops-test.exe
```

必须新增的用例：
1. internal/platformclient：过期会话再调用 → SESSION_EXPIRED（断言 code 与 hint 关键字）；
2. internal/platformclient 或 core：模拟断线重连后同 session 调用 → 按你选的方案成功
   或 SESSION_ORPHANED；
3. 覆盖上传：目标文件已存在 + overwrite=true，连续 20 次 → 全成功、内容 sha256 一致。

真机部分（会话 TTL 到期、平台抖动重连）由本 agent 的 M4 复验，你只需写清"未做真机验证"。

## 交付

一条线一次提交（中文），格式见 docs/agent-tasks.md §4。汇报里写清：
改了哪些文件、对应 todo 编号、选了方案 A 还是 B 及理由、单测覆盖了什么、
没验证什么、发现的新问题（写进 todo.md）。
```

## 做完这批之后的顺位

`C1`（删 6 个已被原生通道覆盖的 PowerShell 脚本 + 回退分支）与 `C2`（`nativeCall[T]` 泛型 +
声明式工具表）。**开始前先等本 agent 的 `42→43` 提交**，因为 C1 要删的正是
`desktop_click.go` / `desktop_input.go` 里的回退分支，而那两份文件你刚改过、
我这边也在同一个提交窗口里写过 docs。

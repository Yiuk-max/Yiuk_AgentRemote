# b01 / M0 测试计划 T-24 · T-45

- 测试分支 / 工作树：`test/b01/tester` @ `E:/Yiuk_AgentRemote-tester`
- 基线 SHA：`4874521642539c89e93489341681c09fa9817542`
- 被测候选：无（本阶段不运行验收，仅出计划）
- 环境：Windows x64，`go1.27.3 windows/amd64`
- 结论：**计划（非验收通过）**。所有断言均为「待 M1/M2/M3 验证」，本报告不宣称任何用例已通过。

---

## 0. 范围与边界

- M0 仅产出本计划；不运行测试、不写 M1 独立测试文件、不改生产代码、不改 Worker 单测。
- M1 独立测试文件（预留，M0 不创建）：
  - `internal/platform/session/pm_b01_expiry_acceptance_test.go`
  - `internal/platformclient/pm_b01_expiry_acceptance_test.go`
  - `internal/agenttools/pm_b01_drag_acceptance_test.go`
  - `internal/mcpadapter/pm_b01_surface_acceptance_test.go`
- 测试手段分级：**A 纯离线**（可控时钟/内存状态机/单元）、**B 进程内模拟**（harness/mock backend）、**C 受控回环**（gateway 模拟服务端+测试客户端）、**D 真实桌面/平台**（真机 Qt 抓屏/UIA/键鼠）。D 级一律 M3，须用户许可+PM 登记独占锁后另派。
- 门禁基线：`gofmt -l internal cmd`、`go build ./...`、`go vet ./...`、`go test -count=1 ./...`；平台/并发按影响补 `go test -race`；工具面先 `go build -o bin/yiuk-mcp.exe ./cmd/yiuk-mcp` 再 `go run ./cmd/mcp-surface -exe bin/yiuk-mcp.exe -json`。清空所有 Qt/桌面 interop opt-in 环境变量。

---

## 1. T-24 断言映射（会话过期语义）

被测点：`session.Manager.Authorize` 现在在 TTL 检查前先拒绝非 approved/active 状态，导致 `Expire()` 已把会话标为 `StatusExpired` 后，Owner 再访问返回 `ErrInvalidState` 而非 `ErrExpired`。`core.sessionProtocolError` 已把 `session.ErrExpired` 映射为 `SESSION_EXPIRED`，无需新错误码。

| # | 断言 | 测试手段 | 具体手段与预期 | 局限 / 不可 mock 证明的性质 |
| --- | --- | --- | --- | --- |
| A1 | 可控时钟：TTL 前授权正常，==TTL 与之后均 `ErrExpired`；Expire 前/后及重复调用一致 | A | `newManager(..., now=可控假时钟)`：直接构造 approved/active 会话并拨动 now；断言边界前 `nil`、边界处/后 `errors.Is(ErrExpired)`；重复调用幂等返回 `ErrExpired` | 仅内存状态机，不涉及网络 |
| A2 | 过期后 wrong-owner 仍 `ErrNotOwner`；不存在仍 `ErrNotFound`；pending/rejected/closed/interrupted 仍 `ErrInvalidState`；有效会话权限不足仍 `ErrNoPermission` | A | 同假时钟：把会话推进到 `Expired` 后再用非 Owner 连接调 `Authorize`，断言 `ErrNotOwner`（**所有权检查最先**，不因过期把 wrong-owner 泄露为 `ErrExpired`）；其余状态分别断言对应错误 | 关键：验证「wrong-owner 优先」不被 TTL 分支吞掉 |
| A3 | `Expire()` 仍返回待清理会话，保留 `closed_at`/`close_reason=expired`、清空 `OperatorPassword`；授权错误不吞掉 janitor 清理 | A | 直接调 `m.Expire()` 断言返回切片包含该会话、`Status==StatusExpired`、`CloseReason=="expired"`、`ClosedAt` 非零、`OperatorPassword==""`；且 Authorize 分支改动不改写终态（不抢先终态化） | 防止「Authorize 提前终态化」绕过 `core.expireOperationsAndPruneDevices` 的通知/任务终止/凭据清理 |
| A4 | 模拟平台协议层至少覆盖 execute_command / execute_native / upload / download 的过期拒绝，设备侧无业务转发 | C | 复用 `internal/platform/gateway/gateway_test.go` 的 `startServer`+`testClient` harness：建立会话→批准→拨快/触发过期→从 operator 发四类请求，断言收到 `SESSION_EXPIRED`，且 device 侧 `expectNone`（不出现任何 execute/upload/download 转发帧） | harness 是内存回环，非真实平台连接；「设备侧不转发」为协议级证据 |
| A5 | MCP/backend 可见 `SESSION_EXPIRED` 且提示重新 `request_connection`；不自动重放原操作，非过期错误不误标 | B | platformclient 层：mock 后端返回 `TypeError{Code:"SESSION_EXPIRED"}`，断言 MCP 工具响应 code 与 Hint（重申请，不自动重放）；对 `PERMISSION_DENIED`/`INVALID_SESSION_STATE` 断言不附加「重申请」Hint | 验证错误文案仅影响过期分支，其他错误不受影响 |

门禁覆盖：`go test -count=1 ./internal/platform/session ./internal/platform/core ./internal/platform/gateway ./internal/platformclient`；并发/竞态补 `go test -race -count=1 ./internal/platform/session ./internal/platformclient`。

---

## 2. T-45 断言映射（drag 前台断言接线）

被测点：`expect_window_title` / `expect_foreground_change` 从 catalog → native arguments → native 回执校验 → MCP 响应；只改 Go 接线，不改 Qt。

| # | 断言 | 测试手段 | 具体手段与预期 | 局限 / 不可 mock 证明的性质 |
| --- | --- | --- | --- | --- |
| B1 | 两字段在 schema 与构建后二进制 `tools/list` 中存在；非法类型、空白/超长 title 按 catalog 校验拒绝且无 native 调用 | A+B | catalog 单测断言 schema `properties` 含 `expect_window_title`(非空 ≤200) 与 `expect_foreground_change`(bool)；构造非法类型/空白/超长 title 经 `Core.Call(Drag, ...)` 的 catalog 校验入口（`validateInput`，基于 `toolSpecs` 编译 schema）断言 `INVALID_ARGUMENT` 且 native 未被调用；**不直接调 `dragOnScreen`**（后者只做 from/to 等局部校验，不负责完整 schema 校验）；M2 用构建后 exe 跑 `mcp-surface` 复核 | schema 存在≠真机已执行 |
| B2 | 非空 title trim 后精确下发；change=true 下发；省略/false 不新增参数；旧路径其他测试继续通过 | B | 复用 `clickForegroundCore` 同款 native mock 记录 forwarded arguments：断言 `expect_window_title` 已 trim、`expect_foreground_change` 仅在 true 时出现、省略时两键都不出现 | mock 证据，不证明真实 down |
| B3 | `FOREGROUND_MISMATCH` 不被包装成成功，保留 data 中 `sent=false`（mock 证据≠真机零 down） | B | native mock 返回 `FOREGROUND_MISMATCH`，断言响应同 code、`data.sent==false`、`data.foreground_title`/`data.expect_window_title` 齐全，且原错误 data/hint 原样透传不丢失，无脚本回退；**不对 `data.mismatch` 做强制断言**（Qt `withForegroundExpectation` mismatch data 只承诺 sent/title/expected，不承诺 mismatch 字段） | **真机零 down 属 D 级，必须 M3 真机验证；mock 只证 Go 侧不谎报** |
| B4 | `foreground_verified` 缺失/false 与 change 回执缺失均失败封闭；区分 true/false/absent | B | 回执用指针解析：mock 返回缺失 `foreground_verified`（旧客户端成功信封）→ 断言 `FOREGROUND_UNVERIFIED`；显式 guard 要求 `foreground_verified==true`；change=true 还要求 `foreground_changed` 存在，否则沿用 `foregroundUnverifiedError` 失败封闭 | 关键：旧客户端静默忽略 guard 不得当作通过 |
| B5 | 区分请求 `expect_foreground_change` 与设备回执 `foreground_changed`：请求 true 且回执 false → ok+`verified=false`；回执 true → `verified=true`；请求 false/省略不要求 change 回执、不新增 guard 字段（除非另有 title guard）；有 title 且验证过可成功 | B | mock 回执 `foreground_verified=true`：请求 `expect_foreground_change=true` 且回执 `foreground_changed=false` → ok 且 `verified=false`；回执 `foreground_changed=true` → `verified=true`；带 title 匹配 → 成功且返回 `foreground_verified`/`verified`/`expect_window_title`；请求 `expect_foreground_change=false`/省略时断言不要求 `foreground_changed` 回执且（无 title 时）不下发任何 guard 字段 | 不谎报完成前台切换 |
| B6 | `released=false`、畸形结果、陈旧截图、越界、无能力仍拒绝，无脚本回退，不影响原坐标与时长返回 | B | 沿用现有 `desktop_drag_test.go` 负例：`released=false`→`DRAG_NOT_RELEASED`；畸形 JSON→`NATIVE_RESULT_INVALID`；过时/未知 screenshot_id→`STALE_SCREENSHOT`（`desktop_screenshot.go` `requireFreshScreenshot`）；没有任何截图才 `SCREENSHOT_REQUIRED`；越界坐标→`INVALID_ARGUMENT`；`UNSUPPORTED_CLIENT`→`UNSUPPORTED_CLIENT`（不回退脚本）。**native 成功仍必须 `released=true`，不能为过断言绕过抬起保证** | 抬起保证属客户端承诺，Go 侧只拒绝未确认抬起 |
| B7 | surface 独立硬编码字段已同步；删除任一 guard 字段的模拟 surface 应被检测；工具总数仍 26 | A | `surface.go` 的 `drag` RequiredFields 加入 `expect_window_title`/`expect_foreground_change`；构造缺任一 guard 字段的 mock surface 调 `CompareSurface` 断言失败；`ExpectedToolCount()==26` | 表面契约，不替代真机 |

门禁覆盖：`go test -count=1 ./internal/agenttools ./internal/mcpadapter`；工具面 M2：`go build -o bin/yiuk-mcp.exe ./cmd/yiuk-mcp && go run ./cmd/mcp-surface -exe bin/yiuk-mcp.exe -json`。

---

## 3. 重点风险 / 假阳性清单

1. **wrong-owner 优先**：过期会话对非 Owner 必须仍回 `ErrNotOwner`（→`PERMISSION_DENIED`），不得因过期回 `SESSION_EXPIRED` 而泄露状态；`Authorize` 状态分支顺序必须保证所有权检查最先（A2）。
2. **janitor 清理不被吞**：本切片 `Authorize` 不抢先终态化，保留 janitor 对「授权期间已过期」会话的清理机会，保证 `close_session` 通知、`FinishSession` 任务终止、`OperatorPassword` 清空与设备侧 RemoveSession 照常（A3）。注：`Expire()` 并非全状态机唯一终态化入口（`Approve`/`Reject` 等路径也会把过期会话终态化）。
3. **legacy guard 假阳性**：旧客户端静默忽略 `expect_*` 后返回「成功」信封，Go 必须因 `foreground_verified` 缺失/`false` 而失败封闭，不得把「已执行输入但未验证」宣称成验证通过（B4）。文档不得声称 Go 能撤销已发生动作。
4. **release 保证**：断言校验不得绕过 `released=true` 检查；`released=false`/缺失/畸形一律拒绝（B6）。
5. **surface 负例**：guard 字段删除必须被 `CompareSurface` 检测，防止 catalog 加了字段而 surface 漏同步（B7）。
6. **错误误标**：T-24 仅改 `ErrExpired` 文案/Hint，`PERMISSION_DENIED`/`INVALID_SESSION_STATE` 等不得被标成「重申请」（A5）。

---

## 4. 真机项（M3，另行授权，M0 不运行）

- T-45 必需真机项：受控 fixture 下 `title mismatch` 真正 zero-down、匹配可拖、切换/不切换结果——属 D 级，须用户许可 + PM 登记 `locks/device-session.lock` 独占，另派执行。
- 历史 T-27/T-38 真机项仍未验证，不自动纳入本轮通过。
- mock/harness 证据一律不记为真机 zero-down 通过。

---

## 5. 未运行项 / 未解决

- 本阶段无任何测试实际执行；无 Worker 候选 SHA（两 Worker 均 `commit: none`）。
- 无真机/抓屏/UIA/键鼠/平台会话/安装/提权许可；模型为 DeepSeek V4 Pro（不支持图片），不目视验证截图。
- 待 PM 提供首个可验收 SHA 与同步指令后开展 M1。

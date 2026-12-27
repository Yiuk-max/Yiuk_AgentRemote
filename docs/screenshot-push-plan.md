# 客户端主动推流截图给平台 — 实施计划

> 状态：已实现并真机验证；最终形态不新增 MCP 工具/参数，`screenshot(marks=false)` 直接复用平台推送缓存  
> 范围：远程平台模式 + 本机模式；不含客户端 UI 改动  
> 目标：设备端在活动会话期间把桌面画面推送到平台内存缓存，Agent 直接从平台获取最新帧，不再回设备下载或按需抓屏

## 1. 目标与非目标

### 目标

- 有已批准/活动会话时，Qt 客户端自动把整个桌面截图推送到平台。
- 推送频率自适应：空闲时低开销、不编码不上传；操作/变化时最高 5 fps；Agent 取图需求可触发立即抓取。
- 平台按会话只保留**最新一帧完整图像**，Agent 取图只访问平台内存，不访问设备。
- Agent 拿到的 `screenshot_id` 与几何可直接用于 `click` / `drag` / `move_mouse`。
- 无活动会话时不抓屏、不推送、零占用。
- 不修改客户端界面：不加按钮、菜单、托盘项、热键或逐帧活动日志。

### 非目标（P0 不做）

- 不保存历史帧或视频流；平台只保留最新一帧。
- 不做低延迟视频编码（H.264/WebRTC）。
- 不做客户端 UI 控制入口或手动暂停按钮。
- 不做分块增量合成（只传变化区域）作为首期能力，作为 P1 评估项。
- 不改变现有 `screenshot` / `take_screenshot` 的行为与语义。

## 2. 总体架构

```text
Qt 客户端（设备）
  │  自适应调度器
  │    ├─ 指数退避采样
  │    ├─ 分块感知差分（决定是否编码/上传）
  │    ├─ 输入/操作事件 + 平台需求提示（重置退避、立即抓一帧）
  │    └─ 令牌桶 + 最新帧优先 + 拥塞反馈
  │
  │  screen_frame_begin / screen_frame_chunk / screen_frame_unchanged
  ▼
Go 平台 core
  ├─ 校验设备身份、会话归属、状态、权限、字段边界
  ├─ 分块装配 + size/SHA-256 校验 + 原子替换
  ├─ 每会话只存最新一帧（内存）
  ├─ 全局字节预算 + 最旧淘汰
  └─ 会话结束/中断/过期/断线立即清理
  ▲
  │  get_pushed_screenshot / fetch_pushed_screenshot / pushed_screenshot_chunk（内部协议帧）
  │  screen_push_hint（平台 → 设备，有取图需求时触发即时抓取）
  │
yiuk-mcp / Agent
  └─ screenshot(session_id, marks=false) 自动优先读取平台推送缓存
```

关键约束：

- 协议单帧上限默认 256 KiB。单张 1280 长边桌面 JPEG base64 后可能超过该上限，因此设备推送和平台取图都采用分块帧；这是传输细节，不是视频流。
- 平台状态仍然全内存，重启即清空，与现有架构一致。
- 推流只发生在 `approved` / `active` 会话期间；会话关闭、拒绝、过期、中断、设备断线、密码轮换后立即停止并清空缓存。

## 3. 客户端推流算法

### 3.1 自适应采样调度器

不使用固定 fps 状态机，使用单一调度器：

```text
T_min = 200 ms（5 fps 上限）
T_max = 1600 ms（空闲退避上限，可调）
退避序列：200 → 400 → 800 → 1600 ms

每次抓取后：
  有需求窗口 / 输入事件 / 操作事件 → 退避归零，立即抓取
  本拍检测到有效画面变化         → 退避归零，继续按 T_min 节奏
  本拍无有效变化                 → 退避加倍（不超过 T_max），不编码不上传
  会话不存在                     → 停表，不抓屏

拥塞时：
  拉长有效间隔 / 降低 JPEG 质量档位
拥塞恢复：
  缓慢恢复
```

- 操作后的“活跃期”不靠固定 2–3 秒衰减定时器；一次变化后下一拍先以 `T_min` 确认，如果画面稳定，退避自然回落。
- 平台取图/设备输入或操作事件设置一个短的“需求窗口”（默认约 1500 ms，可调），窗口内保持 `T_min`；窗口结束由退避自然衰减。
- 本机输入可用 `GetLastInputInfo` 低成本检测；Agent 原生输入操作在完成时直接通知调度器。

### 3.2 变化检测算法

每拍抓屏后在内存中做块级感知差分：

- 将画面按固定块网格（例如 64×64 或 32×32）划分；
- 比较前后帧每块哈希/像素差，计算变化块比例 `r`；
- 无需求且 `r` 低于噪声阈值（光标闪烁、时钟、压缩噪声）→ 判定无意义变化，跳过编码和上传；
- 有序需求窗口或输入活跃期 → 即使变化很小也按节奏编码上传，保证打字/小按钮交互可见；
- 超过阈值 → 编码上传并清零退避。

P0 只在客户端用差分做“是否上传”的判定，不传增量区域。变化区域增量合成需要平台解码、拼接、再编码，复杂度和 CPU 收益需真机验证，放到 P1 评估。

### 3.3 需求窗口与即时触发

两类事件让调度器立刻响应：

1. **设备侧事件**
   - Agent 执行 `click` / `drag` / `press_keys` / `type_text` / `scroll` / `run_steps` 等原生输入操作时，操作结束后立即抓一帧并推送，同时打开需求窗口；
   - 本机输入通过 `GetLastInputInfo` 检测后重置退避。
2. **平台需求提示** `screen_push_hint`
   - Agent 查询平台缓存且没有新帧、或正在 `wait_seconds` 等待时，平台向设备发送限频的内部提示；
   - 设备收到提示后立即抓一帧并推送，即使当前处于空闲退避；
   - 提示有限频（平台侧每个会话/连接限频）和短暂需求窗口，防止高频轮询把设备打满。

### 3.4 拥塞控制与流水线

- **最新帧优先**：同一会话同一时刻最多一帧在编码/发送；新帧覆盖旧帧，不排队；
- **令牌桶**：平均上限 5 fps，允许立即帧/操作事件使用少量突发令牌（避免首张即时帧被限流拒绝）；
- **背压检测**：
  - socket `bytesToWrite` 超过阈值、上一帧未发完、平台 `screen_frame_rejected`、发送耗时升高；
  - 触发类似 AIMD 的控制：拉长采样间隔、降低 JPEG 质量档位；恢复后缓慢回升；
- 多活动会话时同一拍只抓一次、编码一次，按活动会话分别发一份；每个会话独立 sequence 和缓存。

### 3.5 抓屏规格与编码

- 整个桌面；
- 最长边 1280（与现有模型截图一致）；
- 默认 JPEG，质量约 70，质量档位可随拥塞/帧大小下降；
- 内存编码 `QImage → QByteArray`，不落盘、不写 `SnapshotStore`、不调用 `SessionLimiter`；
- 编码结果若超过平台单帧上限，先降质量重编，仍超则丢弃本帧；
- 使用进程级 `DeviceGate` 时采用**尝试获取，拿不到就跳过本拍**，不阻塞 Agent 的截图/输入操作；推送不参与 `SessionLimiter`；
- 抓屏与编码在工作线程执行，结果回 Qt 主线程由 `PlatformClient` 发送。

### 3.6 空闲检测与失败处理

- 空闲退避期间仍会低频抓屏做差分，但**不编码、不上传图像**；只发送很小的 `screen_frame_unchanged` 心跳，告知平台当前帧仍然有效；
- 锁屏、UAC 安全桌面、抓屏失败时静默跳过并退避，不刷活动面板、不打日志风暴；
- 空闲心跳让平台区分“画面没变”和“设备失联”：
  - 平台用 `verified_at`（收到帧或未变化心跳的时间）判断 `stale`；
  - 只有设备停止响应/心跳超时才算 stale，不因为画面长时间未变而误判。

## 4. 协议设计

协议版本保持 `Version = 1`，全部为向后兼容的增量字段/新帧类型。

### 4.1 能力协商

- 设备注册上报 `capabilities` 含 `screen.push`；
- 平台在 `authenticated` 和 `device_registered` 响应里返回 `server_capabilities`（至少含 `screen.push`）；
- 新客户端发现旧平台未声明 `screen.push`：不启动推流，其余功能不受影响；
- 新 MCP 对旧平台查询收到 `UNKNOWN_MESSAGE` 时映射为 `UNSUPPORTED_PLATFORM`；对新 MCP + 旧设备（未声明 `screen.push`）返回 `UNSUPPORTED_CLIENT`。

### 4.2 设备 → 平台

| 帧类型 | 字段 | 用途 |
| --- | --- | --- |
| `screen_frame_begin` | `session_id`、`frame_id`（12 位小写 hex，设备生成）、`sequence`（会话内单调递增）、`format`、`width`、`height`、`screen_left/top/screen_width/screen_height`、`scope`（P0=`desktop`）、`size_bytes`、`sha256`、`captured_at` | 开始一帧；参数校验先于数据 |
| `screen_frame_chunk` | `session_id`、`frame_id`、分块序号、`data`（base64）、`eof` | 每块解码后原始数据上限 64 KiB，编码后约 87 KiB，低于 256 KiB 帧上限 |
| `screen_frame_unchanged` | `session_id`、`frame_id`、`sequence`、`captured_at` | 空闲差分确认画面未变，不替换图像，只刷新平台验证时间 |

平台 → 设备错误帧：

| 帧类型 | 字段 | 用途 |
| --- | --- | --- |
| `screen_frame_rejected` | `session_id`、`frame_id`、`code`、`message` | 仅拒绝/错误时发送，并限频：无效会话、超限、帧过大、SHA 不匹配等 |

### 4.3 平台 → 设备

| 帧类型 | 字段 | 用途 |
| --- | --- | --- |
| `screen_push_hint` | `session_id`、`horizon_ms`、`reason` | 操作者需要新画面或正在等待取图，提示设备立即抓取并保持短暂高新鲜度窗口；平台限频 |

### 4.4 操作者 → 平台

| 帧类型 | 字段 | 用途 |
| --- | --- | --- |
| `get_pushed_screenshot` | `session_id`、`after_sequence`（可选） | 内部协议帧：查询最新帧元数据；`sendResponse` 用 `correlation_id` 配对 |
| `pushed_screenshot` | `status`（`available` / `no_new_frame` / `no_frame`）、`latest_sequence`、帧元数据、`verified_at`、`age_ms`、`stale` | 元数据直接响应，不携带大图像 |
| `fetch_pushed_screenshot` | `session_id`、`request_id`（传输幂等键）、`frame_id`（可选） | 请求平台返回最新图像分块 |
| `pushed_screenshot_chunk` | `request_id`、分块序号、`data`（base64）、`eof` | 平台从内存流式返回图像 |
| `pushed_screenshot_result` | `request_id`、`status`、最终帧元数据、`file_size`、`sha256` | 结束帧；最终返回的帧元数据与实际字节一致 |

说明：

- 平台查询使用短请求，不在 core 中阻塞等待；`wait_seconds` 由 MCP 侧每约 150–200 ms 轮询实现，避免阻塞单连接串行帧处理。
- 元数据查询与取图之间若被新帧替换，`fetch_pushed_screenshot` 直接返回当前最新帧，结果帧带最终元数据；新帧比旧帧更新，工具以结果元数据为准，不出现几何与字节错配。
- 单块原始 64 KiB 的 base64 约 87 KiB，加上 JSON 字段远低于 256 KiB；平台单帧图像上限默认 1 MiB（约 16 块以内）。
- 帧字段建议以嵌套结构 `ScreenshotFrame` 加在 `protocol.Message` 对应分组，避免继续向顶层堆字段。

## 5. 平台侧设计

### 5.1 内存缓存管理器

新增 `internal/platform/screenshotpush`（按需挂接入 core）：

- 每会话保存一条 `Frame`：
  - 元数据（frame_id、sequence、格式、几何、大小、sha256、captured_at、received_at、verified_at）
  - 完整图像字节
- 每个设备连接仅保留一个未完成半帧 staging：
  - 收到 `screen_frame_begin` 时丢弃该连接旧半帧；
  - `screen_frame_chunk` 必须匹配 session/frame 且分块序号连续；
  - `eof` 后校验总大小、sha256、分块上限，全部通过才原子替换该会话最新帧；
  - 半帧超过 2 秒由 janitor 清理。
- 幂等与顺序：
  - 同会话 sequence 必须严格大于已保存 sequence；重复/旧帧忽略；
  - 重复 begin 丢弃旧半帧从头来。
- 边界与限流：
  - 每会话最大接受帧率默认 5 fps（小突发令牌桶）；
  - 单帧最大值默认 1 MiB；
  - 字段长度、ID 格式（12 位小写 hex）、格式白名单（png/jpeg）、几何正整数、路径等边界校验；
  - 全局缓存预算默认 128 MiB（含 staging 和已保存帧），超出按最久未更新淘汰帧；不淘汰会话授权状态。
- 访问授权：
  - 设备推送：仅 device 角色；`session_id` 属于当前设备连接；会话为 `approved/active` 且未过期；会话具备 `read_file` 权限；
  - 操作者查询/取图：复用 `accessibleSession`，只能访问自己有权访问的会话，并检查会话权限与状态；
  - 查询/取图时防御性复查会话状态，不仅依赖清理钩子。
- 陈旧判定：
  - 用 `verified_at`（收到帧或 `screen_frame_unchanged` 的更新时间）计算年龄；
  - 超过 `screenshot_push_stale_after_sec`（默认 3 秒）标记 `stale: true`；
  - `after_sequence` 等待期间有新帧返回新帧；设备确认未变返回同一帧 + `unchanged`；设备失联/无心跳才超时。
- 清理路径（必须全部覆盖）：
  - `closeSessionRecord`
  - `handleRejectSession`
  - `revokeDeviceSessions`
  - 设备断线 `terminateInterruptedSessions`
  - 操作者断线 `finishDisconnectedOperatorSessions`
  - 密码轮换
  - `janitor` 会话过期
  - 连接 detach 清理该连接的 staging/半帧
- 日志：
  - 不记录图像字节、逐帧事件和完整路径；
  - 仅错误/拒绝限频摘要，审计沿用会话级事件。

### 5.2 平台配置默认值

| 配置 | 默认 | 说明 |
| --- | --- | --- |
| `screenshot_push_max_fps` | 5 | 每会话最大接受帧率（含小突发） |
| `screenshot_push_max_frame_bytes` | 1 MiB | 单帧编码后最大字节数 |
| `screenshot_push_cache_bytes` | 128 MiB | 全平台最新帧 + staging 总预算 |
| `screenshot_push_stale_after_sec` | 3 | 最新帧验证时间超过该值标记 stale |
| `screenshot_push_chunk_bytes` | 64 KiB | 分块解码后大小上限 |

## 6. MCP 接口与坐标兼容

最终形态不新增工具、不新增 schema 参数（工具面保持 46 / 默认 33）：

- 复用 `screenshot(marks=false)`：未带 `region` 时直接使用平台推送缓存中的最新帧并返回 `ImageContent`；
- 平台没有帧、旧平台/旧设备不支持推送时自动回退到设备实时抓屏；
- `marks=true`（默认）与带 `region` 的调用保持设备实时抓屏（UIA 编号与裁剪在设备完成）；
- 平台查询发现帧不存在或过期时向设备发限频 `screen_push_hint`，促使设备立即刷新一帧；
- 平台图校验失败（分块/大小/SHA）直接上报 `FRAME_UNAVAILABLE`，不静默回退。

### 6.1 后端接口与实现

- `platformclient`：
  - 实现 `PushedScreenshotFetcher` 接口（`QueryPushedScreenshot` / `FetchPushedScreenshot`）供 agenttools 内部调用；
  - 发送 `get_pushed_screenshot` / `fetch_pushed_screenshot` 协议帧（仅内部协议，不是 MCP 工具）；
  - 取图分块按 `request_id` 缓存并校验序号连续、大小与 SHA-256；缓存有界。
- `agenttools`：
  - `screenshot` 在 `marks=false` 且无 `region` 时先尝试 `tryPushedScreenshot`，失败/不支持则走原有设备实时抓屏；
  - 取到推送帧后登记 `desktop.remember` 几何并返回 `ImageContent` 与 `screenshot_id`；
  - 不调用设备 `download_file` / `screen.release`，不产生设备临时文件。

### 6.3 设备端坐标兼容

推送帧不进入 `SnapshotStore`、不写盘，但 Agent 需要用其 `screenshot_id` 点击：

- 在 `VisionService` 增加轻量**推送帧几何表**（按会话环形保存最近 32 帧，约 6–16 秒）：
  - 记录 `frame_id`、几何、布局版本、抓取时间；
  - 推送抓屏成功后登记；不保存像素；
  - 桌面布局变化时清空；
  - 会话结束/清理时清空。
- `VisionService::toScreenPoint` 校验顺序：
  1. `SnapshotStore` 命中且有效 → 保持现有逻辑；
  2. 否则查推送帧几何表，布局版本一致且 id 在保留窗口内 → 用其几何换算；
  3. 都不命中 → 现有 `STALE_SCREENSHOT` / `SCREENSHOT_REQUIRED`。
- 推送帧在 2–5 fps 下更新很快，因此推送 id 不要求是“最新一帧”；允许窗口内最近 id，避免取图后很快点击必然 stale。
- `SnapshotStore` 的最新截图语义保持不变；推送帧不会覆盖 Agent 显式 `screenshot` 建立的坐标基准和像素。
- `read_color` / `read_progress` / `save_template` 依赖 `SnapshotStore` 像素：传入推送 id 时明确返回 `SCREENSHOT_REQUIRED` 并提示改用 `screenshot`，不静默使用错图。

### 6.4 Agent 侧几何登记

- `screenshot(marks=false)` 取到推送帧后调用 `desktop.remember(sessionID, screenshotRef{ID: frameID, Geometry: geometry})`；
- 后续 `click` / `drag` 等与现有截图共用 `requireFreshScreenshot` 逻辑：MCP 侧记住新帧后，旧 id 按现有规则报 `STALE_SCREENSHOT`；设备侧仍接受最近窗口内的推送 id；
- 推送帧没有 marks：`mark` 点击按现有 `MARK_NOT_FOUND` 处理，提示改用坐标或 `screenshot(marks=true)`。

## 7. 本机模式

本地模式没有平台，保持与远程模式相同的工具语义：

- Qt 本地会话处于 `approved/active` 时复用同一个推流调度器，在 Qt 内存中按会话保存最新完整帧（带 sequence/几何/frame_id）；
- `LocalBridge` 增加：
  - 本机桥内部端点 `POST /tool/get_pushed_screenshot`（仅本地 Go 桥调用，不是 MCP 工具）：返回元数据查询结果，沿用本地会话 token 与 `read_file` 权限校验；
  - `POST /pushed-screenshot/fetch`（或同类路径）：Bearer token + 本机会话校验，返回最新帧元数据 + 图像字节（二进制或 JSON base64，需在本地读取上限内）；
- `localbridge.Client` 实现与 `platformclient` 相同的 `PushedScreenshotFetcher` 接口，agenttools 逻辑完全复用；
- 会话结束/拒绝/过期清理本地缓存与推送帧几何。

## 8. 代码改动范围

### Go

| 文件/模块 | 改动 |
| --- | --- |
| `internal/platform/protocol/protocol.go` | 新增帧类型常量、`ScreenshotFrame` 等嵌套结构、`server_capabilities` 字段 |
| `internal/platform/screenshotpush/` | 新增缓存管理器、staging、分块装配、限流、预算淘汰、陈旧判定与单测 |
| `internal/platform/core/handler_screenshot_push.go` | 新帧分发与业务处理 |
| `internal/platform/core/service.go` / `handler.go` / `handler_session.go` / `janitor.go` | 挂接管理器、dispatch、所有会话终止路径清理 |
| `internal/platform/config/config.go` | 新配置默认值与 Validate |
| `internal/agenttools/catalog.go` | 新工具常量、schema、描述、注解、加入默认面 |
| `internal/agenttools/desktop.go` | 注册新组合工具 |
| `internal/agenttools/desktop_screenshot_push.go` | 等待轮询、取图、几何登记、错误映射 |
| `internal/platformclient/client.go` / `cache.go` / `dispatch.go` | 注册后端 handler、缓存取图分块、server capability 处理 |
| `internal/platformclient/tools_screenshot_push.go` | 元数据查询、fetch/cache、错误映射 |
| `internal/localbridge/client.go` | 本机缓存元数据/取图接口 |
| `cmd/smoke` 等 | 如涉及后端接口自检/契约测试，同步补充 |

### Qt

| 文件/模块 | 改动 |
| --- | --- |
| `qt-client/src/vision/` | 新增推流调度器/变化检测/推送帧几何表；`VisionService` 增加推送抓屏入口与坐标换算分支 |
| `qt-client/src/platformclient.h/.cpp` | 分块发送 `screen_frame_begin/chunk`、`screen_frame_unchanged`、处理 `screen_push_hint` / `screen_frame_rejected`、识别 `server_capabilities`、socket 背压检测 |
| `qt-client/src/platformevents.cpp` / `mainwindow.*` | 根据活动会话列表驱动推流启停；Agent 原生输入操作完成后通知调度器；不增加 UI 元素 |
| `qt-client/src/nativeops.*` / `platformevents.cpp` | 原生操作完成时触发立即抓帧需求（仅通知调度器，不改变操作结果） |
| `qt-client/src/localtools.cpp` / `localbridge.*` | 本机模式元数据查询与取图端点 |
| `qt-client/tests/` | 调度器、变化检测、几何表、分块编码、协议互操作、本机端点测试 |

## 9. 测试与验收

### Go 单测/集成

- 协议：新帧编解码、分块大小、非法字段、版本兼容、`server_capabilities`。
- 平台缓存：
  - 分块顺序/缺失/重复/乱序、size/sha 校验失败、半帧覆盖、半帧超时丢弃；
  - sequence 单调、重复帧忽略、原子替换；
  - 帧率限制与突发、单帧大小上限、全局预算淘汰；
  - 设备/操作者身份、会话归属、状态、`read_file` 权限、过期拦截；
  - 所有会话终止路径清理（关闭、拒绝、中断、设备断线、操作者断线、密码轮换、janitor 过期）；
  - `verified_at` / `stale` 判定、`unchanged` 心跳。
- MCP/工具：
  - 元数据查询、等待超时（正常 OK）、轮询、`updated`/`unchanged`/`no_frame`/`timed_out`；
  - 平台取图分块、查询到取图之间帧被替换时以结果元数据为准；
  - 不触发设备下载/抓屏；旧平台/旧设备错误码映射；
  - 几何登记后 `click`/`drag` 使用推送 id；`read_color` 对推送 id 明确报错。
- 本机桥：元数据/取图端点、token、会话权限、缓存清理。

### Qt 测试（ctest）

- 调度器（假时钟/假画面源）：
  - 无会话停表；空闲指数退避；变化后重置；输入/需求窗口重置；需求窗口过期自然退避；
  - 令牌桶与突发；拥塞降速/降质量；最新帧优先丢旧帧。
- 变化检测：静止/光标闪烁不触发；真实 UI 变化触发；活跃期小变化仍上传。
- 编码分块：最长边 1280、JPEG 质量档、单块 ≤ 64 KiB 原始数据、超限降质量/丢弃。
- `DeviceGate`：Agent 操作占用时推送跳过本拍，不阻塞；推送不写 `SnapshotStore`、不落盘、不触发 `SessionLimiter`。
- 坐标：推送几何表登记/布局变化清空/会话清空；`click`/`drag`/`move_mouse` 接受最近推送 id；像素类工具拒绝。
- 平台互操作：分块推送、`screen_push_hint`、`screen_frame_rejected`、旧平台无能力时不启动。

### 真机验证

- 15 分钟空闲 + 连续操作：CPU、内存、上行带宽、耗电；
- 本机输入/Agent 点击输入后立即帧延迟、5 fps 上限、`screenshot(marks=false)` 推送取图延迟；
- `run_command` 改界面后通过提示取到新帧；
- 画面不变时 `unchanged` 返回；锁屏/UAC 抓屏失败静默退避；
- 多显示器/混合 DPI、全屏独占应用、多活动会话隔离与带宽；
- 会话关闭立即停推并清平台缓存；平台/设备断线重连；
- 旧客户端 ↔ 新平台、新客户端 ↔ 旧平台兼容；
- 本地模式完整流程。

## 10. 实施顺序与分工

1. **M0 契约冻结**
   - 冻结帧名、字段、错误码、工具 schema、能力名、配置默认值；
   - 更新本计划与接口契约测试骨架。
2. **M1 平台核心（Worker A）**
   - protocol、screenshotpush 管理器、core handlers、配置、清理路径、单测。
3. **M2 MCP 工具（Worker A）**
   - platformclient 查询/取图缓存、agenttools 工具、localbridge、错误映射与测试。
4. **M3 Qt 客户端（Worker B）**
   - 推流调度器/差分/编码分块、PlatformClient 收发、几何表与坐标兼容、本机桥端点、ctest。
5. **M4 验收**
   - Go 全量 + race、Qt 构建 + ctest、契约/互操作测试、真机性能与兼容验证、文档更新。

## 11. 文档更新清单

- `docs/README.md`：新增推流截图能力、协议帧、资源上限、平台清理规则、工具数量（默认面 34 / 完整 47）。
- `README.md`：在 `screenshot` 条目说明 `marks=false` 复用推送缓存与自适应推流。
- `qt-client/resources/AGENT_GUIDE.md`：`screenshot(marks=false)` 优先推送帧，精确/标注/像素仍走设备实时抓屏。
- 示例配置：`configs/platform.yaml` / 本地配置注释补充新配置项。
- 本计划文档随实现进展更新状态与已验证结果。

## 12. 风险、边界与 P1 演进

| 风险 | 对策 |
| --- | --- |
| 连续抓屏占用 CPU/耗电 | 空闲退避不编码不上传、块差分过滤噪声、工作线程、拥塞降速降质量、默认上限 5 fps |
| 推送与 Agent 操作争用抓屏 | `DeviceGate` 尝试获取失败即跳过本拍，Agent 优先 |
| 平台内存膨胀 | 每会话仅最新一帧、单帧 1 MiB、全局 128 MiB 预算、最旧淘汰、半帧超时清理 |
| 协议 256 KiB 帧超限 | 设备/平台双向分块，原始块 64 KiB；编码后超限先降质量再丢弃 |
| 推送 id 点击 stale | 设备保留最近 32 帧几何窗口并允许点击，布局变化/会话结束清空；MCP 仍按最新登记保护 |
| 静止画面误报 stale | `screen_frame_unchanged` 心跳刷新 `verified_at`；只有失联才算 stale |
| 旧版本混用 | `server_capabilities` + `screen.push` 能力协商；明确 `UNSUPPORTED_PLATFORM` / `UNSUPPORTED_CLIENT` |
| 测试依赖真机 | 调度器/差分/拥塞用假时钟、假画面源、假网络做确定性单测；真机只做性能与互操作验收 |

P1 候选（需真机数据证明收益后再做）：

- 变化区域增量传输（设备只编码变化 tile，平台合成后交给 Agent）：可能进一步降低带宽/编码，但平台合成与重编码增加 CPU 和一致性复杂度；
- 按应用/全屏状态调整抓屏策略或排除项；
- 设备侧长期空闲时用窗口事件钩子进一步减少低频抓屏（保留更低频兜底）。

## 13. 建议默认参数（实现前冻结）

| 参数 | 建议值 | 备注 |
| --- | --- | --- |
| 推送帧率上限 | 5 fps | 平台配置 `screenshot_push_max_fps`，客户端令牌桶同值 |
| 采样最小间隔 `T_min` | 200 ms | 对应 5 fps |
| 采样最大间隔 `T_max` | 1600 ms | 空闲退避上限，可调 |
| 需求窗口 | 约 1500 ms | 取图/输入事件触发后保持 `T_min` |
| 抓屏尺寸 | 最长边 1280 | 整个桌面 |
| 编码 | JPEG，质量 70 起 | 超限/拥塞逐级降质量 60→50，再超则丢弃 |
| 分块 | 原始 64 KiB/块 | base64 约 87 KiB，低于 256 KiB 帧上限 |
| 平台单帧上限 | 1 MiB | `screenshot_push_max_frame_bytes` |
| 平台缓存预算 | 128 MiB | `screenshot_push_cache_bytes`，含 staging |
| 陈旧阈值 | 3 s | `screenshot_push_stale_after_sec`，按 `verified_at` |
| 推送帧几何保留 | 每会话最近 32 帧 | 约 6–16 秒，布局变化清空 |
| 半帧超时 | 2 s | janitor 清理 |

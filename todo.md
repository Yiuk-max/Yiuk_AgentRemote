<!-- 22 新增用户系统（计划微服务）与数据库持久化，尝试引入邮件验证码   先不做

23 客户端版本更新，数据库存储setup安装包，客户端拉取并完成更新 -->先不做

## 当前待办

### 工具可靠性改进

1. [x] **P0：会话在 MCP 重载后可恢复、可清理**
   - 本地 `operator-identity.json` 保存随机恢复凭据，平台只保存其 SHA-256 摘要；`list_sessions`、`takeover_session`、`close_my_sessions` 按该身份授权。MCP 断开后保留会话 2 分钟，同身份重连自动恢复；超时后中断并通知设备、取消任务与传输。旧客户端无稳定身份时仍在断线时立即收敛。
   - 限制：平台状态仍为内存态，平台进程重启后会话记录会丢失；设备离线时服务端仍关闭会话并返回关闭结果，设备端只能在重连后同步收敛。

2. [x] **P1：支持后台窗口 UIA 读取和操作**
   - `inspect_window` 支持最小化窗口的 UIA 读取，`include_offscreen` 可请求离屏控件；最小化窗口截图返回 `WINDOW_MINIMIZED`。restore 使用 `SW_SHOWNOACTIVATE`，不主动夺取前台焦点。操作可用性仍取决于 Windows 和应用的 UIA provider。

3. [x] **P1：接入用户已登录的 Edge/Chrome**
   - `browser_open(reuse_user_profile=true)` 可读取默认 profile 下的 `DevToolsActivePort` 并连接已登录 Edge；Edge 用户先在 `edge://inspect` 允许当前浏览器远程调试。若浏览器不允许默认 profile 启动 CDP，会返回 `BROWSER_PROFILE_IN_USE`；临时 profile 与显式 endpoint 路径继续可用。
   - 限制：普通启动中的浏览器不能被事后强行加端口；Chrome 136+ 不允许对默认 profile 启用 CDP，需使用显式 endpoint 和专用调试 profile。

4. [x] **P1：补全 Chromium 输入控件语义**
   - CDP Accessibility 快照输出焦点、选中/勾选状态及可编辑控件矩形；UIA 快照输出编辑值、焦点与 selection/toggle 状态。密码框不读回。动作结果区分投递和可验证状态，不能验证时保留 `verified:false`。

5. [x] **P1：降低快照和语义操作对一次性编号的依赖**
   - UIA/CDP 快照改为每个元素最多执行一次写操作；同一快照可操作不同元素，滚动不消费 UIA 写入资格。重渲染后按唯一语义信息重新定位；歧义或消失时停止。新 inspect 仍会替换该窗口/会话的旧快照，编号有效期仍为 60 秒。

6. [x] **P1：给文本输入增加控件级焦点和结果验证**
   - `type_text` 可按焦点控件名称/AutomationId 预检；发出文本后回读 UIA 值，若可读但不匹配则返回 `TEXT_INPUT_NOT_ACCEPTED` 并标注文本已发送。不可读取时回报实际焦点信息和 `verified:false`。旧客户端无法确认目标焦点时返回 `FOCUS_VERIFICATION_UNAVAILABLE`，提示先检查而不盲目重发。

7. [x] **P2：支持活动续期的会话 TTL**
   - 有效 `Authorize` / `Activate` 活动将批准会话的到期时间滑动延长一个配置 TTL，绝对最长 24 小时；无活动时仍按当前到期时间过期。审批等待 TTL 不变，续期后的到期时间会同步给设备 UI。

8. [x] **P2：降低窗口列表噪声**
   - `list_windows` 默认排除不可见、零面积和 Win32 tool 窗口；支持 `include_hidden`、`include_auxiliary`、`process_name`、`title`，先过滤后分页并据过滤结果计算 `count` / `truncated`。

### Chromium 与最小化窗口补充

1. [x] **读取网页自定义弹窗按钮**
   - CDP 快照在 Accessibility 树之外补充可见 DOM 交互控件；`inspect_window` 连接浏览器 CDP 后可读到网页 dialog、alertdialog 及其按钮，`act_on_element` 使用快照内 DOM 定位操作。

2. [x] **读取 Chromium 未暴露的输入框**
   - 对可见 input / textarea / select / contenteditable 补充 role、邻近标签、矩形、实时值、焦点和可写动作；DOM 重渲染后会校验控件角色与名称，定位不再对应原控件时返回 `STALE_ELEMENT`。

3. [x] **修复 Chromium 文本输入假阴性**
   - 聚焦的网页编辑控件通过 CDP 校验焦点并回读 DOM 值；UIA Document 的 Value 不再作为输入值，避免把 URL 误判成输入框内容。无法回读时保留 `verified:false`，不会提示盲目重发。

4. [x] **让最小化 Edge 页面操作真实生效**
   - 有 CDP 快照时，网页操作和无坐标滚动经 CDP 执行，不还原或前置 Edge；滚动检查页面位移，无位移返回明确错误。没有 CDP 快照时，最小化 UIA invoke 和 Win32 滚轮明确拒绝，不再报告假成功。

### 其他待办

30. [ ] `find_on_screen` / `click_target` 已支持 `region`；补充「从最近一帧直接裁模板」路径，免去 `save_template` 往返。
34. [ ] 模板来源优先提取 exe/快捷方式图标资源，屏幕裁剪作为兜底。

> 27/38 的代码已完成但**真机复验仍挂 M4**（`expect_window_title` 不匹配时是否真做到"一个键都不发"）。

## 已完成（2026-12-01，b05）

- 47 客户端断线重连（T-47 `efbca39` + T-48 `f2a4e0b`）：入站存活检测（`linkStaleMs` 45s 无平台帧即判掉线）、单次建连超时、失败必排程重试（1/2/4/8/16/30s）、`connectToPlatform()` 不再静默 return、`disconnectFromPlatform()` 总是通知 UI；界面文案只由 `state()` 推导、按钮点击必有反馈、断线关孤儿模态框并提示一次托盘。诊断与证据见 `docs/collab/b05-bug-diagnosis.md`。
- 自验：Qt CTest 6/6 通过（新增 `yiuk-platform-link-test` 28 断言）；原始假平台复现装置回归通过。**非 Tester 独立验收**（用户指令本轮不派 Tester）。
- 未验证：真机界面观感、真实平台端到端（Gateway+core+Redis+TLS）、公网丢包下 `linkStaleMs` 取值。
- 已发布 **0.2.2**：`Release/delivery-0.2.2/`（ZIP + setup，`build-info.txt` 绑定 HEAD `8f17580`，工作区干净），隔离目录启动冒烟与 `mcp-surface` 28/28 通过。

## 已完成（2026-12-01，b02）

- 25 坐标空间：`take_screenshot` / `find_on_screen` / `click` / `click_target` / `move_mouse` / `drag` 统一返回 `scale`、`coordinate_space:"screenshot"`、`coordinate_note`；设备端视觉抓帧在已有快照时沿用其输出宽度，坐标与用户看到的图同比例 → `aa8e13d`、`a7c1dd6`（drag），合入 `c80049d`。
- 26 上传覆盖：`overwrite=true` 改为 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` 原子替换 + 3×50ms 有界重试，失败保留原目标；空文件路径同源 → `39551f9`。
- 36/37 窗口工具：新增原生 `window.list` / `window.at` 与 MCP `list_windows` / `window_at`（句柄/标题/类名/进程/物理 rect/最小化/前台；`window_at` 用截图坐标换算），工具面 28 个 → `39551f9`。
- 44 孤儿会话：owner 连接已不在线时明确返回 `SESSION_ORPHANED`（提示重新 `request_connection`）；在线跨操作者仍 `PERMISSION_DENIED`，不自动恢复所有权 → `aa8e13d`。

> b02 测试从简：Workers 只做编译 + 受影响包单测，Tester 只做一次合并树编译与定向验证；上传覆盖与窗口枚举未做真机复验。

## 已完成（2026-12-01，b03）

- 31 `take_screenshot` 支持可选 `region` + `scale`：按最近截图坐标映射为物理矩形→裁剪→缩放，新快照几何保持与 click/window_at 一致；`region` 与 `max_width` 互斥，旧客户端返回 `UNSUPPORTED_CLIENT` → `45b225b`、`19c5faa`。
- 35 `save_template` 支持 `auto_tighten`（默认 false）：alpha 包围盒或边缘背景色收缩到非背景包围盒，返回实际 `region` / `original_region` / `tightened`，配额按收缩后判断 → `45b225b`。
- 41 设备端会话过期提示：`close_session` 的 `code`/`message` 透传到设备 UI，`SESSION_EXPIRED` 标记为 expired 而非 closed，状态栏/tray/activity 一次性提示，`session_status expired` 去重 → `6a3d30f`。
- 46 原生键盘/文本通道：新增 `input.keys` / `input.type` 与平台白名单；`press_keys` / `type_text` 原生优先，旧客户端回退脚本，前台断言仍在 SendInput 前校验 → `6a3d30f`。

> b03 未做真机抓屏/键鼠/过期弹窗复验；T-32/T-33/T-34 仍在待办。

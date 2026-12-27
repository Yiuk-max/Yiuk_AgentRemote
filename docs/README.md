# AgentRemote 项目文档

> 本文是仓库 `docs/` 下的唯一聚合文档，浓缩已实现能力、核心约束、开发打包命令与已知问题。工具 schema 与字段的唯一事实源是 [`internal/agenttools/catalog.go`](../internal/agenttools/catalog.go)；历史协作记录与旧方案已从工作区移除，需要追溯请查 `git log`。

## 1. 架构与核心约束

设备端主动出站连到 Go 平台，Agent 在设备所有者批准的会话里执行命令、传文件或操控桌面。平台拆成 `core`（业务）与 `gateway`（socket），之间只传原始帧，Redis 仅存路由。

```text
操作者侧 (yiuk-mcp stdio / platformclient) ──WSS──► Go 平台 (core + gateway + Redis) ◄──WSS── 设备端 (Yiuk Qt Client)
```

### 不可破坏的不变式
1. **设备码 ≠ 凭据**：`device_id` 只用于寻址；所有权靠 32 字符 `temporary_password`（160 bit，服务端只存 salt+SHA-256，设备端 DPAPI 加密）。密码不匹配分配新码；`revoked` 检查先于密码校验与在线冲突判定。
2. **批准即全权，未批准不执行**：`requested` / `pending_approval` / 终态会话一律拦截；带对临时密码直接批准，不带则设备端弹窗审批（审批通过回传临时密码供重连免弹窗）。
3. **`request_id` 全局幂等、断线不自动重放**：结果不确定时报 `result_unknown`（与 `failed` 区分）。`request_id` 是任务幂等键，`correlation_id` 仅配对单次请求响应。
4. **单连接串行、连接表只在 gateway**：路由表 `route:*` 不构成授权，清理时必须比较值归属后再删。
5. **敏感内容不落服务端日志**：临时密码、命令正文、完整输出、`ask_user` 问答不写日志；本地 `operator-identity.json` 仅向平台上报 SHA-256 摘要。
6. **原生能力不等于授权**：`execute_native` 白名单操作与 `execute_command` 共用会话授权、任务限额与幂等；设备上报 `capabilities` 仅决定可用性。

### 资源上限与标识符
- 默认上限（`internal/platform/config/config.go`）：`max_connections` 1024、`max_devices` 1024、`max_sessions` 2048、`max_sessions_per_device` 8、`max_tasks_per_session` 2、`session_timeout_sec` 600（活动滑动续期，绝对上限 24h）、`approval_timeout_sec` 120、`heartbeat_timeout_sec` 45、`max_output_bytes` 2 MiB、`max_download_bytes`/`max_upload_bytes` 32 MiB、`max_frame_bytes` 256 KiB、`native_argument_max_bytes` 128 KiB。
- 截图推流上限（`internal/platform/config/config.go`）：`screenshot_push_max_fps` 5、`screenshot_push_max_frame_bytes` 1 MiB、`screenshot_push_cache_bytes` 128 MiB（全平台最新帧缓存 + 未完成半帧）、`screenshot_push_stale_after_sec` 3、`screenshot_push_chunk_bytes` 64 KiB（base64 后仍低于单帧上限）。平台每会话只保留最新一帧完整图像，所有会话终止/断线/过期/密码轮换路径立即清空。
- Qt 原生结果信封上限 `32 KiB`（`qt-client/src/nativeops.h`），取消宽限 `2000 ms`；抓屏会话互斥 + `100 ms` 最小间隔，进程级 `devicegate` 互斥抓屏与输入；模板配额 100 个 / 32 MiB / 单个 4 MiB / 2048×2048；ROI 缓存 32 条 / TTL 10 s；仅最新快照保留像素（≈16 MB）。
- 6 个 ID：`device_id`、`connection_id`、`session_id`、`request_id`、`correlation_id`、`password_version`。3 个凭据：`temporary_password`、`player_password`、`local-api token`（`local-api.json`）。
- 绿色化数据目录：优先 `<exe>\data\`（`screenshots\`、`templates\`、`*.json` 等），不可写时回退 `%LOCALAPPDATA%\Yiuk\DeviceAssist`。

## 2. 已实现能力总览

完整目录 **46 个工具**（默认 `computer-use` 精简面 33 个）、**18 项原生操作**（`screen.capture` / `screen.release`、`input.{click,move,drag,keys,type}`、`vision.{find,click_target,save_template}`、`window.{list,at,inspect,act,capture,scroll,manage,steps}`、`browser.{open,targets,snapshot,act}`）。

| 分类 | 已实现能力 | 说明 |
| --- | --- | --- |
| **设备与会话** | `list_devices`、`get_device_status`、`request_connection`、`get_session_status`、`close_session`、`list_sessions`、`takeover_session`、`close_my_sessions` | 支持 `device_id`/`device_name`；MCP 断线保留 2 分钟恢复窗口（同 `operator-identity.json` 接管）；单实例客户端 + 平台自动退避重连（1/2/4/8/16/30s） |
| **命令与文件** | `run_command`、`execute_command`、`get_command_result`、`cancel_command`、`download_file`、`upload_file`、`list_dir`、`stat_path` | PowerShell 分块回传；上传 SHA-256 校验 + `MoveFileExW` 原子覆盖；链接只标注不跟随 |
| **截图与输入** | `screenshot`、`take_screenshot`、`click`、`move_mouse`、`drag`、`press_keys`、`type_text` | 抓屏/键鼠优先原生通道（旧端按需回退脚本，`drag` 仅原生）；内存直传免落盘 + 异步 `screen.release`；统一返回 `screenshot_id`/`scale`/`coordinate_space`；支持 `region` 裁剪缩放、前台窗口断言 `expect_window_title` 与焦点值回读校验。活动会话期间 Qt 客户端自适应推流整桌面截图（最长边 1280 JPEG，空闲指数退避不编码不上传、变化/需求窗口最高 5 fps、事件即时帧、块级差分与拥塞降级），平台内存只留最新一帧；`screenshot(marks=false)` 自动优先使用平台推送缓存中的最新桌面帧（不触发设备抓屏或文件下载，无推送/旧版本时回退实时抓屏），返回推送帧 `screenshot_id` 可用于 `click`/`drag`/`move_mouse`（设备保留最近 32 帧几何）；`marks=true` 或带 `region` 仍走设备实时抓屏，像素类工具仍要求 `screenshot` |
| **窗口与控件树** | `list_windows`、`window_at`、`inspect_window`、`act_on_element`、`scroll`、`window_action`、`run_steps` | 顶层窗口过滤 + 框架识别（`qt`/`electron`/`cef`/`chromium`/`unknown`）+ Qt DPI 坐标换算；UIA 控件树/父子路径/分页/`since` diff；PrintWindow 窗口图；后台无焦点最小化/还原；1–8 步 `run_steps` 顺序执行与 `observe` 回读 |
| **浏览器 CDP** | `browser_open`、`browser_targets`、`browser_snapshot`、`browser_act` | 本机回环 CDP，支持复用已登录 Edge `DevToolsActivePort`；AX 树 + DOM 补充节点（含弹窗与输入框实时值）；最小化页面操作/滚动不抢前台；会话隔离 |
| **视觉与等待** | `find_on_screen`、`find_image`、`click_target`、`save_template`、`read_color`、`read_progress`、`wait`、`wait_for`、`wait_for_change`、`wait_until_stable` | UIA（支持口语后缀、Invoke 优先）→ Windows OCR → OpenCV（灰度/alpha 掩膜/边缘/多尺度/ROI 缓存）；`click_target` 歧义保护不乱点；软件交互规则（按 exe 配置自动/控件优先/OCR/截图坐标）；设备端帧差等待与像素/进度条读取 |
| **人工协同** | `ask_user`、`get_user_reply` | 单选（≤6）或自由输入；区分 `pending`/`answered`/`cancelled`/`timed_out`/`result_unknown`，只有 `answered` 是明确答复；每设备 1 个待答、每会话保留 32 条 |
| **活动面板** | `yiuk-activity-panel.exe` | 独立纯 Win32 半透明悬浮终端，按操作类型着色，不抢焦点 |

工具面通过 `YIUK_TOOL_PROFILE` 控制：`computer-use` / `minimal`（默认精简面 33 工具）与 `full`（完整 46 工具）。

## 3. 构建、测试与打包

### Go 平台与 MCP
```powershell
go build -o platform-core ./cmd/platform-core
go build -o platform-gateway ./cmd/platform-gateway
go build -o yiuk-mcp.exe ./cmd/yiuk-mcp
gofmt -l .; go vet ./...; go test ./... -count=1
go test -race ./internal/agenttools/ ./internal/platformclient/ ./internal/localbridge/ ./internal/platform/gateway/ -count=1
```

改过 `internal/platform/edge/edgepb/edge.proto` 后：`cd internal/platform/edge/edgepb && buf generate --template buf.gen.yaml .`。

### Qt 客户端与测试（本地 Qt 6.11.1 + MinGW 13.1 + OpenCV 4.12.0 静态）
```powershell
cmake -S qt-client -B qt-client/build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build qt-client/build-qt
cd qt-client/build-qt; ctest --output-on-failure
```

注意：MinGW GCC 13.1 编译 WinRT/UIA 接口（`ocrlocator.cpp`）必须带 `-fno-devirtualize`，避免纯虚调用被优化成 `0xC0000005`；WinRT 头文件不可在 MinGW 下直接包含，使用手写 ABI。

### 打包与部署
```powershell
pwsh -File qt-client/package.ps1 -BuildDir qt-client/build-qt -QtBin D:/QT/6.11.1/mingw_64/bin -OutputRoot Release/delivery-next
# 可选安装包：加 -Iscc 'D:/Inno Setup 7/ISCC.exe'，改版本需同步 qt-client/CMakeLists.txt 与 qt-client/installer/YiukDeviceAssist.iss
```
- 服务端部署：`sudo ./deploy/install-platform.sh /path/to/server.crt /path/to/server.key`，或使用 Docker（`Redis` + `core` + `gateway`）。
- 视觉/OCR 基准：`spike/vision/README.md`。
- 客户端默认服务器 `103.185.248.64:29564`（内置玩家密码，设置页支持一键恢复默认）。

### 本机模式启动（跳过会话审批）
使用 `configs/platform.local.yaml` 在本机拉起纯内存平台（监听 `127.0.0.1:29564`、明文、内置玩家密码 `Yiuk29564`、`auto_approve: true`）：
```powershell
pwsh -File scripts/start-local-platform.ps1
# 或手动依次启动三个进程：
go run ./cmd/dev-redis
go run ./cmd/platform-core -config configs/platform.local.yaml
go run ./cmd/platform-gateway -config configs/platform.local.yaml
```
客户端可在设置页点击切换为「本地模式」（自动切到 `127.0.0.1:29564` 并关闭 TLS；打包版若附带后端可执行文件会自动拉起本机三进程）。重启后连接、会话、路由均清空，与内存平台一致；`ask_user` 仍会弹窗询问人工。

## 4. 第三方组件摘要

发布包包含 `yiuk-device-assist.exe`、`yiuk-activity-panel.exe`、`yiuk-mcp.exe`、Qt 6.11.1 动态库（LGPL-3.0）、MinGW-w64 运行库（GPL-3.0 + GCC Runtime Library Exception）、静态链接的 OpenCV 4.12.0 core/imgproc/zlib（Apache-2.0）、纯 Go 依赖（BSD-3-Clause / Apache-2.0，含 `santhosh-tekuri/jsonschema`、`modelcontextprotocol/go-sdk`）。许可文本存放在 `qt-client/resources/third-party/`，打包脚本自动复制。

## 5. 已知薄弱点与踩坑提示

- **平台薄弱点处理状态**：
  - `#3`（`ResultFromCursorBudget` 按帧预算分页）、`#5`（上传轻量窗口背压 + 投递失败转 `result_unknown`）、`#7`（阻止 `RoleDevice` 冒充 operator）、`#8`（`AppendOutputDetailed` 截断不重复发尾帧）、`#11`（`deploy/healthcheck-gateways.sh`）均已在代码层收口；真机压测与多网关实际接入仍待部署验收。
- **桌面自动化已知坑**：
  - **UIPI**：普通权限客户端发给提权窗口（如任务管理器）的 `SendInput` 会被静默丢弃。
  - **Qt UIA 坐标**：Qt 无障碍桥上报逻辑像素，DPI 缩放时需按窗口 DPI 换算物理像素。
  - **激活与双击**：500 ms 内同点再按可能触发双击最大化。
  - **灰度判据**：亮度相同的不同色相无法被灰度帧差识别；采样前需等 DWM 合成。
  - **Chrome 136+**：禁止默认 profile 启用 CDP，需显式 `--remote-debugging-port` 与独立调试目录；Edge 可通过 `edge://inspect` 启用。
  - **本机 TLS 互操作**：`allow_insecure: true` 时网关仍只服务 TLS，且需在证书目录启动。

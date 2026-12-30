# Yiuk AgentRemote — AI Agent 使用指南

本文档面向通过 `yiuk-mcp.exe`（MCP stdio）接入 Yiuk Device Assist 的 AI Agent。操作前先阅读同目录 [`AGENT.md`](AGENT.md)，其中的键鼠授权、耗时上限、文件中转、浏览器默认复用与自适应记录规则优先

## 1. 配置与连接

`yiuk-mcp.exe` 读取程序数据目录下的 `platform-client.json`（优先 `<exe>\data\`，不可写时回退 `%LOCALAPPDATA%\Yiuk\DeviceAssist`）。该文件由 Qt 客户端自动维护，包含平台地址与 TLS 配置；玩家密码已内置，不需要也不应在配置中修改地址、凭据或 TLS 选项

- **远程模式**：默认连接 `103.185.248.64:29564`（TLS）。建立会话时带有效 32 位 `temporary_password` 直接批准；不带则设备端弹审批框，批准后平台回传当前临时密码供断线重连使用
- **本地模式**：客户端设置页切换后连接 `127.0.0.1:29564`（明文，`auto_approve: true`）。`request_connection` 不带密码也会直接批准；错误的密码仍会被拒绝；`ask_user` 仍会弹窗询问设备用户
- MCP 程序应保持在软件安装目录，不要复制到其他位置，以确保能访问同目录的规则和指南

## 2. 标准工作流

1. **发现设备**：`list_devices` 或 `get_device_status`，可用 `device_id` 或 `device_name`（平台重启后 id 会变化）
2. **建立会话**：`request_connection(device_id, purpose, temporary_password?, wait_for_approval_seconds?)`。返回 `pending_approval` 时用 `get_session_status(wait_seconds=...)` 轮询等待批准。批准后会话拥有执行命令、读文件和写文件的全部能力，不再需要也不能传入 `permissions`
3. **执行操作**：
   - **命令与文件**：`execute_command` / `run_command`、`get_command_result`、`cancel_command`；`list_dir` / `stat_path`；`download_file` / `upload_file`（SHA-256 校验，默认不覆盖）
   - **桌面与窗口**：优先 `list_windows` → `inspect_window` / `act_on_element` / `run_steps`，其次 `find_on_screen` / `click_target`，最后才用 `screenshot` / `take_screenshot` + `click` / `move_mouse` / `drag` / `press_keys` / `type_text`。抓屏、鼠标键盘、拖拽、窗口/UIA、浏览器和视觉定位全部走原生通道；设备不支持时返回 `UNSUPPORTED_CLIENT`
   - **浏览器（CDP）**：`browser_open`、`browser_targets`、`browser_snapshot`、`browser_act`。除非明确要求或特殊需要，`browser_open` 默认优先复用现有已登录状态浏览器（`reuse_user_profile=true` 或复用已有调试端口 `endpoint`）
   - **视觉与等待**：`find_image`、`save_template`、`read_color`、`read_progress`、`wait`、`wait_for`、`wait_for_change`、`wait_until_stable`
   - **实时画面**：活动会话期间设备端自适应推送桌面帧到平台内存；`screenshot(session_id, marks=false)` 优先直接返回最新推送帧，无帧时回退实时抓屏。`marks=true`、`region`、像素读取和模板使用实时抓屏
   - **人工协同**：`ask_user`（最多 6 个选项或自由输入）、`get_user_reply`；仅 `status == "answered"` 表示明确答复
4. **结束会话**：`close_session` 或 `close_my_sessions`；MCP 重载后可用 `list_sessions` / `takeover_session` 恢复本人会话

## 3. 关键约束

- **结果不确定不自动重放**：`result_unknown` 时先 `get_command_result`、截图或 `inspect_window` 观察现状，不要盲目重复提交
- **坐标基准**：`click` / `move_mouse` / `drag` 必须基于最近一次截图返回的 `screenshot_id` 与坐标系；推送帧只保留最近 32 帧几何，像素类工具需重新截图；窗口编号图仅用于 `act_on_element`，不是桌面点击坐标
- **UIPI 权限边界**：客户端以当前用户权限运行，无法向管理员权限窗口（任务管理器、UAC 弹窗等）注入键鼠输入
- **本地模式状态不持久**：本机平台为纯内存状态，重启后连接、会话与路由清空，需重新发现设备并申请连接
- 工具完整目录、字段与错误码以 `internal/agenttools/catalog.go` 和 `internal/mcpadapter/surface.go` 为准

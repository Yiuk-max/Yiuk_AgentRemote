# Yiuk AgentRemote — AI Agent 使用指南

本文档面向通过 `yiuk-mcp.exe`（MCP stdio）接入 Yiuk Device Assist 的 AI Agent，说明连接模式、会话流程、核心工具与关键约束。

## 1. 连接模式与配置文件

`yiuk-mcp.exe` 启动时按以下顺序读取配置（数据目录优先 `<exe>\data\`，不可写时回退 `%LOCALAPPDATA%\Yiuk\DeviceAssist\`）：

1. **`platform-client.json`**（由 Qt 客户端「设置」页自动维护）：
   - **远程模式**：连接远端平台（默认 `103.185.248.64:29564`，启用 TLS）。建立会话时：
     - 携带有效 32 位 `temporary_password` → 平台直接批准；
     - 不带临时密码 → 设备端弹出审批框，等待设备所有者点击批准（批准后平台会回传临时密码供后续断线重连免弹窗）。
   - **本地模式**：客户端切换为本地模式后，地址为 `127.0.0.1:29564`，`allow_plaintext: true`（明文 WSS）。本机后端启用了 `auto_approve: true`：
     - `request_connection` **不带 `temporary_password` 也会直接返回 `approved`**，设备端不会弹审批框，活动面板仍照常显示且所有者随时可关掉会话；
     - 若显式传入了错误的 `temporary_password`，平台仍会拒绝，不会降级为自动批准；
     - **`ask_user` 仍会弹窗向人提问**，不受自动批准影响。
2. **`local-api.json`**（兜底本机桥接）：仅当 `platform-client.json` 不存在或无效时使用。

> 提示：玩家密码（`player_password`）已内置于客户端与 `yiuk-mcp.exe`，无需在配置文件中填写；请勿擅自修改 `platform-client.json` 中的地址、凭据或 TLS 选项。

## 2. 标准工作流

1. **发现设备**：调用 `list_devices`（或 `get_device_status`）确认目标设备在线，获取 `device_id`。
2. **建立会话**：调用 `request_connection(device_id, purpose, permissions, ...)`：
   - 常用权限：`execute_command`、`read_file`、`write_file`（按需最小化申请，桌面/浏览器原生操作归属命令/会话授权）。
   - 若返回 `pending_approval`，轮询 `get_session_status` 等待设备所有者批准；若为本地模式或提供了正确临时密码，会直接返回 `approved`。
3. **执行操作**：
   - **命令与文件**：`run_command` / `execute_command` / `get_command_result` / `cancel_command`、`list_dir` / `stat_path` / `download_file` / `upload_file`。
   - **桌面与窗口**：优先结构化操作（`list_windows` → `inspect_window` / `act_on_element` / `run_steps`），其次 `find_on_screen` / `click_target`，最后才用 `take_screenshot` / `screenshot` + `click` / `move_mouse` / `drag` / `press_keys` / `type_text`。
   - **浏览器（CDP）**：`browser_open`、`browser_targets`、`browser_snapshot`、`browser_act`（支持复用已登录 Edge 并可在最小化状态操作）。
   - **视觉与等待**：`find_image`、`save_template`、`read_color`、`read_progress`、`wait`、`wait_for`、`wait_for_change`、`wait_until_stable`。
   - **实时画面**：活动会话期间设备端会自动把整桌面推送到平台内存（空闲退避，变化/操作时最高 5 fps）。调用现有 `screenshot(session_id, marks=false)` 即可直接拿到最新推送帧（无需先触发抓屏，返回的 `screenshot_id` 可直接交给 `click` / `drag` / `move_mouse`）；没有推送帧或旧版本会回退到设备实时抓屏。`marks=true`、ROI 裁剪、`read_color`、`read_progress` 或模板仍使用设备实时抓屏。
   - **人工协同**：`ask_user`（单选 ≤6 项或自由输入）、`get_user_reply`。仅当 `status == "answered"` 时视为明确答复。
4. **结束会话**：任务完成后调用 `close_session`（或 `close_my_sessions`）。

## 3. 关键约束与避坑

- **结果不确定不自动重放**：命令或输入返回 `result_unknown` 时，先用 `get_command_result`、截图或 `inspect_window` 观察现状，不要盲目重复提交。
- **坐标基准**：`click` / `move_mouse` / `drag` 等坐标操作必须基于最近一次 `take_screenshot` / `screenshot` 返回的 `screenshot_id` 与坐标系（推送帧只保留最近 32 帧几何，像素类工具需重新 `screenshot`）；`inspect_window(screenshot=true)` 返回的编号窗口图仅用于按编号调用 `act_on_element`，不能直接当桌面点击坐标。
- **本地模式重启即清空**：本机平台（`dev-redis` + `platform-core` + `platform-gateway`）为纯内存状态，重启后连接、会话与路由均会清空，需要重新 `list_devices` 和 `request_connection`。
- **UIPI 权限边界**：客户端以当前用户权限运行，无法向管理员权限窗口（如任务管理器、UAC 弹窗）注入键鼠输入。

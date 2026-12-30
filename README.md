# Yiuk Device Assist

**中文** | [English](#english)

**一个面向 Agent 的远控软件**

通过标准 MCP 协议，让你的 AI Agent 安全连接并操控 Windows 电脑——执行命令、传输文件、看屏幕、点控件、操作浏览器，还能随时弹窗向你求助。

默认通过加密云端中继跨设备远控；**也支持本地运行**（在设置里一键切换到「本地模式」，无需外部服务器即可让 AI 直接操控自己这台电脑）。

## 界面预览

| 客户端主页 | 桌面预览 |
| :---: | :---: |
| ![客户端主页](screenshots/home.png) | ![桌面预览](screenshots/desktop.png) |

| 使用文档 | 悬浮 Dock 状态栏 |
| :---: | :---: |
| ![使用文档](screenshots/docs.png) | ![悬浮 Dock 状态栏](screenshots/dock.png) |

## 工作方式

![Yiuk Device Assist 工作架构](docs/architecture.svg)

```text
Agent: request_connection(device_id="123456789", purpose="装打印机驱动",
                          temporary_password="...")  # 带密码直接连；不带则设备端审批
Agent: execute_command(session_id, "pnputil /add-driver ...")
Agent: get_command_result(session_id, request_id)
```

## 远程与本地双模式

- **远程模式（默认）**：设备主动出站连接云端中继（`103.185.248.64:29564`，TLS 1.2+），无需公网 IP 或端口映射；无有效临时密码时需本机弹窗批准。
- **本地模式（离线/本机运行）**：在客户端「设置 → 平台服务」切换后，自动拉起随包附带的本机服务（`127.0.0.1:29564`），跳过会话审批弹窗，适合只用 AI 操控自己这台电脑（`ask_user` 仍会弹窗向人提问）。
- **手机指挥 Agent 说明**：如需通过手机随时指挥 Agent 操控电脑，**需要在云端自行部署你的 Agent** 并接入本项目 MCP；本项目仅提供设备端客户端与连接中继能力，不内置托管云端 Agent。

## 核心能力

- **MCP 工具**：完整 46 个，默认 `computer-use` 精简面 33 个；设置 `YIUK_TOOL_PROFILE=full` 可恢复完整工具面。工具定义见 [`internal/agenttools/catalog.go`](internal/agenttools/catalog.go)。
- **命令与文件**：`execute_command` / `run_command`、分页读取结果、取消命令；分块上传下载，SHA-256 校验，默认拒绝覆盖；目录与文件属性查询。
- **桌面与窗口**：原生抓屏、自适应截图推流、鼠标键盘输入、拖拽、UIA 控件树与窗口操作、模板与 OCR/OpenCV 视觉定位、帧差等待。
- **浏览器**：通过 CDP 打开或连接 Chrome/Edge/Chromium，读写页面语义树并执行操作。
- **人工协同**：`ask_user` / `get_user_reply` 在设备端弹窗向人提问。
- **多语言界面**：支持在客户端「设置」中切换中文 / English，立即生效；该选项名称固定保持英文 `Language`，不随当前界面语言变化。
- **悬浮 Dock 与外观**：`yiuk-activity-panel.exe` 自动出现在屏幕顶部中间（无法拖出屏幕），全英文滚动展示当前动作；可在客户端「外观」页实时切换会话中的边缘动态细线（白色流光 / 彩虹细线 / 默认极简），超过 30 秒无动作自动显示 `thinking...`，结束会话 20 秒后自动收起关闭。

## 安全与约束

- 9 位设备码只用于寻址，所有权靠 32 字符临时密码；连接后可向 Agent 返回可选的系统版本、内存大小与显卡型号摘要。
- 带正确临时密码直接批准，否则设备端弹窗由所有者批准；批准后拥有全部会话能力，关闭会话立即终止运行中的任务。
- 命令以当前 Windows 用户权限执行，不做提权。
- 服务端状态全内存，重启清空；设备端临时密码用 Windows DPAPI 保存；支持 SHA-256 证书指纹固定。
- 客户端单实例运行；数据优先保存到程序目录 `data\`，不可写时回退 `%LOCALAPPDATA%\Yiuk\DeviceAssist`。

## 快速接入

1. 启动主软件 `yiuk-device-assist.exe`（默认已填入服务器地址，也可在设置页切换为本地模式）。
2. 打开客户端「使用文档」页，点击 **复制安装提示词** 发给支持 MCP 的 Agent，按提示完成注册并阅读 [`AGENTS.md`](qt-client/resources/AGENTS.md) 与 [`AGENT_GUIDE.md`](qt-client/resources/AGENT_GUIDE.md)。

或手动配置 stdio MCP（请保持 `yiuk-mcp.exe` 在软件安装目录，不要复制到其他位置）：

```json
{
  "mcpServers": {
    "yiuk": { "command": "C:/path/to/yiuk-mcp.exe", "args": [] }
  }
}
```

## 文档

- [项目文档](docs/README.md)：架构、约束、构建测试、版本号规则与打包
- [Agent 操作规则](qt-client/resources/AGENTS.md)
- [Agent 使用指南](qt-client/resources/AGENT_GUIDE.md)
- [待办](todo.md)

## 参考与致谢

本项目在桌面操控与工具设计思路上参考了 `dsh` 的 `computer-use` 插件与 `dsh-go` 项目，特此声明并致谢。

## 参与

设备端仅支持 Windows 10/11 x64；操作者侧 MCP 为跨平台 Go 程序。欢迎 PR / Issue。

---

<a id="english"></a>

# Yiuk Device Assist (English)

[中文](#yiuk-device-assist) | **English**

**Remote control built for AI Agents**

Connect your AI Agent securely to Windows PCs over the standard MCP protocol — run commands, transfer files, inspect screens, click UI controls, drive browsers, and prompt the human user whenever help is needed.

By default it relays across devices through an encrypted cloud server; **it also supports Local Mode** (one-click switch in Settings to control your own PC locally without any external server).

## UI Preview

| Client Home | Desktop Preview |
| :---: | :---: |
| ![Client Home](screenshots/home.png) | ![Desktop Preview](screenshots/desktop.png) |

| Docs | Floating Dock |
| :---: | :---: |
| ![Docs](screenshots/docs.png) | ![Floating Dock](screenshots/dock.png) |

## How It Works

![Yiuk Device Assist Architecture](docs/architecture.svg)

```text
Agent: request_connection(device_id="123456789", purpose="Install printer driver",
                          temporary_password="...")  # Direct connect with password; otherwise owner approves on device
Agent: execute_command(session_id, "pnputil /add-driver ...")
Agent: get_command_result(session_id, request_id)
```

## Remote & Local Dual Modes

- **Remote Mode (default)**: The device establishes an outbound TLS 1.2+ connection to the cloud relay (`103.185.248.64:29564`), requiring no public IP or port forwarding. Connections without a valid temporary password require local popup approval.
- **Local Mode (offline / self-hosted)**: Switch under `Settings → Platform Service` to automatically launch the bundled local backend (`127.0.0.1:29564`). Session approval popups are skipped for frictionless local AI control (`ask_user` prompts still appear when the Agent asks a question).
- **Phone-to-PC Control via Cloud Agent**: If you want to instruct an Agent from your phone to control your PC remotely, **you need to self-deploy your own Agent in the cloud** and connect it through this project's MCP server; Yiuk Device Assist provides the device client and relay connectivity and does not include a hosted cloud Agent.

## Core Capabilities

- **MCP Tools**: 46 tools in total, with a streamlined 33-tool `computer-use` profile enabled by default; set `YIUK_TOOL_PROFILE=full` to expose the full surface. Tool definitions live in [`internal/agenttools/catalog.go`](internal/agenttools/catalog.go).
- **Commands & Files**: `execute_command` / `run_command`, paginated output retrieval, command cancellation; chunked file upload & download with SHA-256 verification and overwrite protection by default; directory listing and path stat queries.
- **Desktop & Windows**: Native screen capture, adaptive screenshot streaming, mouse & keyboard input, drag-and-drop, UIA control tree inspection & actions, template matching and OCR/OpenCV visual location, and frame-diff waiting.
- **Browser**: Connect to or launch Chrome/Edge/Chromium over CDP to read semantic page snapshots and perform browser actions.
- **Human-in-the-Loop**: `ask_user` / `get_user_reply` pops up interactive questions on the target device.
- **Bilingual UI**: Switch between `中文` and `English` instantly in Settings; the setting label stays fixed as `Language` regardless of the active UI language.
- **Floating Dock & Appearance**: `yiuk-activity-panel.exe` appears automatically at the top center of the screen (clamped within screen bounds), scrolling live actions in English; switch active-session animated edge styles (`White Stream` / `Rainbow Edge` / `Default Minimal`) live on the **Appearance** page. Displays `thinking...` after 30 seconds of inactivity and auto-closes 20 seconds after a session ends.

## Security & Constraints

- The 9-digit Device Code is used strictly for addressing while ownership is authenticated by a 32-character Temporary Password; once connected, optional OS version, RAM size, and GPU summary can be reported to the Agent.
- Valid temporary passwords grant direct connection; otherwise the device owner approves via a local popup. Approved sessions have full session capabilities, and closing a session immediately terminates running tasks.
- Commands run under the current Windows user's permissions without privilege elevation.
- Platform state is kept purely in memory and cleared on restart; the device's temporary password is protected via Windows DPAPI; SHA-256 certificate fingerprint pinning is supported.
- Single-instance client; runtime data is stored in `data\` inside the program directory when writable, falling back to `%LOCALAPPDATA%\Yiuk\DeviceAssist`.

## Quick Start

1. Launch `yiuk-device-assist.exe` (the default server address is pre-filled, or switch to Local Mode in Settings).
2. Open the **Docs** page in the client, click **Copy Setup Prompt**, and send it to any MCP-capable Agent so it registers the server and reads [`AGENTS.md`](qt-client/resources/AGENTS.md) and [`AGENT_GUIDE.md`](qt-client/resources/AGENT_GUIDE.md).

Or register the stdio MCP server manually (keep `yiuk-mcp.exe` inside the installation directory; do not copy or move it elsewhere):

```json
{
  "mcpServers": {
    "yiuk": { "command": "C:/path/to/yiuk-mcp.exe", "args": [] }
  }
}
```

## Documentation

- [Project Documentation](docs/README.md): Architecture, constraints, building & testing, versioning rules, and packaging
- [Agent Operating Rules](qt-client/resources/AGENTS.md)
- [Agent Usage Guide](qt-client/resources/AGENT_GUIDE.md)
- [Todo](todo.md)

## Acknowledgments

Parts of the desktop automation and tool design ideas in this project were inspired by the `dsh` `computer-use` plugin and the `dsh-go` project.

## Contributing

The device client supports Windows 10/11 x64; the operator-side MCP adapter (`yiuk-mcp`) is a cross-platform Go binary. PRs and Issues are welcome.

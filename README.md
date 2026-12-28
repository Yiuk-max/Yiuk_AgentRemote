# AgentRemote

让会配置 Agent 的人，通过 MCP 连接普通用户的 Windows 设备，执行命令、传输文件并操作桌面。

设备端是 Windows Qt 客户端；操作者侧是任意支持 MCP stdio 的 Agent（`yiuk-mcp`）。客户端生成设备码和临时密码并主动出站连接平台，平台负责授权、中继和内存态会话。

## 界面预览

| 客户端主页 | 使用文档 |
| :---: | :---: |
| ![客户端主页](screenshots/屏幕截图%202026-12-28%20222308.png) | ![使用文档](screenshots/屏幕截图%202026-12-28%20222315.png) |

| 设置页 | 悬浮 Dock 状态栏 |
| :---: | :---: |
| ![设置页](screenshots/屏幕截图%202026-12-28%20222330.png) | ![悬浮 Dock 状态栏](screenshots/屏幕截图%202026-12-28%20222545.png) |

## 工作方式

```text
设备端（Windows）                       操作者侧（本机 / 服务器）
Yiuk Qt Client                          pi / Claude Desktop / Cursor ...
生成设备码 + 临时密码                         │ MCP stdio
主动出站连平台                                ▼
      │                                  yiuk-mcp
      └───────────► Go 平台 ◄────────────┘
                  （中继 + 授权）
```

```text
Agent: request_connection(device_id="123456789", purpose="装打印机驱动",
                          temporary_password="...")  # 带密码直接连；不带则设备端审批
Agent: execute_command(session_id, "pnputil /add-driver ...")
Agent: get_command_result(session_id, request_id)
```

## 核心约束

- 9 位设备码只用于寻址；所有权靠 32 字符临时密码。
- 带正确临时密码直接批准，否则设备端弹窗由所有者批准；批准后拥有全部会话能力（命令与文件读写，不再细分权限）。
- 会话绑定设备、操作者与到期时间；关闭会话会终止运行中的任务。
- 命令以当前 Windows 用户权限执行，不做提权。
- 服务端状态全内存，重启清空；设备端临时密码用 Windows DPAPI 保存；全链路 TLS 1.2+，支持 SHA-256 证书指纹固定。
- 客户端单实例运行；数据优先保存到程序目录 `data\`，不可写时回退 `%LOCALAPPDATA%\Yiuk\DeviceAssist`。

## 能力概览

- **MCP 工具**：完整 46 个，默认 `computer-use` 精简面 33 个；设置 `YIUK_TOOL_PROFILE=full` 恢复完整工具面。工具定义见 [`internal/agenttools/catalog.go`](internal/agenttools/catalog.go)。
- **命令与文件**：`execute_command` / `run_command`、分页读取结果、取消命令；分块上传下载，SHA-256 校验，默认拒绝覆盖；目录与文件属性查询。
- **桌面与窗口**：原生抓屏、截图推流、鼠标键盘输入、拖拽、UIA 控件树与窗口操作、模板与 OCR/OpenCV 视觉定位、帧差等待。
- **浏览器**：通过 CDP 打开或连接 Chrome/Edge/Chromium，读写页面语义树并执行操作。
- **人工协同**：`ask_user` / `get_user_reply` 在设备端弹窗提问。
- **活动面板**：独立只读悬浮终端 `yiuk-activity-panel.exe`，按操作类型分色显示。

## 接入

客户端设置页只需填写服务器地址（默认 `103.185.248.64:29564`，可直接粘贴网站 URL，未写端口默认 `29564`）；玩家密码已内置，设置页的“恢复默认”可还原默认配置。

操作者使用标准 MCP stdio，`yiuk-mcp.exe` 保持在软件安装目录，不要复制到其他位置：

```json
{
  "mcpServers": {
    "yiuk": { "command": "C:/path/to/yiuk-mcp.exe", "args": [] }
  }
}
```

也可在客户端“使用文档”页复制 MCP 安装提示词，并按提示先阅读同目录下的 [`AGENTS.md`](qt-client/resources/AGENTS.md) 与 [`AGENT_GUIDE.md`](qt-client/resources/AGENT_GUIDE.md)。

## 文档

- [项目文档](docs/README.md)：架构、约束、构建测试与打包
- [Agent 操作规则](qt-client/resources/AGENTS.md)
- [Agent 使用指南](qt-client/resources/AGENT_GUIDE.md)
- [待办](todo.md)

## 参与

设备端仅支持 Windows；操作者侧 MCP 为跨平台 Go 程序。欢迎 PR / Issue。

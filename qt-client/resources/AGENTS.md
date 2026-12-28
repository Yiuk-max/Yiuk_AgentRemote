# Yiuk AgentRemote Agent 操作规则

本规则适用于通过 `yiuk-mcp.exe`（MCP stdio）操作设备的 AI Agent。同目录 `AGENT_GUIDE.md` 提供完整接入与工具说明；若与本文件冲突，以本文件为准。

## 角色区分

- **服务器里的 Agent**：需要给目标设备提供文件时，负责先在服务器侧下载（必要时校验），再通过 MCP 中转分发到设备。
- **普通电脑上的 Agent**：当客户端网络差、下载慢或无法下载文件时，不反复尝试在客户端直连下载，改由服务器下载后中转分发。

## 规则

1. **未经明确允许，不操作鼠标键盘**
   - 属于鼠标键盘操作的工具包括：`click`、`move_mouse`、`drag`、`press_keys`、`type_text`、`click_target`，`run_steps` 中的 `click` / `type` / `scroll` 等输入动作，以及 `browser_act` 中的点击、写值、按键等写操作。
   - 只读观察（如 `screenshot`、`take_screenshot`、`inspect_window`、`list_windows`、`browser_snapshot`、`read_color`、`read_progress`、`list_dir`、`stat_path`）不需要额外许可。
   - “明确允许”指设备所有者或操作者在会话中的明确指示，或通过 `ask_user` 获得 `status == "answered"` 的回复；仅有已建立的会话不算允许操作键鼠。不确定是否属于键鼠操作或是否获得允许时，先询问。

2. **不进行高耗时操作**
   - 单次操作不超过 3 分钟：工具超时（`timeout_seconds` 等）不超过 180 秒，不发起长时间的下载、编译、安装或阻塞等待。
   - 单个任务不超过 10 分钟：接近上限仍未完成时主动停止并汇报进度，确需继续时重新征得同意。
   - 超时或返回 `result_unknown` 时先观察现状，不盲目重复提交。

3. **客户端网络差或无法下载文件时，由服务器中转下载再分发**
   - 普通电脑上的 Agent 遇到客户端网络差或无法下载文件时，走服务器中转，不在设备端反复直连重试。
   - 服务器里的 Agent 负责先下载文件，必要时校验（如 SHA-256），再通过 `upload_file` 等方式分发到目标设备，分发后确认完整性。
   - 不擅自修改客户端网络、代理或平台连接配置。

# AgentRemote

让会配置 Agent 的人，直接连上不会用电脑的人的 Windows 设备干活。

设备所有者在客户端点一下生成设备码和临时密码；把这两样交给你，你的 Agent 就能通过 MCP 接管：执行 PowerShell、读写文件、操作桌面。

| 设备端客户端 | 只读活动面板 |
| --- | --- |
| ![Yiuk Device Assist 客户端主页：设备码、临时连接密码、连接状态](screenshots/客户端主页.png) | ![只读活动面板：半透明悬浮终端，按操作类型着色](screenshots/客户端协助中信息输出面板.png) |
| 设备码是公开标识，**临时密码才是凭据** | 协助开始后自动浮现，按操作类型分色，随时可关、不抢焦点 |

## 怎么工作

```text
① 设备端（对方电脑）                ② 操作者侧（我的电脑 / 服务器）
   Yiuk Qt Client                      pi / Claude Desktop / Cursor ...
   生成设备码 + 临时密码                     │ MCP stdio
   主动出站连平台                            ▼
        │                              yiuk-mcp
        │                                  │
        └───────────► Go 平台 ◄────────────┘
                    （中继 + 授权）
```

```text
Agent: request_connection(device_id="123456789", purpose="装打印机驱动",
                          temporary_password="ABCD…")   ← 带密码直接连；不带密码则设备端弹窗审批
平台:  签发 session（绑设备 + 操作者 + 600s 有效期）

Agent: execute_command(session_id, "pnputil /add-driver ...")
平台:  校验归属与权限 → 转发给设备
设备:  执行 PowerShell → 分块回传 stdout / stderr（上限 2 MiB）
Agent: get_command_result(session_id, request_id)
```

也可以把平台和 Agent 一起部署到服务器，接微信机器人用手机发消息遥控。对方装好客户端发来设备码，服务器上的 Agent 自动申请连接、执行并把结果发回去。

## 能力

MCP 完整能力层共 43 个工具，默认只向模型暴露 `computer-use` 精简面 26 个高内聚工具；设置 `YIUK_TOOL_PROFILE=full` 可恢复完整工具面。完整清单与使用约束见 [MCP 工具](docs/mcp-tools.md)。

**授权与会话**

* 9 位十进制设备码仅作寻址；所有权靠设备端生成的 32 字符临时密码（160 bit）
* 带密码直接进；不带密码则设备端弹窗，由所有者批准。批准后平台把当前临时密码回传给操作者，断线重连无需重复弹窗
* 会话绑定设备、操作者与到期时间，关闭会话时同步终止正在运行的任务

**命令与文件**

* `execute_command` / `run_command`：单次 PowerShell 执行，支持工作目录、超时、取消、输出截断；`request_id` 全局幂等，断线不自动重放
* `upload_file` / `download_file`：分块传输，SHA-256 校验，默认拒绝覆盖
* `list_dir` / `stat_path`：列目录与看属性，链接只标注不跟随

**桌面与交互**

* `take_screenshot` / `click` / `move_mouse` / `press_keys` / `type_text`：全屏截图缩放、坐标换算、Unicode 输入或剪贴板投递；截图返回 `screenshot_id`，`click` 绑定时效性与变化检测。抓屏与鼠标操作优先走客户端原生通道，旧客户端自动回退脚本
* `screenshot`：模型专用统一截图入口，固定最长边 1280 px、可选 ROI、默认 UIA Set-of-Marks 编号，返回新的 `screenshot_id` 和精确坐标映射；不回退旧脚本。
* `wait_for_change` / `wait_until_stable`：按截图坐标区域做设备端帧差等待；前者等界面反应，后者等连续三帧稳定，超时是正常结果，不自动重试写操作。
* `find_image`：按模板名称查找固定界面或游戏元素，设备端内部做 ROI、多尺度和 NMS，模型只传名称与可选区域。
* `read_color` / `read_progress`：读取单像素 RGB/hex 或 ROI 的进度条填充比例，适合血条、状态灯和进度条。
* `drag`：按住左键沿确定性路径拖动，用于移动窗口、滑块、进度条与拖拽排序；只在确认抬起后才报成功
* `find_on_screen`：优先用本地 UIA 按文本找控件（读取 Name/ControlType/AutomationId/包围盒/IsEnabled/IsOffscreen，支持「搜索按钮」「Search button」这类口语后缀），OpenCV 灰度模板找图标，UIA 没命中时还能用 Windows OCR 兜底（`source=auto|uia|ocr`）；返回截图坐标与 `screenshot_id`，可直接交给 `click` / `drag`；`wait_until_found` 让它等到目标出现（超时是正常结果，带 `timed_out`）
* `save_template`：把最近一帧截图里的一块像素存成模板（`template_id`），之后 `find_on_screen` / `click_target` 直接引用，不用每次上传图片
* `click_target`：在设备端一笔事务里完成「定位 → 选择 → 点击」；优先本地 UIA（命中按钮时直接用 `InvokePattern` 激活，不移动鼠标），不支持再回退点包围盒中心；图像/模板走 OpenCV。默认 `pick=unique`，歧义或未命中时**一次鼠标按下都不发**，并带回候选与得分供 Agent 换参数。可等目标出现，等待期间每轮释放设备锁
* `inspect_window` / `act_on_element`：按 `handle` 和 `pid` 读取可见窗口的 UIA 控件树，返回扁平 `elements`、`parent/children/path`、嵌套 `tree` 和可分页的 `offset/next_offset`；支持按名称、角色、AutomationId 精确或包含匹配。按 `snapshot_id` 和 `#N` 调用按钮或设置可写控件值，可用 `since` 比较前后控件变化，失效引用不会回退到鼠标点击。
* P2 框架兼容：`list_windows` / `window_at` / `inspect_window` 返回 `framework`、`uia_coordinate_space`、`compatibility` 与 `pixel_fallback`；Qt UIA 逻辑坐标按窗口 DPI 换算为物理像素，Electron/CEF/Chromium 标记可用 CDP，未知或自绘窗口明确走像素兜底。
* `browser_open` / `browser_targets` / `browser_snapshot` / `browser_act`：在设备端受控打开或连接 Chrome/Edge/Chromium，使用 CDP读取页面 Accessibility 树、按语义筛选、按 `snapshot_id + #N` 点击/写值/发送按键或导航。浏览器状态与快照按会话隔离，写操作单次消费。
* `inspect_window(screenshot=true)` 返回单窗口 PNG，默认标注可操作的 `#N`。`scroll` 定向滚动，`window_action` 调整窗口位置/大小或切换最小化、最大化和还原状态。
* `run_steps`：一次提交同一窗口快照下的 1–8 个控件操作，支持前后条件及 `observe` 回读；首次失败即停，不回滚、不自动重试。
* `list_windows` / `window_at`：枚举顶层窗口，或按截图坐标查窗口，返回句柄、标题、类名、进程名与物理屏幕坐标矩形；只读且幂等，旧客户端返回 `UNSUPPORTED_CLIENT`
* `wait` / `wait_for`：本地等待与设备侧条件等待
* `ask_user` / `get_user_reply`：在已授权会话中弹窗询问设备用户，提供单选项并始终允许自由输入，明确区分回复、取消、超时和断线
* 设备可给 `device_id` 或 `device_name`（平台重启后 id 会变，名字更稳）

**只读活动面板**

* 独立子进程 `yiuk-activity-panel`，半透明悬浮终端，按读取 / 执行 / 下载 / 输出 / 错误分色显示

## 安全边界

* 所有操作必须关联有效会话，拒绝、过期或已关闭的会话一律拦截
* 命令以**当前登录用户权限**执行，不做提权
* 临时密码、命令正文和完整输出不落服务端日志；设备端凭证通过 Windows DPAPI 加密保存
* 服务端状态全内存维护，重启后连接、密码、会话与任务全部清空
* 全链路 TLS 1.2+，客户端支持按 SHA-256 指纹固定服务端证书

## 接入

客户端设置页只需填写服务器地址：默认 `103.185.248.64:29564`，也可以直接粘贴网站 URL（自动归一化为 host:port，没写端口默认 `29564`）；玩家密码已内置，不再需要填写，设置页的「恢复默认」可一键恢复默认地址与 TLS 开关。

客户端是单实例的：已经打开（包括最小化或收在托盘）时再次启动，不会启动第二份，而是恢复并唤起已有主窗口。

设备端只有 Windows（绿色目录，无安装器）。操作者侧是标准 MCP stdio，任一宿主都能接：

```json
{
  "mcpServers": {
    "yiuk": { "command": "C:/path/to/yiuk-mcp.exe", "args": [] }
  }
}
```

客户端「设置 → Agent 集成 → 复制 Agent 配置」会直接生成这段。

## 文档

* [文档索引](docs/README.md)
* [关键技术约束](docs/key-architecture.md)：不能破坏的不变式、硬上限、未修的已知问题
* [MCP 工具](docs/mcp-tools.md)：工具清单与使用约束
* [开发与构建](docs/development.md)

## 参与

欢迎 PR / Issue。缺的主要是 **macOS / Linux 客户端**：协议已跨平台，缺设备端实现。

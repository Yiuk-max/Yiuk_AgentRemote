# MCP 工具参考

46 个工具。本文是**工具语义与使用约束的唯一依据**（原 `mcp-tools-improvement-plan.md` 已更名为本文；视觉/鼠标的两份实施计划已归档到 [`archive/`](archive/)）。

## 工具面配置

- 默认 `YIUK_TOOL_PROFILE=computer-use`：向模型暴露 29 个高内聚工具，隐藏低层兼容、命令、文件和高级诊断工具。
- `YIUK_TOOL_PROFILE=minimal`：与 `computer-use` 相同。
- `YIUK_TOOL_PROFILE=full`：暴露完整 46 个工具，供诊断、兼容和高级调用使用。
- Core 的 `Call` 仍可调用完整目录；配置只控制 MCP 服务器广告出来的工具，不改变后端能力或授权。

## 桌面操作路由

- `find_on_screen` 在默认模型工具面里不公开定位来源参数。设备端按当前前台应用的 exe 规则选择方式：`自动` 先查 UIA 或已连接浏览器的网页 DOM，未命中时再用 OCR；`控件优先` 只查 UIA，不回退 OCR，已连接浏览器时可先查当前焦点标签页 DOM；`视觉识别` 直接用 OCR；`截图坐标` 不做文字定位并返回截图。未命中时默认响应只返回通用查找状态和截图，不返回 DOM 快照或定位来源。
- 设备所有者可在客户端「设置 → 软件交互规则」手动输入 exe 文件名（例如 `msedge.exe`），并选择 `自动`、`控件优先`、`OCR 视觉识别` 或 `截图坐标`。无需选择正在运行的应用，也不填写 exe 路径。规则只保存在设备本机，并对远程与本机 MCP 会话生效；未添加规则的软件使用自动模式。
- `find_on_screen` 的 `自动` / `控件优先` 在受控浏览器中只路由到有焦点的标签页；找不到焦点标签页时回到桌面定位，避免误选其他标签页。没有可用浏览器 CDP 会话时使用桌面 UIA；自动模式再按需回退 OCR。`click_target` 走桌面 UIA/OCR 路由。图像模板查找仍按显式模板请求处理。坐标操作继续使用截图返回的 `screenshot_id`。
- `browser_snapshot` / `browser_act` 走 CDP 结构化语义快照，元素引用使用 `coordinate_space:"browser"`，不与桌面截图坐标混用。

客户端缺陷与实现层问题记在仓库根 [`todo.md`](../todo.md)，本文只留工具能力缺口。

多数组合工具仍可走「`execute_command` + `get_command_result`」脚本路径（`wait` 纯本地）；
抓屏、鼠标与文本定位在设备上报能力时改走原生通道（`execute_native`），旧客户端自动回退脚本。

| 分类 | 工具 |
| --- | --- |
| 设备/会话 | `list_devices`、`get_device_status`、`request_connection`、`get_session_status`、`list_sessions`、`takeover_session`、`close_my_sessions`、`close_session` |
| 命令 | `run_command`、`execute_command`、`get_command_result`、`cancel_command` |
| 文件 | `download_file`、`upload_file`、`list_dir`、`stat_path` |
| 桌面 | `take_screenshot`、`screenshot`（模型专用预处理与编号）、`click`、`move_mouse`、`drag`、`press_keys`、`type_text` |
| 窗口 | `list_windows`（枚举顶层窗口）、`window_at`（截图坐标查窗口）、`inspect_window`（控件快照）、`act_on_element`（按编号操作）、`scroll`、`window_action`、`run_steps` |
| 浏览器 | `browser_open`（受控启动或连接 CDP）、`browser_targets`（列出目标）、`browser_snapshot`（Accessibility 语义快照）、`browser_act`（按编号点击/写值/按键或导航） |
| 视觉 | `find_on_screen`（自动定位并在未命中时附截图）、`find_image`（模板名称、多尺度）、`read_color`（单像素）、`read_progress`（进度条）、`click_target`（定位+点击一笔事务）、`save_template`（从最近一帧裁模板） |
| 等待 | `wait`、`wait_for`、`wait_for_change`、`wait_until_stable` |
| 交互 | `ask_user`、`get_user_reply` |

平台会话恢复身份存放在用户配置目录的 `operator-identity.json`。MCP 重载后，同一用户可用 `list_sessions` 查看本人未结束会话，`takeover_session` 在旧连接已断开时接管，或用 `close_my_sessions` 关闭本人所有未结束会话。平台进程重启仍会丢失内存中的会话记录；恢复窗口为 2 分钟。

## 按编号操作窗口控件

1. 在已批准会话内用 `list_windows` 取得目标的十进制字符串 `handle` 与整数 `pid`。调 `inspect_window(session_id, handle, pid)`，默认不截图、不前置窗口。连接 CDP 的 Chromium / Edge / Electron / CEF 会自动通过 CDP 读取网页控件；最小化时 inspect、`act_on_element` 和无坐标 `scroll` 都在页面协议中完成，不恢复窗口或抢占前台。未连接 CDP 时走 UIA；最小化 UIA invoke 与 Win32 滚轮会明确返回 `BACKGROUND_ACTION_UNAVAILABLE`，不会把已投递但未生效报成成功。最小化窗口不能请求窗口 PNG（`WINDOW_MINIMIZED`）。本节工具仅走原生通道，旧端返回 `UNSUPPORTED_CLIENT`。
2. `elements` 是兼容旧调用的扁平列表，含 `element`（如 `#2`）、`role`、`name`、`automation_id`、`enabled`、`focused`、可用时的 `value` / `selected` / `checked`、`actions`、`rect`、`parent`、`children`、`path`。UIA 矩形是屏幕坐标；CDP 的 `coordinate_space:"browser"` 矩形是 CSS 页面坐标，不能交给桌面点击工具。密码框永不读值；默认跳过 UIA 离屏项，`include_offscreen=true` 时请求 UIA provider 提供离屏项。Chromium DOM 补充节点包含可见网页弹窗按钮、输入控件和值，即使 AX 树未暴露它们。`tree` 是以 `#0` 为根的嵌套引用树；`hierarchy_complete:false` 表示父节点或当前页被截断。`query` 可按名称或角色做归一化包含匹配；`name` / `role` 是 AND 组合的选择器，`match=exact` 可改为精确匹配。`limit` 默认及最大 100；`offset` 从 0 开始，`total_count` / `next_offset` / `has_more` 支持遍历完整控件集。单页仍受字节上限约束，`truncated:true` 表示当前页不完整。
3. 每个窗口快照和 `list_windows` / `window_at` 都带 `framework`（qt/electron/cef/chromium/unknown）、`uia_coordinate_space`（logical/physical/unknown）、`compatibility`（uia/uia-or-cdp/pixel）和 `pixel_fallback`。Qt UIA 的逻辑坐标按窗口 DPI 转成物理像素；Chromium 有连接的本机 CDP 时，网页 inspect/action/scroll 自动走 CDP；unknown 或自绘窗口按像素/OCR/OpenCV 兜底，不把像素命中伪装成控件语义。
4. 只使用行内列出的动作。例如 `act_on_element(session_id, snapshot_id, element="#2", action="invoke")`，或 `action="set_value", value="新标题"`（必填，允许空串清空，最多 4000 字符）。按运行时 ID、控件属性和窗口归属复查，不模拟按键或鼠标。`delivered:true` 表示 UIA 调用成功；仅设置值且读回一致时 `verified:true`，按钮仍要另查结果。遇到 `RESULT_UNKNOWN` 先观察，不能自动重试。
5. 每个会话当前窗口只保留最新控件快照，有效期 60 秒；与 `screenshot_id` 无关。每个元素的写操作最多投递一次，同快照可对不同元素分次调用；`scroll` 不消费写入资格，可重复使用同一快照。`run_steps` 一次最多操作 8 个不同元素。UIA runtime ID 变化时只在同名/角色/AutomationId 目标唯一的情况下重定位；歧义或结果未知时停止。重新读取时可传 `since=上一次的 snapshot_id`，窗口、查询及 limit 必须相同。仍返回当前列表及新 ID；`diff.added/changed` 用新编号，`removed` 用旧编号，`partial` 表示至少一侧不完整（本次截断时不推断删除）。`STALE_ELEMENT` 时重新读取；涉及验证码或人工验证时请设备所有者处理。

## 模型截图预处理

- `screenshot(session_id, region?, marks=true)` 是模型专用的统一截图入口。内部固定最长边 1280 px；`region` 是最近一张截图坐标里的 `[left,top,right,bottom]`，右下开区间。模型无需给 `max_width`、`scale` 或阈值。
- 返回新的 `screenshot_id`、输出宽高、物理屏幕矩形、`scale`、`coordinate_space:"screenshot"` 和精确坐标换算说明。模型看到的坐标可直接交给 `click` / `drag`，设备端会换回物理像素。
- `marks=true`（默认）在截图上绘制 UIA 可操作控件编号；模型回答“点几号”，无需猜坐标。UIA 不可用时仍返回图片，`uia_available=false`、`marked_count=0`、`mark_source="none"`，不伪装成控件语义。
- `marks=false` 返回无编号图。该工具只走原生通道，旧客户端返回 `UNSUPPORTED_CLIENT`，不回退 PowerShell；`take_screenshot` 的旧契约和脚本回退保持不变。

## 通用帧差等待

- `wait_for_change(session_id, region, timeout_seconds?)`：先抓一张 ROI 基线，再每轮重抓同一物理区域，内部转灰度并比较帧差。返回 `changed=true` / `timed_out=true`、`elapsed_ms`、`frames`、`diff_ratio`、`changed_ratio` 和最新 `screenshot_id`。超时是正常结果，不是错误。
- `wait_until_stable(session_id, region, timeout_seconds?)`：连续三帧差异低于内部稳定阈值时返回 `stable=true`；超时返回 `stable=false` + `timed_out=true`。返回 `stable_frames`、`frames`、差异指标和最新 `screenshot_id`。
- `region` 使用最近一张截图坐标，右下开区间；设备端自动映射到物理屏幕。两项工具只走原生通道，不暴露 OpenCV 阈值或算法细节，不自动重试写操作；不确定的操作仍先观察现状。

## 数值型视觉读取

- `read_color(session_id, x, y, screenshot_id?)`：读取最近截图坐标中的一个像素，返回 `r/g/b/a`、`hex`、`screenshot_id` 和 `coordinate_space:"screenshot"`。坐标基准可用 `screenshot_id` 固定；旧基准返回 `STALE_SCREENSHOT`。
- `read_progress(session_id, region, orientation=auto|horizontal|vertical)`：读取 ROI 的进度条填充，内部按背景色差计算前景覆盖，返回 `progress`（0–100）、`confidence`（0–1）、检测到的方向、`filled_pixels` / `total_pixels` 和最新 `screenshot_id`。没有明显填充或置信度不足时返回低置信度，不把猜测当成精确数值。

## 浏览器 CDP 自动化

1. `browser_open(session_id, endpoint?, reuse_user_profile?)`：给 `endpoint` 时连接已有的本机回环 CDP 端点；省略时默认启动临时 profile。`reuse_user_profile=true` 会先检查默认 profile 的 `DevToolsActivePort` 并尝试连接。要接入已运行的 Edge，在 `edge://inspect` 打开 Remote debugging 并允许当前浏览器后调用；工具读取同一 profile 下的端口文件。若默认 profile 没有活动 CDP，工具会尝试启动它；浏览器版本或策略拒绝时返回 `BROWSER_PROFILE_IN_USE`，不会接管现有页面。Chrome 136+ 不允许默认 profile 使用 CDP，需通过专用调试 profile 启动后传 `endpoint`（[Chrome 开发者说明](https://developer.chrome.com/blog/remote-debugging-port)）。Edge 的当前浏览器开关见 [Microsoft Edge 说明](https://learn.microsoft.com/en-us/microsoft-edge/web-ai/devtools-mcp-server)。返回 `profile_mode` 说明连接或启动方式。
2. `browser_targets(session_id, type=page|all)`：列出当前会话绑定的 CDP targets；每项含 `target_id`、title、url、type 与 `web_socket_url`。
3. `browser_snapshot(session_id, target_id?, query?, name?, role?, match?, limit?, offset?)`：合并目标的 Accessibility 树与可见 DOM 交互节点。补充 DOM 可找回 Chromium 未放进 AX 树的网页自定义弹窗按钮、radio 和填空输入框；结果带实时值、焦点/勾选状态和可用时的 CSS 像素 `rect`。`query` 横跨 name、role、description、value；`name` / `role` 为 AND 组合；`match=exact` 改为精确匹配。返回 `snapshot_id`、扁平 `elements`、`parent/children/path`、嵌套 `tree`、分页字段和 `hierarchy_complete`。`backend_node_id` 与内部 CSS 定位只用于当前快照，不是跨会话或跨页面的持久引用。
4. `browser_act(session_id, snapshot_id, element, action)`：`click` 调用 DOM 元素；`set_value` 写值并派发 input/change；`press` 先聚焦再发送 keyDown/keyUp。导航用 `action="navigate", url, target_id?`，不需要快照。同一快照可操作不同元素，每个元素最多投递一次；DOM 节点失效时按 role/name/description 重新定位，只有唯一命中才继续。操作失败或结果未知时先重新 snapshot，不自动重试。Accessibility 元素包含可用的 `focused` / `selected` / `checked` 状态；textbox、radio、checkbox、combobox 和 button 尽可能附带 CSS 像素 `rect`。
5. 仅允许本机回环 CDP；浏览器状态和快照按会话隔离。浏览器进程不由平台管理，关闭会话只清除设备端状态，不强制杀浏览器。CDP 页面可用性、跨域 iframe 与受保护页面仍需真机验证；没有语义节点时应返回明确错误，不回退到桌面坐标。

### 窗口图、滚动与窗口管理

- `inspect_window(screenshot=true)` 通过独立的 `window.capture` 能力返回同一窗口的 PNG 和控件列表。`max_width` 320–4096，默认 1568，不放大。`annotate` 默认 true，仅作用于窗口图，设 false 返回无标注副本；这两个参数均要求 `screenshot=true`。蓝框为可调用控件，绿框为可写控件，`marked_count` 是实际标出的数量，小控件和重叠标签可能省略。UIA 不可用时可返回无标注图，`uia_available=false`。控件元数据过滤不等于图片脱敏。
- 使用 Win32 PrintWindow，不会在失败时改截桌面。部分 GPU、自绘或受保护窗口不支持；全黑帧拒绝返回。图与控件按顺序采集，动态画面可能不同步。`window_rect` 为原始外框，控件 `rect` 仍是 UIA 屏幕坐标；PNG 的像素为 `image_coordinate_space:"window"`。不分配桌面 `screenshot_id`，不影响 `click` / `drag` / `save_template` 的旧基准，不能把窗口像素直接交给这些工具。窗口 PNG 走现有文件下载和 `screen.release`，每会话独立保留最多 5 份临时文件。
- `scroll(session_id, snapshot_id, direction, ticks?, x?, y?)`：方向为 up/down/left/right，1–20 档，默认 3。省略坐标时使用窗口滚动路径；有 CDP 快照时直接滚动页面或当前可滚动容器，即使浏览器最小化也不激活窗口。指定坐标时必须成对，来自该窗口 PNG，不能在标题栏或边框上；CDP 不支持带坐标滚动，最小化时会明确拒绝，不会假报成功。无滚动位移时返回 `BROWSER_SCROLL_NO_MOVEMENT`。scroll 本身不消费快照，可重复使用同一 snapshot_id。
- `window_action(session_id, handle, pid, action)`：minimize / maximize / restore 或 frame。frame 必须在还原状态传齐 `x,y,width,height`（物理屏幕像素，允许负原点），不改变 Z 序。minimize 和 restore 使用不激活窗口的 Win32 路径；maximize 可能改变焦点。`verified` 表示已观察到期望状态，应用限制尺寸或动画过慢时可为 false；操作后重新获取快照。无强制关闭或杀进程动作。

### 同窗口多步操作

先用 `inspect_window` 取编号，以下展示 `run_steps` 入参（示例 ID 和编号须替换）：

```json
{
  "session_id": "s1", "snapshot_id": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "steps": [
    {"action":"set_value", "element":"#3", "value":"新项目", "wait_for":"项目名称"},
    {"action":"invoke", "element":"#1", "expect":"保存成功"}
  ],
  "observe": true
}
```

仅支持 1–8 个同一快照中已有的不同编号，先校验整组参数和动作支持，再逐步复查控件身份。每个 `wait_for` / `expect` 以约 1.5 秒为轮询预算，匹配同窗口可见 UIA 名称（归一化后完整匹配），不含 OCR，也不等同于变化证明。序列共用设备门，内部预算 20 秒，原生任务上限 25 秒；COM 调用可能延迟返回。条件失败、写入无法确认或目标过期即停止，已发生的操作**不会回滚**。执行中失败的业务信封带 `completed`、`failed_step`（从 1 开始）、`phase` 和 `results`；后置条件失败时，`results` 包含已投递的当前步，`completed` 不含。超时或断线可能拿不到进度，先重新观察，禁止整批重试。`observe=true` 在成功后返回 `observation`（含新快照和差异），读回失败单独报 `observation_error`，不重放步骤。步骤不会打印或返回所填的值。

## 使用约束

- **`drag` 只走原生通道**。`from` / `to` 都是截图坐标，客户端在一笔事务里
  按下 → 沿确定性路径移动 → 抬起；只有确认释放才返回 `released:true`，否则
  `DRAG_NOT_RELEASED`。旧的脚本路径做不了"按住连续移动"，所以旧客户端返回
  `UNSUPPORTED_CLIENT`，不回退。`drag` 同样支持可选 `expect_window_title` /
  `expect_foreground_change`：断言在客户端按下左键之前校验，不匹配返回
  `FOREGROUND_MISMATCH` 且**一个 down 事件都不发**；省略两者则旧 payload 与
  返回契约完全不变。
- **提权窗口收不到合成输入**。任务管理器这类自动提权的窗口（实测 `elevated=1`）
  被 Windows 的 UIPI 挡住：`click` / `drag` 都会"成功返回但什么也没发生"。
  要么让客户端以同等完整性级别运行，要么改用键盘/命令行。
- **输入只发给前台窗口，且可以要求校验**。`click` / `move_mouse` 按坐标投递不受影响；`press_keys` / `type_text` 落到当时的前台窗口。四个工具都回报 `foreground_title`，输入前先用 `wait_for(window_title=…)` 或 `click` 激活目标。`press_keys` / `type_text` / `click` / `click_target` / `drag` 还支持可选 `expect_window_title`（子串匹配、大小写不敏感）：不匹配时**一个输入事件都不发**（`click` 连鼠标都不动，`drag` 连 down 都不发），返回 `FOREGROUND_MISMATCH`，`data` 带 `foreground_title` / `expect_window_title` / `sent:false`；不传 = 不校验（旧行为完全不变）。校验点不在 MCP：脚本里是"读标题 → 判断 → 才发按键"，客户端里在 SendInput 之前（`click_target` 因此在"已定位、尚未发 down"那一刻）。
- **`expect_foreground_change` 只对 `click` / `click_target` / `drag` 有意义**。操作后前台没变仍然是 `ok:true`，但 `data.foreground_changed:false`、`verified:false`，并附 `foreground_title`（操作前）与 `foreground_after`（操作后）；变了才 `verified:true`。它和 `detect_change` 是两件事：`changed` / `changed_ratio` 仍然只表示像素变化。
- **旧客户端不会静默通过断言**。设了 `expect_window_title` / `expect_foreground_change` 但设备没有回报"校验过"时返回 `FOREGROUND_UNVERIFIED`（并说明这次输入**可能已经发出**），不会把"没校验"回报成"已校验"；升级设备端客户端后才真正生效。
- **每个工具单次 ≤30 秒**。等待参数（`wait_seconds` / `timeout_seconds` / `wait_for_approval_seconds`）上限统一 25 秒；更久的等待由 Agent 多次调用。
- **坐标基于最近一次截图**。`take_screenshot` 返回 12 位 `screenshot_id`；`click` / `move_mouse` 带上它可避免用过期基准，不匹配返回 `STALE_SCREENSHOT`。坐标/视觉类工具的结果统一带 `scale`（输出宽/物理宽，4 位小数）、`coordinate_space:"screenshot"`、`coordinate_note`；`find_on_screen` / `click_target` 抓帧时若会话已有快照会沿用其输出宽度，返回的 bbox/center 与用户看到的那张图同比例。
- **会话错误码区分**。`SESSION_EXPIRED`：进行中的会话已过期，重新 `request_connection`；`SESSION_ORPHANED`：旧连接没有持久恢复身份或恢复宽限已结束；先试 `list_sessions` / `takeover_session`，否则关闭孤儿会话或重新申请；`PERMISSION_DENIED`：会话仍被另一个在线操作者持有。
- **设备可以用名字指定**。`device_id` 或 `device_name` 二选一；name 先精确（大小写不敏感）再包含匹配，命中多个返回 `DEVICE_AMBIGUOUS` 和候选。平台是内存态，重启后 id 会变，所以名字更稳。
- **抓屏、鼠标与键盘/文本输入优先原生通道**。`take_screenshot` / `click` / `move_mouse` / `press_keys` / `type_text` 在设备上报对应能力（`screen.capture` / `input.click` / `input.move` / `input.keys` / `input.type`）时由客户端执行，不再启动 PowerShell；不可用时回退脚本（`input.keys` / `input.type` 缺失时 `press_keys` / `type_text` 仍走脚本）。结果里的 `capture_source` / `input_source` 说明这次走了哪条路径。`type_text` 可指定 `expected_focus_name` / `expected_automation_id`；Chromium 聚焦网页输入控件时优先通过 CDP 校验目标并回读值。UIA 的 Document/URL 不作为文本框值，因此不会因焦点回读为 Document 而把已输入文本误报成未接受。可读值未包含文本时返回 `TEXT_INPUT_NOT_ACCEPTED`，错误 data 中 `sent:true` 表示事件已经发出，不要盲目重试；无法回读时返回 `verified:false` 和焦点元素信息。`paste` 走剪贴板 Ctrl+V 并在结束后恢复原文本（原剪贴板不是文本时保持粘贴内容）。
- **`take_screenshot` 优先原生通道**。设备上报 `screen.capture` 能力时由客户端抓屏并落盘，
  MCP 用既有的 `download_file` 取图；不可用（旧客户端 / 本地 bridge）才回退 PowerShell 脚本。
  结果里的 `capture_source`（`native` / `script`）说明这次走了哪条路径，返回字段与
  `screenshot_id` 语义不变。图片取走后客户端会用 `screen.release` 删掉临时文件。
  可选 `region`（`[left,top,right,bottom]`，最近截图坐标，右下开区间）+ `scale`（0.1–4.0，默认 1.0，
  相对裁剪区物理像素的倍率）：先裁物理矩形再缩放，返回的 `screen_left` / `screen_top` /
  `screen_width` / `screen_height` 是裁剪区的物理矩形、`width` / `height` 是输出图尺寸，
  这样用新 `screenshot_id` 做 `click` / `window_at` 换算仍然正确。没有快照时 `region` 返回
  `SCREENSHOT_REQUIRED`；越界或空区返回 `INVALID_ARGUMENT`；`region` 与 `max_width` 同时给返回
  `INVALID_ARGUMENT`；region 裁剪只走原生通道，旧客户端返回 `UNSUPPORTED_CLIENT`。
- **`find_on_screen` 只走原生通道**。UIA 查询是设备本地能力，脚本做不到，所以旧客户端返回
  `UNSUPPORTED_CLIENT`（带升级提示），不会回退脚本假装"找不到"。返回的 `matches[].center` 就是
  截图坐标，直接把 `screenshot_id` 一起交给 `click` / `drag`。`region` 用 `[left,top,right,bottom]`
  截图坐标缩小范围；`match=exact` 走精确匹配；文字匹配已归一化全半角、大小写与空白
  （OCR 的"收 藏"也能命中）。指定文字定位区域时，UIA 将截图坐标映射到物理屏幕，OCR 只识别同一帧的指定区域，
  再把词框偏移加回截图坐标。裁剪、放大后指定 `region` 的定位沿用该图范围并重新抓取当前像素，
  不将裁剪图宽度误作桌面宽度；文字区域越界返回 `INVALID_ARGUMENT`，不会退回全屏搜索。
- **UIA 优先，本地输入不加新工具**。文本定位先查前台窗口的控制视图，读取 Name、ControlType、
  AutomationId、BoundingRectangle（物理屏幕坐标）、IsEnabled、IsOffscreen，密码框直接跳过；
  `matches[]` 额外带 `automation_id` / `enabled`（OCR/OpenCV 不伪造这两个字段）。
  「搜索按钮」「Search button」「the Search button」这类口语查询会拆成可访问名 `搜索`/`Search`
  加控件类型 Button 再匹配（显式 `control_type` 优先；单独一个「按钮」不拆）；OCR 兜底也使用
  拆分后的名字。`click_target` 命中 UIA 元素且是左键单击时，优先用 `InvokePattern.Invoke()`
  直接激活（不移动鼠标、不发 SendInput），不支持该模式时可回退到点击包围盒中心；已进入 Invoke 复查后，目标变化或投递结果不明不补点；
  结果里的 `action`（`invoke` / `click`）与 `invoked` 说明实际走了哪条路径。`expect_window_title`
  断言在 Invoke 之前校验。
- **文字定位可以用 OCR 兜底**。`find_on_screen` / `click_target` 的 `source`：`auto`（默认，UIA 优先，
  没命中再对同一帧做 Windows OCR；仍然找不到时由 Agent 用 `take_screenshot` 自己兜底）/ `uia` /
  `ocr`。图像/模板分支固定走 OpenCV。OCR 命中的 `matches[].source` 是 `ocr`，词框已
  去掉中文的字间空格；缺语言包时 `source=ocr` 返回 `OCR_UNAVAILABLE`（带安装 hint），`auto` 只把原因
  放进 `ocr_note`，不改变结果。OCR 读不到控件类型，`control_type` 只作用于 UIA。
- **`source` 与 `requested_source` 都回报，但只在两种工具的成功信封里都成立**。
  `requested_source` 是调用方要的那个（`auto` / `uia` / `ocr` / `opencv`）；`source` 是
  **实际跑过的那一个**：`source=ocr` 即使没命中也不谎报 `uia`，`auto` 下只要真的进了 OCR 兜底
  就报 `ocr`；图像/模板分支固定 `source=requested_source=opencv`。排查"参数没生效"时先比这两个字段。
  例外（已知，见 `todo.md`）：`find_on_screen` 的 `OCR_UNAVAILABLE` 早退路径此前不带 data，
  只有 `code`；`click_target` 的早退（`source=ocr` 但缺语言包、`source=uia` 定位失败）同样没有 data。
- **`NOT_FOUND` 带现场**（`find_on_screen` 与 `click_target` 一致，错误信封现在都带 `data`）。
  文案定位失败时，错误 `data` 里会给
  `nearby_names`（该区域里真实存在的可访问名，≤5，按到 region 中心的距离排序）与
  `nearby_text`（同一帧 OCR 实际读到的文字，≤5），`hint` 会直接引用它们。
  典型场景：可见占位符 ≠ 可访问名（Edge 地址栏可见的是「搜索或输入 Web 地址」，
  可访问名却是「地址和搜索栏」），把手上的名字换进 `text` 重试即可。
- **图像模板匹配用 OpenCV**。`text` / `image_path` / `image_b64` 三选一：`image_path` 是**设备端**
  路径（先用 `upload_file` 传模板），`image_b64` 是 PNG/JPEG（解码后 ≤64 KiB、尺寸 ≤2048x2048）。
  实现是灰度 `TM_CCOEFF_NORMED` + IoU 0.3 去重，`threshold` 默认 0.88；`matches[].source` 为
  `opencv`。客户端未编译 OpenCV 时返回 `UNSUPPORTED_OPERATION`，不伪装成"找不到"。
- **`click_target` 只在客户端内完成，且默认不乱点**。`text` / `image_path` / `image_b64`
  三选一（与 `find_on_screen` 同语义），定位用的那一帧就是点击的坐标基准，每轮持设备门，
  中间不会插进别的会话抓屏或抢鼠标。`pick`：`unique`（默认）/ `best` / `first` / `index:N`。
  歧义判据是"第一名与**另一个视觉目标**的最强对手得分差 < 0.03"（同框的 UIA 父子节点、
  NMS 残留不算竞争）：命中多个则返回 `AMBIGUOUS_TARGET`，没命中返回 `NOT_FOUND`，
  **两种情况都不发 down 事件**，错误 `data` 里带 `matches` / `top_score` / `threshold`。
  错误 `data` 里还有 `source` / `requested_source` / `foreground_title`（成功与 `NOT_FOUND` /
  `AMBIGUOUS_TARGET` 两处都带；`foreground_title` 取的是**定位当下**的前台窗口）。
  它没有脚本回退：旧客户端返回 `UNSUPPORTED_CLIENT`，需要升级客户端。
- **`find_on_screen` 与 `click_target` 都支持等目标出现**。`wait_until_found: true` 加
  `timeout_seconds`：`find_on_screen` 1–25 秒（默认 10），轮询在 MCP 侧，每 500ms 一个独立原生调用
  （每轮自己取/放设备门）；超时是 `ok:true` + `timed_out:true` + 空 matches（“没出现”是正常结果，不是错误），
  结果带 `attempts` / `waited_ms`。`click_target` 1–20 秒（默认 10）：等待在客户端的一笔事务里，
  每轮取门→抓帧→定位→选择、**轮间放门**，找到的那一轮在同一把门内直接点完；
  超时是 `NOT_FOUND` + `data.timed_out:true`，一次 down 事件都不发。
- **`save_template` 与 `template_id`**。把最近一帧里的一块像素存成模板（原子写、12 位 hex id），
  之后 `find_on_screen` / `click_target` 直接给 `template_id`，省掉每次上传 PNG。模板只能从**最近一张**
  截图保留的像素裁剪：旧 `screenshot_id` 或已换帧时返回 `STALE_SCREENSHOT`，不会悄悄重抓一张冒充旧图。
  配额 100 个 / 32 MiB / 单个 4 MiB / 2048×2048，超了是 `TEMPLATE_QUOTA_EXCEEDED`；清理 = 删设备上的
  `data\templates` 目录。可选 `auto_tighten`（默认 false）：为 true 时把裁剪区收缩到非背景包围盒
  （alpha 有变化时用 alpha 包围盒，否则以裁剪区边缘最常见颜色为背景，去掉非背景像素占比 <1% 的行/列，
  至少保留 1×1），返回实际 `region` 并带 `original_region` / `tightened`；配额与尺寸上限按收缩后的图判断。
- **`find_image` 与模板名称库**。`save_template(name="save-button")` 会把名称映射到模板 id；`find_image(template_name="save-button", region?)` 只接受名称和可选 ROI，不暴露 threshold/source/match。设备端固定使用 0.88 阈值、ROI 缓存、0.75/1.0/1.25/1.5 多尺度和 IoU NMS，返回零个或一个匹配；命中时返回 bbox、center、score 与实际 scale，未命中时返回空 matches。名称大小写不敏感且不可重复；模板 id 仍为高级工具的内部引用。
- **模板掩膜与边缘匹配**。PNG 模板的 alpha 通道会作为匹配掩膜，透明背景不参与评分；`find_image` 内部先尝试边缘匹配，没命中再回退灰度匹配。两种模式都由设备端自动选择，模型不暴露 mask/edge 参数。
- **图像查找会用 ROI 缓存**。`limit=1` 时，重复查同一个模板会先在上次命中位置附近（±64 px）找，
  没命中就回全屏并刷新缓存。缓存键含模板像素摘要、阈值、region 与桌面布局版本，TTL 10 秒；缓存状态与搜索面积只保留在设备内部。`click_target` **不用**缓存——
  歧义判断必须基于全域。
- **错误自带现场**。失败回复带 `hint`（下一步建议）和 `data.devices`（最多 20 台在线设备）。
- **`list_windows` / `window_at` 只走原生通道**。窗口枚举与坐标查窗口是设备本地能力（物理屏幕坐标、进程名、前台/最小化状态），脚本做不到，旧客户端返回 `UNSUPPORTED_CLIENT`。两者只读、幂等，不会移动或激活窗口。`list_windows` 默认排除不可见、零面积及 Win32 tool 窗口（`include_hidden` / `include_auxiliary` 可分别放开），支持 `process_name` / `title` 不区分大小写的子串筛选，过滤先于 limit；`limit` 1–500（默认 200），结果带 `count` / `truncated` / `coordinate_space:"screen"`。`window_at` 的 `x`/`y` 与 `click` 同一坐标基准（最近一张 `take_screenshot` 的像素，可选 `screenshot_id` 固定基准），设备换算成物理坐标后用 `WindowFromPoint` 返回该点下的顶层窗口，附 `screen_x` / `screen_y`；没有截图返回 `SCREENSHOT_REQUIRED`，坐标越界返回 `INVALID_ARGUMENT`。每个窗口的 `rect` 是物理屏幕坐标 `[left,top,right,bottom]`，`handle` 是十进制字符串，`pid` / `process_name` 用于进程归属（打不开进程时 `process_name` 为空串）；另带 `framework`、`uia_coordinate_space`、`compatibility` 与 `pixel_fallback`。
- **schema 是唯一校验来源**。`validateInput` 直接把 `InputSchema` 交给 JSON Schema 校验器，不再手写一遍约束。
- **分发走注册表**。agenttools 分本地工具（`localTools`）、组合工具（`composedTools`）、后端工具（`BackendTools()`）三层；`TestEveryToolHasExactlyOneHandler` 与 `TestEveryBackendToolHasAHandler` 拦“加了工具忘实现”。

## 待办

| 优先级 | 内容 | 状态 |
| --- | --- | --- |
| P1 | UIA `find_element` / `invoke_element` / `set_element_value` | 已做前两项且不改 AI 工具面：`find_on_screen` 读 Name/ControlType/AutomationId/BoundingRectangle/IsEnabled/IsOffscreen 并支持「搜索按钮」口语后缀；`click_target` 对支持 InvokePattern 的 UIA 元素优先 `Invoke()`，不支持再点中心。`act_on_element(action="set_value")` 使用 ValuePattern，`type_text` 仍走输入通道。spike：[`spike/uia/`](../spike/uia/README.md) |
| P1 | 按键落地验收：`press_keys` / `type_text` 本机测试时前台被子系统通知窗口抢走，需在安静的桌面重跑 | 未验证 |
| P2 | `take_screenshot` 的 `window` / `region`（含裁剪放大，便于定位小目标） | 区域截图已支持；窗口改用 `inspect_window(screenshot=true)`，与桌面坐标基准隔离 |
| P2 | 图像模板匹配加掩膜 + 多尺度，消除背景与 DPI 对 NCC 分数的稀释 | 多尺度、alpha 掩膜和边缘回退已做 |
| P2 | `list_windows` / `window_at`：应用与控件类目标优先用窗口枚举，而非像素 | 已实现（`window.list` / `window.at`，待真机复验） |
| P2 | `drag` 只接受原生通道，脚本路径返回 `UNSUPPORTED_CLIENT`（P4 遗留验收） | 待真机复验 |
| P3 | 多显示器与混合 DPI：独立 `monitor_id` 参数与互斥规则，不悄悄改变 `region` 语义 | 待做 |
| P3 | 固定素材入库：约 30 类控件 × 3 DPI × 2 主题 + ≥15 负样本（自建界面，不含真实桌面隐私） | 待做 |
| P3 | `session_renew` | 待做（审批通过会回传临时密码，可免审批重连） |

`list_dir` / `stat_path` 的符号链接只标注不跟随；`device_name` 多命中目前只有单元测试，没有两台真实设备可测。

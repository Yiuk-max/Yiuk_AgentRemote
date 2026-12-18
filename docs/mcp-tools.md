# MCP 工具参考

28 个工具。本文是**工具语义与使用约束的唯一依据**（原 `mcp-tools-improvement-plan.md` 已更名为本文；视觉/鼠标的两份实施计划已归档到 [`archive/`](archive/)）。

客户端缺陷与实现层问题记在仓库根 [`todo.md`](../todo.md)，本文只留工具能力缺口。

多数组合工具仍可走「`execute_command` + `get_command_result`」脚本路径（`wait` 纯本地）；
抓屏、鼠标与文本定位在设备上报能力时改走原生通道（`execute_native`），旧客户端自动回退脚本。

| 分类 | 工具 |
| --- | --- |
| 设备/会话 | `list_devices`、`get_device_status`、`request_connection`、`get_session_status`、`close_session` |
| 命令 | `run_command`、`execute_command`、`get_command_result`、`cancel_command` |
| 文件 | `download_file`、`upload_file`、`list_dir`、`stat_path` |
| 桌面 | `take_screenshot`、`click`、`move_mouse`、`drag`、`press_keys`、`type_text` |
| 窗口 | `list_windows`（枚举顶层窗口）、`window_at`（截图坐标查窗口） |
| 视觉 | `find_on_screen`（UIA 文本 / OCR / OpenCV 模板或 `template_id`）、`click_target`（定位+点击一笔事务）、`save_template`（从最近一帧裁模板） |
| 等待 | `wait`、`wait_for` |
| 交互 | `ask_user`、`get_user_reply` |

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
- **会话错误码区分**。`SESSION_EXPIRED`：进行中的会话已过期，重新 `request_connection`；`SESSION_ORPHANED`：平台抖动重连后，旧 connection 拥有的会话已不可用，重新申请（不自动恢复所有权、不重放操作）；`PERMISSION_DENIED`：会话仍被另一个在线操作者持有。
- **设备可以用名字指定**。`device_id` 或 `device_name` 二选一；name 先精确（大小写不敏感）再包含匹配，命中多个返回 `DEVICE_AMBIGUOUS` 和候选。平台是内存态，重启后 id 会变，所以名字更稳。
- **抓屏、鼠标与键盘/文本输入优先原生通道**。`take_screenshot` / `click` / `move_mouse` / `press_keys` / `type_text` 在设备上报对应能力（`screen.capture` / `input.click` / `input.move` / `input.keys` / `input.type`）时由客户端执行，不再启动 PowerShell；不可用时回退脚本（`input.keys` / `input.type` 缺失时 `press_keys` / `type_text` 仍走脚本）。结果里的 `capture_source` / `input_source` 说明这次走了哪条路径。`type_text` 的 `paste` 走剪贴板 Ctrl+V 并在结束后恢复原文本（原剪贴板不是文本时保持粘贴内容）。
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
  （OCR 的"收 藏"也能命中）。
- **UIA 优先，本地输入不加新工具**。文本定位先查前台窗口的控制视图，读取 Name、ControlType、
  AutomationId、BoundingRectangle（物理屏幕坐标）、IsEnabled、IsOffscreen，密码框直接跳过；
  `matches[]` 额外带 `automation_id` / `enabled`（OCR/OpenCV 不伪造这两个字段）。
  「搜索按钮」「Search button」「the Search button」这类口语查询会拆成可访问名 `搜索`/`Search`
  加控件类型 Button 再匹配（显式 `control_type` 优先；单独一个「按钮」不拆）；OCR 兜底也使用
  拆分后的名字。`click_target` 命中 UIA 元素且是左键单击时，优先用 `InvokePattern.Invoke()`
  直接激活（不移动鼠标、不发 SendInput），元素被禁用/不支持/已变化时回退到点击包围盒中心；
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
- **图像查找会用 ROI 缓存**。`limit=1` 时，重复查同一个模板会先在上次命中位置附近（±64 px）找，
  命中就带 `roi_cached:true` 与 `searched_area` 返回；没命中就回全屏并刷新缓存。
  缓存键含模板像素摘要、阈值、region 与桌面布局版本，TTL 10 秒。`click_target` **不用**缓存——
  歧义判断必须基于全域。
- **错误自带现场**。失败回复带 `hint`（下一步建议）和 `data.devices`（最多 20 台在线设备）。
- **`list_windows` / `window_at` 只走原生通道**。窗口枚举与坐标查窗口是设备本地能力（物理屏幕坐标、进程名、前台/最小化状态），脚本做不到，旧客户端返回 `UNSUPPORTED_CLIENT`。两者只读、幂等，不会移动或激活窗口。`list_windows` 默认排除不可见窗口（`include_hidden: true` 时包含），`limit` 1–500（默认 200），结果带 `count` / `truncated` / `coordinate_space:"screen"`。`window_at` 的 `x`/`y` 与 `click` 同一坐标基准（最近一张 `take_screenshot` 的像素，可选 `screenshot_id` 固定基准），设备换算成物理坐标后用 `WindowFromPoint` 返回该点下的顶层窗口，附 `screen_x` / `screen_y`；没有截图返回 `SCREENSHOT_REQUIRED`，坐标越界返回 `INVALID_ARGUMENT`。每个窗口的 `rect` 是物理屏幕坐标 `[left,top,right,bottom]`，`handle` 是十进制字符串，`pid` / `process_name` 用于进程归属（打不开进程时 `process_name` 为空串）。
- **schema 是唯一校验来源**。`validateInput` 直接把 `InputSchema` 交给 JSON Schema 校验器，不再手写一遍约束。
- **分发走注册表**。agenttools 分本地工具（`localTools`）、组合工具（`composedTools`）、后端工具（`BackendTools()`）三层；`TestEveryToolHasExactlyOneHandler` 与 `TestEveryBackendToolHasAHandler` 拦“加了工具忘实现”。

## 待办

| 优先级 | 内容 | 状态 |
| --- | --- | --- |
| P1 | UIA `find_element` / `invoke_element` / `set_element_value` | 已做前两项且不改 AI 工具面：`find_on_screen` 读 Name/ControlType/AutomationId/BoundingRectangle/IsEnabled/IsOffscreen 并支持「搜索按钮」口语后缀；`click_target` 对支持 InvokePattern 的 UIA 元素优先 `Invoke()`，不支持再点中心。`set_element_value`（ValuePattern）未做，`type_text` 仍走输入通道。spike：[`spike/uia/`](../spike/uia/README.md) |
| P1 | 按键落地验收：`press_keys` / `type_text` 本机测试时前台被子系统通知窗口抢走，需在安静的桌面重跑 | 未验证 |
| P2 | `take_screenshot` 的 `window` / `region`（含裁剪放大，便于定位小目标） | 待做（`todo.md` 31） |
| P2 | 图像模板匹配加掩膜 + 多尺度，消除背景与 DPI 对 NCC 分数的稀释 | 待做（`todo.md` 32/33） |
| P2 | `list_windows` / `window_at`：应用与控件类目标优先用窗口枚举，而非像素 | 已实现（`window.list` / `window.at`，待真机复验） |
| P2 | `drag` 只接受原生通道，脚本路径返回 `UNSUPPORTED_CLIENT`（P4 遗留验收） | 待真机复验 |
| P3 | 多显示器与混合 DPI：独立 `monitor_id` 参数与互斥规则，不悄悄改变 `region` 语义 | 待做 |
| P3 | 固定素材入库：约 30 类控件 × 3 DPI × 2 主题 + ≥15 负样本（自建界面，不含真实桌面隐私） | 待做 |
| P3 | `session_renew` | 待做（审批通过会回传临时密码，可免审批重连） |

`list_dir` / `stat_path` 的符号链接只标注不跟随；`device_name` 多命中目前只有单元测试，没有两台真实设备可测。

<!-- 22 新增用户系统（计划微服务）与数据库持久化，尝试引入邮件验证码   先不做

23 客户端版本更新，数据库存储setup安装包，客户端拉取并完成更新 -->先不做

30 find_on_screen / click_target 支持 region + 「最近一帧直接裁模板」，省掉 save_template 往返
31 take_screenshot 支持 region + scale，返回裁剪放大图，便于精确定位小目标（图标/文字）
32 模板匹配加掩膜：支持模板 PNG 的 alpha 或显式 mask（TM_CCORR_NORMED / TM_SQDIFF + mask），消除背景（壁纸/主题）对 NCC 分数的稀释
33 模板匹配多尺度：0.75/1.0/1.25/1.5 金字塔搜索并返回命中 scale；或按 DPI 归一化尺寸后再匹配
34 模板来源优先图标资源（从 exe/快捷方式提取 Icon），屏幕裁剪仅作兜底
35 save_template 紧裁约定：默认收缩到非背景包围盒（或提供 auto_tighten 参数），避免把壁纸/圆角背景裁进模板
41 会话过期在设备端 UI 明确提示（当前仅返回 INVALID_SESSION_STATE，端上无提示）
46 press_keys / type_text 仍只有 PowerShell 脚本路径（原生通道只有 input.click / input.move / input.drag）：前台断言只能做在脚本里；若将来要统一到原生，需要在客户端新增 input.keys / input.type 与平台白名单

> 27/38 的代码已完成但**真机复验仍挂 M4**（`expect_window_title` 不匹配时是否真做到"一个键都不发"）。

## 已完成（2026-12-01，b02）

- 25 坐标空间：`take_screenshot` / `find_on_screen` / `click` / `click_target` / `move_mouse` / `drag` 统一返回 `scale`、`coordinate_space:"screenshot"`、`coordinate_note`；设备端视觉抓帧在已有快照时沿用其输出宽度，坐标与用户看到的图同比例 → `aa8e13d`、`a7c1dd6`（drag），合入 `c80049d`。
- 26 上传覆盖：`overwrite=true` 改为 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` 原子替换 + 3×50ms 有界重试，失败保留原目标；空文件路径同源 → `39551f9`。
- 36/37 窗口工具：新增原生 `window.list` / `window.at` 与 MCP `list_windows` / `window_at`（句柄/标题/类名/进程/物理 rect/最小化/前台；`window_at` 用截图坐标换算），工具面 28 个 → `39551f9`。
- 44 孤儿会话：owner 连接已不在线时明确返回 `SESSION_ORPHANED`（提示重新 `request_connection`）；在线跨操作者仍 `PERMISSION_DENIED`，不自动恢复所有权 → `aa8e13d`。

> b02 测试从简：Workers 只做编译 + 受影响包单测，Tester 只做一次合并树编译与定向验证；上传覆盖与窗口枚举未做真机复验。

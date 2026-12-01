<!-- 22 新增用户系统（计划微服务）与数据库持久化，尝试引入邮件验证码   先不做

23 客户端版本更新，数据库存储setup安装包，客户端拉取并完成更新 -->先不做

30 find_on_screen / click_target 支持 region + 「最近一帧直接裁模板」，省掉 save_template 往返
32 模板匹配加掩膜：支持模板 PNG 的 alpha 或显式 mask（TM_CCORR_NORMED / TM_SQDIFF + mask），消除背景（壁纸/主题）对 NCC 分数的稀释
33 模板匹配多尺度：0.75/1.0/1.25/1.5 金字塔搜索并返回命中 scale；或按 DPI 归一化尺寸后再匹配
34 模板来源优先图标资源（从 exe/快捷方式提取 Icon），屏幕裁剪仅作兜底

> 27/38 的代码已完成但**真机复验仍挂 M4**（`expect_window_title` 不匹配时是否真做到"一个键都不发"）。

## 已完成（2026-12-01，b05）

- 47 客户端断线重连（T-47 `efbca39` + T-48 `f2a4e0b`）：入站存活检测（`linkStaleMs` 45s 无平台帧即判掉线）、单次建连超时、失败必排程重试（1/2/4/8/16/30s）、`connectToPlatform()` 不再静默 return、`disconnectFromPlatform()` 总是通知 UI；界面文案只由 `state()` 推导、按钮点击必有反馈、断线关孤儿模态框并提示一次托盘。诊断与证据见 `docs/collab/b05-bug-diagnosis.md`。
- 自验：Qt CTest 6/6 通过（新增 `yiuk-platform-link-test` 28 断言）；原始假平台复现装置回归通过。**非 Tester 独立验收**（用户指令本轮不派 Tester）。
- 未验证：真机界面观感、真实平台端到端（Gateway+core+Redis+TLS）、公网丢包下 `linkStaleMs` 取值。
- 已发布 **0.2.2**：`Release/delivery-0.2.2/`（ZIP + setup，`build-info.txt` 绑定 HEAD `8f17580`，工作区干净），隔离目录启动冒烟与 `mcp-surface` 28/28 通过。

## 已完成（2026-12-01，b02）

- 25 坐标空间：`take_screenshot` / `find_on_screen` / `click` / `click_target` / `move_mouse` / `drag` 统一返回 `scale`、`coordinate_space:"screenshot"`、`coordinate_note`；设备端视觉抓帧在已有快照时沿用其输出宽度，坐标与用户看到的图同比例 → `aa8e13d`、`a7c1dd6`（drag），合入 `c80049d`。
- 26 上传覆盖：`overwrite=true` 改为 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` 原子替换 + 3×50ms 有界重试，失败保留原目标；空文件路径同源 → `39551f9`。
- 36/37 窗口工具：新增原生 `window.list` / `window.at` 与 MCP `list_windows` / `window_at`（句柄/标题/类名/进程/物理 rect/最小化/前台；`window_at` 用截图坐标换算），工具面 28 个 → `39551f9`。
- 44 孤儿会话：owner 连接已不在线时明确返回 `SESSION_ORPHANED`（提示重新 `request_connection`）；在线跨操作者仍 `PERMISSION_DENIED`，不自动恢复所有权 → `aa8e13d`。

> b02 测试从简：Workers 只做编译 + 受影响包单测，Tester 只做一次合并树编译与定向验证；上传覆盖与窗口枚举未做真机复验。

## 已完成（2026-12-01，b03）

- 31 `take_screenshot` 支持可选 `region` + `scale`：按最近截图坐标映射为物理矩形→裁剪→缩放，新快照几何保持与 click/window_at 一致；`region` 与 `max_width` 互斥，旧客户端返回 `UNSUPPORTED_CLIENT` → `45b225b`、`19c5faa`。
- 35 `save_template` 支持 `auto_tighten`（默认 false）：alpha 包围盒或边缘背景色收缩到非背景包围盒，返回实际 `region` / `original_region` / `tightened`，配额按收缩后判断 → `45b225b`。
- 41 设备端会话过期提示：`close_session` 的 `code`/`message` 透传到设备 UI，`SESSION_EXPIRED` 标记为 expired 而非 closed，状态栏/tray/activity 一次性提示，`session_status expired` 去重 → `6a3d30f`。
- 46 原生键盘/文本通道：新增 `input.keys` / `input.type` 与平台白名单；`press_keys` / `type_text` 原生优先，旧客户端回退脚本，前台断言仍在 SendInput 前校验 → `6a3d30f`。

> b03 未做真机抓屏/键鼠/过期弹窗复验；T-32/T-33/T-34 仍在待办。

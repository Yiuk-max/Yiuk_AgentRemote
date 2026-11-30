
<!-- 22 新增用户系统（计划微服务）与数据库持久化，尝试引入邮件验证码   先不做

23 客户端版本更新，数据库存储setup安装包，客户端拉取并完成更新 -->先不做

24 会话过期后工具返回 INVALID_SESSION_STATE（close_reason=expired），应返回明确的 SESSION_EXPIRED 并提示需要重新申请会话
25 坐标空间混用：take_screenshot 默认缩放（1400 宽 vs 物理 2560），find_on_screen 返回物理坐标，必须靠 screenshot_id 区分，容易点偏；应统一或在返回里标注缩放比例
26 upload_file 在目标已存在同名文件（overwrite=true）时偶发 FILE_UPLOAD_FAILED，重试才成功，需排查
27 press_keys/type_text 发送前缺少前台窗口断言：按键未生效时文本会输入到当时的前台窗口（测试中一次 win+r 未生效，文字被打进了终端）
28 待复核：MyDockFinder dock 图标单击即可打开应用，但测试中 OpenCV 命中 Edge 图标并点击后（tooltip 已确认命中）窗口未出现，需复查输入注入方式（SendInput/鼠标消息）与 DPI 缩放对 dock 点击的影响
29 视觉链路标准用法：take_screenshot → save_template(region, screenshot_id) → find_on_screen/click_target(template_id)，模板像素取自设备帧（同 DPI/同缩放/无背景），避免手工裁剪+上传
30 find_on_screen / click_target 支持 region + 「最近一帧直接裁模板」，省掉 save_template 往返
31 take_screenshot 支持 region + scale，返回裁剪放大图，便于精确定位小目标（图标/文字）
32 模板匹配加掩膜：支持模板 PNG 的 alpha 或显式 mask（TM_CCORR_NORMED / TM_SQDIFF + mask），消除背景（壁纸/主题）对 NCC 分数的稀释
33 模板匹配多尺度：0.75/1.0/1.25/1.5 金字塔搜索并返回命中 scale；或按 DPI 归一化尺寸后再匹配
34 模板来源优先图标资源（从 exe/快捷方式提取 Icon），屏幕裁剪仅作兜底
35 save_template 紧裁约定：默认收缩到非背景包围盒（或提供 auto_tighten 参数），避免把壁纸/圆角背景裁进模板
36 新增 list_windows（标题/进程/rect/是否最小化），应用与窗口类目标优先用窗口枚举而非像素定位
37 新增 window_at(x,y) 命中测试（返回该点下的窗口/class/handle），点击前判断目标是 dock/任务栏/应用窗口
38 click 增加 expect_window_title / expect_foreground_change 校验，未满足则不点或回报失败（补充 27 的前台断言）
39 MCP 工具清单契约测试（golden：工具名 + 每个 schema 的必需字段），防止本地二进制滞后于仓库代码（本次即为该问题：缺 save_template/template_id/pick/source/wait_until_found）
40 E2E：cmd/smoke 增加「打开浏览器访问 bilibili」全链路用例，以及会话 TTL 过期、平台断线重连用例
41 会话过期在设备端 UI 明确提示（当前仅返回 INVALID_SESSION_STATE，端上无提示）
42 click_target 的 source 参数未生效（传 source=ocr 仍返回 source=uia），且响应缺少 requested_source 字段（find_on_screen 有），两边行为需统一
43 find_on_screen / click_target 的 NOT_FOUND hint 应附现场候选（附近 UIA 控件的可访问名、OCR 命中列表），避免“占位符≠可访问名”这类瞎试（例：Edge 地址栏的正确可访问名是“地址和搜索栏”）
44 平台抖动重连后旧会话直接 PERMISSION_DENIED：connection does not own the session，应按 operator 恢复会话所有权或返回明确的 SESSION_ORPHANED；同样场景下 take_screenshot 曾 60s 超时且无部分结果
45 drag 还没有 expect_window_title / expect_foreground_change：拖动的 down 事件同样会落到错误窗口（断言已做在 input::drag 的投递点，只是 MCP 的工具参数与 catalog 没接线）
46 press_keys / type_text 仍只有 PowerShell 脚本路径（原生通道只有 input.click / input.move / input.drag）：前台断言只能做在脚本里；若将来要统一到原生，需要在客户端新增 input.keys / input.type 与平台白名单

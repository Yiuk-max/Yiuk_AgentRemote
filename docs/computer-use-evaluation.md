# Pi 电脑操作插件与 Yiuk：迁移评估

> 评估基线：Yiuk `7506270`（Qt 0.2.4），本机 `dsh-plugin-computer-use` 2.7.1、`@trycua/cua-driver` 0.47.24（Windows x64）。下文记录最初提案。现已在源码中落地 P0 `inspect_window`（编号窗口图、扁平控件、父子关系、嵌套树、结构化语义筛选和分页）、`act_on_element`、`scroll`、`window_action` 和 `run_steps`；P1 已落地设备端受控 Chrome/Edge/CDP 的 `browser_open`、`browser_targets`、`browser_snapshot` 和 `browser_act`；P2 已落地 Qt/Electron/CEF/Chromium/unknown 框架识别、Qt UIA DPI 坐标换算和像素兜底状态。感知管线 P0 已落地模型专用 `screenshot`：固定最长边 1280、ROI、坐标映射和 UIA Set-of-Marks；感知 P1 已落地设备端 `wait_for_change` / `wait_until_stable` 通用帧差等待；感知 P2 已落地模板名称库和 `find_image`，内部使用 ROI、0.75/1/1.25/1.5 多尺度和 NMS；感知 P3 已落地 `read_color` / `read_progress`、alpha 掩膜和边缘匹配回退。MCP 默认 `computer-use` 面已收敛为 26 个高内聚工具，完整 43 个能力仍可通过 `YIUK_TOOL_PROFILE=full` 暴露。未改变 `click_target` 入参；未引入 Cua。现有契约见 [MCP 工具参考](mcp-tools.md)。

**建议保留 Yiuk 远程通道和 Qt 执行器，先移植插件的窗口控件列表、编号引用和动作反馈。** 本机 Pi 自动化直接用插件；若确实需要遮挡窗口操作或浏览器 DOM，再在被控设备上试验可选的 Cua 后端。不把整套依赖塞进默认安装包。

## 插件里哪些东西能搬

安装目录：`%USERPROFILE%\.pi\agent\extensions\dsh-computer-use\`。这是 Pi 适配层 + 第三方 DSH 插件（上游 `tofu-zyc/dsh-plugin-tofu-box`）+ Cua 原生驱动，不要求换模型。

| 本机文件（相对安装目录） | 做了什么 | 迁移取舍 |
| --- | --- | --- |
| `index.js`、`tools.json` | 注册 18 个工具，检查交互式 Pi 和跨会话开关，串行调用子进程 | 参考参数和返回体验，不移植 `always-on.flag`、Pi API 或重复的工具清单。Pi 运行在哪台机器，这层就控制哪台机器。 |
| `worker.mjs` | 模拟 DSH 宿主、处理审批与附件，将图片转为 base64，通过 Node 子进程 IPC 返回 | 可参考进程隔离；这是 Pi 私有适配，不是通用服务。它依赖 18 个工具的固定数量，不能直接接 Qt。 |
| `node_modules/dsh-plugin-computer-use/elements.js`、`visual.js` | 解析 `#N`、匹配角色/名称、压缩展示、给图像副本画框、计算帧差 | 最值得借鉴。Qt 产出结构化结果，Go 组织模型可见文本；标注只画在展示副本上。树的原始数据与增量来自驱动，不是复制两个 JS 文件就有。 |
| 同包 `index.js`、`win32.js` | 选择窗口、缓存最近目标、调用驱动、前后台投递、组织步骤与浏览器操作 | 对照行为设计，不共享 `last`、`browserCtx`、固定驱动会话；不照搬前台重试或本地恢复重试策略。 |
| `node_modules/@trycua/` | Node SDK、原生运行时与 DLL，提供窗口状态、动作、浏览器等底层能力 | 可选验证用。不能把 DLL 当作已有 Qt 的稳定 C++ 接口。 |

## 同一个任务，两种方案的区别

例如一个表单有两个同名的“保存”。离线用插件的纯 JS 函数输入三个模拟控件，得到以下结果（省略完整 token）：

```text
#1 edit   "项目名称" [set_value]
#2 button "保存"     [invoke]
#3 button "保存"     [invoke]
```

`findMatchingElements` 返回两个候选，`#2` 能展开为 `s0000002a:2`；`drawSomBoxes` 画出三个编号且保留原图。插件按名称操作时 `nth` 默认 0，即取排序第一项（上游 `index.js:907–949`）。Yiuk 的 `click_target` 默认对不同位置的近似并列候选返回 `AMBIGUOUS_TARGET`，不点。**把两者结合：先列出带上下文的编号，明确指定其中一个后再执行；没有指定时继续拒绝猜测。** 如果目标唯一且名字已知，保留现有 `click_target` 一次调用，不强制先读树。

| 场景 | 当前更合适的方案 | 原因 |
| --- | --- | --- |
| 不知道有哪些控件、表单填写 | 插件 | 可只读窗口树，按编号操作、设置值、看增量；Yiuk 当前主要在前台窗口按给定文字查询，已有 UIA Invoke，但 `type_text` 仍走前台输入。 |
| 目标被遮挡、不希望动用户鼠标 | 插件优先试验 | 支持按窗口后台操作，但并非所有应用都接受；某些路径会借前台。Qt/CEF、自绘控件、提权窗口须单独验证。 |
| 重复图标、无障碍信息缺失 | 保留 Yiuk | 已有 Windows OCR、OpenCV 模板、裁剪缩放、歧义保护和定位点击事务。插件有视觉识别，但没有等价的 Yiuk 模板工作流。 |
| 浏览器页面级操作 | 插件 | CDP 可操作页面结构；需要可连接的浏览器或单独启动的实例，不能假定任意日常浏览器都已可用。 |
| 远程多会话、断线、旧设备兼容 | Yiuk | 原生操作有批准会话、设备互斥、能力协商、任务取消和不确定结果不重放。插件本身不是远程会话系统。 |
| 多屏与 DPI | 暂无通用胜者 | Yiuk 已按虚拟桌面处理，混合 DPI 和部分 Qt 控件坐标仍需实测；插件 Windows 桌面级路径使用主屏，窗口级另算。 |

以上是代码和接口对比，不是两套驱动的真机成功率、耗时或 token 基准。

## 推荐实施顺序

### 0. 先补现有 Invoke 的结果判定

[visionservice.cpp](../qt-client/src/vision/visionservice.cpp#L713) 中 `invokeTextMatch()` 已返回 `Invoked` 之后才取 `before` 样本，可能错过即时变化；若后续坐标换算或首次采样失败，`invoked` 仍为 false，控制流可能进入坐标点击。此为静态检查发现，未真机复现。建议动作前采样，动作一旦已投递就与验证结果分开记录；验证失败不再补点。用一次性计数按钮和采样失败注入验证仅执行一次。

### 1. 先读窗口，不新增写能力

- 复用 `list_windows` 的十进制字符串 `handle` 与 `pid`。只读 `inspect_window` → `window.inspect` 已返回指定窗口的扁平控件列表、`parent/children/path`、嵌套 `tree`、`snapshot_id`、编号、角色、名称、可用动作、启用状态、分页字段和 `truncated`。不激活、不还原、不默认抓屏或回传输入框值，跳过密码控件。窗口已换进程或不可读时明确失败，不悄悄改查前台。
- [textlocator.cpp](../qt-client/src/vision/textlocator.cpp#L327) 的前台文本定位仍保留扁平 UIA 遍历；指定窗口的 `windowcontrols.cpp` 已复用控制视图缓存、父节点 walker 和有界分页，返回 `parent/children/path/tree`。大型树的首次 COM 查询仍需真机测量，不能把循环预算当作整次调用的硬截止。
- 接线：[catalog.go](../internal/agenttools/catalog.go) 与 [desktop_window_tools.go](../internal/agenttools/desktop_window_tools.go) → [Go 原生白名单](../internal/platform/core/handler_native.go) → [Qt 注册与回包](../qt-client/src/platformevents.cpp#L679)。注册后由 [nativeops.cpp](../qt-client/src/nativeops.cpp) 汇总能力。旧端不支持时返回 `UNSUPPORTED_CLIENT`，不改旧工具语义。
- 本机桥 [InvokeNative](../internal/localbridge/client.go#L114) → [runLocalNative](../qt-client/src/localtools.cpp#L359) 与远程通道共用 Qt 分发器。先经已授权的本机桥验证，再做远程回归；两条路径都要清理快照。
- 每页最多返回 100 个可操作节点，支持 `query`、结构化选择器与 `offset` 分页；以完整信封编码后不超过 24 KiB 为目标。更严格的约束是 [Qt 原生信封上限 32 KiB](../qt-client/src/nativeops.h#L60)，而不是平台默认帧上限 256 KiB。超预算时按完整节点截断并标明 `truncated`；图片沿用下载通道。活动面板目前显示信封前 400 字符，新操作应只显示数量、状态等摘要。

### 2. 再按引用操作和验证

- 示例提案：`inspect_window(session_id, handle, pid)` → `snapshot_id=S, #2 保存` → `click_target(session_id, snapshot_id=S, element="#2")`。对外扩展现有工具，内部用单独的 `window.invoke` 能力，避免旧端忽略新字段后执行其他动作。元素引用与文本、图像、模板参数互斥。
- 设备端以会话、窗口实例、快照绑定编号，短期保存控件身份而不是旧坐标；新快照替换、会话结束或窗口重建时失效。不要与像素基准 `screenshot_id` 混用。持设备门重新验证归属、控件身份和状态，不能唯一确认就拒绝，显式元素模式不回退坐标。仅对支持的非密码、可写控件增补 `ValuePattern.SetValue`。
- 后续按需返回控件变化或验证条件，区分“动作已发出”“观察到变化”“目标状态达成”。旧快照或不完整的遍历不能直接解读成控件被删除。图像编号仅在坐标系经过验证时启用；桌面裁剪不等于遮挡窗口截图。

### 3. 按需补齐滚动、步骤和设备侧 Cua 子进程

滚动是现有工具缺口，可先用 Qt 实现 `scroll`，明确目标窗口和滚动区域。多步操作只接受白名单步骤，沿用单步目标校验，逐步检查取消与断言，首次失败即停并回报已完成步数；只在末尾按需取图。

若核心需求是后台窗口或浏览器，优先做单独对照试验：`Qt 原生分发器 → 设备本地受控子进程 → Cua SDK`。不是把 Pi 插件装到 Go 平台。只开放明确列举的能力，结构化结果回传，不透传任意驱动工具名；按会话隔离窗口与页面状态，共用设备门，撤销/超时终止相关操作。后台失败不隐式抢前台，断线不重放写操作。插件 `computer_sequence` 超时 90 秒且结构化步骤默认允许回退前台；Yiuk 原生任务最多 25 秒，不应直接透传，也不能承诺已完成的步骤会回滚。

本机完整插件 `node_modules` 约 42 MiB（未压缩，不含 Node 本体），其中 Windows 驱动包约 28 MiB。实际增量取决于裁剪、运行时与压缩方式。DSH 插件与 JS SDK 标注 MIT，Windows 原生包标注 `MIT AND MPL-2.0`，分发前核对 `node-runtime-NOTICE.md`、源码提供与 [第三方许可清单](third-party.md)。

## 验收再决定是否替换

复用 [UIA fixture](../spike/uia/README.md)，另加同名按钮、密码框、窗口销毁重开、双会话交错、遮挡窗口、Qt 自绘和 125%/150% DPI。记录任务成功率、误操作次数、前台被抢次数、每任务远程往返次数、传输字节与 P95 耗时。过期引用、歧义、撤销和跨会话引用应零投递；验证失败不能重复投递。若原生方案已满足目标场景，就不引入第二套运行时。

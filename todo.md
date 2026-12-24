# TODO

> 已完成历史功能与构建约束统一见 [docs/README.md](docs/README.md)。

## 让 DeepSeek 流畅操作（P0–P2 路线图）

参考 `dsh-Go` 的 `phone-runtime` / `phone-control` / `multi-backend-agents` / `gateway-relay` 设计，针对纯文本/低成本推理模型优化往返次数、token 开销与语义闭环。

### P0：修通语义闭环、压扁输出（已完成）

- [x] **P0.1 修复 `find_on_screen` 浏览器命中丢弃快照**
  - `qt-client/src/platformevents_vision.cpp` 仅在 `!found` 时 `discardSnapshot`；`internal/agenttools/desktop_vision.go` 与 `desktop.go` 保留结构化 `browser_snapshot` 及 `compact` 视图，不再转去截图猜坐标。
- [x] **P0.2 `screenshot(marks=true)` 返回 `#N` 文本索引 & `click` 支持按 mark 点击**
  - `qt-client/src/vision/windowimage.{h,cpp}` / `windowcontrols.cpp` / `platformevents.cpp` 返回 `marks_list`（限 20 KiB，含 screenshot 坐标 `center`）；Go 侧透传并保存至 `screenshotRef.Marks`，输出 `marks_compact`，`click` 支持 `screenshot_id + mark`（与 `x,y` 互斥，未命中返回 `MARK_NOT_FOUND`）。
- [x] **P0.3 补齐默认模型工具面 `computer-use`**
  - 补回 `act_on_element`、`click_target`、`save_template`、`wait_for`（默认面 29 → 33 个工具，`full` 保持 46 个）。
- [x] **P0.4 紧凑文本渲染（`compact`）与减少 MCP 双倍输出**
  - 新增 `internal/agenttools/compact.go`；`inspect_window` / `browser_snapshot` / 浏览器命中附带 `compact` 视图，`screenshot` 附带 `marks_compact`；`internal/mcpadapter/server.go` 在 `computer-use` 精简面下优先输出精简 `TextContent`，不再重复倾倒原始 `elements`/`tree` 数组。
- [x] **P0.5 简化 `catalog.go` 关键工具说明与错误现场提示**
  - 同步 `Screenshot` / `Click` schema 与描述，移除 `find_on_screen` 路由描述与实现之间的契约不一致。
  - 注：Go 全量 `go test ./... -count=1` 已通过；Qt 构建因旧缓存目录指向 `E:/Yiuk_AgentRemote` 且沙箱无法访问 `D:/QT/Tools`，需在本地重新 configure `qt-client` 后编译与 `ctest`。

### P1：端侧小计划与混合定位（代码已完成，待本地 Qt 构建验收）

- [x] **P1.1 升级 `run_steps` 为声明式计划执行器**
  - `internal/agenttools/catalog.go` / `desktop_window_tools.go` + `qt-client/src/vision/windowcontrols.cpp`：新增 `selector`（`{name, role, automation_id, match, index}`）、`click`/`type`/`scroll`/`wait`/`read`、`optional:true`（仅 `NOT_FOUND`/`STALE_ELEMENT` 跳过）、`wait_for`/`expect` 结构化条件（`{exists, gone, title}`）与 `auto_dismiss` 开关，兼容既有 `#N`、`invoke`/`set_value` 契约。
- [x] **P1.2 动作后默认返回差异摘要（diff）**
  - `internal/agenttools/compact.go` 新增 `formatCompactDiff`；`run_steps(observe=true)` 产出 `observation_compact`，精简工具面 `CompactResponseText` 优先输出差异摘要。
- [x] **P1.3 UIA + OCR 统一编号**
  - `qt-client/src/vision/visionservice.cpp` 在 `marks=true` 且 UIA 标注 `<3` 个时对同一帧执行 OCR，按 20 KiB 预算追加 `#N`（`role:"ocr_text"`, `source:"ocr"`），更新 `mark_source` 为 `uia+ocr` 或 `ocr`。
- [x] **P1.4 可选白名单弹窗自动关闭**
  - 新增 `qt-client/src/vision/autodismiss.h`（精确白名单、排除敏感词与输入框、必须唯一且支持 `invoke`），在 `WindowControls::executePlan` 等待期间当 `auto_dismiss=true` 时最多关闭 3 次并在 `auto_dismissed` 中上报。

### P2：长期体验与可靠性增强

- [x] **P2.1 常用软件自然语言技能沉淀（参考 `dsh-Go` `skill_draft.md`）**
  - 新增 `internal/agenttools/skills.go` 及单测 `skills_test.go`：支持 Markdown frontmatter 解析保存、按 `process_name` 匹配以及 `pending → trial → trusted → disabled`（连续 2 次失败停用）生命周期（后续按需接入会话提示注入）。
- [x] **P2.2 平台薄弱点收口**
  - `#3` `ResultFromCursorBudget` 按帧预算切页（`internal/platform/task/manager.go`、`handler_command.go`、`tools_command.go` 分页续拉），附单测 `budget_test.go`；
  - `#5` `tools_upload.go` 增加轻量窗口背压（每 16 块让步 15ms），`handler_upload.go` 检查投递失败并置 `result_unknown`；
  - `#7` `handler_session.go` 全面拒绝 `RoleDevice` 申请任意会话（`NOT_OPERATOR`）；
  - `#8` `AppendOutputDetailed` 跟踪首次截断，`handler_command.go` 不再重复下发尾帧，附单测；
  - `#11` 新增多网关健康检查脚本 `deploy/healthcheck-gateways.sh`。
- [ ] **P2.3 活动面板增加插话/暂停交互 & 模板优化**
  - 原有待办 #30（`find_on_screen`/`click_target` 从最近一帧直接裁模板）与 #34（优先提取 exe/快捷方式图标资源），及活动面板 Win32 UI 插话/暂停控件（需本地 Qt/Win32 构建验证）。
- [ ] **P2.4 待真机复验项**
  - `expect_window_title` 不匹配零按键复验（原 M4）；多显示器/混合 DPI；GPU 窗口截取；安装/卸载回归；Edge 复用登录态与提权窗口行为；本地重新 configure `qt-client` 后编译与 `ctest`。

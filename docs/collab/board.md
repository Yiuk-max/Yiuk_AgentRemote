# 任务看板

> **唯一写者：项目经理（PM / Conductor）**。Worker / Tester 通过子任务结果或各自 outbox 上报，不直接改本表。
> 状态取值：待办 / 已派发 / 进行中 / 待验收 / 完成 / 打回 / 阻塞。规则见 [protocol.md](protocol.md)。

## 本轮 b05（2026-12-01，完成）

- 用户指令：熟悉项目，做**客户端断线重连平台**；已知 bug = 平台断联后客户端仍显示已连接、
  点"断开平台"没反应、实际早已断开。
- 代码基线：`a3b50c6e394726836d6332fc431d9c9935092055`（main，工作区干净）。
- 诊断（PM 实测，非推测）：`docs/collab/b05-bug-diagnosis.md`。D1 无入站存活检测
  （平台静默 60s 后仍 `state=connected`、`isConnected()==true`）；D2 首次建连失败后
  **零次重试**（32s 后仍卡在 `connecting`，平台恢复也不再上线）；D3 残留 socket 的
  `connectToPlatform()` 静默 return + 孤儿模态框吞点击。
- 模型：`.pi/agents/*.md` 固定 `deepseek/deepseek-v4-pro`。

| 角色 | 本轮任务 | 独立工作树 | 分支 | 状态 |
| --- | --- | --- | --- | --- |
| worker-a | T-47 `PlatformClient` 存活检测 + 重连闭环 | `E:/Yiuk_AgentRemote-worker-a` | `work/b05/worker-a` | 被用户打断：未提交，PM 接管其 WIP 并补齐 |
| worker-b | T-48 界面状态/按钮/断线清理 | `E:/Yiuk_AgentRemote-worker-b` | `work/b05/worker-b` | 完成：`f2a4e0b` |
| tester | T-49 取消派发 | `E:/Yiuk_AgentRemote-tester` | `test/b05/tester` | 用户指令：不派 Tester |
| PM | 集成 `integrate/b05`、自验、文档、todo | 主目录 | `integrate/b05` | 完成：候选 `efbca39`，合入 main `23943c1` |

### b05 交付与自验证据

- 代码：`f2a4e0b`（界面）+ `efbca39`（`PlatformClient` 存活检测与重连 + `qt-client/tests/platform_link_test.cpp`）。
- 自验（PM 亲自执行，**非 Tester 独立验收**）：
  - 集成树 `build-b05-int` 全量构建通过；`ctest` 6/6 通过，
    含新增 `yiuk-platform-link-test`（7.81s，28 条断言全过）与原有
    vision/input/nativeops/localbridge/click-target。
  - **原始复现装置回归**（`E:/tmp/pcrepro`，与诊断时同一假平台/同一夹具）：
    平台静默 → 45.05s 判定掉线（`state: connected → disconnected`），1s 后自动重连；
    端口拒绝 → 4.1s/9.1s 两次失败后按退避重试，平台在 14s 上线时客户端**自动**
    重连成功（修复前：静默 60s 仍 connected、拒绝后零重试）。
- 未验证：真机界面观感、真实平台端到端（Gateway+core+Redis+TLS）、公网丢包下的
  `linkStaleMs` 取值；工作树内无 OpenCV 静态库，模板匹配按编译期关闭，发布构建需在
  主工作树重配。

- 用户指令（本轮中途追加）：**不派 Tester、不派新子 Agent，后续轮次由主 Agent 自己实现**；
  b05 已启动的两个 Worker 保留跑完本轮。因此 T-49 由 PM 自己执行：独立断言 + 自行构建/测试，
  验收结论由 PM 自己给出，并如实标注"非 Tester 独立验收"这一降级。

- 契约（PM 锁定，两个 Worker 共同遵守）：`state()` 仍只有
  `disconnected|connecting|authenticating|connected` 四值；`connecting` 不代表存活；
  A 保证 `connected` ⇒ 链路活着，B 保证界面文案只由 `state()` 推导。
- 未验证（本轮不做）：真实平台端到端（Gateway+core+Redis+TLS）、真机界面观感、
  公网高丢包下的 `linkStaleMs` 取值。

## 本轮 b02（2026-12-01，完成）

- 用户指令：熟悉项目，PM 派工给子 Agent 修复 `todo.md` 剩余项；**测试从简**，不追求全量与真机复验。
- 代码基线：`efa8aa2a8bf8e67984614d6c2c96b2c9f997e299`；本轮不改安装/发布，不操作真实桌面。
- 模型：沿用 `.pi/agents/*.md` 固定 `deepseek/deepseek-v4-pro`。

| 角色 | 本轮任务 | 独立工作树 | 分支 | 最终状态 |
| --- | --- | --- | --- | --- |
| worker-a | T-25 坐标空间标注与统一 / T-44 孤儿会话显式错误 | `E:/Yiuk_AgentRemote-worker-a` | `work/b02/worker-a` | 完成：`aa8e13d` + `a7c1dd6` |
| worker-b | T-26 上传覆盖原子替换 / T-36 `list_windows` / T-37 `window_at` | `E:/Yiuk_AgentRemote-worker-b` | `work/b02/worker-b` | 完成：`39551f9` + `1b6f9f8` + `91fd72b` |
| tester | 合并树编译 + 受影响包定向验证（一次 R1） | `E:/Yiuk_AgentRemote-tester` | `test/b02/tester` | 完成：`b02-m1.md`（`9e0e7fb`）/ `b02-m1-r1.md`（`d379031`） |
| PM | 控制面、集成与文档同步 | 主目录 / `../Yiuk_AgentRemote-integration` | `integrate/b02` | 完成：候选 `e95678e`；集成/报告 `d379031` |

- 交付：T-25 六个坐标工具统一带 `scale`/`coordinate_space`/`coordinate_note`，find/click_target 抓帧继承最近快照宽度；T-44 owner 离线时 `SESSION_ORPHANED`；T-26 原子替换 + 有界重试；T-36/T-37 窗口枚举与命中（工具面 26→28）。
- 独立验收：T-25/T-44/T-26 首轮通过；T-36/T-37 首轮因平台 `nativeOperations` 白名单缺失打回，`1b6f9f8` 修复 + `91fd72b` 补单测后 R1 通过。报告绑定 `c80049d` / `e677301`。
- PM 已核对实际 diff、报告文件范围、`git diff --check`；候选包含 docs/todo 同步（`86b5708`）与测试报告，代码树与被测候选一致。
- 未验证（不以通过论）：上传覆盖的实机连续 overwrite/被占用场景；`window.list`/`window.at` 真机枚举与多显示器/DPI；平台端到端。均单列为风险。

## 发布 0.2.2（2026-12-01，完成）

- 内容：b05 客户端平台断线重连修复（T-47 `efbca39` + T-48 `f2a4e0b`），版本号 0.2.2（`chore(release): bump client to 0.2.2`，HEAD `8f17580`）。
- 构建：`go build/vet` + `go test ./...` 全绿（含 gateway 29.4s、platformclient 10.9s）；
  Qt `qt-client/build-ci`（Release + OpenCV 4.12.0）全量构建；`ctest -E yiuk-click-target-test` 5/5 通过
  （含新增 `yiuk-platform-link-test` 9.72s）；click-target 及 vision/input/nativeops/localbridge 早前在同一候选
  的 `build-b05-main` 里 6/6 通过。
- 产物：`Release/delivery-0.2.2/YiukDeviceAssist-0.2.2-win64.zip`（36,827,861 B，sha256 `2f4b53d0…db0c1`）
  与 `setup/YiukDeviceAssist-0.2.2-setup.exe`（28,366,395 B，sha256 `53c98fc8…42074f`）；
  `build-info.txt` 记录 HEAD `8f17580`、工作区干净、三个 exe 的 SHA-256。
- 冒烟：解压到隔离临时目录、`PATH` 不含 Qt/MinGW、`LOCALAPPDATA`/`APPDATA` 指向空目录启动成功，
  窗口标题 `Yiuk Device Assist 0.2.2`；包内工具面 `cmd/mcp-surface` 28/28 通过；ZIP 内无
  `data\`、身份、配置与日志（`data\` 仅在运行时生成）；进程与临时目录已清理。未执行安装器安装。
- 已知未验证：真机界面观感、真实平台端到端（Gateway+core+Redis+TLS）、公网丢包下 `linkStaleMs` 取值。
- 清理（用户要求）：b05 四个工作树与分支已删除（worker-b/integration 提交已合入 main；
  worker-a/tester 分支零提交），临时假平台夹具与 `build-b05-*` 已删除；worker-a 的未提交 WIP
  处理方式见 `b05-bug-diagnosis.md` §清理。保留 `qt-client/build-ci` 作为 0.2.2 发布构建目录。

## 发布 0.2.1（2026-12-01，完成）

- 截屏性能修复：`take_screenshot` 复用文件传输协议但内存直传（`BinaryDownloader`，不落本地文件/不 fsync）；`screen.release` 后台限流执行；下载块 64→96 KiB；抓屏最小间隔 500→100 ms；region 截图由 GDI 直接 BitBlt 目标物理矩形。
- 构建：Go 全量 gofmt/vet/test 通过；Qt CTest 4 项离线通过，`click_target` 最终运行因前台不可得 SKIP（同代码此前 5/5）。
- 产物：`Release/delivery-0.2.1/YiukDeviceAssist-0.2.1-win64.zip`（35.12 MiB，sha256 `a641dbf8…cc4ee`）与 `setup/YiukDeviceAssist-0.2.1-setup.exe`（27.05 MiB，sha256 `55b6de87…00df6`）；`build-info.txt` HEAD `6c7e839`、工作区干净。
- 冒烟：包内标题 0.2.1 启动成功，无 `data\`/凭据；进程与临时目录已清理。未执行安装器安装。

## 发布 0.2.0（2026-12-01，完成）

- 用户要求停止子 Agent，转入收尾、构建与发布；b02/b03 成果合入 main 后打包。
- 版本：客户端/安装器统一 `0.2.0`（`qt-client/CMakeLists.txt`、`YiukDeviceAssist.iss`）。
- 构建：Go 全量 `gofmt`/`vet`/`test` 通过；Qt 本地 Release 构建 `yiuk-device-assist` / `yiuk-activity-panel` / `yiuk-mcp` 成功。
- 产物：`Release/delivery-0.2.0/YiukDeviceAssist-0.2.0-win64.zip`（35.11 MiB，sha256 `7dd4687a…594b7`）与 `setup/YiukDeviceAssist-0.2.0-setup.exe`（27.04 MiB，sha256 `ca3aa5bf…78743`）；`build-info.txt` 记录 HEAD `8ec17e8`、工作区干净。
- 冒烟：包内 28 工具 `mcp-surface` 通过；解压后隔离用户目录、PATH 不含 Qt/MinGW 启动成功（标题 0.2.0）；进程与临时目录已清理。
- OpenCV：发现本地静态安装被删，已从 Gitee 镜像恢复 4.12.0 源码并本地静态构建（core+imgproc），重新构建/打包；首次无 OpenCV 的 0.2.0 包已作废替换。Qt 5 项 CTest 全通过。
- 限制：安装器未执行安装，未做代码签名。
- 未完成：T-32/T-33/T-34、T-30 复核、T-27/38 真机复验，保留在 `todo.md`。

## 本轮 b04（2026-12-01，取消）

- 用户要求停止使用子 Agent，项目转入收尾/构建/发布；b04（T-32/T-33/T-34）未交付，相关提交为零。
- 两个 Worker 已停止，工作树恢复干净并切回 b03 分支；`work/b04/*` 分支已删除（均指向基线 `883d5a9`，无提交）。
- T-32/T-33/T-34 恢复为待办，留在 `todo.md`；没有把未完成工作写成已交付。

## 本轮 b03（2026-12-01，完成）

- 基线：`86b5708ed1cfdb2da58e816c09a4723c0635faef`；`integrate/b03` 从 main `17752c0` 切出。
- 模型：`.pi/agents/*.md` 固定 `deepseek/deepseek-v4-pro`。

| 角色 | 本轮任务 | 独立工作树 | 分支 | 最终状态 |
| --- | --- | --- | --- | --- |
| worker-a | T-31 `take_screenshot` region+scale / T-35 `save_template` auto_tighten | `E:/Yiuk_AgentRemote-worker-a` | `work/b03/worker-a` | 完成：`45b225b` + `19c5faa` |
| worker-b | T-41 设备端过期提示 / T-46 原生 `input.keys`/`input.type` | `E:/Yiuk_AgentRemote-worker-b` | `work/b03/worker-b` | 完成：`6a3d30f` |
| tester | 合并树编译 + 四包定向测试 + 四条断言 | `E:/Yiuk_AgentRemote-tester` | `test/b03/tester` | 完成：报告 `45f481b`（绑定 `36e82bc`） |
| PM | 集成、文档、todo | 主目录 / `../Yiuk_AgentRemote-integration` | `integrate/b03` | 完成：候选 `d6a3b22`，集成/报告 `45f481b` |

- 独立结论：T-31/T-35/T-41/T-46 全部通过（离线）；Qt 合并树 `yiuk-device-assist` 编译链接成功；Go 四包 build/vet/test 通过。
- 未验证：真机 region/scale 几何、真实图像 auto_tighten、真实键鼠注入与零事件、真实平台过期弹窗；剪贴板非文本时恢复为已知限制。
- 记录性观察（不阻断）：`input.keys`/`input.type` 白名单新增无专门单测；`save_template` 默认 false 响应新增 `original_region`/`tightened` 为加性字段。

## 本轮 b01（2026-12-01）

### 最终裁定（此前过程记录仅供追溯）

- **本轮完成并已合入 main：`a52fd95d588ba57efbf123d88cb03fe6b334a840`。** T24、T45及测试清理通过本轮约定门禁；不包含安装/发布、外部平台端到端或历史T27/T38真机放行。
- Tester 被测SHA：`49bed1d29c303320c291de5eb48438016f87a956`；最终报告 `fe8f59b6c43e1c89476af21b8c36b8e3e717d72d` 仅加 `b01-final-focused.md`。PM核对该报告与main的 `internal/qt-client/cmd/go.mod/go.sum` 与被测SHA完全一致，无新增生产/测试代码，故不因报告再启动一轮验收。
- 独立结果：六相关Go包单轮test通过，Qt增量构建、nativeops-test通过，受控真机5/5通过（5.85s）：mismatch零down/move/up且光标不动；matching 1 down/14 move/1 up且物理按键释放；title-only、controlled changed、unchanged语义正确；操作前标题为`Yiuk Drag Test`，空标题缺陷闭环。
- 最终减量：清理前基线0480513→最终测试49bed1d净减 **844行测试代码**，删除4份批次验收副本。两Worker曾净减866行，随后为保留精确标题/字段缺失等断言补回22行；不再把866作为最终数字。
- SKIP边界：四Qt opt-in在常规Go运行中跳过，其中本轮drag单独真机验证；其他三个question/desktop旧用例没有被drag测试替代，不声称它们通过。本轮未重复全仓build/vet/test；较早M2全量结果仅绑定其原候选。
- PM已确认无fixture/nativeops残留进程，代码/测试tree一致、diff-check干净；设备锁标记released，不删除保留记录。分支/工作树保留，不做强推或清理。


- 团队：当前主 Agent 任 PM；两个 DeepSeek Worker；一个 DeepSeek Tester。
- 分工与阶段门禁：[`../agent-tasks.md`](../agent-tasks.md)。用户已要求开始派工。
- 当前阶段：**本轮完成。Tester离线与获准真机scope通过；PM核对树一致性后合入main `a52fd95`。最终净减844行测试、删4重复文件；详见上方最终裁定。**
- 模型：三个角色 frontmatter 固定 `deepseek/deepseek-v4-pro`；本次 `pi --list-models deepseek` 已重新确认登记。PM 核对 08:51:36 三个子会话 JSONL 的 model_change 与实际 assistant 消息，均为 `deepseek/deepseek-v4-pro`；API 已实际响应，无父模型回退。
- 代码基线：`4874521642539c89e93489341681c09fa9817542`（启动前 main 干净）。已验冻结候选：`49bed1d29c303320c291de5eb48438016f87a956`；主线生产代码合入：`a52fd95d588ba57efbf123d88cb03fe6b334a840`。
- 主工作树新增控制面不属于生产候选；提交单独追溯，不改变上述代码基线。

| 角色 | 本轮任务 | 独立工作树 | 分支 | 当前状态 / 阶段 |
| --- | --- | --- | --- | --- |
| worker-a | T24 / T-CLEAN-A | `E:/Yiuk_AgentRemote-worker-a` | `work/b01/worker-a` | 完成 / 验收并主线合入，冻结 |
| worker-b | T45 R2 / T-CLEAN-B | `E:/Yiuk_AgentRemote-worker-b` | `work/b01/worker-b` | 完成 / 真机缺陷闭环，验收并主线合入，冻结 |
| tester | 清理覆盖审查 + Qt R2定向验收 | `E:/Yiuk_AgentRemote-tester` | `test/b01/tester` | 完成 / `49bed1d`通过，报告`fe8f59b`，设备已清理 |
| PM | 本轮集成交付 | `E:/Yiuk_AgentRemote-integration` | `integrate/b01` | 完成 / main合入`a52fd95`，记录与todo同步 |

派工详情（目标、文件、断言、自测、许可）：`inbox/worker-a.md`、`inbox/worker-b.md`、`inbox/tester.md` 的 `b01-*-001`。

### 已冻结版本与证据

- B 交付：`f390a3af6c92c2145386c614a6aab5d90828dd1d`，6 文件均在获准范围，`git diff --check` 干净；PM 已核对全部实际 diff 与测试文件。
- Worker B 自测上报：agenttools/mcpadapter 的 test/vet、改动文件 gofmt、新构建 MCP surface（26 工具、缺字段为空）通过；此为自测，不是 Tester 结论。Qt/真机均未验证。
- M1-T45 精确候选：`5908e3aee55446af1c116e5d289d61e2295a30d1`，包含 M0 历史与 B 交付，integration clean。Tester 按 ff-only 同步，禁止 reset。
- PM 已指出待独立核验风险：guarded drag success 未回传已解析的 `foreground_title`，与文档 change 契约可能不一致；由 Tester 独立断言裁定，不由 PM 代修。
- T45 首次 M1 的两份独立测试与 `reports/b01-m1-t45.md` 已交付并保留，后续不得削弱失败断言。
- A 交付：`64db79048f6a8ce0ac888f31ed4a5ae9abd09595`，7 文件均在获准范围，工作树 clean、diff --check 干净；PM 已核对全部生产 diff 与新增测试。owner 优先及 janitor 清理机会保留。
- Worker A 上报 gofmt/vet/build、session/core/gateway/platformclient 的 test、session/platformclient 的 race 通过；真实时间等待约 10–12s 的 harness 有调度抖动风险，由 Tester 独立评估，不靠重复成功掩盖失败。真机/Qt 未验证。
- A+B 集成暂存 `ec88278873d16b9944a73a044ccbf6a2f017b7b3` 已进一步合入 Tester 的 `cba85273e26fd01e67b922b6fc14e8f278fd33c7`（只含获准两份独立测试和 T45 报告，clean/diff-check 干净），形成 T24 M1 候选 `f88971f51843dc3675f6ce6a84539c8fb017b040`；M2 未启动。
- T45 M1 结论：**打回**，报告 `reports/b01-m1-t45.md` 绑定 `5908e3a`。独立测试 `TestPMDragGuardedChangeReportsForegroundTitle` 的 changed/unchanged 均缺操作前标题，其他列明离线断言通过；M3 未授权。失败测试保留，不删除/削弱。
- B R1：base `cba8527`，修复 `5814ea8faa6fa6147284b3e16a36712a27d8dba5` 已核对实际完整 diff，仅两获准文件；显式 change 成功路径补 `foreground_title=result.ForegroundTitle`，Worker 单测覆盖 changed/unchanged 与 legacy 无字段。独立测试/报告未改，工作树 clean、diff-check 干净。
- B 上报 R1 的原独立失败测试及两相关包 test/vet/gofmt、新构建 MCP surface 全部通过；仍只是自测，不替代 Tester 复验。PM 已合入集成暂存 `136f5574a9e8ecb3bb7278ce63aabd0cf0a06cb5`，并通知 Tester 不更改当前 T24 被测版本。
- T24 M1：报告/独立测试提交 `a6884624bb4afb945564fc60678bc4e331dea1c7`，PM 已核对实际三文件、完整报告与测试，clean/diff-check 干净；Tester 对 `f88971f` 的 A1-A5 判定离线通过，四包 test/vet 与两包 race 通过。当前证据局限：active TTL 未直接独立覆盖，NoReplay 仅检查两次显式调用仍 expired；已在下一阶段派补精确计数/状态断言，不扩张旧报告结论。
- 最新候选 `0ccf965c844d34dcb2c232c50413640d04ecb111` 已合入 A688462 的报告/测试和 B R1，integration clean。Tester 已获 ff-only 同步命令：先 T45 R1 独立复验，再同版本全量 M2（gofmt/build/vet/test/race/new MCP surface）。新补充测试提交纳入后仍需最终候选复验。
- 此阶段仅准 Tester 修改两份独立 expiry 测试并新增 `reports/b01-m1-t45-r1.md`、`reports/b01-m2.md`；不改生产/Worker测试/既有报告。无真实桌面或实际平台许可，所有 Qt opt-in SKIP 必须单列，不计真机通过。

### 大幅清理测试（用户新增要求）

- 清理前本轮新增约 2080 行测试（含真机设施，Qt R2 又增39行）；主要浪费是 Worker 与批次验收文件重复。目标显著削减，争取本轮新增部分40%–60%，不以硬指标删关键覆盖。
- 永久测试按模块归档，不再按 PM/批次另存整套。保留 git/report 的独立验收历史，迁移关键断言后删除重复文件，不靠删红用例变绿。
- B T-CLEAN-B 已派：仅 `desktop_drag_test.go`、`pm_b01_drag_acceptance_test.go`（迁独有断言后删除）、`contract_test.go`、`pm_b01_surface_acceptance_test.go`（迁后删除）。目标净减300+行；保留schema/零backend、payload兼容、错误数据、nil/false回执、前后标题、release、stale/无能力、坐标时长与surface负例。只跑两包test/vet，不Qt/Go全量。
- B 实际交付 `cfec57e362bbef888871c2329286d795de48e312`：4文件范围合规，clean/diff-check 干净；PM 已核对完整保留文件与删除映射并 ff 纳入。删除两份重复pm验收文件；四文件996行→两文件593行，净减403行（40.5%）；Worker两包test/vet/gofmt上报通过，尚未独立验收。
- 清理验收须注意：操作前/后标题由原精确相等检查改成非空检查，物理释放缺失字段与schema显式约束亦须核对，不能仅以文件减少认定覆盖不变。最终统一定向验收时恢复必要精确断言，不新增成套测试。
- A 清点完成，证实4组Worker/Tester高度重复；仅删除副本预计减约552行，不足以达到显著减量，故PM明确表驱动合并与去除跨层重复等待。
- A T-CLEAN-A 已派（base同0480513）：仅 session 的manager_test.go/pm独立expiry、platformclient的session_expiry_test.go/pm独立expiry、core/errors_session_expiry_test.go。TTL状态机归manager_test；客户端错误/Hint与无隐式重放归一套计数mock；真实janitor与四操作拒绝仍由现有gateway一条覆盖，不在client再等12秒。迁独有断言后删两份pm副本，目标净减300+行，保留安全边界。只跑三包test/vet与两包race，不全量/Qt。
- A 实际交付 `165348344556f367758168623371cdaca634b1d7`：5路径合规，clean/diff-check；PM核对完整生产零改动与三份保留测试，已merge纳入。1097→634行，净减463行，删除两pm副本；TTL/owner/终态/不抢清理/计数/Hint保留，client不再重复真实TTL等待。Worker三包test/vet、两包race通过，尚待统一独立复验。
- 合计清理：A463+B403=866行净减；清理前本轮新增测试约2116行（含Qt R2），减少约41%。最终小断言修复会据实重算，不用删覆盖凑数。
- 最终派工b01-tester-012：仅准drag/contract现有测试补少量必要精确断言（先提交后以新SHA测试），其余测试只读；六相关Go包一次test、不Go全量；已有Qt目录增量两target、nativeops-test及一次五分支真机。只新增一份final-focused报告，report-only提交用代码/测试tree一致性核对避免无穷复验循环。
- 清点建议并非最终实现：永久目录采用常规模块文件，而非原样保留更长pm超集；不清理无关历史测试，真机fixture属于不同层级暂保留以闭环真实缺陷。
- Qt R2 `d644b758ae9a59d9b4a4d87e1e8cd70f3895020b` 已核对：生产仅1行实际检查点标题，nativeops回归39行；工作树clean、diff-check干净，编译成功但未运行（设备锁归Tester）。已合入清理基线 `0480513849eb6e721645234b51659700a6166597`。真机最终复验待清理合并后一次执行。

### M3 打回与快速修复

- Tester `062f41e310038d9a027ab228ce164fc075db4808`：3 文件范围合规，工作树 clean/diff-check 干净；PM 已读完整 fixture、Go 真机测试和报告并 ff 纳入 integration/B。
- 真机只跑 change_true 单分支，真实响应 `foreground_verified=true, changed=true, after=Secondary, foreground_title="", released=true`，复现空标题，**打回**。mismatch零事件、matching计数、unchanged分支均未运行，不当通过。进程已由Tester清理，PM确认无fixture残留。
- R2：B 仅在 Qt wrapper checked+expectChange 成功分支返回 actualTitle，并补 dispatcher 无输入回归；不重建全套、不重跑Go，不占用设备。
- Tester 测试修订：matching传真实title；changed显式arm-switch；补unchanged；物理button-up、cursor恢复、窗口避让和子测试错误归属。只改已建fixture/Go测试和新notes，准备完成即交，不再次扩建设施。修复合并后复用build-b01-m3增量构建、一次定向测试。
- PM注意：原change_true未显式arm-switch，因此旧证据只证明空标题，不宣称已控制验证完整change矩阵。
- Tester 修订 `de36b79ac83b7b3cebc9f76dd94f691561a1e0f9`：PM 核对三文件完整 diff、报告，clean/diff-check 干净，已 ff 纳入。受控switch、matching title、unchanged、物理button-up、cursor恢复、窗口避让和子测试错误归属已实现；未运行新输入，仅上报vet/增量fixture构建成功。
- 新notes澄清旧M2默认未启用Qt不等于无SKIP；时间边界注意：原0ccf965的M2当时仅三个既有Qt opt-in，第四个drag测试是后续062f41e新增，不能反推它当时已被跳过。准备提交不代表M3通过。

### 时效调整（用户反馈“测试太慢了”）

- PM 已通过 steer 收紧正在执行的 M3：停止扩用例/复杂设施，不重跑已绿 Go 全量门禁；在自然安全检查点尽快交回实际进度。
- 若 fixture 已可运行，仅优先一次最短真实 matching+change 请求核验空标题；复现即交失败证据，不等全部分支。未可运行则保存进度并报告具体阻塞，不继续无限造设施。
- 先保证鼠标释放与自有进程清理；未做的剩余 M3 项明确未验证，不能用缩范围替代放行。
- 目前尚未收到本次加急后的实际执行结果，不预报通过或完成时间。

### 最新离线交付与真机派工

- Tester 提交 `1e380c0aa49285e27333c8c1222ca18243816c6f`，仅两报告与两独立 expiry 测试增强，工作树 clean、diff-check 干净；PM 核对新增 active边界、owner优先、mock精确帧计数与INVALID_SESSION_STATE Hint测试，已 ff 纳入。
- T45 R1 的原失败断言已由 Tester 独立闭环，Go 全量 build/vet/test/race 和新构建 surface 通过；报告绑定 `0ccf965`，补强测试包含在执行工作树内。新增提交后的最终版本仍需复验。
- 报告有准确性问题：非verbose go test 无法证明“无SKIP”，现有三个 Qt opt-in 在无env时会跳过；已要求明确记录这些未启用用例，且把“未授权”更正为用户已授权、待执行，不改既有实际测试结果。
- M3 派工 `b01-tester-009`：真实 MainWindow/native dispatcher/SendInput + Go Core(localbridge)，独立fixture计数零down/匹配drag/前台change与非空标题。优先确认 Qt 成功信封空标题风险；如复现则保留证据打回，不让 Tester 改生产。
- M3 可写：`qt-client/tests/userquestion_interop.cpp` 仅新增 `--drag` fixture、`internal/platformclient/pm_b01_drag_qt_test.go`、`reports/b01-m3-t45.md`、M2报告准确性更正。构建仅当前Tester树 `build-b01-m3` 的 yiuk-question-interop，不用旧exe，不操作无关应用。输入未完成不报通过。

### 范围 / 集成约束

- A：Authorize 识别已 expired 状态；保持 owner 优先与 janitor 清理；SESSION_EXPIRED 提示重申请。T-44/T-41/T-26 不自动连做。
- B：drag 参数与回执接线；独占 catalog 的 Drag 条目、surface 的 drag 字段和文档 drag 小节；不改 Qt，不重构其他工具。
- Tester：M0 初版 `a719b6bdec14708f905b71c01e19f31a9226a172` 与修订 `7dde7eb4bc940fe010bfa1b97b86e018540546bb` 均仅改报告，测试分支干净；PM 核对 5 项修正实际 diff 后已 ff 纳入 integration。M0 计划确认完成，不代表任何代码用例通过。任一完整 Worker SHA 到达即可 M1；测试树可在干净状态 ff 到包含该报告历史的候选，不 reset 丢提交；报告/补充测试合入新候选后复验。
- 用户已明确授权本轮真机测试（“tester有点久了，可以真机测试”）。PM 限定为本机受控 fixture/临时 bridge 的 T45 zero-down、匹配拖动、前台变化测试；不安装/提权/操作无关应用。已登记 `locks/device-session.lock` 并正式派 M3 给 Tester 独占，当前尚无真机执行结果，M4 暂不放行。
- PM 真机准备时发现 Qt 真正 handler（platformevents.cpp input.drag）成功信封不含 foreground_title，nativeops.cpp 成功 wrapper 也未补；Go R1 的 mock 可能掩盖空标题。已通知 Tester 将此列为 M3 重点，未擅自改生产或宣布缺陷通过。
- T-22/T-23 按 todo 明确暂不做；其他视觉/窗口增强保留后续批次，不抢占本轮。

## 历史任务快照（保留追溯，不代表本轮角色已启动）

下列状态来自旧协作轮次，可能与最新 `todo.md` 不一致；PM 派发前须核对提交和验收记录，不能把旧“进行中”当作当前有活跃 Agent。

| 任务 | 内容 | owner | 状态 | commit | next / 备注 |
| --- | --- | --- | --- | --- | --- |
| T-42 | 视觉：`source`/`requested_source` 语义 | worker-vision | 待验收 | `a9444a6` | Tester 复验 3 条断言 |
| T-43 | 视觉：`NOT_FOUND` 附 `nearby_names`/`nearby_text` | worker-vision | 待验收 | `a9444a6` | 与 T-42 同一提交 |
| T-27/T-38 | 输入：前台断言 + `expect_*` | worker-input | 待验收 | `a2be3d5` | 真机：不匹配时"一个键都不发" |
| T-24 | 会话：过期返回 `SESSION_EXPIRED` | worker-session | 进行中 | — | 方案 A/B 先给依据 |
| T-44 | 会话：重连后所有权恢复 / `SESSION_ORPHANED` | worker-session | 已派发 | — | 依赖 T-24 结论 |
| T-41 | 会话：设备端过期提示 | worker-session | 待办 | — | 等 T-24 |
| T-26 | 上传：`overwrite` 偶发失败 | worker-session | 待办 | — | 20 次覆盖用例 |
| T-39 | 工具面契约测试 + `cmd/mcp-surface` | worker-vision | 完成 | `185ff5b` | — |
| T-C1…C4 | 精简（删脚本 / 泛型 / 拆文件） | 待定 | 待办 | — | **等 T-42/T-43 合入** |
| T-29/T-40 | E2E + 真机 runbook | tester | 待办 | — | 先出手工检查表 |

## 共享资源与待确认

- 本轮持久工作树及模型预检已完成；后续发现模型 unavailable/fallback 仍须停止。真机授权及 M3 执行指令已送达；`device-session.lock` owner=Tester，仅限受控本机 fixture。主机已有 yiuk-mcp 进程不动，无远程设备列表；不连接外部平台。Qt 只在 Tester 的 `build-b01-m3` 新构建，不共享主树 build-ci/build-qt。
- 独立工作树采用独立 Qt 构建目录。确需共享构建或真机时，由 PM 在**主工作树**登记 `locks/`；真机须先获用户许可。锁超时先核实，不自动抢占。
- 历史 T-42/T-27 的真机验收状态需读报告复核，不因代码已提交就标记验收完成。

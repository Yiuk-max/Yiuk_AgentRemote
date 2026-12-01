# 任务看板

> **唯一写者：项目经理（PM / Conductor）**。Worker / Tester 通过子任务结果或各自 outbox 上报，不直接改本表。
> 状态取值：待办 / 已派发 / 进行中 / 待验收 / 完成 / 打回 / 阻塞。规则见 [protocol.md](protocol.md)。

## 本轮组织准备

- 团队：当前主 Agent 任 PM；两个 DeepSeek Worker；一个 DeepSeek Tester。
- 分工与阶段门禁：[`../agent-tasks.md`](../agent-tasks.md)。
- 当前阶段：**角色文档准备；尚未启动子 Agent、创建本轮分支/工作树或运行测试**。
- DeepSeek 模型：`deepseek/deepseek-v4-pro`，已在 `.pi/agents/worker-a.md`、`worker-b.md`、`tester.md` 的 frontmatter 固定；本机列表已核实，API 连通性与 `/agents` 实际解析待启动时验证。
- 本轮基线 / 候选 / 主线合入 SHA：未冻结 / 未生成 / 未合入。

| 角色 | 建议首轮任务（未派发） | 分支模板 | 当前状态 |
| --- | --- | --- | --- |
| worker-a | T-24 会话过期错误明确化 | `work/<batch>/worker-a` | 待办 |
| worker-b | T-45 drag 前台断言参数接线 | `work/<batch>/worker-b` | 待办 |
| tester | M0 检查表 → M1 单任务 → M2 集成回归 | `test/<batch>/tester` | 待办 |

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

- 本轮启动前检查 `/agents` 模型解析、冻结基线并创建独立工作树；当前不执行开发。发现模型 unavailable/fallback 时停止，不接受继承父模型继续运行。
- 独立工作树采用独立 Qt 构建目录。确需共享构建或真机时，由 PM 在**主工作树**登记 `locks/`；真机须先获用户许可。锁超时先核实，不自动抢占。
- 历史 T-42/T-27 的真机验收状态需读报告复核，不因代码已提交就标记验收完成。

# 任务看板

> **唯一写者：指挥**。其他角色只能往 `inbox/<收件人>.md` 追加消息，不要直接改本表。
> 状态取值：待办 / 已派发 / 进行中 / 待验收 / 完成 / 打回 / 阻塞。规则见 [protocol.md](protocol.md)。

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

## 当前唯一阻塞

- `qt-client/build-qt` 与真机都只有一个：Tester 验 T-42/T-27 之前，先看 `locks/` 有没有人持有。

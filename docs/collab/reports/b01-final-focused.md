# b01 最终聚焦验收（T-CLEAN + T45 R2 M3）

- 候选（sync 前）：`a1221b8169d7695cc46a85d0f826ed2d12c4c716`
- 测试修订 SHA：`49bed1d29c303320c291de5eb48438016f87a956`（仅 desktop_drag_test.go / contract_test.go 断言收紧）
- 被测冻结候选（代码/测试树）：`49bed1d`（下述验证均运行于该 SHA）
- 结论：**离线通过 + 真机通过（限获准 scope）**，不自合 main、不自宣 M4

---

## 1. 清理覆盖审查（迁移映射）

- 4 个 Tester 独立 `pm_b01_*_acceptance_test.go` 已删除，其断言已并入 Worker 测试：
  - drag → `desktop_drag_test.go`（catalog 拒绝/trim 转发/失败封闭/ChangeResult/mismatch 透传/title-only/release 不被绕过/legacy 无 guard/畸形/陈旧截图 均在）
  - surface → `contract_test.go`
  - 会话过期 → `manager_test.go`、`errors_session_expiry_test.go`、`session_expiry_test.go`
- 关键语义保留：wrong-owner 优先、Expire 不抢先终态化、change 回执 nil/false/true 区分、release 保证、surface 缺字段检测、工具数 26。
- 行数核算：PM 记录 B `cfec57e` 净减 403、A `1653483` 净减 463，合计 **-866**；本次 ff 合并 `de36b79..a1221b8` 实测 477+/1303- = 净 -826（含 B Qt 修复 +1、`nativeops_test.cpp` +39 的增量）。

---

## 2. 断言收紧（本次 test-fix，约 20 行）

1. `TestDragGuardChangeResult`：`foreground_title` 精确 = `记事本`，`foreground_after` = 该 case 预期（unchanged→`记事本`，changed→`无标题 - 记事本`），不再只非空。
2. `TestDragGuardReleaseNotBypassed`：表驱动含 `released false` 与 `released missing` 两例。
3. catalog 类型/非空/长度：`TestDragGuardRejectedAtCatalog` 已覆盖 blank/overlong/type，未另写。
4. surface：`contract_test.go` 显式确认硬编码 `ExpectedToolSurface` 的 drag `RequiredFields` 含两 guard（不只广告面）。

---

## 3. 验证命令与实际结果

| 命令 | 退出/结果 |
| --- | --- |
| `gofmt -l` 改动两文件 | 空 |
| `go test -count=1 ./internal/agenttools ./internal/mcpadapter ./internal/platform/session ./internal/platform/core ./internal/platform/gateway ./internal/platformclient`（清空 Qt opt-in） | 6×ok（gateway 28.2s 真实 10s 过期等待；platformclient 9.3s，Qt 真机项 SKIP） |
| `go test -race` session/platformclient | 未重复（清理 Worker 已 race 通过，本轮无并发代码变更） |
| `cmake --build qt-client/build-b01-m3 --target yiuk-question-interop yiuk-nativeops-test --parallel 4` | exit 0（增量，未重配） |
| `./yiuk-nativeops-test.exe`（含抓屏，用户已授权） | `NATIVEOPS OK`（含 `foreground_title equals the check-point title, not a post-hoc value`） |
| `YIUK_DRAG_QT_EXE=<abs exe> go test -count=1 -run '^TestDragAgainstRealClient$' -v ./internal/platformclient` | 5/5 PASS（5.85s） |

### 真机 5 分支逐项实际值

| 分支 | 实际 |
| --- | --- |
| mismatch_zero_input | down=0 move=0 up=0，光标未动，`FOREGROUND_MISMATCH` `sent=false` |
| matching_drag_releases | down=1 move=14 up=1，`released=true`，`lbutton_down=false`（物理抬起） |
| change_false_title_guard | `verified=true`，无 `foreground_changed/after` |
| change_true_changed | `foreground_title="Yiuk Drag Test"`、`foreground_after="Secondary"`、`foreground_changed=true`、`verified=true`、`released=true` |
| change_true_unchanged | `foreground_title="Yiuk Drag Test"`、`foreground_changed=false`、`verified=false` |

- 关键：`foreground_title` 真机非空且 == 操作前标题（B `nativeops.cpp` +1 行修复生效），旧空标题缺陷已闭环。

---

## 4. SKIP / 未验证 / 清理

- SKIP：本轮 Go 单测清空 Qt opt-in，`desktop_qt_test`/`question_qt_test`/`question_local_qt_test`/`drag_qt_test` 真机项不参与 Go 全量（真机项由下方 5 分支单独跑）。
- 未验证：未跑全仓 `go test ./...` / build / vet（本轮范围限定 6 包）；未做视觉目视（DeepSeek 不支持图片，鼠标计数为文本证据）。
- 清理：无残留 `yiuk-question-interop`/`yiuk-nativeops-test` 进程；鼠标已抬起（`lbutton_down=false`），cursor 经 `restore-cursor` 恢复；自有会话/进程已关闭。

---

## 5. 说明

- 报告提交后 SHA 变化，但**代码/测试树与被测候选 `49bed1d` 完全相同**（本报告为 report-only，不引入新代码/测试），避免报告→候选无限循环；PM 核对 tree 一致性处理。
- 结论仅针对本候选与获准 scope；不修 production、不自合 main。

# b01 / M3 测试修订说明（本轮仅测试准备，非 M3 通过）

- 候选绑定：`062f41e310038d9a027ab228ce164fc075db4808`（本轮测试修订的 base）
- 结论：**测试准备（未运行真机输入）**；不声明 M3 通过。

---

## 1. 对 b01-m2.md 表述的澄清（不修改旧报告事实）

- b01-m2.md 写「无失败、无 SKIP」不准确：`go test -count=1 ./...` 在未设置 opt-in 环境变量时，下列 4 个真机 opt-in 测试是 `t.Skip`，并非真正「无 SKIP」：
  - `internal/platformclient/desktop_qt_test.go`（`YIUK_DESKTOP_QT_EXE`）
  - `internal/platformclient/question_qt_test.go` / `question_local_qt_test.go`
  - `internal/platformclient/pm_b01_drag_qt_test.go`（`YIUK_DRAG_QT_EXE`）
  - 即：M2 全量绿是在**默认未启用真机**的前提下；真机项当时并未运行，`SKIP` 不等于通过。
- b01-m2.md 的「M3 未授权」表述已过时：用户已明确授权本机受控 fixture 的真机测试（限 title mismatch / 匹配拖动 / change 语义，不安装/提权/无关应用）。本说明据此澄清，不回头改 b01-m2.md 的历史结论。

---

## 2. 本轮测试修订内容（只改测试设施，不改 production）

1. `change_true` 分支改为显式发 `arm-switch`，使前台切换受控（证明 `foreground_changed=true` 由 fixture 控制产生，而非窗口重叠抢焦点）。
2. `matching_drag_releases` 补传 `expect_window_title: "Yiuk Drag Test"`，使其成为**带匹配标题的 guarded** 拖动（不再是无 guard）。
3. 新增 `change_true_unchanged` 分支：`expect_foreground_change=true` 且前台实际不变 → `verified=false` / `foreground_changed=false` 路径。
4. fixture `status` 增加 `GetAsyncKeyState(VK_LBUTTON)` 物理按键抬起证据（`lbutton_down`）；cleanup 先 `restore-cursor` 恢复 fixture 启动前光标，再 `quit`。
5. 两个自有窗口显式分开放置（primary 160,140 / secondary 860,140），避免 secondary 挡住拖动区域；保留前台安全检查（非自有前台即 Fatal，不 SKIP）。
6. 辅助函数绑定子测试 `*testing.T`，避免某分支 Fatal 打断整个矩阵。
7. 临时 bridge token 不写日志；cleanup 关闭自有会话与进程（`restore-cursor` + `quit` + Kill）。

---

## 3. 待办（等 B 新候选后一次运行）

- B 修复 `nativeops.cpp`（`withForegroundExpectation` 成功分支补 `foreground_title`）与 `nativeops_test.cpp` 交付后：
  - 仅 incremental build `yiuk-question-interop` / `yiuk-nativeops-test`（无需重新 configure，已 55/55）。
  - 跑一次 `TestDragAgainstRealClient` 的 5 个短分支（mismatch / matching / change_false / change_true_changed / change_true_unchanged）。
- 本轮不运行输入，设备锁继续预留。

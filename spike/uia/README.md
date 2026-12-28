# UIA `find_element` spike

用于测量 UIA 文本定位和元素操作的脚本与 fixture，不是产品实现。

- `UiaProbe.ps1`：测量窗口树规模、查询耗时与 `FromPoint` 命中。
- `Run-Spike.ps1`：驱动场景并汇总 `out/summary.tsv`。
- `Pattern-Smoke.ps1`：验证 `InvokePattern` / `ValuePattern` 操作。
- `scenarios.json`、`fixture.html`、`make-fixture.js`：场景与测试页面。
- `Open-Fixture.ps1`、`add-bom.js`：打开 fixture、为 `.ps1` 补 UTF-8 BOM。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Run-Spike.ps1 -ActivateMode foreground
```

需要 Windows 交互式桌面会话，脚本只读（`Pattern-Smoke.ps1` 会在 fixture 页点击一个无副作用按钮），不会杀用户进程。注意：

- 无 BOM 的非 ASCII `.ps1` 会被 PowerShell 5.1 按 ANSI 解码，修改后运行 `node add-bom.js`。
- `enumerate` 模式必须带 `ControlType` 过滤，避免全树遍历。

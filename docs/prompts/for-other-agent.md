# 交给额外 agent 的提示词（复制整段）

> 任务线：`todo.md` 27 → 38。文件归属见 [`../agent-tasks.md`](../agent-tasks.md) §2。

```text
你在 E:/Yiuk_AgentRemote 工作。这是一个远程协助项目：Go 写平台与 MCP 适配层，
Qt 客户端跑在设备端执行原生按键/抓屏/视觉操作，agent 通过这些工具操控远端设备。

## 背景（真实事故，不是假设）

2026-11-30 真机测试中：一次键盘快捷键没生效（目标窗口没拿到焦点），紧接着
type_text 把 "https://www.bilibili.com" 打进了当时的前台窗口——那是一台无关的
终端窗口，并且回车提交了。根因：press_keys / type_text 直接向"当时的前台窗口"
投递按键，从不校验目标是不是调用方以为的那个窗口。

同时 click 也有同类问题：点击会落到错误窗口上，而返回值看不出来点错了。

## 你的任务（按顺序做，先 27 再 38）

### 27. press_keys / type_text 的前台断言

1. 新增可选参数 expect_window_title（字符串，子串匹配，大小写不敏感）：
   - 前台窗口标题不匹配 → **一个按键事件都不发**，返回新错误码 FOREGROUND_MISMATCH，
     data 里带 foreground_title 和期望值；
   - 不传该参数 → 保持现有行为（不要强制校验，否则现有调用全挂）。
2. 三个工具（press_keys / type_text / click 的 handler）的返回结果里必须带
   foreground_title（现在部分有，统一成必有字段）。
3. Qt 侧实现位置：qt-client/src/input/inputcontroller.cpp 已有 foregroundTitle()，
   复用它，不要新写一套 Win32 取标题的代码。

### 38. click / click_target 的期望校验

1. click 增加两个可选参数：
   - expect_window_title：点击前前台不匹配 → 不点，FOREGROUND_MISMATCH；
   - expect_foreground_change（bool，默认 false）：点击后前台没变化 →
     仍是 ok:true，但 data 里 changed:false / verified:false 并附 foreground_title。
2. click_target 同样两个参数，加在"已定位、尚未发 down 事件"的位置——
   注意它是一笔事务：定位用的那一帧就是点击坐标基准，不许为了校验重抓一帧。
3. schema 写到 internal/agenttools/catalog.go（描述里写清"不传=不校验"），
   语义同步到 docs/mcp-tools.md 的「输入只发给前台窗口」那一段。

## 红线（不许破坏的契约）

- pick=unique 的歧义判据（同位置近似并列得分差 < 0.03）、threshold 默认 0.88 不许放宽。
- NOT_FOUND / AMBIGUOUS_TARGET 的 click_target 调用"一个 down 事件都不发"。
- 不要把输入/视觉退回 PowerShell 脚本路径；原生通道是唯一实现。
- foreground_title 只回报窗口标题，不回报窗口内容（隐私）。
- 不要碰 qt-client/src/vision/*、internal/agenttools/desktop_vision.go、
  desktop_screenshot.go、desktop_template.go（视觉线由本 agent 负责，并行进行中）。

## 验收

```bash
gofmt -l internal cmd            # 必须为空
go vet ./... && go build ./... && go test -count=1 ./...
cmake --build qt-client/build-qt
qt-client/build-qt/yiuk-input-test.exe
```

- 单测：不匹配时"不发按键"能被断言（现有 fake backend / input fixture 都能用）。
- 若你有 yiuk MCP 工具，真机自测：
  click(x,y, expect_window_title="不存在") → FOREGROUND_MISMATCH 且鼠标没动；
  type_text("x", expect_window_title="不存在") → 同样不发按键。
- 若无法真机，明确写"未做真机验证"及原因（真机复验由本 agent 的 M4 负责）。

## 交付

一条线一次提交（中文），提交信息格式见 docs/agent-tasks.md §4。汇报里写清：
改了哪些文件、对应 todo 编号、单测/真机各自验证了什么、没验证什么、
以及发现的新问题（写进 todo.md，不要静默留着）。
```

## 附：做完这条线之后的下一顺位

如果还有余力，接 `todo.md` 24 → 44（会话过期码、重连后会话所有权）。
那条线动 `internal/platformclient/*` 与 `internal/platform/core/handler*.go`，
与当前任何在改的文件都不重叠，但**开始前先在本文件里回一句**，避免与本 agent 撞车。

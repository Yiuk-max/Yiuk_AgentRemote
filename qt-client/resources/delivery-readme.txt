Yiuk Device Assist — Windows x64 绿色版
======================================

使用
----
1. 将整个 ZIP 解压到一个可写目录，不要直接在压缩包内运行。
2. 双击 yiuk-device-assist.exe；无需预装 Qt、Go 或 MinGW。
3. 客户端设置页默认已填好服务器地址 103.185.248.64:29564（玩家密码已内置，
   不需要填写；也可以直接粘贴网站 URL，点「恢复默认」可还原默认设置）。
   按提示信任服务器证书后，将设备码和临时密码仅交给可信的协助者。
   设备码不是凭据，临时密码才是凭据。
4. 操作者使用标准 MCP stdio：
   {"mcpServers":{"yiuk":{"command":"C:/你的解压目录/yiuk-mcp.exe","args":[]}}}
   也可以直接复制客户端「设置 → Agent 集成」生成的配置，并让 AI 先阅读同目录下的 AGENTS.md（操作规则），
   再阅读 AGENT_GUIDE.md（完整接入与工具说明）。
5. 本地模式（跳过会话审批）：在客户端「设置 → 平台服务」点击「切换到本地模式」，
   会自动切到 127.0.0.1:29564（明文）并拉起随包附带的本机后端（dev-redis / platform-core / platform-gateway），
   或手动运行 start-local-platform.ps1。重启后连接、会话、路由均清空。

窗口、会话与浏览器操作（0.2.8）
----------------
远程使用新工具需同步更新 Go 平台 core、操作者 yiuk-mcp 和设备端客户端。
先用 list_windows 获取窗口句柄和进程号，inspect_window 默认只读控件，
screenshot=true 可附带编号窗口图；按编号用 act_on_element 或 run_steps。
Chromium 页面可通过 CDP 读取网页弹窗与输入控件；连接 CDP 后，最小化窗口也可执行网页操作和滚动。
MCP 重载后可恢复本人会话；scroll 可向指定窗口滚动；window_action 支持位置、尺寸及最小化/最大化/还原。
窗口图不是桌面点击坐标基准。结果不确定时先观察，不要自动再次提交。
「软件交互规则」可手动输入 exe 文件名（如 msedge.exe）为单个软件选择交互方式；无需挑选正在运行的应用。

数据与安全
----------
配置、身份、截图、模板等运行数据优先保存在程序旁的 data 目录。
目录不可写时回退到 %LOCALAPPDATA%\Yiuk\DeviceAssist。
首次运行可能复制旧用户目录里的身份和配置；本包不预置任何凭据。
删除程序前请备份 data；不要把自己使用过的 data 目录转发给别人。
客户端以当前用户权限运行，不会自动提升权限。
关闭窗口可能仍在托盘常驻，请从托盘退出结束程序。

文件
----
yiuk-device-assist.exe   设备端客户端
yiuk-activity-panel.exe  只读活动面板
yiuk-mcp.exe             操作者 MCP 适配器
dev-redis.exe            本机模式内存路由服务
platform-core.exe        本机模式平台业务进程
platform-gateway.exe     本机模式平台接入网关
configs/platform.local.yaml  本机模式平台配置（127.0.0.1:29564，auto_approve=true）
start-local-platform.ps1 手动拉起本机模式后端三进程的脚本
AGENTS.md                供 AI Agent 阅读的操作规则（键鼠授权、耗时上限、文件中转）
AGENT_GUIDE.md           供 AI Agent 阅读的接入与工具使用文档
licenses/                第三方许可与源代码地址
build-info.txt           构建与文件校验信息

限制
----
支持 Windows 10/11 x64；本包未做代码签名。
需要 Windows 桌面会话。OCR 依赖系统安装的语言包。
多屏/混合 DPI 与 Qt/WPF UIA 坐标仍有已知限制。
平台联机协议有既有验收记录，但本次打包未重新进行平台端到端验收。
Qt 运行库版本和源代码状态见 build-info.txt。
本机冒烟与 CI 验证记录见项目 docs/handoff.md；请勿将单项通过视为完整端到端验收。

项目：https://github.com/Yiuk-max/Yiuk_AgentRemote

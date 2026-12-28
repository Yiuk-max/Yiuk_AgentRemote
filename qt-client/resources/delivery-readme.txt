Yiuk Device Assist —— 一个面向 Agent 的远控软件
================================================

一、快速认识软件里的东西（给普通用户看）
----------------------------------------
1. 解压后再打开：把整个压缩包解压到电脑里一个普通的文件夹，不要直接在压缩包里双击运行。
2. 哪个是主软件？
   - yiuk-device-assist.exe：这就是主软件，平时只要双击它打开就行。
3. 哪个是悬浮 Dock（状态小黑条）？
   - yiuk-activity-panel.exe：这是桌面上的悬浮状态栏，有人连上你的电脑时会自动出现，平时不需要你手动去点。
   - 默认出现在屏幕顶部中间，按住就能拖动，不会滑出屏幕外面；下次打开会记住位置，右键可以重置回顶部居中或关闭。
   - 上面会滚动显示对方正在做什么；如果超过 30 秒没操作会显示 thinking...；想立刻断开时点右边的小方块按钮就行；会话结束后 20 秒会自动收起关闭。
4. 文件夹里其他程序是什么？
   - 其他几个程序都是软件自带的配套小组件，用来帮主软件正常运行或让 AI 助手连接，普通用户不需要自己去双击它们，也不要单独删除或挪走。
5. 怎么让别人或 AI 连上？
   - 打开主软件后，把主页上的「设备码」发给对方；如果只发设备码，对方连接时会在你电脑上弹窗等你点「批准」；如果把「临时密码」也一起发给对方，对方就能直接连上不用再点批准。
   - 关掉主窗口后软件不会真的退出，而是缩在桌面右下角托盘里继续待命；双击托盘图标可以重新打开，右键点「退出」才会彻底关闭。
6. 重要提醒
   - 程序旁边的 data 文件夹里存着你的本机记录和身份信息，千万不要把带有个人使用记录的 data 文件夹发给别人。
   - 如果想让你的 AI 助手学会控制这台电脑，打开主软件 →「使用文档」→ 点「复制安装提示词」，直接发给 AI 助手就可以了。


二、给 AI 助手的配置说明（MCP 接入，含技术细节）
------------------------------------------------
如果你是 AI Agent，请按以下说明完成接入与配置：

1. 阅读文档（必读）
   - AGENTS.md：操作规则与安全约束，必须优先阅读并遵守。
   - AGENT_GUIDE.md：完整接入流程、工具目录、参数说明与错误处理。

2. 注册 MCP Server（标准 stdio）
   - 可执行文件：yiuk-mcp.exe（必须保持在软件安装目录内，不要复制或移动到其他路径）。
   - 配置示例（请按当前 Agent 实际支持的注册方式写入，不要盲目覆盖其他配置）：
     {"mcpServers":{"yiuk":{"command":"C:/你的安装目录/yiuk-mcp.exe","args":[]}}}

3. 连接配置与运行模式
   - 客户端自动维护 platform-client.json（优先位于 <安装目录>/data/platform-client.json，目录不可写时回退 %LOCALAPPDATA%\Yiuk\DeviceAssist\platform-client.json）。
   - 文件内包含平台地址 address、TLS/明文（allow_plaintext）及证书固定配置（pinned_cert_sha256 / tls_ca）；玩家密码已在客户端与 MCP 内置，无需填写。
   - 远程模式（默认）：连接 103.185.248.64:29564（TLS），无有效临时密码需等待本机审批弹窗。
   - 本地模式：在客户端「设置 → 平台服务」切换后自动连接 127.0.0.1:29564（明文，auto_approve=true），并拉起随包附带的 dev-redis.exe / platform-core.exe / platform-gateway.exe（也可通过 start-local-platform.ps1 手动启动）。本地模式下无密码的 request_connection 自动批准，ask_user 仍会弹窗向人提问。
   - 请勿擅自修改 platform-client.json 中的平台地址、凭据或 TLS 安全选项，也不要外泄包含 identity.json 的 data 目录。

4. 目录文件清单
   yiuk-device-assist.exe      设备端主客户端（GUI，常驻托盘）
   yiuk-activity-panel.exe     悬浮 Dock 活动状态栏（由主客户端自动拉起）
   yiuk-mcp.exe                操作者 MCP stdio 适配器
   dev-redis.exe               本地模式内存路由服务
   platform-core.exe           本地模式平台业务服务
   platform-gateway.exe        本地模式平台接入网关
   configs/platform.local.yaml 本地模式平台配置（127.0.0.1:29564，auto_approve=true）
   start-local-platform.ps1    手动拉起本地模式后端三进程的脚本
   AGENTS.md                   供 AI Agent 阅读的操作规则
   AGENT_GUIDE.md              供 AI Agent 阅读的接入与工具使用文档
   README.txt                  本说明文件
   licenses/                   第三方许可与源代码地址
   build-info.txt              构建版本、Qt 运行库与 SHA256 校验信息

5. 环境限制
   - 仅支持 Windows 10/11 x64，当前未做代码签名。
   - 客户端以当前用户权限运行，不会自动提权，无法操控提权窗口（如任务管理器、UAC）。
   - 需要交互式桌面会话；OCR 依赖系统已安装的语言包；多屏/混合 DPI 下部分 Qt/WPF UIA 坐标可能存在偏差。

项目地址：https://github.com/Yiuk-max/Yiuk_AgentRemote

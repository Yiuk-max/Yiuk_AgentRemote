Yiuk Device Assist — Windows x64 绿色版
======================================

使用
----
1. 将整个 ZIP 解压到可写目录，不要直接在压缩包内运行。
2. 双击 yiuk-device-assist.exe；无需预装 Qt、Go 或 MinGW。
3. 客户端设置页默认填入服务器地址 103.185.248.64:29564（玩家密码已内置，无需填写）；
   可直接粘贴网站 URL，点「恢复默认」还原默认设置。
   按提示信任服务器证书后，将设备码和临时密码仅交给可信协助者。
   设备码不是凭据，临时密码才是凭据。
4. 操作者使用标准 MCP stdio，yiuk-mcp.exe 保持在软件安装目录：
   {"mcpServers":{"yiuk":{"command":"C:/你的解压目录/yiuk-mcp.exe","args":[]}}}
   也可复制客户端「设置 → Agent 集成」生成的配置。请让 AI 先阅读同目录的
   AGENTS.md（操作规则），再阅读 AGENT_GUIDE.md（完整接入与工具说明）。
5. 本地模式（跳过会话审批）：在客户端「设置 → 平台服务」切换到本地模式，自动连接
   127.0.0.1:29564（明文）并拉起随包附带的 dev-redis / platform-core / platform-gateway，
   或手动运行 start-local-platform.ps1。重启后连接、会话、路由均清空。

数据与安全
----------
配置、身份、截图、模板等运行数据优先保存在程序旁的 data 目录。
目录不可写时回退到 %LOCALAPPDATA%\Yiuk\DeviceAssist。
本包不预置任何凭据；删除程序前请备份 data，不要转发使用过的 data 目录。
客户端以当前用户权限运行，不会自动提权。关闭窗口可能仍在托盘常驻，请从托盘退出。
当前版本不读取或迁移旧版配置目录和旧版 local-api.json。

文件
----
yiuk-device-assist.exe      设备端客户端
yiuk-activity-panel.exe     只读活动面板
yiuk-mcp.exe                操作者 MCP 适配器
dev-redis.exe               本机模式内存路由服务
platform-core.exe           本机模式平台业务进程
platform-gateway.exe        本机模式平台接入网关
configs/platform.local.yaml 本机模式平台配置（127.0.0.1:29564，auto_approve=true）
start-local-platform.ps1    手动拉起本机模式后端三进程的脚本
AGENTS.md                   供 AI Agent 阅读的操作规则
AGENT_GUIDE.md              供 AI Agent 阅读的接入与工具使用文档
licenses/                   第三方许可与源代码地址
build-info.txt              构建与文件校验信息

限制
----
支持 Windows 10/11 x64；本包未做代码签名。
需要 Windows 桌面会话；OCR 依赖系统安装的语言包。
多屏/混合 DPI 与部分 Qt/WPF UIA 坐标仍有已知限制。
平台联机与本地模式功能请以实际发布批次验收为准。
Qt 运行库版本和源代码状态见 build-info.txt。

项目：https://github.com/Yiuk-max/Yiuk_AgentRemote

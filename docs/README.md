# 项目文档

本文只保留当前实现相关的架构、约束、构建和已知限制。工具 schema 的唯一事实源是 [`internal/agenttools/catalog.go`](../internal/agenttools/catalog.go)，工具面契约见 [`internal/mcpadapter/surface.go`](../internal/mcpadapter/surface.go)。

## 架构

```text
操作者侧 (yiuk-mcp stdio / platformclient)
        │ WSS（TLS 1.2+ / 证书指纹固定）
        ▼
Go 平台：gateway（连接与路由） ⇄ core（业务与内存状态）
        ▲
        │ WSS
设备端（Yiuk Qt Client，Windows）
```

- `platform-gateway`：维护连接表，转发原始帧，将连接路由写入 Redis。
- `platform-core`：认证、设备、会话、命令、文件传输、询问、截图推流缓存；状态全内存。
- `yiuk-mcp`：MCP stdio 操作者客户端，读取 `platform-client.json` 连接平台并暴露工具。
- Qt 客户端：设备注册、会话审批、活动面板、PowerShell 执行、文件传输、原生桌面操作；不再保留本机 HTTP 桥或旧客户端脚本回退。

## 核心约束

1. **设备码 ≠ 凭据**：`device_id` 仅用于寻址；所有权由 32 字符 `temporary_password` 证明。密码只存 salt + SHA-256，客户端用 DPAPI 保存。
2. **批准即全权**：带对临时密码直接批准，否则设备端审批。`requested` / `pending_approval` / 终态会话不能执行操作；批准后拥有命令、读文件、写文件全部能力。
3. **`request_id` 幂等、断线不重放**：结果不确定返回 `result_unknown`，不能当失败自动重试；`correlation_id` 仅用于请求-响应配对。
4. **服务端状态纯内存**：重启后连接、设备、会话、任务和路由全部丢失；敏感内容（临时密码、命令正文、完整输出、问答内容）不写服务端日志。
5. **原生能力不等于授权**：`execute_native` 白名单操作与 `execute_command` 共用会话授权、任务限额、幂等与取消；设备自报 `capabilities` 只决定是否支持该操作。
6. **单实例设备客户端**：同一设备只运行一个 Qt 客户端，避免重复注册和会话归属冲突。

## 工具面与原生通道

- 完整工具目录 46 个；默认（`computer-use` 或 `minimal`）暴露 33 个；`YIUK_TOOL_PROFILE=full` 使用完整目录。
- 桌面抓屏、鼠标键盘、拖拽、窗口/UIA、浏览器和视觉定位只走客户端原生通道（`execute_native`）；设备不支持时返回 `UNSUPPORTED_CLIENT`，不再回退脚本。
- 命令与文件：PowerShell 输出分块回传，`get_command_result` 支持分页/预算切页；上传下载分块校验，上传默认拒绝覆盖。
- 截图：活动会话期间客户端自适应推送桌面帧到平台内存，`screenshot(marks=false)` 优先使用最新推送帧；无帧时回退实时抓屏。`marks=true`、ROI、像素读取和模板使用实时抓屏。
- 非原生脚本只保留 `wait_for`、`list_dir`、`stat_path` 等辅助流程。

## 客户端数据与配置

数据根目录优先 `<exe>\data\`，不可写时回退 `%LOCALAPPDATA%\Yiuk\DeviceAssist`。

- `identity.json`：设备码、临时密码（DPAPI）、平台地址、TLS/证书配置、密码版本。
- `platform-client.json`：由 Qt 客户端自动写入，供 `yiuk-mcp` 读取平台地址与 TLS 配置。
- `operator-identity.json` / `device-passwords.json`：MCP 侧恢复身份与设备临时密码缓存。
- `sessions.json`、`screenshots\`、`templates\`：会话记录、截图与模板。
- 本地模式：客户端设置页切换后连接 `127.0.0.1:29564`，并拉起随包附带的 `dev-redis`、`platform-core`、`platform-gateway`（`configs/platform.local.yaml`，`auto_approve: true`）。重启后本地状态清空，`ask_user` 仍会弹窗。
- 不再读取或迁移旧版 `device.json` / `platform.json` / `local-api.json` 配置文件。

## 构建与测试

### Go

```powershell
go build ./...
go vet ./...
go test ./... -count=1
gofmt -l .
```

改了 `internal/platform/edge/edgepb/edge.proto` 后：

```powershell
cd internal/platform/edge/edgepb
buf generate --template buf.gen.yaml .
```

### Qt 客户端

环境：Qt 6.11.1 + MinGW GCC 13.1 + OpenCV 4.12.0 静态库（Windows）。

```powershell
cmake -S qt-client -B qt-client/build-qt -G Ninja -DCMAKE_BUILD_TYPE=Release -DYIUK_BUILD_TESTS=ON
cmake --build qt-client/build-qt
cd qt-client/build-qt
ctest --output-on-failure
```

注意：MinGW GCC 13.1 编译 WinRT/UIA（`ocrlocator.cpp`）需要 `-fno-devirtualize`，避免纯虚调用优化问题。

### 版本号规则

版本号格式为 `MAJOR.MINOR.PATCH`（当前同步维护在 `qt-client/CMakeLists.txt` 与 `qt-client/installer/YiukDeviceAssist.iss`）：

- **测试构建**：只递增最后一位版本号（`PATCH`，例如 `1.12.0` → `1.12.1`）。
- **正式发布**：递增第二位版本号（`MINOR`，并将 `PATCH` 归零，例如 `1.12.x` → `1.13.0`）。

### 打包

```powershell
pwsh -File qt-client/package.ps1 -BuildDir qt-client/build-qt -QtBin D:/QT/6.11.1/mingw_64/bin -OutputRoot Release/delivery-next
# 可选安装包：追加 -Iscc 'D:/Inno Setup 7/ISCC.exe'
```

安装包文件版本需与 `qt-client/CMakeLists.txt` 和 `qt-client/installer/YiukDeviceAssist.iss` 保持一致。发布包包含客户端、活动面板、MCP、可选本机平台后端、`AGENTS.md`、`AGENT_GUIDE.md`、第三方许可与 `build-info.txt`。

### 本地平台手动启动

```powershell
pwsh -File scripts/start-local-platform.ps1
# 或
go run ./cmd/dev-redis
go run ./cmd/platform-core -config configs/platform.local.yaml
go run ./cmd/platform-gateway -config configs/platform.local.yaml
```

## 已知限制

- 设备端仅支持 Windows 10/11 x64；当前包未做代码签名。
- 普通权限客户端无法向提权窗口（任务管理器、UAC 等）注入键鼠输入。
- 多显示器/混合 DPI、GPU 窗口截图和部分 Qt/WPF UIA 坐标仍有已知限制。
- OCR 依赖系统安装的语言包。
- Chrome 136+ 默认配置拒绝 CDP，需要使用独立调试目录或复用已开启调试端口的 Edge。

## 第三方组件

发布包包含 Qt 6.11.1 动态库（LGPL-3.0）、MinGW-w64 运行库（GPL-3.0 + GCC Runtime Library Exception）、静态链接的 OpenCV 4.12.0 core/imgproc/zlib（Apache-2.0）及纯 Go 依赖（BSD-3-Clause / Apache-2.0）。许可文本位于 `qt-client/resources/third-party/`，由打包脚本复制到 `licenses/`。

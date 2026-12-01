# b05 缺陷诊断：Qt 客户端平台断线后仍显示已连接

> PM 写于 2026-12-01。基线 `a3b50c6`（main）。以下结论来自**实际运行**，不是静态推测。

## 现象（用户上报）

1. 平台断联后，客户端界面仍显示"平台：已连接"，活跃会话继续显示"远程协助进行中"。
2. 此时点击"断开平台"按钮没有反应。
3. 平台其实早已断开（用户观察到的时长以分钟计）。

## 复现装置（PM 临时搭建，不在仓库内）

`E:/tmp/pcrepro/`：

- `fake_platform.py`：假平台。处理 WebSocket 握手 + `authenticate_player` / `register_device` /
  `device_heartbeat` 回包；`--mode silent` 表示注册成功后**停止回任何帧但保持 TCP 打开**
  （等价于平台进程被挂起 / 网络半开 / NAT 表项被丢）；`--mode close_after` 表示注册后立刻 RST。
- `main.cpp` + `moc_platformclient.cpp` → `pcrepro.exe`：只链接 `qt-client/src/platformclient.cpp`，
  打印 `stateChanged` / `connectionError` 时序，并可用 `click@<秒>` 完全复刻
  `pages_settings.cpp` 里的按钮判定（`isConnected() || connecting || authenticating`）。
- 编译：`D:/QT/Tools/mingw1310_64/bin/g++.exe` + `D:/QT/6.11.1/mingw_64`。

## 结论

### D1 没有入站存活检测（主因，解释现象 1）

`sendDeviceHeartbeat()` 每 15s 发 `device_heartbeat`，平台会回 `heartbeat_ack`
（`internal/platform/core/handler.go:handleDeviceHeartbeat`），但
`PlatformClient::dispatchPlatformMessage()` 对 `heartbeat_ack` / `pong` 直接忽略，
没有任何"多久没收到平台帧"的判定，也没有读超时。

实测（`--mode silent`，注册后 4s 起不再回帧）：

```text
[    30ms] state -> connected
[  4042ms] probe state=connected isConnected=true
...（每分钟 4 次心跳全部石沉大海）...
[ 58054ms] probe state=connected isConnected=true
[ 60029ms] === end after 60s: state=connected isConnected=true
```

60 秒内**一次 stateChanged 都没发生**：`isConnected()` 恒为 true，界面因此永远显示"已连接"，
`updatePlatformState` 里的 `linkLost` 分支永远不触发，`interruptPlatformSessions()`
也就永远不执行，会话卡片继续显示"远程协助进行中"。

### D2 建连失败后不再重试（解释现象 2 与"平台重启后客户端不上线"）

`onSocketError()` 只弹提示，**不排程重连**；而首次建连失败时 Qt 不发射 `disconnected()`
（只有连接建立过才发），因此 `onSocketDisconnected()` 里的 `scheduleReconnect()` 不会执行。
此时 `socket_` 仍非空且处于 `UnconnectedState`，`reconnectIfNeeded()` 的
`if (reconnectSuppressed_ || socket_) return;` 直接返回。

实测（端口先无人监听，t=14s 起平台起来）：

```text
[     0ms] state -> connecting
[  4100ms] connectionError: 服务器拒绝连接：端口未开放，或平台服务未启动
[  60011ms] state -> connecting            ← 32 秒内零次重试
[ 32014ms] === end after 32s: state=connecting
```

平台在 t=14s 已经可连，客户端却再也不会自己连上去，状态永久停在 `connecting`。

### D3 按钮"没有反应"的可达路径（结构性隐患，未逐一复现）

- `connectToPlatform()` 开头 `if (socket_ && socket_->state() != UnconnectedState) return;`
  是**静默 return**：既不建连也不改状态。D2 的残留 socket 正属于这种情况，
  只要按钮落到 `else` 分支（例如 `state_` 与 socket 实际状态短暂不一致），点击就是纯 no-op。
- `setState()` 在状态没变化时直接 `return`，不发射信号；`disconnectFromPlatform()`
  在"状态已是 disconnected 但界面还停在旧文案"时不会通知 UI 刷新。
- 审批/证书对话框是 `exec()` 模态（`YiukDialog`）：链路已死时若仍有孤儿模态框，
  主窗口所有点击都会被吞掉 —— 这与"点按钮完全没反应"的观感一致。

PM 已实测：`state == "connected"`（D1 半开）时点击"断开平台"**能**断开（`disconnectFromPlatform()`
→ `state=disconnected` → UI 文案变"连接平台"）。因此 D3 不是 D1 的必然结果，
而是残留 socket + 静默 return + 模态框三个路径叠加出来的"看起来点了没用"。

## 修复方向（派工依据）

- **存活判定**：以"最近一次收到任意平台帧"为活跃度，心跳发出后 `linkStaleMs`（默认 45s）
  内没有任何入站帧 → 判定链路失效，主动断开并进入重连，不等 TCP 超时。
- **重连必须闭环**：任何一次失败的建连（refused / unreachable / 握手超时 / 认证失败除外）
  都要排程下一次重试，指数退避 1→2→4→8→16→30s，连上后归零；`connecting` 不允许无限期悬空。
- **状态不可欺骗**：只有"连接 + 握手 + 已认证 + 最近有入站帧"才是 `connected`；
  断开必须**总是**通知 UI 一遍（即使状态值没变）。
- **按钮不可 no-op**：`connectToPlatform()` 不再静默返回；点击后无论走哪个分支都重算界面文案。
- **断线清理**：链路失效时结束平台会话、关闭孤儿模态框、托盘/状态栏给一次可见提示。

## 未验证

- 真机/真实平台端到端（需要 Gateway + core + Redis + TLS 证书；本轮不做，记为 M3 未验证）。
- 平台侧 `heartbeat_timeout_sec=45` 与客户端 `linkStaleMs` 的取值关系只在单元测试里验证，
  未在跨公网高丢包链路上实测。

## 修复后的回归（同一套复现装置，`E:/tmp/pcrepro`）

用集成候选 `efbca39` 重新编译同一个夹具（`pcrepro_fixed.exe`），复现命令不变：

**D1 平台静默（`--mode silent`）**

```text
[    46ms] state -> connected
[ 45052ms] state -> disconnected      ← 45s 无入站帧后判定掉线（linkStaleMs）
[ 46042ms] state -> connecting
[ 46060ms] state -> connected         ← 1s 后自动重连（假平台仍然静默，会再判一次）
```

**D2 端口拒绝，平台 14s 后才上线**

```text
[  4078ms] connectionError: 服务器拒绝连接…
[  4078ms] state -> disconnected
[  5084ms] state -> connecting         ← 退避 1s
[  9125ms] state -> disconnected
[ 11133ms] state -> connecting         ← 退避 2s
[ 14190ms] state -> authenticating
[ 14191ms] state -> connected         ← 平台一上线就自己连上，不需要用户点按钮
```

离线测试 `qt-client/tests/platform_link_test.cpp` 把这套时序固化进 CTest
（S1 正常 / S2 静默 / S3 拒绝后重试 / S4 RST 重连 / S5 断开语义 / S6 connecting 下断开 /
S7 残留 socket 建连），28 条断言 7.8s 跑完。

## 清理（2026-12-01）

- 诊断用假平台与夹具（`E:/tmp/pcrepro/`）已删除；上面的命令与时序输出保留在本文件里作为证据。
- 工作树 `../Yiuk_AgentRemote-{worker-a,worker-b,integration,tester}` 已移除，分支
  `work/b05/worker-a`、`work/b05/worker-b`、`integrate/b05`、`test/b05/tester` 已删除
  （worker-b/integration 的提交已通过 `23943c1` 合入 main；worker-a 与 tester 分支零提交）。
- worker-a 被用户打断时尚有未提交 WIP：其**生产改动**已由 PM 逐行接管进 `efbca39`
  （并补了 `setConfig` 兜底、`onConnectTimeout` 状态判定、手动断开重置计数三处修正）；
  它自带的 480 行 `platform_link_test.cpp`（从未编译/运行）**未采纳**，
  改用 PM 自写的 `qt-client/tests/platform_link_test.cpp`（S1–S7、28 条断言、已接入 CTest）。
- 临时构建目录 `build-b05-main`、各工作树内的 `build-b05-*` 已删除；`qt-client/build-ci`
  （0.2.2 发布构建）保留，便于下次打包复用。

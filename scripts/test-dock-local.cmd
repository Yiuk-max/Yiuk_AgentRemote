@echo off
chcp 65001 >nul
setlocal
set "YIUK_TEST_SCRIPT=%~f0"
set "YIUK_APP_DIR=%~dp0"
set "YIUK_TEST_DURATION=%~1"
set "YIUK_NO_PAUSE=%~2"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$raw = [System.IO.File]::ReadAllText($env:YIUK_TEST_SCRIPT, [System.Text.Encoding]::UTF8); $tag = '#__YIUK_' + 'PS_START__'; $idx = $raw.IndexOf($tag); Invoke-Expression $raw.Substring($idx)"
set "EC=%ERRORLEVEL%"
echo.
if not "%EC%"=="0" (
    echo [ERROR] Script exited with code %EC%
)
if /I not "%YIUK_NO_PAUSE%"=="--no-pause" pause
exit /b %EC%
#__YIUK_PS_START__
$ErrorActionPreference = 'Stop'
[Console]::InputEncoding  = New-Object System.Text.UTF8Encoding($false)
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)

$DurationSeconds = 120
if ($env:YIUK_TEST_DURATION -and ($env:YIUK_TEST_DURATION -match '^\d+$')) {
    $DurationSeconds = [int]$env:YIUK_TEST_DURATION
}

function Write-Info([string]$msg) { Write-Host "[Yiuk Dock Test] $msg" -ForegroundColor Cyan }
function Write-Ok([string]$msg)   { Write-Host "[Yiuk Dock Test] $msg" -ForegroundColor Green }
function Write-Warn([string]$msg) { Write-Host "[Yiuk Dock Test] $msg" -ForegroundColor Yellow }

# 1. 定位应用目录（支持放在已安装目录、免安装绿色目录，或仓库 scripts 目录）
$scriptDir = $env:YIUK_APP_DIR.TrimEnd('\', '/')
$appDir = $null
$candidates = @(
    $scriptDir,
    (Join-Path $scriptDir '..\qt-client\build-local'),
    (Join-Path $scriptDir '..\qt-client\build-ci'),
    (Join-Path $scriptDir '..\qt-client\build')
)
foreach ($c in $candidates) {
    $resolved = $null
    try { $resolved = (Resolve-Path $c -ErrorAction Stop).Path } catch {}
    if ($resolved -and (Test-Path (Join-Path $resolved 'yiuk-mcp.exe')) -and (Test-Path (Join-Path $resolved 'yiuk-device-assist.exe'))) {
        $appDir = $resolved
        break
    }
}
if (-not $appDir) {
    throw "未在当前目录找到 yiuk-mcp.exe 与 yiuk-device-assist.exe。请将本脚本复制到已安装目录或免安装目录中双击运行。当前目录: $scriptDir"
}

$mcpExe    = Join-Path $appDir 'yiuk-mcp.exe'
$clientExe = Join-Path $appDir 'yiuk-device-assist.exe'
Write-Info "应用目录: $appDir"
Write-Info "测试时长: $DurationSeconds 秒（期间可随时切换客户端「外观」页实时预览 Dock 边线，或点击 Dock 停止按钮提前结束）"

# 2. 查找当前客户端的数据目录（与客户端一致：优先 <appDir>\data，其次 %LOCALAPPDATA%\Yiuk\DeviceAssist）
function Resolve-DataDir([string]$dir) {
    $portable = Join-Path $dir 'data'
    if (Test-Path (Join-Path $portable 'platform-client.json')) { return $portable }
    $fallback = Join-Path $env:LOCALAPPDATA 'Yiuk\DeviceAssist'
    if (Test-Path (Join-Path $fallback 'platform-client.json')) { return $fallback }
    if (Test-Path $portable) { return $portable }
    return $fallback
}

# 3. 确保客户端已启动
$runningClients = @(Get-Process -Name 'yiuk-device-assist' -ErrorAction SilentlyContinue)
if ($runningClients.Count -eq 0) {
    Write-Info '未检测到运行中的客户端，正在自动启动 yiuk-device-assist.exe ...'
    Start-Process -FilePath $clientExe -WorkingDirectory $appDir | Out-Null
    Start-Sleep -Seconds 3
} else {
    Write-Info "检测到运行中的客户端（PID: $(($runningClients | ForEach-Object Id) -join ', ')）"
}

# 等待 platform-client.json 就绪
$dataDir = Resolve-DataDir $appDir
$cfgPath = Join-Path $dataDir 'platform-client.json'
for ($i = 0; $i -lt 15 -and -not (Test-Path $cfgPath); $i++) {
    Start-Sleep -Milliseconds 500
    $dataDir = Resolve-DataDir $appDir
    $cfgPath = Join-Path $dataDir 'platform-client.json'
}
if (-not (Test-Path $cfgPath)) {
    throw "未找到平台配置文件 platform-client.json（已检查 $appDir\data 与 $env:LOCALAPPDATA\Yiuk\DeviceAssist）。请先打开客户端并确认已连接。"
}

$platformCfg = Get-Content -LiteralPath $cfgPath -Raw -Encoding UTF8 | ConvertFrom-Json
$localDeviceId = ''
$identityPath = Join-Path $dataDir 'identity.json'
if (Test-Path $identityPath) {
    try {
        $ident = Get-Content -LiteralPath $identityPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($ident.device_id) { $localDeviceId = [string]$ident.device_id }
    } catch {}
}

$addr = [string]$platformCfg.address
$isLocal = ($addr -match '^(127\.0\.0\.1|localhost)(:\d+)?$')
if ($isLocal) {
    Write-Ok "连接配置: 本地模式 ($addr，自动批准免弹窗)"
} else {
    Write-Warn "连接配置: 远程模式 ($addr)。如弹出授权窗口请点击「批准」；在客户端设置页切换到「本地模式」可免弹窗自动连接。"
}

# 4. 启动 yiuk-mcp.exe，通过标准 MCP JSON-RPC (stdio) 与本机客户端交互
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $mcpExe
$psi.WorkingDirectory = $appDir
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $true
$psi.CreateNoWindow = $true

$mcpProc = [System.Diagnostics.Process]::Start($psi)
$mcpIn   = New-Object System.IO.StreamWriter($mcpProc.StandardInput.BaseStream, $utf8NoBom)
$mcpIn.AutoFlush = $true
$mcpOut  = New-Object System.IO.StreamReader($mcpProc.StandardOutput.BaseStream, $utf8NoBom)
# 异步吞掉 stderr，避免缓冲区满阻塞
$mcpProc.BeginErrorReadLine()

$script:rpcId = 0
$script:sessionId = ''

function Send-McpMessage([hashtable]$payload) {
    $json = $payload | ConvertTo-Json -Depth 12 -Compress
    $mcpIn.WriteLine($json)
}

function Invoke-McpRequest([string]$method, [hashtable]$params) {
    $script:rpcId++
    $id = $script:rpcId
    Send-McpMessage @{
        jsonrpc = '2.0'
        id      = $id
        method  = $method
        params  = $params
    }
    while ($true) {
        if ($mcpProc.HasExited) {
            throw "yiuk-mcp.exe 意外退出（退出码 $($mcpProc.ExitCode)）"
        }
        $line = $mcpOut.ReadLine()
        if ($null -eq $line) {
            throw 'yiuk-mcp.exe 标准输出已关闭'
        }
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        $msg = $null
        try { $msg = $line | ConvertFrom-Json } catch { continue }
        if ($null -ne $msg.id -and ([int]$msg.id -eq $id)) {
            if ($msg.error) {
                throw "MCP 错误 ($method): $($msg.error.message)"
            }
            return $msg.result
        }
    }
}

function Invoke-McpTool([string]$toolName, [hashtable]$argsMap) {
    $res = Invoke-McpRequest 'tools/call' @{
        name      = $toolName
        arguments = $argsMap
    }
    $textParts = @()
    if ($res.content) {
        foreach ($item in $res.content) {
            if ($item.text) { $textParts += [string]$item.text }
        }
    }
    $joined = ($textParts -join "`n").Trim()
    $parsed = $null
    if ($res.structuredContent) {
        $parsed = $res.structuredContent
    } elseif ($joined) {
        try { $parsed = $joined | ConvertFrom-Json } catch {}
    }
    $isErr = [bool]$res.isError -or ($parsed -and ($null -ne $parsed.ok) -and (-not [bool]$parsed.ok))
    return [pscustomobject]@{
        IsError = $isErr
        Text    = $joined
        Data    = $parsed
    }
}

try {
    # MCP 握手
    $null = Invoke-McpRequest 'initialize' @{
        protocolVersion = '2024-11-05'
        capabilities    = @{}
        clientInfo      = @{ name = 'yiuk-dock-local-test'; version = '1.0.0' }
    }
    Send-McpMessage @{
        jsonrpc = '2.0'
        method  = 'notifications/initialized'
    }

    # 发现本机在线设备（最多等待 15 秒）
    Write-Info '正在查找在线设备...'
    $targetDevice = ''
    for ($attempt = 1; $attempt -le 15; $attempt++) {
        $devRes = Invoke-McpTool 'list_devices' @{}
        $devData = if ($devRes.Data -and ($null -ne $devRes.Data.data)) { $devRes.Data.data } else { $devRes.Data }
        if (-not $devRes.IsError -and $devData) {
            $devices = if ($devData.PSObject.Properties['devices']) { @($devData.devices) } else { @($devData) }

            $online = @($devices | Where-Object { $_.online -eq $true -or $_.status -eq 'online' })
            if ($online.Count -eq 0 -and $devices.Count -gt 0) { $online = $devices }

            if ($localDeviceId) {
                $matched = $online | Where-Object { $_.device_id -eq $localDeviceId } | Select-Object -First 1
                if ($matched) { $targetDevice = [string]$matched.device_id; break }
            }
            if ($online.Count -gt 0) {
                $targetDevice = [string]$online[0].device_id
                break
            }
        }
        Start-Sleep -Seconds 1
    }
    if (-not $targetDevice) {
        throw '15 秒内未发现在线设备。请确认客户端主界面左下角「平台：已连接」「设备：已注册」。'
    }
    Write-Ok "已定位本机设备: $targetDevice"

    # 发起连接请求（严格按 MCP schema：仅传 device_id / purpose / wait_for_approval_seconds）
    Write-Info '正在发起连接请求以唤起悬浮 Dock...'
    $connRes = Invoke-McpTool 'request_connection' @{
        device_id                 = $targetDevice
        purpose                   = "悬浮 Dock 本地动作测试（${DurationSeconds}秒后自动关闭）"
        wait_for_approval_seconds = 5
    }
    $connData = if ($connRes.Data -and $connRes.Data.data) { $connRes.Data.data } else { $connRes.Data }
    if ($connRes.IsError -or -not $connData -or -not $connData.session_id) {
        throw "发起连接失败: $($connRes.Text)"
    }
    $script:sessionId = [string]$connData.session_id
    $status = [string]$connData.status

    if ($status -ne 'active' -and $status -ne 'approved') {
        Write-Warn "会话状态为 [$status]，请在客户端授权弹窗中点击「批准」..."
        for ($w = 0; $w -lt 15; $w++) {
            $stRes = Invoke-McpTool 'get_session_status' @{ session_id = $script:sessionId; wait_seconds = 5 }
            $stData = if ($stRes.Data -and $stRes.Data.data) { $stRes.Data.data } else { $stRes.Data }
            if (-not $stRes.IsError -and $stData) {
                $status = [string]$stData.status
                if ($status -eq 'active' -or $status -eq 'approved') { break }
                if ($status -eq 'rejected' -or $status -eq 'closed' -or $status -eq 'expired') {
                    throw "会话未能建立，当前状态: $status"
                }
            }
        }
        if ($status -ne 'active' -and $status -ne 'approved') {
            throw "等待批准超时，当前状态: $status"
        }
    }

    Write-Ok "连接成功！会话 ID: $($script:sessionId) —— 悬浮 Dock 应已弹出并开始旋转。"
    Write-Info '提示：现在可打开客户端「外观」页，实时切换「双光点白线 / 彩虹细线 / 默认极简」观察 Dock 变化。'
    Write-Host ''

    # 5. 模拟一系列无害、不干扰键鼠的真实只读动作，循环执行直到到达指定时长
    $cachedHandle = ''
    $cachedPid = 0

    $actions = @(
        @{ Label = 'list windows';      Tool = 'list_windows';      Args = @{ limit = 8 } },
        @{ Label = 'screenshot';        Tool = 'screenshot';        Args = @{ marks = $false } },
        @{ Label = 'inspect window';    Tool = 'inspect_window';    Args = @{ limit = 12 } },
        @{ Label = 'find on screen';    Tool = 'find_on_screen';    Args = @{ text = 'Yiuk'; source = 'uia'; limit = 3 } },
        @{ Label = 'read color';        Tool = 'read_color';        Args = @{ x = 120; y = 120 } },
        @{ Label = 'wait until stable'; Tool = 'wait_until_stable'; Args = @{ region = @(0, 0, 200, 200); timeout_seconds = 2 } },
        @{ Label = 'wait process';      Tool = 'wait_for';          Args = @{ condition = 'process'; value = 'yiuk-device-assist.exe'; timeout_seconds = 2 } }
    )

    $deadline = (Get-Date).AddSeconds($DurationSeconds)
    $stepIdx = 0
    $stoppedByUser = $false

    while ((Get-Date) -lt $deadline) {
        $remaining = [int][Math]::Ceiling(($deadline - (Get-Date)).TotalSeconds)
        if ($remaining -le 0) { break }

        $act = $actions[$stepIdx % $actions.Count]
        $stepIdx++

        $callArgs = @{ session_id = $script:sessionId }
        foreach ($k in $act.Args.Keys) { $callArgs[$k] = $act.Args[$k] }

        if ($act.Tool -eq 'inspect_window') {
            if ($cachedHandle -and $cachedPid -gt 0) {
                $callArgs['handle'] = $cachedHandle
                $callArgs['pid']    = $cachedPid
            } else {
                # 尚未缓存窗口句柄时回退为 list_windows
                $act = $actions[0]
                $callArgs = @{ session_id = $script:sessionId; limit = 8 }
            }
        }

        $mm = [int][Math]::Floor($remaining / 60)
        $ss = $remaining % 60
        $tag = ('{0:D2}:{1:D2}' -f $mm, $ss)
        Write-Host ("  [剩余 {0}] 发送动作 #{1}: {2}" -f $tag, $stepIdx, $act.Label)

        try {
            $actRes = Invoke-McpTool $act.Tool $callArgs
            if ($actRes.IsError) {
                if ($actRes.Text -match 'SESSION_CLOSED|SESSION_NOT_FOUND|SESSION_EXPIRED|not active|closed') {
                    Write-Warn '检测到会话已被手动停止或关闭，提前结束测试。'
                    $stoppedByUser = $true
                    break
                }
                Write-Warn "动作返回提示: $($actRes.Text)"
            } elseif ($act.Tool -eq 'list_windows' -and $actRes.Data -and $actRes.Data.data) {
                $wData = $actRes.Data.data
                $wList = if ($wData.PSObject.Properties['windows']) { @($wData.windows) } else { @($wData) }
                $picked = $wList | Where-Object { $_.handle -and $_.pid -and $_.visible } | Select-Object -First 1
                if (-not $picked) { $picked = $wList | Where-Object { $_.handle -and $_.pid } | Select-Object -First 1 }
                if ($picked) {
                    $cachedHandle = [string]$picked.handle
                    $cachedPid    = [int]$picked.pid
                }
            }
        } catch {
            if ($_.Exception.Message -match 'SESSION_CLOSED|SESSION_NOT_FOUND|SESSION_EXPIRED|not active|closed') {
                Write-Warn '检测到会话已被手动停止或关闭，提前结束测试。'
                $stoppedByUser = $true
                break
            }
            Write-Warn "单步动作异常（继续测试）: $($_.Exception.Message)"
        }

        # 每步间隔约 3 秒，让 Dock 持续流畅滚动不同动作
        $nextAt = (Get-Date).AddSeconds(3)
        while ((Get-Date) -lt $nextAt -and (Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 400
        }
    }
    if (-not $stoppedByUser) {
        Write-Host ''
        Write-Ok "已到达 ${DurationSeconds} 秒测试时长，正在关闭会话..."
    }
} finally {
    if ($script:sessionId -and $mcpProc -and -not $mcpProc.HasExited) {
        try {
            $null = Invoke-McpTool 'close_session' @{ session_id = $script:sessionId }
            Write-Ok "会话 $($script:sessionId) 已关闭（Dock 将自动停止动画并收起）。"
        } catch {}
    }
    try { if ($mcpIn) { $mcpIn.Close() } } catch {}
    if ($mcpProc -and -not $mcpProc.HasExited) {
        if (-not $mcpProc.WaitForExit(2000)) {
            Stop-Process -Id $mcpProc.Id -Force -ErrorAction SilentlyContinue
        }
    }
}

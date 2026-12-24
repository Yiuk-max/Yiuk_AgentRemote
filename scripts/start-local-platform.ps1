param(
    [string]$ConfigPath = ''
)

$ErrorActionPreference = 'Stop'

# 支持两种运行位置：
# 1) 仓库 scripts\start-local-platform.ps1（使用 go run）
# 2) 绿色打包目录根目录 start-local-platform.ps1（直接启动同目录 .exe）
$scriptDir = $PSScriptRoot
$bundledCore = Join-Path $scriptDir 'platform-core.exe'
$bundledGateway = Join-Path $scriptDir 'platform-gateway.exe'
$bundledRedis = Join-Path $scriptDir 'dev-redis.exe'
$useBundled = (Test-Path $bundledRedis) -and (Test-Path $bundledCore) -and (Test-Path $bundledGateway)

if ($useBundled) {
    $workDir = $scriptDir
    if (-not $ConfigPath) {
        $ConfigPath = Join-Path $scriptDir 'configs\platform.local.yaml'
    }
} else {
    $workDir = (Resolve-Path (Join-Path $scriptDir '..')).Path
    if (-not $ConfigPath) {
        $ConfigPath = Join-Path $workDir 'configs\platform.local.yaml'
    }
}

if (-not (Test-Path $ConfigPath)) {
    throw "Local platform config not found: $ConfigPath"
}

$procs = @()
try {
    Write-Host "Starting local AgentRemote platform using $ConfigPath ..."
    if ($useBundled) {
        $procs += Start-Process -FilePath $bundledRedis -WorkingDirectory $workDir -NoNewWindow -PassThru
        Start-Sleep -Milliseconds 400
        $procs += Start-Process -FilePath $bundledCore -ArgumentList @('-config', $ConfigPath) -WorkingDirectory $workDir -NoNewWindow -PassThru
        Start-Sleep -Milliseconds 400
        $procs += Start-Process -FilePath $bundledGateway -ArgumentList @('-config', $ConfigPath) -WorkingDirectory $workDir -NoNewWindow -PassThru
    } else {
        $procs += Start-Process -FilePath 'go' -ArgumentList @('run', './cmd/dev-redis') -WorkingDirectory $workDir -NoNewWindow -PassThru
        Start-Sleep -Milliseconds 800
        $procs += Start-Process -FilePath 'go' -ArgumentList @('run', './cmd/platform-core', '-config', $ConfigPath) -WorkingDirectory $workDir -NoNewWindow -PassThru
        Start-Sleep -Milliseconds 800
        $procs += Start-Process -FilePath 'go' -ArgumentList @('run', './cmd/platform-gateway', '-config', $ConfigPath) -WorkingDirectory $workDir -NoNewWindow -PassThru
    }

    Write-Host 'Local platform is running on 127.0.0.1:29564 (plaintext, auto_approve=true).'
    Write-Host 'Press Ctrl+C to stop all three processes.'

    while ($true) {
        foreach ($p in $procs) {
            if ($p.HasExited) {
                throw "Process $($p.ProcessName) (PID $($p.Id)) exited unexpectedly with code $($p.ExitCode)."
            }
        }
        Start-Sleep -Milliseconds 500
    }
} finally {
    foreach ($p in $procs) {
        if ($p -and -not $p.HasExited) {
            Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
        }
    }
}

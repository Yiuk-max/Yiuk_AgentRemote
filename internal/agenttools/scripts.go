package agenttools

// 本文件：所有内嵌 PowerShell 原文（仅 wait_for / list_dir / stat_path 使用）。
// 脚本必须保持纯 ASCII：Windows PowerShell 5.1 读到无 BOM 的非 ASCII 脚本会按 ANSI 解码。

const desktopPrelude = `$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class YiukDesktop {
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr hWnd, System.Text.StringBuilder text, int count);
    public static string ForegroundTitle() {
        System.Text.StringBuilder text = new System.Text.StringBuilder(1024);
        GetWindowText(GetForegroundWindow(), text, text.Capacity);
        return text.ToString();
    }
}
'@
`

// 条件在 Go 侧校验，值以 base64 传入，避免引号和通配符影响 PowerShell 解析。
const waitForScript = `# Yiuk: wait_for
` + desktopPrelude + `$condition = '{{CONDITION}}'
$value = [System.Text.Encoding]::UTF8.GetString([System.Convert]::FromBase64String('{{VALUE_BASE64}}'))
$started = Get-Date
$deadline = $started.AddSeconds({{TIMEOUT}})
$matched = $false
$evidence = ''
while (-not $matched -and ((Get-Date) -lt $deadline)) {
    if ($condition -eq 'window_title') {
        $title = [YiukDesktop]::ForegroundTitle()
        if ($title.IndexOf($value, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) { $matched = $true; $evidence = $title }
    } elseif ($condition -eq 'process') {
        $name = [System.IO.Path]::GetFileNameWithoutExtension($value)
        $proc = Get-Process -Name $name -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($null -ne $proc) { $matched = $true; $evidence = ($proc.ProcessName + '#' + $proc.Id) }
    } else {
        if (Test-Path -LiteralPath $value) { $matched = $true; $evidence = $value }
    }
    if (-not $matched) { Start-Sleep -Milliseconds 250 }
}
$elapsed = [int]((Get-Date) - $started).TotalMilliseconds
[pscustomobject]@{ matched = $matched; timed_out = (-not $matched); elapsed_ms = $elapsed; evidence = $evidence } | ConvertTo-Json -Compress
`

const listDirScript = `# Yiuk: list_dir
$ErrorActionPreference = 'Stop'
$path = [System.Text.Encoding]::UTF8.GetString([System.Convert]::FromBase64String('{{PATH_BASE64}}'))
$limit = {{LIMIT}}
$item = Get-Item -LiteralPath $path -Force -ErrorAction Stop
if (-not $item.PSIsContainer) {
    [pscustomobject]@{ kind = 'not_directory' } | ConvertTo-Json -Compress
    exit 0
}
if ($item.LinkType) {
    [pscustomobject]@{ kind = 'symlink_root'; target = $item.Target } | ConvertTo-Json -Compress
    exit 0
}
$entries = New-Object System.Collections.ArrayList
$truncated = $false
foreach ($child in Get-ChildItem -LiteralPath $path -Force -ErrorAction SilentlyContinue) {
    if ($entries.Count -ge $limit) { $truncated = $true; break }
    $type = 'file'
    if ($child.PSIsContainer) { $type = 'dir' }
    if ($child.LinkType) { $type = 'symlink' }
    $size = $null
    if (-not $child.PSIsContainer) { $size = [long]$child.Length }
    $entry = [pscustomobject]@{
        name = $child.Name
        type = $type
        size = $size
        modified = $child.LastWriteTimeUtc.ToString('o')
        target = $child.Target
    }
    [void]$entries.Add($entry)
}
[pscustomobject]@{ kind = 'ok'; entries = $entries; truncated = $truncated; returned = $entries.Count } | ConvertTo-Json -Depth 4 -Compress
`

const statPathScript = `# Yiuk: stat_path
$ErrorActionPreference = 'Stop'
$path = [System.Text.Encoding]::UTF8.GetString([System.Convert]::FromBase64String('{{PATH_BASE64}}'))
$item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
if ($null -eq $item) {
    [pscustomobject]@{ kind = 'missing' } | ConvertTo-Json -Compress
    exit 0
}
$type = 'file'
if ($item.PSIsContainer) { $type = 'dir' }
if ($item.LinkType) { $type = 'symlink' }
$size = $null
if (-not $item.PSIsContainer) { $size = [long]$item.Length }
[pscustomobject]@{
    kind = 'ok'
    type = $type
    size = $size
    modified = $item.LastWriteTimeUtc.ToString('o')
    target = $item.Target
} | ConvertTo-Json -Compress
`

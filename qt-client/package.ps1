param(
    [string]$BuildDir = "$PSScriptRoot\build-ci",
    [string]$QtBin = '',
    [string]$OutputRoot = "$PSScriptRoot\..\Release\delivery",
    [string]$Iscc = ''
)

$ErrorActionPreference = 'Stop'
$BuildDir = (Resolve-Path $BuildDir).Path
$version = [regex]::Match((Get-Content "$PSScriptRoot\CMakeLists.txt" -Raw),
    'project\(YiukDeviceAssist VERSION ([\d.]+)').Groups[1].Value
if (-not $version) { throw 'Cannot read the client version from CMakeLists.txt' }
$deploy = if ($QtBin) { Join-Path $QtBin 'windeployqt.exe' } else { (Get-Command windeployqt.exe).Source }
$name = "YiukDeviceAssist-$version-win64"
$out = [IO.Path]::GetFullPath((Join-Path $OutputRoot $name))
$zip = "$out.zip"
if ((Test-Path $out) -or (Test-Path $zip)) { throw "Output already exists: $out (use another OutputRoot)" }
$executables = 'yiuk-device-assist.exe', 'yiuk-activity-panel.exe', 'yiuk-mcp.exe',
               'dev-redis.exe', 'platform-core.exe', 'platform-gateway.exe'
foreach ($exe in $executables) {
    if (-not (Test-Path "$BuildDir\$exe")) { throw "Missing build output: $exe" }
}
foreach ($exe in $executables[0..1]) {
    if ((Get-Item "$BuildDir\$exe").VersionInfo.ProductVersion -ne $version) {
        throw "Version mismatch: $exe (expected $version)"
    }
}

New-Item -ItemType Directory -Path $out | Out-Null
foreach ($exe in $executables) { Copy-Item "$BuildDir\$exe" $out }
& $deploy --release --no-translations "$out\yiuk-device-assist.exe"
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed: $LASTEXITCODE" }
foreach ($file in @('Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6Network.dll',
                     'platforms\qwindows.dll', 'tls\qschannelbackend.dll',
                     'libgcc_s_seh-1.dll', 'libstdc++-6.dll', 'libwinpthread-1.dll')) {
    if (-not (Test-Path "$out\$file")) { throw "Missing runtime: $file" }
}
# Only fresh executables and deployed runtimes are copied; never package a used data directory.
if (Test-Path "$out\data") { throw 'Refusing to package runtime data' }
Copy-Item "$PSScriptRoot\resources\delivery-readme.txt" "$out\README.txt"
if (-not (Test-Path "$PSScriptRoot\resources\AGENTS.md")) { throw 'Missing resource: AGENTS.md' }
Copy-Item "$PSScriptRoot\resources\AGENTS.md" "$out\AGENTS.md"
Copy-Item "$PSScriptRoot\resources\AGENT_GUIDE.md" "$out\AGENT_GUIDE.md"
New-Item -ItemType Directory -Path "$out\configs" -Force | Out-Null
Copy-Item "$PSScriptRoot\..\configs\platform.local.yaml" "$out\configs\platform.local.yaml"
Copy-Item "$PSScriptRoot\..\scripts\start-local-platform.ps1" "$out\start-local-platform.ps1"
Copy-Item "$PSScriptRoot\resources\third-party" "$out\licenses" -Recurse
$head = git -C $PSScriptRoot rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw 'Cannot determine source revision' }
$changes = git -C $PSScriptRoot status --porcelain
if ($LASTEXITCODE -ne 0) { throw 'Cannot determine working tree status' }
$qtVersion = (Get-Item "$out\Qt6Core.dll").VersionInfo.ProductVersion
$info = @("Version: $version", "Qt runtime: $qtVersion", "Source HEAD: $head", "Working tree modified: $([bool]$changes)",
          "Built from: $BuildDir", "Packaged UTC: $([DateTime]::UtcNow.ToString('o'))")
foreach ($exe in $executables) {
    $info += "$((Get-FileHash "$out\$exe" -Algorithm SHA256).Hash.ToLowerInvariant())  $exe"
}
$info | Set-Content "$out\build-info.txt" -Encoding utf8
Compress-Archive -LiteralPath $out -DestinationPath $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $name.zip" | Set-Content "$zip.sha256" -Encoding ascii
Write-Host "Package: $zip"
Write-Host "SHA256:  $hash"

if ($Iscc) {
    $setupDir = Join-Path (Split-Path $out) 'setup'
    $setup = Join-Path $setupDir "YiukDeviceAssist-$version-setup.exe"
    if (Test-Path $setup) { throw "Output already exists: $setup" }
    & $Iscc "/DSourceDir=$out" "/O$setupDir" "$PSScriptRoot\installer\YiukDeviceAssist.iss"
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed: $LASTEXITCODE" }
    $setupHash = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLowerInvariant()
    "$setupHash  $(Split-Path $setup -Leaf)" | Set-Content "$setup.sha256" -Encoding ascii
    Write-Host "Installer: $setup"
}

<#
.SYNOPSIS
    Packages DeskMaster V1.0 into two release distribution formats under dist/:
      1. Portable ZIP (single self-contained folder with portable.flag, zero admin required)
      2. Standard User Setup directory (installs to %LocalAppData%\Programs\DeskMaster, zero UAC, uninstall never moves user files)
#>
[CmdletBinding()]
param(
    [string]$Version = "1.0.0",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

if (-not $SkipBuild) {
    pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "build-all.ps1") -Configuration Release
    if ($LASTEXITCODE -ne 0) { throw "Release build failed." }
}

$cppBinDir = Join-Path $RepoRoot "build\win-x64-release\bin"
$uiDir     = Join-Path $RepoRoot "build\win-x64-release\ui"
$distRoot  = Join-Path $RepoRoot "dist"

$portableStage = Join-Path $distRoot "DeskMaster-v$Version-win-x64-portable"
$portableZip   = Join-Path $distRoot "DeskMaster-v$Version-win-x64-portable.zip"
$userSetupDir  = Join-Path $distRoot "DeskMaster-v$Version-win-x64-user-setup"

foreach ($p in @($portableStage, $portableZip, $userSetupDir)) {
    if (Test-Path $p) { Remove-Item $p -Recurse -Force }
}
New-Item -ItemType Directory -Path $portableStage, $userSetupDir -Force | Out-Null

function Copy-AppPayload([string]$targetDir) {
    Copy-Item "$cppBinDir\DeskMasterCore.exe" -Destination $targetDir -Force
    Copy-Item "$cppBinDir\DeskMasterGuard.exe" -Destination $targetDir -Force
    Copy-Item "$cppBinDir\DeskMasterEngine.dll" -Destination $targetDir -Force

    # Copy WinUI 3 on-demand subprocess into side-by-side layout (zero resident impact when closed)
    $uiTarget = Join-Path $targetDir "ui"
    New-Item -ItemType Directory -Path $uiTarget -Force | Out-Null
    Copy-Item "$uiDir\*" -Destination $uiTarget -Recurse -Force
    # Keep release payload clean (exclude debug symbols from distribution)
    Get-ChildItem $uiTarget -Filter "*.pdb" -Recurse | Remove-Item -Force -ErrorAction SilentlyContinue

    # Also drop DeskMasterUI.exe launcher check compatibility: Core searches both <AppDir>\DeskMasterUI.exe and <AppDir>\ui\DeskMasterUI.exe?
    # Note: Core's LocateUiSubprocessExe checks <AppDir>\DeskMasterUI.exe and <AppDir>\..\ui\DeskMasterUI.exe.
    # Place core binaries + UI in unified layout or keep ui/ and copy Core directly alongside UI:
    Copy-Item "$uiDir\*" -Destination $targetDir -Recurse -Force
    Remove-Item $uiTarget -Recurse -Force
    Get-ChildItem $targetDir -Filter "*.pdb" -Recurse | Remove-Item -Force -ErrorAction SilentlyContinue

    # Emergency 1-click desktop restore script (FR-124)
    $restoreCmd = @"
@echo off
"%~dp0DeskMasterCore.exe" --restore-desktop
echo 系统原生桌面图标已恢复。
pause
"@
    Set-Content -Path (Join-Path $targetDir "一键恢复系统桌面.cmd") -Value $restoreCmd -Encoding Default
}

Write-Host "[1/2] Staging Portable Package..." -ForegroundColor Cyan
Copy-AppPayload $portableStage
Set-Content -Path (Join-Path $portableStage "portable.flag") -Value "DeskMaster Portable Mode Marker" -Encoding UTF8

$readme = @"
桌面大师 V$Version（Windows 11 x64 免安装便携版）
================================================
1. 双击 DeskMasterCore.exe 启动常驻桌面增强（默认虚拟整理，绝不移动真实文件）。
2. 系统托盘右键可一键虚拟整理、打开分块壁纸编辑器、切换场景预设（Ctrl+Alt+1/2/3）或退出。
3. 便携模式已通过 portable.flag 开启，所有配置与数据库均保存在本目录 data\ 下。
4. 任何时候双击「一键恢复系统桌面.cmd」即可立即恢复系统原生桌面图标。
"@
Set-Content -Path (Join-Path $portableStage "README.txt") -Value $readme -Encoding UTF8

Compress-Archive -Path "$portableStage\*" -DestinationPath $portableZip -CompressionLevel Optimal

Write-Host "[2/2] Staging Standard User-Level Installer (No UAC)..." -ForegroundColor Cyan
$payloadDir = Join-Path $userSetupDir "payload"
New-Item -ItemType Directory -Path $payloadDir -Force | Out-Null
Copy-AppPayload $payloadDir

$installScript = @'
<#
.SYNOPSIS
    Installs DeskMaster V1.0 for the current Windows user (%LocalAppData%\Programs\DeskMaster).
    Requires NO administrator / UAC privileges and does NOT silently modify startup items (FR-005).
#>
$ErrorActionPreference = "Stop"
$installDir = Join-Path $env:LOCALAPPDATA "Programs\DeskMaster"
$payloadDir = Join-Path $PSScriptRoot "payload"

Get-Process -Name "DeskMasterCore", "DeskMasterGuard", "DeskMasterUI" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

New-Item -ItemType Directory -Path $installDir -Force | Out-Null
Copy-Item "$payloadDir\*" -Destination $installDir -Recurse -Force

# Create Start Menu shortcut (no desktop clutter, no silent auto-start)
$startMenuDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\桌面大师"
New-Item -ItemType Directory -Path $startMenuDir -Force | Out-Null
$ws = New-Object -ComObject WScript.Shell
$sc = $ws.CreateShortcut((Join-Path $startMenuDir "桌面大师.lnk"))
$sc.TargetPath = Join-Path $installDir "DeskMasterCore.exe"
$sc.WorkingDirectory = $installDir
$sc.Description = "桌面大师 V1.0 原生桌面增强"
$sc.Save()

$scRestore = $ws.CreateShortcut((Join-Path $startMenuDir "恢复系统桌面图标.lnk"))
$scRestore.TargetPath = Join-Path $installDir "DeskMasterCore.exe"
$scRestore.Arguments = "--restore-desktop"
$scRestore.WorkingDirectory = $installDir
$scRestore.Save()

Write-Host "[OK] 桌面大师已安装到：$installDir（无需管理员权限，未修改开机启动项）" -ForegroundColor Green
'@
Set-Content -Path (Join-Path $userSetupDir "install-user.ps1") -Value $installScript -Encoding UTF8

$uninstallScript = @'
<#
.SYNOPSIS
    Uninstalls DeskMaster V1.0 cleanly for the current user.
    FR-125: Strictly restores native desktop icons and NEVER reverse-moves user files.
#>
param([switch]$RemoveUserConfig)
$ErrorActionPreference = "Stop"
$installDir = Join-Path $env:LOCALAPPDATA "Programs\DeskMaster"

if (Test-Path (Join-Path $installDir "DeskMasterCore.exe")) {
    & (Join-Path $installDir "DeskMasterCore.exe") --restore-desktop | Out-Null
}
Get-Process -Name "DeskMasterCore", "DeskMasterGuard", "DeskMasterUI" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

if (Test-Path $installDir) { Remove-Item $installDir -Recurse -Force }
$startMenuDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\桌面大师"
if (Test-Path $startMenuDir) { Remove-Item $startMenuDir -Recurse -Force }

if ($RemoveUserConfig) {
    $dataDir = Join-Path $env:LOCALAPPDATA "DeskMaster"
    if (Test-Path $dataDir) { Remove-Item $dataDir -Recurse -Force }
}
Write-Host "[OK] 桌面大师已卸载，系统原生桌面已恢复，未改动任何用户真实文件。" -ForegroundColor Green
'@
Set-Content -Path (Join-Path $userSetupDir "uninstall-user.ps1") -Value $uninstallScript -Encoding UTF8

$zipSizeMb = [math]::Round((Get-Item $portableZip).Length / 1MB, 2)
Write-Host "`n[OK] Packaging Complete!" -ForegroundColor Green
Write-Host "  Portable ZIP : $portableZip ($zipSizeMb MB)"
Write-Host "  User Setup   : $userSetupDir"

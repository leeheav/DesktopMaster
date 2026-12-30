<#
.SYNOPSIS
    One-command full build & test for DeskMaster V1.0 (C++20 Core/Engine/Guard/Tests + C# WinUI 3 UI).
#>
[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

. (Join-Path $PSScriptRoot "dev-env.ps1")

$preset = if ($Configuration -eq "Release") { "win-x64-release" } else { "win-x64-debug" }
$cppBinDir = Join-Path $RepoRoot "build\$preset\bin"

Push-Location $RepoRoot
try {
    Write-Host "`n[1/4] Configuring C++20 ($preset)..." -ForegroundColor Cyan
    cmake --preset $preset
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

    Write-Host "`n[2/4] Building C++20 targets (Engine, Core, Guard, Tests)..." -ForegroundColor Cyan
    cmake --build --preset $preset
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }

    if (-not $SkipTests) {
        Write-Host "`n[3/4] Running C++ GoogleTest suite (ctest)..." -ForegroundColor Cyan
        ctest --preset $preset
        if ($LASTEXITCODE -ne 0) { throw "ctest failed ($LASTEXITCODE)" }
    } else {
        Write-Host "`n[3/4] Skipping ctest (-SkipTests specified)." -ForegroundColor Yellow
    }

    Write-Host "`n[4/4] Building C# WinUI 3 subprocess (DeskMasterUI)..." -ForegroundColor Cyan
    $uiProj = Join-Path $RepoRoot "apps\DeskMasterUI\DeskMasterUI.csproj"
    $uiOutDir = Join-Path $RepoRoot "build\$preset\ui"
    dotnet build $uiProj -c $Configuration -p:Platform=x64 "-p:DeskMasterNativeBinDir=$cppBinDir" "-p:OutDir=$uiOutDir\"
    if ($LASTEXITCODE -ne 0) { throw "DeskMasterUI dotnet build failed ($LASTEXITCODE)" }

    Write-Host "`n[OK] Full build succeeded!" -ForegroundColor Green
    Write-Host "  C++ Binaries : $cppBinDir"
    Write-Host "  UI Subprocess: $uiOutDir"
} finally {
    Pop-Location
}

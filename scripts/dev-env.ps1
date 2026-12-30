<#
.SYNOPSIS
    Initializes DeskMaster x64 MSVC + CMake + Ninja + .NET development environment
    with all caches redirected to E:\DeskMasterCache to protect C: drive space.
#>
[CmdletBinding()]
param(
    [string]$CacheRoot = "E:\DeskMasterCache"
)

$ErrorActionPreference = "Stop"

# Locate freshly installed tools from Machine + User PATH before calling cmd.exe
$machinePath = [System.Environment]::GetEnvironmentVariable("Path", "Machine")
$userPath = [System.Environment]::GetEnvironmentVariable("Path", "User")
$fullPath = "$machinePath;$userPath"
$env:Path = $fullPath

$toolDirs = New-Object System.Collections.Generic.List[string]
foreach ($exe in @("cmake", "ninja", "dotnet", "git")) {
    $cmd = Get-Command $exe -ErrorAction SilentlyContinue
    if ($cmd) {
        $dir = Split-Path -Parent $cmd.Source
        if (-not $toolDirs.Contains($dir)) {
            $toolDirs.Add($dir)
        }
    }
}

# Redirect C++ FetchContent deps & NuGet caches to E: drive (pure ASCII path)
$dirs = @(
    "$CacheRoot\deps",
    "$CacheRoot\nuget\packages",
    "$CacheRoot\nuget\http-cache",
    "$CacheRoot\nuget\plugins-cache"
)
foreach ($d in $dirs) {
    if (-not (Test-Path $d)) {
        New-Item -ItemType Directory -Path $d -Force | Out-Null
    }
}

$env:DESKMASTER_DEPS_CACHE = "$CacheRoot\deps"
$env:NUGET_PACKAGES = "$CacheRoot\nuget\packages"
$env:NUGET_HTTP_CACHE_PATH = "$CacheRoot\nuget\http-cache"
$env:NUGET_PLUGINS_CACHE_PATH = "$CacheRoot\nuget\plugins-cache"

# Locate Visual Studio via vswhere
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found. Please install Visual Studio with MSVC x64."
}
$vsPath = & $vswhere -latest -products * -property installationPath
if (-not $vsPath) {
    throw "No Visual Studio installation found."
}

# Import MSVC x64 toolchain environment variables via vcvars64.bat
$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat not found at $vcvars"
}

$preserveVars = @("DESKMASTER_DEPS_CACHE", "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_PLUGINS_CACHE_PATH")
$envDump = cmd.exe /c "`"$vcvars`" >nul 2>&1 && set"
foreach ($line in $envDump) {
    if ($line -match "^([^=]+)=(.*)$") {
        $name = $matches[1]
        $val = $matches[2]
        if ($name -notin $preserveVars) {
            [System.Environment]::SetEnvironmentVariable($name, $val, "Process")
        }
    }
}

# Guarantee cmake, ninja, dotnet, git stay at front of PATH even if cmd.exe had long PATH entries
if ($toolDirs.Count -gt 0) {
    $env:Path = ($toolDirs -join ";") + ";" + $env:Path
}

Write-Host "[DeskMaster] Dev environment ready:" -ForegroundColor Green
Write-Host "  VS Path    : $vsPath"
Write-Host "  Cache Root : $CacheRoot"
Write-Host "  CMake      : $((Get-Command cmake).Source)"
Write-Host "  Ninja      : $((Get-Command ninja).Source)"
Write-Host "  DotNet     : $((Get-Command dotnet).Source)"

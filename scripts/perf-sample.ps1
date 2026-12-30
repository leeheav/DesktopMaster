<#
.SYNOPSIS
    DeskMaster automated performance & handle baseline sampler (T0.7).
    Samples CPU %, Private Working Set (MB), Kernel Handles, GDI Objects, and USER Objects.
.EXAMPLE
    .\scripts\perf-sample.ps1 -ProcessNames @("DeskMasterCore", "DeskMasterGuard") -DurationSeconds 30 -IntervalSeconds 2
#>
[CmdletBinding()]
param(
    [string]$ProcessNames = "DeskMasterCore,DeskMasterGuard",
    [int]$DurationSeconds = 10,
    [int]$IntervalSeconds = 1,
    [string]$OutputCsv = ""
)

$ErrorActionPreference = "Stop"
$nameList = $ProcessNames.Split(',', [System.StringSplitOptions]::RemoveEmptyEntries) | ForEach-Object { $_.Trim() }

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class Win32GuiResources {
    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint GetGuiResources(IntPtr hProcess, uint uiFlags);
    public const uint GR_GDIOBJECTS = 0;
    public const uint GR_USEROBJECTS = 1;
}
"@

$cpuCores = [Environment]::ProcessorCount
$records = New-Object System.Collections.Generic.List[object]
$prevCpu = @{}
$prevTime = @{}

$endTime = (Get-Date).AddSeconds($DurationSeconds)
Write-Host "[DeskMaster Perf] Sampling $($nameList -join ', ') for ${DurationSeconds}s (interval ${IntervalSeconds}s, cores=$cpuCores)..." -ForegroundColor Cyan

do {
    $now = Get-Date
    foreach ($name in $nameList) {
        $procs = Get-Process -Name $name -ErrorAction SilentlyContinue
        foreach ($p in $procs) {
            $pidKey = "$($p.Id)"
            $cpuSec = $p.TotalProcessorTime.TotalSeconds
            $cpuPct = 0.0
            if ($prevCpu.ContainsKey($pidKey)) {
                $dt = ($now - $prevTime[$pidKey]).TotalSeconds
                if ($dt -gt 0) {
                    $cpuPct = [math]::Round((($cpuSec - $prevCpu[$pidKey]) / ($dt * $cpuCores)) * 100.0, 3)
                }
            }
            $prevCpu[$pidKey] = $cpuSec
            $prevTime[$pidKey] = $now

            # Query accurate Private Working Set via performance counter fallback to PrivateMemorySize64
            $privateMb = [math]::Round($p.PrivateMemorySize64 / 1MB, 2)
            $wsMb = [math]::Round($p.WorkingSet64 / 1MB, 2)
            $gdi = 0
            $userObj = 0
            try {
                $gdi = [Win32GuiResources]::GetGuiResources($p.Handle, [Win32GuiResources]::GR_GDIOBJECTS)
                $userObj = [Win32GuiResources]::GetGuiResources($p.Handle, [Win32GuiResources]::GR_USEROBJECTS)
            } catch {
                # Handle access may fail if process exited mid-sample
            }

            $rec = [PSCustomObject]@{
                Timestamp       = $now.ToString("yyyy-MM-dd HH:mm:ss.fff")
                ProcessName     = $p.ProcessName
                PID             = $p.Id
                CpuPercent      = $cpuPct
                PrivateMemMB    = $privateMb
                WorkingSetMB    = $wsMb
                Handles         = $p.HandleCount
                GdiObjects      = $gdi
                UserObjects     = $userObj
            }
            $records.Add($rec)
        }
    }

    if ((Get-Date) -lt $endTime) {
        Start-Sleep -Seconds $IntervalSeconds
    }
} while ((Get-Date) -lt $endTime)

if ($records.Count -eq 0) {
    Write-Warning "No matching processes found during sampling window."
    exit 0
}

$records | Format-Table -AutoSize

Write-Host "`n=== Summary by Process ===" -ForegroundColor Green
$records | Group-Object ProcessName | ForEach-Object {
    $grp = $_.Group
    [PSCustomObject]@{
        ProcessName     = $_.Name
        Samples         = $grp.Count
        AvgCpuPct       = [math]::Round(($grp | Measure-Object CpuPercent -Average).Average, 3)
        MaxCpuPct       = [math]::Round(($grp | Measure-Object CpuPercent -Maximum).Maximum, 3)
        AvgPrivateMemMB = [math]::Round(($grp | Measure-Object PrivateMemMB -Average).Average, 2)
        MaxPrivateMemMB = [math]::Round(($grp | Measure-Object PrivateMemMB -Maximum).Maximum, 2)
        MaxHandles      = ($grp | Measure-Object Handles -Maximum).Maximum
        MaxGdi          = ($grp | Measure-Object GdiObjects -Maximum).Maximum
        MaxUser         = ($grp | Measure-Object UserObjects -Maximum).Maximum
    }
} | Format-Table -AutoSize

if (-not [string]::IsNullOrWhiteSpace($OutputCsv)) {
    $records | Export-Csv -Path $OutputCsv -NoTypeInformation -Encoding UTF8
    Write-Host "Saved CSV report to: $OutputCsv" -ForegroundColor Cyan
}

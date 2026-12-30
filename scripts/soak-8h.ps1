<#
.SYNOPSIS
    DeskMaster 8-Hour Continuous Stability & Leak Soak Harness (NFR-P08).
    Samples CPU %, Private Memory (MB), Working Set, Handles, GDI & USER objects every 60 seconds.
#>
[CmdletBinding()]
param(
    [int]$Hours = 8,
    [int]$IntervalSeconds = 60,
    [string]$ReportPath = "E:\DeskMasterCache\deskmaster-soak-report.csv"
)

$durationSec = $Hours * 3600
Write-Host "[DeskMaster Soak] Starting ${Hours}h soak test (interval=${IntervalSeconds}s, output=$ReportPath)..." -ForegroundColor Cyan
pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "perf-sample.ps1") `
    -ProcessNames "DeskMasterCore,DeskMasterGuard" `
    -DurationSeconds $durationSec `
    -IntervalSeconds $IntervalSeconds `
    -OutputCsv $ReportPath

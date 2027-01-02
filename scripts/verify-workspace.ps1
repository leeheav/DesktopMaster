#Requires -Version 7.4
# Exercise the real Core message loop and pipe in an isolated portable workspace.
[CmdletBinding()]
param([ValidateSet("Debug", "Release")][string]$Configuration = "Release")

$ErrorActionPreference = 'Stop'
$bin = Join-Path $PSScriptRoot "..\build\win-x64-$Configuration\bin"
if (Get-Process -Name DeskMasterCore -ErrorAction SilentlyContinue) {
    throw "DeskMasterCore is already running. This test needs the single-instance mutex."
}
$suffix = [guid]::NewGuid().ToString('N')
$build = (Resolve-Path -LiteralPath "$PSScriptRoot\..\build").Path
$testRoot = Join-Path $build "workspace-test-$suffix"
$root = (New-Item -ItemType Directory -Path $testRoot).FullName
$process = $null
$pipe = $null

function Start-TestCore {
    $script:process = Start-Process -FilePath "$root\DeskMasterCore.exe" -WindowStyle Hidden -PassThru `
        -ArgumentList "--no-hide-icons", "--pipe-suffix=$suffix" -WorkingDirectory $root
    $deadline = [datetime]::UtcNow.AddSeconds(12)
    do {
        if ($process.HasExited) { throw "Core exited prematurely ($($process.ExitCode))" }
        $name = Get-ChildItem "\\.\pipe\" | Where-Object Name -Like "DeskMaster_IPC_v1_*_$suffix" | Select-Object -First 1
        if ($name) {
            $script:pipe = [IO.Pipes.NamedPipeClientStream]::new('.', $name.Name, 'InOut', 'Asynchronous')
            $pipe.Connect(3000)
            return
        }
        Start-Sleep -Milliseconds 50
    } while ([datetime]::UtcNow -lt $deadline)
    throw "No Core pipe"
}

function Invoke-TestRequest([string]$method, [hashtable]$fields = @{}, [switch]$ExpectError) {
    $fields.method = $method
    $body = [Text.Encoding]::UTF8.GetBytes(($fields | ConvertTo-Json -Compress -Depth 8))
    $header = [byte[]](0x4D, 0x44, 1, 1, 42, 0, 0, 0) + [BitConverter]::GetBytes($body.Length)
    $pipe.Write([byte[]]$header)
    $pipe.Write($body)
    $timeout = [Threading.CancellationTokenSource]::new(12000)
    try {
        $reply = [byte[]]::new(12)
        $pipe.ReadExactlyAsync($reply, 0, 12, $timeout.Token).AsTask().GetAwaiter().GetResult() | Out-Null
        $length = [BitConverter]::ToUInt32($reply, 8)
        if ([BitConverter]::ToUInt32($reply, 0) -ne 0x0201444D -or
            [BitConverter]::ToUInt32($reply, 4) -ne 42 -or $length -gt 4MB) {
            throw "Unexpected IPC response header"
        }
        $payload = [byte[]]::new($length)
        $pipe.ReadExactlyAsync($payload, 0, $length, $timeout.Token).AsTask().GetAwaiter().GetResult() | Out-Null
        $response = [Text.Encoding]::UTF8.GetString($payload) | ConvertFrom-Json
        if ($response.ok -eq $ExpectError.IsPresent) { throw "$method returned $response" }
        return $response
    } finally {
        $timeout.Dispose()
    }
}

function Stop-TestCore {
    $null = Invoke-TestRequest 'core.shutdown'
    $pipe.Dispose()
    if (!$process.WaitForExit(10000) -or $process.ExitCode -ne 0) { throw "Core shutdown failed" }
}

try {
    Copy-Item -LiteralPath "$bin\DeskMasterCore.exe", "$bin\DeskMasterEngine.dll" -Destination $root
    $null = New-Item -ItemType File -Path "$root\portable.flag"
    $null = New-Item -ItemType Directory -Path "$root\data", "$root\portal"
    '{"schemaVersion":1,"app":{"hideNativeDesktopIcons":false},"activeProfileId":"profile-game"}' |
        Set-Content -LiteralPath "$root\data\config.json" -Encoding utf8
    Start-TestCore
    $initial = Invoke-TestRequest 'core.getRuntimeState'
    if (!$initial.portableMode -or $initial.nativeIconsHidden -or $initial.fencesVisible -or !$initial.desktopClickRegistered) {
        throw "Unexpected startup state"
    }
    $group = (Invoke-TestRequest 'group.createVirtual' @{title='测试卡片'}).groupId
    $portal = (Invoke-TestRequest 'group.createPortal' @{directory="$root\portal"}).groupId
    $null = Invoke-TestRequest 'group.resize' @{groupId=$group;width=0.32;height=0.38}
    $null = Invoke-TestRequest 'group.resize' @{groupId=$group;width=-1;height=0.2} -ExpectError
    $tools = (Invoke-TestRequest 'tool.list').tools
    if ($tools.Count -lt 7) { throw 'Missing tool definitions' }
    $null = Invoke-TestRequest 'tool.create' @{toolId='unknown'} -ExpectError
    foreach ($tool in $tools) {
        $null = Invoke-TestRequest 'tool.create' @{toolId=$tool.id}
    }
    $selected = @((Invoke-TestRequest 'desktop.items').items | Select-Object -First 2 -ExpandProperty id)
    if ($selected.Count) {
        $null = Invoke-TestRequest 'group.assign' @{itemIds=$selected;groupId=$portal} -ExpectError
        $null = Invoke-TestRequest 'group.assign' @{itemIds=$selected;newTitle='手动分组'}
        $null = Invoke-TestRequest 'group.assign' @{itemIds=$selected;groupId=$group}
    }
    $null = Invoke-TestRequest 'theme.apply' @{themeId='theme-nordic-sage';staticBlurEnabled=$false;groupCornerRadiusDip=6.5}
    $null = Invoke-TestRequest 'profile.switch' @{profileId='profile-game'}
    $deadline = [datetime]::UtcNow.AddSeconds(5)
    do {
        Start-Sleep -Milliseconds 100
        $saved = Invoke-TestRequest 'core.getRuntimeState'
    } while ($saved.configDirty -and [datetime]::UtcNow -lt $deadline)
    if ($saved.configDirty -or $saved.configRevision -le $initial.configRevision) { throw "Automatic save failed" }
    if ((Invoke-TestRequest 'config.backupStatus').manual) { throw 'Unexpected manual restore point' }
    $manual = Invoke-TestRequest 'config.save'
    if ($manual.configRevision -le $saved.configRevision) { throw 'Explicit save did not commit the live workspace' }
    $null = Invoke-TestRequest 'config.exportFile' @{targetPath="$root\data\config.json"} -ExpectError
    $null = Invoke-TestRequest 'config.exportFile' @{targetPath="$root\snapshot.json"}
    $null = Invoke-TestRequest 'group.delete' @{groupId=$group}
    $edited = Invoke-TestRequest 'core.getRuntimeState'
    $null = Invoke-TestRequest 'config.previewImport' @{slot='previous'} -ExpectError
    '{"schemaVersion":1,"app":{}}' | Set-Content -LiteralPath "$root\missing-workspace.json" -Encoding utf8
    $null = Invoke-TestRequest 'config.importFile' @{sourcePath="$root\missing-workspace.json"} -ExpectError
    $preview = Invoke-TestRequest 'config.previewImport' @{sourcePath="$root\snapshot.json"}
    if ($preview.added -ne 1 -or $preview.toolCount -ne $tools.Count -or !$preview.hideAll -or
        (Invoke-TestRequest 'core.getRuntimeState').groupCount -ne $edited.groupCount) {
        throw 'Preview was inaccurate or applied prematurely'
    }
    $null = Invoke-TestRequest 'config.importFile' @{previewId=($preview.previewId + 1)} -ExpectError
    $null = Invoke-TestRequest 'config.importFile' @{previewId=$preview.previewId}
    $null = Invoke-TestRequest 'config.importFile' @{previewId=$preview.previewId} -ExpectError
    $status = Invoke-TestRequest 'config.backupStatus'
    if ($status.groupCount -ne $saved.groupCount -or $status.previous.groupCount -ne $edited.groupCount -or
        $status.manual.groupCount -ne $saved.groupCount) { throw 'Restore point counts are wrong' }
    $rollback = Invoke-TestRequest 'config.previewImport' @{slot='previous'}
    $null = Invoke-TestRequest 'config.importFile' @{previewId=$rollback.previewId}
    if ((Invoke-TestRequest 'core.getRuntimeState').groupCount -ne $edited.groupCount) { throw 'Rollback failed' }
    $manualPreview = Invoke-TestRequest 'config.previewImport' @{slot='manual'}
    $null = Invoke-TestRequest 'config.importFile' @{previewId=$manualPreview.previewId}
    $null = Invoke-TestRequest 'config.importFile' @{sourcePath="$root\snapshot.json"}
    $null = Invoke-TestRequest 'group.rename' @{groupId=$group;newTitle='重启验证'}
    Stop-TestCore

    Start-TestCore
    $state = Invoke-TestRequest 'core.getRuntimeState'
    $status = Invoke-TestRequest 'config.backupStatus'
    if (!$status.manual -or !$status.previous) { throw 'Missing restore points after restart' }
    $theme = Invoke-TestRequest 'theme.list'
    $groups = (Invoke-TestRequest 'group.list').groups
    if ($state.activeProfileId -ne 'profile-game' -or $state.fencesVisible -or
        $theme.activeThemeId -ne 'theme-nordic-sage' -or $theme.activeStaticBlurEnabled -or
        $theme.activeGroupCornerRadiusDip -ne 6.5 -or ($groups | Where-Object id -eq $group).title -ne '重启验证') {
        throw "Workspace changed after restart"
    }
    $resized = $groups | Where-Object id -eq $group
    if ([math]::Abs($resized.width - 0.32) -gt 0.01 -or [math]::Abs($resized.height - 0.38) -gt 0.01) {
        throw 'Resized card did not survive restart'
    }
    $restored = @($groups | Where-Object type -eq 'tool' | Select-Object -ExpandProperty toolId)
    if (Compare-Object $tools.id $restored) { throw 'Tool cards did not survive restart' }
    if ($selected.Count) {
        $assigned = @((Invoke-TestRequest 'desktop.items').items | Where-Object {
            $_.id -in $selected -and $_.manual -and $_.group -eq '重启验证'
        })
        if ($assigned.Count -ne $selected.Count) { throw 'Manual assignments were lost' }
        $null = Invoke-TestRequest 'group.assign' @{itemIds=$selected;release=$true}
    }
    'test' | Set-Content -LiteralPath "$root\portal\sample.txt"
    $deadline = [datetime]::UtcNow.AddSeconds(5)
    do {
        Start-Sleep -Milliseconds 100
        $entry = (Invoke-TestRequest 'group.list').groups | Where-Object id -eq $portal
    } while ($entry.itemCount -ne 1 -and [datetime]::UtcNow -lt $deadline)
    if ($entry.itemCount -ne 1) { throw "Restored portal is not watching its directory" }
    $null = Invoke-TestRequest 'group.delete' @{groupId=$portal}
    if (!(Test-Path -LiteralPath "$root\portal\sample.txt")) { throw "Portal deletion removed a file" }
    $null = Invoke-TestRequest 'group.rename' @{groupId=$group;newTitle=@('invalid')} -ExpectError
    $null = Invoke-TestRequest 'config.importFile' @{sourcePath="$root\portal\sample.txt"} -ExpectError
    $null = Invoke-TestRequest 'config.reloadAndApply'
    if ((Invoke-TestRequest 'core.getRuntimeState').portalCount -ne 0) { throw "Deleted portal returned" }
    Stop-TestCore
    Write-Host "Core workspace and IPC integration checks passed."
} finally {
    if ($pipe) { $pipe.Dispose() }
    if ($process -and !$process.HasExited) {
        $process.Kill()
        $process.WaitForExit()
    }
    if ((Resolve-Path -LiteralPath $root).Path -eq $testRoot -and
        (Split-Path -Parent $root) -eq $build) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}

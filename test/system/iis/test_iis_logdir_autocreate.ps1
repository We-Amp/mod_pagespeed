# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# test_iis_logdir_autocreate.ps1 - Pins the contract for the log folder of the
# shipped configuration (LogDir ...\We-Amp\PageSpeed\logs) on IIS:
#
#   1. The installer makes the folder, with the right to write for the
#      application pools (Product.wxs, GrantLogAcl), and the worker process
#      writes its statistics logs there.
#   2. The application pools can make nothing in the folder above it,
#      ...\We-Amp\PageSpeed, which holds the configuration
#      (Product.wxs, SecureDataFolders). So a log folder that somebody
#      removed does not come back by itself; a repair or an upgrade makes it
#      again. AutoCreateLogDir is for folders below ...\PageSpeed\logs\.
#   3. A missing log folder is not fatal: the site is still optimized, and no
#      X-Pagespeed-Init-Status appears. Only the history of the statistics
#      is not kept.
#   4. When the folder is back, the worker writes there again.
#
# Config path: resolved at runtime via FindConfigFile(<site app physical path>)
# = <site root>\pagespeed.config (the file the module actually reads), not the
# legacy ProgramData/IISWebSpeed path the old default pointed at.
#
# The folder is renamed and later put back under its name, so that it keeps
# the rights that the installer gave it: a folder made by this script would
# get other ones. An interrupted run is put right at the next start.
#
# Pre-conditions (the test asserts these and aborts cleanly if absent):
#   - PageSpeed IIS module already installed + registered
#   - Default IIS site responding on http://localhost/
#   - Healthy state at script entry: X-Page-Speed header present,
#     no X-Pagespeed-Init-Status
#
# Run as Administrator (the service, appcmd recycle and the rename in
# ProgramData require it).

[CmdletBinding()]
param(
    [string]$Url = "http://localhost/",
    # Empty -> auto-resolve the config the module actually reads at request time
    # via FindConfigFile(<app physical path of $SiteName>) = <site root>\
    # pagespeed.config. The old default pointed at the ProgramData/IISWebSpeed
    # copy the module does NOT read at request time, so the
    # precondition spuriously failed "pagespeed.config not found".
    [string]$ConfigPath = "",
    [string]$SiteName = "Default Web Site",
    [string]$AppPool = "DefaultAppPool",
    [string]$LogDir = "C:\ProgramData\We-Amp\PageSpeed\logs",
    [int]$PollSeconds = 30
)

$ErrorActionPreference = 'Stop'
$appcmd = "$env:SystemRoot\system32\inetsrv\appcmd.exe"

# Resolve the config file the IIS module reads at request time, mirroring
# pagespeed/iis/iis_configuration.h FindConfigFile(): <appPhysicalPath>\
# pagespeed.config else <appPhysicalPath>\iiswebspeed.config. appcmd may return
# an unexpanded %SystemDrive%, so expand it.
function Resolve-ModuleConfigPath {
    param([string]$site)
    $raw = (& $appcmd list vdir "$site/" /text:physicalPath) 2>$null
    if (-not $raw) { return $null }
    $dir = [System.Environment]::ExpandEnvironmentVariables($raw.Trim())
    $primary = Join-Path $dir "pagespeed.config"
    if (Test-Path -LiteralPath $primary) { return $primary }
    $fallback = Join-Path $dir "iiswebspeed.config"
    if (Test-Path -LiteralPath $fallback) { return $fallback }
    return $primary
}

function Get-PsResponse {
    param([string]$u)
    try {
        return Invoke-WebRequest -Uri $u -UseBasicParsing -TimeoutSec 5
    } catch {
        return $null
    }
}

function Get-PsHeaders {
    param([string]$u)
    $r = Get-PsResponse -u $u
    if ($r) { return $r.Headers } else { return $null }
}

function Wait-ForHeader {
    param(
        [string]$u,
        [string]$name,
        [string]$expectedValue = $null,
        [bool]$expectPresent = $true,
        [int]$timeoutSec = 30
    )
    $elapsed = 0
    while ($elapsed -lt $timeoutSec) {
        $h = Get-PsHeaders -u $u
        if ($h) {
            $v = $h[$name]
            if ($expectPresent) {
                if ($v) {
                    if (-not $expectedValue -or $v -eq $expectedValue) { return $v }
                }
            } else {
                if (-not $v) { return $null }
            }
        }
        Start-Sleep -Seconds 2
        $elapsed += 2
    }
    return [string]::Empty  # sentinel: poll timed out
}

function Recycle-AppPool {
    param([string]$pool)
    & "$env:SystemRoot\system32\inetsrv\appcmd.exe" recycle apppool /apppool.name:$pool | Out-Null
    Start-Sleep -Seconds 3
}

function Stop-W3SVC {
    Stop-Service -Name W3SVC -Force -ErrorAction SilentlyContinue
    # Give w3wp.exe a moment to exit, so that it lets go of its log files.
    Start-Sleep -Seconds 2
}

function Start-W3SVC {
    Start-Service -Name W3SVC -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 3
}

# w3wp may hold its log files for a moment after W3SVC stops, so try again.
function Move-Folder {
    param([string]$from, [string]$to)
    for ($i = 0; $i -lt 10; $i++) {
        try { Move-Item -LiteralPath $from -Destination $to -ErrorAction Stop; return }
        catch { $why = $_.Exception.Message; Start-Sleep -Seconds 2 }
    }
    throw "Failed to rename $from to ${to}: $why"
}

# The statistics logs of the worker. The first sample is written when the
# site starts.
function Wait-ForStatsLog {
    param([int]$timeoutSec)
    for ($elapsed = 0; $elapsed -le $timeoutSec; $elapsed += 2) {
        Get-PsResponse -u $Url | Out-Null
        $logs = @(Get-ChildItem -LiteralPath $LogDir -Filter 'stats_log_*' -File -ErrorAction SilentlyContinue | Where-Object { $_.Length -gt 0 })
        if ($logs.Count) { return $logs[0].Name }
        Start-Sleep -Seconds 2
    }
    return $null
}

$parent = Split-Path -Parent $LogDir
$aside = "$LogDir.test-aside"

# Defined before the trap that calls it.
$restored = $false
function Restore-AllState {
    if ($script:restored) { return }
    if (Test-Path -LiteralPath $aside) {
        Stop-W3SVC
        # Only what this test's own worker made can be there.
        if (Test-Path -LiteralPath $LogDir) { Remove-Item -LiteralPath $LogDir -Recurse -Force }
        Move-Folder -from $aside -to $LogDir
    }
    Start-W3SVC   # leave W3SVC up on every exit path
    Recycle-AppPool -pool $AppPool
    $script:restored = $true
}
trap { Restore-AllState; break }

# --- Setup: an earlier run that was interrupted left the folder aside ---
if (Test-Path -LiteralPath $aside) {
    Write-Host "Putting back the log folder of an interrupted run."
    Restore-AllState
    $restored = $false
}

# --- Pre-conditions ---
Write-Host "=== Pre-conditions ==="
if (-not $ConfigPath) {
    $ConfigPath = Resolve-ModuleConfigPath -site $SiteName
    Write-Host "Resolved module config (FindConfigFile of '$SiteName'): $ConfigPath"
}
if (-not $ConfigPath -or -not (Test-Path -LiteralPath $ConfigPath)) {
    Write-Error "pagespeed.config not found at '$ConfigPath' (resolved from site '$SiteName' physical path; is the PageSpeed IIS module installed?)"
    exit 2
}
$baseline = Get-PsHeaders -u $Url
if (-not $baseline) {
    Write-Error "Cannot reach $Url - IIS not responding."
    exit 2
}
if (-not $baseline["X-Page-Speed"]) {
    Write-Host "::warning::Baseline did not show X-Page-Speed header on first poll. Module may still be initializing; continuing - the checks below poll."
}

try {
    Write-Host ""
    Write-Host "=== The installed log folder ==="
    if (-not (Test-Path -LiteralPath $LogDir -PathType Container)) {
        throw "The installer did not make the log folder: $LogDir"
    }
    if ((Get-Item -LiteralPath $LogDir -Force).Attributes -match 'ReparsePoint') {
        throw "The log folder is a link: $LogDir"
    }
    # IIS_IUSRS, NETWORK SERVICE and LOCAL SERVICE.
    $pools = @('S-1-5-32-568', 'S-1-5-20', 'S-1-5-19')
    $rights = @{}
    foreach ($folder in @($LogDir, $parent)) {
        foreach ($sid in $pools) { $rights["$folder $sid"] = 0 }
        foreach ($rule in (Get-Acl -LiteralPath $folder).GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])) {
            if ($rule.AccessControlType -ne 'Allow') { continue }
            if ($rule.PropagationFlags -band [Security.AccessControl.PropagationFlags]::InheritOnly) { continue }
            $key = "$folder $($rule.IdentityReference.Value)"
            if ($rights.ContainsKey($key)) { $rights[$key] = $rights[$key] -bor [int]$rule.FileSystemRights }
        }
    }
    $need = [int][Security.AccessControl.FileSystemRights]'ReadAndExecute, Write'
    $write = [int][Security.AccessControl.FileSystemRights]'Write, Delete, DeleteSubdirectoriesAndFiles, ChangePermissions, TakeOwnership'
    foreach ($sid in $pools) {
        if (($rights["$LogDir $sid"] -band $need) -ne $need) {
            throw "$sid cannot write in the log folder: $((& icacls.exe $LogDir) -join ' ')"
        }
        if ($rights["$parent $sid"] -band $write) {
            throw "$sid has more rights than intended on ${parent}: $((& icacls.exe $parent) -join ' ')"
        }
    }
    Write-Host "PASS: the application pools can write in $LogDir, and not in $parent."

    Write-Host ""
    Write-Host "=== The worker writes its statistics logs there ==="
    # Without the old files, so that the file found is a new one.
    Stop-W3SVC
    for ($i = 0; $i -lt 10; $i++) {
        Remove-Item -Path (Join-Path $LogDir 'stats_log_*') -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path -Path (Join-Path $LogDir 'stats_log_*'))) { break }
        Start-Sleep -Seconds 2
    }
    if (Test-Path -Path (Join-Path $LogDir 'stats_log_*')) { throw "The old statistics logs in $LogDir cannot be removed." }
    Start-W3SVC
    $log = Wait-ForStatsLog -timeoutSec $PollSeconds
    if (-not $log) { throw "The worker wrote no statistics log in $LogDir within ${PollSeconds}s." }
    Write-Host "PASS: the worker wrote $log."

    Write-Host ""
    Write-Host "=== Without the log folder the site is still optimized ==="
    Stop-W3SVC
    Move-Folder -from $LogDir -to $aside
    Start-W3SVC
    $xps = Wait-ForHeader -u $Url -name "X-Page-Speed" -timeoutSec $PollSeconds
    if (-not $xps) { throw "Without the log folder: no X-Page-Speed within ${PollSeconds}s." }
    # Longer than the worker needed above for its first log.
    for ($i = 0; $i -lt 5; $i++) {
        Start-Sleep -Seconds 2
        $r = Get-PsResponse -u $Url
        if (-not $r -or $r.StatusCode -ne 200) { throw "Without the log folder: the site does not answer with 200." }
        if (-not $r.Headers["X-Page-Speed"]) { throw "Without the log folder: X-Page-Speed is gone." }
        if ($r.Headers["X-Pagespeed-Init-Status"]) {
            throw "Without the log folder: X-Pagespeed-Init-Status is '$($r.Headers["X-Pagespeed-Init-Status"])'."
        }
    }
    if (Test-Path -LiteralPath $LogDir) {
        throw "The worker made $LogDir itself, so it can write in $parent, next to the configuration."
    }
    Write-Host "PASS: HTTP 200, X-Page-Speed=$xps, no init status, and the worker made no folder in $parent."

    # A log found after this is a new one.
    Remove-Item -Path (Join-Path $aside 'stats_log_*') -Force
    Restore-AllState

    # ============================================================
    # Post-restore sanity: healthy state returns.
    # ============================================================
    Write-Host ""
    Write-Host "=== Asserting healthy state restored ==="
    $cleared = Wait-ForHeader -u $Url -name "X-Pagespeed-Init-Status" `
                              -expectPresent $false -timeoutSec $PollSeconds
    if ($cleared -eq [string]::Empty) {
        $h = Get-PsHeaders -u $Url
        $obs = if ($h) { $h["X-Pagespeed-Init-Status"] } else { "<no response>" }
        throw ("Post-restore: X-Pagespeed-Init-Status did not clear within " +
               "${PollSeconds}s; observed '$obs'.")
    }
    $xps = Wait-ForHeader -u $Url -name "X-Page-Speed" -timeoutSec $PollSeconds
    if (-not $xps) {
        throw "Post-restore: X-Page-Speed did not return within ${PollSeconds}s."
    }
    $log = Wait-ForStatsLog -timeoutSec $PollSeconds
    if (-not $log) { throw "Post-restore: the worker wrote no statistics log in $LogDir within ${PollSeconds}s." }
    Write-Host "PASS: healthy state restored (X-Page-Speed=$xps), and the worker wrote $log again."

    Write-Host ""
    Write-Host "=== test_iis_logdir_autocreate.ps1: ALL PASS ==="
    exit 0
}
finally {
    # The trap handles terminating errors; this is for every other way out.
    Restore-AllState
}

# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Which optimizer worker Start-OptimizerWorker.ps1 may stop. Dot-sourced by
# that script and by OptimizerWorkerOwner_test.ps1; defines functions only.
#
# The worker always takes the same directory (-Root) and management port, so
# a host runs one at a time. When it starts one, Start-OptimizerWorker.ps1
# writes an owner record next to the pid file: the runner and the job that
# started it, and the process's start time, which tells the worker from a
# later process that was given the same number.
#
# The rule, on start:
#   * no record, or a record whose process is gone or is no longer that
#     worker: nothing is running; the record is dropped, nothing is signalled.
#   * a running worker that THIS runner started: a runner runs one job at a
#     time, so it is left over from an earlier job of this runner that ended
#     before its stop step ran (a cancelled job, a lost runner process). It
#     is stopped, and the start goes on.
#   * a running worker that another runner started, or one without a
#     readable owner record (written by an older version of the script, or
#     not by this script at all): it may be serving another job right now.
#     The start fails and signals nothing. Two runners that take IIS jobs on
#     one host are not supported (docs/ci/runner-environment.md); this makes
#     such a setup fail loudly instead of stopping the other job's worker.
#   * a worker that has run from the root for longer than any job lasts is
#     NOT treated as stale on age alone: nothing else says whose it is.
# On stop, only the worker of this very job (runner, run, attempt and job) is
# stopped; any other is left running.
#
# The decision keys only on the owner record and a live process verified
# against it (or any live factory_worker run from the root). Files an earlier
# run left there (logs, the release and volume directories, an old pid file
# with no record) never block a start: with no live worker the start goes on.
#
# A process is ended only through the Process object that was just verified,
# and that object pins the process's handle before anything is checked (see
# Get-WorkerProcessInfoOf), so the signal reaches the process that was
# checked even if its number is reused in between.
#
# Compatible with Windows PowerShell 5.1.

# The runner this script runs on: the Actions runner's name and its own
# temporary directory (two runners registered under one name on one host
# still differ there), or the account on the computer when run by hand.
function Get-WorkerRunnerId {
    if ($env:RUNNER_NAME) { return "runner:$($env:RUNNER_NAME)@$($env:RUNNER_TEMP)" }
    return "local:$($env:COMPUTERNAME)\$($env:USERNAME)"
}

# The job this script runs in: the runner, and the run, attempt and job.
function Get-WorkerJobId {
    return "$(Get-WorkerRunnerId)|$($env:GITHUB_RUN_ID)|$($env:GITHUB_RUN_ATTEMPT)|$($env:GITHUB_JOB)"
}

# What is known about a process object: its name, executable path and start
# time (UTC ticks); the object itself rides along as Process, so a verified
# process is ended through it. A Process object opens the process only when
# first asked for something that needs a handle, and then keeps that handle:
# reading .Handle first pins it, so the checks and a later Kill() all act on
# the one process the handle names. When the handle cannot be had (access
# denied, the process has exited), Pinned is false and the process is never
# taken for a recorded worker, so it is never signalled.
function Get-WorkerProcessInfoOf($Proc) {
    if (-not $Proc) { return $null }
    $pinned = $false
    try { $pinned = [bool]$Proc.Handle } catch { }
    $started = 0
    try { $started = $Proc.StartTime.ToUniversalTime().Ticks } catch { }
    return @{
        Name = $Proc.ProcessName; Path = "$($Proc.Path)"; StartTicks = [long]$started
        Pinned = $pinned; Process = $Proc
    }
}

# The same for a process number, or $null when there is no such process.
function Get-WorkerProcessInfo([int]$ProcessId) {
    if ($ProcessId -le 0) { return $null }
    return Get-WorkerProcessInfoOf (Get-Process -Id $ProcessId -ErrorAction SilentlyContinue)
}

# Whether $Path is inside the directory $Root (not a sibling that merely
# starts with the same characters, such as C:\pagespeed_optimizer2).
function Test-PathUnderRoot([string]$Path, [string]$Root) {
    if (-not $Path -or -not $Root) { return $false }
    $prefix = $Root.TrimEnd('\') + '\'
    return $Path.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)
}

# The owner record, or $null when it is missing or does not parse.
function Read-WorkerOwner([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    try {
        $o = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
    } catch {
        return $null
    }
    if (-not $o -or -not $o.pid -or -not $o.start_ticks -or -not $o.runner -or -not $o.job) {
        return $null
    }
    return @{ Pid = [int]$o.pid; StartTicks = [long]$o.start_ticks; Runner = "$($o.runner)"; Job = "$($o.job)" }
}

function Write-WorkerOwner([string]$Path, [int]$ProcessId, [long]$StartTicks) {
    $record = [ordered]@{
        pid = $ProcessId
        start_ticks = $StartTicks
        runner = (Get-WorkerRunnerId)
        job = (Get-WorkerJobId)
    }
    ($record | ConvertTo-Json -Compress) | Out-File -FilePath $Path -Encoding ascii -ErrorAction Stop
}

# Whether $Info is the worker $Owner describes: a factory_worker run from
# under $Root that started when the record says (to the second).
function Test-WorkerIsRecorded($Owner, $Info, [string]$Root) {
    if (-not $Owner -or -not $Info) { return $false }
    if (-not $Info.Pinned) { return $false }
    if ($Info.Name -ne 'factory_worker') { return $false }
    if (-not (Test-PathUnderRoot $Info.Path $Root)) { return $false }
    if ($Owner.StartTicks -le 0) { return $false }
    return [Math]::Abs($Info.StartTicks - $Owner.StartTicks) -lt 10000000
}

# The verdict on what is running, for -Mode start or stop:
#   none     nothing recorded and no worker from $Root running
#   gone     a record whose worker is no longer running (number free or reused)
#   stale    (start) a running worker this runner started: stop it
#   ours     (stop) the running worker of this job: stop it
#   other    (stop) a running worker of another job: leave it
#   foreign  (start) a running worker another runner started: fail
#   unknown  a worker from $Root running that no readable record describes:
#            fail on start, leave it on stop
# $Owner is Read-WorkerOwner's result, $Recorded the process info of the
# recorded number (or $null), $Running the process info of every
# factory_worker run from under $Root, $PidFilePresent whether a pid file
# exists without a readable record.
function Get-WorkerVerdict {
    param(
        [ValidateSet('start', 'stop')][string]$Mode,
        $Owner,
        $Recorded,
        [object[]]$Running,
        [bool]$PidFilePresent,
        [string]$Root,
        [string]$Runner,
        [string]$Job
    )
    $matched = $false
    if ($Owner) { $matched = Test-WorkerIsRecorded $Owner $Recorded $Root }
    # Every worker from $Root but the recorded one is nobody's we know.
    foreach ($info in @($Running)) {
        if (-not $info) { continue }
        if ($matched -and [Math]::Abs($info.StartTicks - $Owner.StartTicks) -lt 10000000) { continue }
        return 'unknown'
    }
    if (-not $Owner) {
        if ($PidFilePresent) { return 'gone' }
        return 'none'
    }
    if (-not $matched) { return 'gone' }
    if ($Mode -eq 'stop') {
        if ($Owner.Job -eq $Job) { return 'ours' }
        return 'other'
    }
    if ($Owner.Runner -eq $Runner) { return 'stale' }
    return 'foreign'
}

# --- the files and processes under one root ---

function Remove-WorkerRecord([string]$PidFile, [string]$OwnerFile) {
    Remove-Item -LiteralPath $PidFile -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $OwnerFile -Force -ErrorAction SilentlyContinue
}

# The verdict on what runs from $Root now, from the owner record and the live
# processes only (see the rule above). Returns @{ Verdict; Owner }.
function Get-RootWorkerVerdict([string]$Mode, [string]$Root, [string]$PidFile, [string]$OwnerFile) {
    $owner = Read-WorkerOwner $OwnerFile
    $recorded = if ($owner) { Get-WorkerProcessInfo $owner.Pid } else { $null }
    $running = @(Get-Process -Name factory_worker -ErrorAction SilentlyContinue |
        Where-Object { Test-PathUnderRoot "$($_.Path)" $Root } |
        ForEach-Object { Get-WorkerProcessInfoOf $_ } | Where-Object { $_ })
    $verdict = Get-WorkerVerdict -Mode $Mode -Owner $owner -Recorded $recorded -Running $running `
        -PidFilePresent (Test-Path -LiteralPath $PidFile) -Root $Root `
        -Runner (Get-WorkerRunnerId) -Job (Get-WorkerJobId)
    return @{ Verdict = $verdict; Owner = $owner }
}

# Ends a process through its own object, and waits for it.
function Stop-WorkerProcess($Proc) {
    if (-not $Proc -or $Proc.HasExited) { return }
    try { $Proc.Kill() } catch { }
    [void]$Proc.WaitForExit(15000)
}

# Stops the recorded worker after checking, right before the signal, that the
# number still names it (name, path under $Root, start time); the process is
# ended through the very object that was checked.
function Stop-RecordedWorker($Owner, [string]$Root, [string]$PidFile, [string]$OwnerFile) {
    $info = Get-WorkerProcessInfo $Owner.Pid
    if (Test-WorkerIsRecorded $Owner $info $Root) {
        Stop-WorkerProcess $info.Process
        Write-Host "stopped the optimizer worker (pid $($Owner.Pid))"
    } else {
        Write-Host "the optimizer worker (pid $($Owner.Pid)) was already gone"
    }
    Remove-WorkerRecord $PidFile $OwnerFile
}

# Writes the pid file and the owner record of a worker just launched, as
# $Proc (the object Start-Process returned). When either cannot be written,
# or the start time cannot be read, the worker would run unrecorded: it is
# ended through $Proc, the files are removed, and $false is returned.
function Register-LaunchedWorker($Proc, [string]$PidFile, [string]$OwnerFile) {
    try {
        $ticks = [long]0
        try { $ticks = [long]$Proc.StartTime.ToUniversalTime().Ticks } catch { }
        if ($ticks -le 0) { throw "its start time cannot be read" }
        "$($Proc.Id)" | Out-File -FilePath $PidFile -Encoding ascii -ErrorAction Stop
        Write-WorkerOwner $OwnerFile $Proc.Id $ticks
        return $true
    } catch {
        Write-Host "::error::could not record the optimizer worker (pid $($Proc.Id)): $($_.Exception.Message); it is stopped"
        Stop-WorkerProcess $Proc
        Remove-WorkerRecord $PidFile $OwnerFile
        return $false
    }
}

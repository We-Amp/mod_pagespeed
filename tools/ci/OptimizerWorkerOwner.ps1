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
# On stop, only the worker of this very job (runner, run, attempt and job) is
# stopped; any other is left running.
#
# Compatible with Windows PowerShell 5.1.

# The runner this script runs on: the Actions runner's name, or the account
# on the computer when run by hand.
function Get-WorkerRunnerId {
    if ($env:RUNNER_NAME) { return "runner:$($env:RUNNER_NAME)" }
    return "local:$($env:COMPUTERNAME)\$($env:USERNAME)"
}

# The job this script runs in: the runner, and the run, attempt and job.
function Get-WorkerJobId {
    return "$(Get-WorkerRunnerId)|$($env:GITHUB_RUN_ID)|$($env:GITHUB_RUN_ATTEMPT)|$($env:GITHUB_JOB)"
}

# What is known about a process: its name, executable path and start time
# (UTC ticks), or $null when there is no such process or it cannot be read.
function Get-WorkerProcessInfo([int]$ProcessId) {
    if ($ProcessId -le 0) { return $null }
    $proc = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if (-not $proc) { return $null }
    $started = 0
    try { $started = $proc.StartTime.ToUniversalTime().Ticks } catch { }
    return @{ Name = $proc.ProcessName; Path = "$($proc.Path)"; StartTicks = [long]$started }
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
    ($record | ConvertTo-Json -Compress) | Out-File -FilePath $Path -Encoding ascii
}

# Whether $Info is the worker $Owner describes: a factory_worker run from
# under $Root that started when the record says (to the second).
function Test-WorkerIsRecorded($Owner, $Info, [string]$Root) {
    if (-not $Owner -or -not $Info) { return $false }
    if ($Info.Name -ne 'factory_worker') { return $false }
    if (-not $Info.Path -or -not $Info.Path.StartsWith($Root, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $false
    }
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

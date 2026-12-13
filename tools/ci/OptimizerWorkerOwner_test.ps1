# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Hermetic test for OptimizerWorkerOwner.ps1, the rule for which optimizer
# worker Start-OptimizerWorker.ps1 may stop. No Pester dependency, no process
# is started or signalled: the processes are described, not real.
#
#   * start: a worker this runner started is stale (stopped); one another
#     runner started is foreign, and one no record describes is unknown (both
#     fail the start); a record whose number now names another process, or no
#     process, is gone (dropped, nothing signalled);
#   * stop: only the worker of this very job is stopped;
#   * right before a signal, the number must still name the recorded worker:
#     same program, run from under the root, same start time;
#   * the owner record survives a write and a read, and a damaged one reads
#     as no record;
#   * the runner id tells apart two runners registered under one name (their
#     temporary directories differ), and a path only counts as under the root
#     when it is inside it (not in a sibling such as <root>2);
#   * a worker just launched that cannot be recorded is ended through its own
#     object, and one that can is left running;
#   * files an earlier run left under the root (logs, release and volume
#     directories, an old pid file, a record of a worker long gone) do not
#     block a start when no worker runs.
#
# Run:   powershell -NoProfile -File tools\ci\OptimizerWorkerOwner_test.ps1
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here 'OptimizerWorkerOwner.ps1')

$fails = 0
function Check([string]$Name, $Want, $Got) {
    if ($Want -eq $Got) {
        Write-Host ("PASS: " + $Name)
    } else {
        Write-Host ("FAIL: " + $Name + " (want " + $Want + ", got " + $Got + ")")
        $script:fails += 1
    }
}

$root = 'C:\pagespeed_optimizer'
$t0 = [long]638700000000000000
$me = 'runner:fleet-iis-1@C:\actions-runner-1\_work\_temp'
$twin = 'runner:fleet-iis-1@C:\actions-runner-2\_work\_temp'
$myJob = "$me|100|1|iis-tests"
$worker = @{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0; Pinned = $true }

function Owner([string]$Runner, [string]$Job, [long]$Ticks = $t0) {
    return @{ Pid = 4242; StartTicks = $Ticks; Runner = $Runner; Job = $Job }
}
function Verdict([string]$Mode, $Owner, $Recorded, [object[]]$Running, [bool]$PidFile = $true) {
    return Get-WorkerVerdict -Mode $Mode -Owner $Owner -Recorded $Recorded -Running $Running `
        -PidFilePresent $PidFile -Root $root -Runner $me -Job $myJob
}

# --- start ---
Check 'start: nothing recorded, nothing running' 'none' (Verdict 'start' $null $null @() $false)
Check 'start: an earlier job of this runner left its worker' 'stale' `
    (Verdict 'start' (Owner $me "$me|99|1|iis-tests") $worker @($worker))
Check 'start: another runner started the worker' 'foreign' `
    (Verdict 'start' (Owner 'runner:fleet-iis-2' 'runner:fleet-iis-2|101|1|iis-tests') $worker @($worker))
Check 'start: a worker no record describes (old pid file)' 'unknown' (Verdict 'start' $null $null @($worker))
Check 'start: a worker besides the recorded one' 'unknown' `
    (Verdict 'start' (Owner $me "$me|99|1|iis-tests") $worker @($worker, @{
        Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0 + 600000000 }))
Check 'start: the recorded worker has exited' 'gone' (Verdict 'start' (Owner $me "$me|99|1|iis-tests") $null @())
Check 'start: the number now names another program' 'gone' `
    (Verdict 'start' (Owner 'runner:fleet-iis-2' 'x') @{ Name = 'notepad'; Path = 'C:\Windows\notepad.exe'; StartTicks = $t0 } @())
Check 'start: the number names a later worker process' 'unknown' `
    (Verdict 'start' (Owner $me "$me|99|1|iis-tests") @{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0 + 600000000 } `
        @(@{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0 + 600000000 }))
Check 'start: a factory_worker from elsewhere' 'gone' `
    (Verdict 'start' (Owner $me "$me|99|1|iis-tests") @{ Name = 'factory_worker'; Path = 'C:\Program Files\x\factory_worker.exe'; StartTicks = $t0 } @())
Check 'start: a pid file without a record, nothing running' 'gone' (Verdict 'start' $null $null @() $true)

Check 'start: a runner of the same name in another directory' 'foreign' `
    (Verdict 'start' (Owner $twin "$twin|101|1|iis-tests") $worker @($worker))

# --- stop ---
Check 'stop: this job''s worker' 'ours' (Verdict 'stop' (Owner $me $myJob) $worker @($worker))
Check 'stop: an earlier job of this runner' 'other' (Verdict 'stop' (Owner $me "$me|99|1|iis-tests") $worker @($worker))
Check 'stop: another runner''s worker' 'other' `
    (Verdict 'stop' (Owner 'runner:fleet-iis-2' 'runner:fleet-iis-2|101|1|iis-tests') $worker @($worker))
Check 'stop: a worker no record describes' 'unknown' (Verdict 'stop' $null $null @($worker))
Check 'stop: this job''s worker has exited' 'gone' (Verdict 'stop' (Owner $me $myJob) $null @())

# --- the check right before a signal ---
$later = @{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0 + 600000000 }
Check 'signal: the recorded worker' $true (Test-WorkerIsRecorded (Owner $me $myJob) $worker $root)
Check 'signal: a later worker under the same number' $false (Test-WorkerIsRecorded (Owner $me $myJob) $later $root)
Check 'signal: another program under the number' $false `
    (Test-WorkerIsRecorded (Owner $me $myJob) @{ Name = 'notepad'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0 } $root)
Check 'signal: a factory_worker from elsewhere' $false `
    (Test-WorkerIsRecorded (Owner $me $myJob) @{ Name = 'factory_worker'; Path = 'C:\other\factory_worker.exe'; StartTicks = $t0 } $root)
Check 'signal: no process' $false (Test-WorkerIsRecorded (Owner $me $myJob) $null $root)
Check 'signal: a worker from a sibling of the root' $false `
    (Test-WorkerIsRecorded (Owner $me $myJob) @{ Name = 'factory_worker'; Path = "$($root)2\release\factory_worker.exe"; StartTicks = $t0 } $root)
Check 'signal: a record without a start time never matches' $false `
    (Test-WorkerIsRecorded (Owner $me $myJob 0) @{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = 0 } $root)
Check 'root: a path inside' $true (Test-PathUnderRoot "$root\release\factory_worker.exe" $root)
Check 'root: a path inside, root with a trailing backslash' $true (Test-PathUnderRoot "$root\release\factory_worker.exe" "$root\")
Check 'root: a sibling directory' $false (Test-PathUnderRoot "$($root)2\release\factory_worker.exe" $root)
Check 'root: the root itself is not inside' $false (Test-PathUnderRoot $root $root)

# The handle is pinned before the checks; a process whose handle cannot be
# had is never taken for the recorded worker.
$unpinned = @{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0; Pinned = $false }
Check 'signal: a worker whose handle could not be had' $false (Test-WorkerIsRecorded (Owner $me $myJob) $unpinned $root)
function New-InfoProcess([bool]$HandleReadable) {
    $p = [pscustomobject]@{ ProcessName = 'factory_worker'; Path = "$root\release\factory_worker.exe"; Readable = $HandleReadable; Asked = @() }
    $p | Add-Member -MemberType ScriptProperty -Name Handle -Value {
        $this.Asked += 'Handle'
        if (-not $this.Readable) { throw 'access denied' }
        [IntPtr]1234
    }
    $p | Add-Member -MemberType ScriptProperty -Name StartTime -Value {
        $this.Asked += 'StartTime'
        [datetime]::new($t0, [System.DateTimeKind]::Utc)
    }
    return $p
}
$p = New-InfoProcess $true
$info = Get-WorkerProcessInfoOf $p
Check 'pin: the handle is read' $true $info.Pinned
Check 'pin: before the start time' 'Handle' $p.Asked[0]
Check 'pin: a pinned worker matches its record' $true (Test-WorkerIsRecorded (Owner $me $myJob) $info $root)
$info = Get-WorkerProcessInfoOf (New-InfoProcess $false)
Check 'pin: a handle that cannot be had' $false $info.Pinned
Check 'pin: that process does not match its record' $false (Test-WorkerIsRecorded (Owner $me $myJob) $info $root)

# --- a worker just launched ---
function New-FakeProcess([bool]$StartTimeReadable = $true) {
    $p = [pscustomobject]@{ Id = 4242; HasExited = $false; Killed = 0; Readable = $StartTimeReadable }
    $p | Add-Member -MemberType ScriptProperty -Name StartTime -Value {
        if (-not $this.Readable) { throw 'access denied' }
        [datetime]::new($t0, [System.DateTimeKind]::Utc)
    }
    $p | Add-Member -MemberType ScriptMethod -Name Kill -Value { $this.Killed += 1; $this.HasExited = $true }
    $p | Add-Member -MemberType ScriptMethod -Name WaitForExit -Value { param($ms) return $true }
    return $p
}

# --- the record ---
$dir = Join-Path ([IO.Path]::GetTempPath()) ("worker-owner-test-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$saved = @{ RUNNER_TEMP = $env:RUNNER_TEMP; RUNNER_NAME = $env:RUNNER_NAME; GITHUB_RUN_ID = $env:GITHUB_RUN_ID; GITHUB_RUN_ATTEMPT = $env:GITHUB_RUN_ATTEMPT; GITHUB_JOB = $env:GITHUB_JOB }
try {
    $env:RUNNER_NAME = 'fleet-iis-1'; $env:GITHUB_RUN_ID = '100'; $env:GITHUB_RUN_ATTEMPT = '1'; $env:GITHUB_JOB = 'iis-tests'
    $env:RUNNER_TEMP = 'C:\actions-runner-2\_work\_temp'
    Check 'the runner id: a same-named runner elsewhere' $twin (Get-WorkerRunnerId)
    $env:RUNNER_TEMP = 'C:\actions-runner-1\_work\_temp'
    Check 'the runner id' $me (Get-WorkerRunnerId)
    Check 'the job id' $myJob (Get-WorkerJobId)
    $file = Join-Path $dir 'worker.owner.json'
    Write-WorkerOwner $file 4242 $t0
    $read = Read-WorkerOwner $file
    Check 'record: pid' 4242 $read.Pid
    Check 'record: start time' $t0 $read.StartTicks
    Check 'record: job' $myJob $read.Job
    Check 'record: a written record is this job''s on stop' 'ours' (Verdict 'stop' $read $worker @($worker))
    # A worker that is recorded keeps running.
    $proc = New-FakeProcess
    $pidFile = Join-Path $dir 'worker.pid'
    Check 'launch: recorded' $true (Register-LaunchedWorker $proc $pidFile $file)
    Check 'launch: a recorded worker is not ended' 0 $proc.Killed
    Check 'launch: the record names it' 4242 (Read-WorkerOwner $file).Pid
    Check 'launch: its start time' $t0 (Read-WorkerOwner $file).StartTicks
    # An owner record that cannot be written: the worker is ended through its
    # own object, and no pid file is left.
    $proc = New-FakeProcess
    $pidFile2 = Join-Path $dir 'worker2.pid'
    $blocked = Join-Path $dir 'no-such-dir\worker.owner.json'
    Check 'launch: an unwritable record fails' $false (Register-LaunchedWorker $proc $pidFile2 $blocked)
    Check 'launch: an unrecorded worker is ended' 1 $proc.Killed
    Check 'launch: no pid file is left' $false (Test-Path -LiteralPath $pidFile2)
    # A start time that cannot be read would give a record nothing matches.
    $proc = New-FakeProcess $false
    $file3 = Join-Path $dir 'worker3.owner.json'
    Check 'launch: an unreadable start time fails' $false (Register-LaunchedWorker $proc (Join-Path $dir 'worker3.pid') $file3)
    Check 'launch: that worker is ended' 1 $proc.Killed
    Check 'launch: no record is left' $false (Test-Path -LiteralPath $file3)

    Set-Content -LiteralPath $file -Value '{"pid": 4242' -Encoding ascii
    Check 'record: a damaged record reads as none' $true ($null -eq (Read-WorkerOwner $file))
    Check 'record: a missing record reads as none' $true ($null -eq (Read-WorkerOwner (Join-Path $dir 'absent.json')))

    # Files an earlier run left under a root, with no worker running: the
    # start goes on ('none' or 'gone'), and dropping the record removes only
    # the pid file and the record.
    $stray = Join-Path $dir 'root'
    foreach ($d in @('release', 'volume\cache')) { New-Item -ItemType Directory -Force -Path (Join-Path $stray $d) | Out-Null }
    $keep = @('optimizer-worker.out.log', 'optimizer-worker.err.log', 'release\factory_worker.exe', 'volume\cache\data')
    foreach ($f in $keep) { Set-Content -LiteralPath (Join-Path $stray $f) -Value 'old' -Encoding ascii }
    $strayPid = Join-Path $stray 'worker.pid'
    $strayOwner = Join-Path $stray 'worker.owner.json'
    Check 'stray: logs and directories only' 'none' (Get-RootWorkerVerdict 'start' $stray $strayPid $strayOwner).Verdict
    Set-Content -LiteralPath $strayPid -Value '2147480000' -Encoding ascii
    Check 'stray: an old pid file without a record' 'gone' (Get-RootWorkerVerdict 'start' $stray $strayPid $strayOwner).Verdict
    '{"pid":2147480000,"start_ticks":638000000000000000,"runner":"runner:x@y","job":"runner:x@y|1|1|j"}' |
        Out-File -FilePath $strayOwner -Encoding ascii
    Check 'stray: a record of a worker long gone' 'gone' (Get-RootWorkerVerdict 'start' $stray $strayPid $strayOwner).Verdict
    Check 'stray: the same on stop' 'gone' (Get-RootWorkerVerdict 'stop' $stray $strayPid $strayOwner).Verdict
    Remove-WorkerRecord $strayPid $strayOwner
    Check 'stray: the record files are removed' $false ((Test-Path -LiteralPath $strayPid) -or (Test-Path -LiteralPath $strayOwner))
    $kept = @($keep | Where-Object { Test-Path -LiteralPath (Join-Path $stray $_) }).Count
    Check 'stray: logs, release and volume files are left alone' $keep.Count $kept
} finally {
    foreach ($k in $saved.Keys) { Set-Item -Path "Env:$k" -Value "$($saved[$k])" }
    Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue
}

if ($fails -gt 0) {
    Write-Host "$fails check(s) failed"
    exit 1
}
Write-Host "all checks passed"
exit 0

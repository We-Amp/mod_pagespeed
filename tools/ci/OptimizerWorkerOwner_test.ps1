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
#     as no record.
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
$me = 'runner:fleet-iis-1'
$myJob = "$me|100|1|iis-tests"
$worker = @{ Name = 'factory_worker'; Path = "$root\release\factory_worker.exe"; StartTicks = $t0 }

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

# --- the record ---
$dir = Join-Path ([IO.Path]::GetTempPath()) ("worker-owner-test-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$saved = @{ RUNNER_NAME = $env:RUNNER_NAME; GITHUB_RUN_ID = $env:GITHUB_RUN_ID; GITHUB_RUN_ATTEMPT = $env:GITHUB_RUN_ATTEMPT; GITHUB_JOB = $env:GITHUB_JOB }
try {
    $env:RUNNER_NAME = 'fleet-iis-1'; $env:GITHUB_RUN_ID = '100'; $env:GITHUB_RUN_ATTEMPT = '1'; $env:GITHUB_JOB = 'iis-tests'
    Check 'the runner id' $me (Get-WorkerRunnerId)
    Check 'the job id' $myJob (Get-WorkerJobId)
    $file = Join-Path $dir 'worker.owner.json'
    Write-WorkerOwner $file 4242 $t0
    $read = Read-WorkerOwner $file
    Check 'record: pid' 4242 $read.Pid
    Check 'record: start time' $t0 $read.StartTicks
    Check 'record: job' $myJob $read.Job
    Check 'record: a written record is this job''s on stop' 'ours' (Verdict 'stop' $read $worker @($worker))
    Set-Content -LiteralPath $file -Value '{"pid": 4242' -Encoding ascii
    Check 'record: a damaged record reads as none' $true ($null -eq (Read-WorkerOwner $file))
    Check 'record: a missing record reads as none' $true ($null -eq (Read-WorkerOwner (Join-Path $dir 'absent.json')))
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

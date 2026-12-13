# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

<#
.SYNOPSIS
    Runner conformance gate for the Windows build runner classes.

.DESCRIPTION
    Runs as the first step after the checkout of every Windows build-runner
    job, so a host whose tools or environment have drifted from the contract
    in docs/ci/runner-environment.md fails in seconds with an infrastructure
    message instead of failing a build or a test later. Twin of
    tools/ci/check-runner-conformance.sh.

    Tool locations are resolved the way the jobs resolve them: the
    directories of CI_WIN_TOOLS_DIR ahead of PATH, then CI_WIN_LLVM_DIR and
    CI_WIN_PYTHON_DIR. Only this process's PATH changes.

    Rule: a check FAILS only where a step of the same job (or a script it
    runs) would fail on the same condition anyway; everything else is a
    WARNING (annotation and job summary line, exit 0).

    Classes and their checks (F = fails, W = warns):
      build    (fleet-windows build and unit-test jobs, full-tier ASan build)
               F bazelisk or bazel on PATH (Resolve the runner environment)
               F gperf.exe reachable for the genrules, beside Bazel's bash
                 (picked like the job does: BAZEL_SH, a bash.exe in
                 CI_WIN_TOOLS_DIR, MSYS2's, Git for Windows') or on the PATH
                 the job hands Bazel; W only on that PATH, not beside the bash
               F clang-cl on PATH; W it is not LLVM 19 or does not start
               F NASM usable by the AV1 codec build (2.16.03)
               F Visual Studio with vcvars64.bat (vswhere, then the usual
                 installation directories)
      iis      (IIS system tests: run the built module, build the optimizer
               pin with tools/ci/Build-OptimizerPin.ps1)
               F bazelisk or bazel on PATH (Build-OptimizerPin.ps1)
               F gperf.exe beside the bash Build-OptimizerPin.ps1 picks:
                 BAZEL_SH, then MSYS2's; it puts that bash's directory on the
                 build PATH, so Git for Windows' bash fails the gperf genrules
               F python that is not the WindowsApps stub; F git
               W Visual Studio missing (the job only warns)
      iis-run  (fleet-iis jobs that run a downloaded module and build nothing)
               F python that is not the WindowsApps stub (pip install step)
      iis-build (nightly fleet-iis jobs that build the module in a bash step
               and leave Bazel's bash to Bazel)
               F NASM usable by the AV1 codec build (the job's own check)
               W bazel launcher missing (the job falls back to npm), W bash
                 pick without gperf, W clang-cl missing, not LLVM 19 or not
                 starting, W Visual Studio missing
    All classes: W CI_SLOT_CPUS set but not a positive integer; W free space
    on the workspace drive or the CI_WIN_BAZEL_OUTPUT_ROOT drive below
    CI_MIN_FREE_GB (default 10) GiB.

    A failure prints
      ::error title=Runner nonconformant::INFRA: runner nonconformant: <what> ...
    a warning prints ::warning; both add a job summary line. Exit 1 after all
    checks ran when any check failed. No variable value or tool location is
    printed. On a hosted runner it does nothing. Local, no network, well
    under five seconds on a healthy runner.

    Mode: RUNNER_CONFORMANCE (the workflows pass the repository variable of
    that name), matched case-insensitively after trimming:
      enforce  (also unset or empty) as above;
      warn     a check that would fail prints
               ::warning title=Runner nonconformant (not enforced)::INFRA: ...
               and the same summary line; the script always exits 0, an
               unexpected error or a bad argument included;
      off      one line, exit 0, before any check.
    Any other value means enforce, with one warning naming the accepted
    values.

.PARAMETER Class
    build, iis, iis-run or iis-build, as above.
#>
param(
    [string]$Class,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$Rest
)

$ErrorActionPreference = 'Continue'

# Mode first, so warn can cover everything after it.
$mode = "$env:RUNNER_CONFORMANCE".Trim().ToLowerInvariant()
$modeUnknown = $false
if ($mode -eq '' -or $mode -eq 'enforce') { $mode = 'enforce' }
elseif ($mode -ne 'warn' -and $mode -ne 'off') { $mode = 'enforce'; $modeUnknown = $true }
if ($mode -eq 'off') {
    Write-Host 'runner conformance: off (RUNNER_CONFORMANCE), nothing checked'
    exit 0
}
# Exit with $Code, except in warn mode, which never fails the step.
function Finish([int]$Code) { if ($mode -eq 'warn') { exit 0 } else { exit $Code } }
trap {
    Write-Host "::warning title=Runner conformance::runner conformance: the script stopped on an unexpected error"
    Finish 1
}

if ((@('build', 'iis', 'iis-run', 'iis-build') -notcontains $Class) -or $Rest) {
    Write-Host "usage: Check-RunnerConformance.ps1 -Class build|iis|iis-run|iis-build"
    Finish 2
}

if ($env:RUNNER_ENVIRONMENT -eq 'github-hosted') {
    Write-Host 'runner conformance: hosted runner, nothing to check'
    exit 0
}

$runner = if ($env:RUNNER_NAME) { $env:RUNNER_NAME } else { 'unknown' }
$script:failures = 0
$script:warnings = 0
$script:checks = 0

function Add-Summary([string]$Line) {
    if ($env:GITHUB_STEP_SUMMARY) {
        try { Add-Content -LiteralPath $env:GITHUB_STEP_SUMMARY -Encoding utf8 -Value $Line } catch { }
    }
}

function Fail([string]$What) {
    $script:failures++
    $title = if ($mode -eq 'warn') { '::warning title=Runner nonconformant (not enforced)::' } else { '::error title=Runner nonconformant::' }
    Write-Host "${title}INFRA: runner nonconformant: $What (runner $runner, class $Class). Not a failure of the change; see docs/ci/runner-environment.md."
    Add-Summary "- INFRA: runner nonconformant: $What (runner ``$runner``, class ``$Class``)"
}

function Warn([string]$What) {
    $script:warnings++
    Write-Host "::warning title=Runner conformance::runner conformance: $What (runner $runner, class $Class). See docs/ci/runner-environment.md."
    Add-Summary "- WARN: runner conformance: $What (runner ``$runner``, class ``$Class``)"
}

# Report through Fail when $Hard, else through Warn.
function Report([bool]$Hard, [string]$What) { if ($Hard) { Fail $What } else { Warn $What } }

function Test-PosInt([string]$Value) { return ($Value -match '^[1-9][0-9]{0,5}$') }

if ($modeUnknown) { Warn 'RUNNER_CONFORMANCE has an unknown value; accepted: enforce, warn, off. Enforcing' }

# Resolve PATH the way the jobs do.
$toolDirs = @()
$missingDirs = 0
if ($env:CI_WIN_TOOLS_DIR) {
    foreach ($d in ($env:CI_WIN_TOOLS_DIR -split ';')) {
        if (-not $d) { continue }
        if (Test-Path -LiteralPath $d) { $toolDirs += $d } else { $missingDirs++ }
    }
}
if ($missingDirs -gt 0) {
    Write-Host "runner conformance: $missingDirs CI_WIN_TOOLS_DIR entries do not exist on this host (skipped, as the jobs skip them)"
}
$front = @($toolDirs)
if ($env:CI_WIN_LLVM_DIR) {
    foreach ($d in @((Join-Path $env:CI_WIN_LLVM_DIR 'bin'), $env:CI_WIN_LLVM_DIR)) {
        if (Test-Path -LiteralPath (Join-Path $d 'clang-cl.exe')) { $front = @($d) + $front; break }
    }
}
if ($env:CI_WIN_PYTHON_DIR -and (Test-Path -LiteralPath $env:CI_WIN_PYTHON_DIR)) { $front = @($env:CI_WIN_PYTHON_DIR) + $front }
if ($front.Count -gt 0) { $env:PATH = (($front -join ';') + ';' + $env:PATH) }

$isBuild = ($Class -eq 'build')
$isIis = ($Class -eq 'iis')
$isIisBuild = ($Class -eq 'iis-build')

# Bazel launcher.
if ($isBuild -or $isIis -or $isIisBuild) {
    $script:checks++
    $bazel = @('bazelisk', 'bazel') | Where-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Select-Object -First 1
    if (-not $bazel) { Report (-not $isIisBuild) 'neither bazelisk nor bazel is on PATH (CI_WIN_TOOLS_DIR)' }
}

# The build jobs hand Bazel their PATH (--action_env=PATH): the
# CI_WIN_TOOLS_DIR entries ahead of the runner's PATH, and the pull request
# tier also puts MSYS2's usr\bin in front. A genrule's plain `gperf` resolves
# there even under a bash without gperf.exe beside it.
function Find-GperfOnJobPath {
    $dirs = @($env:PATH -split ';') + @((Join-Path $env:SystemDrive 'msys64\usr\bin'))
    foreach ($d in $dirs) {
        if (-not $d) { continue }
        $g = Join-Path $d 'gperf.exe'
        if (Test-Path -LiteralPath $g -PathType Leaf) {
            $null = & $g --version 2>$null
            if ($LASTEXITCODE -eq 0) { return $g }
        }
    }
    return $null
}

# Bazel's bash and gperf.
if ($isBuild -or $isIis -or $isIisBuild) {
    $msysBash = Join-Path $env:SystemDrive 'msys64\usr\bin\bash.exe'
    $gitBash = Join-Path $env:ProgramFiles 'Git\bin\bash.exe'
    $order = @()
    if ($env:BAZEL_SH) { $order += $env:BAZEL_SH }
    if (-not $isIis) {
        # The build jobs' pick; the optimizer pin build (class iis) skips
        # CI_WIN_TOOLS_DIR and Git for Windows.
        foreach ($d in $toolDirs) { $order += (Join-Path $d 'bash.exe') }
    }
    $order += $msysBash
    if (-not $isIis) { $order += $gitBash }
    if ($env:BAZEL_SH -and -not (Test-Path -LiteralPath $env:BAZEL_SH -PathType Leaf)) {
        Warn 'BAZEL_SH is set but names no file; the jobs fall back to the next bash'
    }
    $script:checks++
    $bash = $order | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    $hard = -not $isIisBuild
    if (-not $bash) {
        Report $hard 'no bash.exe for Bazel (BAZEL_SH, CI_WIN_TOOLS_DIR or MSYS2 usr\bin)'
    } else {
        $src = if ($env:BAZEL_SH -and ($bash -eq $env:BAZEL_SH)) { 'BAZEL_SH' } elseif ($bash -eq $msysBash) { 'the MSYS2 default' } elseif ($bash -eq $gitBash) { 'the Git for Windows fallback' } else { 'a bash.exe in CI_WIN_TOOLS_DIR' }
        $hint = if ($bash -match '\\Git\\') { " It looks like Git for Windows' bash." } else { '' }
        $gperf = Join-Path (Split-Path -Parent $bash) 'gperf.exe'
        if (-not (Test-Path -LiteralPath $gperf -PathType Leaf)) {
            if ($isBuild -and (Find-GperfOnJobPath)) {
                # The build job's PATH still finds MSYS2's gperf.
                Warn "Bazel's bash (from $src) is not MSYS2's: no gperf.exe beside it; the gperf genrules find gperf only through the job's PATH. Point BAZEL_SH at MSYS2's usr\bin\bash.exe.$hint"
            } else {
                Report $hard "Bazel's bash (from $src) is not MSYS2's: no gperf.exe beside it, so the gperf genrules fail. Point BAZEL_SH at MSYS2's usr\bin\bash.exe and list MSYS2's usr\bin in CI_WIN_TOOLS_DIR.$hint"
            }
        } else {
            $null = & $gperf --version 2>$null
            if ($LASTEXITCODE -ne 0) { Report $hard "gperf beside Bazel's bash (from $src) does not run (exit $LASTEXITCODE)" }
        }
    }
}

# Slot budget: no Windows job of this repository validates it.
$script:checks++
if ($env:CI_SLOT_CPUS -and -not (Test-PosInt $env:CI_SLOT_CPUS)) { Warn 'CI_SLOT_CPUS is set but is not a positive integer' }

# Free space: a floor of this gate, not of any job.
$floor = 10
if ($env:CI_MIN_FREE_GB -and (Test-PosInt $env:CI_MIN_FREE_GB)) { $floor = [int]$env:CI_MIN_FREE_GB }
$outRoot = if ($env:CI_WIN_BAZEL_OUTPUT_ROOT) { $env:CI_WIN_BAZEL_OUTPUT_ROOT } else { Join-Path $env:SystemDrive 'b' }
$ws = if ($env:GITHUB_WORKSPACE) { $env:GITHUB_WORKSPACE } else { (Get-Location).Path }
$drives = @()
foreach ($p in @($ws, $outRoot)) {
    if ($p -match '^([A-Za-z]):') { $drives += ($Matches[1].ToUpper()) }
}
foreach ($dl in ($drives | Select-Object -Unique)) {
    $script:checks++
    try {
        $free = [math]::Floor((New-Object System.IO.DriveInfo($dl)).AvailableFreeSpace / 1GB)
        if ($free -lt $floor) { Warn "only $free GiB free on drive ${dl}: (workspace or Bazel output root), below the floor of $floor GiB" }
    } catch {
        Warn "cannot read the free space of drive ${dl}: (workspace or Bazel output root)"
    }
}

# clang-cl: the build jobs fail without it; LLVM 19 and a clean start are
# advisory (exit 0xC0000142 is a process start failure of the host).
if ($isBuild -or $isIisBuild) {
    $script:checks++
    $cc = Get-Command clang-cl -ErrorAction SilentlyContinue
    if (-not $cc) {
        Report $isBuild 'clang-cl (LLVM 19) is not on PATH (CI_WIN_LLVM_DIR)'
    } else {
        $v = @(& $cc.Source --version 2>$null)
        $rc = $LASTEXITCODE
        if ($rc -eq -1073741502) {
            Warn 'clang-cl cannot start on this host (exit 0xC0000142, a process start failure of the host); restart the host if this repeats'
        } elseif ($rc -ne 0) {
            Warn "clang-cl --version exited with $rc"
        } elseif ("$($v | Select-Object -First 1)" -notmatch 'version 19\.') {
            Warn 'clang-cl on PATH is not LLVM 19 (docs/ci/runner-environment.md, CI_WIN_LLVM_DIR)'
        }
    }
}

# NASM usable by the AV1 codec build (2.16.03; 3.x lacks -Ox).
if ($isBuild -or $isIisBuild) {
    $script:checks++
    if (-not (Get-Command nasm -ErrorAction SilentlyContinue)) {
        Fail 'nasm 2.16.03 is not on PATH (CI_WIN_TOOLS_DIR)'
    } elseif (-not (& nasm -hf 2>&1 | Select-String -SimpleMatch -Quiet '-Ox')) {
        Fail 'the nasm on PATH is not usable by the AV1 codec build (3.x); provide 2.16.03'
    }
}

# python and git.
if ($isIis -or ($Class -eq 'iis-run')) {
    $script:checks++
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py -or $py.Source -like '*\WindowsApps\*') { Fail 'no usable python on PATH (CI_WIN_PYTHON_DIR)' }
}
if ($isIis) {
    $script:checks++
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Fail 'git is not on PATH' }
}

# Visual Studio with the C++ tools.
if ($isBuild -or $isIis -or $isIisBuild) {
    $script:checks++
    $vsOk = $false
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vsDir = @(& $vswhere -products * -latest -property installationPath 2>$null) | Select-Object -First 1
        if ($vsDir -and (Test-Path -LiteralPath (Join-Path $vsDir 'VC\Auxiliary\Build\vcvars64.bat'))) { $vsOk = $true }
    }
    if (-not $vsOk) {
        # The jobs also probe the usual installation directories.
        foreach ($d in @((Join-Path $env:ProgramFiles 'Microsoft Visual Studio\2022\Community'),
                         (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\BuildTools'),
                         (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\2022\BuildTools'),
                         (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\Community'))) {
            if (Test-Path -LiteralPath (Join-Path $d 'VC\Auxiliary\Build\vcvars64.bat')) { $vsOk = $true; break }
        }
    }
    if (-not $vsOk) { Report $isBuild 'no Visual Studio 2022 with vcvars64.bat found (vswhere)' }
}

if ($script:failures -gt 0) {
    if ($mode -eq 'warn') {
        Write-Host "runner conformance: $($script:failures) of $($script:checks) checks would fail (not enforced), $($script:warnings) warnings, on runner $runner (class $Class)"
        exit 0
    }
    Write-Host "runner conformance: $($script:failures) of $($script:checks) checks failed, $($script:warnings) warnings, on runner $runner (class $Class)"
    exit 1
}
Write-Host "runner conformance ok: $($script:checks) checks, $($script:warnings) warnings, class $Class"
exit 0

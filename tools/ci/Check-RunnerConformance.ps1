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

    Checks (all classes):
      * bazelisk or bazel on PATH (its version is checked by
        Check-BazelVersion.ps1 in the next step);
      * the bash Bazel runs genrules with is MSYS2's: gperf.exe sits beside
        it and runs. The jobs pick BAZEL_SH, then a bash.exe in
        CI_WIN_TOOLS_DIR, then MSYS2's, then Git for Windows' bash; the
        optimizer pin build (Build-OptimizerPin.ps1) picks BAZEL_SH, then
        MSYS2's, and puts that bash's directory on the build PATH. Git for
        Windows' bash has no gperf, so the genrules fail;
      * CI_SLOT_CPUS, when set, is a positive integer;
      * free space on the workspace drive and on the Bazel output root drive
        (CI_WIN_BAZEL_OUTPUT_ROOT) at least CI_MIN_FREE_GB (default 10) GiB.
    Class build adds: clang-cl from LLVM 19 that starts, NASM usable by the AV1
    codec build, Visual Studio with vcvars64.bat.
    Class iis adds: python that is not the WindowsApps stub, git; Visual Studio
    is a warning only (the IIS tests run a module that is already built).

    Every failure prints one line
      ::error title=Runner nonconformant::INFRA: runner nonconformant: <what> ...
    and one line in the job summary; exit 1 after all checks ran. No variable
    value or tool location is printed. On a hosted runner it does nothing.
    Local, no network, well under five seconds on a healthy runner.

.PARAMETER Class
    build: jobs that build or test with Bazel (fleet-windows, and fleet-iis
    jobs that build). iis: the IIS system tests.
#>
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('build', 'iis')]
    [string]$Class
)

$ErrorActionPreference = 'Continue'

if ($env:RUNNER_ENVIRONMENT -eq 'github-hosted') {
    Write-Host 'runner conformance: hosted runner, nothing to check'
    exit 0
}

$runner = if ($env:RUNNER_NAME) { $env:RUNNER_NAME } else { 'unknown' }
$script:failures = 0
$script:checks = 0

function Fail([string]$What) {
    $script:failures++
    Write-Host "::error title=Runner nonconformant::INFRA: runner nonconformant: $What (runner $runner, class $Class). Not a failure of the change; see docs/ci/runner-environment.md."
    if ($env:GITHUB_STEP_SUMMARY) {
        try {
            Add-Content -LiteralPath $env:GITHUB_STEP_SUMMARY -Encoding utf8 -Value "- INFRA: runner nonconformant: $What (runner ``$runner``, class ``$Class``)"
        } catch { }
    }
}

function Warn([string]$What) {
    Write-Host "::warning title=Runner conformance::$What (runner $runner, class $Class). See docs/ci/runner-environment.md."
}

function Test-PosInt([string]$Value) { return ($Value -match '^[1-9][0-9]{0,5}$') }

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

# Bazel launcher.
$script:checks++
$bazel = @('bazelisk', 'bazel') | Where-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Select-Object -First 1
if (-not $bazel) { Fail 'neither bazelisk nor bazel is on PATH (CI_WIN_TOOLS_DIR)' }

# Bazel's bash and gperf.
$msysBash = Join-Path $env:SystemDrive 'msys64\usr\bin\bash.exe'
$gitBash = Join-Path $env:ProgramFiles 'Git\bin\bash.exe'
$jobOrder = @()
if ($env:BAZEL_SH) { $jobOrder += $env:BAZEL_SH }
foreach ($d in $toolDirs) { $jobOrder += (Join-Path $d 'bash.exe') }
$jobOrder += $msysBash
$jobOrder += $gitBash
$pinOrder = @()
if ($env:BAZEL_SH) { $pinOrder += $env:BAZEL_SH }
$pinOrder += $msysBash
$picked = @()
$picked += ($jobOrder | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1)
if ($Class -eq 'iis') { $picked += ($pinOrder | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1) }
$picked = @($picked | Where-Object { $_ } | Select-Object -Unique)
if ($env:BAZEL_SH -and -not (Test-Path -LiteralPath $env:BAZEL_SH -PathType Leaf)) {
    Warn 'BAZEL_SH is set but names no file; the jobs fall back to the next bash'
}
$script:checks++
if ($picked.Count -eq 0) {
    Fail 'no bash.exe for Bazel (BAZEL_SH, CI_WIN_TOOLS_DIR or MSYS2 usr\bin)'
}
foreach ($b in $picked) {
    $src = if ($env:BAZEL_SH -and ($b -eq $env:BAZEL_SH)) { 'BAZEL_SH' } elseif ($b -eq $msysBash) { 'the MSYS2 default' } elseif ($b -eq $gitBash) { "the Git for Windows fallback" } else { 'a bash.exe in CI_WIN_TOOLS_DIR' }
    $hint = if ($b -match '\\Git\\') { " It looks like Git for Windows' bash." } else { '' }
    $gperf = Join-Path (Split-Path -Parent $b) 'gperf.exe'
    if (-not (Test-Path -LiteralPath $gperf -PathType Leaf)) {
        Fail "Bazel's bash (from $src) is not MSYS2's: no gperf.exe beside it, so the gperf genrules fail. Point BAZEL_SH at MSYS2's usr\bin\bash.exe and list MSYS2's usr\bin in CI_WIN_TOOLS_DIR.$hint"
        continue
    }
    $null = & $gperf --version 2>$null
    if ($LASTEXITCODE -ne 0) { Fail "gperf beside Bazel's bash (from $src) does not run (exit $LASTEXITCODE)" }
}

# Slot budget.
$script:checks++
if ($env:CI_SLOT_CPUS -and -not (Test-PosInt $env:CI_SLOT_CPUS)) { Fail 'CI_SLOT_CPUS is set but is not a positive integer' }

# Free space.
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
        if ($free -lt $floor) { Fail "only $free GiB free on drive ${dl}: (workspace or Bazel output root), below the floor of $floor GiB" }
    } catch {
        Fail "cannot read the free space of drive ${dl}: (workspace or Bazel output root)"
    }
}

if ($Class -eq 'build') {
    # clang-cl from LLVM 19, and it must start: exit -1073741502
    # (0xC0000142) means the host cannot start new processes properly.
    $script:checks++
    $cc = Get-Command clang-cl -ErrorAction SilentlyContinue
    if (-not $cc) {
        Fail 'clang-cl (LLVM 19) is not on PATH (CI_WIN_LLVM_DIR)'
    } else {
        $v = @(& $cc.Source --version 2>$null)
        $rc = $LASTEXITCODE
        if ($rc -eq -1073741502) {
            Fail 'clang-cl cannot start on this host (exit 0xC0000142, a process start failure of the host); restart the host'
        } elseif ($rc -ne 0) {
            Fail "clang-cl --version exited with $rc"
        } elseif ("$($v | Select-Object -First 1)" -notmatch 'version 19\.') {
            Fail 'clang-cl on PATH is not LLVM 19'
        }
    }
    # NASM usable by the AV1 codec build (2.16.03; 3.x lacks -Ox).
    $script:checks++
    if (-not (Get-Command nasm -ErrorAction SilentlyContinue)) {
        Fail 'nasm 2.16.03 is not on PATH (CI_WIN_TOOLS_DIR)'
    } elseif (-not (& nasm -hf 2>&1 | Select-String -SimpleMatch -Quiet '-Ox')) {
        Fail 'the nasm on PATH is not usable by the AV1 codec build (3.x); provide 2.16.03'
    }
}

if ($Class -eq 'iis') {
    $script:checks++
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py -or $py.Source -like '*\WindowsApps\*') { Fail 'no usable python on PATH (CI_WIN_PYTHON_DIR)' }
    $script:checks++
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Fail 'git is not on PATH' }
}

# Visual Studio with the C++ tools.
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
if (-not $vsOk) {
    if ($Class -eq 'build') { Fail 'no Visual Studio 2022 with vcvars64.bat found (vswhere)' }
    else { Warn 'no Visual Studio 2022 with vcvars64.bat found (vswhere); a cold optimizer pin build would fail' }
}

if ($script:failures -gt 0) {
    Write-Host "runner conformance: $($script:failures) of $($script:checks) checks failed on runner $runner (class $Class)"
    exit 1
}
Write-Host "runner conformance ok: $($script:checks) checks, class $Class"
exit 0

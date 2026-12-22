# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Hand the MSVC environment of vcvars64.bat to the later steps of a Windows
# build job: INCLUDE, LIB and PATH go to $env:GITHUB_ENV. Every Windows job
# that builds with Bazel in the pull request, full and release pipelines calls
# this script, so the jobs cannot drift apart.
#
# PATH is written once. A later PATH line would override an earlier one, and
# would drop the MSVC and Windows Kits tools (rc.exe, mt.exe) again.
$ErrorActionPreference = 'Continue'

# Build Tools installs are products too: without -products * vswhere reports
# nothing on a host that has only them.
$vsDir = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path -LiteralPath $vswhere) {
  $vsDir = & $vswhere -products * -latest -property installationPath 2>$null
}
if (-not $vsDir -or -not (Test-Path -LiteralPath "$vsDir\VC\Auxiliary\Build\vcvars64.bat")) {
  # Fallback: probe the usual installation directories.
  $vsDir = @(
    (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\2022\Community'),
    (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\BuildTools'),
    (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\2022\BuildTools'),
    (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\Community')
  ) | Where-Object { Test-Path -LiteralPath "$_\VC\Auxiliary\Build\vcvars64.bat" } | Select-Object -First 1
}
if (-not $vsDir) {
  Write-Host "::error::no Visual Studio installation found"
  throw "no Visual Studio installation found"
}
$vcvars = "$vsDir\VC\Auxiliary\Build\vcvars64.bat"

# Full path through ComSpec: an MSYS2 cmd on PATH would shadow
# System32\cmd.exe.
$vcPath = $null
& "$env:ComSpec" /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
  if ($_ -match '^PATH=(.*)$') {
    $vcPath = $Matches[1]
  } elseif ($_ -match '^(INCLUDE|LIB)=(.*)$') {
    "$($Matches[1])=$($Matches[2])" | Out-File -FilePath $env:GITHUB_ENV -Encoding utf8 -Append
  }
}

# The MSYS2 tools (coreutils, gperf) and Ninja go in front, for the genrules
# and the cmake builds; behind them the vcvars PATH, which ends with the
# original one.
$extra = Join-Path $env:SystemDrive 'msys64\usr\bin'
$ninja = Get-Command ninja -ErrorAction SilentlyContinue
if ($ninja) { $extra = "$extra;" + (Split-Path $ninja.Source) }
if (-not $vcPath) { $vcPath = $env:PATH }
"PATH=$extra;$vcPath" | Out-File -FilePath $env:GITHUB_ENV -Encoding utf8 -Append

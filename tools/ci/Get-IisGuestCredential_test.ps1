# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Hermetic test for Get-IisGuestCredential.ps1. It uses made-up values and a
# protected file of its own in a temporary directory; it never reads the
# runner's credential. Restores the environment it changes.
# Run: powershell -NoProfile -File tools\ci\Get-IisGuestCredential_test.ps1
$ErrorActionPreference = 'Continue'
. (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'Get-IisGuestCredential.ps1')
$fails = 0
function Check { param([string]$Name, [bool]$Ok) if ($Ok) { Write-Host "PASS: $Name" } else { Write-Host "FAIL: $Name"; $script:fails += 1 } }

# Runs the helper with the console output captured; returns the credential,
# the captured text and the error message (empty when none).
function Invoke-Helper {
    $sw = New-Object System.IO.StringWriter
    $old = [Console]::Out
    [Console]::SetOut($sw)
    $c = $null; $err = ''
    try { $c = Get-IisGuestCredential } catch { $err = "$($_.Exception.Message)" } finally { [Console]::SetOut($old) }
    return @{ Cred = $c; Out = $sw.ToString(); Err = $err }
}

$saved = @{}
foreach ($n in 'CI_IIS_VM_CRED_FILE', 'CI_IIS_VM_ADMIN_PASSWORD', 'GITHUB_ACTIONS') { $saved[$n] = [Environment]::GetEnvironmentVariable($n) }
function Set-Env([string]$Name, [string]$Value) { [Environment]::SetEnvironmentVariable($Name, $(if ($Value) { $Value } else { $null })) }

$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ('iiscred-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
try {
    $fileValue = 'file-value-1%x'
    $envValue = 'env-value-2'
    $credFile = Join-Path $tmp 'cred.xml'
    New-Object System.Management.Automation.PSCredential('GuestAdmin', (ConvertTo-SecureString $fileValue -AsPlainText -Force)) |
        Export-Clixml -LiteralPath $credFile
    Check 'the protected file holds no readable value' (-not ((Get-Content -LiteralPath $credFile -Raw).Contains($fileValue)))

    Set-Env 'GITHUB_ACTIONS' ''

    Set-Env 'CI_IIS_VM_CRED_FILE' ''; Set-Env 'CI_IIS_VM_ADMIN_PASSWORD' ''
    $r = Invoke-Helper
    Check 'no file: returns null, no error' (($null -eq $r.Cred) -and ($r.Err -eq ''))

    Set-Env 'CI_IIS_VM_ADMIN_PASSWORD' $envValue
    $r = Invoke-Helper
    Check 'only the legacy variable set: returns null' (($null -eq $r.Cred) -and ($r.Err -eq '') -and ($r.Out -eq ''))

    Set-Env 'CI_IIS_VM_CRED_FILE' $credFile
    $r = Invoke-Helper
    Check 'file: reads the credential, ignores the legacy variable' (($r.Cred -ne $null) -and ($r.Cred.GetNetworkCredential().Password -eq $fileValue))
    Check 'file: carries its own user name' ($r.Cred.UserName -eq 'GuestAdmin')
    Check 'outside Actions: prints nothing' ($r.Out -eq '')

    Set-Env 'GITHUB_ACTIONS' 'true'
    $r = Invoke-Helper
    Set-Env 'GITHUB_ACTIONS' ''
    $lines = @($r.Out -split "`r?`n" | Where-Object { $_ -ne '' })
    Check 'Actions: exactly one output line, the escaped mask command' (($lines.Count -eq 1) -and ($lines[0] -eq '::add-mask::file-value-1%25x'))

    Set-Env 'CI_IIS_VM_CRED_FILE' (Join-Path $tmp 'missing.xml')
    $r = Invoke-Helper
    Check 'missing file: fails' (($null -eq $r.Cred) -and ($r.Err -match 'does not exist'))

    $multi = Join-Path $tmp 'multi.xml'
    $multiValue = "line-1`nline-2"
    New-Object System.Management.Automation.PSCredential('GuestAdmin', (ConvertTo-SecureString $multiValue -AsPlainText -Force)) |
        Export-Clixml -LiteralPath $multi
    Set-Env 'CI_IIS_VM_CRED_FILE' $multi
    Set-Env 'GITHUB_ACTIONS' 'true'
    $r = Invoke-Helper
    Set-Env 'GITHUB_ACTIONS' ''
    Check 'multi-line value: fails, prints nothing' (($null -eq $r.Cred) -and ($r.Err -match 'single line') -and ($r.Out -eq ''))
    $crFile = Join-Path $tmp 'cr.xml'
    $crValue = "cr-value`r"
    New-Object System.Management.Automation.PSCredential('GuestAdmin', (ConvertTo-SecureString $crValue -AsPlainText -Force)) |
        Export-Clixml -LiteralPath $crFile
    Set-Env 'CI_IIS_VM_CRED_FILE' $crFile
    $r = Invoke-Helper
    Check 'value with CR: fails' (($null -eq $r.Cred) -and ($r.Err -match 'single line'))

    $notCred = Join-Path $tmp 'notcred.xml'
    'just a string' | Export-Clixml -LiteralPath $notCred
    Set-Env 'CI_IIS_VM_CRED_FILE' $notCred
    $r = Invoke-Helper
    Check 'file without a credential: fails' (($null -eq $r.Cred) -and ($r.Err -match 'does not hold a credential'))

    $bad = Join-Path $tmp 'bad.xml'
    $text = Get-Content -LiteralPath $credFile -Raw
    $text = [regex]::Replace($text, '(<SS N="Password">)[0-9a-fA-F]+(</SS>)', '${1}01000000d08c9ddf0115d1118c7a00c04fc297eb00${2}')
    Set-Content -LiteralPath $bad -Value $text -Encoding UTF8
    Set-Env 'CI_IIS_VM_CRED_FILE' $bad
    $r = Invoke-Helper
    Check 'unreadable protected value: fails with a plain message' (($null -eq $r.Cred) -and ($r.Err -match 'cannot be read|empty password'))
} finally {
    foreach ($n in $saved.Keys) { [Environment]::SetEnvironmentVariable($n, $saved[$n]) }
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
}

if ($fails -gt 0) { Write-Host "$fails check(s) failed"; exit 1 }
Write-Host 'all checks passed'
exit 0

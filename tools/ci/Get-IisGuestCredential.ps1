# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Get-IisGuestCredential.ps1: the guest Administrator credential for the IIS
# test steps that drive a Hyper-V guest. Dot-source this file, then call
# Get-IisGuestCredential. It returns a PSCredential, or $null when the runner
# provides none.
#
# CI_IIS_VM_CRED_FILE names a protected file: a PSCredential written with
# Export-Clixml. Windows protects its password with DPAPI for the account that
# wrote it, so only that account (the runner's service account) can read it
# back; the file holds no readable value. See docs/ci/runner-environment.md.
# When CI_IIS_VM_CRED_FILE is not set, CI_IIS_VM_ADMIN_PASSWORD is read
# instead. That fallback is transitional and will be removed.
#
# Under GitHub Actions the password is registered with ::add-mask:: as soon as
# it is read, so the runner hides it in every later log line. The value is
# never printed. Windows PowerShell 5.1 compatible; ASCII only.

function Get-IisGuestCredential {
    [CmdletBinding()]
    param(
        # User name for the transitional variable; a protected file carries
        # its own.
        [string]$UserName = 'Administrator'
    )

    $cred = $null
    $path = $env:CI_IIS_VM_CRED_FILE
    if ($path) {
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            throw 'CI_IIS_VM_CRED_FILE names a file that does not exist or cannot be seen by this account'
        }
        $obj = $null
        try {
            $obj = Import-Clixml -LiteralPath $path -ErrorAction Stop
        } catch {
            # The underlying message never contains the value; keep ours plain.
            throw 'the file named by CI_IIS_VM_CRED_FILE cannot be read by this account (it must be written by the account that runs this step)'
        }
        if (-not ($obj -is [System.Management.Automation.PSCredential])) {
            throw 'the file named by CI_IIS_VM_CRED_FILE does not hold a credential'
        }
        $cred = $obj
    } elseif ($env:CI_IIS_VM_ADMIN_PASSWORD) {
        $secure = ConvertTo-SecureString $env:CI_IIS_VM_ADMIN_PASSWORD -AsPlainText -Force
        $cred = New-Object System.Management.Automation.PSCredential($UserName, $secure)
    } else {
        return $null
    }

    $plain = $cred.GetNetworkCredential().Password
    if ([string]::IsNullOrEmpty($plain)) {
        throw 'the guest credential has an empty password'
    }
    if ($env:GITHUB_ACTIONS -eq 'true') {
        # Workflow command data escaping, so the runner masks the exact value.
        $escaped = $plain.Replace('%', '%25').Replace("`r", '%0D').Replace("`n", '%0A')
        # Straight to the process output: not into a transcript or the pipeline.
        [Console]::Out.WriteLine('::add-mask::' + $escaped)
        [Console]::Out.Flush()
        $escaped = $null
    }
    $plain = $null
    return $cred
}

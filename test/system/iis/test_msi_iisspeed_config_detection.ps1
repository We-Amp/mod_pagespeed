# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# test_msi_iisspeed_config_detection.ps1 - checks that the IIS installer does
# not seed its default pagespeed.config files on a server that IISpeed
# configured.
#
# The module reads pagespeed.config before iiswebspeed.config, so a seeded
# default would hide the IISpeed settings. The installer searches for the
# IISpeed files (IISPEEDSERVERCONFIG, IISPEEDSITECONFIG) and the two default
# config components are conditioned on them. This test opens the built MSI in
# a client-side session, points the searches at a scratch directory tree,
# runs AppSearch and evaluates the conditions the package itself carries in
# its Component table. Nothing is installed and the machine is not changed,
# apart from a scratch HKCU key that is removed again.
#
# Usage: test_msi_iisspeed_config_detection.ps1 -MsiPath <path to the .msi>
# Exit code 0 when every scenario passes.

param(
    [Parameter(Mandatory = $true)]
    [string]$MsiPath
)

$ErrorActionPreference = 'Stop'

function Invoke-Com($obj, [string]$member, [string]$kind, $argList) {
    $flags = [System.Reflection.BindingFlags]::$kind
    # COM rejects PowerShell-wrapped values (DISP_E_TYPEMISMATCH): pass the
    # base objects.
    $plain = $null
    if ($null -ne $argList) {
        $plain = [object[]]@($argList | ForEach-Object { $_.PSObject.BaseObject })
    }
    return $obj.GetType().InvokeMember($member, $flags, $null, $obj, $plain)
}

$scratch = Join-Path ([System.IO.Path]::GetTempPath()) ("msi-iisspeed-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $scratch | Out-Null
$regKey = "Software\WeAmpMsiTest-" + [guid]::NewGuid().ToString('N')
$installer = New-Object -ComObject WindowsInstaller.Installer
$failures = 0

try {
    # A copy of the package whose web-root registry search reads a scratch
    # HKCU key instead of the IIS key under HKLM.
    $msi = Join-Path $scratch 'under-test.msi'
    Copy-Item -LiteralPath $MsiPath -Destination $msi
    $db = Invoke-Com $installer 'OpenDatabase' 'InvokeMethod' @($msi, 1)
    $view = Invoke-Com $db 'OpenView' 'InvokeMethod' @("UPDATE ``RegLocator`` SET ``Root`` = 1, ``Key`` = '$regKey' WHERE ``Signature_`` = 'IISpeedSiteConfigSearch'")
    Invoke-Com $view 'Execute' 'InvokeMethod' $null | Out-Null
    Invoke-Com $view 'Close' 'InvokeMethod' $null | Out-Null
    # Every handle is released explicitly: the package cannot be opened again
    # below while one is still alive.
    [System.Runtime.InteropServices.Marshal]::ReleaseComObject($view) | Out-Null

    # The conditions as the package carries them.
    $conditions = @{}
    $view = Invoke-Com $db 'OpenView' 'InvokeMethod' @("SELECT ``Component``, ``Condition`` FROM ``Component``")
    Invoke-Com $view 'Execute' 'InvokeMethod' $null | Out-Null
    while ($rec = Invoke-Com $view 'Fetch' 'InvokeMethod' $null) {
        $name = Invoke-Com $rec 'StringData' 'GetProperty' @(1)
        $conditions[$name] = Invoke-Com $rec 'StringData' 'GetProperty' @(2)
        [System.Runtime.InteropServices.Marshal]::ReleaseComObject($rec) | Out-Null
    }
    Invoke-Com $view 'Close' 'InvokeMethod' $null | Out-Null
    Invoke-Com $db 'Commit' 'InvokeMethod' $null | Out-Null
    [System.Runtime.InteropServices.Marshal]::ReleaseComObject($view) | Out-Null
    [System.Runtime.InteropServices.Marshal]::ReleaseComObject($db) | Out-Null
    $rec = $null; $view = $null; $db = $null
    foreach ($c in @('PagespeedConfig', 'SitePagespeedConfig')) {
        if ([string]::IsNullOrEmpty($conditions[$c])) {
            throw "component $c has no condition in the package"
        }
        Write-Host "condition of ${c}: $($conditions[$c])"
    }

    # name, files to create (relative to the case root), expected install of
    # the server-level and the web-root default.
    $cases = @(
        @{ Name = 'fresh server'; Files = @(); Server = $true; Site = $true },
        @{ Name = 'module upgrade (pagespeed.config present)'; Files = @('ProgramData\We-Amp\PageSpeed\pagespeed.config', 'wwwroot\pagespeed.config'); Server = $true; Site = $true },
        @{ Name = 'IISpeed server-level iiswebspeed.config'; Files = @('ProgramData\We-Amp\IISWebSpeed\iiswebspeed.config'); Server = $false; Site = $false },
        @{ Name = 'IISpeed server-level pagespeed.config'; Files = @('ProgramData\We-Amp\IISWebSpeed\pagespeed.config'); Server = $false; Site = $false },
        @{ Name = 'iiswebspeed.config in the PageSpeed directory'; Files = @('ProgramData\We-Amp\PageSpeed\iiswebspeed.config'); Server = $false; Site = $false },
        @{ Name = 'IISpeed web-root iiswebspeed.config only'; Files = @('wwwroot\iiswebspeed.config'); Server = $true; Site = $false },
        @{ Name = 'IISpeed server-level and web-root files'; Files = @('ProgramData\We-Amp\IISWebSpeed\iiswebspeed.config', 'wwwroot\iiswebspeed.config'); Server = $false; Site = $false }
    )

    $installer.UILevel = 2  # msiUILevelNone
    $caseNo = 0
    foreach ($case in $cases) {
        $caseNo++
        $root = Join-Path $scratch "case$caseNo"
        New-Item -ItemType Directory -Path (Join-Path $root 'ProgramData\We-Amp\PageSpeed') -Force | Out-Null
        New-Item -ItemType Directory -Path (Join-Path $root 'wwwroot') -Force | Out-Null
        foreach ($f in $case.Files) {
            $p = Join-Path $root $f
            New-Item -ItemType Directory -Path (Split-Path -Parent $p) -Force | Out-Null
            Set-Content -LiteralPath $p -Value 'pagespeed on' -Encoding ASCII
        }

        # PathWWWRoot is REG_EXPAND_SZ on a stock server; keep that shape so
        # the search's expansion is exercised too.
        $env:MSITEST_ROOT = $root
        $hkcu = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($regKey)
        $hkcu.SetValue('PathWWWRoot', '%MSITEST_ROOT%\wwwroot', [Microsoft.Win32.RegistryValueKind]::ExpandString)
        $hkcu.Close()

        # A fresh read-only database object and session per scenario: a second
        # session on the same database object does not repeat the file
        # searches. Options 0: a plain client-side session (IgnoreMachineState
        # is refused without elevation). No action beyond AppSearch runs.
        $caseDb = Invoke-Com $installer 'OpenDatabase' 'InvokeMethod' @($msi, 0)
        $session = Invoke-Com $installer 'OpenPackage' 'InvokeMethod' @($caseDb, 0)
        Invoke-Com $session 'Property' 'SetProperty' @('CommonAppDataFolder', "$root\ProgramData\") | Out-Null
        Invoke-Com $session 'Property' 'SetProperty' @('IISWWWROOT', "$root\wwwroot") | Out-Null
        $rc = Invoke-Com $session 'DoAction' 'InvokeMethod' @('AppSearch')
        if ($rc -ne 1) { throw "AppSearch returned $rc" }
        $serverProp = Invoke-Com $session 'Property' 'GetProperty' @('IISPEEDSERVERCONFIG')
        $siteProp = Invoke-Com $session 'Property' 'GetProperty' @('IISPEEDSITECONFIG')
        # EvaluateCondition: 0 false, 1 true, other values are errors.
        $server = Invoke-Com $session 'EvaluateCondition' 'InvokeMethod' @($conditions['PagespeedConfig'])
        $site = Invoke-Com $session 'EvaluateCondition' 'InvokeMethod' @($conditions['SitePagespeedConfig'])
        [System.Runtime.InteropServices.Marshal]::ReleaseComObject($session) | Out-Null
        [System.Runtime.InteropServices.Marshal]::ReleaseComObject($caseDb) | Out-Null
        $session = $null; $caseDb = $null
        [GC]::Collect(); [GC]::WaitForPendingFinalizers()

        $ok = ($server -eq [int]$case.Server) -and ($site -eq [int]$case.Site)
        $state = if ($ok) { 'PASS' } else { 'FAIL'; $failures++ }
        Write-Host ("[{0}] {1}: server default installed={2} (want {3}), web-root default installed={4} (want {5}); IISPEEDSERVERCONFIG='{6}' IISPEEDSITECONFIG='{7}'" -f `
            $state, $case.Name, $server, [int]$case.Server, $site, [int]$case.Site, $serverProp, $siteProp)
    }
} finally {
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($regKey, $false)
    [System.Runtime.InteropServices.Marshal]::ReleaseComObject($installer) | Out-Null
    [GC]::Collect(); [GC]::WaitForPendingFinalizers()
    Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures -gt 0) {
    Write-Host "::error::$failures scenario(s) failed"
    exit 1
}
Write-Host "All scenarios passed"

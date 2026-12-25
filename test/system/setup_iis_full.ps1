# Licensed to the Apache Software Foundation (ASF) under one
# or more contributor license agreements.  See the NOTICE file
# distributed with this work for additional information
# regarding copyright ownership.  The ASF licenses this file
# to you under the Apache License, Version 2.0 (the
# "License"); you may not use this file except in compliance
# with the License.  You may obtain a copy of the License at
#
#   http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing,
# software distributed under the License is distributed on an
# "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
# KIND, either express or implied.  See the License for the
# specific language governing permissions and limitations
# under the License.

<#
.SYNOPSIS
    Setup and manage Full IIS (not IIS Express) for PageSpeed integration tests.

.DESCRIPTION
    This script sets up Full IIS (Windows Server feature) with the PageSpeed native
    module for running integration tests. This is preferred over IIS Express because:
    - Runs as a Windows Service (proper background process)
    - Supports native module registration via GlobalModules
    - More robust process management
    - Works properly over SSH sessions

.PARAMETER Action
    The action to perform: start, stop, status, restart, install, uninstall

.PARAMETER Port
    The port for IIS to listen on (default: 8080)

.PARAMETER SourceRoot
    Path to the mod_pagespeed source root (default: auto-detect)

.PARAMETER NoModule
    Skip installing the PageSpeed module (for baseline testing)

.EXAMPLE
    .\setup_iis_full.ps1 install          # First-time setup
    .\setup_iis_full.ps1 start            # Start IIS (usually already running)
    .\setup_iis_full.ps1 stop             # Stop IIS
    .\setup_iis_full.ps1 status           # Check status
    .\setup_iis_full.ps1 install -NoModule  # Install without PageSpeed module
#>

param(
    [Parameter(Position=0)]
    [ValidateSet('start', 'stop', 'status', 'restart', 'install', 'uninstall')]
    [string]$Action = 'status',

    [int]$Port = 8080,

    [int]$DaemonPort = 8081,

    [string]$SourceRoot = "",

    [switch]$NoModule
)

$ErrorActionPreference = "Stop"

# Configuration
$SiteName = "PageSpeedTestSite"
$AppPoolName = "PageSpeedTestPool"
# The /aspnet streamed-HTML fixture application's app pool (see New-IISSite)
$AspNetAppPoolName = "PageSpeedTestAspNetPool"
$WebRoot = "C:\inetpub\pagespeed_test"
$CacheDir = "C:\pagespeed_cache"
# The extra site's own file cache: two sites in one worker process must not
# share a cache directory (see New-DaemonSite).
$DaemonCacheDir = "C:\pagespeed_cache_daemon"
$LogDir = "C:\pagespeed_logs"
# HTTPS test binding (loopback TLS coverage). Full IIS only -- run_iis_tests.ps1 exports the
# matching PAGESPEED_HTTPS_PORT for the pytest HTTPS suite.
$HttpsPort = 8443
# Dedicated site for the optimizer worker (see New-DaemonSite).
$DaemonSiteName = "PageSpeedDaemonSite"
$DaemonRoot = "C:\inetpub\pagespeed_test_daemon"
# Lane fixture mode_vhosts (see New-ModeSites): one site per module state,
# bound by host name on the main site's port, each with its own root, its
# pagespeed.config and its own file cache.
$ModeSites = @(
    @{ Name = "PageSpeedModeOffSite"; HostName = "pagespeed-off.example.com";
       StateLine = "pagespeed off";
       Root = "C:\inetpub\pagespeed_test_mode_off"; Cache = "C:\pagespeed_cache_mode_off" },
    # "pagespeed standby" is not read on IIS; EnableRewriting is.
    @{ Name = "PageSpeedModeStandbySite"; HostName = "pagespeed-standby.example.com";
       StateLine = "pagespeed EnableRewriting standby";
       Root = "C:\inetpub\pagespeed_test_mode_standby"; Cache = "C:\pagespeed_cache_mode_standby" },
    # Lane fixture operator_vhosts (system/test_operator_controls.py). Extra
    # lines come last: a match line owns every line below it.
    @{ Name = "PageSpeedOperatorClosedSite"; HostName = "operator-closed.example.com";
       StateLine = "pagespeed on";
       Root = "C:\inetpub\pagespeed_test_operator_closed"; Cache = "C:\pagespeed_cache_operator_closed";
       Extra = @("pagespeed EnableCachePurge on", "pagespeed PurgeMethod PURGE", "pagespeed BlockPurges method,whole",
                 "pagespeed IgnoreClientDirectives none",
                 "path:/mod_pagespeed_example/images/.*", "pagespeed BlockPurges none",
                 "path:/mod_pagespeed_test/operator_controls/directory/.*", "pagespeed IgnoreClientDirectives no-transform") },
    @{ Name = "PageSpeedOperatorOpenSite"; HostName = "operator-open.example.com";
       StateLine = "pagespeed on";
       Root = "C:\inetpub\pagespeed_test_operator_open"; Cache = "C:\pagespeed_cache_operator_open";
       Extra = @("pagespeed EnableCachePurge on", "pagespeed PurgeMethod PURGE", "pagespeed BlockPurges none",
                 "pagespeed IgnoreClientDirectives no-transform",
                 "path:/mod_pagespeed_example/images/.*", "pagespeed BlockPurges method",
                 "path:/mod_pagespeed_test/operator_controls/directory/.*", "pagespeed IgnoreClientDirectives none") },
    @{ Name = "PageSpeedOperatorSharedASite"; HostName = "operator-shared-a.example.com";
       StateLine = "pagespeed on";
       Root = "C:\inetpub\pagespeed_test_operator_shared_a"; Cache = "C:\pagespeed_cache_operator_shared";
       Extra = @("pagespeed EnableCachePurge on", "pagespeed PurgeMethod PURGE", "pagespeed BlockPurges none") },
    @{ Name = "PageSpeedOperatorSharedBSite"; HostName = "operator-shared-b.example.com";
       StateLine = "pagespeed on";
       Root = "C:\inetpub\pagespeed_test_operator_shared_b"; Cache = "C:\pagespeed_cache_operator_shared";
       Extra = @("pagespeed EnableCachePurge on", "pagespeed PurgeMethod PURGE", "pagespeed BlockPurges console,whole",
                 # The name of the purge record: a warning, and the site runs (cases.json asks it for both answers).
                 "pagespeed CacheFlushFilename cache.flush") },
    @{ Name = "PageSpeedOperatorOtherModeSite"; HostName = "operator-other-mode.example.com";
       StateLine = "pagespeed on";
       Root = "C:\inetpub\pagespeed_test_operator_other_mode"; Cache = "C:\pagespeed_cache_operator_modes";
       Extra = @("pagespeed EnableCachePurge on", "pagespeed PurgeMethod PURGE", "pagespeed BlockPurges none") },
    @{ Name = "PageSpeedOperatorOtherModeOffSite"; HostName = "operator-other-mode-off.example.com";
       StateLine = "pagespeed on";
       Root = "C:\inetpub\pagespeed_test_operator_other_mode_off"; Cache = "C:\pagespeed_cache_operator_modes";
       Extra = @("pagespeed EnableCachePurge off", "pagespeed PurgeMethod PURGE", "pagespeed BlockPurges all") }
)
# Lane fixture xfp_vhosts (see New-XfpSites): two sites bound by host name on
# the main site's port, with RespectXForwardedProto on. xfp-map maps its
# public https address onto the back-end one (the upgrade-note remedy for a
# proxy that reaches IIS on a port other than the default); xfp-plain is the
# same site without the mapping.
$XfpSites = @(
    @{ Name = "PageSpeedXfpMapSite"; HostName = "xfp-map.example.com"; Map = $true;
       Root = "C:\inetpub\pagespeed_test_xfp_map"; Cache = "C:\pagespeed_cache_xfp_map" },
    @{ Name = "PageSpeedXfpPlainSite"; HostName = "xfp-plain.example.com"; Map = $false;
       Root = "C:\inetpub\pagespeed_test_xfp_plain"; Cache = "C:\pagespeed_cache_xfp_plain" }
)
# Lane fixture daemon_arm (see New-DaemonHostSites): two sites bound by host
# name on the main site's port, both handing in-place optimization to the
# optimizer worker; the second one also carries the main site's rule pack.
$DaemonHostSites = @(
    @{ Name = "PageSpeedDaemonHostSite"; HostName = "daemon.example.com"; Packs = $false;
       Root = "C:\inetpub\pagespeed_test_daemon_host"; Cache = "C:\pagespeed_cache_daemon_host" },
    @{ Name = "PageSpeedDaemonPackSite"; HostName = "rulepacks.example.com"; Packs = $true;
       Root = "C:\inetpub\pagespeed_test_daemon_packs"; Cache = "C:\pagespeed_cache_daemon_packs" }
)
# The extra sites' file caches, cleaned and created with the main one.
$ModeCacheDirs = @(($ModeSites + $XfpSites + $DaemonHostSites) | ForEach-Object { $_.Cache } | Select-Object -Unique)

# Auto-detect source root if not provided
if (-not $SourceRoot) {
    # Try multiple locations
    $scriptParent = $null
    try {
        $scriptItem = Get-Item $PSScriptRoot -ErrorAction SilentlyContinue
        if ($scriptItem -and $scriptItem.Parent -and $scriptItem.Parent.Parent) {
            $scriptParent = $scriptItem.Parent.Parent.FullName
        }
    } catch { }

    $possibleRoots = @(
        "C:\pagespeed",
        $scriptParent,
        "\\host.lan\Data"
    )
    foreach ($root in $possibleRoots) {
        if ($root -and (Test-Path "$root\install\mod_pagespeed_example")) {
            $SourceRoot = $root
            break
        }
    }
    if (-not $SourceRoot) {
        $SourceRoot = "C:\pagespeed"
    }
}

# Paths to test content
$ExampleSource = "$SourceRoot\install\mod_pagespeed_example"
$TestSource = "$SourceRoot\install\mod_pagespeed_test"
$DoNotModifySource = "$SourceRoot\install\do_not_modify"
# ASP.NET streamed-HTML fixtures (stream.aspx), served under /aspnet
$AspNetFixtureSource = "$SourceRoot\test\system\iis\aspnet"

# Path to built PageSpeed module
$ModulePath = "$SourceRoot\bazel-bin\pagespeed\iis\pagespeed_iis.dll"

function Write-Status {
    param([string]$Message, [string]$Color = "White")
    Write-Host "[IIS Setup] " -NoNewline -ForegroundColor Cyan
    Write-Host $Message -ForegroundColor $Color
}

function Test-IISInstalled {
    try {
        $feature = Get-WindowsFeature -Name Web-Server -ErrorAction Stop
        return $feature.Installed
    } catch {
        # Not on Server, check for IIS service
        $service = Get-Service -Name W3SVC -ErrorAction SilentlyContinue
        return $null -ne $service
    }
}

function Test-AppCmdExists {
    $appcmd = "$env:SystemRoot\System32\inetsrv\appcmd.exe"
    return Test-Path $appcmd
}

function Invoke-AppCmd {
    # Use $args (automatic variable) instead of a named parameter to capture
    # ALL positional arguments. PowerShell's param([string[]]$X) only binds
    # the first positional value; remaining args are silently dropped.
    $appcmd = "$env:SystemRoot\System32\inetsrv\appcmd.exe"
    if (-not (Test-Path $appcmd)) {
        throw "appcmd.exe not found. Is IIS installed?"
    }
    & $appcmd @args 2>&1
}

function Reset-PageSpeedTestCache {
    # Recycle the IIS app pool first, then purge the on-disk PageSpeed file
    # cache. Order matters: a w3wp from a prior workflow job may still be
    # running on a persistent Windows runner and holding file handles on
    # cache entries. If we
    # purge before the recycle, Remove-Item partially fails on locked files
    # (silently, under -ErrorAction SilentlyContinue) and the w3wp may also
    # service one more request in the gap, rewriting cache entries with the
    # prior job's Last-Modified header before the recycle drops the
    # in-memory LRU. Recycle first -> wait for the old w3wp to actually exit
    # (a recycle only INITIATES the drain, and AppVerifier + page heap make
    # the teardown slow) -> then purge.
    #
    # mod_pagespeed's rewrite cache is keyed by input URL + content hash --
    # NOT by file mtime -- so a cached rewrite from a previous job hits on
    # the same Puzzle.jpg bytes and serves back the prior job's embedded
    # Last-Modified header, while origin (?PageSpeed=off) honestly serves
    # the freshly-stamped fixture mtime. That divergence is the stale
    # Last-Modified defect this purge exists to prevent.
    #
    # Cache paths purged:
    #   - $CacheDir                                  (test config: C:\pagespeed_cache)
    #   - C:\ProgramData\We-Amp\PageSpeed\cache      (shipped default in
    #     install/iis/pagespeed.config line 17 -- safety net in case a
    #     misconfigured run falls back to the production default)
    #   - C:\PageSpeed\cache                         (legacy IISpeed XML
    #     schema default)
    #
    # The whole block is best-effort but LOUD about partial failures:
    # purge errors get surfaced via Write-Status Yellow so a future
    # ACL/lock regression turns the CI log yellow instead of failing
    # silently. Idempotent and safe on cold first-job runners.

    # Step 1: recycle app pool (drops in-memory rewrite cache + releases
    # file handles so the subsequent Remove-Item can complete).
    try {
        Import-Module WebAdministration -ErrorAction SilentlyContinue
        if (Get-Command Restart-WebAppPool -ErrorAction SilentlyContinue) {
            foreach ($pool in @($AppPoolName, $AspNetAppPoolName)) {
                Restart-WebAppPool -Name $pool -ErrorAction SilentlyContinue
                Write-Status "Recycled app pool: $pool" "Gray"
            }
        }
    } catch { }

    # Wait for the OLD worker to actually exit before touching cache files it
    # may still be writing (cyclone.dat is held open for the process
    # lifetime). A recycle only INITIATES the drain, and under AppVerifier +
    # page heap a w3wp teardown runs far past the blind 2s sleep this
    # replaces (the blind sleep produced locked-file purge failures in
    # 4 of 8 nightly
    # iterations). Poll via appcmd -- same idiom as the rest of this script,
    # no WebAdministration dependency; an erroring/empty listing (pool not
    # created yet on a cold runner) reads as "no worker", the goal state.
    # Bounded and non-fatal: this purge is a best-effort safety net shared by
    # the PR lanes, and a lingering CROSS-JOB worker must not hard-fail them
    # (the AppVerif matrix does its own stop-wait-purge and fails loud).
    # Both pools can hold the cache: the module is global, so the /aspnet
    # application's worker opens the same cyclone.dat as the main pool's.
    foreach ($pool in @($AppPoolName, $AspNetAppPoolName)) {
        $wpGone = $false
        foreach ($wait in 1..30) {
            $wps = @()
            try { $wps = Invoke-AppCmd list wp "/apppool.name:$pool" } catch { }
            if ("$wps" -notmatch 'WP "\d+"') { $wpGone = $true; break }
            Start-Sleep -Seconds 1
        }
        if (-not $wpGone) {
            Write-Status "Warning: $pool worker still draining after 30s; purging around residual locks" "Yellow"
        }
    }

    # Step 2: purge stale on-disk cache. Loud on partial failure.
    foreach ($staleCache in (@($CacheDir, $DaemonCacheDir) + $ModeCacheDirs + @(
                              "C:\ProgramData\We-Amp\PageSpeed\cache",
                              "C:\PageSpeed\cache"))) {
        if (Test-Path $staleCache) {
            $purgeErr = $null
            Remove-Item "$staleCache\*" -Recurse -Force `
                -ErrorAction SilentlyContinue -ErrorVariable purgeErr
            if ($purgeErr -and $purgeErr.Count -gt 0) {
                Write-Status ("Warning: purge of {0} had {1} error(s); first: {2}" -f `
                    $staleCache, $purgeErr.Count, $purgeErr[0]) "Yellow"
            } else {
                Write-Status "Purged stale PageSpeed file cache at $staleCache" "Gray"
            }
            # Defensive post-check: if residual entries remain, surface it
            # so a future lock/ACL regression that bypasses the error stream
            # still shows up yellow in CI logs.
            $residual = Get-ChildItem -Path $staleCache -Recurse -Force `
                -ErrorAction SilentlyContinue | Measure-Object
            if ($residual.Count -gt 0) {
                Write-Status ("Warning: {0} still has {1} entries after purge" -f `
                    $staleCache, $residual.Count) "Yellow"
            }
        }
    }
}

function Initialize-TestEnvironment {
    Write-Status "Initializing test environment..."

    # Recycle app pool + purge stale PageSpeed file cache from prior runs.
    # See Reset-PageSpeedTestCache for the full rationale.
    Reset-PageSpeedTestCache

    # Start every run without the statistics logs and the rule pack decision
    # logs of an earlier one.
    Remove-Item "$LogDir\stats_log_*" -Force -ErrorAction SilentlyContinue
    Remove-Item "$LogDir\packs" -Recurse -Force -ErrorAction SilentlyContinue

    # Create directories
    # Include C:\PageSpeed\cache as a safety net -- the legacy IISpeed XML
    # schema defaulted fileCachePath to this path. The shipped install/iis/pagespeed.config
    # uses C:\ProgramData\We-Amp\PageSpeed\cache instead, but cold runners
    # may have either present.
    (@($WebRoot, $CacheDir, $DaemonCacheDir, $LogDir, "C:\PageSpeed", "C:\PageSpeed\cache") + $ModeCacheDirs) | ForEach-Object {
        if (-not (Test-Path $_)) {
            New-Item -ItemType Directory -Path $_ -Force | Out-Null
            Write-Status "Created directory: $_" "Gray"
        }
    }

    # Set permissions on cache and log directories
    # IIS app pools run as IIS AppPool\<pool-name> or as IUSR
    try {
        $rule = New-Object System.Security.AccessControl.FileSystemAccessRule(
            "IIS_IUSRS", "FullControl", "ContainerInherit,ObjectInherit", "None", "Allow")

        foreach ($dir in (@($CacheDir, $DaemonCacheDir, $LogDir, "C:\PageSpeed\cache") + $ModeCacheDirs)) {
            $acl = Get-Acl $dir
            $acl.AddAccessRule($rule)
            Set-Acl $dir $acl
        }

        Write-Status "Set IIS_IUSRS permissions on cache/log directories" "Gray"
    } catch {
        Write-Status "Warning: Could not set permissions: $_" "Yellow"
    }

    # Remove stale web.config from previous runs: appcmd calls against the
    # site make IIS parse the site's web.config, and a leftover one can carry
    # sections this run does not register. New-WebConfig writes a fresh one
    # (with the site's MIME types and compression switches) after module
    # installation.
    $staleConfig = "$WebRoot\web.config"
    if (Test-Path $staleConfig) {
        Remove-Item $staleConfig -Force
        Write-Status "Removed stale web.config" "Gray"
    }

    # Also remove stale pagespeed.config from previous runs
    $stalePagespeedConfig = "$WebRoot\pagespeed.config"
    if (Test-Path $stalePagespeedConfig) {
        Remove-Item $stalePagespeedConfig -Force
        Write-Status "Removed stale pagespeed.config" "Gray"
    }

    # Copy test content
    Write-Status "Copying test content..."

    if (Test-Path $ExampleSource) {
        $destExample = "$WebRoot\mod_pagespeed_example"
        if (Test-Path $destExample) { Remove-Item $destExample -Recurse -Force }
        Copy-Item $ExampleSource $destExample -Recurse
        Write-Status "Copied example content to $destExample" "Gray"
    } else {
        Write-Status "Warning: Example source not found at $ExampleSource" "Yellow"
    }

    if (Test-Path $TestSource) {
        $destTest = "$WebRoot\mod_pagespeed_test"
        if (Test-Path $destTest) { Remove-Item $destTest -Recurse -Force }
        Copy-Item $TestSource $destTest -Recurse
        Write-Status "Copied test content to $destTest" "Gray"
    } else {
        Write-Status "Warning: Test source not found at $TestSource" "Yellow"
    }

    if (Test-Path $DoNotModifySource) {
        $destDoNotModify = "$WebRoot\do_not_modify"
        if (Test-Path $destDoNotModify) { Remove-Item $destDoNotModify -Recurse -Force }
        Copy-Item $DoNotModifySource $destDoNotModify -Recurse
        Write-Status "Copied do_not_modify content" "Gray"
    }

    if (Test-Path $AspNetFixtureSource) {
        $destAspNet = "$WebRoot\aspnet"
        if (Test-Path $destAspNet) { Remove-Item $destAspNet -Recurse -Force }
        Copy-Item $AspNetFixtureSource $destAspNet -Recurse
        Write-Status "Copied ASP.NET fixture content to $destAspNet" "Gray"
    } else {
        Write-Status "Warning: ASP.NET fixture source not found at $AspNetFixtureSource" "Yellow"
    }

    # Refresh LastWriteTime on all copied fixture files so IIS emits a fresh
    # Last-Modified header. The release tarball / repo checkout can deliver
    # files with stale mtimes (e.g. the build date of a prior release baked
    # into the Hyper-V snapshot). mod_pagespeed's extend_cache filter
    # propagates the input's Last-Modified into the rewritten resource for
    # single-input on-the-fly transforms (RewriteDriver::Write +
    # ServerContext::SetDefaultLongCacheHeaders); when the file is old enough
    # that mod_pagespeed treats the cache entry as stale and re-rewrites with
    # a current-time Last-Modified, test_cache_extended_preserves_last_modified
    # sees origin (file mtime) != extended (now) and fails. Refreshing the
    # mtime to install-time anchors both sides to the same recent timestamp.
    $now = Get-Date
    foreach ($contentRoot in @("$WebRoot\mod_pagespeed_example", "$WebRoot\mod_pagespeed_test", "$WebRoot\do_not_modify", "$WebRoot\aspnet")) {
        if (Test-Path $contentRoot) {
            Get-ChildItem -Path $contentRoot -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object {
                try { $_.LastWriteTime = $now } catch { }
            }
        }
    }
    Write-Status "Refreshed LastWriteTime on copied fixtures" "Gray"

    # Create per-directory web.config files to match Apache's debug.conf.
    # Apache sets Cache-Control: no-cache for the no_cache/ directory.
    $noCacheDir = "$WebRoot\mod_pagespeed_test\no_cache"
    if (Test-Path $noCacheDir) {
        @"
<?xml version="1.0" encoding="UTF-8"?>
<configuration>
  <system.webServer>
    <staticContent>
      <clientCache cacheControlMode="DisableCache" />
    </staticContent>
  </system.webServer>
</configuration>
"@ | Set-Content "$noCacheDir\web.config" -Encoding UTF8
        Write-Status "Created no-cache web.config for $noCacheDir" "Gray"
    }

    # Inputs an optimized resource must not grow more cacheable than, as
    # Apache's debug.conf and the nginx test configuration set them.
    foreach ($restrictive in @(
            @{ Dir = "cc200p";  Custom = "private" },
            @{ Dir = "cc200ns"; Custom = "no-store" })) {
        $ccDir = "$WebRoot\mod_pagespeed_test\ipro\$($restrictive.Dir)"
        if (Test-Path $ccDir) {
            @"
<?xml version="1.0" encoding="UTF-8"?>
<configuration>
  <system.webServer>
    <staticContent>
      <clientCache cacheControlMode="UseMaxAge" cacheControlMaxAge="00:03:20" cacheControlCustom="$($restrictive.Custom)" />
    </staticContent>
  </system.webServer>
</configuration>
"@ | Set-Content "$ccDir\web.config" -Encoding UTF8
            Write-Status "Created $($restrictive.Custom) web.config for $ccDir" "Gray"
        }
    }

    # Create a simple index.html for testing
    @"
<!DOCTYPE html>
<html>
<head>
    <title>PageSpeed IIS Test</title>
</head>
<body>
    <h1>PageSpeed IIS Test Server</h1>
    <p>Server is running on port $Port</p>
</body>
</html>
"@ | Set-Content "$WebRoot\index.html"
}

function Install-IISComponents {
    Write-Status "Checking IIS installation..."

    if (-not (Test-IISInstalled)) {
        Write-Status "IIS is not installed. Installing..." "Yellow"
        try {
            # Install IIS with compression support
            # Note: Feature names are Web-Stat-Compression (static) and Web-Dyn-Compression (dynamic)
            Install-WindowsFeature -Name Web-Server,Web-Common-Http,Web-Static-Content,Web-Default-Doc,Web-Http-Errors,Web-Http-Logging,Web-Stat-Compression,Web-Dyn-Compression,Web-Mgmt-Console,Web-Mgmt-Tools -IncludeManagementTools
            Write-Status "IIS installed successfully" "Green"
        } catch {
            throw "Failed to install IIS: $_"
        }
    } else {
        Write-Status "IIS is already installed" "Green"
        # Ensure both compression features are installed even if IIS was already
        # present. Each is checked by itself: a server can have only one of them.
        if (Get-Command Get-WindowsFeature -ErrorAction SilentlyContinue) {
            foreach ($featureName in @('Web-Stat-Compression', 'Web-Dyn-Compression')) {
                try {
                    if (-not (Get-WindowsFeature -Name $featureName -ErrorAction Stop).Installed) {
                        Write-Status "Installing $featureName..." "Yellow"
                        Install-WindowsFeature -Name $featureName -ErrorAction Stop | Out-Null
                    }
                } catch {
                    Write-Status "Warning: could not install ${featureName}: $_" "Yellow"
                }
            }
        }
    }

    # On a client edition of Windows there is no Get-WindowsFeature; the
    # optional-feature cmdlets install the same components there. Dynamic
    # compression is what compresses the responses the PageSpeed module
    # generates (rewritten resources, rewritten HTML), so make sure it is on.
    if (-not (Get-Command Get-WindowsFeature -ErrorAction SilentlyContinue)) {
        try {
            $dynamicFeature = Get-WindowsOptionalFeature -Online -FeatureName IIS-HttpCompressionDynamic -ErrorAction Stop
            if ($dynamicFeature.State -ne 'Enabled') {
                Write-Status "Enabling IIS dynamic compression (IIS-HttpCompressionDynamic)..." "Yellow"
                Enable-WindowsOptionalFeature -Online -FeatureName IIS-HttpCompressionDynamic -All -NoRestart | Out-Null
            }
        } catch {
            Write-Status "Warning: could not enable IIS dynamic compression: $_" "Yellow"
        }
    }

    # ASP.NET 4.x hosts the /aspnet streamed-HTML fixture (stream.aspx),
    # which exercises the module's several-sends-per-response path. On Server
    # Web-Asp-Net45 pulls Web-Net-Ext45 and the ISAPI features; on client
    # Windows IIS-ASPNET45 with -All pulls IIS-NetFxExtensibility45 and the
    # ISAPI features. The first run per host pays the feature install. A
    # silent miss would drop the streamed-HTML coverage from the lane, so
    # fail the setup when the feature cannot be enabled.
    if (Get-Command Get-WindowsFeature -ErrorAction SilentlyContinue) {
        try {
            $aspNetFeature = Get-WindowsFeature -Name Web-Asp-Net45 -ErrorAction Stop
            if (-not $aspNetFeature.Installed) {
                Write-Status "Installing ASP.NET 4.x (Web-Asp-Net45)..." "Yellow"
                Install-WindowsFeature -Name Web-Asp-Net45 | Out-Null
                $aspNetFeature = Get-WindowsFeature -Name Web-Asp-Net45 -ErrorAction Stop
            }
            if (-not $aspNetFeature.Installed) {
                throw "Web-Asp-Net45 still not installed after the install attempt"
            }
            Write-Status "ASP.NET 4.x (Web-Asp-Net45): Installed" "Gray"
        } catch {
            throw "Failed to enable ASP.NET 4.x (Web-Asp-Net45), required by the /aspnet streamed-HTML fixture: $_"
        }
    } else {
        try {
            $aspNetFeature = Get-WindowsOptionalFeature -Online -FeatureName IIS-ASPNET45 -ErrorAction Stop
            if ($aspNetFeature.State -ne 'Enabled') {
                Write-Status "Enabling ASP.NET 4.x (IIS-ASPNET45)..." "Yellow"
                Enable-WindowsOptionalFeature -Online -FeatureName IIS-ASPNET45 -All -NoRestart | Out-Null
                $aspNetFeature = Get-WindowsOptionalFeature -Online -FeatureName IIS-ASPNET45 -ErrorAction Stop
            }
            if ($aspNetFeature.State -ne 'Enabled') {
                throw "IIS-ASPNET45 still not Enabled after the enable attempt"
            }
            Write-Status "ASP.NET 4.x (IIS-ASPNET45): $($aspNetFeature.State)" "Gray"
        } catch {
            throw "Failed to enable ASP.NET 4.x (IIS-ASPNET45), required by the /aspnet streamed-HTML fixture: $_"
        }
    }

    # Say which IIS compression modules this host has. The install above only
    # works on Windows Server (Get-WindowsFeature) and the block above covers
    # client editions; without DynamicCompressionModule nothing the PageSpeed
    # module generates (rewritten resources, rewritten HTML) is compressed.
    foreach ($compressionModule in @('StaticCompressionModule', 'DynamicCompressionModule')) {
        $state = 'absent'
        try {
            $listed = (Invoke-AppCmd list module $compressionModule) -join ' '
            if ($listed -match '^MODULE "') { $state = 'present' }
        } catch { }
        Write-Status "IIS compression module ${compressionModule}: $state" "Gray"
    }

    # IIS stops compressing dynamic responses while the host's CPU usage is
    # above a threshold (90% by default). A busy host would then fail the
    # lane's compression checks for a reason that has nothing to do with the
    # module, so move the threshold to the top of the range.
    try {
        Invoke-AppCmd set config /section:system.webServer/httpCompression /dynamicCompressionDisableCpuUsage:100 /dynamicCompressionEnableCpuUsage:99 /commit:apphost | Out-Null
    } catch {
        Write-Status "Warning: could not raise the dynamic-compression CPU threshold: $_" "Yellow"
    }

    # Raise http.sys URL segment length limit. Default is 260 (MAX_PATH),
    # which is too short for PageSpeed combined resource URLs that concatenate
    # many filenames into a single path segment (e.g., a+b+c+d.pagespeed.cc.X.css).
    $httpParams = "HKLM:\SYSTEM\CurrentControlSet\Services\HTTP\Parameters"
    $current = Get-ItemProperty -Path $httpParams -Name "UrlSegmentMaxLength" -ErrorAction SilentlyContinue
    if (-not $current -or $current.UrlSegmentMaxLength -lt 4096) {
        Set-ItemProperty -Path $httpParams -Name "UrlSegmentMaxLength" -Value 4096 -Type DWord
        Write-Status "Set http.sys UrlSegmentMaxLength=4096" "Gray"
        # http.sys is a kernel driver -- use net stop/start which handles it
        # more reliably than Stop-Service (which can leave it in StopPending).
        & net stop http /y 2>$null
        Start-Sleep -Seconds 2
        & net start http 2>$null
        Write-Status "Restarted HTTP service for registry change" "Gray"
    }

    # Ensure services are running
    Start-Service WAS -ErrorAction SilentlyContinue
    Start-Service W3SVC -ErrorAction SilentlyContinue
}

function New-IISSite {
    Write-Status "Configuring IIS site..."

    # Idempotent clean slate: unconditionally delete any pre-existing site and
    # app pool before recreating them, so each run starts from a known-clean
    # site definition. `appcmd add site` is a no-op when the site already
    # exists, so without a delete first an orphaned binding from a prior run
    # (classically an https/*:$HttpsPort binding left behind by an interrupted
    # New-HttpsBinding) would be reused and intermittently block site start.
    # `appcmd delete` just emits a (swallowed) "not found" error when the object
    # is absent, so this is safe on a cold first run too. Delete unconditionally
    # rather than list-then-delete: Invoke-AppCmd merges appcmd's "not found"
    # stderr into its output (2>&1), so a list-based guard is unreliable anyway.
    Write-Status "Removing any pre-existing site: $SiteName" "Gray"
    Invoke-AppCmd delete site $SiteName | Out-Null

    Write-Status "Removing any pre-existing app pool: $AppPoolName" "Gray"
    Invoke-AppCmd delete apppool $AppPoolName | Out-Null

    # Create app pool with no managed code (for native module only)
    Write-Status "Creating application pool: $AppPoolName" "Gray"
    Invoke-AppCmd add apppool /name:$AppPoolName /managedRuntimeVersion:"" /managedPipelineMode:Integrated | Out-Null

    # Configure app pool settings
    Invoke-AppCmd set apppool $AppPoolName /processModel.identityType:ApplicationPoolIdentity | Out-Null
    Invoke-AppCmd set apppool $AppPoolName /autoStart:true | Out-Null

    # Disable idle timeout and periodic recycling for test stability.
    # Without these, the pool may shut down or recycle mid-test, especially
    # under slow conditions like Application Verifier + Page Heap.
    Invoke-AppCmd set apppool $AppPoolName /processModel.idleTimeout:00:00:00 | Out-Null
    Invoke-AppCmd set apppool $AppPoolName /recycling.periodicRestart.time:00:00:00 | Out-Null
    Invoke-AppCmd set apppool $AppPoolName /failure.rapidFailProtection:false | Out-Null

    # Create site
    Write-Status "Creating site: $SiteName on port $Port" "Gray"
    Invoke-AppCmd add site /name:$SiteName /physicalPath:$WebRoot /bindings:"http/*:${Port}:" | Out-Null

    # Assign app pool to site
    Invoke-AppCmd set site $SiteName /applicationDefaults.applicationPool:$AppPoolName | Out-Null

    # /aspnet fixture application: stream.aspx in its own app pool. The main
    # pool stays no-managed-code; this one runs managed v4.0 so ASP.NET can
    # flush an HTML page in several sends. The application inherits the
    # site's web.config, but the module engages only for an application
    # whose own folder holds pagespeed.config, so New-WebConfig copies the
    # config into $WebRoot\aspnet; PageSpeed then rewrites its output like
    # any other page on the site.
    Write-Status "Removing any pre-existing app pool: $AspNetAppPoolName" "Gray"
    Invoke-AppCmd delete apppool $AspNetAppPoolName | Out-Null

    Write-Status "Creating application pool: $AspNetAppPoolName" "Gray"
    Invoke-AppCmd add apppool /name:$AspNetAppPoolName /managedRuntimeVersion:v4.0 /managedPipelineMode:Integrated | Out-Null

    # Same identity / autoStart / idle / recycle / rapid-fail settings as the
    # main pool (see the rationale above).
    Invoke-AppCmd set apppool $AspNetAppPoolName /processModel.identityType:ApplicationPoolIdentity | Out-Null
    Invoke-AppCmd set apppool $AspNetAppPoolName /autoStart:true | Out-Null
    Invoke-AppCmd set apppool $AspNetAppPoolName /processModel.idleTimeout:00:00:00 | Out-Null
    Invoke-AppCmd set apppool $AspNetAppPoolName /recycling.periodicRestart.time:00:00:00 | Out-Null
    Invoke-AppCmd set apppool $AspNetAppPoolName /failure.rapidFailProtection:false | Out-Null

    Write-Status "Creating /aspnet application under $SiteName" "Gray"
    Invoke-AppCmd add app /site.name:$SiteName /path:/aspnet /physicalPath:"$WebRoot\aspnet" /applicationPool:$AspNetAppPoolName | Out-Null

    # The site's MIME types and compression switches live in the site's
    # web.config, which New-WebConfig writes whole. They used to be set here
    # with `appcmd set config <site>`, which writes into that same file -- and
    # New-WebConfig, running later, replaced it, so the site ran without the
    # .webp mapping and without its compression switches.

    Write-Status "IIS site configured successfully" "Green"
}

function New-HttpsBinding {
    # Add an HTTPS binding on $HttpsPort with a self-signed localhost cert so the
    # IIS system tests can exercise the PageSpeed module over TLS.
    #
    # CI runs Full IIS (run_iis_tests.ps1 -UseFullIIS), so HTTPS coverage is
    # wired here only; IIS Express (setup_iis_test.ps1) stays HTTP-only.
    #
    # The server-side HTTPS listener the tests hit needs three things:
    #   1. a cert in LocalMachine\My bound to the port via netsh sslcert;
    #   2. read access on the cert PRIVATE KEY for the IIS worker identity --
    #      without it SChannel cannot present the credential and the handshake
    #      fails (event 36870 / SEC_E_NO_CREDENTIALS);
    #   3. trust in LocalMachine\Root (+ an IP:127.0.0.1 SAN).
    # (3) and the IP SAN are what the module's WinHTTP sub-resource fetcher
    # (asyncwinhttp.cpp) needs to fetch sub-resources over the loopback TLS
    # connection: it sets WINHTTP_FLAG_SECURE, so the self-signed cert must
    # validate for the fetch to succeed. The suite covers both the HTTPS
    # *listener* (serving, headers, and the admin endpoint over TLS) and
    # *resource rewriting* over TLS (test_iis_https.py).
    Write-Status "Configuring HTTPS binding on port $HttpsPort..." "Gray"

    $certFriendlyName = "PageSpeedTestHttps"

    # Reuse a non-expired test cert if one already exists (idempotent across
    # repeated installs on a shared CI runner); otherwise mint a fresh one.
    $cert = Get-ChildItem "Cert:\LocalMachine\My" -ErrorAction SilentlyContinue |
        Where-Object { $_.FriendlyName -eq $certFriendlyName -and $_.NotAfter -gt (Get-Date) } |
        Select-Object -First 1

    if (-not $cert) {
        Write-Status "Creating self-signed certificate ($certFriendlyName)..." "Gray"
        $cert = New-SelfSignedCertificate `
            -CertStoreLocation "Cert:\LocalMachine\My" `
            -FriendlyName $certFriendlyName `
            -Subject "CN=localhost" `
            -TextExtension @("2.5.29.17={text}DNS=localhost&IPAddress=127.0.0.1") `
            -KeyUsage DigitalSignature, KeyEncipherment `
            -NotAfter (Get-Date).AddYears(5)
    } else {
        Write-Status "Reusing existing self-signed certificate (thumbprint $($cert.Thumbprint))" "Gray"
    }

    $thumb = $cert.Thumbprint

    # Grant the IIS worker identity read on the cert's private key so SChannel
    # can present it during the server-side TLS handshake. New-SelfSignedCertificate
    # ACLs the CNG key to SYSTEM + Administrators only; IIS_IUSRS covers all
    # app-pool identities. Best-effort: a failure surfaces as failing HTTPS
    # tests, not a broken install. (Redirect, don't pipe, to keep $LASTEXITCODE.)
    try {
        $rsaKey = [System.Security.Cryptography.X509Certificates.RSACertificateExtensions]::GetRSAPrivateKey($cert)
        if ($rsaKey -and $rsaKey.Key -and $rsaKey.Key.UniqueName) {
            $keyPath = Join-Path $env:ProgramData ("Microsoft\Crypto\Keys\" + $rsaKey.Key.UniqueName)
            & icacls $keyPath /grant "IIS_IUSRS:(R)" > $null 2>&1
            if ($LASTEXITCODE -eq 0) {
                Write-Status "Granted IIS_IUSRS read on the cert private key" "Gray"
            } else {
                Write-Status "WARNING: icacls grant on private key returned exit $LASTEXITCODE" "Yellow"
            }
        } else {
            Write-Status "WARNING: could not resolve cert private-key path for ACL grant" "Yellow"
        }
    } catch {
        Write-Status "WARNING: private-key ACL grant failed: $_" "Yellow"
    }

    # Trust the cert in LocalMachine\Root (forward-looking -- see header). Removed
    # again by Uninstall-IISSite so a shared runner is not left mutated.
    $rootStore = New-Object System.Security.Cryptography.X509Certificates.X509Store("Root", "LocalMachine")
    try {
        $rootStore.Open("ReadWrite")
        if (-not ($rootStore.Certificates | Where-Object { $_.Thumbprint -eq $thumb })) {
            $rootStore.Add($cert)
            Write-Status "Added test certificate to LocalMachine\Root (trusted)" "Gray"
        }
    } finally {
        $rootStore.Close()
    }

    # Add the HTTPS site binding (empty host header -> matches all, no SNI).
    # -join '' coerces appcmd's output to a single string so -notmatch is a
    # regex test (not an array filter) regardless of how many bindings exist.
    $bindings = (Invoke-AppCmd list site $SiteName /text:bindings 2>$null) -join ''
    if ($bindings -notmatch "https/\*:${HttpsPort}:") {
        Invoke-AppCmd set site $SiteName /+"bindings.[protocol='https',bindingInformation='*:${HttpsPort}:']" | Out-Null
        Write-Status "Added https binding *:${HttpsPort}: to $SiteName" "Gray"
    }

    # Bind the cert to the port in HTTP.SYS. Idempotent: delete any stale
    # registration first (a shared runner may carry one from a prior run). The
    # appid is the well-known IIS Manager GUID -- any valid GUID works. Use
    # redirection (not a pipe to Out-Null) so $LASTEXITCODE reflects netsh --
    # piping a native command to a cmdlet leaves $LASTEXITCODE stale (PS #19848).
    $appId = "{4dc3e181-e14b-4a21-b022-59fc669b0914}"
    # Retry the sslcert bind: this is the actual flake source. On a shared CI
    # runner the 0.0.0.0:$HttpsPort registration is contended (concurrent jobs /
    # a racing delete+add), so a single attempt fails intermittently -- and a
    # certless https binding then makes `appcmd start site` fail. Retrying
    # absorbs the transient case; deleting any stale registration before each
    # add keeps it idempotent. (Redirect, don't pipe, to keep $LASTEXITCODE --
    # PS #19848.)
    $sslBound = $false
    $sslAddOut = ""
    for ($sslAttempt = 1; $sslAttempt -le 3; $sslAttempt++) {
        & netsh http delete sslcert ipport=0.0.0.0:$HttpsPort > $null 2>&1
        $sslAddOut = & netsh http add sslcert ipport=0.0.0.0:$HttpsPort certhash=$thumb appid=$appId certstorename=MY 2>&1
        if ($LASTEXITCODE -eq 0) { $sslBound = $true; break }
        Write-Status "WARNING: netsh add sslcert attempt $sslAttempt/3 failed (exit $LASTEXITCODE) for 0.0.0.0:$HttpsPort -- $sslAddOut" "Yellow"
        Start-Sleep -Seconds 2
    }
    if ($sslBound) {
        Write-Status "Bound certificate $thumb to 0.0.0.0:$HttpsPort" "Green"
    } else {
        # Persistent failure (not transient): the https/*:$HttpsPort binding
        # would be certless and block site start. Fail HERE with the true root
        # cause rather than letting Start-IISSite report it as a downstream
        # symptom. The tests need HTTPS (run_iis_tests.ps1 sets
        # PAGESPEED_HTTPS_PORT under -UseFullIIS), so do NOT silently drop it.
        throw ("netsh add sslcert failed after 3 attempts for 0.0.0.0:$HttpsPort " +
               "(last: $sslAddOut). The https/*:$HttpsPort binding would be certless " +
               "and block site start -- aborting at the root cause.")
    }
}

function New-WebConfig {
    Write-Status "Creating web.config and pagespeed.config..."

    # Write web.config with IIS settings only (no <pagespeed> XML section).
    # The IISpeed-adopted module reads pagespeed.config flat files, not a
    # <pagespeed> section in web.config.
    $webConfig = @"
<?xml version="1.0" encoding="UTF-8"?>
<configuration>
  <system.webServer>
    <defaultDocument enabled="true">
      <files>
        <clear />
        <add value="index.html" />
        <add value="default.htm" />
      </files>
    </defaultDocument>

    <directoryBrowse enabled="false" />

    <httpErrors errorMode="Detailed" />

    <!-- MIME types for modern formats. Without .webp, IIS answers a .webp
         request with 404.3, so the module can never fetch a .webp input.
         Each <remove> comes first: IIS 10 ships some of these (.woff2 as
         application/font-woff2) in applicationHost.config, and a second
         entry for the same extension is a configuration error; a <remove>
         of an absent entry is a no-op. -->
    <staticContent>
      <remove fileExtension=".webp" />
      <mimeMap fileExtension=".webp" mimeType="image/webp" />
      <remove fileExtension=".woff2" />
      <mimeMap fileExtension=".woff2" mimeType="font/woff2" />
    </staticContent>

    <urlCompression doStaticCompression="true" doDynamicCompression="true" />

    <httpProtocol>
      <customHeaders>
        <add name="X-PageSpeed-Test" value="IIS-Full" />
      </customHeaders>
    </httpProtocol>

    <!-- Required for PageSpeed combined resource URLs containing '+' -->
    <security>
      <requestFiltering allowDoubleEscaping="true">
        <requestLimits maxUrl="16384" maxQueryString="8192" />
      </requestFiltering>
    </security>

  </system.webServer>

  <!-- automatic/test_extend_cache.py: files that are fresh for a year. -->
  <location path="mod_pagespeed_test/integrity">
    <system.webServer>
      <staticContent>
        <clientCache cacheControlMode="UseMaxAge" cacheControlMaxAge="365.00:00:00" />
      </staticContent>
    </system.webServer>
  </location>

  <!-- system/test_csp_nonce.py: IIS adds the policy after the module. -->
  <location path="mod_pagespeed_test/csp_nonce.html">
    <system.webServer>
      <httpProtocol>
        <customHeaders>
          <add name="Content-Security-Policy" value="script-src 'nonce-c2VydmVyIHNldHM='" />
        </customHeaders>
      </httpProtocol>
    </system.webServer>
  </location>

</configuration>
"@

    $webConfig | Set-Content "$WebRoot\web.config" -Encoding UTF8
    Write-Status "web.config written to $WebRoot\web.config" "Gray"

    # Generate pagespeed.config flat file (IISpeed format)
    $hasModule = (Test-Path $ModulePath) -and (-not $NoModule)

    if ($hasModule) {
        $pagespeedConfig = @"
pagespeed on
pagespeed RewriteLevel CoreFilters
# The tests enable non-core filters and set options per request; the
# request_options_default path below keeps the shipped default.
pagespeed AllowAllRequestOptions on
pagespeed FileCachePath $CacheDir
pagespeed Statistics on
pagespeed StatisticsLogging on
pagespeed LogDir $LogDir
pagespeed EnableCachePurge on
pagespeed RateLimitBackgroundFetches on
pagespeed InPlaceResourceOptimization on
# As in the Apache test configuration: the X-Forwarded-Proto tests
# (test_iis_headers.py) need the module to read the header.
pagespeed RespectXForwardedProto on
pagespeed FetchHttps enable,allow_self_signed
pagespeed CriticalImagesBeaconEnabled false
pagespeed CriticalCssAboveTheFoldOnly off
pagespeed BlockingRewriteKey psatest
pagespeed Library 43 1o978_K0_LNE5_ystNklf http://www.modpagespeed.com/rewrite_javascript.js
# 1MB, not the usual 100KB: under the AppVerifier matrix the 100KB buffer
# holds ~76s of messages, so a fetch_until failure window has rotated out
# before any capture runs. In-memory only; test rig cost is nil.
pagespeed MessageBufferSize 1000000
pagespeed AdminPath /pagespeed_admin
pagespeed StatisticsPath /pagespeed_statistics
pagespeed GlobalStatisticsPath /pagespeed_global_statistics
pagespeed ConsolePath /pagespeed_console
pagespeed MessagesPath /pagespeed_message
pagespeed GlobalAdminPath /pagespeed_global_admin
pagespeed AdminDomains allow admin.example.com
pagespeed StatisticsDomains allow stats.example.com
"@

        # Version-in-headers mode (opt-in): PAGESPEED_TEST_EXPOSE_VERSION=1
        # writes ExposeVersionInHeaders on, so X-Page-Speed carries the product
        # version instead of the generic "on". The default rig leaves it off.
        if ($env:PAGESPEED_TEST_EXPOSE_VERSION -eq '1') {
            $pagespeedConfig += "`r`npagespeed ExposeVersionInHeaders on`r`n"
        }

        # ZeroCopy M1 merge-gate rig config (opt-in). The gate integration
        # test (iis/test_iis_zerocopy_gate.py) needs the aliased serve on and a
        # Cyclone volume small enough that flood writes wrap it mid-serve, so
        # the region-rewrite canary actually exercises the strict-renew /
        # copy-then-verify / fail-closed machinery. Off by default: leaves
        # normal IIS runs on the shipped experimental-off defaults.
        if ($env:PAGESPEED_ZEROCOPY_GATE -eq '1') {
            $pagespeedConfig += @"

pagespeed CycloneZeroCopy on
pagespeed CycloneZeroCopyServe on
pagespeed FileCacheSizeKb 65536
"@
            # canary.js: a large, unique-token-bearing resource the gate test
            # floods (distinct ?v= inputs) to churn the small Cyclone volume.
            $canaryToken = "ZZQX_CYCLONE_ZEROCOPY_CANARY_MARKER_ZZQX"  # hygiene-allow-credential: test marker, not a secret
            $sb = New-Object System.Text.StringBuilder
            [void]$sb.Append("/* zero-copy M1 gate canary flood resource */`n")
            [void]$sb.Append("var _canary_marker = `"$canaryToken`";`n")
            while ($sb.Length -lt 131072) { [void]$sb.Append("/* $canaryToken */`n") }
            foreach ($cd in @("$WebRoot\mod_pagespeed_test", "$WebRoot\mod_pagespeed_example")) {
                if (Test-Path $cd) { Set-Content -Path (Join-Path $cd "canary.js") -Value $sb.ToString() -Encoding ASCII }
            }
            # zc_noise_src.jpg: a large, high-entropy source the gate
            # fixture (zerocopy_multichunk.html) resizes down to a ~0.5 MB
            # rewritten .ic -- several 128 KB aliased chunks, so the aliased
            # serve runs its full multi-completion loop. High entropy (random
            # bytes) keeps the resized JPEG from compressing away.
            try {
                Add-Type -AssemblyName System.Drawing
                $imgDir = "$WebRoot\mod_pagespeed_example\images"
                if (Test-Path $imgDir) {
                    $iw = 2400; $ih = 1800
                    $bmp = New-Object System.Drawing.Bitmap $iw, $ih, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
                    $rect = New-Object System.Drawing.Rectangle 0, 0, $iw, $ih
                    $bits = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::WriteOnly, $bmp.PixelFormat)
                    $nbytes = $bits.Stride * $ih
                    $rnd = New-Object byte[] $nbytes
                    (New-Object Random 20260714).NextBytes($rnd)
                    [System.Runtime.InteropServices.Marshal]::Copy($rnd, 0, $bits.Scan0, $nbytes)
                    $bmp.UnlockBits($bits)
                    $jpegEnc = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object { $_.MimeType -eq 'image/jpeg' }
                    $encParams = New-Object System.Drawing.Imaging.EncoderParameters 1
                    $encParams.Param[0] = New-Object System.Drawing.Imaging.EncoderParameter ([System.Drawing.Imaging.Encoder]::Quality, [long]92)
                    $bmp.Save((Join-Path $imgDir 'zc_noise_src.jpg'), $jpegEnc, $encParams)
                    $bmp.Dispose()
                }
            } catch {
                Write-Status "ZeroCopy M1 gate: could not generate zc_noise_src.jpg ($($_.Exception.Message)); the gate test falls back to the small single-chunk image" "Yellow"
            }
            Write-Status "ZeroCopy M1 gate: CycloneZeroCopy on, 64 MB Cyclone volume, canary.js + zc_noise_src.jpg written" "Cyan"
        }

        # Lane fixture "rule_packs" (system/test_rule_packs.py): the rule_packs
        # filter on by name, with its pack and mode set at the file's top
        # level (site scope; the options are server scoped, so a match block
        # cannot set them). The pack lists rulepacks.example.com (enforce) and
        # rulepacks-report.example.com (report); every other host, localhost
        # included, is passed through. The match block sets a second pack for
        # one more host: IIS refuses it, so that host is not rewritten
        # (iis/test_iis_rule_packs.py). A second block lists two files for
        # rulepacks-multi.example.com; both are refused the same way. The
        # product accepts several RulePackFile lines at site scope; what stops
        # a several-packs host here is this rig's single site with a wildcard
        # binding, where per-host settings can only be match blocks. A second
        # IIS site with its own root would host it (follow-up).
        $rulePackDir = "$WebRoot\mod_pagespeed_test\rule_packs"
        $pagespeedConfig += @"

pagespeed EnableFilters rule_packs
pagespeed RulePackFile "$rulePackDir\pack.json"
pagespeed RulePackMode enforce
hostname:rulepacks-refused\.example\.com
pagespeed XHeaderValue refused-block
pagespeed RulePackFile "$rulePackDir\refused-pack.json"
hostname:rulepacks-multi\.example\.com
pagespeed XHeaderValue multi-block
pagespeed RulePackFile "$rulePackDir\multi\a.json"
pagespeed RulePackFile "$rulePackDir\multi\b.json"
"@

        # automatic/test_rewrite_css.py::test_rewrite_css_images inlines a
        # small image into CSS; a request can only lower the threshold, so the
        # page gets it from a path match block (after every site-scope line:
        # the lines below a match line belong to it).
        $pagespeedConfig += @"

path:/mod_pagespeed_example/rewrite_css_images\.html
pagespeed CssImageInlineMaxBytes 2048
"@

        # system/test_request_options_default.py: the shipped default, where
        # a request may enable core filters only.
        $pagespeedConfig += @"

path:/mod_pagespeed_test/request_options_default/.*
pagespeed AllowAllRequestOptions off
"@

        # system/test_option_header_names.py
        $pagespeedConfig += @"

hostname:request-option-override\.example\.com
pagespeed RequestOptionOverride abc
"@

        # system/test_csp_nonce.py loads this page with the images beacon,
        # which the site leaves off.
        $pagespeedConfig += @"

path:/aspnet/csp_nonce\.aspx
pagespeed CriticalImagesBeaconEnabled true
"@

        # Kept for New-DaemonSite, which derives the dedicated daemon site's
        # configuration from it. The main site and the server-level config
        # never carry the daemon directives: they keep classic in-place
        # optimization covered.
        $script:BasePagespeedConfig = $pagespeedConfig

        # Site-level config
        $pagespeedConfig | Set-Content "$WebRoot\pagespeed.config" -Encoding UTF8
        Write-Status "pagespeed.config written to $WebRoot\pagespeed.config" "Gray"

        # Server-level config at %ProgramData%\We-Amp\IISWebSpeed\
        $serverConfigDir = "$env:ProgramData\We-Amp\IISWebSpeed"
        if (-not (Test-Path $serverConfigDir)) {
            New-Item -ItemType Directory -Path $serverConfigDir -Force | Out-Null
            Write-Status "Created server config directory: $serverConfigDir" "Gray"
        }
        $pagespeedConfig | Set-Content "$serverConfigDir\pagespeed.config" -Encoding UTF8
        Write-Status "pagespeed.config written to $serverConfigDir\pagespeed.config" "Gray"

        # Copy pagespeed.config to the no_cache test directory so the module
        # recognises it even when IIS treats it as a separate application
        # context due to its local web.config (observed on Windows 10).
        $noCacheDir = "$WebRoot\mod_pagespeed_test\no_cache"
        if (Test-Path $noCacheDir) {
            Copy-Item "$WebRoot\pagespeed.config" "$noCacheDir\pagespeed.config" -Force
            Write-Status "Copied pagespeed.config to $noCacheDir" "Gray"
        }

        # The restrictive-input directories carry their own web.config too.
        foreach ($ccName in @("cc200p", "cc200ns")) {
            $ccDir = "$WebRoot\mod_pagespeed_test\ipro\$ccName"
            if (Test-Path $ccDir) {
                Copy-Item "$WebRoot\pagespeed.config" "$ccDir\pagespeed.config" -Force
                Write-Status "Copied pagespeed.config to $ccDir" "Gray"
            }
        }

        # Same for the /aspnet application: the module engages only when
        # pagespeed.config sits in the application's own folder.
        $aspNetDir = "$WebRoot\aspnet"
        if (Test-Path $aspNetDir) {
            Copy-Item "$WebRoot\pagespeed.config" "$aspNetDir\pagespeed.config" -Force
            Write-Status "Copied pagespeed.config to $aspNetDir" "Gray"
        }

        Write-Status "PageSpeed module will be enabled (flat-file config)" "Cyan"
    } else {
        if ($NoModule) {
            Write-Status "PageSpeed module disabled by -NoModule flag" "Yellow"
        } else {
            Write-Status "PageSpeed module not found at $ModulePath" "Yellow"
            Write-Status "Tests will run without PageSpeed optimizations" "Yellow"
        }
    }
}
function New-DaemonSite {
    # A second site, on its own port, for the daemon path. Only this site's
    # pagespeed.config carries DaemonSocketPath and DaemonVolumePath (set both
    # or neither, https://modpagespeed.com/docs/install-iis/); with them the module leaves the
    # classic in-place path for the site. The main site keeps classic
    # in-place optimization, so both are covered. Runs only when the lane
    # started an optimizer worker (tools\ci\Start-OptimizerWorker.ps1), and
    # exports the site's base URL as PAGESPEED_IIS_DAEMON_SITE_URL.
    if (-not $env:PAGESPEED_OPTIMIZER_VOLUME -or -not $env:PAGESPEED_OPTIMIZER_DIR) {
        if ($env:PAGESPEED_OPTIMIZER_VOLUME -or $env:PAGESPEED_OPTIMIZER_DIR) {
            throw "PAGESPEED_OPTIMIZER_VOLUME and PAGESPEED_OPTIMIZER_DIR must be set together"
        }
        return
    }
    if (-not $script:BasePagespeedConfig) {
        throw "the daemon site needs the PageSpeed module and its configuration"
    }
    Write-Status "Creating the daemon site: $DaemonSiteName on port $DaemonPort" "Gray"
    Invoke-AppCmd delete site $DaemonSiteName | Out-Null
    if (Test-Path $DaemonRoot) { Remove-Item $DaemonRoot -Recurse -Force }
    New-Item -ItemType Directory -Path $DaemonRoot -Force | Out-Null
    if (Test-Path "$WebRoot\mod_pagespeed_example") {
        Copy-Item "$WebRoot\mod_pagespeed_example" "$DaemonRoot\mod_pagespeed_example" -Recurse
    }
    # The same web.config plus a one-hour client cache lifetime: the
    # optimizer records a resource's lifetime from its Cache-Control header,
    # and a resource with none is never served as a variant (the Apache arm
    # sets max-age=3600 for the same reason). The main site is not changed.
    $daemonWebConfig = Get-Content -LiteralPath "$WebRoot\web.config" -Raw
    if (-not $daemonWebConfig.Contains("<staticContent>")) {
        throw "the site web.config has no staticContent element to extend"
    }
    $daemonWebConfig = $daemonWebConfig.Replace("<staticContent>", "<staticContent>`r`n      <clientCache cacheControlMode=`"UseMaxAge`" cacheControlMaxAge=`"01:00:00`" />")
    $daemonWebConfig | Set-Content "$DaemonRoot\web.config" -Encoding UTF8
    Invoke-AppCmd add site /name:$DaemonSiteName /physicalPath:$DaemonRoot /bindings:"http/*:${DaemonPort}:" | Out-Null
    Invoke-AppCmd set site $DaemonSiteName /applicationDefaults.applicationPool:$AppPoolName | Out-Null

    $daemonSocket = if ($env:PAGESPEED_OPTIMIZER_SOCKET) { $env:PAGESPEED_OPTIMIZER_SOCKET } else { "pagespeed-optimizer" }
    # The directives go first: the base configuration ends in host: sections,
    # and a line after them would belong to the last one.
    # Not an HTML cache test: the HTML cache is off (also its default).
    $daemonConfig = @"
pagespeed DaemonSocketPath $daemonSocket
pagespeed DaemonVolumePath "$($env:PAGESPEED_OPTIMIZER_VOLUME)"
pagespeed DaemonHtmlCache off

"@
    # Its own file cache directory, not the main site's: both sites live in
    # the same worker process.
    $daemonBase = $script:BasePagespeedConfig -replace '(?m)^pagespeed FileCachePath .*$', "pagespeed FileCachePath $DaemonCacheDir"
    if ($daemonBase -eq $script:BasePagespeedConfig) {
        throw "the base pagespeed.config has no FileCachePath line to redirect"
    }
    # ASCII, not UTF8: Windows PowerShell writes a byte order mark with UTF8,
    # the module's configuration reader has no BOM handling, and the mark
    # glues itself to the first word of the first line. That line is then not
    # the directive it looks like and is dropped, which here is
    # DaemonSocketPath: with only DaemonVolumePath set the module leaves the
    # daemon path off and answers X-Pagespeed-Init-Status=daemon-unavailable.
    ($daemonConfig + $daemonBase) | Set-Content "$DaemonRoot\pagespeed.config" -Encoding ASCII

    # The optimizer's client library goes beside the module, where the module
    # resolves it.
    $clientDll = Join-Path $env:PAGESPEED_OPTIMIZER_DIR "pagespeed.dll"
    if (-not (Test-Path -LiteralPath $clientDll)) {
        throw "PAGESPEED_OPTIMIZER_DIR is set but $clientDll does not exist"
    }
    Copy-Item -LiteralPath $clientDll -Destination "C:\Windows\System32\inetsrv\pagespeed.dll" -Force
    Write-Status "Copied the optimizer client library beside the module" "Gray"

    Invoke-AppCmd start site $DaemonSiteName | Out-Null
    $env:PAGESPEED_IIS_DAEMON_SITE_URL = "http://localhost:$DaemonPort"
    Write-Status "Daemon site created: $env:PAGESPEED_IIS_DAEMON_SITE_URL (pipe $daemonSocket, volume $($env:PAGESPEED_OPTIMIZER_VOLUME), cache $DaemonCacheDir)" "Cyan"
}

function New-DaemonHostSites {
    # Lane fixture daemon_arm (system/test_rule_packs.py,
    # iis/test_iis_daemon_image_vary.py): daemon.example.com, a plain site
    # with in-place optimization handed to the optimizer, and
    # rulepacks.example.com, the main site's configuration with the same
    # hand-over. Both are bound by host name on the main site's port. Without
    # an optimizer worker neither exists and rulepacks.example.com is answered
    # by the main site. Exports PAGESPEED_DAEMON_SOCKET.
    foreach ($site in $DaemonHostSites) {
        Invoke-AppCmd delete site $site.Name | Out-Null
        if (Test-Path $site.Root) { Remove-Item $site.Root -Recurse -Force }
    }
    if (-not $env:PAGESPEED_IIS_DAEMON_SITE_URL) { return }
    $noBrowse = '<directoryBrowse enabled="false" />'
    $siteWebConfig = Get-Content -LiteralPath "$WebRoot\web.config" -Raw
    foreach ($needed in @($noBrowse, "</configuration>")) {
        if (-not $siteWebConfig.Contains($needed)) { throw "the site web.config has no $needed to extend" }
    }
    # Output caching is off, as for the mode sites. The lane's files state a
    # lifetime (see New-DaemonSite). precompressed.css.gz is a stylesheet the
    # origin itself sends with Content-Encoding: gzip.
    $siteWebConfig = $siteWebConfig.Replace($noBrowse, "$noBrowse`r`n`r`n    <caching enabled=`"false`" enableKernelCache=`"false`" />")
    $siteWebConfig = $siteWebConfig.Replace("</configuration>", @"
  <location path="daemon_lane">
    <system.webServer>
      <staticContent>
        <clientCache cacheControlMode="UseMaxAge" cacheControlMaxAge="01:00:00" />
      </staticContent>
    </system.webServer>
  </location>
  <location path="daemon_lane/precompressed.css.gz">
    <system.webServer>
      <staticContent>
        <remove fileExtension=".gz" />
        <mimeMap fileExtension=".gz" mimeType="text/css" />
      </staticContent>
      <urlCompression doStaticCompression="false" doDynamicCompression="false" />
      <httpProtocol>
        <customHeaders>
          <add name="Content-Encoding" value="gzip" />
        </customHeaders>
      </httpProtocol>
    </system.webServer>
  </location>
</configuration>
"@)
    $daemonSocket = if ($env:PAGESPEED_OPTIMIZER_SOCKET) { $env:PAGESPEED_OPTIMIZER_SOCKET } else { "pagespeed-optimizer" }
    # First in the file, as in New-DaemonSite.
    $daemonLines = @(
        "pagespeed DaemonSocketPath $daemonSocket",
        "pagespeed DaemonVolumePath `"$($env:PAGESPEED_OPTIMIZER_VOLUME)`"",
        "pagespeed DaemonHtmlCache off"
    )
    foreach ($site in $DaemonHostSites) {
        Write-Status "Creating the daemon host site: $($site.Name) for $($site.HostName) on port $Port" "Gray"
        $lane = "$($site.Root)\daemon_lane"
        New-Item -ItemType Directory -Path $lane -Force | Out-Null
        [IO.File]::WriteAllText("$lane\lane.css", "body {`n  background: lightblue;`n}`n`n.lane { color: red; }`n")
        [IO.File]::WriteAllText("$lane\query-record.css", ".query-record-lane { color: #0a0b0c; }`n")
        # Over 2700 bytes: IIS compresses no smaller static file.
        [IO.File]::WriteAllText("$lane\deflate.css", ".deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }`n" * 80)
        [IO.File]::WriteAllText("$lane\lane.html", "<!doctype html>`n<html><head><title>lane</title></head>`n<body>`n<!-- lane-comment -->`n<p>daemon lane page</p>`n</body></html>`n")
        $css = [Text.Encoding]::ASCII.GetBytes(".precompressed { color: #24680a; }`n" * 20)
        $file = [IO.File]::Create("$lane\precompressed.css.gz")
        $gzip = New-Object IO.Compression.GZipStream $file, ([IO.Compression.CompressionMode]::Compress)
        $gzip.Write($css, 0, $css.Length)
        $gzip.Dispose()
        $file.Dispose()
        Copy-Item "$ExampleSource\images\Puzzle.jpg" "$lane\lane.jpg"
        $siteWebConfig | Set-Content "$($site.Root)\web.config" -Encoding UTF8
        if ($site.Packs) {
            Copy-Item "$WebRoot\mod_pagespeed_test" "$($site.Root)\mod_pagespeed_test" -Recurse
            $lines = $daemonLines + ($script:BasePagespeedConfig -replace '(?m)^pagespeed FileCachePath .*$', "pagespeed FileCachePath $($site.Cache)")
        } else {
            $lines = $daemonLines + @(
                "pagespeed on",
                "pagespeed FileCachePath $($site.Cache)",
                "pagespeed RewriteLevel PassThrough",
                "pagespeed InPlaceResourceOptimization on",
                "pagespeed AllowAllRequestOptions on",
                "pagespeed Statistics on",
                "pagespeed StatisticsPath /pagespeed_statistics"
            )
        }
        # ASCII: the module's configuration reader has no byte order mark
        # handling (see New-DaemonSite).
        $lines -join "`r`n" | Set-Content "$($site.Root)\pagespeed.config" -Encoding ASCII
        Invoke-AppCmd add site /name:$($site.Name) /physicalPath:$($site.Root) /bindings:"http/*:${Port}:$($site.HostName)" | Out-Null
        Invoke-AppCmd set site $site.Name /applicationDefaults.applicationPool:$AppPoolName | Out-Null
        Invoke-AppCmd start site $site.Name | Out-Null
    }
    $env:PAGESPEED_DAEMON_SOCKET = $daemonSocket
    Write-Status "Daemon host sites created on port $Port" "Cyan"
}

function New-ModeSites {
    # Lane fixture mode_vhosts (system/test_pagespeed_modes.py): a site with
    # the module off and a site on standby, each bound by host name on the
    # main site's port, so a request for pagespeed-off.example.com or
    # pagespeed-standby.example.com reaches its own site and every other
    # host still reaches the main site. A site's pagespeed.config holds its
    # state line, PassThrough, collapse_whitespace and AllowAllRequestOptions
    # on (the mode tests send non-core request options); its own file cache
    # keeps it apart from the other sites in the same worker process. Output
    # caching is off, so a request that differs from an earlier one only in
    # its PageSpeed request headers is not answered from the cache. Exports
    # PAGESPEED_MODE_VHOSTS_PORT.
    if (-not $script:BasePagespeedConfig) {
        Write-Status "Mode sites skipped: they need the PageSpeed module" "Yellow"
        return
    }
    $siteWebConfig = Get-Content -LiteralPath "$WebRoot\web.config" -Raw
    $noBrowse = '<directoryBrowse enabled="false" />'
    if (-not $siteWebConfig.Contains($noBrowse)) {
        throw "the site web.config has no directoryBrowse element to extend"
    }
    $siteWebConfig = $siteWebConfig.Replace($noBrowse, "$noBrowse`r`n`r`n    <caching enabled=`"false`" enableKernelCache=`"false`" />")
    foreach ($site in $ModeSites) {
        Write-Status "Creating the mode site: $($site.Name) for $($site.HostName) on port $Port" "Gray"
        Invoke-AppCmd delete site $site.Name | Out-Null
        if (Test-Path $site.Root) { Remove-Item $site.Root -Recurse -Force }
        New-Item -ItemType Directory -Path $site.Root -Force | Out-Null
        Copy-Item "$WebRoot\mod_pagespeed_example" "$($site.Root)\mod_pagespeed_example" -Recurse
        New-Item -ItemType Directory -Path "$($site.Root)\mod_pagespeed_test" -Force | Out-Null
        Copy-Item "$WebRoot\mod_pagespeed_test\operator_controls" "$($site.Root)\mod_pagespeed_test\operator_controls" -Recurse
        $siteWebConfig | Set-Content "$($site.Root)\web.config" -Encoding UTF8
        # ASCII: the module's configuration reader has no byte order mark
        # handling (see New-DaemonSite).
        @(
            $site.StateLine,
            "pagespeed FileCachePath $($site.Cache)",
            "pagespeed RewriteLevel PassThrough",
            "pagespeed EnableFilters collapse_whitespace",
            "pagespeed AllowAllRequestOptions on"
            $site.Extra
        ) -join "`r`n" | Set-Content "$($site.Root)\pagespeed.config" -Encoding ASCII
        Invoke-AppCmd add site /name:$($site.Name) /physicalPath:$($site.Root) /bindings:"http/*:${Port}:$($site.HostName)" | Out-Null
        Invoke-AppCmd set site $site.Name /applicationDefaults.applicationPool:$AppPoolName | Out-Null
        Invoke-AppCmd start site $site.Name | Out-Null
    }
    $env:PAGESPEED_MODE_VHOSTS_PORT = "$Port"
    Write-Status "Mode sites created on port $Port" "Cyan"
}

function New-XfpSites {
    # Lane fixture xfp_vhosts (iis/test_iis_forwarded_proto_port.py): two
    # sites bound by host name on the main site's port, each serving
    # /xfp/page.html, which links /xfp/styles/a.css. Both have
    # RespectXForwardedProto on, rewrite_css enabled and PreserveUrlRelativity off
    # (so the rewritten stylesheet URL is written out in full, scheme, host
    # and port included), and BlockingRewriteKey psatest, so one request
    # gets the rewritten page. xfp-map.example.com also has the mapping
    # from the IIS upgrade note: MapRewriteDomain writes its public https
    # address in place of the back-end one, and MapOriginDomain sends the
    # module's own fetches for the back-end address to this server.
    # Output caching is off, as for the mode sites. Exports
    # PAGESPEED_XFP_VHOSTS_PORT.
    if (-not $script:BasePagespeedConfig) {
        Write-Status "Forwarded-proto sites skipped: they need the PageSpeed module" "Yellow"
        return
    }
    $siteWebConfig = Get-Content -LiteralPath "$WebRoot\web.config" -Raw
    $noBrowse = '<directoryBrowse enabled="false" />'
    if (-not $siteWebConfig.Contains($noBrowse)) {
        throw "the site web.config has no directoryBrowse element to extend"
    }
    $siteWebConfig = $siteWebConfig.Replace($noBrowse, "$noBrowse`r`n`r`n    <caching enabled=`"false`" enableKernelCache=`"false`" />")
    foreach ($site in $XfpSites) {
        Write-Status "Creating the forwarded-proto site: $($site.Name) for $($site.HostName) on port $Port" "Gray"
        Invoke-AppCmd delete site $site.Name | Out-Null
        if (Test-Path $site.Root) { Remove-Item $site.Root -Recurse -Force }
        New-Item -ItemType Directory -Path "$($site.Root)\xfp\styles" -Force | Out-Null
        [IO.File]::WriteAllText("$($site.Root)\xfp\page.html",
            "<html><head><link rel=`"stylesheet`" href=`"styles/a.css`"></head><body><p>xfp</p></body></html>`r`n")
        [IO.File]::WriteAllText("$($site.Root)\xfp\styles\a.css",
            ".xfp-marker   {   color :  #ff0000 ;   }`r`n")
        $siteWebConfig | Set-Content "$($site.Root)\web.config" -Encoding UTF8
        $lines = @(
            "pagespeed on",
            "pagespeed FileCachePath $($site.Cache)",
            "pagespeed RewriteLevel PassThrough",
            "pagespeed EnableFilters rewrite_css",
            "pagespeed PreserveUrlRelativity off",
            "pagespeed BlockingRewriteKey psatest",
            "pagespeed RespectXForwardedProto on"
        )
        if ($site.Map) {
            $lines += @(
                "pagespeed MapRewriteDomain https://$($site.HostName) https://$($site.HostName):$Port",
                "pagespeed MapOriginDomain http://localhost:$Port https://$($site.HostName):$Port"
            )
        }
        # ASCII: the module's configuration reader has no byte order mark
        # handling (see New-DaemonSite).
        $lines -join "`r`n" | Set-Content "$($site.Root)\pagespeed.config" -Encoding ASCII
        Invoke-AppCmd add site /name:$($site.Name) /physicalPath:$($site.Root) /bindings:"http/*:${Port}:$($site.HostName)" | Out-Null
        Invoke-AppCmd set site $site.Name /applicationDefaults.applicationPool:$AppPoolName | Out-Null
        Invoke-AppCmd start site $site.Name | Out-Null
    }
    $env:PAGESPEED_XFP_VHOSTS_PORT = "$Port"
    Write-Status "Forwarded-proto sites created on port $Port" "Cyan"
}

function Write-DaemonSiteDiagnostics {
    # What the module and the worker say about why the daemon site is not
    # usable. Everything is best effort; each part tolerates a missing source.
    param([string]$Url)
    Write-Host "---- daemon site diagnostics ----"
    try {
        $r = Invoke-WebRequest -Uri $Url -UseBasicParsing -TimeoutSec 5 -ErrorAction Stop
        Write-Host ("last probe: HTTP {0}, X-Pagespeed-Init-Status={1}" -f $r.StatusCode, $r.Headers["X-Pagespeed-Init-Status"])
        $body = [string]$r.Content
        if ($body.Length -gt 3000) { $body = $body.Substring(0, 3000) }
        Write-Host $body
    } catch { Write-Host "last probe failed: $($_.Exception.Message)" }

    # The module writes the reason the daemon path is off (the check's own
    # words) to the Application event log, source PageSpeed.
    Write-Host "-- Application event log, source PageSpeed, last 30 minutes"
    try {
        Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'PageSpeed'; StartTime = (Get-Date).AddMinutes(-30) } -MaxEvents 10 -ErrorAction Stop |
            ForEach-Object { Write-Host ("[{0}] {1}" -f $_.TimeCreated.ToString('o'), $_.Message) }
    } catch { Write-Host "no PageSpeed event log entries: $($_.Exception.Message)" }

    Write-Host "-- the module's message history (the check's own words)"
    try {
        $m = Invoke-WebRequest -Uri ($Url -replace '/pagespeed_admin/?$', '/pagespeed_message') -UseBasicParsing -TimeoutSec 5 -ErrorAction Stop
        $mt = [string]$m.Content
        if ($mt.Length -gt 6000) { $mt = $mt.Substring(0, 6000) }
        Write-Host $mt
    } catch { Write-Host "no message history: $($_.Exception.Message)" }

    Write-Host "-- first bytes of the daemon site configuration"
    try {
        $b = [System.IO.File]::ReadAllBytes("$DaemonRoot\pagespeed.config")
        Write-Host ("   " + (($b[0..15] | ForEach-Object { $_.ToString('x2') }) -join ' '))
    } catch { Write-Host "cannot read the configuration: $($_.Exception.Message)" }

    Write-Host "-- module log lines that mention the optimizer"
    try {
        Get-ChildItem -Path $LogDir -File -ErrorAction Stop | Sort-Object LastWriteTime -Descending | Select-Object -First 3 | ForEach-Object {
            Write-Host "   $($_.Name)"
            Select-String -Path $_.FullName -Pattern 'optimizer|daemon|pipe|volume' -ErrorAction SilentlyContinue |
                Select-Object -Last 15 | ForEach-Object { Write-Host ("   " + $_.Line) }
        }
    } catch { Write-Host "no module log: $($_.Exception.Message)" }

    Write-Host "-- worker liveness"
    $livePid = $null
    $pidFile = "C:\pagespeed_optimizer\worker.pid"
    try {
        if (Test-Path -LiteralPath $pidFile) { $livePid = [int](Get-Content -LiteralPath $pidFile -TotalCount 1) }
    } catch { }
    $liveProc = if ($livePid) { Get-Process -Id $livePid -ErrorAction SilentlyContinue } else { $null }
    $pipeUp = Test-Path -LiteralPath "\\.\pipe\pagespeed-optimizer"
    if ($liveProc) {
        Write-Host ("   pid {0} alive ({1}), started {2}" -f $livePid, $liveProc.ProcessName, $liveProc.StartTime)
    } else {
        Write-Host "   pid file: $pidFile, pid: $livePid, process not running"
    }
    Write-Host "   pipe \\.\pipe\pagespeed-optimizer exists: $pipeUp"
    if (-not $liveProc) {
        Write-Host "   WORKER IS DEAD: the optimizer worker process is no longer running"
    }

    Write-Host "-- named pipes of the worker"
    try {
        [System.IO.Directory]::GetFiles("\\.\pipe\") | Where-Object { $_ -match 'pagespeed' } | ForEach-Object { Write-Host "   $_" }
    } catch { Write-Host "cannot list pipes: $($_.Exception.Message)" }

    Write-Host "-- worker volume directory"
    $volDir = Split-Path -Parent $env:PAGESPEED_OPTIMIZER_VOLUME
    try {
        Get-ChildItem -LiteralPath $volDir -Force -ErrorAction Stop | ForEach-Object { Write-Host ("   {0} {1}" -f $_.Name, $_.Length) }
        & icacls.exe $volDir | ForEach-Object { Write-Host "   $_" }
    } catch { Write-Host "cannot read the volume directory: $($_.Exception.Message)" }

    Write-Host "-- worker output (last 40 lines)"
    $evidence = if ($env:PAGESPEED_EVIDENCE_DIR) { $env:PAGESPEED_EVIDENCE_DIR } else { Split-Path -Parent (Split-Path -Parent $env:PAGESPEED_OPTIMIZER_VOLUME) }
    foreach ($f in @("optimizer-worker.out.log", "optimizer-worker.err.log")) {
        $path = Join-Path $evidence $f
        if (Test-Path -LiteralPath $path) {
            Write-Host "   $f"
            Write-Host ("   last written {0} (now {1})" -f (Get-Item -LiteralPath $path).LastWriteTime, (Get-Date))
            Get-Content -LiteralPath $path -Tail 40 | ForEach-Object { Write-Host "   $_" }
        }
    }
    Write-Host "---- end of daemon site diagnostics ----"
}

function Wait-DaemonSiteReady {
    # Same readiness condition as the main site: the module's admin page
    # answers 200 without X-Pagespeed-Init-Status. Fails the setup on timeout.
    if (-not $env:PAGESPEED_IIS_DAEMON_SITE_URL) { return }
    Invoke-AppCmd start site $DaemonSiteName | Out-Null
    $url = "$($env:PAGESPEED_IIS_DAEMON_SITE_URL)/pagespeed_admin/"
    Write-Status "Waiting for the daemon site to be ready ($url)..."
    $maxWait = 120
    $ready = $false
    for ($waited = 1; $waited -le $maxWait; $waited++) {
        Start-Sleep -Seconds 1
        try {
            $response = Invoke-WebRequest -Uri $url -UseBasicParsing -TimeoutSec 2 -ErrorAction SilentlyContinue
            if ($response -and $response.StatusCode -eq 200) {
                $initStatus = $null
                if ($response.Headers -and $response.Headers.ContainsKey("X-Pagespeed-Init-Status")) {
                    $initStatus = $response.Headers["X-Pagespeed-Init-Status"]
                }
                if (-not $initStatus) { $ready = $true; break }
                if ($waited % 5 -eq 0) {
                    Write-Status "Daemon site: module init not done (X-Pagespeed-Init-Status=$initStatus, attempt $waited/$maxWait)..." "Yellow"
                }
            }
        } catch { }
    }
    if (-not $ready) {
        Write-Host "::error::the daemon site did not become ready at $url within $maxWait seconds"
        Write-DaemonSiteDiagnostics -Url $url
        Get-ServerStatus
        exit 1
    }
    Write-Status "Daemon site is ready on $url" "Green"
}

function Install-PageSpeedModule {
    if ($NoModule) {
        Write-Status "Skipping PageSpeed module installation (-NoModule)" "Yellow"
        return
    }

    if (-not (Test-Path $ModulePath)) {
        Write-Status "PageSpeed module not found at: $ModulePath" "Yellow"
        Write-Status "Build it with: bazel build --config=windows --config=clang-cl //pagespeed/iis:pagespeed_iis_dll" "Gray"
        return
    }

    Write-Status "Installing PageSpeed native module..."

    # Uninstall existing module first to release the DLL lock, then stop
    # IIS completely (WAS + W3SVC) and wait for w3wp to exit before overwrite.
    try { Invoke-AppCmd uninstall module PageSpeedFinalView 2>$null } catch { }
    try { Invoke-AppCmd uninstall module PageSpeedModule 2>$null } catch { }
    try { Invoke-AppCmd delete module PageSpeedModule 2>$null } catch { }
    Stop-Service W3SVC -Force -ErrorAction SilentlyContinue
    Stop-Service WAS -Force -ErrorAction SilentlyContinue
    # Wait for w3wp.exe to fully exit (it holds the DLL lock)
    Get-Process w3wp -ErrorAction SilentlyContinue | ForEach-Object {
        Write-Status "Waiting for w3wp (PID $($_.Id)) to exit..." "Gray"
        $_ | Wait-Process -Timeout 15 -ErrorAction SilentlyContinue
    }

    # Copy DLL to system location with retry (defender/prefetch can hold brief locks)
    $systemModulePath = "C:\Windows\System32\inetsrv\pagespeed_iis.dll"
    $copied = $false
    for ($attempt = 1; $attempt -le 5; $attempt++) {
        try {
            Copy-Item $ModulePath $systemModulePath -Force
            $copied = $true
            break
        } catch {
            Write-Status "Copy attempt $attempt failed: $_ -- retrying in 2s..." "Yellow"
            Start-Sleep -Seconds 2
        }
    }
    if (-not $copied) {
        throw "Failed to copy $ModulePath to $systemModulePath after 5 attempts"
    }
    Write-Status "Copied module to $systemModulePath" "Gray"

    # Restart IIS services
    Start-Service WAS -ErrorAction SilentlyContinue
    Start-Service W3SVC -ErrorAction SilentlyContinue

    try {
        # Install as global native module (/add:true enables it for all sites)
        Invoke-AppCmd install module /name:PageSpeedModule /image:$systemModulePath /add:true
        Write-Status "Registered PageSpeedModule as global module" "Green"
    } catch {
        # If install fails (e.g. already exists), try just adding it
        try {
            Invoke-AppCmd add module /name:PageSpeedModule /type: /preCondition:
            Write-Status "Added PageSpeedModule (was already installed)" "Yellow"
        } catch {
            Write-Status "Warning: Could not register module: $_" "Yellow"
        }
    }

    # The image's second registration, as the installer sets it up: a global
    # module whose <modules> entry is the FIRST one, so its send runs after
    # IIS's header stages and dynamic compression (the HTML cache's final
    # view).  "install module /add:true" would append it at the end.
    $out = Invoke-AppCmd install module /name:PageSpeedFinalView /image:$systemModulePath /add:false
    if ($LASTEXITCODE -ne 0) { throw "Could not register PageSpeedFinalView: $out" }
    # /section:, not -section: -- PowerShell splits a "-name:value" token
    # passed to a function, and appcmd then reads the section as a site.
    $out = Invoke-AppCmd set config /section:system.webServer/modules "/+[@start,name='PageSpeedFinalView']" /commit:apphost
    if ($LASTEXITCODE -ne 0) { throw "Could not add PageSpeedFinalView first in modules: $out" }
    [xml]$modulesXml = (Invoke-AppCmd list config /section:system.webServer/modules) -join "`n"
    $names = @($modulesXml.SelectNodes('/system.webServer/modules/add') | ForEach-Object { $_.GetAttribute('name') })
    Write-Status "modules order: $($names -join ', ')" "Gray"
    if ($names.Count -eq 0 -or $names[0] -ne 'PageSpeedFinalView') { throw "PageSpeedFinalView is not the first entry of system.webServer/modules" }
    Write-Status "Registered PageSpeedFinalView first in modules" "Green"
}

function Uninstall-PageSpeedModule {
    Write-Status "Uninstalling PageSpeed module..."

    try {
        Invoke-AppCmd uninstall module PageSpeedFinalView 2>$null
        Invoke-AppCmd uninstall module PageSpeedModule 2>$null
        Write-Status "Unregistered PageSpeedModule and PageSpeedFinalView" "Gray"
    } catch { }


    $systemModulePath = "C:\Windows\System32\inetsrv\pagespeed_iis.dll"
    if (Test-Path $systemModulePath) {
        Remove-Item $systemModulePath -Force -ErrorAction SilentlyContinue
        Write-Status "Removed $systemModulePath" "Gray"
    }
}

function Start-IISSite {
    Write-Status "Starting IIS..."

    # Ensure services are running
    Start-Service WAS -ErrorAction SilentlyContinue
    Start-Service W3SVC -ErrorAction SilentlyContinue

    # Start app pool. Capture the output (Invoke-AppCmd already merges appcmd's
    # stderr into its output) so we can surface it if the start fails.
    $poolStartOut = Invoke-AppCmd start apppool $AppPoolName

    # The /aspnet fixture pool serves stream.aspx; start it like the main one.
    Invoke-AppCmd start apppool $AspNetAppPoolName | Out-Null

    # Start the site, WITH RETRY. `appcmd start site` intermittently fails with
    # hresult 0x80070020 (ERROR_SHARING_VIOLATION -- "the process cannot access
    # the file because it is being used by another process") when a port in the
    # site bindings (http/*:$Port or https/*:$HttpsPort) is still held by a
    # draining w3wp / a not-yet-released HTTP.sys reservation from a prior run on
    # the same runner. That hold is TRANSIENT -- the port frees as the prior
    # worker exits -- so retry with backoff rather than failing on the first
    # attempt. Assert state:Started via `appcmd list site` (same idiom as
    # Get-ServerStatus -- no WebAdministration dependency) before the readiness
    # loop; otherwise a Stopped site sends us into the 180s readiness loop
    # polling a port that never binds, then reports a useless "Cannot connect".
    $maxStartAttempts = 6
    $siteState = $null
    $siteStartOut = ""
    for ($startAttempt = 1; $startAttempt -le $maxStartAttempts; $startAttempt++) {
        $siteStartOut = Invoke-AppCmd start site $SiteName
        $siteList = Invoke-AppCmd list site $SiteName
        $siteState = $null
        if ("$siteList" -match "state:(\w+)") { $siteState = $matches[1] }
        if ($siteState -eq "Started") { break }
        Write-Status ("start site attempt $startAttempt/${maxStartAttempts}: state=$siteState " +
                      "(appcmd: $siteStartOut) -- likely a transient port/resource conflict, retrying in 3s") "Yellow"
        Start-Sleep -Seconds 3
    }
    if ($siteState -ne "Started") {
        Write-Status "Site '$SiteName' failed to reach Started after $maxStartAttempts attempts (state: $siteState)" "Red"
        Write-Status "  appcmd start apppool output: $poolStartOut" "Red"
        Write-Status "  appcmd start site output: $siteStartOut" "Red"
        $siteBindings = (Invoke-AppCmd list site $SiteName /text:bindings) -join ' '
        Write-Status "  current bindings: $siteBindings" "Red"
        # Identify what holds the bound ports so a persistent (non-transient)
        # conflict is diagnosable from the CI log alone. ($pid is a PowerShell
        # automatic variable -- use $opid for the owning process id.)
        foreach ($p in @($Port, $HttpsPort)) {
            $holders = Get-NetTCPConnection -LocalPort $p -ErrorAction SilentlyContinue | ForEach-Object {
                $opid = $_.OwningProcess
                $pname = (Get-Process -Id $opid -ErrorAction SilentlyContinue).Name
                "PID $opid ($pname) state=$($_.State)"
            }
            if ($holders) { Write-Status ("  port ${p} held by: " + ($holders -join '; ')) "Red" }
            else { Write-Status "  port ${p}: no listener (binding/cert failure, not a port conflict)" "Red" }
        }
        # "port: no listener" above is necessary-but-not-sufficient. The dominant
        # flake on a long-uptime runner is HTTP.sys failing to bind the IPv6
        # wildcard transport [::]:$HttpsPort ("...the IP Listen-Only list may
        # contain a reference to an interface which may not exist..."), which
        # DISABLES the whole site (System-log Event 15005 + IIS-W3SVC 1004). It
        # survives `net stop/start http`, sslcert re-adds, and binding tweaks --
        # only an OS reboot re-initialises HTTP.sys's transport/interface state.
        # Detect and NAME it so this is not misdiagnosed as a transient conflict.
        $wedge = $false
        try {
            $evts = Get-WinEvent -FilterHashtable @{LogName='System'; StartTime=(Get-Date).AddMinutes(-5)} -MaxEvents 80 -ErrorAction Stop |
                Where-Object { $_.ProviderName -match 'HttpEvent|IIS-W3SVC' -and
                    ($_.Message -match "transport for \[::\]:$HttpsPort" -or
                     $_.Message -match "register the URL prefix https://\*:$HttpsPort") }
            foreach ($e in ($evts | Select-Object -First 4)) {
                Write-Status ("  http.sys/W3SVC event $($e.Id): " + (($e.Message -split "`r?`n")[0])) "Red"
            }
            $wedge = [bool]$evts
        } catch { }
        if ($wedge) {
            Write-Status "  ROOT CAUSE: HTTP.sys IPv6 transport wedge on [::]:$HttpsPort -- this runner needs a REBOOT (net stop/start http, sslcert re-add and binding tweaks do NOT clear it)." "Red"
            # Opt-in self-heal: reboot the runner so the NEXT run gets a healthy
            # HTTP.sys. Off by default -- rebooting a shared build box is the
            # operator's call (set PAGESPEED_IIS_REBOOT_ON_WEDGE=1 to enable, e.g.
            # a scheduled nightly reboot is the lower-blast-radius alternative).
            if ($env:PAGESPEED_IIS_REBOOT_ON_WEDGE -eq '1') {
                Write-Status "  PAGESPEED_IIS_REBOOT_ON_WEDGE=1 -- rebooting the runner to self-heal (this job fails; the next run gets a clean HTTP.sys)." "Yellow"
                Start-Process shutdown.exe -ArgumentList @('/r','/t','10','/c','PageSpeed IIS: HTTP.sys [::] transport wedge -- auto-reboot to self-heal') -NoNewWindow
            }
        }
        # Tell CI this was the host, not the module: a site that cannot bind
        # its ports fails before (or between) tests, whatever the change under
        # test. tools/ci/iis_failure_class.py reads this file from the
        # evidence directory and the IIS job retries once on another runner.
        if ($env:PAGESPEED_EVIDENCE_DIR) {
            try {
                New-Item -ItemType Directory -Force -Path $env:PAGESPEED_EVIDENCE_DIR | Out-Null
                $reason = if ($wedge) { 'httpsys-ipv6-wedge' } else { 'iis-site-start' }
                Set-Content -LiteralPath (Join-Path $env:PAGESPEED_EVIDENCE_DIR 'infra-class.txt') -Encoding ascii -Value @(
                    $reason,
                    "site $SiteName did not reach Started after $maxStartAttempts attempts (state: $siteState)")
            } catch { }
        }
        throw ("IIS site '$SiteName' did not reach Started after $maxStartAttempts attempts (state: $siteState). " +
               "Last appcmd start output: $siteStartOut. " +
               $(if ($wedge) { "ROOT CAUSE: HTTP.sys cannot bind the IPv6 transport [::]:$HttpsPort -- the runner needs a REBOOT (reboot-class flake; not a transient conflict). " }
                 else { "A binding could not bind -- a port in use (see holder diagnostics above) or a certless https/*:$HttpsPort binding. " }) +
               "Aborting fast.")
    }
    Write-Status "Site '$SiteName' is Started; proceeding to readiness check" "Green"

    # Wait for server to be ready.
    # When the PageSpeed module is installed, use /pagespeed_admin/ as the
    # readiness endpoint -- it is handled exclusively by the module, so:
    #   404 -> module DLL not yet loaded by IIS
    #   200 + X-Pagespeed-Init-Status header -> module loaded but its
    #     ProcessContext init failed (cache-path, post-config, etc.) and it
    #     is serving the local-only diagnostic page. Either still warming
    #     up, or we hit a real failure that needs operator attention; treat
    #     as not-ready and keep polling until either the header disappears
    #     (success path) or the budget expires.
    #   200 + admin HTML (no X-Pagespeed-Init-Status) -> module fully
    #     initialized, ready for tests.
    # This avoids a race under Application Verifier + Page Heap where IIS
    # serves static files on "/" before the module is active, making the
    # readiness check pass while the module is still initializing.
    $hasModule = (Test-Path $ModulePath) -and (-not $NoModule)
    $readinessUrl = if ($hasModule) {
        "http://localhost:$Port/pagespeed_admin/"
    } else {
        "http://localhost:$Port/"
    }
    Write-Status "Waiting for server to be ready ($readinessUrl)..."
    # Budget raised from 60 to 180 attempts. The readiness CONDITION is
    # unchanged -- we still only declare ready when /pagespeed_admin/ returns
    # 200 WITHOUT an X-Pagespeed-Init-Status header (i.e. ProcessContext init
    # actually succeeded). The larger budget only gives a heavily-loaded
    # shared Windows runner (several runners share one box) more wall-clock
    # for a slow-but-eventually-successful init,
    # instead of `exit 1`-ing the whole job at 60s. A genuinely broken init
    # (header never clears, or DLL never loads) still fails -- just later --
    # so this does not mask a real init regression. (IIS init-load flake.)
    $maxWait = 180
    $waited = 0
    # Track readiness with an explicit flag rather than inferring it from
    # `$waited -ge $maxWait` -- otherwise a success on the very last attempt
    # (where $waited == $maxWait at break) would be misread as a timeout.
    $ready = $false
    while ($waited -lt $maxWait) {
        Start-Sleep -Seconds 1
        $waited++

        try {
            $response = Invoke-WebRequest -Uri $readinessUrl -UseBasicParsing -TimeoutSec 2 -ErrorAction SilentlyContinue
            if ($response.StatusCode -eq 200) {
                # The init-status header is only present on the local-only
                # diagnostic page (X-Pagespeed-Init-Status: cache-path-empty
                # | cache-path-missing | cache-path-not-writable |
                # post-config-failed | startup-failed). If the header is
                # set, the module is up but init has not (yet) succeeded.
                $initStatus = $null
                if ($response.Headers -and $response.Headers.ContainsKey("X-Pagespeed-Init-Status")) {
                    $initStatus = $response.Headers["X-Pagespeed-Init-Status"]
                }
                if ($initStatus) {
                    if ($waited % 5 -eq 0) {
                        Write-Status "Module still initializing or init failed (X-Pagespeed-Init-Status=$initStatus, attempt $waited/$maxWait)..." "Yellow"
                    }
                    continue
                }
                Write-Status "Server is ready on port $Port (after $waited attempts)!" "Green"
                $ready = $true
                break
            }
        } catch {
            # Server not ready yet (404 = module not loaded, connection refused = IIS starting)
            if ($waited % 5 -eq 0) {
                Write-Status "Still waiting for module to load (attempt $waited/$maxWait)..." "Yellow"
            }
        }
    }

    if (-not $ready) {
        Write-Status "Timeout waiting for server to start" "Red"
        Get-ServerStatus
        exit 1
    }

    # Warm up the rewrite pipeline before the test suite starts.
    #
    # The readiness gate above only confirms ProcessContext init succeeded
    # (the admin diagnostic page no longer carries X-Pagespeed-Init-Status).
    # It does NOT confirm the *rewrite* path is warm: the first request that
    # actually exercises a filter pays a one-time cost (rewrite-driver setup,
    # first file-cache writes, PSOL worker spin-up). On a loaded runner that
    # cold cost has been observed to push the CSS-combiner / flatten cluster
    # of tests past their 30s (x multiplier) fetch_until budgets -- the named
    # "init slow under load" flake (7-12 of 326 tests TimeoutError at 60s
    # while the server still returns 200).
    #
    # We prime that path ONCE here, outside any per-test budget, by polling
    # the canonical combine_css example until it actually rewrites. This is
    # best-effort: it asserts NOTHING and never fails setup. If the module
    # is genuinely broken, the readiness gate above and the tests themselves
    # still fail exactly as before -- so this cannot hide a real regression;
    # it only removes the cold-start tax from the first few real tests.
    if ($hasModule) {
        $warmUrl = "http://localhost:$Port/mod_pagespeed_example/combine_css.html?PageSpeedFilters=combine_css"
        Write-Status "Warming up rewrite pipeline ($warmUrl)..."
        $warmAttempts = 30
        $warmed = $false
        for ($w = 1; $w -le $warmAttempts; $w++) {
            try {
                $wr = Invoke-WebRequest -Uri $warmUrl -UseBasicParsing -TimeoutSec 5 -ErrorAction SilentlyContinue
                # `.pagespeed.cc.` / `.pagespeed.cf.` in the body means the
                # combiner has produced a rewritten resource -- the pipeline
                # is hot. Match the same evidence the test asserts on.
                if ($wr -and $wr.StatusCode -eq 200 -and ($wr.Content -match '\.pagespeed\.(cc|cf)\.')) {
                    $warmed = $true
                    Write-Status "Rewrite pipeline warm (after $w probe(s))." "Green"
                    break
                }
            } catch { }
            Start-Sleep -Seconds 1
        }
        if (-not $warmed) {
            # Non-fatal: the suite still runs (each test has its own
            # multiplier-scaled fetch_until budget). We only log so a slow
            # warm-up is visible in the setup log when triaging.
            Write-Status "Warm-up did not observe a rewritten resource within $warmAttempts probe(s); continuing (tests have their own budgets)." "Yellow"
        }
    }

    # Display environment variables for tests
    Write-Status ""
    Write-Status "Test environment ready. Set these environment variables:" "Cyan"
    Write-Status '  $env:PAGESPEED_HOST = "localhost"' "White"
    Write-Status "  `$env:PAGESPEED_PORT = '$Port'" "White"
    Write-Status '  $env:PAGESPEED_TEST_ROOT = "/mod_pagespeed_test"' "White"
    Write-Status '  $env:PAGESPEED_EXAMPLE_ROOT = "/mod_pagespeed_example"' "White"
    Write-Status "  `$env:PAGESPEED_CACHE_DIR = '$CacheDir'" "White"
    Write-Status '  $env:PAGESPEED_SERVER_TYPE = "iis"' "White"

    $hasModule = (Test-Path $ModulePath) -and (-not $NoModule)
    if ($hasModule) {
        Write-Status '  $env:PAGESPEED_STATS_ENABLED = "1"' "White"
    } else {
        Write-Status '  $env:PAGESPEED_STATS_ENABLED = "0"' "White"
    }
}

function Stop-IISSite {
    Write-Status "Stopping IIS site..."

    try {
        Invoke-AppCmd stop site $SiteName 2>$null | Out-Null
        Write-Status "Stopped site: $SiteName" "Gray"
    } catch { }

    try {
        Invoke-AppCmd stop site $DaemonSiteName 2>$null | Out-Null
    } catch { }

    foreach ($site in ($ModeSites + $XfpSites + $DaemonHostSites)) {
        try {
            Invoke-AppCmd stop site $site.Name 2>$null | Out-Null
        } catch { }
    }

    try {
        Invoke-AppCmd stop apppool $AppPoolName 2>$null | Out-Null
        Write-Status "Stopped app pool: $AppPoolName" "Gray"
    } catch { }

    try {
        Invoke-AppCmd stop apppool $AspNetAppPoolName 2>$null | Out-Null
        Write-Status "Stopped app pool: $AspNetAppPoolName" "Gray"
    } catch { }

    Write-Status "IIS site stopped" "Green"
}

function Get-ServerStatus {
    Write-Status "IIS Status:"

    # Check services
    $w3svc = Get-Service -Name W3SVC -ErrorAction SilentlyContinue
    if ($w3svc) {
        $color = if ($w3svc.Status -eq 'Running') { "Green" } else { "Yellow" }
        Write-Status "  W3SVC service: $($w3svc.Status)" $color
    } else {
        Write-Status "  W3SVC service: Not installed" "Red"
        return
    }

    # Check app pool
    try {
        $poolStatus = Invoke-AppCmd list apppool $AppPoolName
        if ($poolStatus) {
            $state = if ($poolStatus -match "state:(\w+)") { $matches[1] } else { "Unknown" }
            $color = if ($state -eq "Started") { "Green" } else { "Yellow" }
            Write-Status "  App pool '$AppPoolName': $state" $color
        } else {
            Write-Status "  App pool '$AppPoolName': Not found" "Yellow"
        }
    } catch {
        Write-Status "  App pool '$AppPoolName': Error checking status" "Yellow"
    }

    # The /aspnet fixture application's pool (streamed-HTML fixture)
    try {
        $aspNetPoolStatus = Invoke-AppCmd list apppool $AspNetAppPoolName
        if ($aspNetPoolStatus) {
            $state = if ($aspNetPoolStatus -match "state:(\w+)") { $matches[1] } else { "Unknown" }
            $color = if ($state -eq "Started") { "Green" } else { "Yellow" }
            Write-Status "  App pool '$AspNetAppPoolName': $state" $color
        } else {
            Write-Status "  App pool '$AspNetAppPoolName': Not found" "Gray"
        }
    } catch {
        Write-Status "  App pool '$AspNetAppPoolName': Error checking status" "Yellow"
    }

    # Check site
    try {
        $siteStatus = Invoke-AppCmd list site $SiteName
        if ($siteStatus) {
            $state = if ($siteStatus -match "state:(\w+)") { $matches[1] } else { "Unknown" }
            $color = if ($state -eq "Started") { "Green" } else { "Yellow" }
            Write-Status "  Site '$SiteName': $state" $color
        } else {
            Write-Status "  Site '$SiteName': Not found" "Yellow"
        }
    } catch {
        Write-Status "  Site '$SiteName': Error checking status" "Yellow"
    }

    # Try to connect
    try {
        $response = Invoke-WebRequest -Uri "http://localhost:$Port/" -UseBasicParsing -TimeoutSec 5 -ErrorAction SilentlyContinue
        Write-Status "  HTTP response: $($response.StatusCode)" "Green"

        # Check for PageSpeed headers
        $psHeader = $response.Headers["X-Mod-Pagespeed"]
        if ($psHeader) {
            Write-Status "  PageSpeed version: $psHeader" "Cyan"
        } else {
            Write-Status "  PageSpeed module: Not active (no X-Mod-Pagespeed header)" "Yellow"
        }

        $testHeader = $response.Headers["X-PageSpeed-Test"]
        if ($testHeader) {
            Write-Status "  Test header: $testHeader" "Gray"
        }
    } catch {
        Write-Status "  HTTP response: Cannot connect to port $Port" "Red"
    }

    # Check module registration
    Write-Status ""
    Write-Status "Module status:"
    try {
        $modules = Invoke-AppCmd list module 2>$null
        $hasPageSpeed = $modules | Where-Object { $_ -match "PageSpeedModule" }
        if ($hasPageSpeed) {
            Write-Status "  PageSpeedModule: Registered" "Green"
        } else {
            Write-Status "  PageSpeedModule: Not registered" "Yellow"
        }
    } catch {
        Write-Status "  Could not check module status" "Yellow"
    }

    # Check DLL
    $systemModulePath = "C:\Windows\System32\inetsrv\pagespeed_iis.dll"
    if (Test-Path $systemModulePath) {
        Write-Status "  Module DLL: $systemModulePath exists" "Green"
    } elseif (Test-Path $ModulePath) {
        Write-Status "  Module DLL: Built at $ModulePath (not installed)" "Yellow"
    } else {
        Write-Status "  Module DLL: Not found" "Yellow"
    }
}

function Uninstall-IISSite {
    Write-Status "Uninstalling test site..."

    Stop-IISSite

    # Remove the HTTPS test artifacts so a shared runner is not left
    # mutated: the HTTP.SYS sslcert registration (not removed by deleting the
    # site), and the self-signed cert from BOTH LocalMachine\My and \Root.
    try {
        & netsh http delete sslcert ipport=0.0.0.0:$HttpsPort > $null 2>&1
    } catch { }
    foreach ($storeName in @("My", "Root")) {
        try {
            $store = New-Object System.Security.Cryptography.X509Certificates.X509Store($storeName, "LocalMachine")
            $store.Open("ReadWrite")
            $store.Certificates |
                Where-Object { $_.FriendlyName -eq "PageSpeedTestHttps" } |
                ForEach-Object { $store.Remove($_) }
            $store.Close()
        } catch { }
    }

    # Remove the /aspnet fixture application before the site goes away
    try {
        Invoke-AppCmd delete app "$SiteName/aspnet" 2>$null | Out-Null
        Write-Status "Deleted application: $SiteName/aspnet" "Gray"
    } catch { }

    # Remove site
    try {
        Invoke-AppCmd delete site $SiteName 2>$null | Out-Null
        Write-Status "Deleted site: $SiteName" "Gray"
    } catch { }

    try {
        Invoke-AppCmd delete site $DaemonSiteName 2>$null | Out-Null
    } catch { }

    foreach ($site in ($ModeSites + $XfpSites + $DaemonHostSites)) {
        try {
            Invoke-AppCmd delete site $site.Name 2>$null | Out-Null
            if (Test-Path $site.Root) { Remove-Item $site.Root -Recurse -Force }
        } catch { }
    }

    # Remove app pool
    try {
        Invoke-AppCmd delete apppool $AppPoolName 2>$null | Out-Null
        Write-Status "Deleted app pool: $AppPoolName" "Gray"
    } catch { }

    # Remove the /aspnet fixture pool and its directory
    try {
        Invoke-AppCmd delete apppool $AspNetAppPoolName 2>$null | Out-Null
        Write-Status "Deleted app pool: $AspNetAppPoolName" "Gray"
    } catch { }
    try {
        if (Test-Path "$WebRoot\aspnet") {
            Remove-Item "$WebRoot\aspnet" -Recurse -Force
            Write-Status "Removed $WebRoot\aspnet" "Gray"
        }
    } catch {
        Write-Status "Warning: could not remove $WebRoot\aspnet: $_" "Yellow"
    }

    # Uninstall module
    Uninstall-PageSpeedModule

    Write-Status "Test site uninstalled" "Green"
}

function Install-IISSiteComplete {
    Install-IISComponents
    Initialize-TestEnvironment
    Install-PageSpeedModule
    New-IISSite
    New-HttpsBinding
    New-WebConfig
    New-DaemonSite
    New-DaemonHostSites
    New-ModeSites
    New-XfpSites
    Start-IISSite
    Wait-DaemonSiteReady
}

# Main entry point
switch ($Action) {
    'install' {
        Install-IISSiteComplete
    }
    'uninstall' {
        Uninstall-IISSite
    }
    'start' {
        Start-IISSite
    }
    'stop' {
        Stop-IISSite
    }
    'status' {
        Get-ServerStatus
    }
    'restart' {
        Stop-IISSite
        Start-Sleep -Seconds 2
        Start-IISSite
    }
}

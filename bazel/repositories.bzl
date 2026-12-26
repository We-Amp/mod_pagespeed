# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

load("@bazel_tools//tools/build_defs/repo:http.bzl", "http_archive")
load("@bazel_tools//tools/build_defs/repo:git.bzl", "git_repository")
load(":hiredis.bzl", "hiredis_build_rule")
load(":jsoncpp.bzl", "jsoncpp_build_rule")
load(":libpng.bzl", "libpng_build_rule")
load(":libwebp.bzl", "libwebp_build_rule")
load(":libpsl.bzl", "libpsl_build_rule")
load(":giflib.bzl", "giflib_build_rule")
load(":optipng.bzl", "optipng_build_rule")
load(":apr.bzl", "apr_build_rule")
load(":aprutil.bzl", "aprutil_build_rule")
load(":cyclone.bzl", "cyclone_build_rule")
load(":ed25519.bzl", "ed25519_build_rule")
# NOTE: do NOT `load(":libavif.bzl"/":libaom.bzl"/":libdav1d.bzl", ...)` here.
# Those files load @rules_foreign_cc//foreign_cc:defs.bzl, which the module
# extension that calls non_bcr_repositories() does not need. The *_src
# archives only need the trivial all_srcs filegroup, so they reuse
# _ALL_SRCS_BUILD_FILE (below), exactly like curl/memcached. The cmake()
# macros in those .bzl files are loaded at BUILD loading time.

# CVE matcher: every vendored C/C++ dep below carries a CPE +
# release_date annotation in tools/dependency/cpe-map.yaml, scanned daily
# against NVD by tools/dependency/cve_scan.py. tools/dependency/validate-deps.py
# fails CI on any dep here that lacks an entry (or an explicit cpe: "N/A" +
# justification) — a new C/C++ dep cannot land unscanned. When you add or bump a
# dep, update its cpe-map.yaml release_date.

# Envoy (pagespeed/envoy, test/pagespeed/envoy) is a bazel_dep in MODULE.bazel
# (archive_override of this commit, for both envoy and envoy_api); mirrored here
# for the SBOM, notices and CVE tooling. Envoy is source-only: no shipped
# binary contains it.
ENVOY_COMMIT = "86af01fdec40c31d025c495a4aa303c4126b2fd0"  # v1.40.1, mirrored in MODULE.bazel
ENVOY_SHA = "f7a655047a31a9774bdf5b2d793e7aa284e04e43d0e02522f2d7bdaa692ae680"

# zlib-ng (module zlib-ng, plus the third_party/zlib_alias_module "zlib"
# module) and protobuf are bazel_deps in MODULE.bazel; the constants below are
# mirrored from there (and from their BCR source archives) for the SBOM,
# notices, CVE and vendoring tools.
ZLIB_NG_VERSION = "2.3.3"  # mirrored in MODULE.bazel (2.3.3.bcr.2)
ZLIB_NG_SHA = "f9c65aa9c852eb8255b636fd9f07ce1c406f061ec19a2e7d508b318ca0c907d1"

# Standalone BoringSSL — previously only an Envoy transitive dep.
# Bumped May 2026: ~12 months of upstream drift (post-quantum + hardening rolls).
# A bazel_dep with our patches in MODULE.bazel; mirrored here for the tools.
BORINGSSL_VERSION = "0.20260929.0"  # mirrored in MODULE.bazel
# sha256 of the release tarball the BCR source.json fetches (same bytes).
BORINGSSL_SHA = "04da9ba0664e0a7f028e961c38d604f2cc6dac852a84ca0e51dc1fa051d4c8fe"

# Protocol Buffers C++ runtime + codegen: 35.1, the version Envoy 1.40 uses
# (module 35.1.bcr.envoy from Envoy's registry: the v35.1 release with Envoy's
# patches).
# The commit of the protobuf tag in MODULE.bazel. tools/check-module-versions.py
# checks the tag (the SBOM purl), not this commit: update both together.
PROTOBUF_COMMIT = "35cd01f9fe9afbeea38cc7b979a3b6bfcde82c03"  # v35.1, mirrored in MODULE.bazel
# sha256 of the registry's source archive (protobuf-35.1.tar.gz release asset).
PROTOBUF_SHA = "f0b6838e7522a8da96126d487068c959bc624926368f3024ac8fd03abd0a1ac4"

# Standalone googletest — previously only an Envoy transitive dep.
GOOGLETEST_VERSION = "1.18.0"  # mirrored in MODULE.bazel (1.18.0.bcr.1)
GOOGLETEST_SHA = "6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5"

# fmt + spdlog (used by base/log_shim) are bazel_deps in MODULE.bazel, the same
# modules Envoy uses; mirrored here for the tools. spdlog is header-only, fmt
# is a compiled library.
FMT_VERSION = "12.2.0"  # mirrored in MODULE.bazel
FMT_SHA = "a2f4a8d51178f954e4c339007f77edd76ba0cb2e36f87a48e5a5403d9be5878f"
SPDLOG_VERSION = "1.17.0"  # mirrored in MODULE.bazel
SPDLOG_SHA = "d8862955c6d74e5846b3f580b1605d2428b11d97a410d86e2fb13e857cd3a744"

HIREDIS_COMMIT = "1.3.1"  # Updated Dec 2026 - upstream security release (2026-08-06)
HIREDIS_SHA = "ecdde75bcbc1918dd43ce9af4843b980cdcac87c2d8ac83c9801759451beb757"
JSONCPP_COMMIT = "1.9.6"  # Updated Jan 2026
JSONCPP_SHA = "f93b6dd7ce796b13d02c108bc9f79812245a82e577581c4c9aabe57075c90ea2"
LIBPNG_COMMIT = "1.6.59"  # Updated Dec 2026 - upstream security release (2026-09-28)
LIBPNG_SHA = "2540302a1844ad2b2b501977abecfa850f265f97b78f065a712ab4074a89f5b5"
LIBWEBP_COMMIT = "1.5.0"  # Updated Mar 2026 - CVE-2023-4863 fix (heap buffer overflow)
LIBWEBP_SHA = "668c9aba45565e24c27e17f7aaf7060a399f7f31dba6c97a044e1feacb930f37"
# googleurl (gurl) — Chromium's URL parser, used by pagespeed/kernel/http for
# URL parsing (parses attacker-controllable href/src/url()). Originally an
# Envoy dep, but referenced directly by core PageSpeed code. Fully
# encapsulated behind the GoogleUrl wrapper.
# Snapshot e6c272102e (Aug 2025) - re-pinned from the stale undated Nov 2022
# snapshot (dd4080fe) to pull in upstream Chromium URL-parser fixes and record
# a dated snapshot. Source is the canonical github.com/google/gurl mirror
# that Envoy itself now uses (the quiche-envoy-integration GCS bucket only
# mirrors Envoy-pinned commits). This is the newest snapshot for which
# bazel/googleurl_visibility.patch still applies cleanly (the Nov 2025 HEAD
# 94ff147 drifted; see openQuestions).
# A bazel_dep in MODULE.bazel (module googleurl, archive_override of this
# commit), which Envoy and quiche use too; mirrored here for the tools.
GOOGLEURL_COMMIT = "e6c272102e0554e02c1bb317edff927ee56c7d0b"
GOOGLEURL_SHA = "9b998fea702bfcfa7d8e763389e56a1e889f718a11ada6b7c4e8c77b43d5a999"
# libpsl — maintained Public Suffix List library. Replaces the dead
# Apache-incubator domain_registry_provider ("drp"); same Mozilla PSL dataset,
# built builtin-only with no IDNA runtime. Release dist tarball (ships a
# pre-generated include/libpsl.h; we still generate suffixes_dafsa.h + config.h).
LIBPSL_VERSION = "0.21.5"
LIBPSL_SHA = "1dcc9ceae8b128f3c0b3f654decd0e1e891afc6ff81098f227ef260449dae208"
# ada - WHATWG URL Standard parser (Apache-2.0 OR MIT), the parser Node.js
# uses. Built from the release source tree without its URLPattern part
# (//third_party:ada.BUILD, the same file and pin as pagespeed-optimizer's).
ADA_VERSION = "4.1.1"
ADA_SHA = "ed818cfe260ec063e1f1d93fdafca4d158162ba515369bef085adc366a03a41c"
GIFLIB_COMMIT = "6.1.3"  # Updated Dec 2026
GIFLIB_SHA = "b65b66b99f0424b93525f987386f22fc5efb9da2bfc92ad4a532249aaffbab0e"
OPTIPNG_COMMIT = "0.7.8"  # Updated Jan 2026 - security fix for GIF decoder buffer overflow (CVE)
OPTIPNG_SHA = "25a3bd68481f21502ccaa0f4c13f84dcf6b20338e4c4e8c51f2cefbd8513398c"
# Upstream libjpeg-turbo tag — May 2026 bump from Chromium-fork v3.1.0 to upstream v3.1.4.1.
# Native Bazel BUILD file at bazel/libjpeg_turbo.BUILD emulates configure_file() for
# src/jconfig.h, src/jconfigint.h, src/jversion.h via sed-based genrules.
LIBJPEG_TURBO_VERSION = "3.1.4.1"
LIBJPEG_TURBO_SHA = "a7da42b640377c2a9a9665e2c4b0ea60cd5599afb48c2521e6df0c9dc9d15a25"
# APR 1.7.x branch head - Updated Feb 2026
APR_COMMIT = "d7a4f5be56969ebb5d2f9d093e17eb39dd016693"
APR_SHA = "5c56af0a8ad7dee32dc381620496f6ebbaa9bf64a470a4ad4fdb0eed84e87fc7"
# APR-util 1.6.5 (tag `1.6.5`, released 2026-08-10) - SECURITY bump Aug 2026.
# Was efbe77e (1.6.x branch head, 2025-01-01, pre-1.6.4). 1.6.4 is the release
# that carries the fixes for the 2026-08-06 advisory batch; 1.6.5 adds the
# oracle-DBD build fix on top (upstream PR 70170) and is the current stable
# release of the 1.6.x branch:
#   CVE-2026-32327 (9.1) XML stack recursion   - fixed in 1.6.4 (<= 1.6.3 affected)
#   CVE-2026-34191 (9.1) SQL injection, oracle DBD driver - fixed in 1.6.4 (1.6.0-1.6.3)
#   CVE-2025-49506 (7.5) non-constant-time apr_password_validate() - fixed in 1.6.4
#   CVE-2026-34501 (7.5) heap overflow, redis client   - fixed in 1.6.4 (1.6.0-1.6.3)
#   CVE-2026-34502 (7.5) heap overflow, memcached client - fixed in 1.6.4 (1.3.0-1.6.3)
# None of the five defects sit in a source file this build compiles (see the
# srcs list in bazel/aprutil.bzl: no xml/, dbd/, redis/, memcache/, and crypto/
# is limited to apr_md5.c + getuuid.c + uuid.c), so 1.1 was not exposed. The
# bump is taken anyway because it is a clean fast-forward on the same branch:
# of the compiled set only xlate/xlate.c changes (a NULL-argument guard in
# apr_xlate_conv_buffer), plus APU_PATCH_VERSION 4 -> 5 in include/apu_version.h.
# No pre-generated header regeneration needed (apu.h.in / apu_config.h.in /
# apr_ldap.h.in unchanged), no ABI change to the bucket-brigade API 1.1 uses.
APRUTIL_COMMIT = "eb1f0c8ebd4f9633c327f595746933da6349dded"
APRUTIL_SHA = "804b8b276b346a69ca91bc704198de9ff4956a9a60a2f1212f350c230ee3dd03"

# Cyclone Cache - high-performance disk cache with scan-resistant CLFUS algorithm
# Requires C++23 - wrapper provides C ABI for C++20 consumers
# Not pinned during development; pinned to a specific commit at release time.

# Cyclone Cache - pinned at release time. This commit carries the
# fork-safe Cache::stop() fix that stops Apache children
# and the nginx master hanging in Cyclone teardown on graceful recycle/reload,
# the small-object tier API: CacheConfig::small_tier_percent,
# tier-routed sync ops, and Cache::small_tier_active(), plus lease-based
# region pinning: borrowed mmap read views are
# protected against circular-buffer wraps for the lease window — the safety
# prerequisite for the zero-copy serving path (CycloneZeroCopy).  This bump
# makes cache teardown join every background thread
# unconditionally: fixes a thread-leak/use-after-free (the Apache
# graceful-restart symptom where a lingering flush thread kept children
# alive -> MPM scoreboard exhaustion) plus a teardown deadlock and an
# in-flight-operation race surfaced by that fix.  This bump adds
# the epoch-checked renew_lease() and force-wrap deadline (ns_until_forced_wrap)
# that the zero-copy serve copy-out path renews against, plus a Volume-lifetime
# use-after-free fix on the renew path.  This bump makes the
# directory insert/remove election verify the full stored key before electing
# update-in-place: previously a different key colliding on the (stripe, bucket,
# 12-bit tag) triple silently destroyed the victim's directory slot on every
# write (deterministic; the victim reads back as a clean NotFound), and adds
# the tag_collision_evictions stat for the full-bucket eviction fallback.
# This bump fixes Volume::open() so non-creators wait for the
# creator to finish initialization: closes a multi-process cache-open race
# where a second opener could observe a half-initialized volume and corrupt
# it or spuriously fail initialization (the lock is kernel-dropped on
# process death, so crash recovery is automatic); it also removes the dead
# WriteAggregator and reclaims ~4 MB of committed RSS
# per cache stripe with no API impact.
# This bump makes wrap gating borrow-scoped:
# the per-stripe read lease defers wraps only while read handles are actually
# outstanding (refcounted, released on handle close; ceiling-forced wraps
# reset leaked state), so cache writes no longer starve at capacity under
# steady reads. On-disk format unchanged (v1); adds the borrows_outstanding
# stats gauge (append-only C-struct extension, rebuilt against the vendored
# header by this bump). renew_lease() semantics for open handles unchanged.
# This bump brings the lock-free concurrent read path: the
# reader-side stripe lock and the directory global lock are gone, replaced
# by per-bucket seqlocks and per-thread-sharded read counters + HitTracker,
# so read throughput scales with cores instead of collapsing under
# contention (a same-machine cache A/B showed a ~5x read-throughput gain and
# turned a memory-pressure regime that used to lose to the file cache into a
# win). It also drops the per-write fsync in multi-process mode (removes the
# journal-commit convoy -> higher fill throughput, lower RSS),
# and fixes auto stripe sizing: the stripe count now derives from a 32MB
# granularity so small auto-sized volumes get enough stripes for lease-based
# region pinning to stay local (a 256MB cache goes ~70%->90% hit under mixed
# load); the derived stripe count is persisted in the volume header and
# validated on open. Adds stripe_count/stripe_bytes stats (append-only
# C-struct extension, rebuilt against the vendored header by this bump).
# OPERATIONAL: the on-disk volume format major version is bumped (kept in
# lockstep with the document version), so existing cache volumes auto-reset
# (cold-wipe) on first open after upgrade AND on rollback -- expect a
# one-time origin-fetch spike; prefer an off-peak reship window.
# This bump heap-backs the CRC-validation cache: the 65536-slot
# atomic array made sizeof(Volume) ~520 KB, so any stack-allocated Volume
# overflowed a 1 MB thread stack (the Windows default) and crashed with
# STATUS_STACK_OVERFLOW -- caught by the Windows/IIS port's unit tests.
# sizeof(Volume) drops to ~8.5 KB (one pointer indirection on the read path,
# negligible); a static_assert guard keeps future large inline members out.
# No format or API change. Also brings the same fix for
# HitTracker (its 4096-stripe array made sizeof(HitTracker) ~1 MB under
# MSVC -- a stack-allocated tracker overflowed the Windows 1 MB default
# thread stack; now heap-backed, sizeof ~120 bytes, static_assert guard).
# This bump hardens the zero-copy read protocol:
# it adds the reader-side acquire fences the copy-then-verify epoch
# rechecks needed on weakly-ordered CPUs (no-op on x86) and makes the
# aliased-serving contract explicit (forced-wrap deadline polling is
# normative -- the module's serve paths already comply); closes a
# wrap-survivor window where a stale directory entry or chain node could
# hand out a borrow that the ordinary forward fill then overwrote
# undetected (positional guard at both read choke points); and stops the
# multi-process write lock from force-releasing a live-but-stalled holder
# (liveness proof + takeover-generation guard -- overlapping-write fix).
# This bump (a wave-3 hardening batch) holds the
# per-stripe write lock across the pwrite, closing a microsecond
# reservation-to-pwrite tear window a concurrent reader could observe;
# also routes in-place volume-header updates through the mapping on
# Windows, fixing fd writes to mmap'd ranges being silently swallowed on
# some Windows configurations (relevant to the Windows/IIS port); and
# adds libFuzzer read-gauntlet + nightly stress harnesses and a Windows
# MSVC/AppVerifier CI lane upstream. On-disk format UNCHANGED: no cache
# reset on upgrade or rollback.
# This bump (cyclone 330035e) completes the multi-process silent-corruption
# fix line and makes cross-format upgrades unilaterally safe: it fixes
# shared-cursor wrap adoption (a stale-high peer could re-wrap and reserve
# an OVERLAPPING range -> CRC-clean corruption); adds the lifetime-lock
# reset gate (never reset()/wipe a volume under a live peer -- refuse to
# open instead); bumps the on-disk format to v6 (8-aligned header tail
# + 8-byte document-slot padding) and fixes the header read-modify-write
# races on the hit-count and remove-alternate paths; encodes
# format+geometry into the cache FILENAME (cyclone.dat ->
# cyclone-6-<geohash>.dat), so binaries that disagree on on-disk layout
# open DIFFERENT files and cross-format upgrade overlap (nginx SIGHUP/USR2,
# apachectl graceful, IIS overlapped recycle) can no longer corrupt a live
# peer's cache, regardless of release order; and adds opt-in startup GC of
# superseded fingerprint files (CacheConfig::gc_superseded_on_start,
# default OFF; not used here, old files are removed with
# reclaim_cache_files() since cyclone be693a4, see below).
# OPERATIONAL: v6 is a format bump, but with fingerprinted filenames the
# new binary opens a NEW cache file rather than resetting the old one --
# still a cold cache on upgrade (one-time origin-fetch spike; prefer an
# off-peak window), the previous file is left orphaned on disk (reclaim
# manually or via the opt-in GC), and ROLLBACK is WARM: the old binary
# finds its own file untouched.
#
# This bump brings Cache::volume_files() (embedder access to the actual
# fingerprint-named on-disk path) and fingerprint-aware resolution for the
# unsized (size==0) open mode.  mod_pagespeed itself always opens with an
# explicit size and never touches the volume file by name, so this is a
# pin-pair bump: the module and the optimizer must pin the SAME cache-library commit (the 2.0
# nginx integration needs these, and the filename fingerprint, the format
# bump and the superseded-file GC only make cross-format upgrades safe if
# all three ship in ONE release).
#
# This bump (cyclone edecf16) fixes the write path when a
# directory bucket fills with current-phase entries -- the amplifier that
# makes the post-upgrade refill window worse -- and counts the resulting
# evictions (bucket_full_evictions); it also brings the cross-process reset
# gate to Windows and adds reset-gate observability
# (resets_gate_verified / resets_under_degraded_gate) plus tests.  The
# three new counters are appended at the stats-struct tail and surfaced
# via the console backend stats.  On-disk format UNCHANGED.  Still a
# pin-pair bump: the module and the optimizer must pin the SAME commit.
#
# Bumped to cyclone 6286a06 (23 commits).  Still a pin-pair bump: the
# optimizer pins this SAME commit, and the module and the optimizer must pin it.  Three
# things matter here.
#
# 1. LICENCE.  Cyclone is Apache-2.0 from the relicense commit in this range
#    onward; every commit up to and including the previous pin was BUSL-1.1,
#    while this repo's SBOM and NOTICE already described the library as
#    Apache-2.0.  At this pin that is finally true of the commit we build.
#
# 2. BREAKING -- ON-DISK FORMAT MAJOR 7 (volume header and
#    document move in lockstep).  The volume filename carries the format
#    major, so an upgraded binary opens a NEW file rather than resetting the
#    old one: every deployment starts with an EMPTY CACHE that refills as
#    traffic arrives.  Rollback stays warm (a format-6 binary reopens its own
#    untouched file).  The superseded file is left on disk -- the opt-in
#    startup GC of superseded volumes is still default-off and
#    not enabled here, so reclaim it manually.
#    START ORDER, and it is load-bearing for the shared-volume deployments:
#    the optimizer daemon must be upgraded and started BEFORE the module
#    process restarts.  This module does not parse the volume format -- the
#    serve path is handed pointer+length by the cache reader, and on the
#    shared-volume path every field arrives through a dynamically loaded
#    daemon accessor -- so format 7 flows through it transparently.  But the
#    module's attach check refuses to start when it sees more than one volume
#    file beside the configured stem, and a module that restarts while the
#    old format-6 file is still the only one on disk and the format-7 daemon
#    has not yet created its own will see exactly that second file appear.
#
# 3. THE DEFECT THE FORMAT-7 LINE FIXES, which has already bitten deployed
#    caches.
#    Re-recording the same alternate id left every superseded document linked
#    in the chain forever: physical chain depth grew one per re-record while
#    the unique-id count stayed put, until the traversal cap refused every
#    further write to that key.  The key then froze -- reads kept serving the
#    last-landed version with no error, so it was served stale and never
#    re-optimised, with no self-healing path.  Post-wrap a dominant key's
#    chain could additionally turn cyclic and wedge earlier.  The write path
#    now unlinks the superseded same-id node during the chain walk it already
#    performs (no extra I/O), refuses to link a new head to nodes from a
#    previous wrap epoch, and carries a single-id conditional chain reset that
#    lets an already-wedged chain accept writes again.  Splicing is
#    best-effort: a splice that cannot proceed safely is deferred and counted,
#    never failing the caller's write.  Default ON; the upstream kill switch
#    is not set here.
#
# Also in the delta, reaching this repo with no config change on our side:
# CacheConfig::max_object_size is now live (declared but never
# read until now), so the 64 MB default is ENFORCED and an over-size put fails
# with the tail-appended CacheError::ObjectTooLarge.  Both built-in alternate
# selectors now treat a non-empty acceptable_alternates
# set as a HARD restriction rather than a hint.  The RAM tier no longer serves
# an entry that a re-record or a removal should have
# invalidated.  A wrap deadline left uninitialised in
# MmapDirectory::init is now zeroed.  A new opt-in adds cross-process RAM-cache
# coherence: default OFF and not plumbed through this repo's cache config, so
# it is inert here.  The alternate-chain counters and one further counter
# tail-append to the stats structs, transparent to this repo's field-by-field
# stats consumers; surfacing them is a follow-up.  CacheConfig::min_object_size
# was removed upstream; this repo never set it.  The vendored
# build glue in //bazel:cyclone.bzl needs no change: the delta adds test
# sources only, and every glob in cyclone_build_rule matches the same file set
# at both pins.
#
# The same delta also fixes a use-after-free on the write path: the
# max_object_size enforcement made the
# per-object bound read Volume::config() at the top of every write, which
# turned the write handle's long-standing raw Volume* into a live
# use-after-free the moment a handle outlived its volume -- a cache reset or a
# teardown under an open handle.  The handle now holds a weak reference, pins
# the volume for the duration of write() and the commit, and reports
# CacheError::Closed when the volume is gone.  Module and optimizer pin the same commit; the pin-pair gate checks that.
#
# C1 is the orphan-landed sanitized tree in the library's home
# (We-Amp/cyclone-cache): content == the pre-relocation pin, comment-only
# delta, on-disk cache format major 7 unchanged.
# Import rewritten pre-flip (owner-ruled); new root tree byte-identical.
#
# Bumped to cyclone d453fc3 (We-Amp/cyclone-cache main, 32 commits past
# e5503d1).  Still a LOCKSTEP bump: the optimizer moves to this same commit,
# and the pin-pair gate refuses a release until
# install/debian/optimizer-pin.json records an optimizer release cut from
# it.  What matters here:
#
# 1. BREAKING -- ON-DISK FORMAT MAJOR 8 (CRC-32C document checksums) and
#    mmap directory version 2.  Both are in the fingerprinted filename, so
#    ModPagespeedFileCachePath's volume starts EMPTY in a new file after the
#    upgrade; the format-7 file is left on disk (rollback stays warm) and is
#    the operator's to delete.  The optimizer's format move also takes its
#    cache-directory generation from 1 to 2, and
#    DaemonAdapter::kCacheDirGeneration moves with it.
#
# 2. WRAP RETENTION IS ON BY DEFAULT: after a stripe wraps, the previous
#    pass stays readable until its bytes are overwritten.  The mode is
#    recorded in the volume; every process of one server opens it with the
#    same (default) config, so they agree.
#
# 3. CROSS-PROCESS LOCKS NO LONGER USURP A LIVE HOLDER.  A waiter used to
#    take a lock after tens of microseconds; it now waits out a live holder,
#    and inserts, removes, hit-count updates and write-slot reservation give
#    up with CacheError::Busy (publishing nothing) once the holders they have
#    seen add up to 250 ms.  The wrapper reports a busy write as
#    CYCLONE_BUSY, which CycloneCache skips (not a failed write), and a busy
#    delete as CYCLONE_BUSY, not as NOT_FOUND, so it is never counted as a
#    delete that happened.
#
# 3a. WRITE-LOCK LIVENESS NO LONGER USES PIDS (since b5c31e8, #37).  Each
#    process holds a kernel byte-range lock on its own liveness slot in the
#    volume file (fcntl OFD locks; LockFileEx on Windows), and a waiter
#    recovers the write lock only when no process holds the holder's slot,
#    so a live holder never looks dead, in any PID namespace.  Older builds
#    still judge by kill(pid, 0), so one PID namespace is only recommended
#    while old and new builds share a volume; Apache children and nginx
#    workers of one server share one anyway.  Open the cache after any
#    daemonize step and never close its descriptors behind its back.  No
#    format change; no action needed.
#
# 3b. COLD AND SEQUENTIAL READAHEAD FOR SMALL READS (#41): the first,
#    CRC-verified read of a document of 16 KiB or more gets a readahead
#    hint (cold_readahead_min_bytes), extended by up to 1 MiB for reads in
#    insertion order (sequential_readahead_bytes).  Active only with
#    verify_checksum_on_read, which the wrapper leaves at its default (on).
#    No action needed.  fill_large_document_tail (#40) is new, opt-in and
#    off by default; not enabled here.
#
# 3c. EVERY CACHE FILE DESCRIPTOR IS CLOSE-ON-EXEC (#44).  An exec'd child
#    no longer inherits the volume fd, so it cannot keep a dead writer's
#    liveness slot held (which delayed recovering its write lock from about
#    50 ms to the 5 s fallback).  fork() still shares the fds, so Apache
#    children and nginx workers are unaffected.  No action needed.
#
# 4. Chain walks reject a link pointing at or above its own node
#    (ChainCorrupted instead of a looping listing), a lookup racing a stalled
#    writer returns Busy after up to 5 ms instead of a false miss (the
#    wrapper's reads already map every failure to a miss), commit_write no
#    longer assembles a contiguous copy of the document (bytes on disk
#    unchanged), WriteHandle::reserve() is new and unused here, and Linux
#    readahead is chunked.  Stats fields are tail-appended.
#
# The build glue in //bazel:cyclone.bzl needs no change: its src/core glob
# picks up the new src/core/crc32c.cpp, whose hardware paths use
# per-function target attributes (no new copts or defines), and the
# CYCLONE_PLATFORM_LINUX/MACOS defines it does not set are not read by the
# library at this pin.  No library sources were added after b5c31e8, and the
# liveness code needs only libc, the existing -lpthread and kernel32.
#
# Bumped to cyclone 97ed09e (5 commits past d453fc3), the commit the
# optimizer pins too.  Same on-disk format as d453fc3, so
# nothing above changes for this repo.  New and opt-in, off by default and
# not enabled here: write_behind (#45; Linux sync_file_range after a large
# commit, can block under device congestion) and the
# CacheConfig::for_kv_tier() preset (#48).  CacheStats gains
# write_behind_ranges / write_behind_us at its tail; the wrapper's
# field-by-field stats copy is unaffected.  No new sources or link flags.
#
# Bumped to cyclone bb1d71a, the commit the optimizer pins too.  Two
# processes writing alternates of one key at the same moment could lose
# one: an alternate write resolves the key's chain before it writes and
# publishes afterwards, and when another process published or removed the
# same key in between, the write added a second directory entry and the
# next write of the key cleared one of the two chains.  With the optimizer
# sharing the volume that dropped an optimized copy written while this
# module re-recorded the original, with no error on either side.  The
# publish is now conditional -- for a write, and for the removal of a head
# alternate that every re-record of an original performs -- and a write
# resolves again until it is published, however many processes write the
# key; it does not report CacheError::Busy for a lost race.  On-disk format
# unchanged; no new sources or link flags; nothing to configure.  A process
# on the previous pin still publishes unconditionally, so the loss stays
# possible until every process sharing a volume runs this one: deploy this
# module and the optimizer together.
#
# Four earlier library commits come along.  The background optimization
# engine is now off unless the embedder enables it; the wrapper never
# enabled or fed it, so the only effect is that an open cache no longer
# starts its load-monitor thread and idle pool worker.  A process that
# exits with a cache still open no longer risks terminating in a static
# destructor.  The RAM tier's conditional put re-checks the bucket version
# in single-process mode too (a one-step dip in the served version around a
# re-record).  The fourth only touches the library's own sanitizer
# suppression lists.  The public headers change in comments and in that one
# default; the C API and the stats structs are unchanged.  The library's
# test hooks stay out of this build (CYCLONE_TEST_SEAMS is not defined).
#
# Bumped to cyclone e843631 (1 commit past bb1d71a), the commit the
# optimizer moves to as well.  The Apache parent and the nginx master open
# and start every cache themselves (RootInit), so they run the library's
# background threads, and those take in-process locks while they work: the
# hit-count flush locks each of 4096 stripe mutexes once a second, the
# directory sync holds a shard of the cache gate for its msync/fsync sweep
# every 30 s.  A worker process forked in the middle of a pass inherited
# such a lock held by a thread it does not have.  It then blocked for good
# on its first read of a key on that stripe -- under Apache already in
# child init, in the start-up remote-configuration lookup, so it never
# reached the accept loop, kept its slot and did not go away on a graceful
# restart -- or at exit, where CycloneCache::ShutDown stops and then
# destroys the cache and the destructor's second stop() took the cache gate
# exclusively.  The library's pthread_atfork prepare handler now waits for
# a pass in flight and holds new ones off until fork() has returned, and
# stop() in a forked child marks the inherited Cache finished, so a later
# stop() or the destructor takes no lock.  The wait has no timeout:
# normally microseconds, at most one fsync of the volume, so on storage
# where fsync stalls a fork of a worker stalls with it.  A graceful restart
# opens the new generation's caches just before it forks and sees only
# flush sweeps.
#
# Nothing changes in the wrapper (cyclone_wrapper.cc): it starts a cache
# once, never restarts one after stop(), and never touches the optimization
# engine, which are the only two behaviours that differ in a forked child
# (start() after stop() returns CacheError::Closed, optimization_engine()
# returns nullptr).  A worker has no library background threads, as before:
# its hit counts are written on thresholds and the periodic directory sync
# stays the parent's.  IIS and Envoy do not fork; on Windows the gate
# compiles to an always-entered stub.
#
# No on-disk format or shared-mapping change, so no cache reset and
# processes on either commit can share a volume; no public API change.  No
# new sources (one test file), no new defines or link flags; the one new
# header, src/core/fork_gate.hpp, is matched by the src/core/*.hpp glob in
# //bazel:cyclone.bzl, which needs no change.
#
# Bumped to cyclone 6e64530 (6 commits past e843631), the commit the
# optimizer moves to as well.  Again no on-disk format or shared-mapping
# change, no public API or ABI change (the public headers change in comments
# only), no new source file, define or link flag; //bazel:cyclone.bzl needs
# no change.  What is new:
#   - stop() is ordered against handles still in use on other threads.
#     Releasing or renewing a disk-hit read handle and committing a write
#     handle used per-stripe state that stop() frees, unordered against a
#     stop() on another thread.  stop() now waits for such a call already in
#     flight (for a commit: at most one per writing thread; about 5 s behind
#     another process stopped while it holds the cross-process write lock),
#     and a commit that starts after stop() is refused with the existing
#     CacheError::Closed and writes nothing.  Here that concerns
#     CycloneCache::ShutDown, which stops the cache while a MappedSharedString
#     on another thread may still hold a read handle.
#   - The OpenSSL key hash no longer depends on state OpenSSL frees at exit:
#     it now calls SHA256_Init/Update/Final from <openssl/sha.h> on a stack
#     context instead of EVP.  This build does not define
#     CYCLONE_USE_BUNDLED_SHA256, so it hashes through that path, served by
#     the bundled BoringSSL (@boringssl//:crypto), which has no exit-time
#     teardown and was not affected by the crash; the symbol check
#     (tools/ci/assert_module_symbols.sh) judges what the module now links.
#   - The bundled SHA-256 is the library's CMake default.  A CMake option
#     default only; the source-level switch this build leaves unset is
#     unchanged.
#   - In the optional optimization engine (not used here) a result that
#     cannot be written because the engine is stopping is reported as
#     cancelled.  The remaining two commits change tests only.
#
# Bumped to cyclone 22f6553, a hardening round across the library.
# OPERATIONAL: the on-disk format moves to v9 (the document checksum now
# also covers the fixed document header, so a damaged header field reads as
# a miss instead of being served).  The format major is part of the
# fingerprinted cache filename, so the new binary opens a NEW file: a cold
# cache on upgrade (one-time origin-fetch spike; prefer an off-peak window),
# and the previous file stayed on disk (since cyclone be693a4 the module
# removes such files, see below).  During a rolling restart (nginx
# binary upgrade, apachectl graceful, IIS overlapped recycle) old and new
# processes use separate files, so disk use temporarily doubles, and in
# multi-process mode each file is written only by the processes on its
# version, so the hit rate stays low until every process runs the new
# version.  Rollback is warm: the old binary finds its own file untouched.
# LOCKSTEP with the optimizer: its format move takes its cache-directory
# generation from 2 to 3 (/var/cache/pagespeed-optimizer/v3), so
# DaemonAdapter::kCacheDirGeneration moves to 3 and the packaged
# pagespeed_daemon.conf points ModPagespeedDaemonVolumePath at v3/cache.  A
# module and daemon on different generations refuse to attach (loudly), so
# the two ship as a pair; install/debian/optimizer-pin.json records the
# optimizer release cut from the same library commit when the train is cut.
#
# What else comes along, generically: integrity checks on the read path
# reject damaged or stale contents (including after a crash and restart, and
# in multi-process mode) instead of serving them, a damaged cache file no
# longer terminates the process when the volume cannot be mapped as a whole,
# and multi-process lock recovery, crash consistency and memory/wait bounds
# under load are tightened.  A plain write now gives up with CacheError::Busy
# after 32 lost publish rounds, like an alternate write already did.
#
# The C++ API changes layout (ReadHandle, CacheStats, CacheConfig,
# OptimizationConfig), which this build recompiles anyway; CacheError is
# unchanged.  CacheStats gains hit_overload_drops and
# volumes_without_whole_file_map; the wrapper's field-by-field stats copy is
# unaffected.  The library's own C API (src/c_api, not built here) gains
# error codes; the module keeps its own wrapper.
#
# Sources: src/io/executor.cpp and src/core/thread_util.hpp are deleted, and
# src/core/write_commit_observer.hpp and src/c_api/c_error_map.hpp are new.
# The globs in //bazel:cyclone.bzl pick up the new src/core header, drop the
# deleted files on their own and leave src/c_api out (as before), so it needs
# no change.  No new copts, defines or link flags: the CRC-32C hardware paths
# use per-function target attributes and runtime dispatch, and
# CYCLONE_USE_BUNDLED_SHA256 (a source-level switch this build leaves unset;
# the CMake default flipped) still hashes through @boringssl//:crypto.
#
# Bumped to cyclone b081e22 (2 commits past 22f6553), in lockstep with the
# optimizer.  No on-disk format or shared-mapping change, no public API or
# ABI change, no new source file, define or link flag; //bazel:cyclone.bzl
# needs no change.  What is new, on Windows only: the cache volume handles
# (and the volume's file descriptor) are now opened with delete sharing, so
# another process can delete or rename the volume file while this module has
# it open, as on POSIX.  A full purge of the optimizer's cache relies on
# that to replace the volume without waiting for the module to let go.  The
# other commit changes a fuzz harness only.  POSIX builds are unaffected.
# Bumped again to cyclone 03c5e8a (4 commits past b081e22).  On Windows,
# cache volume files are now opened with wide-character paths and cache
# paths are converted as UTF-8 end to end, so a cache directory whose path
# holds non-ASCII characters works.  The rest is tests and CI only.  One new
# header (src/io/win_path.hpp) is picked up by the existing globs; no new
# source file, define or link flag.  POSIX builds are unaffected.
# Bumped to cyclone 2d4db30 (13 commits past 03c5e8a).  A start or config
# test as root no longer leaves a cache file the workers cannot use: new,
# unset by default, VolumeConfig::owner, for which a process running as root
# creates the volume file.  A volume path that is not a plain file is
# reported (new, tail-appended CacheError::VolumeFileRefused; the C API maps
# it to CYCLONE_IO_ERROR) and not used.  An idle cache handle no longer wakes
# up every 100 ms (the hit-count flusher and directory syncer wait for work).
# No on-disk format or shared-mapping change, no new source file, define or
# link flag; //bazel:cyclone.bzl needs no change.  The other 11 commits are
# tests, CI and documentation only.  Windows builds are unaffected.
# Bumped to cyclone bd2a0d9 (6 commits past 2d4db30).  The shared volume
# mapping is no longer advised MADV_HUGEPAGE: on filesystems with large
# page-cache folios each small in-place store (hit count, directory entry)
# dirtied a 2 MiB folio, so a low request rate could saturate a small disk.
# The fsync after each hit-count flush cycle becomes opt-in
# (CacheConfig::fsync_after_hit_flush, default off); this build leaves the
# default.  Cold reads now fault in only the pages they touch instead of the
# 2 MiB around them.  No on-disk format change, no new source file, define
# or link flag; //bazel:cyclone.bzl needs no change.  The other 5 commits
# are tests and documentation only.
# Bumped to cyclone ff8102c (7 commits past bd2a0d9).  Copying a cached
# document into the RAM tier no longer races the in-place header updates
# (hit count, last access, alternate link): those three fields are now read
# atomically.  An unsized volume open (size 0) no longer creates a 0-byte
# volume file; with no file to attach to it fails as before.  Directory
# lookups carry ThreadSanitizer annotations, which compile to nothing in
# this build.  No on-disk format change, no new source file, define or link
# flag; //bazel:cyclone.bzl needs no change.  The other 5 commits are
# documentation and CI only.
# Bumped to cyclone be693a4 (4 commits past ff8102c).  OPERATIONAL: the
# on-disk format moves to v10 (the entry directory is sized from the volume, so
# small entries can use the whole small-object tier).  The new binary opens a
# NEW file: a cold cache on upgrade, and a cold cache on rollback once the old
# file is gone.  LOCKSTEP with the optimizer: its cache-directory generation
# goes from 3 to 4 (/var/cache/pagespeed-optimizer/v4), so
# DaemonAdapter::kCacheDirGeneration and the packaged pagespeed_daemon.conf
# move with it, and the two ship as a pair.
# What else is new: reclaim_cache_files() removes old cache files that no
# process has open; waiting for another process that is opening the same volume
# has a time limit (CacheConfig::open_wait_limit); an open without a size never
# creates or resets a file (the module always gives the size).  CacheStats and
# CacheConfig grow, which this build recompiles anyway.  One new header
# (include/cyclone/reclaim.hpp) is picked up by the existing globs, no new
# source file or define.  Windows links advapi32 (file owner checks), see
# //bazel:cyclone.bzl.
# Bumped to cyclone f6d704f (3 commits past be693a4).  Format and file names
# are unchanged.  VolumeConfig::attach_only opens another process's volume by
# its size and never creates or resets one; only the optimizer library uses it.
# A cache with the optimization engine (off here) no longer hangs when it is
# stopped.  No new header, source file or define.
CYCLONE_COMMIT = "f6d704f3a34acc1ad5cededd153e60976b92b2d7"

# Libevent - cross-platform event notification library
# Used by LibeventDispatcher for standalone event loop (Apache deployments)
LIBEVENT_VERSION = "2.1.13-stable"
LIBEVENT_SHA = "f7e9383b8c0baa81b687e5b5eecc01beefaf1b19b64151d95ed61647fe7a315c"

# libcurl - HTTP client library (built from source)
LIBCURL_VERSION = "8.24.0"
LIBCURL_SHA = "889729e3d720d3d50aecc11a7f28ad9a84d7eb32fa548e78f212640ac47f4932"

# libmemcached - memcached client library (built from source)
# Using awesomized/libmemcached fork which is actively maintained
LIBMEMCACHED_VERSION = "1.1.4"
LIBMEMCACHED_SHA = "c477e1f6510e1dc698e84f3717ce690a8f65b94c616ecaa62306cce0f5e3116a"

# AVIF stack. Built from source via rules_foreign_cc:
#   libavif  -> cmake  (bazel/libavif.bzl)
#   libaom   -> cmake  (bazel/libaom.bzl)   AV1 encoder+decoder (reference)
#   dav1d    -> meson  (bazel/libdav1d.bzl) faster AV1 decoder (optional)
# Source-stability decisions (Stream 0 spike): libavif ships a byte-stable
# GitHub release tarball; dav1d uses the byte-stable GitHub MIRROR release tag
# (videolan/dav1d), NOT the code.videolan.org GitLab auto-tarball; aom uses a
# git_repository commit pin (aomedia.googlesource.com is git-only and its
# archive tarballs are not byte-stable), mirroring the cyclone pattern.
# NOTE: each dep also needs a tools/dependency/cpe-map.yaml entry — the
# completeness gate fails CI on a dep that has none.
LIBAVIF_VERSION = "1.4.2"
LIBAVIF_SHA = "2b645287340ba5a631d268b551dc2d72bd73ac33335962dd36dcdb6d8366921d"
DAV1D_VERSION = "1.5.1"
DAV1D_SHA = "fa635e2bdb25147b1384007c83e15de44c589582bb3b9a53fc1579cb9d74b695"
AOM_COMMIT = "3b624af45b86646a20b11a9ff803aeae588cdee6"  # v3.12.0 (dereferenced tag)

# Build file content for source archives used by rules_foreign_cc
_ALL_SRCS_BUILD_FILE = """
filegroup(
    name = "all_srcs",
    srcs = glob(["**"]),
    visibility = ["//visibility:public"],
)
"""

# libavif_src additionally exposes its SOURCE include tree as a header-only
# cc_library: the clang-tidy compdb build in CI's lint job
# (--output_groups=compdb_files,header_files) never runs the cmake() install,
# so TUs including "avif/avif.h" can only resolve it against the source
# headers (byte-identical to the cmake-installed copies; the duplicate -I in
# real builds is harmless). load() must lead the file, so this is a full
# standalone string rather than _ALL_SRCS_BUILD_FILE + suffix.
_LIBAVIF_SRCS_BUILD_FILE = """
load("@rules_cc//cc:defs.bzl", "cc_library")

filegroup(
    name = "all_srcs",
    srcs = glob(["**"]),
    visibility = ["//visibility:public"],
)

cc_library(
    name = "source_headers",
    hdrs = glob(["include/avif/*.h"]),
    includes = ["include"],
    visibility = ["//visibility:public"],
)
"""

# abseil-cpp, googletest and re2 are bazel_deps in MODULE.bazel. Their version
# and sha constants stay here, mirrored from MODULE.bazel, because the SBOM,
# notices, CVE and vendoring tools read them from this file.
# buildifier: disable=unused-variable (kept for the tools named in the comment above)
_ABSEIL_VERSION = "20260817.0"  # mirrored in MODULE.bazel
# buildifier: disable=unused-variable (kept for the tools named in the comment above)
_ABSEIL_SHA = "f7e05179df39c45434cad433f5783840bb3788ef322976f9138bc6b72b3a107d"
# buildifier: disable=unused-variable (kept for the tools named in the comment above)
_RE2_VERSION = "2025-11-05"  # mirrored in MODULE.bazel
# sha256 of the BCR source archive (re2-2025-11-05.zip release asset).
# buildifier: disable=unused-variable (kept for the tools named in the comment above)
_RE2_SHA = "c7b1a7a7c68d2d7cf8d343dc56655c1b5a8c8aadedc017db453d4c1d8913b844"

def non_bcr_repositories():
    """Declares every repository that does not come from the BCR.

    Called by the non_bcr_deps module extension (bazel/extensions.bzl).
    """
    # Standalone libevent.
    http_archive(
        name = "com_github_libevent_libevent",
        strip_prefix = "libevent-%s" % LIBEVENT_VERSION,
        url = "https://github.com/libevent/libevent/releases/download/release-%s/libevent-%s.tar.gz" % (LIBEVENT_VERSION, LIBEVENT_VERSION),
        sha256 = LIBEVENT_SHA,
        build_file_content = """
filegroup(
    name = "all_srcs",
    srcs = glob(["**"]),
    visibility = ["//visibility:public"],
)
filegroup(
    name = "all",
    srcs = glob(["**"]),
    visibility = ["//visibility:public"],
)
""",
    )

    http_archive(
        name = "hiredis",
        strip_prefix = "hiredis-%s" % HIREDIS_COMMIT,
        url = "https://github.com/redis/hiredis/archive/v%s.tar.gz" % HIREDIS_COMMIT,
        build_file_content = hiredis_build_rule,
        sha256 = HIREDIS_SHA,
    )

    http_archive(
        name = "jsoncpp",
        strip_prefix = "jsoncpp-%s" % JSONCPP_COMMIT,
        url = "https://github.com/open-source-parsers/jsoncpp/archive/%s.tar.gz" % JSONCPP_COMMIT,
        build_file_content = jsoncpp_build_rule,
        sha256 = JSONCPP_SHA,
    )

    http_archive(
        name = "libpng",
        strip_prefix = "libpng-%s" % LIBPNG_COMMIT,
        url = "https://github.com/glennrp/libpng/archive/v%s.tar.gz" % LIBPNG_COMMIT,
        build_file_content = libpng_build_rule,
        sha256 = LIBPNG_SHA,
    )

    http_archive(
        name = "libwebp",
        urls = [
            "https://github.com/webmproject/libwebp/archive/v%s.tar.gz" % LIBWEBP_COMMIT,
        ],
        sha256 = LIBWEBP_SHA,
        strip_prefix = "libwebp-%s" % LIBWEBP_COMMIT,
        build_file_content = libwebp_build_rule,
    )

    http_archive(
        name = "libpsl",
        url = "https://github.com/rockdaboot/libpsl/releases/download/%s/libpsl-%s.tar.gz" % (LIBPSL_VERSION, LIBPSL_VERSION),
        build_file_content = libpsl_build_rule,
        strip_prefix = "libpsl-%s" % LIBPSL_VERSION,
        sha256 = LIBPSL_SHA,
    )

    # One patch on top of the release, recorded in tools/sbom/ada-pin.json:
    # ada-4.1.1-idna-long-label-perf.patch makes punycode encoding and the
    # combining-mark sort O(n log n) in the label length instead of O(n^2),
    # with the same output: the idna library change 8085c16, merged upstream
    # as ff0825083 (ada-url/idna#112), applied to ada's copy of idna. Drop it
    # at the first ada release that contains that change or its upstream
    # equivalent.
    http_archive(
        name = "ada",
        strip_prefix = "ada-%s" % ADA_VERSION,
        url = "https://github.com/ada-url/ada/archive/refs/tags/v%s.tar.gz" % ADA_VERSION,
        build_file = Label("//third_party:ada.BUILD"),
        sha256 = ADA_SHA,
        patches = [Label("//third_party:ada-4.1.1-idna-long-label-perf.patch")],
        patch_args = ["-p1"],
    )

    http_archive(
        name = "giflib",
        strip_prefix = "giflib-%s" % GIFLIB_COMMIT,
        urls = [
            "https://sourceforge.net/projects/giflib/files/giflib-6.x/giflib-%s.tar.gz/download" % GIFLIB_COMMIT,
            "https://downloads.sourceforge.net/project/giflib/giflib-6.x/giflib-%s.tar.gz" % GIFLIB_COMMIT,
            "https://deb.debian.org/debian/pool/main/g/giflib/giflib_%s.orig.tar.gz" % GIFLIB_COMMIT,
            "https://sources.buildroot.net/giflib/giflib-%s.tar.gz" % GIFLIB_COMMIT,
        ],
        type = "tar.gz",
        build_file_content = giflib_build_rule,
        sha256 = GIFLIB_SHA,
    )

    http_archive(
        name = "optipng",
        strip_prefix = "optipng-%s" % OPTIPNG_COMMIT,
        urls = [
            "https://prdownloads.sourceforge.net/optipng/optipng-%s.tar.gz?download" % OPTIPNG_COMMIT,
            "https://distfiles.macports.org/optipng/optipng-%s.tar.gz" % OPTIPNG_COMMIT,
        ],
        type = "tar.gz",
        build_file_content = optipng_build_rule,
        sha256 = OPTIPNG_SHA,
    )

    http_archive(
        name = "libjpeg_turbo",
        strip_prefix = "libjpeg-turbo-%s" % LIBJPEG_TURBO_VERSION,
        url = "https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/%s.tar.gz" % LIBJPEG_TURBO_VERSION,
        build_file = Label("//bazel:libjpeg_turbo.BUILD"),
        sha256 = LIBJPEG_TURBO_SHA,
    )

    http_archive(
        name = "apr",
        strip_prefix = "apr-%s" % APR_COMMIT,
        url = "https://github.com/apache/apr/archive/%s.tar.gz" % APR_COMMIT,
        build_file_content = apr_build_rule,
        sha256 = APR_SHA,
    )

    http_archive(
        name = "aprutil",
        strip_prefix = "apr-util-%s" % APRUTIL_COMMIT,
        url = "https://github.com/apache/apr-util/archive/%s.tar.gz" % APRUTIL_COMMIT,
        build_file_content = aprutil_build_rule,
        sha256 = APRUTIL_SHA,
    )

    # Cyclone Cache - high-performance disk cache
    git_repository(
        name = "cyclone",
        remote = "https://github.com/We-Amp/cyclone-cache.git",
        commit = CYCLONE_COMMIT,
        build_file_content = cyclone_build_rule,
    )

    # libcurl source - built via cmake in //bazel:curl
    http_archive(
        name = "curl_src",
        strip_prefix = "curl-curl-%s" % LIBCURL_VERSION.replace(".", "_"),
        url = "https://github.com/curl/curl/archive/refs/tags/curl-%s.tar.gz" % LIBCURL_VERSION.replace(".", "_"),
        sha256 = LIBCURL_SHA,
        build_file_content = _ALL_SRCS_BUILD_FILE,
        patches = [Label("//bazel:curl_boringssl_ssl_connect_8_20.patch")],
        patch_args = ["-p1"],
    )

    # libmemcached source - built via cmake in //bazel:libmemcached
    http_archive(
        name = "libmemcached_src",
        strip_prefix = "libmemcached-%s" % LIBMEMCACHED_VERSION,
        url = "https://github.com/awesomized/libmemcached/archive/refs/tags/%s.tar.gz" % LIBMEMCACHED_VERSION,
        sha256 = LIBMEMCACHED_SHA,
        build_file_content = _ALL_SRCS_BUILD_FILE,
    )

    # ---- AVIF stack ------------------------------------------------------
    # libavif source - built via cmake in //bazel:avif (codecs threaded as
    # cmake deps; see bazel/libavif.bzl).
    http_archive(
        name = "libavif_src",
        strip_prefix = "libavif-%s" % LIBAVIF_VERSION,
        url = "https://github.com/AOMediaCodec/libavif/archive/refs/tags/v%s.tar.gz" % LIBAVIF_VERSION,
        sha256 = LIBAVIF_SHA,
        build_file_content = _LIBAVIF_SRCS_BUILD_FILE,
        # Static libavif installs a MERGED archive, and its merge helper picks a
        # bundling tool by compiler ID -- which routes clang-cl into the GNU `ar`
        # branch and produces no archive at all. See the patch header for the
        # full diagnosis. No effect on the Linux/macOS legs.
        patches = [Label("//bazel:libavif_merge_static_libs_clang_cl.patch")],
        patch_args = ["-p1"],
    )

    # dav1d source - built via meson in //bazel:dav1d. GitHub mirror release
    # tag (byte-stable), NOT the GitLab auto-tarball.
    http_archive(
        name = "dav1d_src",
        strip_prefix = "dav1d-%s" % DAV1D_VERSION,
        url = "https://github.com/videolan/dav1d/archive/refs/tags/%s.tar.gz" % DAV1D_VERSION,
        sha256 = DAV1D_SHA,
        build_file_content = _ALL_SRCS_BUILD_FILE,
    )

    # aom source - built via cmake in //bazel:aom. git_repository commit pin
    # (googlesource is git-only; archive tarballs are not byte-stable).
    git_repository(
        name = "aom_src",
        remote = "https://aomedia.googlesource.com/aom",
        commit = AOM_COMMIT,
        build_file_content = _ALL_SRCS_BUILD_FILE,
    )

    # orlp/ed25519 - compact Ed25519 implementation
    http_archive(
        name = "ed25519",
        strip_prefix = "ed25519-b1f19fab4aebe607805620d25a5e42566ce46a0e",
        url = "https://github.com/orlp/ed25519/archive/b1f19fab4aebe607805620d25a5e42566ce46a0e.tar.gz",
        build_file_content = ed25519_build_rule,
        sha256 = "aedb26c46d3dc3b721ab37c5248d5c923142e4d56009a9605c470383f32ce77a",
    )


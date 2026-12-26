#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

#
# Builds ngx_pagespeed module, sets up NGINX, and runs Python system tests.
#
# Usage (inside Docker container):
#   ./test/system/run_nginx_tests.sh [options] [pytest-args...]
#
# Options:
#   --build-only    Only build the module, don't run tests
#   --skip-build    Skip building, assume module is already built
#   --keep-running  Keep NGINX running after tests
#   --no-module     Run baseline tests without PageSpeed module
#   --help          Show this help message
#
# Examples:
#   ./test/system/run_nginx_tests.sh                    # Run all tests (automatic/ + system/ + nginx/)
#   ./test/system/run_nginx_tests.sh -k sanity          # Run only sanity tests
#   ./test/system/run_nginx_tests.sh automatic/         # Run only automatic/ tests
#   ./test/system/run_nginx_tests.sh nginx/             # Run only nginx/ tests
#   ./test/system/run_nginx_tests.sh --build-only       # Just build the module
#   ./test/system/run_nginx_tests.sh --no-module        # Run baseline tests without PageSpeed
#
# Test Directories:
#   automatic/ - Golden standard tests shared with Apache (core PageSpeed functionality)
#   system/    - Cross-server tests (IPRO ETag, 404 stats, etc.)
#   nginx/     - NGINX-specific tests for features unique to the NGINX module

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

log_info() {
    echo -e "${GREEN}[INFO]${NC} $1"
}

log_warn() {
    echo -e "${YELLOW}[WARN]${NC} $1"
}

log_error() {
    echo -e "${RED}[ERROR]${NC} $1"
}

log_step() {
    echo -e "${BLUE}[STEP]${NC} $1"
}

show_help() {
    cat << EOF
Usage: $0 [options] [pytest-args...]

Builds ngx_pagespeed module, sets up NGINX with PageSpeed, and runs Python system tests.

Options:
  --build-only    Only build the module, don't run tests
  --skip-build    Skip building, assume module is already built
  --keep-running  Keep NGINX running after tests (for debugging)
  --no-module     Run baseline tests without PageSpeed module
  --jobs=N        Number of parallel build jobs (default: auto)
  --port=N        Port for NGINX to listen on (default: 8080)
  --help          Show this help message

Pytest arguments:
  Any additional arguments are passed to pytest.

Examples:
  $0                                    # Run all tests (automatic/ + system/ + nginx/)
  $0 -k sanity                          # Run only sanity tests
  $0 automatic/                         # Run only automatic/ tests
  $0 nginx/                             # Run only nginx/ tests
  $0 automatic/test_extend_cache.py     # Run specific test file
  $0 -v --tb=long                       # Verbose output with long tracebacks
  $0 --build-only                       # Just build the module
  $0 --no-module -k sanity              # Run baseline sanity tests
  $0 --skip-build -k "not slow"         # Skip build, run non-slow tests

Test Directories:
  automatic/  Golden standard tests shared with Apache. These test core PageSpeed
              functionality (cache extension, image optimization, CSS/JS minification)
              and should pass on all server types.
  system/     Cross-server tests (IPRO ETag, 404 stats, etc.) shared across server
              types, with not_nginx/not_envoy markers for incompatible tests.
  nginx/      NGINX-specific tests for features unique to the ngx_pagespeed module.

Environment Variables:
  PAGESPEED_HOST          Server hostname (default: localhost)
  PAGESPEED_PORT          Server port (default: 8080)
  NGINX_PORT              Alias for PAGESPEED_PORT (default: 8080)
  BAZEL_CONFIG            Bazel config (default: --config=clang-libstdcxx13)
  BAZEL_JOBS              Parallel build jobs (default: auto)
  PAGESPEED_DAEMON_LANE   0 (default) leaves the optimizer worker lane out;
                          1 provides it when it can; require fails the run
                          when it cannot be provided
  PAGESPEED_OPTIMIZER_PIN pin file naming the optimizer commit the lane
                          builds (default: test/system/optimizer-test-pin.json)
  PAGESPEED_DAEMON_ARTIFACT_DIR
                          where built workers are kept, one directory per
                          pinned commit (default: ~/.cache/pagespeed-daemon-lane)
  PAGESPEED_SECONDARY_LANE
                          0 (default) leaves the secondary-port servers out;
                          1 provides them when it can; require fails the run
                          when they cannot be provided
EOF
}

# Parse arguments
BUILD_ONLY=false
SKIP_BUILD=false
KEEP_RUNNING=false
NO_MODULE=false
BAZEL_CONFIG="${BAZEL_CONFIG:---config=clang-libstdcxx13}"
BAZEL_JOBS="${BAZEL_JOBS:-}"
NGINX_PORT="${NGINX_PORT:-8080}"
NGINX_HTTPS_PORT="${NGINX_HTTPS_PORT:-8443}"
PYTEST_ARGS=()

while [[ $# -gt 0 ]]; do
    case $1 in
        --build-only)
            BUILD_ONLY=true
            shift
            ;;
        --skip-build)
            SKIP_BUILD=true
            shift
            ;;
        --keep-running)
            KEEP_RUNNING=true
            shift
            ;;
        --no-module)
            NO_MODULE=true
            shift
            ;;
        --jobs=*)
            BAZEL_JOBS="${1#*=}"
            shift
            ;;
        --port=*)
            NGINX_PORT="${1#*=}"
            shift
            ;;
        -v|--verbose)
            PYTEST_ARGS+=("-v" "-s")
            shift
            ;;
        -k)
            PYTEST_ARGS+=("-k" "$2")
            shift 2
            ;;
        --help|-h)
            show_help
            exit 0
            ;;
        *)
            PYTEST_ARGS+=("$1")
            shift
            ;;
    esac
done

# The echo origin for the in-place method tests follows the port base
# (8080 + 10019 = 18099 at the default).  Resolved after the arguments are
# parsed, so --port=N moves it too.
NGINX_ECHO_PORT="${NGINX_ECHO_PORT:-$((NGINX_PORT + 10019))}"

# The plain origin behind the proxied filter-order test follows the port base
# (8080 + 10018 = 18098 at the default).  Resolved after the arguments are
# parsed, so --port=N moves it too.
NGINX_PLAIN_PORT="${NGINX_PLAIN_PORT:-$((NGINX_PORT + 10018))}"

# The origin behind the internally-redirected-request tests follows the port
# base (8080 + 10017 = 18097 at the default).  Resolved after the arguments
# are parsed, so --port=N moves it too.
NGINX_REDIRECT_ORIGIN_PORT="${NGINX_REDIRECT_ORIGIN_PORT:-$((NGINX_PORT + 10017))}"

# The server block behind the handler access-rule tests follows the port base
# (8080 + 10016 = 18096 at the default).  Resolved after the arguments are
# parsed, so --port=N moves it too.
NGINX_HANDLER_ACL_PORT="${NGINX_HANDLER_ACL_PORT:-$((NGINX_PORT + 10016))}"

# The secondary-port servers (lane fixtures secondary_vhosts and
# experiment_framework) follow the port base (8080 + 10015 = 18095 at the
# default).  Resolved after the arguments are parsed, so --port=N moves them too.
NGINX_SECONDARY_PORT="${NGINX_SECONDARY_PORT:-$((NGINX_PORT + 10015))}"

# The two listeners behind the server-block cache keyspace tests follow the
# port base (8080 + 10014 and + 10013 = 18094 and 18093 at the default).
# Resolved after the arguments are parsed, so --port=N moves them too.
NGINX_SITE_PORT_A="${NGINX_SITE_PORT_A:-$((NGINX_PORT + 10014))}"
NGINX_SITE_PORT_B="${NGINX_SITE_PORT_B:-$((NGINX_PORT + 10013))}"

# Lane fixture daemon_arm: the two listeners behind the optimizer-worker site
# tests (8080 + 10012 and + 10011 = 18092 and 18091 at the default), and the
# worker's management API on loopback (+ 10010 = 18090).  Resolved after the
# arguments are parsed, so --port=N moves them too.
NGINX_DAEMON_SITE_PORT_A="${NGINX_DAEMON_SITE_PORT_A:-$((NGINX_PORT + 10012))}"
NGINX_DAEMON_SITE_PORT_B="${NGINX_DAEMON_SITE_PORT_B:-$((NGINX_PORT + 10011))}"
NGINX_DAEMON_API_PORT="${NGINX_DAEMON_API_PORT:-$((NGINX_PORT + 10010))}"

# Lane fixture daemon_arm, nginx/test_nginx_daemon_purge_reach.py: the
# listener whose default server and wildcard server keep files in the
# optimizer's cache (+ 10009 = 18089 at the default), and the origin the test
# starts behind every server of that file (+ 10008 = 18088).  Resolved after
# the arguments are parsed, so --port=N moves them too.
NGINX_DAEMON_PURGE_PORT="${NGINX_DAEMON_PURGE_PORT:-$((NGINX_PORT + 10009))}"
NGINX_DAEMON_PURGE_ORIGIN_PORT="${NGINX_DAEMON_PURGE_ORIGIN_PORT:-$((NGINX_PORT + 10008))}"

# Lane fixture strip_echo: the origin system/test_module_entity_tags.py starts
# itself behind the strip-*.example.com servers (8080 + 10020 = 18100 at the
# default).  Resolved after the arguments are parsed, so --port=N moves it too.
NGINX_STRIP_ECHO_PORT="${NGINX_STRIP_ECHO_PORT:-$((NGINX_PORT + 10020))}"
# And the listener whose only server sends a 400 (a request without Host)
# through error_page to a named location in front of that origin (+ 10021 =
# 18101 at the default).
NGINX_STRIP_ERROR_PORT="${NGINX_STRIP_ERROR_PORT:-$((NGINX_PORT + 10021))}"

# Configuration
NGINX_BINARY="${NGINX_BINARY:-/usr/local/src/nginx/objs/nginx}"
MODULE_PATH="${MODULE_PATH:-$PROJECT_ROOT/bazel-bin/pagespeed/nginx/ngx_pagespeed_module.so}"
NGINX_CONFIG_DIR="${NGINX_CONFIG_DIR:-/tmp/nginx_pagespeed_test}"
NGINX_PID_FILE="$NGINX_CONFIG_DIR/nginx.pid"
NGINX_LOG_DIR="$NGINX_CONFIG_DIR/logs"
NGINX_CACHE_DIR="${PAGESPEED_CACHE_DIR:-/tmp/pagespeed_cache}"
NGINX_CONFIG_FILE="$NGINX_CONFIG_DIR/nginx.conf"
# Pin a fixed (small) worker count by default so the SIGHUP-reload worker-leak
# regression test (test_nginx_reload_no_worker_leak) has a deterministic
# worker_processes value to assert against. Override with NGINX_WORKER_PROCESSES
# (e.g. "auto") if a test run needs the historical autodetect behaviour.
NGINX_WORKER_PROCESSES="${NGINX_WORKER_PROCESSES:-2}"

# Lane fixture "daemon_arm": the optimizer worker running next to nginx, with
# in-place daemon serving configured on the plain daemon.example.com server
# and on rulepacks.example.com (the same two hosts the Apache lane arms). The
# worker and client library are built from the optimizer commit the test pin
# names (test/system/optimizer-test-pin.json; PAGESPEED_OPTIMIZER_PIN names
# another pin file), with the toolchain already in the dev container, and
# kept per pinned commit (test/system/optimizer_lane.sh).
#
# PAGESPEED_DAEMON_LANE: 0 (default) leaves the lane out, so the cases that
# need it skip; 1 provides it when it can and skips otherwise; require
# provides it or fails the run. The build is minutes long on a cold cache.
DAEMON_LANE="${PAGESPEED_DAEMON_LANE:-0}"
# shellcheck source=test/system/optimizer_lane.sh
source "$SCRIPT_DIR/optimizer_lane.sh"
DAEMON_STATE_DIR="$NGINX_CONFIG_DIR/daemon"
DAEMON_SOCKET="$DAEMON_STATE_DIR/notify.sock"
DAEMON_CACHE_ROOT="$DAEMON_STATE_DIR/cache"
# The module's volume path is the worker's cache directory plus /cache.
DAEMON_VOLUME="$DAEMON_CACHE_ROOT/cache"
DAEMON_PID="$NGINX_CONFIG_DIR/daemon_worker.pid"
DAEMON_LOG="$NGINX_CONFIG_DIR/daemon_worker.log"
# Restarts the worker with the same arguments (written by start_daemon_worker,
# run by the site tests).
DAEMON_RESTART="$NGINX_CONFIG_DIR/restart_daemon_worker.sh"
# Set once the worker answers on its socket; the config writer reads it.
DAEMON_READY=""

# Lane fixtures "secondary_vhosts" and "experiment_framework": the name-based
# servers the Apache lane has on its secondary port.
#
# PAGESPEED_SECONDARY_LANE: 0 (default) leaves them out, so the cases that need
# them skip; 1 provides them when it can and skips otherwise; require provides
# them or fails the run, and a run of the default test sets then also checks
# its skipped cases against nginx/skip_counts.txt.
#
# With the lane on, system/test_cache_purge.py's
# TestCachePurgeWithPageSpeedOffInVhost (4 cases) checks that a purge applies
# under a location with pagespeed settings of its own; for cache.flush that is
# nginx/test_nginx_cache.py's TestCacheFlushUnderLocation, on every run.
SECONDARY_LANE="${PAGESPEED_SECONDARY_LANE:-0}"
SECONDARY_TEMPLATE="$SCRIPT_DIR/nginx_secondary_vhosts.conf.in"
SECONDARY_COMMON="$NGINX_CONFIG_DIR/secondary_common.inc"
# Set once the lane is prepared; the config writer reads it.
SECONDARY_READY=""

# TLS configuration
TLS_CERT_DIR="$NGINX_CONFIG_DIR/certs"
TLS_CERT_FILE="$TLS_CERT_DIR/server.crt"
TLS_KEY_FILE="$TLS_CERT_DIR/server.key"

# Build the module
build_module() {
    log_step "Building ngx_pagespeed module..."
    cd "$PROJECT_ROOT"

    # Build jobs argument (empty = let bazel auto-detect)
    JOBS_ARG=""
    if [ -n "$BAZEL_JOBS" ]; then
        JOBS_ARG="--jobs=$BAZEL_JOBS"
        log_info "Using --jobs=$BAZEL_JOBS (adjust with --jobs=N if needed)"
    else
        log_info "Using bazel default parallelism (override with --jobs=N)"
    fi

    if ! bazel build $BAZEL_CONFIG $JOBS_ARG //pagespeed/nginx:ngx_pagespeed_module.so; then
        log_error "Failed to build ngx_pagespeed module"
        exit 1
    fi

    log_info "Module built successfully: $MODULE_PATH"
}

# Check if NGINX binary exists
check_nginx() {
    if [ ! -x "$NGINX_BINARY" ]; then
        log_error "NGINX binary not found at $NGINX_BINARY"
        log_info "Install NGINX with: apt-get install nginx"
        return 1
    fi
    log_info "Found NGINX at $NGINX_BINARY"
    return 0
}

# Check if module exists
check_module() {
    if [ "$NO_MODULE" = true ]; then
        log_info "Running without PageSpeed module (--no-module)"
        return 0
    fi

    if [ ! -f "$MODULE_PATH" ]; then
        log_error "ngx_pagespeed module not found at $MODULE_PATH"
        log_info "Build it first with:"
        log_info "  bazel build $BAZEL_CONFIG //pagespeed/nginx:ngx_pagespeed_module.so"
        return 1
    fi
    log_info "Found ngx_pagespeed module at $MODULE_PATH"
    return 0
}

# Generate self-signed TLS certificates for HTTPS testing
generate_tls_certs() {
    log_info "Generating self-signed TLS certificates..."

    mkdir -p "$TLS_CERT_DIR"

    # Check if certs already exist and are valid
    if [ -f "$TLS_CERT_FILE" ] && [ -f "$TLS_KEY_FILE" ]; then
        if openssl x509 -checkend 86400 -noout -in "$TLS_CERT_FILE" 2>/dev/null; then
            log_info "TLS certificates already exist and are valid"
            return 0
        fi
        log_info "Existing certificates expired, regenerating..."
    fi

    # Generate self-signed certificate valid for 365 days
    openssl req -x509 -newkey rsa:2048 \
        -keyout "$TLS_KEY_FILE" \
        -out "$TLS_CERT_FILE" \
        -days 365 \
        -nodes \
        -subj "/C=US/ST=Test/L=Test/O=PageSpeed/CN=localhost" \
        -addext "subjectAltName=DNS:localhost,DNS:127.0.0.1,IP:127.0.0.1" \
        2>/dev/null

    if [ $? -eq 0 ]; then
        log_info "TLS certificates generated:"
        log_info "  Certificate: $TLS_CERT_FILE"
        log_info "  Private key: $TLS_KEY_FILE"
    else
        log_error "Failed to generate TLS certificates"
        return 1
    fi
}

# Setup directories
setup_directories() {
    log_info "Setting up directories..."
    mkdir -p "$NGINX_CONFIG_DIR"
    mkdir -p "$NGINX_LOG_DIR"
    # Clear any stats_log files a previous run in this same NGINX_LOG_DIR left
    # behind (system_rewrite_driver_factory.cc writes
    # $NGINX_LOG_DIR/stats_log_<name>), so a re-run's
    # system/test_statistics_logging.py sees only timestamps from this run.
    rm -f "$NGINX_LOG_DIR"/stats_log_* 2>/dev/null || true
    mkdir -p "$NGINX_CACHE_DIR"
    # Drop-in compatibility fixture: releases before 2.1 kept a license token
    # at <parent of FileCachePath>/pagespeed.license. Stage a stale one so the
    # whole suite runs against an upgraded-install layout; the module must
    # ignore it (one INFO line, no behaviour change) — asserted by
    # automatic/test_no_license_apparatus.py.
    echo "stale-token-from-a-previous-release" > "$(dirname "$NGINX_CACHE_DIR")/pagespeed.license"
    mkdir -p "$NGINX_CONFIG_DIR/www"
    # NGINX temp directories (needed for proxy, fastcgi, etc.)
    mkdir -p "$NGINX_CONFIG_DIR/client_body_temp"
    mkdir -p "$NGINX_CONFIG_DIR/proxy_temp"
    mkdir -p "$NGINX_CONFIG_DIR/fastcgi_temp"
    # Also create /tmp/nginx directories (nginx default prefix)
    mkdir -p /tmp/nginx/logs
    mkdir -p /tmp/nginx/client_body_temp
    mkdir -p /tmp/nginx/proxy_temp
}

# Setup test content
setup_test_content() {
    log_info "Setting up test content..."

    local DOC_ROOT="$NGINX_CONFIG_DIR/www"

    # Copy test content
    if [ -d "$PROJECT_ROOT/install/mod_pagespeed_example" ]; then
        rm -rf "$DOC_ROOT/mod_pagespeed_example"
        cp -r --preserve=timestamps "$PROJECT_ROOT/install/mod_pagespeed_example" "$DOC_ROOT/"
    else
        log_warn "mod_pagespeed_example not found in install/"
    fi

    if [ -d "$PROJECT_ROOT/install/mod_pagespeed_test" ]; then
        rm -rf "$DOC_ROOT/mod_pagespeed_test"
        cp -r --preserve=timestamps "$PROJECT_ROOT/install/mod_pagespeed_test" "$DOC_ROOT/"
        # The purge/ and cache_flush/ trees at the document root, which the
        # tests write into (lane fixture doc_root_scratch).
        local tree
        for tree in purge cache_flush; do
            rm -rf "$DOC_ROOT/$tree"
            cp -r --preserve=timestamps "$PROJECT_ROOT/install/mod_pagespeed_test/$tree" "$DOC_ROOT/$tree"
        done
    else
        log_warn "mod_pagespeed_test not found in install/"
    fi

    if [ -d "$PROJECT_ROOT/install/do_not_modify" ]; then
        rm -rf "$DOC_ROOT/do_not_modify"
        cp -r --preserve=timestamps "$PROJECT_ROOT/install/do_not_modify" "$DOC_ROOT/"
    fi

    # Lane fixture strip_echo: a static file the server answers conditionals
    # for itself.
    mkdir -p "$DOC_ROOT/strip_tags"
    printf 'plain\n' > "$DOC_ROOT/strip_tags/plain.txt"

    # Create a simple index.html if nothing exists
    if [ ! -f "$DOC_ROOT/index.html" ]; then
        echo "<html><body><h1>PageSpeed NGINX Test Server</h1></body></html>" > "$DOC_ROOT/index.html"
    fi
}

# Generate NGINX configuration
generate_nginx_config() {
    log_info "Generating NGINX configuration..."

    local DOC_ROOT="$NGINX_CONFIG_DIR/www"
    local LOAD_MODULE_LINE=""

    if [ "$NO_MODULE" = false ]; then
        LOAD_MODULE_LINE="load_module $MODULE_PATH;"
    fi

    cat > "$NGINX_CONFIG_FILE" << EOF
# NGINX configuration for PageSpeed module testing
# Auto-generated by run_nginx_tests.sh
# Based on production ngx_pagespeed configuration

worker_processes $NGINX_WORKER_PROCESSES;
pid $NGINX_PID_FILE;
error_log $NGINX_LOG_DIR/error.log info;

$LOAD_MODULE_LINE

events {
    worker_connections 1024;
}

http {
    # Inline mime types (avoid dependency on /etc/nginx/mime.types)
    types {
        text/html                             html htm shtml;
        text/css                              css;
        text/xml                              xml;
        application/javascript                js;
        application/json                      json;
        image/gif                             gif;
        image/jpeg                            jpeg jpg;
        image/png                             png;
        image/webp                            webp;
        image/avif                            avif;
        image/svg+xml                         svg svgz;
        image/x-icon                          ico;
        application/pdf                       pdf;
        font/woff                             woff;
        font/woff2                            woff2;
    }
    default_type application/octet-stream;

    access_log $NGINX_LOG_DIR/access.log;
    log_format integrity_pins '\$pid \$http_x_lane_probe';

    # sendfile must be off for PageSpeed HTML rewriting to work.
    # With sendfile on, static file content bypasses the body filter chain.
    sendfile off;
    keepalive_timeout 65;

    # gzip configuration - PageSpeed will also handle compression
    gzip on;
    gzip_vary on;

    # Turn on gzip for all content types that should benefit from it.
    gzip_types application/ecmascript;
    gzip_types application/javascript;
    gzip_types application/json;
    gzip_types application/pdf;
    gzip_types application/postscript;
    gzip_types application/x-javascript;
    gzip_types image/svg+xml;
    gzip_types text/css;
    gzip_types text/csv;
    gzip_types text/javascript;
    gzip_types text/plain;
    gzip_types text/xml;

    gzip_http_version 1.0;

EOF

    # Add PageSpeed global configuration if module is enabled
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    # PageSpeed global settings (http level)
    # Admin paths must be set at http level for global scope
    pagespeed AdminPath /pagespeed_admin;
    pagespeed GlobalAdminPath /pagespeed_global_admin;
    pagespeed StatisticsPath /pagespeed_statistics;
    pagespeed GlobalStatisticsPath /pagespeed_global_statistics;
    pagespeed MessagesPath /ngx_pagespeed_message;
    pagespeed ConsolePath /pagespeed_console;

    # Cache configuration - using disk cache
    pagespeed FileCachePath $NGINX_CACHE_DIR;
    pagespeed CacheFlushPollIntervalSec 1;

    # Enable statistics
    pagespeed Statistics on;
    pagespeed StatisticsLogging on;
    pagespeed LogDir $NGINX_LOG_DIR;

    # Message buffer for testing
    pagespeed MessageBufferSize 100000;

    # Disable Critical Images Beacon so that lazyload_images,
    # inline_preview_images, and other beacon-dependent filters work
    # without requiring real browser beacon data (matches Apache/Envoy).
    pagespeed CriticalImagesBeaconEnabled false;
    pagespeed CriticalCssAboveTheFoldOnly off;

    # Blocking rewrites for tests that send X-PSA-Blocking-Rewrite: psatest
    # (matches the Apache lane).
    pagespeed BlockingRewriteKey psatest;

    # The tests enable non-core filters and set options per request; the
    # request_options_default location below keeps the shipped default.
    pagespeed AllowAllRequestOptions on;

    # Configure canonicalize_javascript_libraries filter (matches Apache)
    pagespeed Library 43 1o978_K0_LNE5_ystNklf http://www.modpagespeed.com/rewrite_javascript.js;

    # Script variables: enable request-time evaluation of pagespeed
    # directives whose value comes from an nginx variable
    # (test/system/nginx/test_nginx_script_variables.py).
    pagespeed ProcessScriptVariables on;

EOF
    fi

    # Native fetcher mode (opt-in): PAGESPEED_TEST_NATIVE_FETCHER=1 runs the
    # suite with NgxUrlAsyncFetcher instead of curl. CheckResolver() requires a
    # configured resolver; derive it from /etc/resolv.conf. ipv6=off because the
    # test server only listens on IPv4 and "localhost" also resolves to ::1.
    if [ "$NO_MODULE" = false ] && [ "${PAGESPEED_TEST_NATIVE_FETCHER:-0}" = "1" ]; then
        NATIVE_RESOLVER=$(awk '/^nameserver/{print $2; exit}' /etc/resolv.conf)
        cat >> "$NGINX_CONFIG_FILE" << EOF
    # Native fetcher (PAGESPEED_TEST_NATIVE_FETCHER=1)
    resolver ${NATIVE_RESOLVER:-127.0.0.1} ipv6=off;
    pagespeed UseNativeFetcher on;

EOF
    fi

    # Version-in-headers mode (opt-in): PAGESPEED_TEST_EXPOSE_VERSION=1 runs the
    # suite with ExposeVersionInHeaders on, so the PageSpeed response header
    # carries the product version instead of the generic "on".
    if [ "$NO_MODULE" = false ] && [ "${PAGESPEED_TEST_EXPOSE_VERSION:-0}" = "1" ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    # Version in headers (PAGESPEED_TEST_EXPOSE_VERSION=1)
    pagespeed ExposeVersionInHeaders on;

EOF
    fi

    # POST-echo origin for the in-place method tests: answers POST with a
    # different cacheable body than GET, so a POST recorded into the
    # in-place cache is observable from a later GET. No PageSpeed here --
    # this is the origin, not the module under test. Only emitted with the
    # module: its consumers are the inplace_methods locations below.
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$NGINX_ECHO_PORT;
        location / {
            expires 1h;
            if (\$request_method = POST) {
                return 200 "body { color: #ff0000; content: \\"post-body-marker\\"; }";
            }
            return 200 "body { color: #00ff00; content: \\"get-body-marker\\"; }";
        }
    }

EOF
    fi

    # Redirected-request origin: answers every request with an
    # X-Accel-Redirect to the file named by the X-Variant request header
    # (a by default, b, or hop: a target that is itself rewritten), carrying
    # Content-Type, Cache-Control, Set-Cookie and Content-Disposition. Only
    # emitted with the module: its consumers are the redirected_dl locations
    # below. One access log for both front server blocks: the tests that
    # count its lines must not run in parallel with other users of it.
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$NGINX_REDIRECT_ORIGIN_PORT;
        access_log $NGINX_LOG_DIR/redirect_origin.access.log;
        set \$redirect_target /mod_pagespeed_test/redirected/internal/a.css;
        if (\$http_x_variant = "b") { set \$redirect_target /mod_pagespeed_test/redirected/internal/b.css; }
        if (\$http_x_variant = "hop") { set \$redirect_target /mod_pagespeed_test/redirected/hop/a.css; }
        location /redirected_dl/ {
            types { }
            default_type "text/css; charset=utf-8";
            add_header X-Accel-Redirect \$redirect_target;
            add_header Cache-Control "public, max-age=600";
            add_header Set-Cookie "session=fromorigin";
            add_header Content-Disposition "attachment";
            return 200 "app";
        }
    }

EOF
    fi

    cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name localhost;

        root $DOC_ROOT;
        index index.html;

EOF

    # Add PageSpeed server-level config if module is enabled
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
        # Enable PageSpeed for this server
        pagespeed on;
        pagespeed RewriteLevel CoreFilters;

        # LoadFromFile probes: resources under these prefixes are loaded
        # from disk, so there is no fetched input to inherit headers from.
        pagespeed LoadFromFile "http://localhost:$NGINX_PORT/mod_pagespeed_test/filter_order_lff/" "$DOC_ROOT/mod_pagespeed_test/filter_order_lff/";
        pagespeed LoadFromFile "http://localhost:$NGINX_PORT/mod_pagespeed_test/filter_order_lff_arh/" "$DOC_ROOT/mod_pagespeed_test/filter_order_lff_arh/";

        # Ensure requests for pagespeed optimized resources go to the pagespeed
        # handler and no extraneous headers get set.
        location ~ "\.pagespeed\.([a-z]\.)?[a-z]{2}\.[^.]{10}\.[^.]+" {
            add_header "" "";
            # Disable nginx gzip for .pagespeed. resources. These resources
            # have known content length set by PageSpeed. Nginx's gzip module
            # would strip Content-Length and use chunked encoding instead.
            gzip off;
        }
        location ~ "^/pagespeed_static/" { }
        location ~ "^/ngx_pagespeed_beacon\$" { }

        # Admin and statistics endpoints
        location ~ "^/pagespeed_admin" { }
        location ~ "^/pagespeed_global_admin" { }
        location /pagespeed_statistics { }
        location /pagespeed_global_statistics { }
        location /ngx_pagespeed_message { }

        # Serve files in no_cache/ with Cache-Control: no-cache
        # Matches Apache's debug.conf.template configuration
        location ~ /no_cache/ {
            add_header Cache-Control "no-cache" always;
        }

        # Inputs a rewritten resource must not grow more cacheable than.
        # Keep in sync with test/package-test/run-nginx-tests.sh.
        location ~ /ipro/cc200p/ {
            add_header Cache-Control "private, max-age=200" always;
        }
        location ~ /ipro/cc200ns/ {
            add_header Cache-Control "no-store, max-age=200" always;
        }

        # Resources behind HTTP Basic auth (user1) are served but never
        # cached, optimized or given a shared-cache lifetime.  Matches
        # Apache's debug.conf.template auth/ block.
        location ^~ /mod_pagespeed_test/auth/ {
            auth_basic "Restricted Files";
            auth_basic_user_file $DOC_ROOT/mod_pagespeed_test/auth/passwd.conf;
        }

        # Beaconing stays off globally (so lazyload_images etc. work without
        # browser beacon data), but the prioritize_critical_images round-trip
        # test needs real beacon instrumentation on its example page. Scoped
        # stand-in for Apache's imagebeacon.example.com test vhost.
        location = /mod_pagespeed_example/prioritize_critical_images.html {
            pagespeed CriticalImagesBeaconEnabled true;
        }

        # automatic/test_rewrite_css.py::test_rewrite_css_images inlines a
        # small image into CSS; a request can only lower the threshold, so
        # the page gets it from the configuration.
        # Keep in sync with test/package-test/run-nginx-tests.sh.
        location = /mod_pagespeed_example/rewrite_css_images.html {
            pagespeed CssImageInlineMaxBytes 2048;
        }

        # system/test_request_options_default.py: the shipped default, where
        # a request may enable core filters only.
        location ^~ /mod_pagespeed_test/request_options_default/ {
            pagespeed AllowAllRequestOptions off;
        }

        # Script-variable option probe (test_nginx_script_variables.py): the
        # location enables a filter from the request's own query argument, so
        # an invalid value exercises the request-time option refusal path.
        location ^~ /mod_pagespeed_test/script_variables/ {
            pagespeed EnableFilters \$arg_filters;
        }

        # Files stored compressed (test_compressed_files.py): the coding is
        # stated by a header rule.
        location ~ "^/mod_pagespeed_test/compressed_files/.*[.]css[.]gz\$" {
            types { }
            default_type text/css;
            gzip off;
            add_header Content-Encoding gzip;
        }
        location ~ "^/mod_pagespeed_test/compressed_files/.*[.]js[.]gz\$" {
            types { }
            default_type application/javascript;
            gzip off;
            add_header Content-Encoding gzip;
        }
        location ~ "^/mod_pagespeed_test/compressed_files/(named[.]css[.]br|unnamed-br[.]css)\$" {
            types { }
            default_type text/css;
            gzip off;
            add_header Content-Encoding br;
        }
        location ~ "^/mod_pagespeed_test/compressed_files/(named[.]js[.]br|unnamed-br[.]js)\$" {
            types { }
            default_type application/javascript;
            gzip off;
            add_header Content-Encoding br;
        }
        location ~ "^/mod_pagespeed_test/compressed_files/.*[.]svg[.]br\$" {
            types { }
            default_type image/svg+xml;
            gzip off;
            add_header Content-Encoding br;
        }
        location ~ "^/mod_pagespeed_test/compressed_files/.*[.]css[.]zst\$" {
            types { }
            default_type text/css;
            gzip off;
            add_header Content-Encoding zstd;
        }
        location ~ "^/mod_pagespeed_test/compressed_files/.*[.]js[.]zst\$" {
            types { }
            default_type application/javascript;
            gzip off;
            add_header Content-Encoding zstd;
        }

        # In-place method probe: the echo origin answers POST with a
        # different cacheable body than GET. A POST must not be looked up in
        # or recorded into the in-place cache -- only proxied through.
        location ^~ /mod_pagespeed_test/inplace_methods/ {
            proxy_pass http://127.0.0.1:$NGINX_ECHO_PORT;
        }

        # Proxy-mapped method probe: URLs here are mapped to the echo origin
        # as a proxied domain, and the location also proxies to it. Only GET
        # and HEAD are answered through the module's proxy mapping; any other
        # method goes to the origin as sent, with nothing looked up or stored.
        location ^~ /mod_pagespeed_test/method_proxy/ {
            pagespeed MapProxyDomain "http://localhost:$NGINX_PORT/mod_pagespeed_test/method_proxy" "http://127.0.0.1:$NGINX_ECHO_PORT/mod_pagespeed_test/method_proxy";
            proxy_pass http://127.0.0.1:$NGINX_ECHO_PORT;
        }

        # Which worker process answers. The access log names it for each
        # request (automatic/test_integrity_pins.py). The header only does for
        # a file that is not stored: a stored file keeps the header of the
        # worker that stored it (nginx/test_nginx_integrity_pins_reload.py).
        location ^~ /mod_pagespeed_test/integrity_pins/ {
            expires 1h;
            add_header X-Server-Process \$pid;
            access_log $NGINX_LOG_DIR/integrity_pins.log integrity_pins;
        }

        # Filter-order probes. With the module in its proper chain position:
        # rewritten HTML keeps the module's own caching headers under an
        # expires directive, a .pagespeed. resource under the same location
        # keeps its one-year cache extension, and add_header applies exactly
        # once. ^~ so the generic .pagespeed. regex location above does not
        # preempt these.
        # Files that are fresh for a year (automatic/test_extend_cache.py).
        location ^~ /mod_pagespeed_test/integrity/ {
            expires 365d;
        }

        location ^~ /mod_pagespeed_test/filter_order/ {
            expires 1h;
            add_header X-Test-Order yes;
        }

        # Rewritten HTML: the module writes one Cache-Control line, and it
        # keeps the private and no-store that add_header states.  With
        # ModifyCachingHeaders off every line stays as the operator set it.
        location = /mod_pagespeed_test/filter_order_cc/no_store.html {
            add_header Cache-Control "no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/private.html {
            add_header Cache-Control "private";
        }
        location = /mod_pagespeed_test/filter_order_cc/both.html {
            add_header Cache-Control "private, no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/lines.html {
            add_header Cache-Control "private, max-age=600";
            add_header Cache-Control "no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/public.html {
            add_header Cache-Control "public, max-age=600";
        }
        location = /mod_pagespeed_test/filter_order_cc/no_store_long_html_cache.html {
            pagespeed MaxHtmlCacheTimeMs 60000;
            add_header Cache-Control "no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/keep_all.html {
            pagespeed ModifyCachingHeaders off;
            add_header Cache-Control "public, max-age=600";
            add_header Cache-Control "no-store";
        }

        # system/test_csp_nonce.py: a policy with a new nonce per response.
        location = /mod_pagespeed_test/csp_nonce.html {
            add_header Content-Security-Policy "script-src 'nonce-\$request_id'";
        }

        # The same for an application behind nginx, which sends the policy
        # itself: its header, or a <meta> tag, with a new nonce per response.
        location ^~ /mod_pagespeed_test/csp_nonce_origin/ {
            pagespeed CriticalImagesBeaconEnabled true;
            proxy_pass http://127.0.0.1:$NGINX_PLAIN_PORT/csp_nonce_origin/;
        }

        # The charset directive's decision must survive on rewritten HTML.
        location ^~ /mod_pagespeed_test/filter_order_charset/ {
            charset utf-8;
        }

        # A Vary that lists the encoding token among others: the token must
        # be stated once on a compressed response.
        location ^~ /mod_pagespeed_test/filter_order_vary/ {
            add_header Vary "Accept-Encoding, User-Agent";
        }

        # The module runs after SSI, so an <img> inside an included fragment
        # is optimized.
        location ^~ /mod_pagespeed_test/filter_order_ssi/ {
            ssi on;
        }

        # add_header on a .pagespeed. resource under LoadFromFile: ABSENT --
        # the headers filter never runs on module-generated responses and a
        # loaded-from-file input has no headers to inherit. The operator
        # lever for one is AddResourceHeader (the second location).
        location ^~ /mod_pagespeed_test/filter_order_lff/ {
            add_header X-Test-Order yes;
        }
        location ^~ /mod_pagespeed_test/filter_order_lff_arh/ {
            add_header X-Test-Order yes;
            pagespeed AddResourceHeader X-Test-Order yes;
        }

        # ModifyCachingHeaders off: the page keeps the operator's caching
        # headers, and a .pagespeed. resource keeps the module's own (the
        # long-lived ones on a hash match, the short private ones on the
        # fallback path), the same as under caching_headers_on/.
        location ^~ /mod_pagespeed_test/caching_headers_off/ {
            pagespeed ModifyCachingHeaders off;
        }
        location = /mod_pagespeed_test/caching_headers_off/index.html {
            pagespeed ModifyCachingHeaders off;
            add_header Cache-Control "private, max-age=3000";
        }
        location ^~ /mod_pagespeed_test/caching_headers_on/ { }

        # proxy_pass probe: a HEAD on a proxied location must not poison
        # the keepalive connection (the GET after it must succeed).
        location ^~ /mod_pagespeed_test/proxied/ {
            proxy_pass http://127.0.0.1:$NGINX_PLAIN_PORT/mod_pagespeed_example/;
        }

        # A rate-limited location for the keep-alive tests of resources the
        # module cannot serve. ^~ so that no regular-expression location
        # takes the request.
        location ^~ /mod_pagespeed_test/slow_link/ {
            limit_rate 12k;
        }

        # Internally redirected request probe: the origin answers with
        # X-Accel-Redirect to a variant file under the internal location.
        location ^~ /mod_pagespeed_test/redirected_dl/ {
            proxy_pass http://127.0.0.1:$NGINX_REDIRECT_ORIGIN_PORT/redirected_dl/;
        }
        location ^~ /mod_pagespeed_test/redirected/internal/ {
            internal;
        }

        # A resource reached through a rewrite is an internally redirected
        # request as well: the server answers it itself.
        location ^~ /mod_pagespeed_test/redirected_rewrite/ {
            rewrite ^/mod_pagespeed_test/redirected_rewrite/(.*)\$ /mod_pagespeed_test/redirected/\$1 last;
        }

        # The same for a target that is itself rewritten (a chain), and for a
        # try_files fallback into a named location.
        location ^~ /mod_pagespeed_test/redirected/hop/ {
            internal;
            rewrite ^/mod_pagespeed_test/redirected/hop/(.*)\$ /mod_pagespeed_test/redirected/internal/\$1 last;
        }
        location ^~ /mod_pagespeed_test/redirected_named/ {
            try_files \$uri @redirected_named;
        }
        location @redirected_named {
            root $DOC_ROOT/mod_pagespeed_test/redirected/named_root;
        }

        # A file chosen by a request header through try_files, served without
        # an internal redirect: with X-Variant: /alt the request is answered
        # from ipro/variant/alt/site.css under the client's URL.
        location = /mod_pagespeed_test/ipro/variant/site.css {
            try_files /mod_pagespeed_test/ipro/variant\$http_x_variant/site.css =404;
        }

        # A rewrite that keeps the path and gives the request another query,
        # chosen by a request header, ahead of an origin that answers from
        # the query and sends no Vary.
        location = /mod_pagespeed_test/ipro/variant/query.css {
            rewrite ^ \$uri?v=\$http_x_variant break;
            proxy_set_header Host \$host;
            proxy_pass http://127.0.0.1:$NGINX_PORT/mod_pagespeed_test/ipro/variant_echo\$is_args\$args;
        }
        location = /mod_pagespeed_test/ipro/variant_echo {
            pagespeed off;
            default_type text/css;
            add_header Cache-Control "max-age=200" always;
            set \$variant plain;
            if (\$arg_v = "q") {
                set \$variant other;
            }
            return 200 ".variant-\$variant  {  color :  #336699 ;  }\n";
        }

        # The flatten size limit is configuration only (not settable per
        # request); these locations give the flatten_css_imports tests a
        # small limit.
        # Keep in sync with test/package-test/run-nginx-tests.sh.
        location ^~ /mod_pagespeed_test/flatten_limit_tiny/ {
            pagespeed CssFlattenMaxBytes 5;
        }
        location ^~ /mod_pagespeed_test/flatten_limit_medium/ {
            pagespeed CssFlattenMaxBytes 50;
        }

        # Lane fixture option_response_headers: option response headers set
        # by the server configure the response and never reach the client.
        location = /mod_pagespeed_test/option_headers/off.html {
            add_header PageSpeed off;
        }
        location = /mod_pagespeed_test/option_headers/modpagespeed_off.html {
            add_header ModPagespeed off;
        }
        location = /mod_pagespeed_test/option_headers/on.html {
            add_header PageSpeedFilters +collapse_whitespace;
        }

        # Nested-location and if-block inheritance probe: the enclosing
        # location turns pagespeed off, and the nested regex location and
        # the if block carry no pagespeed directives of their own, so both
        # must run with the enclosing location's settings (issue #303).
        # nested/ pages are matched by the nested location, page.html by
        # the enclosing location directly; ?ps_if=1 additionally switches
        # the request into the if block's configuration.
        # A location with pagespeed settings of its own, the same as the
        # server's: a cache flush applies under it as it does at server
        # scope (nginx/test_nginx_cache.py TestCacheFlushUnderLocation).
        location ^~ /mod_pagespeed_test/location_options/ {
            pagespeed RewriteLevel CoreFilters;
        }

        location ^~ /mod_pagespeed_test/location_inherit/ {
            pagespeed off;
            location ~ ^/mod_pagespeed_test/location_inherit/nested/ { }
            if (\$arg_ps_if) { set \$ps_if_matched 1; }
        }

        # The same pages under the option-name form of off.
        location ^~ /mod_pagespeed_test/location_enable_rewriting_off/ {
            alias $DOC_ROOT/mod_pagespeed_test/location_inherit/;
            pagespeed EnableRewriting off;
        }

EOF
    fi

    cat >> "$NGINX_CONFIG_FILE" << EOF
        # Serve static files
        location / {
            try_files \$uri \$uri/ =404;
        }
    }

EOF

    # Plain origin for proxy_pass probes (no PageSpeed).
    cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$NGINX_PLAIN_PORT;
        root $DOC_ROOT;

        # system/test_csp_nonce.py: stands in for an application that makes a
        # nonce for each response. Any path below these gets the page.
        location ^~ /csp_nonce_origin/header/ {
            default_type text/html;
            add_header Content-Security-Policy "script-src 'nonce-\$request_id'";
            return 200 "<!DOCTYPE html><html><head><title>t</title></head><body><script nonce=\"\$request_id\">window.own_script=1;</script><img src=\"/mod_pagespeed_example/images/Puzzle.jpg\"></body></html>";
        }
        location ^~ /csp_nonce_origin/meta/ {
            default_type text/html;
            return 200 "<!DOCTYPE html><html><head><meta http-equiv=\"Content-Security-Policy\" content=\"script-src 'nonce-\$request_id'\"><title>t</title></head><body><script nonce=\"\$request_id\">window.own_script=1;</script><img src=\"/mod_pagespeed_example/images/Puzzle.jpg\"></body></html>";
        }
    }

EOF

    # Handler access rules: the admin-style handler paths restricted in the
    # documented form -- `location = /path` for a handler's own page, plus
    # `location ^~ /path/` for the pages below the two admin paths.
    # 127.0.0.1 is the allowed client; the tests reach this server block from
    # another loopback address to be a client that is not. The lane's main
    # server block carries no access rules and serves the same http-level
    # handler paths to any client. The two global
    # handlers hand a refused request to a named location, which makes it an
    # internally redirected request.
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$NGINX_HANDLER_ACL_PORT;
        server_name localhost;
        root $DOC_ROOT;

        pagespeed on;

        location = /pagespeed_admin { allow 127.0.0.1; deny all; }
        location ^~ /pagespeed_admin/ { allow 127.0.0.1; deny all; }
        location = /pagespeed_statistics { allow 127.0.0.1; deny all; }
        location = /pagespeed_console { allow 127.0.0.1; deny all; }
        location = /ngx_pagespeed_message { allow 127.0.0.1; deny all; }

        location = /pagespeed_global_admin {
            allow 127.0.0.1; deny all;
            error_page 403 = @handler_refused;
        }
        location ^~ /pagespeed_global_admin/ {
            allow 127.0.0.1; deny all;
            error_page 403 = @handler_refused;
        }
        location = /pagespeed_global_statistics {
            allow 127.0.0.1; deny all;
            error_page 403 = @handler_refused;
        }
        location @handler_refused { }

        # A regular-expression location elsewhere in the server block.
        location ~ "\\.(js|css)\$" { return 418; }

        location / {
            try_files \$uri \$uri/ =404;
        }
    }

EOF
    fi

    # Cache keyspaces of server blocks (system/test_site_cache_identity.py and
    # nginx/test_nginx_site_cache_identity.py):
    # name-based servers on two listeners, each with its own document root
    # holding a stylesheet only that root has.  site.example.test is served by
    # one block per listener; shared.example.test likewise, with one explicit
    # CacheFragment in both; shard-page.example.com shards to names it serves
    # itself; cdn-page.example.com maps its resources to cdn.example.com,
    # which another block serves.  The last three load their stylesheets from
    # their roots, since nothing resolves those names.  After the main server
    # block, so the statistics log name above keeps its number.
    if [ "$NO_MODULE" = false ]; then
        local site_root="$NGINX_CONFIG_DIR/site_identity" site_dir
        for site_dir in a b c; do
            mkdir -p "$site_root/$site_dir"
            printf '.site-%s-only {\n  color: #ff0000;\n}\n' "$site_dir" \
                > "$site_root/$site_dir/style.css"
        done
        printf '<html><head><link rel="stylesheet" href="style.css"></head><body><p>page</p></body></html>\n' \
            > "$site_root/a/page.html"
        printf '<html><head><base href="http://base-b.example.test/"><link rel="stylesheet" href="style.css"></head><body><p>page</p></body></html>\n' \
            > "$site_root/a/base-page.html"
        local site_common='pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed EnableFilters rewrite_css;
        pagespeed InPlaceResourceOptimization on;
        expires 1h;
        location ~ "\.pagespeed\.([a-z]\.)?[a-z]{2}\.[^.]{10}\.[^.]+" { add_header "" ""; }'
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name site.example.test www.site.example.test;
        root $site_root/a;
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_B;
        server_name site.example.test www.site.example.test;
        root $site_root/b;
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name shared.example.test;
        root $site_root/a;
        pagespeed CacheFragment site-identity-shared;
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_B;
        server_name shared.example.test;
        root $site_root/b;
        pagespeed CacheFragment site-identity-shared;
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name shard-page.example.com shard-1.example.com shard-2.example.com;
        root $site_root/a;
        pagespeed ShardDomain shard-page.example.com shard-1.example.com,shard-2.example.com;
        pagespeed LoadFromFile "http://shard-page.example.com/" "$site_root/a/";
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name cdn-page.example.com;
        root $site_root/a;
        pagespeed MapRewriteDomain cdn.example.com cdn-page.example.com;
        pagespeed LoadFromFile "http://cdn-page.example.com/" "$site_root/a/";
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name base-a.example.test;
        root $site_root/a;
        pagespeed Domain base-b.example.test;
        pagespeed LoadFromFile "http://base-b.example.test/" "$site_root/a/";
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_B;
        server_name base-b.example.test;
        root $site_root/b;
        $site_common
    }
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name cdn.example.com;
        root $site_root/c;
        pagespeed LoadFromFile "http://cdn.example.com/" "$site_root/c/";
        $site_common
    }

EOF
        # Two sites with a cache directory of their own, for
        # system/test_integrity_budget.py: the pages of integrity-many name
        # more files with a hash than one site may in a day.  That lasts for
        # two days, so each run starts without the directory.
        rm -rf "${NGINX_CACHE_DIR}_integrity"
        mkdir -p "${NGINX_CACHE_DIR}_integrity" "$site_root/integrity"
        local page
        for page in 1 2 3 4 5; do
            awk -v page="$page" 'BEGIN {
                print "<html><head>"
                for (n = 0; n < 900; ++n) {
                    printf "<link rel=\"preload\" as=\"style\" integrity=\"sha384-x\" href=\"%d-%d.css\">\n", page, n
                }
                print "</head><body><p>page</p></body></html>"
            }' > "$site_root/integrity/many$page.html"
        done
        printf '<html><head><link rel="stylesheet" integrity="sha384-x" href="style.css"></head><body><p>page</p></body></html>\n' \
            > "$site_root/integrity/named.html"
        printf '<html><head><link rel="stylesheet" crossorigin integrity="sha384-x" href="http://integrity-few.example.test/style.css"></head><body><p>page</p></body></html>\n' \
            > "$site_root/integrity/other-host.html"
        for page in style plain; do
            printf '.integrity-%s {\n  color: #ff0000;\n}\n' "$page" \
                > "$site_root/integrity/$page.css"
        done
        local integrity_name
        for integrity_name in integrity-many integrity-few; do
            cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$NGINX_SITE_PORT_A;
        server_name $integrity_name.example.test;
        root $site_root/integrity;
        pagespeed FileCachePath ${NGINX_CACHE_DIR}_integrity;
        pagespeed InPlaceCorsGuard off;
        $site_common
    }

EOF
        done
    fi

    # Lane fixture strip_echo: three servers on the main port in front of the
    # origin system/test_module_entity_tags.py starts on
    # 127.0.0.1:$NGINX_STRIP_ECHO_PORT (it records the conditionals it
    # receives). strip-chain proxies to strip-agent on this same nginx, a module
    # in front of a module.
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name strip-off.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        # system/test_proxied_answer_cut_off.py, with an origin of its own.
        pagespeed MapProxyDomain "http://strip-off.example.com:$NGINX_PORT/cut_off" "http://127.0.0.1:$NGINX_STRIP_ECHO_PORT/cut_off";

        location /strip_echo/ {
            proxy_pass http://127.0.0.1:$NGINX_STRIP_ECHO_PORT/;
        }
    }

    server {
        listen $NGINX_PORT;
        server_name strip-agent.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel CoreFilters;
        pagespeed AgentOptimize on;
        pagespeed DaemonHtmlCache serve-variants;

        location /strip_echo/ {
            proxy_pass http://127.0.0.1:$NGINX_STRIP_ECHO_PORT/;
        }
    }

    # A request nginx fails before its phases run (400: no Host) and sends
    # through error_page to a named location skips POST_READ.
    server {
        listen $NGINX_STRIP_ERROR_PORT default_server;
        server_name strip-error.example.com;

        error_page 400 = @strip_echo_named;
        location @strip_echo_named {
            proxy_pass http://127.0.0.1:$NGINX_STRIP_ECHO_PORT;
        }
    }

    server {
        listen $NGINX_PORT;
        server_name strip-chain.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;

        location /strip_echo/ {
            proxy_pass http://127.0.0.1:$NGINX_PORT;
            proxy_set_header Host strip-agent.example.com;
        }
    }

EOF
    fi

    # Lane fixture self_fetch_access: the self-fetch-access.example.com server
    # system/test_self_fetch_access.py talks to, on the main port. The location
    # install/mod_pagespeed_test/self_fetch_access/local_only/ admits local
    # clients only, the shape of an operator's address rule.
    if [ "$NO_MODULE" = false ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name self-fetch-access.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel CoreFilters;

        location ^~ /mod_pagespeed_test/self_fetch_access/local_only/ {
            allow 127.0.0.1;
            allow ::1;
            deny all;
        }
    }

EOF
    fi

    # Lane fixtures rule_packs and rule_pack_log: the name-based servers
    # system/test_rule_packs.py talks to, on the main port (server_name picks
    # the block; the main block above stays the default server). The rule_packs
    # filter is on by name with the pack under
    # install/mod_pagespeed_test/rule_packs/, and no other filter runs. The pack
    # lists the first two hosts; the third is not in it. The decision log goes to
    # LogDir (generate_nginx_config above), in packs/<pack id>/.
    # daemon-html-default.example.com sets no DaemonHtmlCache (the default,
    # off) and daemon-html-nolib.example.com sets neither the mode nor the
    # optimizer, so it has no library: both must stay quiet.
    # daemon-html-nocount.example.com is nolib with AgentClassCounters off,
    # daemon-html-psoff.example.com nolib with pagespeed off
    # (system/test_agent_class_counters.py).
    if [ -n "$DAEMON_READY" ]; then
        local html_host html_mode html_daemon html_on
        for html_host in daemon-html-off.example.com:off daemon-html-report.example.com:report-only daemon-html-variants.example.com:serve-variants daemon-html-default.example.com:default daemon-html-nolib.example.com:nolib daemon-html-nocount.example.com:nocount daemon-html-psoff.example.com:psoff; do
            html_mode=""
            html_on="on"
            html_daemon="        pagespeed DaemonSocketPath $DAEMON_SOCKET;
        pagespeed DaemonVolumePath $DAEMON_VOLUME;"
            case "${html_host##*:}" in
                default) ;;
                nolib) html_daemon="" ;;
                nocount) html_daemon=""; html_mode="        pagespeed AgentClassCounters off;" ;;
                psoff) html_daemon=""; html_on="off" ;;
                *) html_mode="        pagespeed DaemonHtmlCache ${html_host##*:};" ;;
            esac
            cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name ${html_host%%:*};
        root $DOC_ROOT;

        pagespeed $html_on;
        pagespeed RewriteLevel CoreFilters;
$html_mode
$html_daemon

        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
        location /pagespeed_global_statistics { }
        # An upstream's 404 HTML page, which nginx passes on as it came.
        location = /daemon_html/upstream404.html {
            proxy_pass http://127.0.0.1:$NGINX_PORT/daemon_html/absent.html;
            proxy_set_header Host daemon-html-off.example.com;
        }
        location = /daemon_html/expires.html { expires 600s; }
        location = /daemon_html/addheader.html { add_header X-Lane-Added 1; }
        location = /daemon_html/private.html { add_header Cache-Control "private, no-store"; }
        location = /daemon_html/setcookie.html { add_header Set-Cookie "lane=1"; }
        location = /daemon_html/varycookie.html { add_header Vary Cookie; }
    }

EOF
        done
    fi

    if [ "$NO_MODULE" = false ]; then
        local pack_host pack_mode
        for pack_host in rulepacks.example.com:enforce rulepacks-report.example.com:report rulepacks-unlisted.example.com:enforce; do
            pack_mode="${pack_host##*:}"
            pack_host="${pack_host%%:*}"
            cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name $pack_host;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed EnableFilters rule_packs;
        pagespeed RulePackFile $DOC_ROOT/mod_pagespeed_test/rule_packs/pack.json;
        pagespeed RulePackMode $pack_mode;
$(if [ "$pack_host" = rulepacks.example.com ]; then daemon_directives; fi)

        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
        location / {
            try_files \$uri \$uri/ =404;
        }
    }

EOF
        done

        # Lane fixture daemon_arm: a plain server with in-place optimization
        # handed to the optimizer worker (no rule packs), next to the
        # rulepacks.example.com one above.
        if [ -n "$DAEMON_READY" ]; then
            cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name daemon.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed InPlaceResourceOptimization on;
$(daemon_directives)

        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
        location / {
            try_files \$uri \$uri/ =404;
        }
    }

    # Lane fixture daemon_arm, stored encodings
    # (nginx/test_nginx_daemon_stored_encodings.py): the stored gzip and
    # brotli copies are served, and the files the test writes under
    # /daemon_encodings/ are fresh for a few seconds only, so a changed file
    # is fetched again soon. nginx compresses nothing itself here, so a coded
    # response is a stored copy.
    server {
        listen $NGINX_PORT;
        server_name daemon-encodings.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed InPlaceResourceOptimization on;
$(daemon_directives)
        pagespeed DaemonServeStoredEncodings on;
        gzip off;

        location ^~ /daemon_encodings/ {
            expires 10s;
        }
        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
    }

    # Lane fixture daemon_arm, origin caching headers: an application origin
    # (each image with its own Cache-Control) proxied by a server that sets
    # its own caching headers for browsers
    # (nginx/test_nginx_daemon_origin_caching.py).
    server {
        listen $NGINX_PORT;
        server_name daemon-origin-src.example.com;
        root $NGINX_CONFIG_DIR/www;
        pagespeed off;
        location = /daemon_origin/private.jpg {
            alias $NGINX_CONFIG_DIR/www/daemon_lane/lane.jpg;
            add_header Cache-Control "private, max-age=600";
        }
        location = /daemon_origin/nostore.jpg {
            alias $NGINX_CONFIG_DIR/www/daemon_lane/lane.jpg;
            add_header Cache-Control "no-store";
        }
        location = /daemon_origin/public.jpg {
            alias $NGINX_CONFIG_DIR/www/daemon_lane/lane.jpg;
            add_header Cache-Control "public, max-age=600";
        }
        location = /daemon_origin/short.jpg {
            alias $NGINX_CONFIG_DIR/www/daemon_lane/lane.jpg;
            add_header Cache-Control "public, max-age=15";
        }
    }
    server {
        listen $NGINX_PORT;
        server_name daemon-origin.example.com;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed InPlaceResourceOptimization on;
        pagespeed DaemonHtmlCache off;
        pagespeed DaemonSocketPath $DAEMON_SOCKET;
        pagespeed DaemonVolumePath $DAEMON_VOLUME;

        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
        location /daemon_origin/ {
            proxy_pass http://127.0.0.1:$NGINX_PORT;
            proxy_set_header Host daemon-origin-src.example.com;
            expires 1h;
        }
    }

EOF
            # Lane fixture daemon_arm, nginx/test_nginx_daemon_site.py: one
            # server block on each of two listeners, each the only block
            # there, in front of the one worker.  Each document root holds
            # stylesheets with a rule only that root has; /loc/ in the first
            # block sets a location-level CacheFragment, /nt/ and
            # /nt_optimized/ answer with Cache-Control: no-transform.
            local daemon_site_dir
            for daemon_site_dir in a b; do
                local daemon_site_port=$NGINX_DAEMON_SITE_PORT_A
                [ "$daemon_site_dir" = b ] && daemon_site_port=$NGINX_DAEMON_SITE_PORT_B
                cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen 127.0.0.1:$daemon_site_port;
        server_name daemon-$daemon_site_dir.example.test;
        root $NGINX_CONFIG_DIR/www/daemon_site/$daemon_site_dir;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed InPlaceResourceOptimization on;
        pagespeed DaemonHtmlCache off;
        pagespeed DaemonSocketPath $DAEMON_SOCKET;
        pagespeed DaemonVolumePath $DAEMON_VOLUME;
        expires 1h;

        location ^~ /loc/ {
            pagespeed CacheFragment daemon-site-location;
            expires 1h;
        }
        location ^~ /nt/ {
            expires off;
            add_header Cache-Control "max-age=3600, no-transform";
        }
        location ^~ /nt_optimized/ {
            pagespeed DisableRewriteOnNoTransform off;
            expires off;
            add_header Cache-Control "max-age=3600, no-transform";
        }
        location /pagespeed_statistics { }
    }

EOF
            done

            # Lane fixture daemon_arm, nginx/test_nginx_daemon_purge_reach.py:
            # admin purges reach the optimizer's copies of files. Every server
            # proxies to the origin the test starts, so the test sets the
            # bytes, the delay and the caching headers. Their access log names
            # the server process that answered each request the test marks
            # with X-Lane-Probe (a header the servers added themselves would
            # keep the file out of the optimizer's cache).
            # daemon-purge.example.com keeps the HTML cache off and
            # daemon-purge-variants.example.com serves variants, both on the
            # main port; the purge listener has a default server and a
            # wildcard server.
            # nginx/test_nginx_daemon_same_origin.py uses the purge listener's
            # default server, over HTTP/2 too where nginx has the "http2"
            # directive (1.25.1).
            local purge_server purge_port purge_name purge_mode purge_default purge_http2
            cat >> "$NGINX_CONFIG_FILE" << EOF
    log_format daemon_purge '\$pid \$http_x_lane_probe';

EOF
            for purge_server in "$NGINX_PORT daemon-purge.example.com off" \
                "$NGINX_PORT daemon-purge-variants.example.com serve-variants" \
                "$NGINX_DAEMON_PURGE_PORT _ off default_server" \
                "$NGINX_DAEMON_PURGE_PORT *.daemon-purge-wild.example.test off"; do
                read -r purge_port purge_name purge_mode purge_default <<< "$purge_server"
                purge_http2=""
                [ -n "$purge_default" ] && nginx_has_http2_directive && purge_http2="http2 on;"
                cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $purge_port $purge_default;
        $purge_http2
        server_name $purge_name;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed InPlaceResourceOptimization on;
        pagespeed EnableCachePurge on;
        pagespeed DaemonHtmlCache $purge_mode;
        pagespeed DaemonSocketPath $DAEMON_SOCKET;
        pagespeed DaemonVolumePath $DAEMON_VOLUME;
        access_log $NGINX_LOG_DIR/daemon_purge.log daemon_purge;

        location ~ "^/pagespeed_admin" { }
        location ~ "^/pagespeed_global_admin" { }
        location /pagespeed_statistics { }
        location / {
            proxy_pass http://127.0.0.1:$NGINX_DAEMON_PURGE_ORIGIN_PORT;
            proxy_set_header Host \$host;
            expires 1h;
        }
    }

EOF
            done
        fi

        # Lane fixture rule_pack_signing: RulePackRequireSigned on with the
        # throwaway public key the signed pack was signed with (only the public
        # half is in the repo). rulepacks-signed serves the signed pack and must
        # use it; rulepacks-require serves the unsigned pack and must refuse it.
        local sign_key="kmWxckbPeJHh+oHxLYsRIzee4Dtzao80H2kyiYR7NdU="
        local sign_host sign_pack
        for sign_host in rulepacks-signed.example.com:signed/pack.json rulepacks-require.example.com:pack.json; do
            sign_pack="${sign_host##*:}"
            sign_host="${sign_host%%:*}"
            cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name $sign_host;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed EnableFilters rule_packs;
        pagespeed RulePackFile $DOC_ROOT/mod_pagespeed_test/rule_packs/$sign_pack;
        pagespeed RulePackMode enforce;
        pagespeed RulePackTrustKey test-publisher $sign_key;
        pagespeed RulePackRequireSigned on;

        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
        location / {
            try_files \$uri \$uri/ =404;
        }
    }

EOF
        done

        # Lane fixture rule_pack_multi: two pack files on one server (the first
        # pack owns a kind both have), and a server whose second file has the
        # id of the first (refused; the first pack still acts).
        local multi_host multi_second
        for multi_host in rulepacks-multi.example.com:b rulepacks-multi-dup.example.com:dup; do
            multi_second="${multi_host##*:}"
            multi_host="${multi_host%%:*}"
            cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_PORT;
        server_name $multi_host;
        root $DOC_ROOT;

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed EnableFilters rule_packs;
        pagespeed RulePackFile $DOC_ROOT/mod_pagespeed_test/rule_packs/multi/a.json;
        pagespeed RulePackFile $DOC_ROOT/mod_pagespeed_test/rule_packs/multi/$multi_second.json;
        pagespeed RulePackMode enforce;

        location ~ "^/pagespeed_admin" { }
        location /pagespeed_statistics { }
        location / {
            try_files \$uri \$uri/ =404;
        }
    }

EOF
        done
    fi

    # Add HTTPS server block if TLS certs are available
    if [ -f "$TLS_CERT_FILE" ] && [ -f "$TLS_KEY_FILE" ]; then
        cat >> "$NGINX_CONFIG_FILE" << EOF
    server {
        listen $NGINX_HTTPS_PORT ssl;
        server_name localhost;

        ssl_certificate $TLS_CERT_FILE;
        ssl_certificate_key $TLS_KEY_FILE;

        root $DOC_ROOT;
        index index.html;

EOF

        # Add PageSpeed server-level config for HTTPS if module is enabled
        if [ "$NO_MODULE" = false ]; then
            cat >> "$NGINX_CONFIG_FILE" << EOF
        # Enable PageSpeed for this server
        pagespeed on;
        pagespeed RewriteLevel CoreFilters;

        # Allow fetching HTTPS resources with self-signed certificates.
        # Required for CSS combination over HTTPS in test environments.
        pagespeed FetchHttps enable,allow_self_signed;

        # LoadFromFile probes (mirror of the HTTP block).
        pagespeed LoadFromFile "https://localhost:$NGINX_HTTPS_PORT/mod_pagespeed_test/filter_order_lff/" "$DOC_ROOT/mod_pagespeed_test/filter_order_lff/";
        pagespeed LoadFromFile "https://localhost:$NGINX_HTTPS_PORT/mod_pagespeed_test/filter_order_lff_arh/" "$DOC_ROOT/mod_pagespeed_test/filter_order_lff_arh/";

        # Ensure requests for pagespeed optimized resources go to the pagespeed
        # handler and no extraneous headers get set.
        location ~ "\.pagespeed\.([a-z]\.)?[a-z]{2}\.[^.]{10}\.[^.]+" {
            add_header "" "";
            gzip off;
        }
        location ~ "^/pagespeed_static/" { }
        location ~ "^/ngx_pagespeed_beacon\$" { }

        # Admin and statistics endpoints
        location ~ "^/pagespeed_admin" { }
        location ~ "^/pagespeed_global_admin" { }
        location /pagespeed_statistics { }
        location /pagespeed_global_statistics { }

        # Serve files in no_cache/ with Cache-Control: no-cache
        location ~ /no_cache/ {
            add_header Cache-Control "no-cache" always;
        }

        # In-place method probe (mirror of the HTTP block): the echo origin
        # answers POST with a different cacheable body than GET.
        location ^~ /mod_pagespeed_test/inplace_methods/ {
            proxy_pass http://127.0.0.1:$NGINX_ECHO_PORT;
        }

        # Filter-order probes (mirror of the HTTP block): rewritten HTML
        # keeps the module's caching headers under expires, a .pagespeed.
        # resource keeps its one-year extension, add_header applies once.
        location ^~ /mod_pagespeed_test/filter_order/ {
            expires 1h;
            add_header X-Test-Order yes;
        }

        # Rewritten HTML: the module writes one Cache-Control line, and it
        # keeps the private and no-store that add_header states.  With
        # ModifyCachingHeaders off every line stays as the operator set it.
        location = /mod_pagespeed_test/filter_order_cc/no_store.html {
            add_header Cache-Control "no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/private.html {
            add_header Cache-Control "private";
        }
        location = /mod_pagespeed_test/filter_order_cc/both.html {
            add_header Cache-Control "private, no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/lines.html {
            add_header Cache-Control "private, max-age=600";
            add_header Cache-Control "no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/public.html {
            add_header Cache-Control "public, max-age=600";
        }
        location = /mod_pagespeed_test/filter_order_cc/no_store_long_html_cache.html {
            pagespeed MaxHtmlCacheTimeMs 60000;
            add_header Cache-Control "no-store";
        }
        location = /mod_pagespeed_test/filter_order_cc/keep_all.html {
            pagespeed ModifyCachingHeaders off;
            add_header Cache-Control "public, max-age=600";
            add_header Cache-Control "no-store";
        }

        # system/test_csp_nonce.py: a policy with a new nonce per response.
        location = /mod_pagespeed_test/csp_nonce.html {
            add_header Content-Security-Policy "script-src 'nonce-\$request_id'";
        }

        # The same for an application behind nginx, which sends the policy
        # itself: its header, or a <meta> tag, with a new nonce per response.
        location ^~ /mod_pagespeed_test/csp_nonce_origin/ {
            pagespeed CriticalImagesBeaconEnabled true;
            proxy_pass http://127.0.0.1:$NGINX_PLAIN_PORT/csp_nonce_origin/;
        }

        # The charset directive's decision must survive on rewritten HTML.
        location ^~ /mod_pagespeed_test/filter_order_charset/ {
            charset utf-8;
        }

        # A Vary that lists the encoding token among others: the token must
        # be stated once on a compressed response.
        location ^~ /mod_pagespeed_test/filter_order_vary/ {
            add_header Vary "Accept-Encoding, User-Agent";
        }

        # The module runs after SSI, so an <img> inside an included fragment
        # is optimized.
        location ^~ /mod_pagespeed_test/filter_order_ssi/ {
            ssi on;
        }

        # add_header on a .pagespeed. resource under LoadFromFile (mirror of
        # the HTTP block): ABSENT unless supplied by AddResourceHeader.
        location ^~ /mod_pagespeed_test/filter_order_lff/ {
            add_header X-Test-Order yes;
        }
        location ^~ /mod_pagespeed_test/filter_order_lff_arh/ {
            add_header X-Test-Order yes;
            pagespeed AddResourceHeader X-Test-Order yes;
        }

        # ModifyCachingHeaders off (mirror of the HTTP block).
        location ^~ /mod_pagespeed_test/caching_headers_off/ {
            pagespeed ModifyCachingHeaders off;
        }
        location = /mod_pagespeed_test/caching_headers_off/index.html {
            pagespeed ModifyCachingHeaders off;
            add_header Cache-Control "private, max-age=3000";
        }
        location ^~ /mod_pagespeed_test/caching_headers_on/ { }

        # proxy_pass probe (mirror of the HTTP block).
        location ^~ /mod_pagespeed_test/proxied/ {
            proxy_pass http://127.0.0.1:$NGINX_PLAIN_PORT/mod_pagespeed_example/;
        }

        # Internally redirected request probe (mirror of the HTTP block).
        location ^~ /mod_pagespeed_test/redirected_dl/ {
            proxy_pass http://127.0.0.1:$NGINX_REDIRECT_ORIGIN_PORT/redirected_dl/;
        }
        location ^~ /mod_pagespeed_test/redirected/internal/ {
            internal;
        }

        # A resource reached through a rewrite is an internally redirected
        # request as well: the server answers it itself.
        location ^~ /mod_pagespeed_test/redirected_rewrite/ {
            rewrite ^/mod_pagespeed_test/redirected_rewrite/(.*)\$ /mod_pagespeed_test/redirected/\$1 last;
        }

        # The same for a target that is itself rewritten (a chain), and for a
        # try_files fallback into a named location.
        location ^~ /mod_pagespeed_test/redirected/hop/ {
            internal;
            rewrite ^/mod_pagespeed_test/redirected/hop/(.*)\$ /mod_pagespeed_test/redirected/internal/\$1 last;
        }
        location ^~ /mod_pagespeed_test/redirected_named/ {
            try_files \$uri @redirected_named;
        }
        location @redirected_named {
            root $DOC_ROOT/mod_pagespeed_test/redirected/named_root;
        }

EOF
        fi

        cat >> "$NGINX_CONFIG_FILE" << EOF
        # Serve static files
        location / {
            try_files \$uri \$uri/ =404;
        }
    }

EOF
    fi

    if [ -n "$SECONDARY_READY" ]; then
        write_secondary_servers
    fi

    # Close the http block
    cat >> "$NGINX_CONFIG_FILE" << EOF
}
EOF

    log_info "Configuration written to $NGINX_CONFIG_FILE"
}

# Start NGINX
start_nginx() {
    log_info "Starting NGINX..."

    # Stop if running
    stop_nginx_process

    # Test configuration
    # Use -p to set prefix (for temp dirs) and -e for initial error log
    if ! "$NGINX_BINARY" -t -p "$NGINX_CONFIG_DIR" -e "$NGINX_LOG_DIR/error.log" -c "$NGINX_CONFIG_FILE" 2>&1; then
        log_error "NGINX configuration test failed"
        return 1
    fi

    # Start NGINX
    if ! "$NGINX_BINARY" -p "$NGINX_CONFIG_DIR" -e "$NGINX_LOG_DIR/error.log" -c "$NGINX_CONFIG_FILE" 2>&1; then
        log_error "Failed to start NGINX"
        log_info "Checking error log..."
        tail -30 "$NGINX_LOG_DIR/error.log" 2>/dev/null || true
        return 1
    fi

    # Wait for NGINX to start
    log_info "Waiting for NGINX to be ready..."
    local max_wait=30
    local waited=0
    while [ $waited -lt $max_wait ]; do
        sleep 1
        waited=$((waited + 1))

        # Check if NGINX is responding
        if curl -s --max-time 2 "http://localhost:$NGINX_PORT/" > /dev/null 2>&1; then
            log_info "NGINX is responding after ${waited}s"
            break
        fi
    done

    if [ $waited -ge $max_wait ]; then
        log_warn "NGINX may not be fully ready after ${max_wait}s"
    fi

    # Check for PageSpeed header if module is loaded
    if [ "$NO_MODULE" = false ]; then
        if curl -sI "http://localhost:$NGINX_PORT/mod_pagespeed_example/" 2>/dev/null | grep -qi "X-Page-Speed"; then
            log_info "PageSpeed module is working!"
        else
            log_warn "PageSpeed header not found (module may need warm-up)"
        fi
    fi

    log_info "NGINX is running:"
    log_info "  HTTP:  http://localhost:$NGINX_PORT"
    if [ -f "$TLS_CERT_FILE" ] && [ -f "$TLS_KEY_FILE" ]; then
        log_info "  HTTPS: https://localhost:$NGINX_HTTPS_PORT"
    fi
    if [ "$NO_MODULE" = false ]; then
        log_info "  Admin: http://localhost:$NGINX_PORT/pagespeed_admin"
        log_info "  Stats: http://localhost:$NGINX_PORT/pagespeed_statistics"
    fi
    log_info "  Config: $NGINX_CONFIG_FILE"
    log_info "  Logs: $NGINX_LOG_DIR"
}

# Stop NGINX process
stop_nginx_process() {
    if [ -f "$NGINX_PID_FILE" ]; then
        local pid=$(cat "$NGINX_PID_FILE")
        if kill -0 "$pid" 2>/dev/null; then
            log_info "Stopping NGINX (PID: $pid)..."
            kill -QUIT "$pid" 2>/dev/null || true
            sleep 1
            # Force kill if still running
            if kill -0 "$pid" 2>/dev/null; then
                kill -9 "$pid" 2>/dev/null || true
            fi
        fi
        rm -f "$NGINX_PID_FILE"
    fi

    # Also kill any remaining nginx processes for our config (fallback)
    local remaining_pids
    remaining_pids=$(pgrep -f "nginx.*$NGINX_CONFIG_FILE" 2>/dev/null || true)
    if [ -n "$remaining_pids" ]; then
        log_info "Cleaning up remaining NGINX processes..."
        pkill -f "nginx.*$NGINX_CONFIG_FILE" 2>/dev/null || true
        sleep 1
    fi
}

# Stop NGINX
stop_nginx() {
    stop_nginx_process
    log_info "NGINX stopped"
}

# Lane fixture "daemon_arm": build (once per pinned commit) the optimizer
# worker and its client library. Failing to provide it is not an error for the
# rest of the suite: the cases that need it skip with the standard reason.
build_daemon_worker() {
    optimizer_lane_build "$NGINX_CONFIG_DIR/daemon_build.log" || return 1
    optimizer_lane_report_abi || return 1
}

# The lane could not be provided: an error in require mode, a skip otherwise.
daemon_unavailable() {
    if [ "$DAEMON_LANE" = "require" ]; then
        log_error "$1 (PAGESPEED_DAEMON_LANE=require)"
        exit 1
    fi
    log_warn "$1; daemon_arm lane not provided"
}

stop_daemon_worker() {
    local pid=""
    if [ -f "$DAEMON_PID" ]; then
        pid="$(cat "$DAEMON_PID")"
        # Only a process that is still this lane's worker (the number may have
        # been reused since); never signal by pattern.
        if [ -n "$pid" ] && tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null | grep -q "factory_worker"; then
            kill -TERM "$pid" 2>/dev/null || true
            local i
            for i in $(seq 1 100); do
                [ -d "/proc/$pid" ] || break
                sleep 0.1
            done
            [ -d "/proc/$pid" ] && kill -KILL "$pid" 2>/dev/null || true
        fi
        rm -f "$DAEMON_PID"
    fi
    rm -rf "$DAEMON_STATE_DIR"
}

start_daemon_worker() {
    case "$DAEMON_LANE" in
        0)
            log_info "daemon_arm lane disabled (PAGESPEED_DAEMON_LANE=0)"
            return 0
            ;;
        1|require) ;;
        *) log_error "PAGESPEED_DAEMON_LANE must be 0, 1 or require"; exit 1 ;;
    esac
    mkdir -p "$NGINX_CONFIG_DIR"
    if ! build_daemon_worker; then
        daemon_unavailable "cannot build the optimizer worker"
        return 0
    fi
    stop_daemon_worker
    mkdir -p "$DAEMON_CACHE_ROOT"
    # The worker runs as the user that runs nginx, so the volume it authors is
    # readable and writable by the nginx workers.
    nohup "$DAEMON_ARTIFACT_DIR/factory_worker" \
        --cache-dir "$DAEMON_CACHE_ROOT" --socket "$DAEMON_SOCKET" \
        --cache-size 536870912 --log-level info \
        --api-port "$NGINX_DAEMON_API_PORT" --api-no-auth \
        > "$DAEMON_LOG" 2>&1 &
    echo $! > "$DAEMON_PID"
    # The same start, as a script the site tests run to restart the worker:
    # it stops only the process the pid file names, and only while that is
    # still this lane's worker.
    cat > "$DAEMON_RESTART" << EOF
#!/bin/bash
set -u
pid="\$(cat "$DAEMON_PID" 2>/dev/null)"
if [ -n "\$pid" ] && tr '\\0' ' ' < "/proc/\$pid/cmdline" 2>/dev/null | grep -q factory_worker; then
    kill -TERM "\$pid"
    for i in \$(seq 1 100); do [ -d "/proc/\$pid" ] || break; sleep 0.1; done
    [ -d "/proc/\$pid" ] && kill -KILL "\$pid"
fi
rm -f "$DAEMON_SOCKET"
nohup "$DAEMON_ARTIFACT_DIR/factory_worker" \\
    --cache-dir "$DAEMON_CACHE_ROOT" --socket "$DAEMON_SOCKET" \\
    --cache-size 536870912 --log-level info \\
    --api-port "$NGINX_DAEMON_API_PORT" --api-no-auth \\
    >> "$DAEMON_LOG" 2>&1 < /dev/null &
echo \$! > "$DAEMON_PID"
for i in \$(seq 1 100); do [ -S "$DAEMON_SOCKET" ] && exit 0; sleep 0.2; done
echo "the optimizer worker did not open its socket again" >&2
exit 1
EOF
    chmod +x "$DAEMON_RESTART"
    local i
    for i in $(seq 1 100); do
        # The module reads the volume size the worker publishes while it
        # starts, so wait for that as well as for the socket.
        if [ -S "$DAEMON_SOCKET" ] && [ -n "$(find "$DAEMON_STATE_DIR" -name pagespeed-shared.conf 2>/dev/null)" ]; then
            break
        fi
        sleep 0.2
    done
    if [ ! -S "$DAEMON_SOCKET" ]; then
        tail -20 "$DAEMON_LOG" 2>/dev/null || true
        stop_daemon_worker
        daemon_unavailable "the optimizer worker did not open its socket"
        return 0
    fi
    # The module binds the client library by its bare name, through the loader.
    export LD_LIBRARY_PATH="$DAEMON_ARTIFACT_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    log_info "Optimizer worker is listening on $DAEMON_SOCKET"
    DAEMON_READY=1
}

# Lane fixture "daemon_arm": the content the daemon cases fetch. It lives
# outside /mod_pagespeed_test, whose responses carry an extra header the
# daemon cannot reproduce on a stored copy.
# Lane fixture "daemon_html_report": the pages test_daemon_html_report.py fetches.
write_daemon_html_content() {
    local dir="$1" sudo_cmd="$2" name
    $sudo_cmd mkdir -p "$dir"
    for name in plain cookie query secret expires addheader private setcookie varycookie; do
        printf '<!doctype html><html><head><title>%s</title></head><body><p>%s</p></body></html>\n' "$name" "$name" \
            | $sudo_cmd tee "$dir/$name.html" > /dev/null
    done
    printf '<!doctype html><html><head><meta name="csrf-token" content="value"><title>p</title></head><body></body></html>\n' \
        | $sudo_cmd tee "$dir/personal.html" > /dev/null
    {
        printf '<!doctype html><html><head><title>l</title></head><body>\n'
        head -c 70000 /dev/zero | tr '\0' 'x'
        printf '\n<meta name="csrf-token" content="past the window"></body></html>\n'
    } | $sudo_cmd tee "$dir/large.html" > /dev/null
}

# Whether this nginx is built with HTTP/2 and has the "http2" directive.
nginx_has_http2_directive() {
    local build version
    build="$("$NGINX_BINARY" -V 2>&1)"
    [[ "$build" == *--with-http_v2_module* ]] || return 1
    version="$(sed -n 's/^nginx version: [^/]*\/\([0-9.]*\).*/\1/p' <<< "$build")"
    [ "$(printf '%s\n' 1.25.1 "$version" | sort -V | head -1)" = 1.25.1 ]
}

write_daemon_content() {
    write_daemon_html_content "$NGINX_CONFIG_DIR/www/daemon_html" ""
    local dir="$NGINX_CONFIG_DIR/www/daemon_lane"
    rm -rf "$dir"
    mkdir -p "$dir"
    printf 'body {\n  background: lightblue;\n}\n\n.lane { color: red; }\n' > "$dir/lane.css"
    # system/test_rule_packs.py TestDaemonQueryParamsAreNotRecorded; used by no
    # other case.
    printf '.query-record-lane { color: #0a0b0c; }\n' > "$dir/query-record.css"
    # Repetitive so the compressor has something to compress.
    printf '%s\n' \
        '/* Repetitive so the compressor has something to compress. */' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        '.deflate-lane { color: #13579b; padding: 0 1px 2px 3px; }' \
        > "$dir/deflate.css"
    # Shipped compressed by the origin itself; gzip -n keeps it byte-identical.
    printf '.precompressed { color: #2468ac; padding: 1px 2px 3px; }\n' | gzip -n > "$dir/precompressed.css.gz"
    # Stored as brotli and zstd; the bytes are literal, as the lane has
    # neither compressor.
    echo 'H0sE6C0OzPOTB2mE7lyedbAGUXDZWTF9KTOz1zRjcHjSBicMNuA00kF0XwfhReW2GVJikqXtdjqRAe0L0tCf3wA=' | base64 -d > "$dir/header-rule-br.css"
    cp "$dir/header-rule-br.css" "$dir/header-rule.css.br"
    echo 'KLUv/QRo9QEAcgMNEpA9BgP1lMgSM6PEHn4Z6yuYAWB/ZWuebXm25ApS6RyzX40ldEq4unXWdv038RX3OfbiCAEAJ4H+FRRJFy3/' | base64 -d > "$dir/header-rule-zstd.css"
    printf '<!doctype html>\n<html><head><title>lane</title></head>\n<body>\n<!-- lane-comment -->\n<p>daemon lane page</p>\n</body></html>\n' > "$dir/lane.html"
    # The photo the image cases fetch: wider than a phone, so the worker has a
    # device class to size it for, and small enough to optimize quickly.
    cp "$PROJECT_ROOT/install/mod_pagespeed_example/images/Puzzle.jpg" "$dir/lane.jpg"
    # nginx/test_nginx_daemon_image_variants.py: copies of the photo, one
    # fresh name per attempt.
    local n
    for n in 1 2 3 4 5; do
        cp "$dir/lane.jpg" "$dir/lane-$n.jpg"
    done
    # nginx/test_nginx_daemon_site.py: each root's stylesheets carry a rule
    # only that root has.
    local site name
    for site in a b; do
        rm -rf "$NGINX_CONFIG_DIR/www/daemon_site/$site"
        mkdir -p "$NGINX_CONFIG_DIR/www/daemon_site/$site/loc" "$NGINX_CONFIG_DIR/www/daemon_site/$site/nt" \
            "$NGINX_CONFIG_DIR/www/daemon_site/$site/nt_optimized"
        for name in named.css port.css restart.css after.css plain.css loc/plain.css \
            control.css origin.css nt/plain.css nt_optimized/plain.css pinned.css; do
            printf '.daemon-site-%s-only {\n  color: #ff0000;\n}\n' "$site" \
                > "$NGINX_CONFIG_DIR/www/daemon_site/$site/$name"
        done
        echo '<html><head><link rel="stylesheet" href="pinned.css" integrity="sha384-x"></head></html>' \
            > "$NGINX_CONFIG_DIR/www/daemon_site/$site/pinned.html"
    done
}

# The daemon directives of a server block: nothing where the worker is not up.
# These blocks are not HTML cache tests, so the HTML cache is off (also its
# default), so they never share the decision log and its line budget with the
# daemon_html_report and conformance lanes.
# The daemon serves a stored copy only while the origin's own freshness says it
# is fresh, and a static file freshly written by the lane has none, so state it
# for the stylesheets.
daemon_directives() {
    [ -n "$DAEMON_READY" ] || return 0
    cat << EOF
        pagespeed DaemonHtmlCache off;
        pagespeed DaemonSocketPath $DAEMON_SOCKET;
        pagespeed DaemonVolumePath $DAEMON_VOLUME;
        location ~ "^/daemon_lane/header-rule(-br\\.css|\\.css\\.br)\$" {
            types { }
            default_type text/css;
            gzip off;
            add_header Content-Encoding br;
            expires 1h;
        }
        location ~ "\\.css(\\.gz)?\$" {
            expires 1h;
        }
        location = /daemon_lane/precompressed.css.gz {
            default_type text/css;
            gzip off;
            add_header Content-Encoding gzip;
            expires 1h;
        }
        location = /daemon_lane/header-rule-zstd.css {
            gzip off;
            add_header Content-Encoding zstd;
            expires 1h;
        }
EOF
}

# The lane could not be provided: an error in require mode, a skip otherwise.
secondary_unavailable() {
    if [ "$SECONDARY_LANE" = "require" ]; then
        log_error "$1 (PAGESPEED_SECONDARY_LANE=require)"
        exit 1
    fi
    log_warn "$1; secondary-port servers not provided"
}

# The document trees and cache directories the secondary-port servers name.
prepare_secondary_lane() {
    case "$SECONDARY_LANE" in
        0)
            log_info "Secondary-port servers disabled (PAGESPEED_SECONDARY_LANE=0)"
            return 0
            ;;
        1|require) ;;
        *) log_error "PAGESPEED_SECONDARY_LANE must be 0, 1 or require"; exit 1 ;;
    esac
    if [ ! -f "$SECONDARY_TEMPLATE" ]; then
        secondary_unavailable "$SECONDARY_TEMPLATE not found"
        return 0
    fi
    local cache
    # The cache directories the servers name, from the quoted "@@CACHE@@..."
    # values only: the header comment mentions the placeholder too, and is not
    # a path.
    while IFS= read -r cache; do
        mkdir -p "${cache/@@CACHE@@/$NGINX_CACHE_DIR}"
    done < <(grep -v '^[[:space:]]*#' "$SECONDARY_TEMPLATE" \
             | grep -o '"@@CACHE@@[^"]*"' | tr -d '"' | sort -u)
    # Lane fixture webbotauth: the page, and the public halves of the two test
    # keys system/test_webbotauth.py signs with (as in setup_apache_test.sh).
    mkdir -p "$NGINX_CONFIG_DIR/www/webbotauth"
    printf '<html><head><title>w</title></head><body>probe</body></html>\n' \
        > "$NGINX_CONFIG_DIR/www/webbotauth/page.html"
    cp "$NGINX_CONFIG_DIR/www/webbotauth/page.html" "$NGINX_CONFIG_DIR/www/webbotauth/index.php"
    cp "$NGINX_CONFIG_DIR/www/webbotauth/page.html" "$NGINX_CONFIG_DIR/www/webbotauth/mirrored.html"
    cp "$NGINX_CONFIG_DIR/www/webbotauth/page.html" "$NGINX_CONFIG_DIR/www/webbotauth/quiet.html"
    printf '<html><head><title>s</title></head><body>outer <!--#include virtual="/webbotauth/page.html" --></body></html>\n' \
        > "$NGINX_CONFIG_DIR/www/webbotauth/ssi.html"
    printf '%s\n' '{"keys":[{"kty":"OKP","crv":"Ed25519","kid":"test-key-1","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"},{"kty":"OKP","crv":"Ed25519","kid":"unreg-kid","x":"A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"}]}' \
        > "$NGINX_CONFIG_DIR/webbotauth-keys.json"
    SECONDARY_READY=1
}

# Appends the secondary-port servers to the configuration. The first is the
# port's default server. The settings below are what an Apache vhost inherits
# from the lane's server-wide configuration.
write_secondary_servers() {
    cat > "$SECONDARY_COMMON" << EOF
pagespeed on;
pagespeed RewriteLevel CoreFilters;
pagespeed InPlaceResourceOptimization on;
pagespeed FetchHttps enable,allow_self_signed;
location ~ "\.pagespeed\.([a-z]\.)?[a-z]{2}\.[^.]{10}\.[^.]+" {
    gzip off;
}
EOF
    cat >> "$NGINX_CONFIG_FILE" << EOF
    server_names_hash_bucket_size 128;
    server_names_hash_max_size 4096;

    server {
        listen $NGINX_SECONDARY_PORT default_server;
        server_name ipro.example.com;
        include $SECONDARY_COMMON;
        add_header X-Test-Vhost "ipro.example.com" always;
        root $NGINX_CONFIG_DIR/www;
        pagespeed FileCachePath ${NGINX_CACHE_DIR}_secondary;
        pagespeed BlockingRewriteKey psatest;
        # The .htaccess files of these two directories, on the Apache lane.
        location ^~ /mod_pagespeed_test/ipro/nocache/ {
            add_header X-Test-Vhost "ipro.example.com" always;
            add_header Cache-Control no-cache;
        }
        location ^~ /mod_pagespeed_test/ipro/no-cache-control-header/ {
            pagespeed ImplicitCacheTtlMs 333000;
        }
    }

EOF
    sed -e "s#@@PORT@@#$NGINX_SECONDARY_PORT#g" \
        -e "s#@@DOC_ROOT@@#$NGINX_CONFIG_DIR/www#g" \
        -e "s#@@CACHE@@#$NGINX_CACHE_DIR#g" \
        -e "s#@@COMMON@@#$SECONDARY_COMMON#g" \
        -e "s#@@WEBBOTAUTH_KEYS@@#$NGINX_CONFIG_DIR/webbotauth-keys.json#g" \
        "$SECONDARY_TEMPLATE" >> "$NGINX_CONFIG_FILE"
}

# The source tree's untracked entries and empty directories (git does not list
# the latter), so that a lane-on run can be checked to leave the tree as it
# found it.
source_tree_entries() {
    {
        git -C "$PROJECT_ROOT" -c safe.directory="$PROJECT_ROOT" status --porcelain \
            --untracked-files=all 2>/dev/null | grep '^??' || true
        find "$PROJECT_ROOT" -mindepth 1 -maxdepth 3 -type d -empty \
            -not -path "$PROJECT_ROOT/.git*" 2>/dev/null
    } | sort
}

check_source_tree() {
    local new
    new=$(comm -13 <(printf '%s\n' "$SOURCE_TREE_BEFORE") <(source_tree_entries))
    if [ -n "$new" ]; then
        log_error "The run left new entries in the source tree:"
        printf '%s\n' "$new" | sed 's/^/  /' >&2
        return 1
    fi
    log_info "The run left no new entries in the source tree"
}

# True when the secondary port's default server answers as itself.
secondary_answers() {
    curl -s --max-time 5 -o /dev/null -D - "http://localhost:$NGINX_SECONDARY_PORT/" 2>/dev/null \
        | grep -qi '^X-Test-Vhost: ipro.example.com'
}

# Setup NGINX
setup_nginx() {
    log_step "Setting up NGINX with PageSpeed..."
    cd "$PROJECT_ROOT"

    check_nginx || return 1
    check_module || return 1
    setup_directories
    setup_test_content
    generate_tls_certs || return 1
    if [ "$NO_MODULE" = false ]; then
        start_daemon_worker
    fi
    if [ -n "$DAEMON_READY" ]; then
        write_daemon_content
    fi
    if [ "$NO_MODULE" = false ]; then
        prepare_secondary_lane
    fi
    generate_nginx_config
    if [ -n "$SECONDARY_READY" ]; then
        if ! start_nginx || ! secondary_answers; then
            secondary_unavailable "the secondary-port servers did not come up"
            SECONDARY_READY=""
            generate_nginx_config
            start_nginx || return 1
        fi
    else
        start_nginx || return 1
    fi

    log_info "NGINX is running with PageSpeed"
}

# Run Python tests
run_tests() {
    log_step "Running Python system tests against NGINX..."
    cd "$SCRIPT_DIR"

    # Set environment variables for NGINX testing
    export PAGESPEED_HOST="${PAGESPEED_HOST:-localhost}"
    export PAGESPEED_PORT="${NGINX_PORT:-${PAGESPEED_PORT:-8080}}"
    export PAGESPEED_SERVER_TYPE="nginx"
    export PAGESPEED_STATS_PATH="${PAGESPEED_STATS_PATH:-/pagespeed_statistics}"
    export PAGESPEED_ADMIN_PATH="${PAGESPEED_ADMIN_PATH:-/pagespeed_admin}"
    export PAGESPEED_EXAMPLE_ROOT="${PAGESPEED_EXAMPLE_ROOT:-/mod_pagespeed_example}"
    export PAGESPEED_TEST_ROOT="${PAGESPEED_TEST_ROOT:-/mod_pagespeed_test}"
    export PAGESPEED_CACHE_DIR="${NGINX_CACHE_DIR}"
    # Where automatic/test_no_license_apparatus.py reads the startup-time
    # stale-license notice on nginx (the admin message history is a 100 KB
    # ring that evicts it mid-suite). Requires error_log level info.
    export PAGESPEED_NGINX_ERROR_LOG="$NGINX_LOG_DIR/error.log"
    # Which worker answered a request below integrity_pins/.
    export PAGESPEED_INTEGRITY_PINS_LOG="$NGINX_LOG_DIR/integrity_pins.log"
    # Where the redirected-request tests count origin consultations.
    export PAGESPEED_REDIRECT_ORIGIN_LOG="$NGINX_LOG_DIR/redirect_origin.access.log"
    # Where the handler access-rule tests reach the restricted server block.
    export PAGESPEED_HANDLER_ACL_PORT="$NGINX_HANDLER_ACL_PORT"
    # Where the server-block cache keyspace tests reach their two listeners.
    export PAGESPEED_SITE_PORT_A="$NGINX_SITE_PORT_A"
    export PAGESPEED_SITE_PORT_B="$NGINX_SITE_PORT_B"
    # Where the rulepacks*.example.com servers listen (lane fixture
    # rule_packs), and the LogDir holding the rule-pack decision log (lane
    # fixture rule_pack_log).
    export PAGESPEED_RULE_PACKS_PORT="$NGINX_PORT"
    # Where the self-fetch-access.example.com server listens (lane fixture
    # self_fetch_access).
    export PAGESPEED_SELF_FETCH_ACCESS_PORT="$NGINX_PORT"
    # Lane fixture strip_echo: the strip-*.example.com servers and the port of
    # the origin the test starts behind them.
    export PAGESPEED_STRIP_TAGS_PORT="$NGINX_PORT"
    export PAGESPEED_STRIP_ECHO_PORT="$NGINX_STRIP_ECHO_PORT"
    export PAGESPEED_STRIP_ERROR_PORT="$NGINX_STRIP_ERROR_PORT"
    export PAGESPEED_RULE_PACK_LOG_DIR="$NGINX_LOG_DIR"
    # The optimizer worker's notification socket (lane fixture daemon_arm).
    export PAGESPEED_DAEMON_SOCKET="$DAEMON_SOCKET"
    # Lane fixture daemon_arm, nginx/test_nginx_daemon_site.py: the two
    # single-block listeners, the worker's management API, and the script
    # that restarts the worker.
    export PAGESPEED_DAEMON_SITE_PORT_A="$NGINX_DAEMON_SITE_PORT_A"
    export PAGESPEED_DAEMON_SITE_PORT_B="$NGINX_DAEMON_SITE_PORT_B"
    export PAGESPEED_DAEMON_API="127.0.0.1:$NGINX_DAEMON_API_PORT"
    export PAGESPEED_DAEMON_RESTART="$DAEMON_RESTART"
    # nginx/test_nginx_zz_daemon_volume_missing.py: the DaemonVolumePath.
    export PAGESPEED_DAEMON_VOLUME="$DAEMON_VOLUME"
    # Lane fixture daemon_arm, nginx/test_nginx_daemon_purge_reach.py: the
    # listener with the default and wildcard servers, the port of the origin
    # the test starts, the number of server processes, and the log that names
    # the process that answered a request.
    export PAGESPEED_DAEMON_PURGE_PORT="$NGINX_DAEMON_PURGE_PORT"
    export PAGESPEED_DAEMON_PURGE_HTTP2=0
    nginx_has_http2_directive && PAGESPEED_DAEMON_PURGE_HTTP2=1
    export PAGESPEED_DAEMON_PURGE_ORIGIN_PORT="$NGINX_DAEMON_PURGE_ORIGIN_PORT"
    export PAGESPEED_NGINX_WORKER_PROCESSES="$NGINX_WORKER_PROCESSES"
    export PAGESPEED_DAEMON_PURGE_LOG="$NGINX_LOG_DIR/daemon_purge.log"
    # Lane fixture daemon_html_conformance: what the HTML cache conformance
    # provider (pagespeed_test_framework/daemon_html_provider_nginx.py) runs
    # its own servers and worker from, and the ports it takes (8080 + 10022 to
    # + 10031 at the default: the origin, four per server instance, then the
    # adversarial origin).
    if [ -n "$DAEMON_READY" ]; then
        export PAGESPEED_DHC_NGINX_BINARY="$NGINX_BINARY"
        export PAGESPEED_DHC_MODULE="$MODULE_PATH"
        export PAGESPEED_DHC_DAEMON_DIR="$DAEMON_ARTIFACT_DIR"
        export PAGESPEED_DHC_NGINX_SRC="${PAGESPEED_DHC_NGINX_SRC:-$(dirname "$(dirname "$NGINX_BINARY")")}"
        export PAGESPEED_DHC_DIR="${PAGESPEED_DHC_DIR:-$NGINX_CONFIG_DIR/daemon_html_conformance}"
        export PAGESPEED_DHC_PORT_BASE="$((NGINX_PORT + 10022))"
    fi

    # Lane fixtures this lane provides (test/system/conftest.py
    # KNOWN_LANE_FIXTURES): cache_flush -- PAGESPEED_CACHE_DIR above is the
    # runner-owned FileCachePath; stats_log -- StatisticsLogging on with
    # LogDir $NGINX_LOG_DIR (generate_nginx_config); option_response_headers
    # -- the add_header option_headers/ locations (generate_nginx_config);
    # rule_packs, rule_pack_log, rule_pack_signing and rule_pack_multi -- the
    # rulepacks*.example.com servers (generate_nginx_config).
    export PAGESPEED_STATS_LOG="${PAGESPEED_STATS_LOG:-$NGINX_LOG_DIR/stats_log_dummy_hostname:-3}"
    # daemon_arm -- the optimizer worker and the daemon.example.com server,
    # only where the worker is up (start_daemon_worker).
    if [ "$NO_MODULE" = true ]; then
        export PAGESPEED_LANE_FIXTURES="${PAGESPEED_LANE_FIXTURES:-}"
    else
        local daemon_fixture=""
        if [ -n "$DAEMON_READY" ]; then
            daemon_fixture=",daemon_arm,daemon_html_report,daemon_html_conformance"
        fi
        export PAGESPEED_LANE_FIXTURES="${PAGESPEED_LANE_FIXTURES:-cache_flush,stats_log,option_response_headers,rule_packs,rule_pack_log,rule_pack_signing,rule_pack_multi,self_fetch_access,strip_echo${daemon_fixture}}"
    fi

    # doc_root_scratch -- the runner-owned document root and its purge/ and
    # cache_flush/ trees (setup_test_content), on every run.
    export PAGESPEED_DOC_ROOT="$NGINX_CONFIG_DIR/www"
    PAGESPEED_LANE_FIXTURES="${PAGESPEED_LANE_FIXTURES:+$PAGESPEED_LANE_FIXTURES,}doc_root_scratch"

    # secondary_vhosts, experiment_framework -- the secondary-port servers,
    # only where the secondary lane is on (prepare_secondary_lane); mode_vhosts
    # -- pagespeed-off and pagespeed-standby.example.com among them.
    if [ -n "$SECONDARY_READY" ]; then
        export PAGESPEED_SECONDARY_HOST="${PAGESPEED_SECONDARY_HOST:-localhost}"
        export PAGESPEED_SECONDARY_PORT="$NGINX_SECONDARY_PORT"
        export PAGESPEED_SECONDARY_CACHE_DIR="${NGINX_CACHE_DIR}_secondary"
        export PAGESPEED_MODE_VHOSTS_PORT="$NGINX_SECONDARY_PORT"
        PAGESPEED_LANE_FIXTURES="$PAGESPEED_LANE_FIXTURES,secondary_vhosts,experiment_framework,mode_vhosts,operator_vhosts,webbotauth"
    fi

    # HTTPS configuration for TLS tests
    if [ -f "$TLS_CERT_FILE" ] && [ -f "$TLS_KEY_FILE" ]; then
        export PAGESPEED_HTTPS_HOST="${PAGESPEED_HTTPS_HOST:-localhost}"
        export PAGESPEED_HTTPS_PORT="${NGINX_HTTPS_PORT:-${PAGESPEED_HTTPS_PORT:-8443}}"
    fi

    if [ "$NO_MODULE" = true ]; then
        export PAGESPEED_STATS_ENABLED=0
    else
        export PAGESPEED_STATS_ENABLED=1
    fi

    # Nginx control paths for the SIGHUP-reload worker-leak regression test
    # (test_nginx_reload_no_worker_leak). The test sends SIGHUP to the master
    # (read from $PAGESPEED_NGINX_PID_FILE) and asserts old workers exit.
    export PAGESPEED_NGINX_BINARY="${NGINX_BINARY}"
    export PAGESPEED_NGINX_CONFIG_FILE="${NGINX_CONFIG_FILE}"
    export PAGESPEED_NGINX_PID_FILE="${NGINX_PID_FILE}"
    export PAGESPEED_NGINX_WORKER_PROCESSES="${NGINX_WORKER_PROCESSES}"

    log_info "Test server: http://$PAGESPEED_HOST:$PAGESPEED_PORT (NGINX)"
    if [ -n "${PAGESPEED_HTTPS_HOST:-}" ]; then
        log_info "HTTPS server: https://$PAGESPEED_HTTPS_HOST:$PAGESPEED_HTTPS_PORT"
    fi
    if [ "$NO_MODULE" = true ]; then
        log_info "Mode: Baseline (no PageSpeed module)"
    else
        log_info "Mode: PageSpeed module enabled"
    fi

    # Default to running automatic/, system/, and nginx/ test directories if they exist:
    # - automatic/ contains the golden standard tests shared with Apache. These test
    #   core PageSpeed functionality (cache extension, image optimization, CSS/JS
    #   minification, etc.) and should pass on all server types.
    # - system/ contains cross-server tests (IPRO ETag, 404 stats, etc.) that are
    #   shared across server types (with not_nginx/not_envoy markers as needed).
    # - nginx/ contains NGINX-specific tests for features unique to the NGINX module.
    if [ ${#PYTEST_ARGS[@]} -eq 0 ]; then
        PYTEST_ARGS=("-v")
        if [ -d "$SCRIPT_DIR/automatic" ]; then
            PYTEST_ARGS+=("automatic/")
        fi
        if [ -d "$SCRIPT_DIR/system" ]; then
            PYTEST_ARGS+=("system/")
        fi
        if [ -d "$SCRIPT_DIR/nginx" ]; then
            PYTEST_ARGS+=("nginx/")
        fi
        # A full run with the secondary-port servers fails when it skips cases
        # for a reason nginx/skip_counts.txt does not list, or many more cases.
        # The list is for a run without the daemon lane.
        if [ "$SECONDARY_LANE" = "require" ] && [ "$DAEMON_LANE" = "0" ] \
            && [ "$NO_MODULE" = false ]; then
            export PAGESPEED_SKIP_COUNTS="$SCRIPT_DIR/nginx/skip_counts.txt"
            PYTEST_ARGS+=("-p" "pagespeed_test_framework.skip_counts")
        fi
    fi

    # Install pytest if needed
    if ! python3 -c "import pytest" 2>/dev/null; then
        log_info "Installing pytest..."
        pip3 install --user pytest==8.3.5 requests==2.32.4
    fi

    # Run pytest
    log_info "Running: python3 -m pytest ${PYTEST_ARGS[*]}"
    local rc=0
    python3 -m pytest "${PYTEST_ARGS[@]}" || rc=$?
    if [ -n "${SOURCE_TREE_BEFORE+set}" ] && ! check_source_tree && [ "$rc" -eq 0 ]; then
        rc=1
    fi
    return "$rc"
}

# Cleanup on exit
cleanup() {
    if [ "$KEEP_RUNNING" = false ]; then
        stop_nginx
        stop_daemon_worker
    else
        log_info "NGINX left running (--keep-running specified)"
        log_info "Stop it manually with: nginx -s stop -c $NGINX_CONFIG_FILE"
    fi
}

# Main
main() {
    cd "$PROJECT_ROOT"

    echo ""
    echo "========================================================================"
    echo " PageSpeed NGINX Integration Tests"
    echo "========================================================================"
    echo ""

    if [ "$NO_MODULE" = true ]; then
        log_info "Mode: Baseline (no PageSpeed module)"
    else
        log_info "Mode: PageSpeed module enabled"
    fi
    echo ""

    # Build module (unless --no-module or --skip-build)
    if [ "$SKIP_BUILD" = false ] && [ "$NO_MODULE" = false ]; then
        build_module
    elif [ "$SKIP_BUILD" = true ]; then
        log_info "Skipping build (--skip-build specified)"
    elif [ "$NO_MODULE" = true ]; then
        log_info "Skipping build (--no-module specified)"
    fi

    # Exit early if build-only
    if [ "$BUILD_ONLY" = true ]; then
        log_info "Build complete (--build-only specified)"
        exit 0
    fi

    # Statistics-log timestamps must be from this run (statistics_logging.sh).
    export PAGESPEED_LANE_START_MS="${PAGESPEED_LANE_START_MS:-$(date +%s)000}"

    # Setup cleanup trap
    trap cleanup EXIT

    # A lane-on run must leave the source tree as it found it (run_tests).
    # Parts that run side by side share the tree: tools/ci/systest_parts.sh
    # checks it once, after all of them.
    case "${PAGESPEED_SYSTEST_PART:-1/1}" in
        */1) [ "$SECONDARY_LANE" = "0" ] || SOURCE_TREE_BEFORE=$(source_tree_entries) ;;
    esac

    # Setup NGINX
    setup_nginx

    # Run tests
    run_tests

    log_info "NGINX system tests completed!"
}

main

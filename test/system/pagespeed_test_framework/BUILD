# Copyright 2024 Google LLC
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

licenses(["notice"])  # Apache 2

# PageSpeed Python system test framework
#
# This library provides utilities for writing system tests in Python,
# replacing the bash-based system_test_helpers.sh.

py_library(
    name = "pagespeed_test_framework",
    srcs = [
        "__init__.py",
        "assertions.py",
        "client.py",
        "closing_origin.py",
        "conformance_shard_merge.py",
        "daemon_html_adversarial.py",
        "daemon_html_conformance.py",
        "daemon_html_m2_ops.py",
        "daemon_html_provider_apache.py",
        "daemon_html_provider_iis.py",
        "daemon_html_provider_nginx.py",
        "flush_origin.py",
        "ports.py",
        "pytest_main.py",
        "require.py",
        "server_gone.py",
        "skip_counts.py",
        "stats.py",
        "streaming.py",
        "system_test_parts.py",
    ],
    # Put test/system/ on dependents' sys.path so tests can
    # `from pagespeed_test_framework import ...` (without this, only the
    # workspace root is importable and every dependent py_test fails at
    # import with ModuleNotFoundError).
    # The HTML cache conformance cases the live runner core loads, and the
    # static pages the adversarial origin harness (daemon_html_adversarial.py)
    # copies for the static origin kind; the app itself is a dep.
    data = [
        "//test/system/daemon_html:conformance_cases.json",
        "//test/system/daemon_html:static_pages",
    ],
    imports = [".."],
    visibility = ["//visibility:public"],
    deps = [
        "//test/system/daemon_html:adversarial_origin",
        "//test/system/daemon_html:fastcgi_origin",
    ],
)

# The HTML cache live runner core, driven through a fake provider.
py_test(
    name = "test_daemon_html_conformance_core",
    srcs = ["test_daemon_html_conformance_core.py"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# The merge of a sharded conformance run (PAGESPEED_DHC_SHARD), on synthetic
# JUnit files.
py_test(
    name = "test_conformance_shard_merge",
    srcs = ["test_conformance_shard_merge.py"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# The live ops for serving cached HTML (hit versus miss with the bounded
# mask, token binding, the agent class of one request) and the adversarial
# origin harness, against a provider fake in front of the real origin app.
py_test(
    name = "test_daemon_html_m2_ops",
    srcs = ["test_daemon_html_m2_ops.py"],
    # The C++ schema check whose key sets the parity test compares.
    data = ["//test/pagespeed/system:daemon_html_conformance_cases_test.cc"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# The Apache provider's settle(), against a temporary access log.
py_test(
    name = "test_daemon_html_provider_apache",
    srcs = ["test_daemon_html_provider_apache.py"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# The nginx provider's reload wait diagnostics, without a server.
py_test(
    name = "test_daemon_html_provider_nginx",
    srcs = ["test_daemon_html_provider_nginx.py"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# The wait for the end of a server, against small servers of its own.
py_test(
    name = "test_server_gone",
    srcs = ["test_server_gone.py"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# The ports reserved for servers that tests start, against small sockets.
py_test(
    name = "test_ports",
    srcs = ["test_ports.py"],
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# Unit tests for the framework itself
# These tests don't require a running server
py_test(
    name = "test_framework",
    srcs = ["test_framework.py"],
    deps = [
        ":pagespeed_test_framework",
        # test_framework.py's TestPytestTimeoutScaling does `import conftest`
        # (test/system/conftest.py). Without the dep it is missing from the
        # runfiles and those cases fail under bazel while direct pytest --
        # which has test/system/ on sys.path -- passes.
        "//test/system:conftest",
    ],
    python_version = "PY3",
)

# Regression guard: the py_test wrapper must propagate
# pytest's exit status, so a failing case turns the bazel target red.
# test_framework.py rides along in srcs so the guard can subprocess-run the
# exact file bazel uses as the test_framework target's main -- welding the
# guard to the shipped entry point, so a partial revert of just that file's
# __main__ hunk is caught here.
py_test(
    name = "test_pytest_exit_status",
    # Two subprocess legs, each allowed up to 120s.
    size = "medium",
    srcs = [
        "test_framework.py",
        "test_pytest_exit_status.py",
    ],
    main = "test_pytest_exit_status.py",
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

py_test(
    name = "test_skip_counts",
    srcs = ["test_skip_counts.py"],
    main = "test_skip_counts.py",
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

py_test(
    name = "test_system_test_parts",
    srcs = ["test_system_test_parts.py"],
    data = [
        "//test/system:part_times.txt",
        "//test/system:test_files",
    ],
    main = "test_system_test_parts.py",
    deps = [":pagespeed_test_framework"],
    python_version = "PY3",
)

# Filegroup for all framework files (used by run_system_tests.sh)
filegroup(
    name = "framework_files",
    srcs = glob(["*.py"]),
    visibility = ["//visibility:public"],
)

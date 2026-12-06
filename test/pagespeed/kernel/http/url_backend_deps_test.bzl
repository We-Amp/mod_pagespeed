# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Checks which URL parser a target links, in the configuration it is built in.

The equivalent of
  bazel cquery 'deps(<target>)' [--//pagespeed/kernel/http:url_backend=gurl]
run as a test: it walks the configured dependency graph (select() already
resolved), so it sees exactly what a build with the current flags links.
With the default url_backend (ada) the target must reach ada and not
googleurl; with url_backend=gurl it must reach googleurl and not ada.
"""

load("@bazel_skylib//rules:common_settings.bzl", "BuildSettingInfo")

_DepReposInfo = provider(
    doc = "Repository names reachable through deps.",
    fields = {"repos": "depset of repository names"},
)

_DEP_ATTRS = ["deps", "implementation_deps"]

def _repo_of(label):
    # Under bzlmod the canonical name of an extension repo looks like
    # "+non_bcr_deps+ada" or "googleurl+": keep the apparent part.
    name = label.repo_name
    for part in reversed(name.split("+")):
        if part:
            return part
    return name

def _collect_impl(target, ctx):
    transitive = []
    for attr in _DEP_ATTRS:
        for dep in getattr(ctx.rule.attr, attr, []):
            if _DepReposInfo in dep:
                transitive.append(dep[_DepReposInfo].repos)
    return [_DepReposInfo(repos = depset([_repo_of(target.label)], transitive = transitive))]

_collect = aspect(
    implementation = _collect_impl,
    attr_aspects = _DEP_ATTRS,
)

def _impl(ctx):
    repos = ctx.attr.target[_DepReposInfo].repos.to_list()
    backend = ctx.attr._backend[BuildSettingInfo].value
    want, refuse = ("ada", "googleurl") if backend == "ada" else ("googleurl", "ada")
    errors = []
    if want not in repos:
        errors.append("%s does not reach @%s with url_backend=%s" % (ctx.attr.target.label, want, backend))
    if refuse in repos:
        errors.append("%s reaches @%s with url_backend=%s" % (ctx.attr.target.label, refuse, backend))
    script = ctx.actions.declare_file(ctx.label.name + ".sh")
    lines = ["#!/bin/sh"]
    if errors:
        lines += ["echo 'FAIL: %s'" % e for e in errors] + ["exit 1"]
    else:
        lines += ["echo 'PASS: %s links @%s and not @%s (url_backend=%s)'" % (ctx.attr.target.label, want, refuse, backend)]
    ctx.actions.write(script, "\n".join(lines) + "\n", is_executable = True)
    return [DefaultInfo(executable = script)]


url_backend_deps_test = rule(
    implementation = _impl,
    test = True,
    attrs = {
        "target": attr.label(aspects = [_collect], mandatory = True),
        "_backend": attr.label(default = "//pagespeed/kernel/http:url_backend"),
    },
)

#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Check that tools/sbom/ada-pin.json matches the ada pin the build uses.

pagespeed-optimizer and mod_pagespeed build the ada URL library from the same
release archive with the same hand-written BUILD file (third_party/ada.BUILD).
tools/sbom/ada-pin.json records that pin in one place, so the two repositories
can be compared with each other, and this check keeps the record equal to
what the build reads:

  * the pin: `http_archive(name = "ada", ...)` in MODULE.bazel
    (pagespeed-optimizer), or ADA_VERSION / ADA_SHA in bazel/repositories.bzl
    (mod_pagespeed): version and archive SHA-256;
  * the SHA-256 of third_party/ada.BUILD, so any edit to the BUILD file has
    to be made on purpose, in both repositories, with the record updated;
  * the patches applied on top of the release, if any: each one is a file in
    third_party/ named in the rule's `patches` (with `patch_args = ["-p1"]`),
    and the record lists its path and SHA-256 (a one-byte edit fails), with
    the upstream change it carries and when to drop it;
  * when tools/url-corpus/generate.py is present, the ada archive it
    downloads to write the URL corpus. The generator builds the release
    without the patches, on purpose: the corpus is then an answer key from
    unpatched ada, and the corpus tests check the patched build against it.

A tree with neither an ada pin nor ada-pin.json passes: removing ada removes
both, with third_party/ada.BUILD and any third_party/ada-*.patch. A tree with
only one of them fails, and so does one whose ada BUILD file or patches are
left without a pin the check can read. Whenever third_party/ada.BUILD exists,
the record must exist too. The name `http_archive` must be bound
once, to the rule of @bazel_tools//tools/build_defs/repo:http.bzl. The build files are read with their
`#` comments removed. The ada rule must be one `http_archive` with exactly one
sha256 and one URL (the ada-url/ada release archive; `urls`, when used, is a
list of exactly that one literal), no inline BUILD file, second integrity value
or patch other than `patches` + `patch_args = ["-p1"]`; any other rule named
"ada" fails the check.

The corpus generator is parsed with Python's ast module (a syntax error fails
the check). The check requires, of that file, exactly this: the name ADA is
bound once, by one module-level `ADA = {...}` dict literal whose keys are all
string constants (no ** unpack), and is only ever read as the first
positional argument of fetch(); build_ada() calls fetch() at least once and
always with ADA itself as that argument; fetch is defined once, at module
level, never rebound and only ever called; no attribute is named ADA or
fetch; and the file uses none of globals, locals, vars, getattr, setattr,
delattr, exec, eval, compile (re.compile apart, while re is bound only by
`import re`), __import__, __dict__, __builtins__, __setattr__, __delattr__ or
__globals__ (as a name or an attribute), no attribute named modules, no
`from sys import modules`, and no import of builtins, importlib or __main__.
What fetch()'s own body does with its argument is left to review.

The same file is carried, byte for byte, by both repositories.

Usage:
    tools/sbom/check-ada-pin.py               # check this repository
    tools/sbom/check-ada-pin.py --root DIR    # check another tree
    tools/sbom/check-ada-pin.py --print       # print only the record the tree implies
                                              # (JSON on stdout and exit 0; exit 1
                                              # with the errors on stderr and no
                                              # JSON when the pin cannot be read;
                                              # the record is not compared with the
                                              # committed one, whose upstream and
                                              # drop_when per patch are copied)
    tools/sbom/check-ada-pin.py --self-test   # prove the check fails where it should

Exit status: 0 on a match (or no ada at all), 1 on any mismatch.
Python standard library only.
"""

import argparse
import ast
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

PIN_JSON = os.path.join("tools", "sbom", "ada-pin.json")
BUILD_FILE = os.path.join("third_party", "ada.BUILD")
MODULE_BAZEL = "MODULE.bazel"
REPOSITORIES_BZL = os.path.join("bazel", "repositories.bzl")
CORPUS_GENERATOR = os.path.join("tools", "url-corpus", "generate.py")

ARCHIVE_URL = "https://github.com/ada-url/ada/archive/refs/tags/v{version}.tar.gz"


def read(root, rel):
    path = os.path.join(root, rel)
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return f.read()


def sha256_of(data):
    return hashlib.sha256(data).hexdigest()


# The only attributes the ada http_archive may set: every one of them is read
# and checked below. Any other attribute (files, strip_components,
# patch_cmds, build_file_content, integrity, remote_patches, ...) could add or
# replace bytes the record does not describe, so it fails the check: an
# allowlist, so an attribute added to http_archive later fails too.
ALLOWED_ATTRS = (
    "name", "url", "urls", "sha256", "strip_prefix", "build_file", "patches",
    "patch_args",
)

ADA_NAME = re.compile(r'\bname\s*=\s*"ada"')
HEX64 = r"[0-9a-f]{64}"
RELEASE_URL = r"https://github\.com/ada-url/ada/archive/refs/tags/v"


def strip_comments(text):
    """Starlark text with every `#` comment removed (strings are kept)."""
    out = []
    i, n = 0, len(text)
    quote = None
    while i < n:
        c = text[i]
        if quote:
            if c == "\\":
                out.append(text[i:i + 2])
                i += 2
                continue
            if text.startswith(quote, i):
                out.append(quote)
                i += len(quote)
                quote = None
                continue
            out.append(c)
            i += 1
            continue
        if c == "#":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if c in "\"'":
            quote = c * 3 if text.startswith(c * 3, i) else c
            out.append(quote)
            i += len(quote)
            continue
        out.append(c)
        i += 1
    return "".join(out)


def calls(text):
    """[(rule, open, close)] for every `identifier(` ... `)` in comment-free
    text (strings skipped when matching parentheses)."""
    pairs, stack = [], []
    i, n = 0, len(text)
    quote = None
    while i < n:
        c = text[i]
        if quote:
            if c == "\\":
                i += 2
                continue
            if text.startswith(quote, i):
                i += len(quote)
                quote = None
                continue
            i += 1
            continue
        if c in "\"'":
            quote = c * 3 if text.startswith(c * 3, i) else c
            i += len(quote)
            continue
        if c == "(":
            m = re.search(r"([A-Za-z_][A-Za-z0-9_.]*)\s*$", text[:i])
            stack.append((m.group(1) if m else "", i))
        elif c == ")" and stack:
            rule, start = stack.pop()
            pairs.append((rule, start, i))
        i += 1
    return pairs


def ada_rules(text):
    """[(rule, body)] for every call in comment-free text whose own
    arguments name the repository "ada" (`name = "ada"`, any position)."""
    found = []
    pairs = calls(text)
    for m in ADA_NAME.finditer(text):
        enclosing = [p for p in pairs if p[1] < m.start() < p[2]]
        if not enclosing:
            found.append(("", text[m.start():m.end()]))
            continue
        rule, start, end = max(enclosing, key=lambda p: p[1])
        # body includes the closing parenthesis, so the last argument can be
        # matched with a trailing [,)].
        found.append((rule, text[start + 1:end + 1]))
    return found


def top_level_arguments(body):
    """[keyword or None] for each argument of a call, `body` being the text
    between its parentheses (the closing one included); None marks an
    argument that is not `identifier = value`. Strings and nested brackets
    are skipped."""
    args, depth, i, n = [], 0, 0, len(body)
    quote, start = None, 0

    def take(end):
        part = body[start:end].strip()
        if part:
            m = re.match(r"([A-Za-z_][A-Za-z0-9_]*)\s*=(?!=)", part)
            args.append(m.group(1) if m else None)

    while i < n:
        c = body[i]
        if quote:
            if c == "\\":
                i += 2
                continue
            if body.startswith(quote, i):
                i += len(quote)
                quote = None
                continue
            i += 1
            continue
        if c in "\"'":
            quote = c * 3 if body.startswith(c * 3, i) else c
            i += len(quote)
            continue
        if c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                take(i)
                return args
            depth -= 1
        elif c == "," and depth == 0:
            take(i)
            start = i + 1
        i += 1
    take(n)
    return args


def common_block_errors(src, body):
    errors = []
    # A `*args` or `**kwargs` argument can pass any attribute (a patch_cmds,
    # a second sha256) without naming it, so the checks below would not see it.
    if re.search(r"(^|[(,])\s*\*", body):
        errors.append(f"{src}: the ada http_archive takes a * or ** argument; "
                      "name every attribute")
    for attr in top_level_arguments(body):
        if attr is None:
            errors.append(f"{src}: the ada http_archive takes an argument that is not "
                          "attribute = value")
        elif attr not in ALLOWED_ATTRS:
            errors.append(f"{src}: the ada http_archive sets {attr}; it may set only "
                          f"{', '.join(ALLOWED_ATTRS)}")
    if len(re.findall(r"\bsha256\s*=", body)) != 1:
        errors.append(f"{src}: the ada http_archive must set sha256 exactly once")
    if re.search(r"\burls\s*=", body) and re.search(r"\burl\s*=", body):
        errors.append(f"{src}: the ada http_archive sets both url and urls")
    if re.search(r"\burls\s*=", body) and not re.search(
            r'\burls\s*=\s*\[\s*"[^"]*"\s*,?\s*\]\s*[,)]', body):
        errors.append(f"{src}: the ada http_archive's urls must be a list of exactly "
                      "one literal URL")
    if len(re.findall(r'"https?://', body)) != 1:
        errors.append(f"{src}: the ada http_archive must name exactly one URL, the "
                      "ada-url/ada release archive")
    return errors


HTTP_BZL = "@bazel_tools//tools/build_defs/repo:http.bzl"


def http_archive_binding_errors(src, text):
    """Errors unless `http_archive` is bound exactly once in comment-free
    `text`, to the http_archive rule of @bazel_tools' http.bzl: by load()
    (a .bzl file) or by use_repo_rule() (MODULE.bazel). A rebound name would
    make every other check here read a rule that is not http_archive."""
    bindings = []
    spans = []
    for call, start, end in calls(text):
        if call != "load":
            continue
        spans.append((start, end))
        args = text[start + 1:end]
        m = re.match(r'\s*"([^"]*)"\s*,?(.*)\Z', args, re.S)
        if not m:
            if re.search(r"\bhttp_archive\b", args):
                bindings.append(("load(?)", None))
            continue
        label, rest = m.group(1), m.group(2)
        for positional in re.findall(r'(?:^|,)\s*"([^"]*)"', rest):
            if positional == "http_archive":
                bindings.append((label, "http_archive"))
        for alias, symbol in re.findall(r'(?:^|,)\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*"([^"]*)"',
                                        rest):
            if alias == "http_archive":
                bindings.append((label, symbol))
    outside = list(text)
    for start, end in spans:
        outside[start:end + 1] = " " * (end + 1 - start)
    outside = "".join(outside)
    for m in re.finditer(r"^[ \t]*http_archive\s*=(?!=)\s*(.*)$", outside, re.M):
        rr = re.fullmatch(r'use_repo_rule\(\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,?\s*\)\s*', m.group(1))
        bindings.append((rr.group(1), rr.group(2)) if rr else ("assignment", None))
    if re.search(r"^[ \t]*def\s+http_archive\b", outside, re.M):
        bindings.append(("def", None))
    if re.search(r"\bfor\b[^:\n]*\bhttp_archive\b[^:\n]*\bin\b", outside):
        bindings.append(("for", None))
    if len(bindings) != 1:
        return [f"{src}: http_archive must be bound exactly once, to {HTTP_BZL}; "
                f"found {len(bindings)} binding(s)"]
    label, symbol = bindings[0]
    if label != HTTP_BZL or symbol != "http_archive":
        return [f"{src}: http_archive is bound to {symbol or '?'} from {label}, not to "
                f"http_archive from {HTTP_BZL}"]
    return []


PATCH_LABEL = r'"//third_party:([A-Za-z0-9][A-Za-z0-9._-]*\.patch)"'


def patches_from_block(src, body, labelled):
    """(paths, errors): the patch files the ada rule applies, as repo-relative
    paths. `labelled` is the module form, `[Label("//third_party:x.patch")]`;
    otherwise the list holds the label strings."""
    errors = []
    n_patches = len(re.findall(r"\bpatches\s*=", body))
    n_args = len(re.findall(r"\bpatch_args\s*=", body))
    if n_patches == 0:
        if n_args:
            errors.append(f"{src}: the ada http_archive sets patch_args without patches")
        return [], errors
    if n_patches > 1 or n_args > 1:
        errors.append(f"{src}: the ada http_archive must set patches and patch_args "
                      "at most once each")
        return [], errors
    m = re.search(r"\bpatches\s*=\s*\[([^\]]*)\]\s*[,)]", body)
    if not m:
        errors.append(f"{src}: the ada http_archive's patches is not a literal list")
        return [], errors
    item = rf"Label\(\s*{PATCH_LABEL}\s*\)" if labelled else PATCH_LABEL
    items = m.group(1).strip()
    if items.endswith(","):
        items = items[:-1].rstrip()
    names = []
    for part in [x.strip() for x in items.split(",")] if items else []:
        im = re.fullmatch(item, part)
        if not im:
            names = None
            break
        names.append(im.group(1))
    form = '[Label("//third_party:<name>.patch"), ...]' if labelled else \
        '["//third_party:<name>.patch", ...]'
    if not names:
        errors.append(f"{src}: the ada http_archive's patches must be a non-empty {form}")
        return [], errors
    if len(set(names)) != len(names):
        errors.append(f"{src}: the ada http_archive lists a patch twice")
    if not re.search(r'\bpatch_args\s*=\s*\[\s*"-p1"\s*,?\s*\]\s*[,)]', body):
        errors.append(f'{src}: the ada http_archive applies patches without '
                      'patch_args = ["-p1"]')
    return ["third_party/" + name for name in names], errors


def pin_from_module_bazel(text):
    """The ada pin in MODULE.bazel (pagespeed-optimizer), or None."""
    text = strip_comments(text)
    rules = ada_rules(text)
    if not rules:
        return None
    errors = []
    if len(rules) > 1:
        errors.append(f"{MODULE_BAZEL}: {len(rules)} rules are named \"ada\"; keep one")
    rule, body = rules[0]
    if rule != "http_archive":
        errors.append(f"{MODULE_BAZEL}: ada is declared by {rule or 'an unknown rule'}"
                      "(), not http_archive(); this check does not know that form")
        return {"source": MODULE_BAZEL, "version": None, "url": None, "sha256": None,
                "patches": [], "errors": errors}
    errors.extend(common_block_errors(MODULE_BAZEL, body))
    errors.extend(http_archive_binding_errors(MODULE_BAZEL, text))
    patches, patch_errors = patches_from_block(MODULE_BAZEL, body, labelled=False)
    errors.extend(patch_errors)
    shas = re.findall(rf'\bsha256\s*=\s*"({HEX64})"\s*[,)]', body)
    urls = re.findall(rf'"({RELEASE_URL}([^"/]+)\.tar\.gz)"', body)
    prefix = re.findall(r'\bstrip_prefix\s*=\s*"ada-([^"]+)"\s*[,)]', body)
    build = re.findall(r'\bbuild_file\s*=\s*"//third_party:ada\.BUILD"\s*[,)]', body)
    if len(shas) != 1:
        errors.append(f"{MODULE_BAZEL}: the ada http_archive has no single literal sha256")
    if len(urls) != 1:
        errors.append(f"{MODULE_BAZEL}: the ada http_archive has no single ada-url/ada "
                      "release URL")
    if len(prefix) != 1 or (len(urls) == 1 and prefix[0] != urls[0][1]):
        errors.append(f"{MODULE_BAZEL}: strip_prefix is not ada-<the URL's version>")
    if len(build) != 1:
        errors.append(f"{MODULE_BAZEL}: the ada http_archive does not use "
                      "//third_party:ada.BUILD")
    return {
        "source": MODULE_BAZEL,
        "version": urls[0][1] if len(urls) == 1 else None,
        "url": urls[0][0] if len(urls) == 1 else None,
        "sha256": shas[0] if len(shas) == 1 else None,
        "patches": patches,
        "errors": errors,
    }


def pin_from_repositories_bzl(text):
    """The ada pin in bazel/repositories.bzl (mod_pagespeed), or None."""
    text = strip_comments(text)
    versions = re.findall(r'^ADA_VERSION\s*=\s*"([^"]+)"\s*$', text, re.M)
    shas = re.findall(rf'^ADA_SHA\s*=\s*"({HEX64})"\s*$', text, re.M)
    assigned = re.findall(r"^(ADA_VERSION|ADA_SHA)\s*=", text, re.M)
    rules = ada_rules(text)
    if not (assigned or rules):
        return None
    src = REPOSITORIES_BZL
    errors = []
    patches = []
    if len(versions) != 1 or assigned.count("ADA_VERSION") != 1:
        errors.append(f'{src}: needs exactly one ADA_VERSION = "<version>"')
    if len(shas) != 1 or assigned.count("ADA_SHA") != 1:
        errors.append(f'{src}: needs exactly one ADA_SHA = "<sha256>"')
    if len(rules) != 1:
        errors.append(f'{src}: needs exactly one rule named "ada" (found {len(rules)})')
    else:
        rule, body = rules[0]
        if rule != "http_archive":
            errors.append(f"{src}: ada is declared by {rule or 'an unknown rule'}(), "
                          "not http_archive(); this check does not know that form")
        else:
            errors.extend(common_block_errors(src, body))
            errors.extend(http_archive_binding_errors(src, text))
            patches, patch_errors = patches_from_block(src, body, labelled=True)
            errors.extend(patch_errors)
            if not re.search(rf'\burl\s*=\s*"{RELEASE_URL}%s\.tar\.gz"\s*%\s*ADA_VERSION\s*[,)]',
                             body):
                errors.append(f"{src}: the ada http_archive does not fetch the "
                              "ada-url/ada release tag ADA_VERSION names")
            if not re.search(r'\bstrip_prefix\s*=\s*"ada-%s"\s*%\s*ADA_VERSION\s*[,)]', body):
                errors.append(f'{src}: strip_prefix is not "ada-%s" % ADA_VERSION')
            if not re.search(r"\bsha256\s*=\s*ADA_SHA\s*[,)]", body):
                errors.append(f"{src}: the ada http_archive does not use sha256 = ADA_SHA")
            if not re.search(r'\bbuild_file\s*=\s*Label\("//third_party:ada\.BUILD"\)\s*[,)]',
                             body):
                errors.append(f"{src}: the ada http_archive does not use "
                              "//third_party:ada.BUILD")
    v = versions[0] if len(versions) == 1 else None
    return {
        "source": src,
        "version": v,
        "url": ARCHIVE_URL.format(version=v) if v else None,
        "sha256": shas[0] if len(shas) == 1 else None,
        "patches": patches,
        "errors": errors,
    }


# Names the corpus generator may not use at all, as a plain name or as an
# attribute: the builtins and dunders that read or write a namespace by name.
GENERATOR_FORBIDDEN_NAMES = frozenset((
    "globals", "locals", "vars", "getattr", "setattr", "delattr", "exec",
    "eval", "compile", "__import__", "__dict__", "__builtins__",
    "__setattr__", "__delattr__", "__globals__",
))
# The one attribute use of a forbidden name the generator makes: re.compile,
# the regular expression compiler, not the builtin. Allowed only while `re`
# is bound by a plain `import re` and nothing else.
GENERATOR_ALLOWED_ATTRIBUTES = frozenset((("re", "compile"),))
# Modules the corpus generator may not import (any alias, import or from-import).
GENERATOR_FORBIDDEN_MODULES = frozenset(("builtins", "importlib", "__main__"))
# Match pattern nodes (Python 3.10 and later; an older Python cannot parse a
# match statement at all, which fails the check as a syntax error).
MATCH_CAPTURES = tuple(getattr(ast, n) for n in ("MatchAs", "MatchStar") if hasattr(ast, n))
MATCH_MAPPINGS = tuple(getattr(ast, n) for n in ("MatchMapping",) if hasattr(ast, n))
# The function the corpus generator downloads with: defined once at module
# level and only ever called. ADA may be read only as its argument.
GENERATOR_FETCH = "fetch"
# The function of the corpus generator that downloads the ada archive: every
# fetch() call in it must take ADA itself as its first argument (not a copy
# or another dict), and it must make at least one.
GENERATOR_ADA_FETCHER = "build_ada"


def name_binding_errors(tree, name, bad):
    """Reports through bad(node, what) every binding of `name` that is not
    an assignment or load: def, class, argument, import alias, global or
    nonlocal, except name, match capture."""
    for node in ast.walk(tree):
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)) \
                and node.name == name:
            bad(node, f"defines {name}")
        elif isinstance(node, ast.arg) and node.arg == name:
            bad(node, f"takes an argument named {name}")
        elif isinstance(node, ast.alias) and (node.asname or node.name) == name:
            bad(node, f"imports {name}")
        elif isinstance(node, (ast.Global, ast.Nonlocal)) and name in node.names:
            bad(node, f"declares {name} global or nonlocal")
        elif isinstance(node, ast.ExceptHandler) and node.name == name:
            bad(node, f"binds {name} in an except clause")
        elif isinstance(node, MATCH_CAPTURES) and node.name == name:
            bad(node, f"binds {name} in a match pattern")
        elif isinstance(node, MATCH_MAPPINGS) and node.rest == name:
            bad(node, f"binds {name} in a match pattern")


def only_plain_import_binds(tree, name):
    """Whether `name` is bound in the tree only by `import <name>` (no alias),
    at least once, and by nothing else."""
    plain = 0
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name == name and alias.asname is None:
                    plain += 1
                elif (alias.asname or alias.name.split(".")[0]) == name:
                    return False
        elif isinstance(node, ast.ImportFrom):
            if any((a.asname or a.name) == name for a in node.names):
                return False
        elif isinstance(node, ast.Name) and node.id == name and \
                not isinstance(node.ctx, ast.Load):
            return False
    found = []
    name_binding_errors(tree, name, lambda node, what: found.append(node))
    return plain > 0 and all(isinstance(n, ast.alias) for n in found)


def corpus_generator_ada_errors(tree, pin_node):
    """Errors unless, in the parsed corpus generator, the name ADA is bound
    only by `pin_node` and read only as the first positional argument of
    fetch(); fetch
    is defined once at module level, never rebound and only ever called;
    build_ada() fetches ADA itself; no attribute is named ADA or fetch; and
    the file uses none of GENERATOR_FORBIDDEN_NAMES (but re.compile while
    `re` is bound only by `import re`), no attribute named modules, no
    `from sys import modules`, and no import of GENERATOR_FORBIDDEN_MODULES. What fetch() does with its argument is not
    checked."""
    src = CORPUS_GENERATOR
    errors = []

    def bad(node, what):
        errors.append(f"{src}:{getattr(node, 'lineno', '?')}: {what}")

    fetch_calls = [n for n in ast.walk(tree) if isinstance(n, ast.Call)
                   and isinstance(n.func, ast.Name) and n.func.id == GENERATOR_FETCH]
    # ADA may be read only as fetch()'s first positional argument.
    ada_args = {id(c.args[0]) for c in fetch_calls
                if c.args and isinstance(c.args[0], ast.Name) and c.args[0].id == "ADA"}
    fetch_targets = {id(c.func) for c in fetch_calls}

    # fetch: one module-level def, no other binding, loaded only as a call.
    defs = [n for n in tree.body if isinstance(n, ast.FunctionDef)
            and n.name == GENERATOR_FETCH]
    if len(defs) != 1:
        errors.append(f"{src}: needs exactly one module-level def {GENERATOR_FETCH}(), "
                      f"found {len(defs)}")
    name_binding_errors(
        tree, GENERATOR_FETCH,
        lambda node, what: None if defs and node is defs[0] else bad(node, what))
    name_binding_errors(tree, "ADA", bad)

    fetchers = [n for n in tree.body if isinstance(n, ast.FunctionDef)
                and n.name == GENERATOR_ADA_FETCHER]
    fetches = [n for f in fetchers for n in ast.walk(f)
               if isinstance(n, ast.Call) and isinstance(n.func, ast.Name)
               and n.func.id == GENERATOR_FETCH]
    if len(fetchers) != 1 or not fetches:
        errors.append(f"{src}: no single {GENERATOR_ADA_FETCHER}() that downloads "
                      "the ada archive with fetch(ADA, ...)")
    for call in fetches:
        if not (call.args and isinstance(call.args[0], ast.Name)
                and call.args[0].id == "ADA"):
            bad(call, f"{GENERATOR_ADA_FETCHER}() fetches something other than ADA "
                "itself")

    pin_target = pin_node.targets[0]
    allowed_attributes = (GENERATOR_ALLOWED_ATTRIBUTES
                          if only_plain_import_binds(tree, "re") else frozenset())
    for node in ast.walk(tree):
        if isinstance(node, ast.Name):
            if node.id in GENERATOR_FORBIDDEN_NAMES:
                bad(node, f"uses {node.id}")
            if node.id == "ADA" and node is not pin_target and id(node) not in ada_args:
                bad(node, "binds or uses ADA other than as fetch()'s first argument")
            if node.id == GENERATOR_FETCH and id(node) not in fetch_targets:
                bad(node, "binds or uses fetch other than by calling it")
        elif isinstance(node, ast.Attribute):
            owner = node.value.id if isinstance(node.value, ast.Name) else None
            if node.attr in ("ADA", GENERATOR_FETCH):
                bad(node, f"uses an attribute named {node.attr}")
            elif node.attr in GENERATOR_FORBIDDEN_NAMES and \
                    (owner, node.attr) not in allowed_attributes:
                bad(node, f"uses .{node.attr}")
            elif node.attr == "modules":
                bad(node, "uses an attribute named modules")
        elif isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name.split(".")[0] in GENERATOR_FORBIDDEN_MODULES:
                    bad(node, f"imports {alias.name}")
        elif isinstance(node, ast.ImportFrom):
            if (node.module or "").split(".")[0] in GENERATOR_FORBIDDEN_MODULES:
                bad(node, f"imports from {node.module}")
            elif node.module == "sys" and any(a.name == "modules" for a in node.names):
                bad(node, "imports modules from sys")
    return errors


def pin_from_corpus_generator(text):
    """The ADA = {...} archive the URL corpus generator downloads, or None
    when it has none. "errors" lists a syntax error, a second module-level
    assignment or a non-literal ADA, and what corpus_generator_ada_errors()
    reports."""
    try:
        tree = ast.parse(text, filename=CORPUS_GENERATOR)
    except SyntaxError as e:
        return {"url": None, "sha256": None,
                "errors": [f"{CORPUS_GENERATOR}: does not parse ({e.msg}, line "
                           f"{e.lineno}); the check cannot read its ADA pin"]}
    pins = [n for n in tree.body
            if isinstance(n, ast.Assign) and len(n.targets) == 1
            and isinstance(n.targets[0], ast.Name) and n.targets[0].id == "ADA"]
    if not pins:
        return None
    errors = []
    if len(pins) > 1:
        errors.append(f"{CORPUS_GENERATOR}: ADA is assigned {len(pins)} times at "
                      "module level; keep one literal archive pin")
    pin = pins[0]
    if not isinstance(pin.value, ast.Dict):
        errors.append(f"{CORPUS_GENERATOR}: ADA is not a dict literal")
    errors.extend(corpus_generator_ada_errors(tree, pin))
    fields = {}
    if isinstance(pin.value, ast.Dict):
        # A ** unpack (a None key) or a computed key could set "url" or
        # "sha256" at run time to something other than the literal read here.
        if any(not (isinstance(k, ast.Constant) and isinstance(k.value, str))
               for k in pin.value.keys):
            errors.append(f"{CORPUS_GENERATOR}: ADA's dict literal has a ** unpack or "
                          "a key that is not a string constant")
        for key, value in zip(pin.value.keys, pin.value.values):
            if isinstance(key, ast.Constant) and isinstance(value, ast.Constant) \
                    and isinstance(value.value, str):
                fields.setdefault(key.value, []).append(value.value)
    urls, shas = fields.get("url", []), fields.get("sha256", [])
    return {"url": urls[0] if len(urls) == 1 else None,
            "sha256": shas[0] if len(shas) == 1 and re.fullmatch(HEX64, shas[0])
            else None,
            "errors": errors}


def build_pin(root):
    """The ada pins found in the build files (normally zero or one)."""
    pins = []
    module = read(root, MODULE_BAZEL)
    if module is not None:
        p = pin_from_module_bazel(module.decode("utf-8"))
        if p:
            pins.append(p)
    repos = read(root, REPOSITORIES_BZL)
    if repos is not None:
        p = pin_from_repositories_bzl(repos.decode("utf-8"))
        if p:
            pins.append(p)
    return pins


# Per-patch fields the tree cannot imply: written by hand into the record and
# carried over by --print.
PATCH_NOTES = ("upstream", "drop_when")


def recorded_patches(root):
    """{path: entry} of the patches in the committed record (for --print)."""
    raw = read(root, PIN_JSON)
    try:
        entries = json.loads(raw).get("patches", []) if raw is not None else []
    except (ValueError, AttributeError):
        return {}
    if not isinstance(entries, list):
        return {}
    return {e["path"]: e for e in entries if isinstance(e, dict) and "path" in e}


def implied_record(pin, build, root, notes=None):
    """The record the tree implies. A patch's notes (upstream, drop_when) come
    from `notes` ({path: entry}), or are None when absent there."""
    record = {
        "name": "ada",
        "version": pin["version"],
        "url": pin["url"],
        "sha256": pin["sha256"],
        "build_file": BUILD_FILE.replace(os.sep, "/"),
        "build_file_sha256": sha256_of(build) if build is not None else None,
    }
    # A record without patches keeps its original six keys.
    if pin.get("patches"):
        notes = notes or {}
        record["patches"] = []
        for path in pin["patches"]:
            data = read(root, path)
            entry = {"path": path, "sha256": sha256_of(data) if data is not None else None}
            for key in PATCH_NOTES:
                entry[key] = notes.get(path, {}).get(key)
            record["patches"].append(entry)
    return record


def patch_file_errors(pin, root):
    return [f"{pin['source']} applies {path} to ada but the file is missing"
            for path in pin.get("patches", []) if read(root, path) is None]


def record_for(root):
    """(record, errors): the record the tree's pin and BUILD file imply."""
    pins = build_pin(root)
    if len(pins) != 1:
        return None, [f"expected one ada pin in MODULE.bazel or bazel/repositories.bzl, "
                      f"found {len(pins)}"]
    pin = pins[0]
    errors = list(pin["errors"])
    build = read(root, BUILD_FILE)
    if build is None:
        errors.append(f"{pin['source']} pins ada but {BUILD_FILE} is missing")
    errors.extend(patch_file_errors(pin, root))
    record = implied_record(pin, build, root, recorded_patches(root))
    for entry in record.get("patches", []):
        for key in PATCH_NOTES:
            if entry[key] is None:
                entry[key] = ""
                print(f"WARNING: {PIN_JSON} has no {key} for {entry['path']}; "
                      "fill it in by hand", file=sys.stderr)
    return record, errors


def check(root):
    errors = []
    pins = build_pin(root)
    raw = read(root, PIN_JSON)
    build = read(root, BUILD_FILE)

    if build is not None and raw is None and pins:
        errors.append(f"{BUILD_FILE} exists but {PIN_JSON} is missing; every tree "
                      "that builds ada carries the record (write it with --print)")
    if not pins and raw is None:
        stray = ([BUILD_FILE] if build is not None else []) + sorted(
            os.path.relpath(p, root) for p in
            glob.glob(os.path.join(root, "third_party", "ada-*.patch")))
        if stray:
            errors.append(f"{', '.join(stray)} exist(s), but no ada pin is found in "
                          "MODULE.bazel or bazel/repositories.bzl (a rule whose name "
                          "this check cannot read?); remove them with the pin, or "
                          'name the rule "ada" literally')
            return errors
        print("ada-pin: no ada pin and no tools/sbom/ada-pin.json; nothing to check.")
        return errors
    if len(pins) > 1:
        errors.append("ada is pinned in both MODULE.bazel and bazel/repositories.bzl; "
                      "keep one pin")
        return errors
    if not pins:
        errors.append(f"{PIN_JSON} exists but neither MODULE.bazel nor "
                      "bazel/repositories.bzl pins ada; remove the record with the pin")
        return errors

    pin = pins[0]
    errors.extend(pin["errors"])
    if build is None:
        errors.append(f"{pin['source']} pins ada but {BUILD_FILE} is missing")
    errors.extend(patch_file_errors(pin, root))
    record = implied_record(pin, build, root)
    if raw is None:
        if build is None:
            errors.append(f"{pin['source']} pins ada {pin['version']} but {PIN_JSON} "
                          "is missing; write it with --print")
        return errors

    try:
        recorded = json.loads(raw)
    except ValueError as e:
        errors.append(f"{PIN_JSON}: not valid JSON ({e})")
        return errors
    if not isinstance(recorded, dict):
        errors.append(f"{PIN_JSON}: expected a JSON object")
        return errors

    for key, want in record.items():
        got = recorded.get(key)
        if key == "patches":
            errors.extend(patch_record_errors(got, want, pin["source"]))
            continue
        if got != want:
            where = {
                "version": pin["source"],
                "url": pin["source"],
                "sha256": pin["source"],
                "build_file_sha256": BUILD_FILE,
            }.get(key, "the expected record")
            errors.append(f"{PIN_JSON}: {key} is {got!r}, {where} implies {want!r}")
    if "patches" in recorded and "patches" not in record:
        errors.append(f"{PIN_JSON}: lists patches, but {pin['source']} applies none to ada")
    extra = sorted(set(recorded) - set(record) - {"patches"})
    if extra:
        errors.append(f"{PIN_JSON}: unknown keys {extra}")

    generator = read(root, CORPUS_GENERATOR)
    if generator is not None:
        gen = pin_from_corpus_generator(generator.decode("utf-8"))
        if gen is None:
            errors.append(f"{CORPUS_GENERATOR}: no ADA archive pin found")
        else:
            errors.extend(gen["errors"])
            if gen["url"] != record["url"]:
                errors.append(f"{CORPUS_GENERATOR}: downloads {gen['url']!r}, "
                              f"the build pins {record['url']!r}")
            if gen["sha256"] != record["sha256"]:
                errors.append(f"{CORPUS_GENERATOR}: archive sha256 {gen['sha256']!r}, "
                              f"the build pins {record['sha256']!r}")

    if not errors:
        print(f"ada-pin: {PIN_JSON} matches {pin['source']} (ada {pin['version']}"
              + (f" + {len(pin['patches'])} patch(es)" if pin["patches"] else "")
              + f") and {BUILD_FILE}"
              + (f", and {CORPUS_GENERATOR}" if generator is not None else ""))
    return errors


def patch_record_errors(got, want, source):
    """Errors for the record's "patches" list against the tree's patches."""
    if not isinstance(got, list):
        return [f"{PIN_JSON}: patches is {got!r}; {source} applies "
                f"{[w['path'] for w in want]!r} (write it with --print)"]
    errors = []
    got_paths = [g.get("path") if isinstance(g, dict) else None for g in got]
    want_paths = [w["path"] for w in want]
    if got_paths != want_paths:
        return [f"{PIN_JSON}: patches lists {got_paths!r}, {source} applies {want_paths!r}"]
    for g, w in zip(got, want):
        if g.get("sha256") != w["sha256"]:
            errors.append(f"{PIN_JSON}: patch {w['path']} sha256 is {g.get('sha256')!r}, "
                          f"the file is {w['sha256']!r}")
        upstream = g.get("upstream")
        if not (isinstance(upstream, str) and upstream.startswith("https://")):
            errors.append(f"{PIN_JSON}: patch {w['path']} needs an https upstream link")
        drop = g.get("drop_when")
        if not (isinstance(drop, str) and drop.strip()):
            errors.append(f"{PIN_JSON}: patch {w['path']} needs a drop_when condition")
        extra = sorted(set(g) - {"path", "sha256"} - set(PATCH_NOTES))
        if extra:
            errors.append(f"{PIN_JSON}: patch {w['path']} has unknown keys {extra}")
    return errors


def strip_pin(text):
    """Remove the ada pin (constants and http_archive) from a build file."""
    text = re.sub(r'^ADA_(VERSION|SHA)\s*=.*\n', "", text, flags=re.M)
    return re.sub(r'[ \t]*http_archive\(\s*name\s*=\s*"ada"\s*,.*?\n\s*\)\n', "", text,
                  flags=re.S)


def self_test(root):
    """Copy the files the check reads into scratch trees, break each one and
    require the check to fail; require it to pass on the untouched copy and
    on a tree with neither a pin nor a record."""
    files = [PIN_JSON, BUILD_FILE, MODULE_BAZEL, REPOSITORIES_BZL, CORPUS_GENERATOR]
    pins = build_pin(root)
    patches = pins[0]["patches"] if len(pins) == 1 else []
    files += patches
    if read(root, PIN_JSON) is None or len(pins) != 1:
        print("ada-pin self-test: this tree has no single ada pin with a record; "
              "nothing to prove.")
        return 0
    pin_file = pins[0]["source"]

    def edit(rel, fn):
        def apply(tree):
            path = os.path.join(tree, rel)
            with open(path, "rb") as f:
                data = f.read()
            with open(path, "wb") as f:
                f.write(fn(data))
        return apply

    def remove(*rels):
        def apply(tree):
            for rel in rels:
                path = os.path.join(tree, rel)
                if os.path.exists(path):
                    os.unlink(path)
        return apply

    def flip_last_byte(data):
        # A one-byte edit: change the last character before the final newline.
        i = len(data) - 2
        return data[:i] + bytes([data[i] ^ 0x01]) + data[i + 1:]

    def json_field(key, value):
        def fn(data):
            d = json.loads(data)
            d[key] = value
            return (json.dumps(d, indent=2) + "\n").encode()
        return fn

    def both(*fns):
        def apply(tree):
            for fn in fns:
                fn(tree)
        return apply

    cases = [
        ("unchanged tree", None, True),
        ("one-byte edit of third_party/ada.BUILD",
         edit(BUILD_FILE, flip_last_byte), False),
        ("third_party/ada.BUILD missing", remove(BUILD_FILE), False),
        ("record names another version", edit(PIN_JSON, json_field("version", "4.1.0")), False),
        ("record names another archive sha256",
         edit(PIN_JSON, json_field("sha256", "0" * 64)), False),
        ("pin moves to another archive sha256",
         edit(pin_file, lambda d: d.replace(json.loads(read(root, PIN_JSON))["sha256"].encode(),
                                            b"1" * 64)), False),
        ("record without a pin",
         edit(pin_file, lambda d: strip_pin(d.decode("utf-8")).encode()), False),
        ("pin without a record", remove(PIN_JSON), False),
        ("neither a pin nor a record (a revert)",
         both(edit(pin_file, lambda d: strip_pin(d.decode("utf-8")).encode()),
              remove(PIN_JSON, BUILD_FILE, *patches)), True),
        ("neither a pin nor a record, BUILD file left behind",
         both(edit(pin_file, lambda d: strip_pin(d.decode("utf-8")).encode()),
              remove(PIN_JSON, *patches)), False),
        # The ADA_* constants go too, so only the stray ada files are left.
        ("computed rule name, record deleted",
         both(edit(pin_file, lambda d: re.sub(rb"^ADA_(VERSION|SHA)\s*=.*\n", b"", re.sub(
             rb'name\s*=\s*"ada"', b'name = "a" + "da"', d, count=1), flags=re.M)),
              remove(PIN_JSON)), False),
    ]
    rec_sha = json.loads(read(root, PIN_JSON))["sha256"]

    def text_edit(fn):
        return edit(pin_file, lambda d: fn(d.decode("utf-8")).encode())

    def comment_old_hash(text):
        # The old hash survives in a comment above a changed real one.
        lines = text.split("\n")
        i = next(n for n, line in enumerate(lines) if rec_sha in line)
        lines[i:i + 1] = ["# " + lines[i].strip(), lines[i].replace(rec_sha, "1" * 64)]
        return "\n".join(lines)

    def insert_in_rule(line):
        def fn(text):
            out, n = re.subn(r'(\bname\s*=\s*"ada"\s*,[ \t]*\n)', lambda m: m.group(1) + line + "\n",
                             text, count=1)
            assert n == 1
            return out
        return fn

    def rebind_http_archive(text):
        load_form = f'load("{HTTP_BZL}", "http_archive")'
        rule_form = f'http_archive = use_repo_rule("{HTTP_BZL}", "http_archive")'
        if load_form in text:
            return text.replace(load_form, 'load("//bazel:other.bzl", "http_archive")')
        assert rule_form in text
        return text.replace(rule_form,
                            'http_archive = use_repo_rule("//bazel:other.bzl", "http_archive")')

    def two_element_urls(text):
        # The ada rule's one URL becomes a list with a second, non-literal
        # element: the check sees one "https://" string either way.
        m = re.search(r'http_archive\(\s*name\s*=\s*"ada"\s*,.*?\n\s*\)', text, re.S)
        assert m
        rule, n = re.subn(r'\burls\s*=\s*\[\s*("[^"]*")\s*,?\s*\]',
                          r"urls = [\1, ADA_MIRROR]", m.group(0), count=1)
        if not n:
            rule, n = re.subn(r'\burl\s*=\s*("[^"]*"\s*%\s*ADA_VERSION)',
                              r"urls = [\1, ADA_MIRROR]", m.group(0), count=1)
        assert n == 1
        return text[:m.start()] + rule + text[m.end():]

    cases += [
        ("http_archive rebound to another file", text_edit(rebind_http_archive), False),
        ("http_archive bound a second time",
         text_edit(lambda t: t + '\nhttp_archive = use_repo_rule("//bazel:other.bzl", '
                   '"http_archive")\n'), False),
        ("http_archive loaded a second time under its name",
         text_edit(lambda t: 'load("//bazel:other.bzl", http_archive = "my_rule")\n' + t),
         False),
        ("old hash in a comment above a changed pin", text_edit(comment_old_hash), False),
        ("second sha256 in the ada rule",
         text_edit(insert_in_rule(f'    sha256 = "{rec_sha}",')), False),
        ("second URL (a mirror) in the ada rule",
         text_edit(insert_in_rule('    urls = ["https://mirror.example/ada.tar.gz"],')), False),
        ("patches on the ada rule",
         text_edit(insert_in_rule('    patches = ["//third_party:ada.patch"],')), False),
        ("patch_cmds on the ada rule",
         text_edit(insert_in_rule('    patch_cmds = ["true"],')), False),
        ("files overlay on the ada rule",
         text_edit(insert_in_rule('    files = {"src/ada_idna.cpp": "//third_party:other.cpp"},')),
         False),
        ("strip_components on the ada rule", text_edit(insert_in_rule("    strip_components = 1,")),
         False),
        ("unknown attribute on the ada rule",
         text_edit(insert_in_rule('    some_future_attr = "x",')), False),
        ("**{...} splat in the ada rule",
         text_edit(insert_in_rule('    **{"patch_cmds": ["true"]},')), False),
        ("**NAME splat in the ada rule",
         text_edit(insert_in_rule("    **ADA_KW,")), False),
        ("*args splat in the ada rule",
         text_edit(insert_in_rule("    *ADA_ARGS,")), False),
        ("build_file_content on the ada rule",
         text_edit(insert_in_rule('    build_file_content = "",')), False),
        ("urls with a second element that is not a literal",
         text_edit(two_element_urls), False),
        ("record deleted, BUILD file kept", remove(PIN_JSON), False),
        ("ada declared by git_repository",
         text_edit(lambda t: re.sub(r'http_archive\((\s*name\s*=\s*"ada")', r"git_repository(\1",
                                    t, count=1)), False),
        ("unparsed rule named ada (name last), no record",
         both(text_edit(lambda t: strip_pin(t) + '\nnew_git_repository(\n'
                        '    remote = "https://github.com/ada-url/ada",\n    name = "ada",\n)\n'),
              remove(PIN_JSON)), False),
    ]
    if pin_file == REPOSITORIES_BZL:
        cases += [
            ("sha256 = ADA_SHA_NEXT",
             text_edit(lambda t: re.sub(r"\bsha256\s*=\s*ADA_SHA\b", "sha256 = ADA_SHA_NEXT", t)
                       + f'\nADA_SHA_NEXT = "{"1" * 64}"\n'), False),
            ("url % ADA_VERSION_NEXT",
             text_edit(lambda t: re.sub(r'(\burl\s*=\s*"[^"]*")\s*%\s*ADA_VERSION\b',
                                        r"\1 % ADA_VERSION_NEXT", t)
                       + '\nADA_VERSION_NEXT = "9.9.9"\n'), False),
        ]
    if patches:
        rec = json.loads(read(root, PIN_JSON))
        first = patches[0]

        def record_patch(key, value):
            def fn(data):
                d = json.loads(data)
                d["patches"][0][key] = value
                return (json.dumps(d, indent=2) + "\n").encode()
            return fn

        def drop_record_patches(data):
            d = json.loads(data)
            del d["patches"]
            return (json.dumps(d, indent=2) + "\n").encode()

        def strip_patch_attrs(text):
            return re.sub(r"^[ \t]*patch(es|_args)\s*=.*\n", "", text, flags=re.M)

        def bump(data, old, new, old_sha, new_sha):
            return (data.replace(b'"ada-' + old + b'"', b'"ada-' + new + b'"')
                    .replace(b"/v" + old + b".tar.gz", b"/v" + new + b".tar.gz")
                    .replace(b'ADA_VERSION = "' + old + b'"', b'ADA_VERSION = "' + new + b'"')
                    .replace(old_sha, new_sha))

        def bump_with_patch_kept(tree):
            # An ada bump in rule and record (and the corpus generator, when
            # present) that keeps the patch listed: a consistent tree passes.
            old, new = rec["version"].encode(), b"9.8.7"
            old_sha, new_sha = rec["sha256"].encode(), b"5" * 64
            for rel in (pin_file, CORPUS_GENERATOR):
                path = os.path.join(tree, rel)
                if os.path.exists(path):
                    with open(path, "rb") as f:
                        data = f.read()
                    bumped = bump(data, old, new, old_sha, new_sha)
                    assert bumped != data
                    with open(path, "wb") as f:
                        f.write(bumped)
            path = os.path.join(tree, PIN_JSON)
            with open(path) as f:
                d = json.load(f)
            d["version"] = new.decode()
            d["url"] = ARCHIVE_URL.format(version=new.decode())
            d["sha256"] = new_sha.decode()
            assert d["patches"]
            with open(path, "w") as f:
                f.write(json.dumps(d, indent=2) + "\n")

        cases += [
            ("ada bump in rule and record, patch kept", bump_with_patch_kept, True),
            ("one-byte edit of the patch file", edit(first, flip_last_byte), False),
            ("patch file missing", remove(first), False),
            ("record names another patch sha256", edit(PIN_JSON, record_patch("sha256", "3" * 64)),
             False),
            ("record names another patch path",
             edit(PIN_JSON, record_patch("path", "third_party/other.patch")), False),
            ("record without its patches", edit(PIN_JSON, drop_record_patches), False),
            ("record patch without an upstream link", edit(PIN_JSON, record_patch("upstream", "")),
             False),
            ("record patch without a drop condition",
             edit(PIN_JSON, record_patch("drop_when", " ")), False),
            ("record lists patches the build does not apply", text_edit(strip_patch_attrs), False),
            ("patches without patch_args",
             text_edit(lambda t: re.sub(r"^[ \t]*patch_args\s*=.*\n", "", t, flags=re.M)), False),
            ("patch_args -p0",
             text_edit(lambda t: t.replace('patch_args = ["-p1"]', 'patch_args = ["-p0"]')), False),
            ("patch from outside third_party",
             text_edit(lambda t: t.replace("//third_party:" + first[len("third_party/"):],
                                           "//bazel:" + first[len("third_party/"):])), False),
        ]
    if read(root, CORPUS_GENERATOR) is not None:
        cases.append(("corpus generator as committed", None, True))
        cases.append(("corpus generator downloads another archive",
                      edit(CORPUS_GENERATOR,
                           lambda d: d.replace(json.loads(read(root, PIN_JSON))["sha256"].encode(),
                                               b"2" * 64)), False))

        def after_ada(line):
            # A statement after the generator's ADA = {...} that changes it.
            def fn(data):
                text = data.decode("utf-8")
                m = re.search(r"^ADA\s*=\s*\{.*?^\}\n", text, re.S | re.M)
                assert m
                return (text[:m.end()] + line + "\n" + text[m.end():]).encode()
            return fn

        other = '{"url": "https://mirror.example/ada.tar.gz", "sha256": "%s"}' % ("4" * 64)
        for name, line in [
                ("ADA assigned again", "ADA = " + other),
                ("ADA assigned again, annotated", "ADA: dict = " + other),
                ("ADA's sha256 item assigned", 'ADA["sha256"] = "%s"' % ("4" * 64)),
                ("ADA updated", "ADA.update(" + other + ")"),
                ("ADA merged in place", "ADA |= " + other),
                ("ADA in a tuple assignment", "ADA, _ = " + other + ", None"),
                ("ADA rebound in a function", "def _f():\n    global ADA\n    ADA = {}"),
                ("ADA deleted", "del ADA"),
                ("ADA imported under its name", "from os import path as ADA"),
                ("ADA aliased, then item-assigned",
                 'pin = ADA\npin["sha256"] = "%s"' % ("4" * 64)),
                ("ADA rebound by a list target", "[ADA] = [{}]"),
                ("ADA redefined by def", "def ADA():\n    pass"),
                ("ADA redefined by class", "class ADA(dict):\n    pass"),
                ("ADA rebound through globals()", 'globals()["ADA"] = {}'),
                ("ADA rebound through setattr",
                 'setattr(sys.modules[__name__], "ADA", {})'),
                ("ADA changed through dict.update",
                 'dict.update(ADA, url="https://mirror.example/ada.tar.gz")'),
                ("ADA bound by a match capture", "match 1:\n    case ADA:\n        pass"),
                ("ADA rebound through exec", 'exec("ADA = {}")'),
                ("generator that does not parse", "ADA = = {}"),
                ("ADA item set through sys.modules",
                 'sys.modules[__name__].ADA["url"] = "https://mirror.example/ada.tar.gz"'),
                ("ADA read through getattr", 'getattr(sys.modules[__name__], "AD" + "A")'),
                ("ADA set through __setattr__",
                 'sys.modules[__name__].__setattr__("ADA", {})'),
                ("ADA rebound through builtins.exec",
                 'import builtins\nbuiltins.exec("ADA = {}")'),
                ("ADA rebound through builtins.globals",
                 'import builtins\nbuiltins.globals()["ADA"] = {}'),
                ("builtins reached through importlib",
                 'import importlib\nimportlib.import_module("builtins")'),
                ("importlib imported from", "from importlib import import_module as im"),
                ("fetch wrapped by a second def",
                 "_real = fetch\n\n\ndef fetch(spec, dest):\n    return _real(spec, dest)"),
                ("fetch rebound by assignment", "fetch = lambda spec, dest: dest"),
                ("ADA reached through fetch.__globals__",
                 'fetch.__globals__["ADA"] = {}'),
                ("__main__ imported through importlib",
                 'import importlib\nimportlib.import_module("__main__").ADA = {}'),
                ("fetch rebound through __main__",
                 "import __main__\n__main__.fetch = lambda spec, dest: dest"),
                ("fetch rebound through sys.modules",
                 "sys.modules[__name__].fetch = lambda spec, dest: dest"),
                ("modules imported from sys",
                 'from sys import modules\nmodules[__name__].fetch = None'),
                ("modules imported from sys under an alias",
                 'from sys import modules as m\nm[__name__].fetch = None'),
                ("sys.modules through an aliased sys",
                 'import sys as s\ns.modules[__name__].fetch = None'),
                ("re rebound, then .compile called",
                 'import builtins as re\nre.compile("ADA = {}", "x", "exec")'),
                ("re assigned, then .compile called",
                 're = __builtins__\nre.compile("ADA = {}", "x", "exec")'),
        ]:
            cases.append((name, edit(CORPUS_GENERATOR, after_ada(line)), False))

        def unpack_into_pin(data):
            text = data.decode("utf-8")
            m = re.search(r"^ADA\s*=\s*\{.*?^\}", text, re.S | re.M)
            assert m
            return (text[:m.end() - 1] + '    **GURL,\n' + text[m.end() - 1:]).encode()

        cases.append(("** unpack inside ADA's dict literal",
                      edit(CORPUS_GENERATOR, unpack_into_pin), False))
        cases.append(("ADA passed to fetch() by keyword",
                      edit(CORPUS_GENERATOR, lambda d: d.replace(
                          b'fetch(ADA, work / "dl/ada.tar.gz")',
                          b'fetch(spec=ADA, dest=work / "dl/ada.tar.gz")')), False))

        def ada_fetch_arg(replacement):
            def fn(data):
                old = b'fetch(ADA, work / "dl/ada.tar.gz")'
                assert data.count(old) == 1
                return data.replace(old, b"fetch(" + replacement + b', work / "dl/ada.tar.gz")')
            return fn

        rec_url = json.loads(read(root, PIN_JSON))["url"]
        for name, replacement in [
                ("ada fetched from a copy of ADA", b"dict(ADA)"),
                ("ada fetched from an unpacked copy of ADA", b"{**ADA}"),
                ("ada fetched from a dict literal",
                 b'{"url": "%s", "sha256": "%s"}' % (rec_url.encode(), b"4" * 64)),
                ("ada fetched from another pin", b"GURL"),
        ]:
            cases.append((name, edit(CORPUS_GENERATOR, ada_fetch_arg(replacement)), False))

    failures = 0
    for name, mutate, want_pass in cases:
        tree = tempfile.mkdtemp(prefix="ada-pin-self-test-")
        try:
            for rel in files:
                data = read(root, rel)
                if data is None:
                    continue
                os.makedirs(os.path.dirname(os.path.join(tree, rel)) or tree, exist_ok=True)
                with open(os.path.join(tree, rel), "wb") as f:
                    f.write(data)
            if mutate:
                mutate(tree)
            saved = sys.stdout
            sys.stdout = open(os.devnull, "w")
            try:
                errors = check(tree)
            finally:
                sys.stdout.close()
                sys.stdout = saved
        finally:
            shutil.rmtree(tree)
        passed = not errors
        ok = passed == want_pass
        failures += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: check "
              f"{'passes' if passed else 'fails'} (want {'pass' if want_pass else 'fail'})"
              + ("" if passed else f" [{errors[0]}]"))
    # --print writes exactly the committed record (JSON only) and exits 0.
    proc = subprocess.run([sys.executable, os.path.abspath(__file__), "--print",
                           "--root", root], capture_output=True)
    ok = proc.returncode == 0 and proc.stdout == read(root, PIN_JSON)
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} --print writes the committed record byte for byte "
          f"(exit {proc.returncode})")
    if failures:
        print(f"ada-pin self-test: {failures} case(s) wrong", file=sys.stderr)
        return 1
    print(f"ada-pin self-test: {len(cases) + 1} cases OK")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(
        os.path.dirname(os.path.abspath(__file__)))), help="tree to check")
    parser.add_argument("--print", action="store_true",
                        help="print the record the tree's pin and BUILD file imply "
                        "(exit 1 when the pin cannot be read); no check")
    parser.add_argument("--self-test", action="store_true",
                        help="run the check against broken copies of this tree")
    args = parser.parse_args()
    if args.self_test:
        return self_test(args.root)
    if args.print:
        # Only the JSON on stdout, so `--print > tools/sbom/ada-pin.json` works.
        record, errors = record_for(args.root)
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        if errors:
            return 1
        print(json.dumps(record, indent=2))
        return 0
    errors = check(args.root)
    for e in errors:
        print(f"ERROR: {e}", file=sys.stderr)
    if errors:
        print("ada-pin: the record and the build disagree. Change the pin, "
              "third_party/ada.BUILD and tools/sbom/ada-pin.json together, in "
              "both pagespeed-optimizer and mod_pagespeed.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

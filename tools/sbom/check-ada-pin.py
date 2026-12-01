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
  * when tools/url-corpus/generate.py is present, the ada archive it
    downloads to write the URL corpus.

A tree with neither an ada pin nor ada-pin.json passes: removing ada removes
both. A tree with only one of them fails.

The same file is carried, byte for byte, by both repositories.

Usage:
    tools/sbom/check-ada-pin.py               # check this repository
    tools/sbom/check-ada-pin.py --root DIR    # check another tree
    tools/sbom/check-ada-pin.py --print       # print the record the tree implies
    tools/sbom/check-ada-pin.py --self-test   # prove the check fails where it should

Exit status: 0 on a match (or no ada at all), 1 on any mismatch.
Python standard library only.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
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


def pin_from_module_bazel(text):
    """The `http_archive(name = "ada", ...)` block of MODULE.bazel, or None."""
    m = re.search(r'http_archive\(\s*name\s*=\s*"ada"\s*,(.*?)\n\)', text, re.S)
    if not m:
        return None
    block = m.group(1)
    sha = re.search(r'sha256\s*=\s*"([0-9a-f]{64})"', block)
    url = re.search(r'"(https://github\.com/ada-url/ada/archive/refs/tags/v([^"/]+)\.tar\.gz)"', block)
    prefix = re.search(r'strip_prefix\s*=\s*"ada-([^"]+)"', block)
    build = re.search(r'build_file\s*=\s*"//third_party:ada\.BUILD"', block)
    errors = []
    if not sha:
        errors.append("MODULE.bazel: the ada http_archive has no sha256")
    if not url:
        errors.append("MODULE.bazel: the ada http_archive has no ada-url/ada release URL")
    if url and prefix and prefix.group(1) != url.group(2):
        errors.append(f"MODULE.bazel: strip_prefix ada-{prefix.group(1)} does not match "
                      f"the URL's version {url.group(2)}")
    if not build:
        errors.append("MODULE.bazel: the ada http_archive does not use //third_party:ada.BUILD")
    return {
        "source": MODULE_BAZEL,
        "version": url.group(2) if url else None,
        "url": url.group(1) if url else None,
        "sha256": sha.group(1) if sha else None,
        "errors": errors,
    }


def pin_from_repositories_bzl(text):
    """ADA_VERSION / ADA_SHA from bazel/repositories.bzl, or None."""
    version = re.search(r'^ADA_VERSION\s*=\s*"([^"]+)"', text, re.M)
    sha = re.search(r'^ADA_SHA\s*=\s*"([0-9a-f]{64})"', text, re.M)
    archive = re.search(r'http_archive\(\s*name\s*=\s*"ada"\s*,(.*?)\n\s*\)', text, re.S)
    if not (version or sha or archive):
        return None
    errors = []
    if not version:
        errors.append("bazel/repositories.bzl: no ADA_VERSION constant")
    if not sha:
        errors.append("bazel/repositories.bzl: no ADA_SHA constant")
    if not archive:
        errors.append('bazel/repositories.bzl: no http_archive(name = "ada")')
    else:
        block = archive.group(1)
        if 'ada-url/ada/archive/refs/tags/v%s.tar.gz" % ADA_VERSION' not in block:
            errors.append("bazel/repositories.bzl: the ada http_archive does not fetch "
                          "the ada-url/ada release tag ADA_VERSION names")
        if "sha256 = ADA_SHA" not in block:
            errors.append("bazel/repositories.bzl: the ada http_archive does not use ADA_SHA")
        if 'Label("//third_party:ada.BUILD")' not in block:
            errors.append("bazel/repositories.bzl: the ada http_archive does not use "
                          "//third_party:ada.BUILD")
    v = version.group(1) if version else None
    return {
        "source": REPOSITORIES_BZL,
        "version": v,
        "url": ARCHIVE_URL.format(version=v) if v else None,
        "sha256": sha.group(1) if sha else None,
        "errors": errors,
    }


def pin_from_corpus_generator(text):
    """The ADA = {...} archive the URL corpus generator downloads, or None."""
    m = re.search(r'^ADA\s*=\s*\{(.*?)^\}', text, re.S | re.M)
    if not m:
        return None
    url = re.search(r'"url":\s*"([^"]+)"', m.group(1))
    sha = re.search(r'"sha256":\s*"([0-9a-f]{64})"', m.group(1))
    return {"url": url.group(1) if url else None, "sha256": sha.group(1) if sha else None}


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


def implied_record(pin, build):
    return {
        "name": "ada",
        "version": pin["version"],
        "url": pin["url"],
        "sha256": pin["sha256"],
        "build_file": BUILD_FILE.replace(os.sep, "/"),
        "build_file_sha256": sha256_of(build) if build is not None else None,
    }


def check(root, print_record=False):
    errors = []
    pins = build_pin(root)
    raw = read(root, PIN_JSON)
    build = read(root, BUILD_FILE)

    if not pins and raw is None:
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
    record = implied_record(pin, build)
    if print_record:
        print(json.dumps(record, indent=2))
    if raw is None:
        errors.append(f"{pin['source']} pins ada {pin['version']} but {PIN_JSON} is "
                      "missing; write it with --print")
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
        if got != want:
            where = {
                "version": pin["source"],
                "url": pin["source"],
                "sha256": pin["source"],
                "build_file_sha256": BUILD_FILE,
            }.get(key, "the expected record")
            errors.append(f"{PIN_JSON}: {key} is {got!r}, {where} implies {want!r}")
    extra = sorted(set(recorded) - set(record))
    if extra:
        errors.append(f"{PIN_JSON}: unknown keys {extra}")

    generator = read(root, CORPUS_GENERATOR)
    if generator is not None:
        gen = pin_from_corpus_generator(generator.decode("utf-8"))
        if gen is None:
            errors.append(f"{CORPUS_GENERATOR}: no ADA archive pin found")
        else:
            if gen["url"] != record["url"]:
                errors.append(f"{CORPUS_GENERATOR}: downloads {gen['url']!r}, "
                              f"the build pins {record['url']!r}")
            if gen["sha256"] != record["sha256"]:
                errors.append(f"{CORPUS_GENERATOR}: archive sha256 {gen['sha256']!r}, "
                              f"the build pins {record['sha256']!r}")

    if not errors:
        print(f"ada-pin: {PIN_JSON} matches {pin['source']} (ada {pin['version']}) "
              f"and {BUILD_FILE}"
              + (f", and {CORPUS_GENERATOR}" if generator is not None else ""))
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
              remove(PIN_JSON, BUILD_FILE)), True),
        ("neither a pin nor a record, BUILD file left behind",
         both(edit(pin_file, lambda d: strip_pin(d.decode("utf-8")).encode()),
              remove(PIN_JSON)), True),
    ]
    if read(root, CORPUS_GENERATOR) is not None:
        cases.append(("corpus generator downloads another archive",
                      edit(CORPUS_GENERATOR,
                           lambda d: d.replace(json.loads(read(root, PIN_JSON))["sha256"].encode(),
                                               b"2" * 64)), False))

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
    if failures:
        print(f"ada-pin self-test: {failures} case(s) wrong", file=sys.stderr)
        return 1
    print(f"ada-pin self-test: {len(cases)} cases OK")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(
        os.path.dirname(os.path.abspath(__file__)))), help="tree to check")
    parser.add_argument("--print", action="store_true",
                        help="print the record the tree's pin and BUILD file imply")
    parser.add_argument("--self-test", action="store_true",
                        help="run the check against broken copies of this tree")
    args = parser.parse_args()
    if args.self_test:
        return self_test(args.root)
    errors = check(args.root, print_record=args.print)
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

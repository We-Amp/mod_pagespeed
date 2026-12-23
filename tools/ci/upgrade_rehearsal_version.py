#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""The module version the upgrade rehearsal of pipeline-pr.yml installs.

Usage: upgrade_rehearsal_version.py PIN      PIN is X.Y.Z[-prerelease]

RELEASES in the environment holds the output of
`gh release list --json tagName,isDraft,isPrerelease`. Prints PIN when its
release (tag module-vPIN) is published. When PIN is newer than every published
final release, it is the version being cut and cannot have a release yet: prints
the newest final release. Exit status 1 when PIN has no release otherwise.
Self-test: tools/ci/test_upgrade_rehearsal_version.sh
"""
import json
import os
import re
import sys

PREFIX = "module-v"


def core(version):
    m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)(-[0-9A-Za-z.]+)?", version)
    return tuple(int(x) for x in m.groups()[:3]) if m else None


def pick(pin, releases):
    """(version, None) or (None, what is wrong)."""
    if core(pin) is None:
        return None, f"'{pin}' is not X.Y.Z[-prerelease]"
    published = [r for r in releases if not r["isDraft"] and r["tagName"].startswith(PREFIX)]
    if any(r["tagName"] == PREFIX + pin for r in published):
        return pin, None
    final = [v for v in (r["tagName"][len(PREFIX):] for r in published if not r["isPrerelease"])
             if core(v) and "-" not in v]
    if not final:
        return None, "no published module release found"
    newest = max(final, key=core)
    if core(pin) > core(newest):
        return newest, None
    return None, f"no release {PREFIX}{pin}, and it is not newer than {PREFIX}{newest}"


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    version, error = pick(sys.argv[1], json.loads(os.environ["RELEASES"]))
    if error:
        print(f"::error::upgrade rehearsal: {error}", file=sys.stderr)
        return 1
    print(version)
    return 0


if __name__ == "__main__":
    sys.exit(main())

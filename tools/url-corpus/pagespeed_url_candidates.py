#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Lists the .pagespeed. URLs written in the rewriter tests.

    python3 tools/url-corpus/pagespeed_url_candidates.py > candidates.txt

Scans resource_namer_test.cc and the other sources under
test/net/instaweb/rewriter/ for text shaped like a rewritten resource name
(NAME.pagespeed.ID.HASH.EXT, with optional experiment, options and signature
parts) and prints each distinct one on its own line, sorted. Text written as
a printf pattern (%s, %d) is skipped, and an attribute name in front of a
name (href=, src=) is dropped.

The list is the input of part 1 of the .pagespeed. URL stability data
(test/pagespeed/kernel/http/pagespeed_url_stability_test.cc, which keeps
only the candidates that decode); the test's header says how the data file
is written.
"""

import glob
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")

_TOKEN = re.compile(
    r"[A-Za-z0-9_.,+%/:~\-=!*;@&$]*\.pagespeed\.[A-Za-z0-9_.,+%~\-=!*;@&$]*")
_SHAPE = re.compile(r"\.pagespeed\.(?:[^.]+\.){2,4}[A-Za-z0-9]+$")
_ATTRIBUTE = re.compile(r"^[A-Za-z][A-Za-z0-9\-]*=")


def candidates():
    found = set()
    pattern = os.path.join(ROOT, "test", "net", "instaweb", "rewriter", "*.cc")
    for path in sorted(glob.glob(pattern)):
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        for match in _TOKEN.finditer(text):
            token = match.group(0).rstrip(".,;")
            if "%s" in token or "%d" in token:
                continue
            if not token.startswith(("http:", "https:")):
                token = _ATTRIBUTE.sub("", token)
            if _SHAPE.search(token):
                found.add(token)
    return sorted(found)


def main():
    for token in candidates():
        sys.stdout.write(token + "\n")


if __name__ == "__main__":
    main()

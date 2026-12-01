#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Writes the URL corpus as seed files for the GoogleUrl fuzz harness.

    python3 tools/url-corpus/fuzz_seeds.py CORPUS.tsv OUT_DIR

Each corpus row becomes one file in OUT_DIR, named after its id, in the
harness's input format (pagespeed/kernel/http/google_url_fuzz.cc): a shape
byte, then the input alone (0x00) or the base, a newline and the input
(0x01). A row whose base contains a newline cannot be written in that
format and is skipped. Existing files are left alone.
"""

import os
import re
import sys


def unescape(text):
    """The corpus escaping: \\\\ \\t \\n \\r and \\xHH."""
    out = bytearray()
    i = 0
    while i < len(text):
        c = text[i]
        if c != "\\":
            out += c.encode("utf-8")
            i += 1
            continue
        nxt = text[i + 1 : i + 2]
        if nxt == "\\":
            out.append(0x5C)
            i += 2
        elif nxt in ("t", "n", "r"):
            out.append({"t": 0x09, "n": 0x0A, "r": 0x0D}[nxt])
            i += 2
        elif nxt == "x" and re.fullmatch(r"[0-9a-fA-F]{2}", text[i + 2 : i + 4]):
            out.append(int(text[i + 2 : i + 4], 16))
            i += 4
        else:
            raise ValueError(f"bad escape at offset {i}: {text!r}")
    return bytes(out)


def main(argv):
    if len(argv) != 3:
        sys.exit(__doc__)
    corpus, out_dir = argv[1], argv[2]
    os.makedirs(out_dir, exist_ok=True)
    header_seen = False
    written = skipped = 0
    with open(corpus, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if line.startswith("#"):
                continue
            if not header_seen:
                header_seen = True
                continue
            row_id, base, data = line.split("\t")[:3]
            base_bytes = unescape(base)
            if b"\n" in base_bytes:
                skipped += 1
                continue
            if base:
                seed = b"\x01" + base_bytes + b"\n" + unescape(data)
            else:
                seed = b"\x00" + unescape(data)
            path = os.path.join(out_dir, f"corpus-{row_id}")
            if not os.path.exists(path):
                with open(path, "wb") as out:
                    out.write(seed)
                written += 1
    print(f"fuzz_seeds: wrote {written} seeds to {out_dir}, skipped {skipped}",
          file=sys.stderr)


if __name__ == "__main__":
    main(sys.argv)

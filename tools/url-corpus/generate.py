#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Generate the shared URL corpus (url-corpus-v2.tsv) from its inputs.

The corpus is one file, kept byte-identical in pagespeed-optimizer and
mod_pagespeed. This script is identical in both repositories too. It:

  1. downloads the pinned ada release (and, with --gurl, the pinned googleurl
     snapshot and the abseil release it compiles against) and verifies each
     archive's SHA-256;
  2. compiles ada_driver.cc (and gurl_driver.cc) with the host C++ compiler;
  3. downloads the pinned web-platform-tests urltestdata.json (SHA-256
     verified) and reads the inputs/ files;
  4. runs every input through the drivers and writes the corpus, its .sha256
     file and, with --gurl, the module's googleurl reference file.

Usage (from either repository root; README.md shows the container command):

  tools/url-corpus/generate.py            write the files into the tree
  tools/url-corpus/generate.py --check    regenerate into a scratch directory
                                          and fail unless every file in the
                                          tree is byte-for-byte the same

--gurl defaults to on in mod_pagespeed (the tree that ships the reference
file) and off in pagespeed-optimizer.
"""

import argparse
import hashlib
import http.client
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path

VERSION = "v2"
CORPUS_NAME = f"url-corpus-{VERSION}.tsv"
GURL_NAME = f"url-corpus-{VERSION}.gurl.tsv"

# Pinned sources. ada is the same release and archive the optimizer's
# MODULE.bazel pins; googleurl is the module's archive_override snapshot,
# built with system_icu=0 as the module builds it; abseil is the module's
# abseil-cpp release.
ADA = {
    "url": "https://github.com/ada-url/ada/archive/refs/tags/v4.1.1.tar.gz",
    "sha256": "ed818cfe260ec063e1f1d93fdafca4d158162ba515369bef085adc366a03a41c",
    "label": "ada 4.1.1",
}
GURL = {
    "url": "https://github.com/google/gurl/archive/"
    "e6c272102e0554e02c1bb317edff927ee56c7d0b.tar.gz",
    "sha256": "9b998fea702bfcfa7d8e763389e56a1e889f718a11ada6b7c4e8c77b43d5a999",
    "label": "googleurl e6c2721",
}
ABSEIL = {
    "url": "https://github.com/abseil/abseil-cpp/releases/download/"
    "20260817.0/abseil-cpp-20260817.0.tar.gz",
    "sha256": "f7e05179df39c45434cad433f5783840bb3788ef322976f9138bc6b72b3a107d",
    "label": "abseil-cpp 20260817.0",
}
WPT_COMMIT = "d29e99bec8fbf722fda01122834433e967427c6d"
# The base the WPT entries marked "relativeTo" are also resolved against.
WPT_RELATIVE_BASE = b"https://example.com/"
WPT = {
    "url": "https://raw.githubusercontent.com/web-platform-tests/wpt/"
    f"{WPT_COMMIT}/url/resources/urltestdata.json",
    "sha256": "24b83b7d2f1b29d041822c8b055c94f961caa7a284eaf019d0d5e040d7bd4bef",
}

# Input files, in row order. The first occurrence of a (base, input) pair
# wins, so a curated row keeps its source when another input repeats it.
SOURCES = [
    ("curated", "inputs/curated.txt"),
    ("wpt", None),
    ("module-edge", "inputs/module-edge.txt"),
    ("module-golden-rel", "inputs/module-golden-rel.txt"),
    ("module-tests", "inputs/module-tests.txt"),
    ("module-sweep", "inputs/module-sweep.txt"),
    ("long-host", "inputs/long-host.txt"),
]

# Sources whose input file names the class of each row (<class><TAB><base>
# <TAB><input>); generate.py fails when classify() disagrees.
CLASSED_SOURCES = ("curated", "long-host")

CLASSES = [
    "long-host",
    "non-web-scheme",
    "ipv6-host-form",
    "idn-host",
    "star-host",
    "space-in-host",
    "quote-in-userinfo",
    "pipe-in-path",
    "pct2e-in-segment",
    "pct2e2e-segment",
]

COLUMNS = ["id", "base", "input", "valid", "href", "class", "source"]
GURL_COLUMNS = ["id", "gurl_valid", "gurl_href"]

WPT_LICENSE = """\
The 3-Clause BSD License

Copyright © web-platform-tests contributors

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software
   without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE."""

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent

OPTIMIZER_DIR = Path("test/data/url")
MODULE_DIR = Path("test/pagespeed/kernel/http/testdata")


# ---------------------------------------------------------------- escaping --


def escape(data: bytes) -> str:
    """Field escape: printable ASCII stays, everything else is spelled out."""
    out = []
    for b in data:
        if b == 0x5C:
            out.append("\\\\")
        elif b == 0x09:
            out.append("\\t")
        elif b == 0x0A:
            out.append("\\n")
        elif b == 0x0D:
            out.append("\\r")
        elif 0x20 <= b <= 0x7E:
            out.append(chr(b))
        else:
            out.append(f"\\x{b:02x}")
    return "".join(out)


def unescape(text: str) -> bytes:
    """Inverse of escape(); unescaped non-ASCII text is taken as UTF-8."""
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


# -------------------------------------------------------------- classifier --

_SCHEME = re.compile(rb"^([A-Za-z][A-Za-z0-9+.\-]*):")
_WEB = (b"http", b"https")
# The schemes whose host the URL Standard reads as a domain.
_SPECIAL = (b"http", b"https", b"ws", b"wss", b"ftp", b"file")

# long-host: a host written this many bytes or longer, or a label with this
# many non-ASCII code points or more.
LONG_HOST_BYTES = 256
LONG_LABEL_CODE_POINTS = 64


def _scheme_of(data: bytes):
    m = _SCHEME.match(data)
    return (m.group(1).lower(), m.end()) if m else (None, 0)


def _strip(data: bytes) -> bytes:
    """Leading/trailing C0 and space trimmed, tab and newlines removed."""
    data = data.strip(bytes(range(0x21)))
    return data.replace(b"\t", b"").replace(b"\n", b"").replace(b"\r", b"")


def _ipv6_host_form(host: bytes) -> bool:
    """An IPv6 host written in a form parsers disagree on.

    The brackets percent-encoded (%5b, %5d), a % inside a bracketed host, or
    an embedded IPv4 part with a number written in octal or hex (a leading
    0, or 0x). A plain bracketed IPv6 address does not count.
    """
    if re.search(rb"%5[bdBD]", host):
        return True
    m = re.match(rb"\[([^\]]*)\]?", host)
    if not m:
        return False
    inner = m.group(1)
    if b"%" in inner:
        return True
    v4 = re.search(rb"(?:^|:)([0-9A-Za-z]+(?:\.[0-9A-Za-z]+){3})$", inner)
    return bool(v4) and any(
        len(n) > 1 and n.startswith(b"0") for n in v4.group(1).split(b"."))


def _long_host(host: bytes) -> bool:
    """A host (port left out) written LONG_HOST_BYTES or longer, or with a
    label of LONG_LABEL_CODE_POINTS or more non-ASCII code points, counted
    as the UTF-8 lead bytes (0xC0 to 0xFF) in it."""
    name = re.match(rb"\[[^\]]*\]?|[^:]*", host).group(0)
    if len(name) >= LONG_HOST_BYTES:
        return True
    return any(sum(1 for b in label if b >= 0xC0) >= LONG_LABEL_CODE_POINTS
               for label in name.split(b"."))


def classify(base, data: bytes) -> str:
    """Names the known difference class an input belongs to ("-" for none).

    Looks at the input text only (and at the base's scheme for a relative
    input), never at either parser's answer, so the class says what a row
    exercises, not how a parser treated it. The first matching class wins,
    in CLASSES order.
    """
    s = _strip(data)
    scheme, end = _scheme_of(s)
    base_scheme = _scheme_of(_strip(base))[0] if base is not None else None
    if scheme is None:
        scheme, rest, absolute = base_scheme, s, False
    else:
        rest, absolute = s[end:], True
    if scheme is None:
        return "-"
    if scheme not in _SPECIAL:
        return "non-web-scheme"

    authority = None
    if scheme == b"file":
        # A file URL has a host only after exactly two slashes.
        if re.match(rb"^[/\\]{2}", rest):
            rest = rest[2:]
            m = re.search(rb"[/\\?#]", rest)
            authority = rest[: m.start()] if m else rest
            rest = rest[m.start() :] if m else b""
    elif re.match(rb"^[/\\]{2}", rest) or (absolute and scheme != base_scheme):
        rest = rest.lstrip(b"/\\")
        m = re.search(rb"[/\\?#]", rest)
        authority = rest[: m.start()] if m else rest
        rest = rest[m.start() :] if m else b""
    if authority is not None and _long_host(authority.rpartition(b"@")[2]):
        return "long-host"
    if scheme not in _WEB:
        return "non-web-scheme"
    m = re.search(rb"[?#]", rest)
    path = rest[: m.start()] if m else rest

    userinfo, host = b"", b""
    if authority is not None:
        userinfo, _, host = authority.rpartition(b"@")

    if _ipv6_host_form(host):
        return "ipv6-host-form"
    if re.search(rb"[\x80-\xff]|%[89a-fA-F][0-9a-fA-F]", host):
        return "idn-host"
    if b"*" in host:
        return "star-host"
    if b" " in host or b"%20" in host:
        return "space-in-host"
    if b"'" in userinfo or b"%27" in userinfo:
        return "quote-in-userinfo"
    if b"|" in path:
        return "pipe-in-path"
    # A %2e inside a longer segment decides over a dot segment written with
    # %2e elsewhere in the same path: only the former serializes differently.
    dot_segment = False
    for seg in re.split(rb"[/\\]", path.lower()):
        if b"%2e" not in seg:
            continue
        if not re.fullmatch(rb"(\.|%2e){1,2}", seg):
            return "pct2e-in-segment"
        dot_segment = True
    return "pct2e2e-segment" if dot_segment else "-"


# ------------------------------------------------------------------ inputs --


def read_input_file(path: Path, curated: bool):
    rows = []
    for lineno, line in enumerate(path.read_text(encoding="utf-8").split("\n"), 1):
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        want = None
        if curated:
            if len(fields) != 3:
                sys.exit(f"{path}:{lineno}: expected <class><TAB><base><TAB><input>")
            want, fields = fields[0], fields[1:]
        if len(fields) != 2:
            sys.exit(f"{path}:{lineno}: expected <base><TAB><input>")
        base = unescape(fields[0]) if fields[0] else None
        rows.append((base, unescape(fields[1]), want, f"{path.name}:{lineno}"))
    return rows


def read_wpt(path: Path):
    rows = []
    expected = {}
    for entry in json.loads(path.read_text(encoding="utf-8")):
        if not isinstance(entry, dict):
            continue
        base = entry.get("base")
        base = base.encode("utf-8") if base is not None else None
        data = entry["input"].encode("utf-8")
        rows.append((base, data, None, "urltestdata.json"))
        if "relativeTo" in entry:
            # Written to be resolved against a base; also add each once
            # against one.
            rows.append((WPT_RELATIVE_BASE, data, None, "urltestdata.json"))
        else:
            want = None if entry.get("failure") else entry["href"].encode("utf-8")
            expected.setdefault((base, data), want)
    return rows, expected


# ------------------------------------------------------------------- build --


# A download is tried this many times, waiting 5, 10, 20, ... seconds in
# between; the SHA-256 check is never retried.
DOWNLOAD_ATTEMPTS = 4


def download(url: str) -> bytes:
    delay = 5
    for attempt in range(1, DOWNLOAD_ATTEMPTS + 1):
        try:
            with urllib.request.urlopen(url, timeout=120) as resp:
                return resp.read()
        except (OSError, http.client.HTTPException) as e:
            if attempt == DOWNLOAD_ATTEMPTS:
                sys.exit(f"download of {url} failed {attempt} times: {e}")
            print(f"download of {url} failed ({e}); retrying in {delay} s",
                  file=sys.stderr)
            time.sleep(delay)
            delay *= 2
    raise AssertionError("unreachable")


def fetch(spec, dest: Path) -> Path:
    if dest.exists() and hashlib.sha256(dest.read_bytes()).hexdigest() == spec["sha256"]:
        return dest
    dest.parent.mkdir(parents=True, exist_ok=True)
    data = download(spec["url"])
    got = hashlib.sha256(data).hexdigest()
    if got != spec["sha256"]:
        sys.exit(f"sha256 mismatch for {spec['url']}: got {got}, want {spec['sha256']}")
    dest.write_bytes(data)
    return dest


def extract(archive: Path, dest: Path) -> Path:
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    with tarfile.open(archive) as tar:
        for member in tar.getmembers():
            parts = Path(member.name).parts[1:]
            if not parts or member.issym() or member.islnk():
                continue
            if any(p == ".." for p in parts) or Path(member.name).is_absolute():
                sys.exit(f"unsafe path in {archive}: {member.name}")
            member.name = str(Path(*parts))
            # Paths and links are checked above; the "data" filter adds the
            # rest where this Python has it.
            if hasattr(tarfile, "data_filter"):
                tar.extract(member, dest, filter="data")
            else:
                tar.extract(member, dest)
    return dest


def run(cmd):
    print("+", " ".join(str(c) for c in cmd), file=sys.stderr)
    subprocess.run(cmd, check=True)


def build_ada(work: Path, cxx: str) -> Path:
    src = extract(fetch(ADA, work / "dl/ada.tar.gz"), work / "src/ada")
    out = work / "bin/ada_driver"
    out.parent.mkdir(parents=True, exist_ok=True)
    run([cxx, "-std=c++20", "-O2", "-DNDEBUG", "-DADA_INCLUDE_URL_PATTERN=0",
         f"-I{src / 'include'}", str(src / "src/ada.cpp"),
         str(HERE / "ada_driver.cc"), "-o", str(out)])
    return out


def _bazel_srcs(build_file: Path, rule: str):
    text = build_file.read_text()
    m = re.search(r'cc_library\(\s*name = "%s",(.*?)\n\)' % rule, text, re.S)
    if not m:
        sys.exit(f"no cc_library {rule} in {build_file}")
    srcs = re.search(r"srcs = \[(.*?)\]", m.group(1), re.S)
    return re.findall(r'"([^"]+\.cc)"', srcs.group(1))


def build_gurl(work: Path, cxx: str) -> Path:
    src = extract(fetch(GURL, work / "dl/gurl.tar.gz"), work / "src/gurl")
    absl = extract(fetch(ABSEIL, work / "dl/abseil.tar.gz"), work / "src/abseil")
    # The url library's sources with the ASCII-only IDNA backend (the module
    # builds googleurl with system_icu=0), plus the base library.
    srcs = [src / "url" / f for f in _bazel_srcs(src / "url/BUILD", "url")]
    srcs.append(src / "url/url_idna_ascii_only.cc")
    srcs += [src / "base" / f for f in _bazel_srcs(src / "base/BUILD", "base")]
    out = work / "bin/gurl_driver"
    out.parent.mkdir(parents=True, exist_ok=True)
    run([cxx, "-std=c++20", "-O2", "-DNDEBUG", "-w", f"-I{src}",
         f"-I{src / 'polyfills'}", f"-I{absl}"]
        + [str(s) for s in sorted(set(srcs))]
        + [str(HERE / "gurl_driver.cc"), "-o", str(out)])
    return out


def drive(binary: Path, rows):
    lines = []
    for base, data, *_ in rows:
        lines.append("%d %s %s\n" % (
            0 if base is None else 1,
            (base or b"").hex() or "-",
            data.hex() or "-"))
    proc = subprocess.run([str(binary)], input="".join(lines).encode(),
                          stdout=subprocess.PIPE, check=True)
    results = []
    for line in proc.stdout.decode().split("\n")[: len(rows)]:
        flag, hexed = line.split(" ")
        results.append((flag == "V", b"" if hexed == "-" else bytes.fromhex(hexed)))
    if len(results) != len(rows):
        sys.exit(f"{binary.name}: {len(results)} results for {len(rows)} rows")
    return results


# ------------------------------------------------------------------ output --


def corpus_header(n_rows: int) -> str:
    lines = [
        f"url-corpus-{VERSION}: inputs to a URL parser and the answers ada 4.1.1",
        "gives (url_aggregator: valid, and href when valid).",
        "",
        "SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause",
        "Rows whose source is \"module-tests\" or \"module-golden-rel\" are taken",
        "from mod_pagespeed's tests (Apache-2.0; see its NOTICE). Other rows whose",
        "source is not \"wpt\": Copyright (c) 2024-2026 We-Amp B.V.",
        "Rows whose source is \"wpt\" are derived from web-platform-tests,",
        f"url/resources/urltestdata.json at commit {WPT_COMMIT},",
        "under the license below.",
        "",
        "Generated by tools/url-corpus/generate.py; do not edit by hand. The",
        f"file {CORPUS_NAME}.sha256 pins these bytes; tools/url-corpus/README.md",
        "describes the format, the sources and the classes.",
        f"Rows: {n_rows}. Fields are escaped: \\\\ \\t \\n \\r, and \\xHH for any other",
        "byte outside printable ASCII. An empty base means the input is parsed",
        "on its own.",
        "",
    ] + WPT_LICENSE.split("\n")
    return "".join(("# " + ln).rstrip() + "\n" for ln in lines)


def gurl_header(corpus_sha256: str) -> str:
    lines = [
        f"url-corpus-{VERSION} googleurl reference column: for each id in",
        f"{CORPUS_NAME}, the answer of the googleurl snapshot mod_pagespeed pins",
        "(e6c2721, system_icu=0): gurl_valid, and gurl_href (the spec) when valid.",
        "",
        "SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause",
        f"Same sources and licenses as {CORPUS_NAME} (see its header).",
        "Generated by tools/url-corpus/generate.py; do not edit by hand.",
        "",
        f"{CORPUS_NAME} sha256: {corpus_sha256}",
    ]
    return "".join(("# " + ln).rstrip() + "\n" for ln in lines)


def sha256_line(data: bytes, name: str) -> bytes:
    return f"{hashlib.sha256(data).hexdigest()}  {name}\n".encode()


def generate(work: Path, cxx: str, with_gurl: bool):
    rows, seen = [], set()
    wpt_expected = {}
    for source, rel in SOURCES:
        if source == "wpt":
            got, wpt_expected = read_wpt(fetch(WPT, work / "dl/urltestdata.json"))
        else:
            got = read_input_file(HERE / rel, curated=(source in CLASSED_SOURCES))
        for base, data, want, where in got:
            if (base, data) in seen:
                continue
            seen.add((base, data))
            cls = classify(base, data)
            if want is not None and want != cls:
                sys.exit(f"{where}: classified as {cls}, expected {want}")
            rows.append((base, data, cls, source))

    ada = drive(build_ada(work, cxx), rows)
    gurl = drive(build_gurl(work, cxx), rows) if with_gurl else None

    body = ["\t".join(COLUMNS) + "\n"]
    gbody = ["\t".join(GURL_COLUMNS) + "\n"]
    counts, wpt_off, differ = {}, 0, {}
    for i, (base, data, cls, source) in enumerate(rows):
        row_id = f"{i + 1:05d}"
        valid, href = ada[i]
        body.append("\t".join([
            row_id, escape(base or b""), escape(data), "1" if valid else "0",
            escape(href), cls, source]) + "\n")
        counts[(cls, source)] = counts.get((cls, source), 0) + 1
        key = (base, data)
        if source == "wpt" and key in wpt_expected:
            if wpt_expected[key] != (href if valid else None):
                wpt_off += 1
        if gurl is not None:
            gvalid, gspec = gurl[i]
            gbody.append("\t".join([row_id, "1" if gvalid else "0", escape(gspec)]) + "\n")
            if (gvalid, gspec) != (valid, href):
                differ[cls] = differ.get(cls, 0) + 1

    # Data rows are ASCII by construction; the header quotes the WPT license
    # verbatim, copyright sign included, so the file is UTF-8.
    corpus = corpus_header(len(rows)).encode("utf-8") + "".join(body).encode("ascii")
    files = {CORPUS_NAME: corpus,
             CORPUS_NAME + ".sha256": sha256_line(corpus, CORPUS_NAME)}
    if gurl is not None:
        gfile = (gurl_header(hashlib.sha256(corpus).hexdigest())
                 + "".join(gbody)).encode("ascii")
        files[GURL_NAME] = gfile
        files[GURL_NAME + ".sha256"] = sha256_line(gfile, GURL_NAME)

    print(f"rows: {len(rows)}", file=sys.stderr)
    for cls in CLASSES + ["-"]:
        per = {s: n for (c, s), n in counts.items() if c == cls}
        print(f"  class {cls}: {sum(per.values())} {dict(sorted(per.items()))}",
              file=sys.stderr)
    print(f"wpt rows where ada differs from the WPT expectation: {wpt_off}",
          file=sys.stderr)
    if gurl is not None:
        print(f"rows where googleurl and ada differ, by class: "
              f"{dict(sorted(differ.items()))}", file=sys.stderr)
    return files


def target_dir(root: Path) -> Path:
    if (root / "test/pagespeed/kernel/http").is_dir():
        return root / MODULE_DIR
    return root / OPTIMIZER_DIR


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true",
                    help="fail unless the files in the tree match a fresh run")
    ap.add_argument("--work", type=Path,
                    default=Path(tempfile.gettempdir()) / "url-corpus-work",
                    help="download and build directory (reused between runs)")
    ap.add_argument("--out", type=Path, help="write here instead of the tree")
    ap.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--gurl", dest="gurl", action="store_true", default=None)
    g.add_argument("--no-gurl", dest="gurl", action="store_false")
    args = ap.parse_args()

    tree = target_dir(ROOT)
    with_gurl = args.gurl if args.gurl is not None else tree == ROOT / MODULE_DIR
    files = generate(args.work, args.cxx, with_gurl)

    if args.check:
        bad = [n for n, data in files.items()
               if not (tree / n).is_file() or (tree / n).read_bytes() != data]
        for n in bad:
            print(f"DIFFERS: {tree / n}", file=sys.stderr)
        if bad:
            return 1
        print(f"OK: {len(files)} files in {tree} match a fresh run", file=sys.stderr)
        return 0

    out = args.out or tree
    out.mkdir(parents=True, exist_ok=True)
    for n, data in files.items():
        (out / n).write_bytes(data)
        print(f"wrote {out / n}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())

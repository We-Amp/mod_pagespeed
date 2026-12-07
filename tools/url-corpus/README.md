# URL corpus

`url-corpus-v2.tsv` is a table of inputs to a URL parser and the answers
[ada](https://github.com/ada-url/ada) 4.1.1 gives for them. pagespeed-optimizer
and mod_pagespeed carry the same file, byte for byte, so both products test
their URL handling against the same expected answers:

| Repository | Corpus |
|---|---|
| pagespeed-optimizer | `test/data/url/url-corpus-v2.tsv` |
| mod_pagespeed | `test/pagespeed/kernel/http/testdata/url-corpus-v2.tsv` |

Next to each copy, `url-corpus-v2.tsv.sha256` (`sha256sum` format) pins the
bytes. A checksum test in each repository fails when the file and its
`.sha256` disagree (optimizer: `//test/lib/base:url_corpus_checksum_test`;
module: `//test/pagespeed/kernel/http:url_corpus_checksum_test`).

mod_pagespeed also carries `url-corpus-v2.gurl.tsv` (with its own `.sha256`):
for each row, the answer of the googleurl snapshot the module builds against
(commit `e6c2721`, built with `system_icu=0`), for comparing the two parsers.
It is not part of the shared file.

The files are generated. Do not edit them by hand: change the inputs or the
generator, regenerate, and land the new files in both repositories.

## Format

UTF-8 text, LF line endings. Lines starting with `#` are comments: the header
names the sources and licenses and quotes the web-platform-tests license. The
first line after the comments is the column header; then one row per line,
fields separated by TAB:

| Column | Meaning |
|---|---|
| `id` | row number, five digits, from `00001` |
| `base` | the base URL; empty when `input` is parsed on its own |
| `input` | the string given to the parser |
| `valid` | `1` when ada parses `input` (against `base`, when there is one), else `0`; an invalid `base` makes the row invalid |
| `href` | ada's serialization (`get_href()` of `url_aggregator`) when valid; empty when not |
| `class` | the known difference class the input belongs to (below), or `-` |
| `source` | where the input comes from (below) |

The reference file has the columns `id`, `gurl_valid` and `gurl_href`, with the
same ids, meaning and escaping. Its header names the SHA-256 of the corpus it
was generated with, and the module's checksum test checks it, so the corpus
cannot be regenerated without its reference file.

Fields are escaped so that every row is printable ASCII: `\\` for a
backslash, `\t`, `\n` and `\r` for TAB, LF and CR, and `\xHH` (two lowercase
hex digits) for every other byte outside 0x20 to 0x7E. Non-ASCII input is
written as its UTF-8 bytes in `\xHH` form. The input files under `inputs/` use
the same escapes; there, unescaped non-ASCII text is read as UTF-8.

## Sources

Each (base, input) pair appears once; when two sources share one, the first
source in this list keeps it.

| `source` | Input file | What it is |
|---|---|---|
| `curated` | `inputs/curated.txt` | hand-written rows: at least three per class below (but `long-host`, which has its own source), IPv4 and IPv6 host forms, and characters that must stay safe when a URL is written into an HTML attribute |
| `wpt` | downloaded (pinned) | every test of web-platform-tests `url/resources/urltestdata.json` |
| `module-edge` | `inputs/module-edge.txt` | edge cases: escapes, dot segments, ports, IP hosts, whitespace and control characters, relative references |
| `module-golden-rel` | `inputs/module-golden-rel.txt` | relative references from the HTML and CSS inputs of mod_pagespeed's rewriter tests, resolved against a page URL |
| `module-tests` | `inputs/module-tests.txt` | string literals from mod_pagespeed's unit tests, parsed on their own (many are not URLs) |
| `module-sweep` | `inputs/module-sweep.txt` | four URL shapes with each ASCII character and a few percent-escapes placed in each component |
| `long-host` | `inputs/long-host.txt` | hand-written long hosts: IDNA labels of 63 to 200 non-ASCII code points and combining-mark runs of 2 to 500, in and out of canonical order (where ada's punycode and mark-ordering code paths change), and hosts on either side of the 1,024-byte host span the products accept, with a port, userinfo, percent-encoding or punycode next to or in them |

The web-platform-tests file is fetched at commit
`d29e99bec8fbf722fda01122834433e967427c6d` and checked against its SHA-256
(`24b83b7d…4bef`). For an entry with a `base`, the row has that base; an
entry without one is parsed on its own. The entries marked `relativeTo` (inputs
written to be resolved against a base) appear twice: once on their own and once
against the base `https://example.com/`.

## Classes

URL parsers differ on a few inputs. The `class` column marks the rows that
exercise one of the known differences, so a runner comparing two parsers can
tell an expected difference from a new one. A class says what a row
exercises, decided from the input alone; the runner decides the outcome. The
class comes from the input text (`classify()` in `generate.py`, and the base's
scheme for a relative input), never from a parser's answer; the first match
in this order wins:

| `class` | The input has |
|---|---|
| `long-host` | a special scheme (`http`, `https`, `ws`, `wss`, `ftp`, `file`) and a host, port left out, written 256 bytes or longer, or with a label of 64 or more non-ASCII code points (counted as the UTF-8 lead bytes, 0xC0 to 0xFF, in it). A `file` URL has a host only after exactly two slashes |
| `non-web-scheme` | a scheme other than `http` or `https` (`file:`, `data:`, `mailto:`, any non-special scheme), or is relative to such a base |
| `ipv6-host-form` | an IPv6 host in a form parsers disagree on: `%5b` or `%5d` (any case) in the host, a `%` inside a bracketed host, or an embedded IPv4 part with a number written in octal or hex (`[::1.2.3.04]`, `[::0x7f.0.0.1]`). A plain bracketed address is not in this class |
| `idn-host` | a host with non-ASCII characters, or with percent-encoded non-ASCII bytes |
| `star-host` | a `*` in the host |
| `space-in-host` | a space, or `%20`, in the host |
| `quote-in-userinfo` | a `'`, or `%27`, in the userinfo |
| `pipe-in-path` | a `\|` in the path |
| `pct2e-in-segment` | a `%2e` (any case) inside a path segment that is not a dot segment (`a%2eb`, `%2e%2e%2fc`) |
| `pct2e2e-segment` | a dot segment written with `%2e` (`%2e`, `%2e%2e`, `.%2e`, `%2e.`, any case), and no `%2e` inside another segment |

The runners hold a `long-host` row to one rule, read on two host spans. A
host span is what follows a special scheme's `:` and slashes up to the next
`/`, `\`, `?` or `#`, userinfo and port included: the span both products
bound to 1,024 bytes (`kMaxHostBytes` in the optimizer's
`lib/base/url_util.cc`, `HostSpanTooLong` in the module's
`pagespeed/kernel/http/google_url_ada.cc`). The written span is the input's,
as the product's own bound measures it before parsing; the href span is the
host span of ada's `href`. The product must refuse the row when either span
is longer than 1,024 bytes, and must give ada's answer otherwise. Any other
answer fails; no row has an override for it.

## Licenses

Rows whose `source` is `wpt` are derived from
[web-platform-tests](https://github.com/web-platform-tests/wpt), Copyright ©
web-platform-tests contributors, under the 3-Clause BSD License; the corpus
header quotes the license text in full. The inputs of the `module-tests` and
`module-golden-rel` rows are taken from mod_pagespeed's tests (Apache-2.0; see
its NOTICE). Everything else here is Apache-2.0, Copyright (c) 2024-2026
We-Amp B.V. The corpus files carry
`SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause`.

## Regenerating

`generate.py` downloads the pinned ada release (and, for the reference file,
the googleurl snapshot and the abseil release the module uses), verifies each
archive's SHA-256, compiles `ada_driver.cc` and `gurl_driver.cc` with the host
C++ compiler (`$CXX`, default `c++`; C++20, which for ada 4.1.1 means GCC 13 or
Clang 20 are known to work, GCC 11 is too old), runs every input through them
and writes the files. The
output depends on the pinned sources and the inputs only, not on the compiler
or the host.

Run it in a throwaway container from the repository root:

```sh
docker run --rm --name url-corpus-gen -v "$PWD:/src" -w /src ubuntu:24.04 bash -c '
  apt-get update -qq && apt-get install -y -qq g++ python3 ca-certificates >/dev/null &&
  python3 tools/url-corpus/generate.py --work /tmp/url-corpus-work'
```

A download that fails is tried again, up to four times in all, with a wait
of 5, 10 and 20 seconds; a SHA-256 mismatch is never retried.

`--check` regenerates into memory and fails unless every file in the tree
matches byte for byte. In mod_pagespeed the reference file is written too
(`--gurl` is the default there); in pagespeed-optimizer it is not. The script
prints the row count per class and source, the number of web-platform-tests
rows where ada's answer differs from the test's expectation, and, with the
reference file, the number of rows where the two parsers differ, by class.

## Tests and fuzzing that read the corpus (mod_pagespeed)

- `//test/pagespeed/kernel/http:url_corpus_test` runs every row through
  `GoogleUrl` on each URL parser: googleurl must give `gurl_valid`/`gurl_href`,
  ada `valid`/`href`; a `long-host` row is held to the long-host rule on
  ada, and on googleurl to its own: the reference file's answer is ada's,
  or a refusal when the input's host holds a non-ASCII byte (the module
  builds googleurl with `system_icu=0`, which has no IDNA; it also puts no
  bound on the host span, so a URL over 1,024 bytes is ada's answer). It
  also checks that a valid http(s) URL's spec parses again to itself, and
  that the C++ class rule used by the fuzz harness
  (`pagespeed/kernel/http/url_difference_class.cc`) gives every row its
  `class`. The fuzz harness's differential mode compares a long host as a
  short one (`UrlDifferenceClassWithoutLongHost()`), allowing only ada's
  1 KB refusal.
- `fuzz_seeds.py CORPUS OUT_DIR` writes the rows as seeds for the fuzz harness
  `//pagespeed/kernel/http:google_url_fuzz`.
- `pagespeed_url_candidates.py` lists the `.pagespeed.` URLs written in the
  rewriter tests, the input of part 1 of
  `test/pagespeed/kernel/http/testdata/pagespeed-url-stability-v1.tsv` (see
  `pagespeed_url_stability_test.cc` for how that file is written).

## Versions

A change to the rows is a new version: the next one, `url-corpus-v3.tsv`
(with its `.sha256`), replaces `url-corpus-v2.tsv` in both repositories on
the same day, and the old files are deleted in the same changes. Row ids stay
put for the rows a version keeps: a new source goes at the end of the list.

- v1: the first corpus.
- v2: adds the `long-host` source and class. The rows of v1 keep their ids
  and classes.

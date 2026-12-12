#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Print one release's section of RELEASE_NOTES.md (used for the GitHub release body).

  release_notes_section.py extract RELEASE_NOTES.md VERSION
  release_notes_section.py --self-test

A section starts at the line "# mod_pagespeed VERSION Release Notes" and runs to
the next top-level "# " heading outside a code fence. The heading line itself is not printed (the
release has its own title). A pre-release version such as 2.13.0-rc.1 falls
back to the section of 2.13.0 when it has none of its own (its "Status:" line
is dropped then, as it describes the final release). Exit status 0 with the
section on stdout; 1 when the section is missing or empty (nothing on stdout).
"""
import re
import sys


def extract(text, version):
    candidates = [version]
    base = version.split("-", 1)[0]
    if base != version:
        candidates.append(base)
    lines = text.splitlines()
    for v in candidates:
        head = re.compile(r"^# mod_pagespeed %s Release Notes\s*$" % re.escape(v))
        for i, line in enumerate(lines):
            if head.match(line):
                body, fence = [], None
                for nxt in lines[i + 1:]:
                    marker = nxt.lstrip()[:3]
                    if marker in ("```", "~~~"):
                        if fence is None:
                            fence = marker
                        elif marker == fence:
                            fence = None
                    elif fence is None and nxt.startswith("# "):
                        break
                    body.append(nxt)
                if v != version:
                    body = [b for b in body if not b.startswith("**Status:**")]
                out = "\n".join(body).strip("\n")
                if out.strip():
                    return out + "\n"
    return None


def self_test():
    notes = ("# mod_pagespeed 2.2.0 Release Notes\n\n**Status:** Stable\n\n## Fixed\n\n- a\n\n"
             "# mod_pagespeed 2.1.0 Release Notes\n\nold\n\n# mod_pagespeed 2.0.0 Release Notes\n\n\n")
    cases = [
        ("newest section, stops at the next title", extract(notes, "2.2.0"), "**Status:** Stable\n\n## Fixed\n\n- a\n"),
        ("middle section", extract(notes, "2.1.0"), "old\n"),
        ("pre-release falls back to its base version", extract(notes, "2.2.0-rc.1"), "## Fixed\n\n- a\n"),
        ("a shell comment inside a code fence does not end the section",
         extract("# mod_pagespeed 3.0.0 Release Notes\n\n```sh\n# Ubuntu/Debian\napt install x\n```\n\n~~~\n# tilde\n~~~\n\nafter\n\n# mod_pagespeed 2.9.0 Release Notes\n\nold\n", "3.0.0"),
         "```sh\n# Ubuntu/Debian\napt install x\n```\n\n~~~\n# tilde\n~~~\n\nafter\n"),
        ("missing version", extract(notes, "2.3.0"), None),
        ("empty section", extract(notes, "2.0.0"), None),
        ("2.2.0 does not match 2.2.01 or 12.2.0", extract("# mod_pagespeed 12.2.0 Release Notes\n\nx\n", "2.2.0"), None),
    ]
    bad = 0
    for desc, got, want in cases:
        ok = got == want
        bad += not ok
        print("%s   %s" % ("ok" if ok else "FAIL", desc))
        if not ok:
            print("     got %r want %r" % (got, want))
    print("release_notes_section self-test: %s" % ("%d failure(s)" % bad if bad else "all passed"))
    return 1 if bad else 0


def main(argv):
    if argv[1:] == ["--self-test"]:
        return self_test()
    if len(argv) == 4 and argv[1] == "extract":
        with open(argv[2], encoding="utf-8") as fh:
            section = extract(fh.read(), argv[3])
        if section is None:
            print("no RELEASE_NOTES.md section for %s" % argv[3], file=sys.stderr)
            return 1
        sys.stdout.write(section)
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))

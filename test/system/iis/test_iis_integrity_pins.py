# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""IIS system test: a page that one worker process sends protects the files it
names with an integrity hash in the other worker process too.

The application pool gets two worker processes. IIS hands new connections to
them in turn, and this test opens one per request. The files have names of
their own in every run, so nothing of them is stored or listed before.

Environment variables (optional; defaults match the standard lane):
    PAGESPEED_IIS_APPPOOL: application pool of the site (PageSpeedTestPool)
    PAGESPEED_IIS_SITE_CONFIG: the pagespeed.config in the root of the site
        (C:\\inetpub\\pagespeed_test\\pagespeed.config)
"""

import base64
import hashlib
import os
import re
import shutil
import subprocess
import time
import uuid

import pytest

APPPOOL = os.environ.get("PAGESPEED_IIS_APPPOOL", "PageSpeedTestPool")
SITE_ROOT = os.path.dirname(
    os.environ.get("PAGESPEED_IIS_SITE_CONFIG", r"C:\inetpub\pagespeed_test\pagespeed.config")
)
APPCMD = os.path.join(
    os.environ.get("SystemRoot", r"C:\Windows"), "system32", "inetsrv", "appcmd.exe"
)
SCRIPT = b"// Named with a hash.\nwindow.pinned   =   true;\n"
PLAIN = b"// Named without a hash.\nwindow.plain   =   true;\n"


def _appcmd(*args: str) -> str:
    out = subprocess.run([APPCMD, *args], capture_output=True, text=True, timeout=120)
    assert out.returncode == 0, f"appcmd {args}: {out.stdout!r} {out.stderr!r}"
    return out.stdout


def _worker_processes() -> set:
    return set(re.findall(r'WP "(\d+)"', _appcmd("list", "wp", f"/apppool.name:{APPPOOL}")))


@pytest.mark.iis_only
@pytest.mark.slow
@pytest.mark.timeout(300)
def test_a_page_protects_its_files_in_every_worker_process(client):
    if not os.path.isfile(APPCMD) or not os.path.isdir(SITE_ROOT):
        pytest.skip("needs the site on this machine")
    before = _appcmd("list", "apppool", APPPOOL, "/text:processModel.maxProcesses").strip()
    name = f"integrity_pins_{uuid.uuid4().hex}"
    directory = os.path.join(SITE_ROOT, "mod_pagespeed_test", name)
    url = f"/mod_pagespeed_test/{name}/"
    digest = base64.b64encode(hashlib.sha384(SCRIPT).digest()).decode()
    files = {
        "pinned.js": SCRIPT,
        "plain.js": PLAIN,
        "page.html": (
            "<!doctype html><html><head><title>Pins</title>"
            f'<script type="module" src="pinned.js" integrity="sha384-{digest}"></script>'
            '<script src="plain.js"></script></head><body></body></html>'
        ).encode(),
    }
    try:
        os.makedirs(directory)
        for file_name, body in files.items():
            with open(os.path.join(directory, file_name), "wb") as handle:
                handle.write(body)
        old = _worker_processes()
        _appcmd("set", "apppool", APPPOOL, "/processModel.maxProcesses:2")

        # Until both new processes run and send the optimized files. IIS starts
        # them before it ends the process they replace.
        optimized = 0
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline and (
            optimized < 20 or len(_worker_processes()) != 2 or old & _worker_processes()
        ):
            answers = [client.get(url + n) for n in ("pinned.js", "plain.js")]
            done = all(r.status == 200 and b"Named" not in r.body for r in answers)
            optimized = optimized + 1 if done else 0
            if not done:
                time.sleep(0.2)
        processes = _worker_processes()
        assert len(processes) == 2 and not old & processes, (old, processes)
        assert optimized >= 20, "the files were not optimized in both processes"

        assert client.get(url + "page.html").status == 200
        for _ in range(40):
            response = client.get(url + "pinned.js")
            assert response.status == 200
            assert response.body == SCRIPT, response.body
        assert _worker_processes() == processes, "a worker process was replaced"
        assert b"Named" not in client.get(url + "plain.js").body
    finally:
        _appcmd("set", "apppool", APPPOOL, f"/processModel.maxProcesses:{before}")
        shutil.rmtree(directory, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))

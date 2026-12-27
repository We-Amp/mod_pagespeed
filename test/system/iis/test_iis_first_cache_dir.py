# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""IIS system test: a new site has its disk cache from its first process on.

The module makes the cache directory of a site below its own cache directory
in ProgramData when it is missing. Each site here is new and has a worker
process of its own, so the first request starts the module without the
directory. Sites, application pools and directories are removed afterwards.
"""

import http.client
import json
import os
import re
import socket
import subprocess
import time
import uuid

import pytest

APPCMD = os.path.join(
    os.environ.get("SystemRoot", r"C:\Windows"), "system32", "inetsrv", "appcmd.exe"
)
CACHE_ROOT = r"C:\ProgramData\We-Amp\PageSpeed\cache"
PAGE = "<html><head><title>x</title></head><body><!-- a comment --><p>text</p></body></html>"


def _run(*args):
    out = subprocess.run(args, capture_output=True, text=True, timeout=120)
    assert out.returncode == 0, f"{args}: {out.stdout!r} {out.stderr!r}"


def _free_port():
    with socket.socket() as probe:
        probe.bind(("0.0.0.0", 0))
        return probe.getsockname()[1]


def _start_site(name):
    """Starts the site and returns its port. Another program can take the port
    between the look for a free one and the start, which then fails: it gets a
    new port."""
    for _ in range(5):
        port = _free_port()
        _run(APPCMD, "set", "site", name, f"/bindings:http/*:{port}:")
        done = subprocess.run([APPCMD, "start", "site", name],
                              capture_output=True, text=True, timeout=120)
        if done.returncode == 0:
            return port
        time.sleep(1)
    raise AssertionError(f"the site does not start: {done.stdout!r} {done.stderr!r}")


def _get(port, path, headers=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=90)
    try:
        conn.request("GET", path, headers={"Host": "localhost", **(headers or {})})
        response = conn.getresponse()
        return response, response.read().decode("utf-8", errors="replace")
    finally:
        conn.close()


def _wait_until_iis_serves(port):
    deadline = time.monotonic() + 60
    in_a_row = 0
    status = None
    while in_a_row < 3:
        assert time.monotonic() < deadline, f"the new site does not answer 200: {status}"
        try:
            status = _get(port, "/ready.html")[0].status
        except (OSError, http.client.HTTPException) as exc:
            status = repr(exc)
        in_a_row = in_a_row + 1 if status == 200 else 0
        time.sleep(0.5)


def _remove_tree(path):
    # The stopped worker process can hold the cache file a little longer.
    deadline = time.monotonic() + 30
    while os.path.exists(path) and time.monotonic() < deadline:
        subprocess.run(["cmd", "/c", "rmdir", "/s", "/q", path], capture_output=True, timeout=60)
        if os.path.exists(path):
            time.sleep(1)


@pytest.fixture
def new_site():
    """Makes a site with the given cache directory; returns its port."""
    if not os.path.exists(APPCMD):
        pytest.skip("needs appcmd")
    names = []
    remove = []
    if not os.path.isdir(CACHE_ROOT):
        # As the installer makes it.
        os.makedirs(CACHE_ROOT)
        _run("icacls", CACHE_ROOT, "/grant", "IIS_IUSRS:(OI)(CI)M")

    def make(cache_path):
        name = f"PageSpeedFirstCache{uuid.uuid4().hex[:8]}"
        root = rf"C:\inetpub\{name}"
        os.makedirs(root)
        remove.append(root)
        remove.append(cache_path)
        # ready.html is for the wait below: IIS may answer it from its own
        # cache afterwards, which must not happen to the page under test.
        for page in ("index.html", "ready.html"):
            with open(os.path.join(root, page), "w", encoding="ascii") as handle:
                handle.write(PAGE)
        names.append(name)
        _run(APPCMD, "add", "apppool", f"/name:{name}")
        _run(APPCMD, "add", "site", f"/name:{name}", f"/physicalPath:{root}",
             f"/bindings:http/*:{_free_port()}:", "/serverAutoStart:false")
        _run(APPCMD, "set", "site", name, f"/applicationDefaults.applicationPool:{name}")
        port = _start_site(name)
        # IIS can answer 500 until it has taken over the new site. The module
        # leaves a site alone without a configuration file, so it starts for
        # this site only after the file is written.
        _wait_until_iis_serves(port)
        with open(os.path.join(root, "pagespeed.config"), "w", encoding="ascii") as handle:
            handle.write(
                "pagespeed on\npagespeed RewriteLevel PassThrough\n"
                "pagespeed EnableFilters remove_comments\n"
                f'pagespeed FileCachePath "{cache_path}"\n'
                "pagespeed MessageBufferSize 200000\n"
                "pagespeed AdminPath /pagespeed_admin\n"
            )
        return port

    yield make
    for name in names:
        subprocess.run([APPCMD, "stop", "apppool", f"/apppool.name:{name}"],
                       capture_output=True, timeout=120)
        subprocess.run([APPCMD, "delete", "site", name], capture_output=True, timeout=120)
        subprocess.run([APPCMD, "delete", "apppool", name], capture_output=True, timeout=120)
    for path in remove:
        _remove_tree(path)


def _messages(port):
    response, text = _get(port, "/pagespeed_admin/message_history")
    assert response.status == 200, text
    return [entry.get("message", "") for entry in json.loads(text).get("messages", [])]


@pytest.mark.iis_only
def test_new_sites_use_their_disk_cache_from_the_first_process_on(new_site):
    paths = [rf"{CACHE_ROOT}\first-{uuid.uuid4().hex}" for _ in range(2)]
    sites = [(new_site(path), path) for path in paths]
    for port, path in sites:
        assert not os.path.exists(path)
        response, _ = _get(port, "/index.html")
        assert response.status == 200
        assert response.getheader("X-Page-Speed"), response.getheaders()

        messages = _messages(port)
        assert not [m for m in messages if "failed to start" in m or "Cannot use" in m], messages
        # The cache of this site, in the directory of this site.
        enabled = [m for m in messages if "CycloneCache enabled" in m]
        assert len(enabled) == 1, messages
        assert os.path.basename(path) in enabled[0], enabled
        stores = [n for n in os.listdir(path) if re.fullmatch(r"cyclone.*\.dat", n)]
        assert len(stores) == 1, os.listdir(path)


@pytest.mark.iis_only
def test_a_cache_directory_that_cannot_be_made_is_reported(new_site):
    blocked = rf"{CACHE_ROOT}\blocked-{uuid.uuid4().hex}"
    port = new_site(rf"{blocked}\site")
    # A file where the directory's parent should be.
    with open(blocked, "w", encoding="ascii"):
        pass
    try:
        # A visitor gets the page from IIS. The forwarding header makes this
        # a request that did not start on the server itself.
        for _ in range(2):
            response, text = _get(port, "/index.html", {"X-Forwarded-For": "203.0.113.5"})
            assert response.status == 200
            assert text == PAGE
        # The administrator, on the server itself, reads what is wrong.
        response, text = _get(port, "/index.html")
        assert response.getheader("X-Pagespeed-Init-Status") == "cache-path-create-failed", text
        assert os.path.basename(blocked) in text, text
    finally:
        os.remove(blocked)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))

# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Option headers of a request, in lower case, in front of an origin server.

HTTP header names ignore case, and over HTTP/2 they are always lower case.
The origin answers with a page without a <head> that lists the headers it
received: on nginx and Apache a server behind the strip-off.example.com host
(lane fixture strip_echo), on IIS the application page
/aspnet/request_headers.aspx.

The option headers are read, not taken out of the request: the origin receives
them too.
"""

import html
import http.client
import itertools
import os
import re
import threading
import time
from http.server import BaseHTTPRequestHandler

import pytest

from pagespeed_test_framework.closing_origin import ClosingOrigin

pytestmark = pytest.mark.not_envoy(
    reason="test_request_options_default.py covers Envoy, which hands every "
           "header name on in lower case")

_NAMES = ["pagespeedfilters", "PageSpeedFilters"]
# The core filter add_head is on for the IIS page, and off for strip-off, where
# RewriteLevel is PassThrough.
_ON_IIS = os.environ.get("PAGESPEED_SERVER_TYPE") == "iis"
_OPTION = "-add_head" if _ON_IIS else "+add_head"
_serial = itertools.count(time.monotonic_ns())


class _ListHeaders(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):  # noqa: N802 (http.server naming)
        items = "".join(
            f"<li>{html.escape(name.lower())}={html.escape(value)}</li>\n"
            for name, value in self.headers.items())
        body = f"<html><body><ul>\n{items}</ul></body></html>\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):  # quiet
        pass


@pytest.fixture(scope="module")
def page(server_config):
    """page(headers) -> (the body, the headers the origin received)."""
    origin = None
    if _ON_IIS:
        port, host = server_config.port, server_config.host
        path = "/aspnet/request_headers.aspx"
    else:
        if "PAGESPEED_STRIP_ECHO_PORT" not in os.environ:
            pytest.skip("requires lane fixture strip_echo")
        port = int(os.environ["PAGESPEED_STRIP_TAGS_PORT"])
        host, path = "strip-off.example.com", "/strip_echo/headers.html"
        origin = ClosingOrigin(
            ("127.0.0.1", int(os.environ["PAGESPEED_STRIP_ECHO_PORT"])),
            _ListHeaders)
        threading.Thread(target=origin.serve_forever, daemon=True).start()

    def _page(headers):
        connection = http.client.HTTPConnection(
            server_config.host, port, timeout=30)
        try:
            # A query of its own, so that no cache answers.
            connection.request("GET", f"{path}?n={next(_serial)}",
                               headers={"Host": host, **headers})
            response = connection.getresponse()
            body = response.read().decode()
        finally:
            connection.close()
        assert response.status == 200, body
        received = dict(
            line.split("=", 1) for line in re.findall(r"<li>(.*?)</li>", body))
        assert received, body
        return body, received

    yield _page
    if origin is not None:
        origin.shutdown()
        origin.server_close()


@pytest.mark.parametrize("name", _NAMES)
def test_option_header_takes_effect(page, name):
    assert ("<head" in page({})[0]) == _ON_IIS
    assert ("<head" in page({name: _OPTION})[0]) != _ON_IIS


def test_origin_receives_the_headers_of_the_client(page):
    received = page({"pagespeed-custom": "site value",
                     "pagespeedfilters": _OPTION})[1]
    assert received.get("pagespeed-custom") == "site value", received
    assert received.get("pagespeedfilters") == _OPTION, received


@pytest.mark.iis_only
@pytest.mark.parametrize("name", ["pagespeedrequestoptionoverride",
                                  "PageSpeedRequestOptionOverride",
                                  "modpagespeedrequestoptionoverride"])
def test_request_option_override_header(page, name):
    """RequestOptionOverride abc is set for this host (setup_iis_full.ps1)."""
    headers = {"Host": "request-option-override.example.com",
               "pagespeedfilters": _OPTION}
    assert "<head" in page(headers)[0]
    assert "<head" in page({**headers, name: "notabc"})[0]
    assert "<head" not in page({**headers, name: "abc"})[0]


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))

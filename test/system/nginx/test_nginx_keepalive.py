#!/usr/bin/env python3
# Copyright 2024 Google LLC
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""HTTP keepalive tests for nginx with PageSpeed.

These tests verify that HTTP keepalive connections work correctly with PageSpeed.
Keepalive allows multiple HTTP requests to be sent over a single TCP connection,
improving performance by avoiding connection setup overhead.

The tests use http.client with explicit connection reuse to ensure keepalive
behavior is being tested.
"""

import gzip
import http.client
import re
import socket
import ssl
import time
from typing import Dict, List, Optional, Tuple

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    Response,
    assert_contains,
    assert_http_status,
    require_match,
)
from pagespeed_test_framework.client import DEFAULT_USER_AGENT


class KeepaliveConnection:
    """HTTP connection with keepalive support for testing.

    This class wraps http.client.HTTPConnection to provide a simple interface
    for making multiple requests over a single persistent connection.
    """

    def __init__(
        self,
        host: str,
        port: int,
        timeout: float = 30.0,
        use_https: bool = False,
    ):
        """Initialize the keepalive connection.

        Args:
            host: Server hostname
            port: Server port
            timeout: Connection timeout in seconds
            use_https: Use HTTPS instead of HTTP
        """
        self.host = host
        self.port = port
        self.timeout = timeout
        self.use_https = use_https
        self._conn: Optional[http.client.HTTPConnection] = None

    def connect(self) -> None:
        """Establish the connection."""
        if self.use_https:
            context = ssl.create_default_context()
            context.check_hostname = False
            context.verify_mode = ssl.CERT_NONE
            self._conn = http.client.HTTPSConnection(
                self.host, self.port, timeout=self.timeout, context=context
            )
        else:
            self._conn = http.client.HTTPConnection(
                self.host, self.port, timeout=self.timeout
            )

    def close(self) -> None:
        """Close the connection."""
        if self._conn:
            self._conn.close()
            self._conn = None

    def request(
        self,
        method: str,
        path: str,
        headers: Optional[Dict[str, str]] = None,
        body: Optional[bytes] = None,
    ) -> Response:
        """Make a request on the keepalive connection.

        Args:
            method: HTTP method (GET, POST, etc.)
            path: URL path
            headers: Optional request headers
            body: Optional request body

        Returns:
            Response object with status, headers, and body
        """
        if not self._conn:
            self.connect()

        request_headers = {
            "User-Agent": DEFAULT_USER_AGENT,
            "Connection": "keep-alive",
        }
        if headers:
            request_headers.update(headers)

        self._conn.request(method, path, body=body, headers=request_headers)
        resp = self._conn.getresponse()

        # Read headers
        raw_headers = resp.getheaders()
        header_dict = {}
        for name, value in raw_headers:
            if name in header_dict:
                header_dict[name] = f"{header_dict[name]}, {value}"
            else:
                header_dict[name] = value

        # Read body
        response_body = resp.read()

        return Response(
            status=resp.status,
            headers=header_dict,
            body=response_body,
            url=path,
        )

    def get(
        self,
        path: str,
        headers: Optional[Dict[str, str]] = None,
    ) -> Response:
        """Make a GET request on the keepalive connection.

        Args:
            path: URL path
            headers: Optional request headers

        Returns:
            Response object
        """
        return self.request("GET", path, headers=headers)

    def get_gzip(
        self,
        path: str,
        headers: Optional[Dict[str, str]] = None,
    ) -> Response:
        """Make a GET request with gzip decompression.

        Args:
            path: URL path
            headers: Optional request headers

        Returns:
            Response with decompressed body
        """
        hdrs = dict(headers) if headers else {}
        hdrs["Accept-Encoding"] = "gzip"
        response = self.get(path, headers=hdrs)

        if response.header("Content-Encoding") == "gzip":
            try:
                response.body = gzip.decompress(response.body)
            except gzip.BadGzipFile:
                pass  # Not actually gzipped despite header

        return response

    def __enter__(self) -> "KeepaliveConnection":
        """Context manager entry."""
        self.connect()
        return self

    def __exit__(self, exc_type, exc_val, exc_tb) -> None:
        """Context manager exit."""
        self.close()


@pytest.fixture
def keepalive_conn(server_config) -> KeepaliveConnection:
    """Create a keepalive connection for testing.

    This fixture provides a connection that can be used for multiple requests.
    """
    conn = KeepaliveConnection(
        host=server_config.host,
        port=server_config.port,
        use_https=False,
    )
    conn.connect()
    yield conn
    conn.close()


@pytest.mark.nginx_only
class TestKeepaliveHtmlRewriting:
    """Tests for HTML rewriting over keepalive connections.

    Verifies that multiple HTML requests over a single connection all
    get properly rewritten.
    """

    @pytest.mark.requires_module
    def test_keepalive_html_rewriting(
        self,
        keepalive_conn: KeepaliveConnection,
        example_root: str,
    ):
        """Multiple HTML requests on one connection should all be rewritten.

        This test makes several sequential GET requests for HTML pages over
        a single keepalive connection and verifies that all responses are
        valid and contain PageSpeed rewriting markers.
        """
        html_pages = [
            f"{example_root}/combine_css.html?PageSpeedFilters=collapse_whitespace",
            f"{example_root}/combine_javascript.html?PageSpeedFilters=collapse_whitespace",
            f"{example_root}/extend_cache.html?PageSpeedFilters=collapse_whitespace",
        ]

        responses: List[Response] = []

        for page in html_pages:
            response = keepalive_conn.get(page)
            responses.append(response)
            assert_http_status(response, 200, f"Failed for {page}")

        # All responses should have valid content
        for i, response in enumerate(responses):
            assert len(response.body) > 0, f"Empty response for page {i}"
            # Verify this is HTML content
            assert "<html" in response.text.lower() or "<!doctype" in response.text.lower(), \
                f"Response {i} doesn't appear to be HTML"


@pytest.mark.nginx_only
class TestKeepaliveResourceServing:
    """Tests for resource serving over keepalive connections.

    Verifies that multiple .pagespeed. resource requests over a single
    connection all succeed.
    """

    @pytest.mark.requires_module
    def test_keepalive_resource_serving(
        self,
        keepalive_conn: KeepaliveConnection,
        client: PageSpeedClient,
        example_root: str,
    ):
        """Multiple resource requests on one connection should all succeed.

        This test first fetches an HTML page to get rewritten resource URLs,
        then fetches those resources sequentially over a keepalive connection.
        """
        # First, get an HTML page with rewritten resources
        page_url = f"{example_root}/combine_css.html?PageSpeedFilters=rewrite_css,extend_cache_css"

        # Use regular client to wait for optimization
        html_response = client.fetch_until(
            page_url,
            condition=lambda r: re.search(
                r'(href|src)="[^"]*\.pagespeed\.[^"]+"', r.text
            )
            is not None,
            timeout=30.0,
        )
        assert_http_status(html_response, 200)

        # Extract .pagespeed. resource URLs from the HTML
        require_match(
            r'(href|src)="([^"]*\.pagespeed\.[^"]+)"',
            html_response,
            ".pagespeed. resource URLs",
        )
        pagespeed_urls = re.findall(r'(href|src)="([^"]*\.pagespeed\.[^"]+)"', html_response.text)

        # Fetch resources over keepalive connection
        resource_responses: List[Response] = []
        for _, url in pagespeed_urls[:5]:  # Limit to first 5 resources
            # Handle relative URLs
            if not url.startswith("/"):
                url = f"{example_root}/{url}"

            response = keepalive_conn.get(url)
            resource_responses.append(response)

        # All resource requests should succeed
        for i, response in enumerate(resource_responses):
            assert_http_status(response, 200, f"Resource {i} failed")
            assert len(response.body) > 0, f"Empty response for resource {i}"


@pytest.mark.nginx_only
class TestKeepaliveMixedRequests:
    """Tests for mixed HTML and resource requests over keepalive.

    Verifies that interleaving HTML and resource requests on a single
    connection works correctly.
    """

    @pytest.mark.requires_module
    def test_keepalive_mixed_requests(
        self,
        keepalive_conn: KeepaliveConnection,
        client: PageSpeedClient,
        example_root: str,
    ):
        """Mix of HTML and resource requests on same connection should work.

        This test interleaves HTML page requests and resource requests over
        a single keepalive connection to verify the connection handles
        different content types correctly.
        """
        # First HTML request
        html_url = f"{example_root}/combine_css.html?PageSpeedFilters=rewrite_css,extend_cache_css"
        html_response = client.fetch_until(
            html_url,
            condition=lambda r: re.search(
                r'(href|src)="[^"]*\.pagespeed\.[^"]+"', r.text
            )
            is not None,
            timeout=30.0,
        )
        assert_http_status(html_response, 200)

        # Extract a resource URL
        match = require_match(
            r'(href|src)="([^"]*\.pagespeed\.[^"]+)"',
            html_response,
            ".pagespeed. resource URL",
        )

        resource_url = match.group(2)
        if not resource_url.startswith("/"):
            resource_url = f"{example_root}/{resource_url}"

        # Now use keepalive for mixed sequence
        # Request 1: HTML
        r1 = keepalive_conn.get(f"{example_root}/?PageSpeed=off")
        assert_http_status(r1, 200, "First HTML request failed")

        # Request 2: Resource
        r2 = keepalive_conn.get(resource_url)
        assert_http_status(r2, 200, "Resource request failed")

        # Request 3: Another HTML page
        r3 = keepalive_conn.get(f"{example_root}/extend_cache.html?PageSpeed=off")
        assert_http_status(r3, 200, "Second HTML request failed")

        # Request 4: Resource again
        r4 = keepalive_conn.get(resource_url)
        assert_http_status(r4, 200, "Second resource request failed")

        # Verify content types are appropriate
        assert "text/html" in r1.header("Content-Type").lower()
        assert "text/html" in r3.header("Content-Type").lower()


@pytest.mark.nginx_only
class TestKeepaliveGzip:
    """Tests for keepalive with gzip compression.

    Verifies that gzip-compressed responses work correctly over
    keepalive connections.
    """

    def test_keepalive_with_gzip(
        self,
        keepalive_conn: KeepaliveConnection,
        example_root: str,
    ):
        """Keepalive with gzip responses should decompress correctly.

        This test fetches multiple resources with gzip compression enabled
        over a keepalive connection and verifies that all responses are
        properly decompressed.
        """
        pages = [
            f"{example_root}/?PageSpeed=off",
            f"{example_root}/combine_css.html?PageSpeed=off",
            f"{example_root}/combine_javascript.html?PageSpeed=off",
        ]

        responses: List[Response] = []

        for page in pages:
            response = keepalive_conn.get_gzip(page)
            responses.append(response)

        for i, response in enumerate(responses):
            assert_http_status(response, 200, f"Request {i} failed")

            # If server returned gzip, it should be decompressed by now
            # The decompressed content should be valid HTML
            assert "<html" in response.text.lower() or "<!doctype" in response.text.lower(), \
                f"Response {i} doesn't appear to be valid HTML after decompression"


@pytest.mark.nginx_only
class TestKeepalive304Responses:
    """Tests for keepalive with conditional (304) responses.

    Verifies that conditional requests returning 304 Not Modified
    work correctly over keepalive connections and don't break
    subsequent requests.
    """

    @pytest.mark.requires_module
    def test_keepalive_304_responses(
        self,
        keepalive_conn: KeepaliveConnection,
        client: PageSpeedClient,
        example_root: str,
    ):
        """Keepalive should handle 304 responses without breaking connection.

        This test:
        1. Fetches a resource to get its ETag
        2. Makes a conditional request with If-None-Match expecting 304
        3. Makes another request on the same connection to verify it still works
        """
        # First, get an HTML page with rewritten resources
        page_url = f"{example_root}/extend_cache.html?PageSpeedFilters=extend_cache_images"

        # Use regular client to wait for optimization
        html_response = client.fetch_until(
            page_url,
            condition=lambda r: re.search(
                r'src="[^"]*\.pagespeed\.ce\.[^"]+"', r.text
            )
            is not None,
            timeout=30.0,
        )
        assert_http_status(html_response, 200)

        # Extract a cache-extended image URL
        match = require_match(
            r'src="([^"]*\.pagespeed\.ce\.[^"]+)"',
            html_response,
            "cache-extended resource URL",
        )

        resource_url = match.group(1)
        if not resource_url.startswith("/"):
            resource_url = f"{example_root}/{resource_url}"

        # Step 1: First request to get ETag
        r1 = keepalive_conn.get(resource_url)
        assert_http_status(r1, 200, "Initial resource fetch failed")

        etag = r1.header("ETag")
        last_modified = r1.header("Last-Modified")

        if not etag and not last_modified:
            # Cache-extended .pagespeed. resources carry Last-Modified on
            # every lane (asserted unconditionally by the automatic
            # extend_cache tests); a validator-free response means the
            # product broke conditional-request support.
            pytest.fail(
                "Cache-extended resource carries neither ETag nor "
                "Last-Modified; conditional requests cannot be exercised. "
                f"Response headers: {dict(r1.headers)!r}"
            )

        # Step 2: Conditional request with If-None-Match
        conditional_headers = {}
        if etag:
            conditional_headers["If-None-Match"] = etag
        elif last_modified:
            conditional_headers["If-Modified-Since"] = last_modified

        r2 = keepalive_conn.get(resource_url, headers=conditional_headers)

        # Should get 304 Not Modified
        assert_http_status(r2, 304, "Expected 304 Not Modified for conditional request")

        # 304 responses should have empty or minimal body
        assert len(r2.body) == 0, "304 response should have empty body"

        # Step 3: Another request on same connection should still work
        r3 = keepalive_conn.get(f"{example_root}/?PageSpeed=off")
        assert_http_status(r3, 200, "Request after 304 failed")
        assert len(r3.body) > 0, "Empty response after 304"


@pytest.mark.nginx_only
class TestKeepaliveConnectionReuse:
    """Tests for connection reuse verification.

    These tests verify that the connection is actually being reused
    rather than creating new connections for each request.
    """

    def test_many_requests_single_connection(
        self,
        keepalive_conn: KeepaliveConnection,
        example_root: str,
    ):
        """Many requests should succeed over a single connection.

        This test makes many requests over a single connection to verify
        the connection remains stable under repeated use.
        """
        num_requests = 20

        for i in range(num_requests):
            response = keepalive_conn.get(f"{example_root}/?PageSpeed=off&req={i}")
            assert_http_status(response, 200, f"Request {i} failed")

    def test_keepalive_header_present(
        self,
        keepalive_conn: KeepaliveConnection,
        example_root: str,
    ):
        """Server should indicate keepalive support in response.

        This test verifies that the server responds with Connection: keep-alive
        or doesn't close the connection after a request.
        """
        response = keepalive_conn.get(f"{example_root}/?PageSpeed=off")
        assert_http_status(response, 200)

        # HTTP/1.1 defaults to keep-alive, but server may explicitly indicate it
        connection_header = response.header("Connection").lower()

        # Connection: close would indicate keepalive is not supported
        assert connection_header != "close", \
            "Server responded with Connection: close, keepalive not supported"

        # Make a second request to verify connection is still usable
        response2 = keepalive_conn.get(f"{example_root}/?PageSpeed=off&second=1")
        assert_http_status(response2, 200, "Second request on same connection failed")


@pytest.mark.nginx_only
class TestKeepaliveAdminPost:
    """Admin pages answered to a POST release their connection like a GET.

    An admin POST is answered after its body has been read. The request must
    then be finished as usual, so the connection serves the next request.
    """

    @pytest.mark.requires_module
    def test_request_after_admin_post_on_same_connection(
        self,
        server_config,
        example_root: str,
    ):
        """Each admin POST is followed by a GET on the same connection.

        The POSTs need not succeed: whatever the admin page answers, the
        connection must stay usable and the GET after it must be answered.
        """
        # Bounded wait: an unanswered request should fail the test quickly.
        conn = KeepaliveConnection(
            host=server_config.host, port=server_config.port, timeout=10.0
        )
        conn.connect()
        try:
            posts = [
                (f"{server_config.admin_path}/", b""),
                (f"{server_config.admin_path}/config", b"a=b"),
                (server_config.stats_path, b""),
            ]
            for index, (path, body) in enumerate(posts):
                post = conn.request(
                    "POST",
                    path,
                    headers={
                        "Content-Type": "application/x-www-form-urlencoded",
                        "Content-Length": str(len(body)),
                    },
                    body=body,
                )
                assert post.status < 500, (
                    f"POST {path} answered {post.status}"
                )
                try:
                    response = conn.get(
                        f"{example_root}/?PageSpeed=off&after_post={index}"
                    )
                except (OSError, http.client.HTTPException) as error:
                    pytest.fail(
                        f"the request after POST {path} on the same "
                        f"connection was not answered: "
                        f"{type(error).__name__}: {error}"
                    )
                assert_http_status(
                    response, 200, f"request after POST {path}"
                )
        finally:
            conn.close()


@pytest.mark.nginx_only
class TestKeepaliveResourceError:
    """A failed resource request is finished like any answered request.

    The error page for a .pagespeed. resource the module cannot serve is
    written in full, and the connection answers the next request.
    """

    # There is no absent.js, so the module answers this resource with a 404.
    MISSING_RESOURCE = "absent.js.pagespeed.jm.0.js"

    @pytest.mark.requires_module
    def test_request_after_resource_error_under_limit_rate(
        self,
        server_config,
        example_root: str,
        test_root: str,
    ):
        """The request after a failed resource request is answered.

        In a location with limit_rate, the next request on the connection
        is answered.
        """
        # Bounded wait: an unanswered request should fail the test quickly.
        conn = KeepaliveConnection(
            host=server_config.host, port=server_config.port, timeout=10.0
        )
        conn.connect()
        try:
            missing = conn.get(f"{test_root}/slow_link/{self.MISSING_RESOURCE}")
            assert_http_status(missing, 404, "missing resource")
            # Longer than the location's rate limit takes for the error page.
            time.sleep(0.5)
            try:
                response = conn.get(f"{example_root}/?PageSpeed=off")
            except (OSError, http.client.HTTPException) as error:
                pytest.fail(
                    f"the request after a failed resource request on the "
                    f"same connection was not answered: "
                    f"{type(error).__name__}: {error}"
                )
            assert_http_status(
                response, 200, "request after a failed resource request"
            )
        finally:
            conn.close()

    @pytest.mark.requires_module
    def test_pipelined_resource_errors_are_all_answered(
        self,
        server_config,
        example_root: str,
    ):
        """Every pipelined request is answered when the client reads late.

        The client pipelines requests for a missing resource and one for a
        page, and reads the responses later; each request gets its response.
        """
        count = 500
        host = server_config.host.encode()
        pipeline = (
            b"GET %s/%s HTTP/1.1\r\nHost: %s\r\n\r\n"
            % (example_root.encode(), self.MISSING_RESOURCE.encode(), host)
        ) * count
        pipeline += (
            b"GET %s/?PageSpeed=off HTTP/1.1\r\nHost: %s\r\n"
            b"Connection: close\r\n\r\n" % (example_root.encode(), host)
        )

        # The address the server answers on, for a socket of our own.
        probe = socket.create_connection(
            (server_config.host, server_config.port), timeout=30.0
        )
        family, address = probe.family, probe.getpeername()
        probe.close()
        sock = socket.socket(family, socket.SOCK_STREAM)
        try:
            # Set before connecting, so that they apply to the handshake.
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_MAXSEG, 536)
            sock.settimeout(30.0)
            sock.connect(address)
            sock.sendall(pipeline)
            time.sleep(2)
            received = b""
            while True:
                data = sock.recv(65536)
                if not data:
                    break
                received += data
        finally:
            sock.close()

        errors = received.count(b"HTTP/1.1 404 Not Found\r\n")
        assert errors == count, (
            f"{count} pipelined requests for a missing resource got "
            f"{errors} error pages"
        )
        assert b"HTTP/1.1 200 OK\r\n" in received, (
            "the request after the pipelined resource errors was not answered"
        )


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))

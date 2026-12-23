# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""An origin server for tests that is gone once it is closed.

ThreadingHTTPServer.server_close() closes the listening socket only. A
connection that a proxy keeps alive stays open, and its handler thread goes on
answering: the next test module that starts an origin on the same port then
gets answers from the previous one.
"""

import socket
import threading
from http.server import ThreadingHTTPServer


class ClosingOrigin(ThreadingHTTPServer):
    """A ThreadingHTTPServer whose server_close() ends its connections too.

    Call shutdown() first, as for any server, so that none is accepted later.
    """

    daemon_threads = True

    def __init__(self, *args, **kwargs):
        self._connections = set()
        self._connections_lock = threading.Lock()
        super().__init__(*args, **kwargs)

    def process_request(self, request, client_address):
        with self._connections_lock:
            self._connections.add(request)
        super().process_request(request, client_address)

    def shutdown_request(self, request):
        with self._connections_lock:
            self._connections.discard(request)
        super().shutdown_request(request)

    def server_close(self):
        super().server_close()
        with self._connections_lock:
            for connection in self._connections:
                try:
                    connection.shutdown(socket.SHUT_RDWR)
                except OSError:  # the client closed it already
                    pass

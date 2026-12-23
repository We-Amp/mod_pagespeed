# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""When a reload of nginx is complete.

After SIGHUP nginx starts the new worker processes first and stops the old
ones a moment later. Until then both take requests, so one answer of the new
configuration does not mean that the next one has it too. A test that judges
single answers waits until the old workers are gone.

Both functions read an error log at level notice or below.
"""

import re
import time


def running_workers(error_log) -> set:
    """The process ids of the worker processes, as text."""
    text = error_log.read_text(errors="replace")
    return (set(re.findall(r"start worker process (\d+)", text))
            - set(re.findall(r"worker process (\d+) exited", text)))


def wait_until_gone(error_log, workers) -> None:
    """Waits for the end of these worker processes, those before the reload."""
    assert workers, "no worker processes to wait for"
    deadline = time.monotonic() + 20
    while left := workers & running_workers(error_log):
        assert time.monotonic() < deadline, f"old worker processes still run: {sorted(left)}"
        time.sleep(0.05)

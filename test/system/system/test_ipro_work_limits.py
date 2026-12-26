#!/usr/bin/env python3
# Copyright (c) 2026 We-Amp B.V.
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

"""A stylesheet that needs more rewrites than one request may start.

In-place optimization has to keep serving such a stylesheet complete, as it is
on disk, and not remember a partial result.
"""

import base64
import pathlib
import shutil
import time
import uuid

import pytest

from pagespeed_test_framework import PageSpeedClient, get_stat, require_status_ok

# More url()s than PageWorkBudget::Limits::contexts allows rewrites.
_TOO_MANY_IMAGES = 33000

_PNG = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNkYAAAAAYAAjCB"
    "0C8AAAAASUVORK5CYII="
)


def _stylesheet(num_images: int) -> str:
    return "".join(
        f".c{i}  {{  background:  url(i.png)  }}\n" for i in range(num_images)
    )


@pytest.mark.requires_stats
@pytest.mark.requires_fixture("doc_root_scratch")
class TestIproWorkLimits:
    @pytest.mark.timeout(300)
    def test_stylesheet_past_the_limit_is_served_as_written(
        self, client: PageSpeedClient, doc_root: pathlib.Path, stats_snapshot
    ):
        # A directory that the lanes let the tests write in.
        name = f"purge/ipro_work_limits_{uuid.uuid4().hex[:12]}"
        directory = doc_root / name
        directory.mkdir()
        try:
            (directory / "i.png").write_bytes(_PNG)
            small, large = _stylesheet(3), _stylesheet(_TOO_MANY_IMAGES)
            (directory / "small.css").write_text(small)
            (directory / "large.css").write_text(large)

            # In-place optimization works for a small one.
            client.fetch_until(
                f"/{name}/small.css",
                condition=lambda r: r.text.count("i.png.pagespeed.") == 3,
            )

            stat = "rewrite_budget_contexts_hits"
            before = get_stat(stats_snapshot(), stat)
            deadline = time.monotonic() + 120
            hits = 0
            # Two hits: the first attempt was not remembered.
            while hits < 2 and time.monotonic() < deadline:
                response = client.get(f"/{name}/large.css")
                require_status_ok(response, "large.css")
                assert response.text == large
                time.sleep(0.5)
                hits = get_stat(stats_snapshot(), stat) - before
            assert hits >= 2, f"{stat} moved by {hits}"

            response = client.get(f"/{name}/large.css")
            assert response.text == large
        finally:
            shutil.rmtree(directory, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))

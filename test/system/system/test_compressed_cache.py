#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Metadata-cache compression saves space on the root vhost.

Ported from: pagespeed/apache/system_tests/compressed_cache.sh
"""

import random

import pytest

from pagespeed_test_framework import PageSpeedClient


@pytest.mark.requires_stats
@pytest.mark.requires_fixture("compressed_metadata_cache")
class TestCompressedCache:
    """CompressedCache is racking up savings on the root vhost."""

    def test_compressed_cache_saves_space(
        self, client: PageSpeedClient, example_root: str, server_config, stats_snapshot
    ):
        names = ("compressed_cache_original_size", "compressed_cache_compressed_size")
        before = stats_snapshot()
        for name in names:
            assert name in before, f"statistic {name} missing from {server_config.stats_path}"

        # Put an entry into the metadata cache. The option gets a value that no
        # other request has, so the entry is not there yet. Only what this adds
        # is judged: small entries of other tests grow when they are compressed.
        client.fetch_until_contains(
            f"{example_root}/combine_css.html?PageSpeedFilters=combine_css"
            f"&PageSpeedJsInlineMaxBytes={random.randrange(10**6, 10**9)}",
            r"\.pagespeed\.cc\.",
            timeout=100.0,
        )
        after = stats_snapshot()
        original, compressed = (after[name] - before[name] for name in names)
        assert compressed < original, f"compressed={compressed} original={original}"
        assert compressed > 0, f"compressed={compressed}"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))

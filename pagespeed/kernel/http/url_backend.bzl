# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Shared settings for select() on //pagespeed/kernel/http:url_backend."""

# Every select() on the URL backend names each value (:url_backend_ada,
# :url_backend_gurl) and passes this as its no_match_error, so a value added
# to url_backend without its own branch fails the build instead of silently
# getting another parser's code.
URL_BACKEND_NO_MATCH = "no branch for this --//pagespeed/kernel/http:url_backend value"

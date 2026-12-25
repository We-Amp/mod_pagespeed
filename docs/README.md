# Documentation

Developer documentation for mod_pagespeed (the C++ Apache /
nginx / Envoy / IIS optimization engine). For an architecture overview and the
build/test workflow, start at the root [`CLAUDE.md`](../CLAUDE.md). Customer-facing
docs are not here: they live in the `pagespeed-optimizer` repo at
`website/src/content/docs/` (published to modpagespeed.com/docs/).

## Orientation

| Document | Purpose |
|----------|---------|
| [GLOSSARY.md](GLOSSARY.md) | Load-bearing terms (PSOL, IPRO, instaweb, ProxyFetch, DomainLawyer, beacon, CLFUS). |
| [../CLAUDE.md](../CLAUDE.md) | Architecture, build system, two source trees, testing, IIS internals. |
| [../DEVELOPER.md](../DEVELOPER.md) | Contributor setup: Docker dev container, native Linux deps, single-test examples. |

## Reference

| Document | Purpose |
|----------|---------|
| [test-catalog.md](test-catalog.md) | Per-platform test pass/skip catalog. |
| [operations-monitoring.md](operations-monitoring.md) | Rules for changing the Prometheus metrics. |
| [pagespeed-doctor.md](pagespeed-doctor.md) | The doctor's result codes, and how it is packaged. |
| [envoy-limitations.md](envoy-limitations.md) | Known Envoy limitations, and how its tests run. |
| [iis-limitations.md](iis-limitations.md) | IIS architecture and known limitations. |

The other files here only point to the guides on modpagespeed.com. They stay
because published release notes link to them.

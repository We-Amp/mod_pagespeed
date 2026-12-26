# pagespeed/system/

System-level abstractions shared by the Apache, Nginx, Envoy and IIS ports.
Provides cache management, admin UI, URL fetching, and the base factory and
server context that each port's own classes inherit from.

## Key Components

### SystemRewriteDriverFactory (`system_rewrite_driver_factory.cc`)

Base class for the Apache, Nginx (`NgxRewriteDriverFactory`), Envoy and IIS factories.
Manages shared-memory statistics, worker thread pools, fetcher allocation,
and `RootInit`/`ChildInit` lifecycle (Apache pre-fork model).

### Admin Console (`admin_site.h`, `admin_site.cc`)

Serves the `/pagespeed_admin/` pages. All handlers return JSON; the SPA
console is a single embedded HTML page generated from Vite build output
(`admin_console.html`). Endpoints include statistics, message history,
cache inspection, configuration dump, histograms, graphs, and cache purge.

`message_history` answers the process-wide message buffer after an optional
`since=<line cursor>` (the previous answer's `next`). With `grouped=1` it
folds the lines into `{level, template, count, last_ms[, recent]}` rows,
newest first: `MessageTemplate` (`admin_site.cc`) turns URLs into `URL`,
hexadecimal identifiers into `ID` and digit runs into `N`; the console's
`message-template.ts` implements the same rules, and both are tested against
`test/pagespeed/system/testdata/message_templates.tsv` -- change the rules in
both places and in that file together. `window_s=<1..86400>` adds `recent`,
the lines stamped within that many seconds of the server's clock (`now_ms`).
The grouped mode is GET/HEAD only, admits one read per admin site at a time
(429 `busy`) and is capped at 1 MiB (`"truncated":true`); the plain mode is
unchanged.

`?format=prometheus` on `statistics` (and on the statistics handlers) answers
in the Prometheus text format instead: a fixed table in
`prometheus_metrics.cc`, whose names are documented for users and pinned by
`test/pagespeed/system/testdata/prometheus_metrics.golden`. The rules for
changing it are in `docs/operations-monitoring.md`.

The `/v1/daemon/*` endpoints (`admin_daemon_handler.cc`) are a read-only
proxy to the optimizer daemon's management API: GET/HEAD only, upstream
paths from a compile-time table (a leaf is the one or two path segments
after the final `v1/daemon`), query parameters only through the table's
per-endpoint allow-list (every value validated and re-encoded
module-side; the raw client query string never reaches the daemon), a
fixed number of in-flight requests per endpoint (one; two on
`cache/content`, counted process-wide across every virtual host's
handler), 502 when the daemon is unreachable, and every response
`no-store`, `nosniff` and `Cross-Origin-Resource-Policy: same-origin`. The
cache leaves (`cache/urls`, `cache/alternates`, `cache/content`) answer 403 `whole_server_console_only` on a
per-virtual-host console -- the daemon's cache is shared across hosts; a
cached entry is named by `url` (path + query), `hostname` and `scheme`,
and a URL the daemon returns no record for answers 404 `no_record_returned`. The
`logs` leaf (the optimizer's recent log, `since`/`limit` cursors) is
whole-server only as well, and answers a read over the JSON cap with 502
`response_too_large` rather than `daemon_unreachable`. On a per-virtual-host console the `stats` and `cooldowns` leaves are narrowed by the module (`daemon_site_filter.cc`, the table's `site_filter` column): only the row of `serve_savings_by_host` named by the request's own site (`VouchedServeHost`, passed in as `AdminPage`'s `own_serve_host`; IIS and Envoy pass none, so their per-host consoles see no row) is kept and every other row is folded into `other`, and the rebuilt block is marked `"site"` (that host, `""` when none; the console uses it to pick the row), and `cooldowns` keeps only the entries whose `hostname` is that host (same host-name rule; each entry with only its known fields, typed as the optimizer writes them; `count` recomputed; of the other top-level keys only the booleans `enabled` and `query_values_hidden` are kept; entries are matched on the lookup host each entry was recorded for, not on the serving site's configuration, so a per-host list can include entries the site did not serve itself, never another site's own entries); an answer that is not a JSON object is 502 `daemon_unreachable`, an upstream error status is sent with `{"error":"daemon_error"}`; the whole-server console's answers are forwarded unchanged.
With `PublicAdminAccess` on, the read for a request that is not local
(`AdminRequestIsLocal`, the rule of the re-arm route too) carries
`X-PageSpeed-Public-Reader: 1`, set by the module and never copied from the
client's request. The optimizer then hides query values and refuses its log
and entries whose URL has a query with a 401, which the module answers as 403
`hidden_from_public_reader`. Shared reads (`health`, `stats`, `cooldowns`) are
shared between readers of the same kind only.
`cache/content` serves bytes only for image/png, image/jpeg, image/gif,
image/webp and image/avif on an upstream 200, and every one of its
responses carries a sandboxing CSP. The transport sits behind the
`DaemonReader` seam (`daemon_reader.h`), which takes a per-read response
cap (`kMaxJsonResponseBytes` 1 MiB, `kMaxContentResponseBytes` 16 MiB) and
reports why a read failed (`DaemonReadFailure`); the only implementation
is `UdsDaemonReader` (in the `curl_fetcher` target), which fetches over
the daemon's unix socket via `CurlUrlAsyncFetcher::FetchOverUnixSocket`
with a 5s timeout. Ports create the reader through the
`SystemServerContext::NewDaemonReader()` hook; the socket path comes from
the `DaemonApiSocketPath` option (Apache/nginx/Envoy; empty disables).

### Early flush on rule-pack hosts (Apache, `instaweb_context.cc`, `mod_instaweb.cc`)

On a host where `rule_packs` is enabled, `RulePackFile` is set and the pack has
a canonical rule with `link_header` set to `match` (`Pack::has_link_header_rule`, set by the
loader; `RulePackProvider::PackEditsLinkHeader()`; true until the file has been
looked at in the process), the Apache
output filter drops a FLUSH bucket that arrives before the first body byte has
been seen (`InstawebContext::FlushWouldSendEditableHeaders()`): passing it on
would make Apache send the origin's headers before the filter can repair the
`Link` header. Response headers therefore go out with the first body bytes or
at the end of the response, not on an early flush, so an origin that flushes
its headers early to start browser preloads loses that head start. Once the
body is known (HTML or not) flushes pass as usual.

### The in-place daemon arms decline HTML (`daemon_serve_arm.h`, `daemon_record_arm.h`)

On Apache, nginx and IIS the in-place serve arm declines every HTML entry:
`Serve` returns `kFallThrough` with reason `html-classic-chain` (serve class
original-declined; the port counts it in `ipro_daemon_fallthrough` like any
fall-through), and the module's own filter chain, which carries the rule
pack, rewrites the origin response. The in-place recorder refuses HTML with the same
reason, so nothing is stored or sent to the worker for it. No option
changes this for the in-place arms. CSS, JS and images are recorded and
served by the daemon as before. In steady state this recorder stores no HTML, so the
serve-class breakdown shows HTML requests as cold (no entry), not declined;
declined (`html-classic-chain`) appears only for a stale HTML entry, which
is ignored, never served.

HTML has its own, separate path: the HTML cache (`DaemonHtmlCache`, off by
default; `daemon_html_engine.h`), which can store and serve HTML pages and
Markdown copies. See https://modpagespeed.com/docs/html-cache/.

### Cache Path Management (`system_cache_path.cc`)

`SystemCachePath` encapsulates per-virtual-host cache sharing. Each file
cache path gets its own `CycloneCache` disk backend (with CLFUS eviction),
an optional `SharedMemLockManager` for inter-process coordination, and a
`PurgeContext` for `cache.flush`/`cache.purge` file watching. Falls back
to `ThreadSafeLockManager` (in-process only) when shared memory is
unavailable.

### LoopbackRouteFetcher (`loopback_route_fetcher.h`)

Routes resource fetches for hosts not in the `DomainLawyer` back to the
server's own IP and port. Essential for IPRO (In-Place Resource
Optimization) -- when PageSpeed needs to fetch a resource from the same
server, this fetcher ensures the request goes to the local backend rather
than making an external DNS-resolved request. Delegates to
`CurlUrlAsyncFetcher` as the backend.

### Other Notable Files

| File | Purpose |
|------|---------|
| `system_caches.cc` | Wires up LRU, file, Redis, Memcached, and shared-memory metadata caches |
| `curl_url_async_fetcher.cc` | libcurl-based async HTTP fetcher (used by Envoy and Apache/Nginx) |
| `circuit_breaker.cc` | Failure-counting circuit breaker for fetch resilience |
| `file_owner.cc` | `SetOwnerThroughDescriptor`: gives a cache directory (or plain file) the root process created to the workers' user; the path must be a plain file or directory, a symbolic link is left for the operator (Apache's and nginx's cache-directory hand-over). The Cyclone volume files are created for the workers' user by Cyclone itself (`SystemCaches::set_cache_file_owner`) |
| `system_server_context.cc` | Base server context with `ChildInit`, stats, cache flush |
| `in_place_resource_recorder.cc` | Records IPRO responses into the cache |
| `serve_host_names.cc` | The host a serve is recorded under in the optimizer's serve savings per host (`VouchedServeHost`): the request's host when it is one of the site's exact configured names, else the site's primary name, else none. Ports supply the names per request from the request's own configuration record (Apache: `ApacheConfiguredHostNames(request->server, main server, stated records)` -- a primary name counts only when the parsed configuration states a `ServerName` for that record, computed once per configuration in the post-config hook (`ApacheStatedServerNamesFromTree`); a name httpd derived, an inherited main-server name or an httpd placeholder is no name; nginx: `NgxConfiguredHostNames(r)`, the server block's server_name and its server_names entries except regular expressions). IIS supplies none yet (its sites' bindings are not read), so its serves carry no host; Envoy records no serves. |
| `daemon_site_filter.cc` | What a per-host admin console may see of the optimizer's answers: a strict jsoncpp reading (no repeated keys, bounded nesting), only the console's own site's row of `serve_savings_by_host`, 64-bit sums checked; fails closed |
| `admin_path_shortener.cc` | What a public admin console (PublicAdminAccess on) sees of server paths and internal addresses: the `/config` and `statistics?config` text, the module's message history (plain and grouped) and the optimizer log proxy (`v1/daemon/logs`, re-written by a strict jsoncpp reading; unreadable is 502 `daemon_unreachable`) keep only the last component of each path (`…/last`), and in server or socket options and URL hosts internal addresses become `[internal address]`. The same covers the cache page (backend statistics through `ShortenCacheBackendStatus`, which also masks the configured cache server hosts, the cache file list and summaries, and a cache entry lookup), the rule pack page's files, errors and warnings, and the server host the config, statistics and rule pack answers name (`MaskInternalHostPort`). Message lines (history and optimizer log) go through `ShortenServerMessage`: internal URL hosts, internal addresses that carry a port, and the cache server the module's Redis/memcached messages name are masked. A left-to-right tokenizer, not a pattern search: URLs keep their request path, wildcards and slashes inside words stay. Restricted consoles get the full text |
| `query_mask.cc` | The query values that a public console hides from a reader who does not come from the server itself (`public_admin_access && !request_is_local`): `MaskQueryValues` for one URL, by the same rule as the optimizer's own answers (keep the two and their test cases alike), `MaskQueryValuesInText` for messages, and `MaskUrlSecretsInConfig` for the configuration (http(s) queries, and user:password of any URL; wildcard patterns stay; runs before the path shortener, whose `[internal address]` holds a space). Used for the message history (plain and grouped), the purge set (per key, before the lines are joined) and the rule pack decision rows (`MaskQueryValuesInJson`); these answers carry `"query_values_hidden": true`. A cache entry lookup leaves out the dump of the entry instead |
| `rule_pack_store.cc` | `RulePackStore`, the per-process `RulePackProvider` of the `rule_packs` filter (owned by `SystemRewriteDriverFactory`, created on first use): packs read lazily in the serving process, keyed by canonical path with mtime, size and SHA-256, rechecked at most every 10 s, a failed reload keeps the last good pack; decision logs per (LogDir, pack id) |
| `shared_announcement_set.cc` | `SharedAnnouncementSet`, a small shared memory set of message keys (owned by `SystemRewriteDriverFactory`): the rule pack store asks it before it logs what is said once per pack version, so the processes of one server say it once; full or unavailable, each process logs for itself |
| `rule_pack_decision_log.cc` | The rule pack decision log: `<LogDir>/packs/<pack-id>/decisions-YYYY-MM-DD.jsonl`, one `write` per line on an append-only descriptor shared by all processes, per-process dedup, 50 MiB daily cap, 14 days kept |
| `system_thread_system.h` | Thread system with deferred thread-start support (for fork safety) |

## Testing

```bash
bazel test --config=clang-libstdcxx13 //test/pagespeed/system/...
```

Some tests require Redis and/or Memcached:
```bash
bazel test --config=clang-libstdcxx13 \
  --test_env=REDIS_PORT=6379 --test_env=REDIS_HOST=redis \
  --test_env=MEMCACHED_PORT=11211 --test_env=MEMCACHED_HOST=memcached \
  //test/pagespeed/system/...
```

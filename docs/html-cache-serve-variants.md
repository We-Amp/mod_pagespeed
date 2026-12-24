# HTML cache: serving Markdown copies (`DaemonHtmlCache serve-variants`)

> **Experimental.** The HTML cache (`DaemonHtmlCache` and the
> `DaemonHtmlCache*` settings) is experimental: its behaviour, counters and
> decision log may change between releases.

`DaemonHtmlCache serve-variants` lets Apache, nginx and IIS keep a copy of each
HTML page they serve and answer a request that prefers `text/markdown` with a
Markdown copy of that page, at the same URL. Browsers, search engines and every
request that does not ask for Markdown keep getting the HTML page.

The HTML cache is off by default, and serving is opt-in: nothing is stored or
served unless every step in "Turn it on" is done. The safe first step is
`report-only`, which only counts and logs (see "First step: report-only"
below), and `off` turns the HTML cache off entirely.

On IIS the notes in the IIS section below apply. Envoy has no HTML cache: in
`serve-variants` and `serve-cached-html` it counts HTML responses as
`daemon_html_unavailable`, and in `report-only` it does nothing.

## First step: report-only

`DaemonHtmlCache` is `off` by default on Apache, nginx, IIS and Envoy. Set
`report-only` first to see what could be cached:

```apache
ModPagespeedDaemonHtmlCache report-only
```

```nginx
pagespeed DaemonHtmlCache report-only;
```

On IIS, in the configuration file: `pagespeed DaemonHtmlCache report-only`.

- **What it does.** With an optimizer library configured (C API 1.14 or
  later, which publishes the HTML store policy), it judges each HTML response
  the module rewrites (a `200` with a body, not a `HEAD`) and counts whether
  the policy would store it (`daemon_html_evaluated`,
  `daemon_html_would_store`, `daemon_html_refused_<reason>`). It never stores
  or serves anything, never changes a response or its headers, and sends
  nothing to the optimizer worker. Without an optimizer library, and on
  Envoy, it does no HTML cache work: no per-request work, no HTML cache
  counters, no log line.
- **Agent-class counters are separate.** `daemon_html_agent_class_c1`, `_c3`
  and `_c4` count agent traffic on every server, Envoy included, with or
  without a library and whatever `DaemonHtmlCache` says: once per client
  request, for a `200` HTML page response or a Markdown answer, never a
  `HEAD`, and only where PageSpeed is on. Images, stylesheets and other
  responses are not counted. `AgentClassCounters off` turns them off.
- **What it costs** once turned on, on Apache, nginx and IIS with such a
  library:
  - For every request the module handles, images and stylesheets included:
    on nginx the main request's URL is parsed and its host checked; on
    Apache the handler, file, path info and query of the request are noted;
    on IIS the URL the request executes is read; and the request's
    `User-Agent` is classified against the built-in list of AI agent tokens
    for the decision log (counted only as above).
  - For each HTML response the module rewrites: the request's facts and the
    response's header lines are copied (as the origin sent them and as the
    server sends them; on Apache also a baseline, and a small per-response
    object is allocated), up to the first 1 MiB of the body is copied
    (what is above 64 KiB counts against the process's 64 MiB budget, of
    which such copies use at most half; without room, a page with a longer
    head is reported as `incomplete`), and
    the library classifies the response. With C API 1.15 or later the request
    policy (credentials, request headers, path) is also evaluated and the body
    is scanned for the values of listed analytics cookies the request carries.
  - Where `LogDir` is set, a decision log is written to
    `<LogDir>/daemon-html/decisions-YYYY-MM-DD.jsonl` (UTC date), at most 100
    lines per second per server process and about 50 MB per day, and day
    files are kept for 14 days, so at most about 700 MB per `LogDir`.
    Turning the mode off stops new lines but leaves the existing day files
    in place. Without `LogDir` the server logs a warning that the decision
    log is off.
  - The daily cap is shared by every server process and virtual host that
    writes to that `LogDir`. A burst of traffic can reach it early in the
    day, and that day's later decisions are then dropped: disk use stays
    bounded, and the drops (like those over the per-second limit) count in
    `daemon_html_log_dropped`.
  - Each decision line records the request's host and path. The path is cut
    at the query string, a fragment or `;` parameters, which are never
    written, but it is still a record of what was requested: treat the
    decision log like an access log.
- **Serving** (`serve-variants`, `serve-cached-html`) needs an optimizer
  library with C API 1.15 or later; see "What you need" below.

## What you need

The module alone does not produce the Markdown copy. A worker does, and the
module and the worker have to agree:

- The optimizer library installed with the module must publish C API 1.15 or
  later, on every server. Each stored page is bound to the target the request
  ran (on Apache the handler, file, path info and query; on IIS the URL after
  URL Rewrite) and carries the record of the policy it was stored under, which
  needs it. With an older library the module logs one warning and stays in
  `report-only`: nothing is stored or served, Markdown copies included.
- The optimizer worker must run with `--agent-optimize` and must derive the
  Markdown copies of pages this module stores. The worker derives the copy
  from the stored page alone: no browser runs, no request leaves the worker
  and no optimized HTML variant is written, whatever its `html_mode`.
  - An optimizer whose library publishes C API 1.17 states this itself
    (`derives_module_markdown` in `pagespeed-shared.conf`, read with
    `ps_read_shared_config_module_markdown`): it derives the copies in every
    `html_mode` but `off`, `full` (the default) included. `html_mode` then
    governs only the optimizer's own nginx front, so a worker that also
    serves that front keeps optimizing its HTML. Nothing more to set.
  - With an older optimizer (worker or library), the module falls back to the
    earlier rule: the worker must run with `--html-mode markdown-static` (or
    `markdown-rendered`). `html_mode` is a setting of the whole worker, not of
    one site. The Docker images set `--agent-optimize` with
    `PAGESPEED_AGENT_OPTIMIZE=true` but have no variable for the HTML mode
    yet, and they do not pass arguments through. Set the mode with the
    `html_mode` key in `pagespeed.json`, which the worker reads at start from
    the directory that holds its cache volume (the data directory, `/data` by
    default, in the images), or with `PATCH /v1/config` on the worker's
    management API (enabled with `PAGESPEED_API_PORT` or
    `PAGESPEED_API_SOCKET` in the images).
- The module needs `AgentOptimize on` and `DaemonHtmlCache serve-variants`.
  Set both: neither turns the other on. `AgentOptimize on` alone keeps its
  meaning (content negotiation, no stored pages), and a serve mode without
  `AgentOptimize on` stays in `report-only`, so turning on one never changes
  what a site serves until the operator turns on the other.
- `LogDir` is optional. Serving works without it; it only turns on the
  decision log (below).
- nginx must be 1.13.10 or later.

### What is missing, and how to fix it

When a piece is missing, the module logs one line for it, in this form:

    DaemonHtmlCache: agent serving is off: <what>; fix: <fix>

It logs one line per missing piece, so several can show at once. A line is
logged when the state changes (and, for the module's own settings, when the
configuration is loaded), not for each request. Each piece also has a
statistic, `daemon_html_serve_gap_<code>`: the time (Unix seconds) a virtual
host of this server, in any server process, was last seen with the gap; 0
means it has not been seen since the statistics were created. While a virtual
host has the gap, the module stamps it again at least every 30 seconds as
long as the server has traffic, so treat a gap as current while its time is
at most 10 minutes old. A gap that was fixed is no longer stamped and ages
out, without a restart. The admin console's HTML cache panel lists the
pieces seen in the last 10 minutes under "Serving is off because".
`daemon_optimizer_api_minor` gives the C API minor version of the loaded
optimizer library (0 when none is loaded).

| Code | Missing piece | Fix |
|---|---|---|
| `library_missing` | No optimizer library is loaded. | Install pagespeed-optimizer, set `DaemonSocketPath`, then restart the web server. |
| `library_below_1_15` | The optimizer library is older than C API 1.15. | Upgrade pagespeed-optimizer to C API 1.15 or later, restart it, then restart (not reload) the web server. |
| `module_agent_optimize_off` | A serve mode is set, but `AgentOptimize` is off. | Add `AgentOptimize on` next to `DaemonHtmlCache`. |
| `module_report_only` | `AgentOptimize` is on and `DaemonHtmlCache` is `report-only`. Logged as information, not a warning: report-only is your choice. | To serve agents, set `DaemonHtmlCache serve-variants` after reading the report-only counters. |
| `worker_config_missing` | The optimizer's `pagespeed-shared.conf`, beside the cache volume, does not exist or cannot be read (the optimizer has not started on this volume). | Start the optimizer on the volume named by `DaemonVolumePath`. |
| `worker_agent_optimize_off` | The optimizer runs with agent optimization off. | Start the optimizer with `--agent-optimize` (Docker: `PAGESPEED_AGENT_OPTIMIZE=true`) and restart it. |
| `worker_html_mode` | The optimizer does not derive Markdown copies of stored pages (an optimizer from before C API 1.17 not in a Markdown mode, or one that states it does not). | Upgrade pagespeed-optimizer (C API 1.17 derives them in `html_mode` `full`), or set `html_mode` to `markdown-static` on the optimizer. |
| `logdir_unset` | `LogDir` is not set, so the decision log is off. Serving is not affected. | Set `LogDir` to a directory the web server user can write, for the decision log. |

The optimizer's state is checked only once the module asks to serve (a serve
mode and `AgentOptimize on`); until then, only the module's and the library's
pieces are named.

## Turn it on

Do the steps in this order.

1. Install the optimizer and restart it before you reload the web server. A
   worker from before this release refuses the module's notifications.
2. Start the worker with `--agent-optimize`. With an optimizer from before
   C API 1.17, also set `--html-mode markdown-static` (or set `html_mode` as
   described above).
3. Set `report-only` first, with `AgentOptimize on`, and let traffic run:

   Apache. Set both directives in the `VirtualHost`. At server level they work
   only for virtual hosts that have a PageSpeed directive of their own, such as
   `ModPagespeed on`. `AgentOptimize on` inside `<Location>`,
   `<Directory>` or `.htaccess` does not turn serving on where the virtual
   host has it off. To keep a path out, use a path rule (see "Keep a path
   out" below):

   ```apache
   ModPagespeedAgentOptimize on
   ModPagespeedDaemonHtmlCache report-only
   ```

   nginx, in the `server` block (or `http`):

   ```nginx
   pagespeed AgentOptimize on;
   pagespeed DaemonHtmlCache report-only;
   ```

   Keep a path out. Use a path rule in the `server` block or virtual host,
   and let the application send `Cache-Control: private` or `no-store` for
   pages that belong to one visitor:

   ```apache
   ModPagespeedDaemonHtmlCachePolicy /account* off
   ```

   ```nginx
   pagespeed DaemonHtmlCachePolicy /account* off;
   ```

   The rule is matched against the path the visitor asked for, so it also
   works on a site that sends its pages through `/index.php`. A copy that was
   already stored is no longer used once the `off` rule is there. See "Path
   rules" for the patterns. The header alone does not do that: when only the
   application starts to send `private`, a copy stored before is still used
   until it expires or is purged. `Disallow "*/account*"` keeps the path out
   too, but turns off all of PageSpeed for it.

   On a site that sends its pages through `/index.php` (WordPress, Drupal,
   Laravel), a setting in `<Location /account/>` or `location /account/`, such
   as `AgentOptimize off` or PageSpeed off, does not keep the path out: the
   request ends in `/index.php`, and the setting there decides.

   Where the location or directory itself answers the request,
   `AgentOptimize off` in it also keeps its pages out of the HTML cache: they
   are not stored, no Markdown copy is served for them, and their HTML does
   not carry `Vary: Accept`. Pages stored before the change are no longer
   served there. If the path is switched back on, pages stored earlier are
   served again until they expire or are purged. Its pages are still judged
   and counted as in `report-only` while it is off.
   `AgentOptimize on` for a path does not turn serving on where the virtual
   host or `server` block has it off.

   In `report-only` nothing a client receives changes. Each HTML response is
   judged and counted: `daemon_html_would_store` against
   `daemon_html_refused_<reason>`, and the decision log in
   `<LogDir>/daemon-html`
   gives the reason for each page. Read them before going on. If most of your
   pages are refused for `no_lifetime`, `vary`, `headers` or `private`, they
   would gain nothing from `serve-variants`. Pages counted in
   `daemon_html_refused_no_lifetime_absent` or
   `daemon_html_would_store_validators_only` can be stored for agents with
   `DaemonHtmlCacheAgentDefaultMaxAge` (see "What is stored and what is
   served"), or, per path, with a `DaemonHtmlCachePolicy` rule's
   `default-max-age=` (see "Path rules").
4. Change the value to `serve-variants` and reload. The log then says that the
   optimizer library and worker allow serving. If they do not, the module logs
   one line for each missing piece, with its fix (see "What is missing, and
   how to fix it"), each time that state changes, and keeps running as
   `report-only`; `daemon_html_serve_unavailable` counts the HTML responses
   seen in that state.
5. Check with a `GET` that prefers Markdown:

   ```sh
   curl -s -o /dev/null -D - -H 'Accept: text/markdown' https://example.com/page
   ```

   The first `GET` for a page gets HTML: it stores the page, and the worker then
   derives the copy. Repeat the request after a few seconds; it then gets
   `Content-Type: text/markdown`. A `HEAD` request never stores a page, so do
   not use `curl -I` for this check.

`DaemonHtmlMaxBytes` (default 5 MiB) is the largest HTML body that is stored.
To switch back, set `DaemonHtmlCache report-only` and reload, or `off` (the
default) to stop the report too; either is the kill switch.

## What is stored and what is served

A page is stored only when all of these hold:

- It was served for one of the virtual host's own names (Apache `ServerName` or
  an exact `ServerAlias`; nginx an exact `server_name`). Wildcard aliases and
  requests that reach the default host are not stored.
- The origin gave it an explicit lifetime (`max-age`, `s-maxage` or
  `Expires`). A page without one, and a `no-cache` page, is refused for
  `no_lifetime`, counted in two parts: `no_lifetime_absent` when neither the
  origin nor your server configuration sent any caching header
  (`Cache-Control` or a targeted one such as `CDN-Cache-Control`,
  `Edge-Control`, `Expires`, `Pragma`, `Surrogate-Control`,
  `X-Accel-Expires`), and
  `no_lifetime_no_cache` when one was sent that gives no usable lifetime
  (`no-cache`, `max-age=0`, an `Expires` in the past). The module's own
  `Cache-Control: max-age=0, no-cache` on rewritten HTML is not the origin's
  and never counts. On nginx, an `add_header Cache-Control` beside the
  origin's own line leaves the page with no lifetime (see "nginx" below).
  A page whose only such lines are validators (`ETag`, `Last-Modified`) is
  the exception: it is stored with no lifetime, which means every use must
  first be checked with the origin. The cache never does that check, so it
  never answers from such an entry;
  `daemon_html_would_store_validators_only` counts these pages. Both ports
  remove `ETag` and `Last-Modified` from HTML they rewrite, so on a server
  that rewrites its pages such a page usually reaches the cache with no
  validator and is counted in `daemon_html_refused_no_lifetime_absent`
  instead; `daemon_html_would_store_validators_only` sees it only when the
  response as served keeps its validators (for example with
  `ModifyCachingHeaders off`).
- Or, with `DaemonHtmlCacheAgentDefaultMaxAge` set (below), or a path rule's
  `default-max-age=` (see "Path rules"), the page is one refused for
  `no_lifetime_absent` alone, or one with validators and no caching header
  (`daemon_html_would_store_validators_only`).
- Its headers allow a shared cache to keep it: no `Set-Cookie`,
  `Cache-Control: private` or `no-store`, and no `Vary` naming anything other
  than `Accept-Encoding`.
- The response as your server configuration sends it allows it too. Headers
  added by `Header set` and `mod_expires` (Apache) or `add_header` and `expires`
  (nginx) count: a header that refuses caching refuses the store, and where the
  configuration replaces the lifetime the shorter of the two applies. Those
  headers do not become part of the stored copy.
- The request was answered on its first pass under the URL exactly as sent.
  A request the server and the module read differently (merged slashes,
  percent-escaped paths, dot segments, a request line naming another host than
  `Host`) is left to the server. A page reached through an internal redirect is
  neither stored nor served, except a front-controller page and, on Apache, a
  `DirectoryIndex` page; see the Apache and nginx notes below.

A page whose response carries a `CDN-Cache-Control` or `Surrogate-Control`
header added by your server configuration is refused, so a site that adds one
to every HTML response gets no HTML cache.

`DaemonHtmlCacheAgentDefaultMaxAge` (seconds, 0 to 86400; default 0, off) is a
lifetime for pages whose origin sent no caching header at all, used only to
answer AI agents. A page that sends only validators (`ETag`,
`Last-Modified`) counts as one with no caching header: validators say how to
check a copy, not how long it stays fresh, and HTTP caching (RFC 9111) lets a
cache pick a lifetime for such a response itself. For that case RFC 9111
(section 4.2.2) suggests, when `Last-Modified` is present, no more than about
10% of the time since that date: a page last changed an hour ago would be
fresh for about six minutes. A fixed lifetime such as this setting is
allowed, but pick a conservative one. Set it at server or virtual host level
(Apache), or in the `http` or `server` block (nginx); it is not accepted per
directory or location. On IIS, in the configuration file:
`pagespeed DaemonHtmlCacheAgentDefaultMaxAge 300`. IIS sends no
`Cache-Control` for static `.html` files by default, so there the setting
lifts every such page that nothing else in the IIS configuration gives a
caching header (the `ETag` and `Last-Modified` IIS sends with them do not
count).

> **Only safe when every page without caching headers is the same for every
> anonymous visitor.** Without this setting, the origin's own explicit
> lifetime is what says a page may be shared; with it, the module decides
> that for every page that says nothing. A page that differs by client IP
> address, country or region, `Accept-Language`, or a server-side A/B test,
> without a `Vary` naming it or a cookie that sets it apart, is stored for
> the first anonymous request for it (from an agent or a browser) and
> answered to every agent for the whole lifetime. Turn it on only for a site
> where that cannot happen, or give those pages `Cache-Control: private` or
> `no-store`.

It applies only when all of these hold:

- `DaemonHtmlCache` serves (not `report-only`), with `AgentOptimize on`,
  `DaemonHtmlCacheServeScope agents` (the default) and an optimizer library
  that publishes C API 1.15 or later. Otherwise the module logs, when the
  configuration is loaded, once per server or virtual host and worker
  process, that the setting has no effect, and why.
- The page would be refused for `no_lifetime_absent` and for nothing else,
  or it is a page with validators and no caching header that would be stored
  with no lifetime: every other condition above holds. A page with
  `no-cache`, `private`, `no-store`, `Set-Cookie`, or any other caching
  header, is never stored through it, with or without validators. The
  caching headers are `Cache-Control` and every targeted
  `...Cache-Control` (such as `CDN-Cache-Control`), `Edge-Control`,
  `Expires`, `Pragma`, `Surrogate-Control` and `X-Accel-Expires`, whether
  the origin sent them or your server configuration added them. On nginx a
  caching header the upstream sent counts even when `proxy_hide_header` or
  `fastcgi_hide_header` hides it (nginx hides `X-Accel-Expires` by default).
- The module sees a header your server configuration adds only when it is
  added before the module's last look at the response (the final view): a
  header set by a filter that runs after it, such as nginx's
  `more_set_headers` when its module runs after PageSpeed, or an Apache
  output filter that runs after the module's report filter, is not seen,
  and a page with only such a header counts as one without a caching header.
- The request that stores the page is anonymous: no cookie that is not
  ignored, no `Authorization`, no authenticated user.

Such a page is stored with that lifetime, capped by `DaemonHtmlCacheMaxAge`
when that is set. The stored headers are still the origin's, and no header is
added to any response. A page with validators keeps them on the entry, as any
stored page does. The entry is marked with the lifetime it was stored
with: only a lookup under `DaemonHtmlCacheServeScope agents` with the same
lifetime ever uses it. Under `DaemonHtmlCacheServeScope all`, or after the
value changes or is set back to 0, the entry is not served (it counts as a
policy mismatch) until the page is stored again. Changing
`DaemonHtmlCacheMaxAge` does the same when it caps the value (before or after
the change): the capped lifetime is the one the entry is marked with.

The cache answers from such an entry as from any other under the agents
scope: with the Markdown copy derived from it, to a request that prefers
Markdown, and, in `serve-cached-html`, with the stored page itself, to an
agent and to a Markdown request that falls back to the page. So the warning
above covers the Markdown copies too.

On the paths of a `DaemonHtmlCachePolicy` rule that sets `default-max-age=`,
that value applies instead, under the same conditions (see "Path rules");
`default-max-age=0` turns this setting off on the rule's paths.

`daemon_html_would_store_agent_default` counts the pages judged storable only
through the setting (inside `daemon_html_would_store`; a page judged storable
may still not be written, for example after a purge race); a page with
validators stored through it counts there, and not in
`daemon_html_would_store_validators_only`. In `report-only` the setting has
no effect, and `daemon_html_refused_no_lifetime_absent` and
`daemon_html_would_store_validators_only` count the pages it could make
storable. The decision log has no field of its own for
these entries yet: an entry stored through the setting is logged `stored` with
`lifetime_s` equal to the setting (or to the `DaemonHtmlCacheMaxAge` cap) for
a path whose response carries no caching header. An origin `max-age` of the
same value logs the same, so a value no origin on the site uses (say 299 in
place of 300) tells them apart.

The Markdown copy is served only for a `GET` or `HEAD` request that prefers it
(`text/markdown` listed with a q-value at least that of `text/html`). A request
with cookies, `Authorization`, `Range`, `If-Range` or `Origin` gets the HTML
page. Access, authentication and authorization run before any Markdown answer.
A request that ends in a location where PageSpeed is off, or where
`AgentOptimize` is off, never gets Markdown. On a site that sends its pages
through `/index.php`, that is the location of `/index.php`, not of the path the
visitor asked for; use a path rule there (see "Keep a path out" under "Turn it
on"). Markdown is served with in-place optimization off.

### The Markdown response

The response carries exactly: `Content-Type: text/markdown; charset=utf-8`,
`Content-Length`, `Cache-Control: private`, one `Vary` line (`Accept`, plus any
`Vary` tokens the origin sent), `X-Robots-Tag: noindex`, `Age` and a weak
`ETag`, besides the server's own transport lines (`Date`, `Server` and the
like), and `Content-Encoding` when a compressed copy is sent (below). A
matching `If-None-Match` gets a `304` with `ETag`, `Cache-Control` and `Vary`.

Consequences to plan for:

- Headers your configuration adds to every response, including
  `Strict-Transport-Security` and `X-Content-Type-Options`, are not applied to
  the Markdown copy. Set them at a stage in front of the server.
- With an optimizer library that publishes C API 1.16 the optimizer stores a
  brotli and a gzip copy of each Markdown copy beside the plain one, and a
  request is answered with the one its `Accept-Encoding` prefers (q-values
  honoured; a coding the request ranks below the plain copy is not used). The
  answer then carries `Content-Encoding: br` or `gzip`, the coded length and an
  entity tag of that coding, so a `304` is given only for the tag of the coding
  asked for. The copies are compressed once by the optimizer, never per
  request, and the server's own compression never compresses them again. A
  request that accepts no coding the copy is stored in (`identity;q=0` with no
  coded copy ready) goes to the origin. A page stored before the optimizer
  wrote coded copies gets them after its first Markdown request (asked once
  per page per server process). With an older library the copy is never
  compressed.
- Every Markdown answer's `Vary` line lists `Accept-Encoding` after `Accept`
  when the library publishes C API 1.16, the plain copy's too.
- With `AgentOptimize on` and `serve-variants`, every rewritten HTML response
  carries `Vary: Accept`, on Apache and on nginx. An HTML `304` does not, and on
  Apache neither does an HTML `HEAD` answer; a cache keeps the `Vary` of the
  `200`.
- `Cache-Control: private` keeps the copy out of shared caches, including CDNs
  that ignore `Vary`. Behind a CDN, `Age` can cost extra cache misses.
- A script's request is never stored and never answered with the Markdown
  copy: one whose `X-Requested-With` contains `XMLHttpRequest` anywhere
  (any case, also in a value joined from repeated lines), or that carries a
  non-empty `X-MicrosoftAjax` or `X-Prototype-Version`. It counts
  `daemon_html_refused_request_header` once at the store and, for a Markdown
  request, once more at the lookup, together with
  `daemon_markdown_fallthrough_request_header`. At the store, in every
  mode, it also counts once in `daemon_html_evaluated` and
  `daemon_html_refused`, as any other refusal does. With optimizer C API
  1.15, `report-only` applies the whole request policy the same way, so its
  numbers say what serving would keep: a request with only listed analytics
  cookies counts as one that would be stored, unless the page repeats the
  value of one of those cookies (counted refused, in
  `daemon_html_refused_cookie_echo`, as a store refuses it), and one refused
  for a request header, its path or a mismatched `X-Forwarded-Proto` counts
  as evaluated and refused for that reason. A request with more than 32
  listed cookie values, or with values more than 4 KiB long together
  (counting their percent-decoded forms), is treated as carrying a cookie
  outside the ignore list.

### Apache

- A front-controller page (WordPress, Drupal or Laravel: a `RewriteRule` in
  `.htaccess` or in a `<Directory>` block sends the request to a local
  `index.php`) is stored and served under the URL the client asked for, as
  Markdown (and, in `serve-cached-html`, as HTML), with optimizer C API 1.15
  or later (below 1.15 nothing is stored or served; see What you need). The stored page is bound to
  the handler, file, path info and query string that ran, so a rule that sends
  some visitors to another script (by cookie, user agent, header, client
  address or path info) never gives them the other target's page, and the
  server's own access rules for the target (`Require`, `<Files>`,
  authentication) run before a cached page is served. A `POST`, `PUT`,
  `DELETE` or `PATCH` that ends in a front controller invalidates the client's
  URL once. A script that varies its answer for the same target on something
  the rule does not change (an environment variable set by `SetEnvIf`, for
  example) shares one stored page, as any page that personalises without
  `Vary` does.
- Other internal redirects are not stored or served: a second rewrite, an
  `ErrorDocument`, an `Action` handler behind a rewrite, a CGI script's local
  redirect and subrequests. They count `daemon_html_internal_refused`, and the
  decision log names the cause. A script that sends its own `Cache-Control`
  while `mod_expires` adds a second line is never stored, with or without a
  rewrite.
- `DirectoryIndex` works: `/` served as `index.html` is stored and served.
- A decoded path containing `?`, `#`, a space, a control byte or DEL is neither
  stored nor served.
- A compressed copy is written as stored and never encoded again. A stage
  outside the content filters that encodes it a second time is kept (both
  codings are named, so the body still decodes) and counted in
  `daemon_markdown_transport_conflict`, unless it applies the same coding the
  copy is in, which is not detected.
- Content filters (every output filter ahead of the protocol stage) do not run
  on a Markdown answer, so
  `mod_security` response-body scanning and `mod_substitute` do not see it.
  Set security headers at a front stage.

### nginx

- A front-controller page (`try_files $uri $uri/ /index.php?$args;`, or
  `index` for a directory URL such as `/`) is stored and served under the URL
  the client asked for, as Markdown (and, in `serve-cached-html`, as HTML),
  with nginx 1.13.10 or later and optimizer C API 1.15 or later (below
  either version nothing is stored or served). The stored page is bound to the URI the redirect ran,
  its arguments and the file that URI maps to under the location's `root` or
  `alias`, so a request the server sends to another target, or to the same
  URI under another document root, never gets that page. The page is served in
  the target's location, after its access phase, so `allow`/`deny`,
  `auth_basic` and `auth_request` there apply to a cached page as they apply
  to the origin's answer. A `POST` that `error_page` sends on as a `GET`
  invalidates the client's URL once and is never answered from the cache.
  A header, cookie or `geo` value that reaches the application (through a
  `fastcgi_param` or to a `proxy_pass` upstream) without changing the URI or
  the file does not separate pages: requests that differ only in it share one
  stored page, as pages that personalise without `Vary` do. A redirect a
  script makes in the content phase (Lua `ngx.exec`, njs
  `r.internalRedirect`) looks like a front-controller hop and is treated as
  one, so the script still runs on every request before a cached answer is
  given.
- Other internal redirects are not stored or served: `error_page ... =200`,
  `X-Accel-Redirect`, a named location (`try_files ... @app`), a `rewrite`
  before the front controller, and more than one internal redirect for a
  request. They count
  `daemon_html_internal_refused`, and the decision log names the cause.
- A static file nginx serves without an upstream `Cache-Control` has no
  lifetime of its own, because `expires` is applied after the store decision.
  Such pages are never served as Markdown on nginx.
- `add_header Cache-Control ...` adds a second `Cache-Control` line beside the
  origin's. Two lines with different `max-age` values conflict, so the page
  keeps no lifetime and is never served as Markdown. Set the lifetime at the
  origin and do not add a `Cache-Control` line with `add_header`.
- Body filters still run on a Markdown answer. When one would rewrite it
  (`sub_filter`, `ssi`, `addition` or another filter that clears the length
  for `text/markdown`), a request that prefers a compressed copy gets the plain
  copy instead, with the plain copy's entity tag, so the filter sees text; it
  counts `daemon_markdown_coded_fallback`. That happens also for a request
  that refused the uncompressed form (`identity;q=0`), and such a client gets
  a full `200` each time, as its `If-None-Match` names the compressed copy's
  tag. `charset` recoding never applies to
  a compressed copy (nginx skips an encoded response). With `gunzip on` the
  gzip copy reaches a client that accepts gzip unchanged.
- A `proxy_hide_header` does not hide a `Set-Cookie`, `Cache-Control`, `Vary`
  or `Pragma` from the store decision.

## The grace window (`DaemonHtmlCacheGrace`)

With an optimizer library that publishes C API 1.18, under `DaemonHtmlCache
serve-cached-html`, a stored page past its lifetime may still be answered for
a while, inside a grace window, while a later request fetches it from the
origin again. This is the cache's own `stale-while-revalidate`: nothing in
the response says so.

```apache
ModPagespeedDaemonHtmlCacheGrace 600
```

```nginx
pagespeed DaemonHtmlCacheGrace 600;
```

- **Default.** 3600 seconds under `DaemonHtmlCacheServeScope agents`, 0 under
  `all`, and 0 for pages stored through `DaemonHtmlCacheAgentDefaultMaxAge` or
  a path rule's `default-max-age=`. A value you set (0 to 86400) applies to
  every page a path rule does not give its own (see "Path rules"), and takes
  effect only under `serve-cached-html`: in any other mode no page is answered
  stale, except Markdown copies on IIS (see "Ports" below).
  `DaemonHtmlCacheGrace 0` turns it off and keeps the earlier behaviour: only
  fresh pages are answered.
- **Ceiling.** `DaemonHtmlCacheMaxAge` is a hard ceiling for grace: no
  page, nor its Markdown copy, is answered past its lifetime once its age
  reaches the cap. Grace adds time only for pages whose lifetime is shorter
  than the cap (or with no cap). A Markdown copy is also never answered
  stale past its render lifetime. A fresh Markdown copy keeps its earlier
  bound (the shorter of the page's lifetime and the copy's render
  lifetime), which the cap does not shorten.
- **The origin decides first.** There is no grace for a page whose origin
  sent `must-revalidate`, `proxy-revalidate` or `no-cache`, for one with
  `s-maxage` but no `stale-while-revalidate`, or past the origin's own
  `stale-while-revalidate` when it sent one (a malformed one counts as 0).
  Grace is never longer than the origin's own `stale-while-revalidate`.
  Without one, grace is bounded by `DaemonHtmlCacheGrace` and
  `DaemonHtmlCacheMaxAge` alone.
- **The client decides too.** A request that sends `max-age` or
  `min-fresh` in its `Cache-Control`, or a cookie the cache does not ignore,
  gets no stale page.
- **Refresh.** Of the requests that would get a page past its lifetime, one
  per page per 30 seconds in each server process goes to the origin
  instead, and its answer is stored again (or, if it can no longer be
  stored, the stale page is removed, see below). That request gets the
  origin's answer, whatever it is, as it would without grace. A `HEAD`
  request and a request that prefers Markdown never refresh. A request that
  an internal redirect sends through a front controller (nginx `try_files`
  or `index`, an Apache per-directory rewrite) counts once. There is no
  background fetch: under Apache prefork, with many processes, each process
  has its own 30-second window, so a page can see up to one refresh request
  per process per 30 seconds.
- **Markdown.** Under `serve-cached-html` (on IIS, under `serve-variants`
  too) a Markdown copy is answered inside the window as well, but a
  Markdown request never refreshes the page (its answer would change
  format): a page read only as Markdown is refreshed by its HTML traffic, or
  when its window ends. A conditional request whose validator matches a
  Markdown copy answered under grace gets a `304`, as it would for a fresh
  copy.
- **Headers.** A stale HTML page is sent with the same headers as a fresh
  answer of that page, `Cache-Control` included; a `stale-*` directive
  appears only if the origin sent it. A stale Markdown copy is sent with the
  same fixed Markdown header set as a fresh one. `Age` is its true age,
  which a cache in front that honours `Age` takes into account. No `Warning`
  is added. If a shared cache in front of the server ignores `Age`, an
  agent's stale answer under the agents scope may reach other visitors
  through it.
- **Purges and unsafe methods** end the window at once, as they end a fresh
  page. The unsafe-method fence lasts the cap plus the longest grace window
  any path can get, where grace applies.
- **Revocation.** A page past its lifetime is removed when its origin now
  answers a clean `GET` with something it would not store: a `200` the
  store refuses for a reason of the response (`private`, `no-store`,
  `Set-Cookie`, `Vary`, no lifetime, a content rule), or a `3xx` or `4xx`
  other than `304` and `429`. This applies only while a grace window is on
  (`DaemonHtmlCacheGrace` not 0) and `DaemonHtmlCache` is
  `serve-cached-html` (on IIS, `serve-variants` too). A fresh page, and
  every page in another mode, keeps the earlier rule (`404`, `410` and the
  response refusals listed under "Limits").
- **Ports.** Apache and nginx answer HTML and Markdown inside the window
  under `serve-cached-html`; IIS answers Markdown only, under
  `serve-variants` or `serve-cached-html`; Envoy has no HTML cache.
- **Access log.** Apache sets the note `pagespeed-html-cache` (use
  `%{pagespeed-html-cache}n` in a `LogFormat`) and nginx the variable
  `$pagespeed_html_cache`: `fresh`, `grace` (answered past its lifetime) or
  `refresh` (sent to the origin to refresh the page).
- **Older libraries.** With an optimizer library below C API 1.18 the
  setting has no effect: only fresh pages are answered.

## Path rules (`DaemonHtmlCachePolicy`)

`DaemonHtmlCachePolicy <pattern> <keys>` sets a rule for the pages whose path
matches `<pattern>`. `<keys>` is one key, or several separated by commas and
no spaces:

- **`off`**: the HTML cache neither looks up nor stores those pages, in every
  mode (report-only included, where they are counted as refused). `off` takes
  no other key.
- **`scope=agents`** or **`scope=all`**: who may be answered with the stored
  page on those paths, in place of `DaemonHtmlCacheServeScope` (see "Who is
  answered" below).
- **`grace=N`**, 0 to 86400 seconds: the grace window for those paths, in
  place of `DaemonHtmlCacheGrace` (see "The grace window").
- **`default-max-age=N`**, 0 to 86400 seconds: the lifetime for pages on
  those paths whose origin sent no caching header at all, in place of
  `DaemonHtmlCacheAgentDefaultMaxAge` (see "Default lifetime" below).

```apache
ModPagespeedDaemonHtmlCachePolicy /cart* off
ModPagespeedDaemonHtmlCachePolicy /account/* off
ModPagespeedDaemonHtmlCachePolicy /blog/* scope=all,grace=600
ModPagespeedDaemonHtmlCachePolicy /docs/* default-max-age=600
```

```nginx
pagespeed DaemonHtmlCachePolicy /cart* off;
pagespeed DaemonHtmlCachePolicy /account/* off;
pagespeed DaemonHtmlCachePolicy /blog/* scope=all,grace=600;
pagespeed DaemonHtmlCachePolicy /docs/* default-max-age=600;
```

On IIS the line is `DaemonHtmlCachePolicy /cart* off` in the site's
configuration.

A rule never turns the HTML cache on: with `DaemonHtmlCache off` rules have no
effect, and under `report-only` only `off` acts, on what is counted. A key the
rule does not set takes the virtual host's value.

- **Patterns.** A pattern starts with `/`, or is `*` (every path). `*` matches
  any run of characters, `/` included, so `/cart*` also matches `/cartography`;
  write `/cart/*` to cover only the pages under `/cart/`. A pattern is matched
  against the request path without its query string, ignoring ASCII case. Write
  it decoded: a pattern with `%`, `?`, `#`, a space, a control character or a
  byte outside ASCII is refused. At most 8 `*` per pattern, 512 bytes per
  pattern and 64 rules per server or virtual host.
- **First match wins.** Rules are tried in the order they are written; the
  first that matches decides.
- **Path parameters.** A path with `;` parameters (`/cart;jsessionid=...`) is
  matched with them. For an `off` rule on such a path, end the pattern with
  `*` (`/cart*`, not `/cart`), so the rule covers every spelling.
- **`;` and `\` get no widening.** On a path holding `;` or `\`, a matching
  rule's `default-max-age=`, `scope=` and `grace=` are ignored and the virtual
  host's values apply (counted in `daemon_html_rule_positive_ignored`); an
  `off` rule still applies. Behind some servers an application may treat a
  path holding `;` or `\` differently from the pattern match, so a rule must
  not open such a path wider than the virtual host does. A narrowing key is
  ignored there too: a `scope=agents`, a short `grace=` or `default-max-age=0`
  on such a path gives way to the virtual host's values, which may be wider.
  Where a path must not be cached or answered, write an `off` rule ending in
  `*`, not a narrowing key.
- **Paths not in plain form.** While any rule is set, a request whose path has
  an encoded byte (`%`), a `.` or `..` segment or an empty segment (`//`) is
  neither looked up nor stored, because no pattern can be trusted to match all
  of its spellings. Without rules nothing changes.
- **Removal.** A page stored before an `off` rule covered its path is removed
  at the next plain `GET` for it (no cookie, no credentials, no conditional or
  range header), at most once a minute per server process. A lookup never
  answers it in the meantime. A page that is never requested again with a
  plain `GET` stays stored until it expires, and is answered again if the
  rule is removed before then: purge the paths after adding a rule you may
  later remove. Purges and unsafe methods (`POST` and the like) remove a
  page as before, whatever the rules say.
- **Who is answered (`scope=`).** `scope=all` on a virtual host whose
  `DaemonHtmlCacheServeScope` is `agents` answers every visitor without a
  blocking cookie on those paths, not only agents; `scope=agents` on an `all`
  virtual host answers only agents there. The scope is read at each lookup,
  so changing it empties nothing. A page stored through
  `DaemonHtmlCacheAgentDefaultMaxAge` is only ever answered to agents, and is
  stored only where the path's scope is `agents`: a `scope=all` rule turns
  that default off on its paths. A page stored through a rule's
  `default-max-age=` is answered to agents only, unless that rule itself says
  `scope=all` (see "Default lifetime").
- **Default lifetime (`default-max-age=`).** A page on the rule's paths whose
  origin sent no caching header at all is stored with this lifetime, under the
  conditions of `DaemonHtmlCacheAgentDefaultMaxAge` (see "What is stored and
  what is served"), whose value it replaces there, except that the scope does
  not limit where it is stored: a serving mode with `AgentOptimize on` and an
  optimizer library with C API 1.15 or later, an anonymous request, and no
  caching header from the origin or your server configuration. A page with
  `no-cache`, `private`, `no-store`, `Set-Cookie` or any other caching header
  is never stored through it, and a request with a cookie that is not ignored
  is never answered from such a page,
  `DaemonHtmlCacheCredentialed explicit-public` included.
  `DaemonHtmlCacheMaxAge` caps the value. Such a
  page is answered to agents only, also on a virtual host whose
  `DaemonHtmlCacheServeScope` is `all`, unless the rule itself says
  `scope=all`; then it is answered to every visitor without a blocking cookie,
  so the warning for `DaemonHtmlCacheAgentDefaultMaxAge` applies to it in
  full: use `scope=all` with `default-max-age=` only on paths whose pages are
  the same for every anonymous visitor. Such a page gets no automatic grace; a
  `grace=` on the rule or a `DaemonHtmlCacheGrace` you set applies.
  `default-max-age=0` gives the rule's paths no default lifetime,
  `DaemonHtmlCacheAgentDefaultMaxAge` included; it does not turn caching off
  (a page the origin gives a lifetime is still stored): use `off` for that.
  Each such page is marked with the lifetime it was stored with. Changing the
  value, or a `DaemonHtmlCacheMaxAge` that caps it, or removing the rule (or
  its `default-max-age=`), leaves those pages unanswered until they are stored
  again; reordering rules, editing a pattern that still matches, and changing
  `scope=` or `grace=` keep them. Pages the origin gave a lifetime are never
  affected. Counted in `daemon_html_would_store_rule_fill`.
- **Grace (`grace=`).** A rule's `grace=N` replaces `DaemonHtmlCacheGrace` on
  its paths, with every limit of "The grace window" still in force
  (`DaemonHtmlCacheMaxAge` stays the ceiling, the origin and the client still
  decide first, and a rule has effect only where grace does). Without
  `grace=`, a path gets the virtual host's grace, with one exception: a
  `scope=all` rule on an `agents` virtual host does not take an explicit
  `DaemonHtmlCacheGrace` from it, and gets the default under `all`, which is
  0. Write `grace=N` on that rule to have one. The default (3600 seconds
  under `agents`, 0 under `all`) follows the path's own scope. The
  unsafe-method fence lasts the cap plus the longest grace any path can get.
- **Server and virtual host only.** The directive is refused in `.htaccess`,
  `<Directory>` and `<Location>` on Apache, in `location` on nginx, and inside
  a match block on IIS.
- **A virtual host's rules replace the inherited ones.** The first
  `DaemonHtmlCachePolicy` line in a virtual host (an nginx `server` block, an
  IIS site) starts a new list; the rules of the server configuration (the
  nginx `http` block, the IIS global configuration) no longer apply there. The
  server logs a warning at startup when a virtual host drops inherited `off`
  rules this way, naming them.
- **A refused line stops the HTML cache.** A line with an unknown or malformed
  key, a bad pattern or a 65th rule is refused when the configuration is read:
  the server logs the line and the reason, and that configuration runs
  report-only, storing and serving nothing, until the line is corrected and the
  server restarted. The serving gap `policy_rule_refused` names it. On IIS a
  refusal stays in force until the next restart, as the other IIS
  configuration refusals do.
- **Which rule matched.** Apache sets the note `pagespeed-html-cache-rule`
  (`%{pagespeed-html-cache-rule}n` in a `LogFormat`) and nginx the variable
  `$pagespeed_html_cache_rule` to `<index>:<id>` for a request a rule matched:
  the rule's position in its list, counted from 0, and a short id of 8
  hexadecimal digits computed from the rule's text, which stays the same when
  other rules are added or moved. With optimizer C API 1.19 or later the
  decision log carries the same value as `rule=`, and its lines for these
  pages give the reason `rule_off` or `rule_noncanonical`; with an older
  library those lines are left out of the decision log and only counted.
  `rule=` names the rule that matched the request's path, also on a line whose
  outcome the rule did not decide (a page stored or refused for another reason
  on a `scope=` or `grace=` path). The log writes a path cut at its first `;`
  or `%`, but `rule=` is the rule of the whole path, which may differ from the
  rule the cut path would match.
- **Diagnostics bundle.** The rules name paths of your site, so the admin
  console's diagnostics bundle replaces their values, and the value of a
  refused line, like other values not known to be safe to share.

Counters: `daemon_html_refused_rule_off` and
`daemon_html_refused_rule_noncanonical` at the store,
`daemon_html_fallthrough_rule_off` and
`daemon_html_fallthrough_rule_noncanonical` at lookups, and
`daemon_html_removed_rule_off` for pages removed because an `off` rule now
covers them (also counted in `daemon_html_removed`; a page removed because its
path is not in canonical form counts in `daemon_html_removed` only).

## Purging

A URL purge (the purge method or `?purge=`) removes the stored page and its
copy; one that cannot remove it reports a failure. The URL is matched with its
host in lowercase and a default port removed, but a purge for a different
scheme does not match. A global purge, from the admin page or a touch of
`cache.flush` in the `FileCachePath` directory, fences everything stored before
it.

- A purge takes effect in other server processes within one poll interval
  (`CacheFlushPollIntervalSec`, default 5 seconds).
- When the optimizer empties its whole cache (its purge of everything), each
  server process notices within about one second: until then it can still
  serve a page stored before. A response that was on its way at that moment
  is not stored. Neither is a response that carries an `Age` from before that
  moment, as sent by a cache in front of the origin, until that cache has a
  newer copy.
- A global purge is kept in a per-site file beside the cache volume. If that
  file cannot be read, the whole site is fenced until it can.
- The file is `<volume>.purge-epoch.<site>`, where `<volume>` is the
  optimizer's cache volume and `<site>` is the site id (64 hex digits) that
  identifies the server block, virtual host or IIS site.
- A failed read or write of that file logs a warning,
  `DaemonHtmlCache: purge epoch read failed for site <site> beside <volume>
  (<error>)`, or `write failed` for a write. Each server process logs each
  operation at most once a minute while it keeps failing; reads and writes
  are limited separately, so failing writes do not hide a failing read.
  `<error>` is the optimizer library's error, with its reason when it gives
  one. A global purge writes the file of every site on the cache path; its
  warning names the first site that failed in that minute.
- Failed reads are counted in `daemon_html_epoch_read_failed`; while reads
  fail, the site's stored copies count as purged. Failed writes are counted
  in `daemon_html_epoch_write_failed`; a failed write is retried on the next
  poll.
- A `cache.flush` whose time is in the future is applied when that time comes;
  the error log names the file and the time. Touch it again to purge now.
- While `EnableCachePurge` is on, `CacheFlushFilename` names the file purges are
  recorded in. If that is `cache.flush` too, touching it has no effect and the
  error log says so at the start: remove the `CacheFlushFilename` line. The
  server starts all the same and `BlockPurges` stays in force, so until that is
  done only a purge that `BlockPurges` allows can empty the cache.
- After touching `cache.flush`, wait one poll interval
  (`CacheFlushPollIntervalSec`) before wiping the file cache. A wipe before any
  server process has seen the touch loses that purge.

## Limits

- The Markdown copy is extracted from the stored HTML without running a browser
  (`markdown-static` style). Text hidden only by a CSS class or an external
  stylesheet stays in the copy.
- A page whose Markdown body is too small to be useful gets no copy, and agents
  get the page itself.
- If your origin refuses caching for some requests based on a request header
  (for example `Cache-Control: private` for one `User-Agent`), such a request
  removes the stored copy, and agents get HTML until the page is stored again.
  Mark such pages `private` for every request, or let them vary only on
  `Accept-Encoding`.
- One entry is stored per site path, whatever port it is requested on.
- The decision log is a file under `<LogDir>/daemon-html`; the admin console's
  HTML cache panel shows the mode, the counters and the reasons serving is not
  active, but does not show the log.

## Counters

All are on the statistics page and in the admin console's HTML cache panel.

| Counter | Meaning |
|---|---|
| `daemon_html_evaluated`, `daemon_html_would_store`, `daemon_html_refused`, `daemon_html_refused_<reason>` | The judgement of each HTML response, as in `report-only` (the engine's own refusals below excepted). A request the request policy refuses at the store (for its credentials, a request header or its path) counts once in `daemon_html_evaluated` and `daemon_html_refused`, in every mode. |
| `daemon_html_refused_no_lifetime_absent`, `daemon_html_refused_no_lifetime_no_cache` | The two parts of `daemon_html_refused_no_lifetime`, which is their sum: no caching header from the origin or the server configuration, or one that gives no usable lifetime (see "What is stored and what is served"). The module's own `no-cache` on rewritten HTML counts as no header. |
| `daemon_html_would_store_agent_default` | Inside `daemon_html_would_store`: pages judged storable only through `DaemonHtmlCacheAgentDefaultMaxAge` (not a count of entries written; `daemon_html_stored` counts those). |
| `daemon_html_would_store_rule_fill` | Inside `daemon_html_would_store`: pages judged storable only through a `DaemonHtmlCachePolicy` rule's `default-max-age=` (not a count of entries written). |
| `daemon_html_would_store_validators_only` | Inside `daemon_html_would_store`: pages judged storable with no lifetime, kept only for their `ETag` or `Last-Modified`, with no caching header. The cache never answers from such an entry; `DaemonHtmlCacheAgentDefaultMaxAge` stores these pages for agents with its lifetime instead (they then count in `daemon_html_would_store_agent_default`). Both ports remove `ETag` and `Last-Modified` from HTML they rewrite, so on a server that rewrites its pages such a page is usually counted in `daemon_html_refused_no_lifetime_absent`; this counter sees it only when the response as served keeps its validators. |
| `daemon_html_stored`, `daemon_html_removed`, `daemon_html_removed_on_refusal` | Entries written and removed. |
| `daemon_html_refused_url_disagree`, `daemon_html_refused_budget` | Requests the engine itself refused to record (a URL the server and the module read differently, the body budget). Not part of `daemon_html_evaluated` or `daemon_html_refused`. |
| `daemon_html_refused_request_header` | Requests refused for a request header (a script's request, or with optimizer C API 1.15 a header the cache key does not contain). This counter (and, with optimizer C API 1.15, `daemon_html_refused_auth`, `daemon_html_refused_cookie_request` and `daemon_html_refused_path`) counts once at the store and once at each lookup the cache makes: for a Markdown request, and, in `serve-cached-html` on a server that answers HTML requests with the stored page, for an HTML request. Only the store's count is part of `daemon_html_evaluated` and `daemon_html_refused`. |
| `daemon_html_serve_unavailable` | HTML responses seen while the library or worker does not allow serving. |
| `daemon_html_serve_gap_<code>` | The time (Unix seconds) a virtual host was last seen with that gap; 0 for never. Current while at most 10 minutes old (see "What is missing, and how to fix it"). |
| `daemon_optimizer_api_minor` | The C API minor version of the loaded optimizer library; 0 when none is loaded. |
| `daemon_html_notify_sent`, `daemon_html_notify_limited` | Requests to the worker to derive a copy, and ones skipped by the rate limit. |
| `daemon_markdown_served`, `daemon_markdown_not_modified` | Markdown `200` and `304` answers. |
| `daemon_markdown_served_br`, `daemon_markdown_served_gzip`, `daemon_markdown_served_identity` | Markdown `200` answers by the coding sent (C API 1.16 libraries). |
| `daemon_markdown_encoded_copy_missing`, `daemon_markdown_encoded_copy_unbound`, `daemon_markdown_compress_demand_sent` | Compressed copies a request preferred that were not stored yet or were made from an earlier copy, and the requests to the optimizer to write them. |
| `daemon_markdown_coded_fallback` | Compressed answers sent as the plain copy because a body filter would have rewritten them (nginx). |
| `daemon_markdown_fallthrough_<reason>` | Requests that preferred Markdown and got HTML, by reason (for example `absent`, `stale`, `withheld`, `url_disagree`, `request_header`, `no_acceptable_encoding`, `busy`). |
| `daemon_html_fallthrough_<reason>` | Lookups that went to the origin instead of the stored page, by reason. For either body: the stored entry's own record (`credentialed`, `legacy_entry`, `policy_mismatch`) and the path rules (`rule_off`, `rule_noncanonical`). In `serve-cached-html`, lookups of the stored page, including Markdown requests that fall back to the page: the module's checks (`scope`, `capped`, `conditional`, `path`, `no_rewriter_filter`, `serve_queue_full`) and the optimizer library's answer (for example `absent`, `stale`, `cookie_request`, `client_no_cache`, `purged`); `other` for a reason the module has no counter for. `mode` and `other` should stay 0; the admin console shows them as warnings when they move. |
| `daemon_markdown_fallthrough_busy`, `daemon_html_fallthrough_busy` | Parts of the two rows above: lookups that went to the origin because another process, for example the optimizer writing a copy, held the stored entry for longer than a read waits (about 10 ms). The entry may well be stored, and the next request normally finds it, so these are not counted under `absent`. A rare count is normal on a busy server; a steady rise means that processes are kept waiting for a CPU or for the disk. The buckets below count them as `miss_no_copy` or `miss_no_page`, as before. |
| `daemon_markdown_unconditional_hit`, `_miss_no_copy`, `_miss_no_page`, `_miss_stale_page`, `_excluded` | Unconditional Markdown requests by outcome (see below). Each is counted in exactly one. |
| `daemon_markdown_unconditional_unmapped` | Unconditional Markdown requests that ended with a reason the module has no bucket for; the first of each reason is logged. Should stay 0. |
| `daemon_html_sidecar_write_failed`, `daemon_html_epoch_read_failed`, `daemon_html_epoch_write_failed`, `daemon_html_purge_remove_failed` | Failures to investigate. |
| `daemon_markdown_served_without_preference`, `daemon_markdown_transport_conflict` | Should stay 0. |
| `daemon_html_served_stale_grace_html`, `daemon_html_served_stale_grace_markdown` | Pages and Markdown copies answered inside the grace window (parts of `daemon_html_served_html` and `daemon_markdown_served`). |
| `daemon_html_grace_refresh` | Requests sent to the origin to refresh a page the grace window would have answered. |
| `daemon_html_grace_vetoed_<cause>` | Lookups of a page past its lifetime that got no grace, by cause: `no_stale` (`must-revalidate`, `proxy-revalidate`; a `no-cache` page on the HTML path is not counted here, it falls through as `needs_validation`), `s_maxage`, `client` (`max-age` or `min-fresh`), `cookie`, `agent_default`, `rule_fill` (a page stored through a path rule's `default-max-age=`, which gets no automatic grace), `unparsed` (a page whose stored header block predates C API 1.15 and carries no policy stamp; it gets grace once stored again). |
| `daemon_html_removed_stale_refused`, `daemon_html_removed_stale_status` | Pages past their lifetime removed on a revoking answer: a `200` the store refused, or another final status. |

### Unconditional Markdown requests

An unconditional Markdown request is a `GET` that prefers Markdown and sends
neither `If-None-Match` nor `If-Modified-Since`. Every such request that is
counted in `daemon_markdown_served` or a `daemon_markdown_fallthrough_<reason>`
counter is also counted in one `daemon_markdown_unconditional_*` bucket, so
the buckets add up to the requests that reach those counters. `HEAD` and
conditional requests are in none.
This is not a count of first fetches: an agent that sends no validator is
counted again on each request.

Some exits are outside the buckets, and so outside their total: a request
stopped by the mode or serving gates (the configuration does not serve, the
library or worker does not allow serving, a host that is not configured), an
internal request, the circuit breaker read again just before the answer is
sent, the check that refuses a serve the credentialed policy forbids, and a
server with no cache volume. None of them reaches `daemon_markdown_served` or
a `daemon_markdown_fallthrough_<reason>` counter either, and none is counted
in `miss_no_page`. A request whose reads a server could not queue (nginx,
`daemon_html_fallthrough_serve_queue_full`) is counted in `excluded`.

| Bucket | Reasons |
|---|---|
| `hit` | The Markdown copy was sent. |
| `miss_no_copy` | A fresh, servable page is stored but no Markdown copy is bound to it yet (`absent` with the page stored, `binding_stale`). |
| `miss_no_page` | No servable stored page: `absent` with no page, `purged`, `sidecar_missing`, `sidecar_unpaired`, or an entry recorded for a request with credentials or under another policy (`credentialed`, `legacy_entry`, `policy_mismatch`). |
| `miss_stale_page` | The stored page is past its lifetime (`parent_stale`). |
| `excluded` | The request or the configuration rules a Markdown answer out: request rules (cookies, credentials, `Cache-Control: no-cache`, range, CORS), the mode, scope, a withheld copy, no acceptable coding, and the module's own refusals. Also `parent_stale` when the stored page must always be validated (origin `no-cache` or a lifetime of 0), or when the request sent any `Cache-Control` line (a `max-age` or `min-fresh` in it can rule a fresh page out). |

`needs_validation` and `stale` are reasons of an HTML lookup and do not occur
for Markdown requests; a Markdown lookup reports them as `parent_stale`.
`miss_no_copy` per 1000 unconditional requests shows how often an agent got
HTML for a stored, fresh page that had no Markdown copy yet.

## IIS

`DaemonHtmlCache serve-variants` serves Markdown copies on IIS as on Apache and
nginx, with the IIS notes in the changelog (host names from the site's
bindings, plain URL spellings only, the `PageSpeedFinalView` module entry).
The compressed copies are served on IIS with the same guarantees as on Apache
and nginx: the copy the request's `Accept-Encoding` prefers, with its own
`Content-Encoding`, length and entity tag, `Accept-Encoding` in `Vary`, and
never compressed again by IIS dynamic compression. A `Range` or `If-Range`
request is answered by IIS itself, never from a copy, and one that asks for
Markdown counts `daemon_markdown_fallthrough_range` as on the other servers.
With an optimizer library that publishes C API 1.15, a request rewritten by URL
Rewrite carries `X-Original-URL` with the request target as the client sent it;
the HTML cache accepts it because it equals the target the page is keyed on. A
request whose `X-Original-URL` differs from its target is neither stored nor
answered, and the site logs one warning saying so.

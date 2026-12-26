# Changelog

All notable changes to mod_pagespeed are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [2.14.0] - 2026-12-25

### Security

- On a server whose admin pages are public by configuration
  (PublicAdminAccess on), HTML cache breaker re-arm requests are refused unless
  they come from the server itself. This covers the console's Re-arm control and
  scripted re-arm requests. Affected: versions 2.11.0 through 2.13.0 with
  `PublicAdminAccess on`. Update recommended for those servers.
- **A public console no longer shows the query values of URLs, or user names and
  passwords in addresses.** With `PublicAdminAccess on`, anyone who could open
  the console could see them. Query values were in the message history, the
  purged URLs, the rule pack decisions and the configuration; user names and
  passwords in the message history and the configuration. A reader who does not
  come from the server itself now sees `?id=***` and `***@`. Affected: versions
  2.6.0 through 2.13.0 with `PublicAdminAccess on`. Update recommended.
  A proxy on the same machine must send a header such as `X-Forwarded-For`, or
  its visitors still see them (`docs/operations-monitoring.md`). Without `PublicAdminAccess on`, the console
  still shows these values to everyone who can open it, so restrict access to it.
- **A public console no longer shows the query values of the optimizer's cached
  URLs.** With `PublicAdminAccess on`, anyone who could open the console could
  see them, and could read the optimizer's log and the cached entries of such
  URLs. A reader who does not come from the server itself now sees `***` for the
  values, and gets neither the log nor an entry whose URL has a query. Affected:
  versions 2.6.0 through 2.13.0 with `PublicAdminAccess on`. Update recommended:
  update the module and the optimizer both, because an older optimizer still
  shows all of this.
- **nginx: a series of requests could slow down the pages of other visitors** and
  use memory (denial of service). Affected: 2.13.0 and earlier. Update
  recommended.
- **nginx: the admin pages, statistics and console only answer where the
  configuration turns the module on.** On a server with several sites, a visitor
  could open them through a site that has no access rule for them, see the
  configuration, statistics and log lines of the server, and remove entries from
  its cache. This is possible when the paths of these pages are set in the
  `http` block and not every `server` block restricts them. Affected: 2.13.0 and
  earlier. Update recommended. Until you update, put the access rules for these
  paths in every `server` block, also in the default server. After the update,
  every `server` block where the module is on still needs its own access rule for
  these paths. Apache and IIS are not affected.
- **Animated AVIF: update if `convert_to_avif_animated` is on.** With that
  filter on, 2.13.0 and earlier may be affected by CVE-2026-56208, a defect in
  the library that makes AVIF files. The filter is off by default, but
  `RewriteLevel AllFilters` turns it on too. Update recommended. Until then,
  turn it off with `ForbidFilters convert_to_avif_animated`.
- **The console's cache lookup shows sizes instead of file content.** For small
  files that the module puts into pages, a lookup also showed the stored
  content. Anyone who could open the console could read it, so check who can if
  your console is public. Affected: 2.13.0 and earlier. Update recommended.
- **The type and charset of rewritten files are handled more strictly.** In rare
  setups a rewritten file could be served in a form that a browser reads as
  something else (cross-site scripting). The default filters are affected.
  JavaScript that is not known to be UTF-8 is now minified only if browsers read
  it the same way in any charset. All caches start empty after this upgrade,
  also in memcached and Redis. Invalid characters in a stylesheet no longer add
  a line each to the server log. Affected: 2.13.0 and earlier. Update
  recommended.
- **Limits on the work and memory that the content of one page or stylesheet
  can take.** Unusual page, stylesheet or resource content could make the
  module use far more processor time or memory than its size justifies, which
  slowed down other requests (denial of service). The default filters are
  affected. Ordinary pages are optimized as before. Affected: 2.13.0 and
  earlier. Update recommended.
- **cPanel (EasyApache 4) package: the module's admin, console, statistics and
  message pages are closed until you open them.** On a server that several people
  have an account on, one of them could open these pages and see the
  configuration, statistics and log lines of all sites. With `EnableCachePurge on`
  they could also empty the cache. The `PURGE` method needs a rule of its own, see
  the upgrade notes. Only the package `ea-apache24-mod_pagespeed` is affected.
  Affected: 2.13.0 and earlier. Update recommended. If you ever changed
  `pagespeed.conf`, the update keeps your file: then also add the six `Disallow`
  lines in the upgrade notes. Those work on older versions too.
- **Rewritten CSS is no longer shared between sites with different host names.**
  A server that answers for unknown host names is affected without further
  settings: a visitor could change the resources that a stylesheet or style
  attribute refers to for later visitors (cache poisoning). The default filters
  are affected. Affected: 2.13.0 and earlier. Update recommended.
- **Invalid rules in a stylesheet stay invalid.** A rule that browsers ignore
  could become a different, valid rule when the stylesheet was rewritten.
  `@charset` rules that browsers ignore are now left out. Affected: 2.13.0 and
  earlier. Update recommended.
- **Stylesheets with unusual or invalid text keep their meaning.** When a
  stylesheet was rewritten, a string or address that a browser ignores could
  become a valid one, or an address could change, so that styles or files were
  used that its author did not intend. Such text is now left as it is.
  Affected: 2.13.0 and earlier. Update recommended.
- Envoy: a remote client could make the server send requests to other hosts.
  Affected: 2.13.0 and earlier. Update recommended for Envoy sites. On a
  listener without an IP address, such as a Unix socket, the module now fetches
  a site's own files from 127.0.0.1, port 80 or 443. If the site isn't served
  there, set an origin mapping; without one, pages are served unchanged.
- **Some settings no longer reach further than the site they are written for.**
  This concerns servers that host sites of several owners, nginx with
  `UseNativeFetcher` and `FetchProxy` together, and `LoadFromFile` with a
  directory that several people can upload files to. In Apache, `CacheFragment`,
  `DownstreamCachePurgeLocationPrefix`, `ProxySuffix` and
  `RemoteConfigurationUrl` no longer have an effect in `.htaccess`. Each
  `MapOriginDomain` keeps its own host header, also when several map to the same
  server. Affected: 2.13.0 and earlier. Update recommended.
- **Other local accounts can no longer write to what the module makes in its
  cache and log folders, unless a folder is shared on purpose.** This only
  concerns servers on which people or programs have an account of their own next
  to the web server's. On nginx, other local accounts could write to the
  statistics logs, and in some cases to the cache files and to the folders
  themselves. nginx in the foreground (`daemon off`, usual in containers) with
  the usual umask of 022 is not affected. Apache is only affected when it is
  started with a umask of 000. The error log names a folder that the module
  cannot close, on nginx only with `error_log ... warn;`; the upgrade notes say
  what to do then. Affected: 2.13.0 and earlier. Update recommended. If you
  cannot update yet, the steps for nginx are in the
  [installation guide](https://modpagespeed.com/docs/installation-module/#nginx-folder-rights).
- **IIS: ordinary local users no longer have more rights than they need in the
  module's data folders.** They could create files in the folders for the cache,
  the logs and the server-level configuration under `C:\ProgramData\We-Amp`.
  On a normal install they could not change the files that the module had made
  there. This only concerns servers on which people or programs have an account
  of their own that is not an administrator. Affected: the IIS installer, 2.13.0
  and earlier. Update recommended. If you cannot update yet, use the commands in the
  [installation guide](https://modpagespeed.com/docs/install-iis/#folder-rights).
- **An inline style with a nonce is no longer turned into links.** On a site
  whose Content-Security-Policy uses nonces, a stylesheet could load that the
  policy would have blocked. The default filters are affected. Affected: 2.13.0
  and earlier. Update recommended.
- **A file that is compressed more than once is no longer unpacked.** It is
  passed on as the origin sent it, so that one small file cannot use a lot of
  processor time. Affected: 2.13.0 and earlier. Update recommended.
- **Rewritten inline CSS no longer contains part of the address that another
  visitor opened.** On some pages with inline CSS, part of the address that
  one visitor opened could be written into the page that others received
  (information disclosure). The default filters are affected. Results stored
  by earlier versions are not used after the update. Affected: 2.13.0 and
  earlier. Update recommended.
- **Fixes a denial of service with memcached.** With `MemcachedServers` set, a
  web server process could stop serving until it was restarted. Lookups and
  stores now also wait at most `MemcachedTimeoutUs` for their turn to use
  memcached, and a value from 1 to 999 counts as 1000. Sites that do not set `MemcachedServers`
  are not affected. Affected: 2.13.0 and earlier. Update recommended.
- **The time spent on compressing one PNG image is limited.** An unusual image
  could keep a processor core busy for minutes and delay the optimization of
  other images (denial of service). The default filters are affected. Ordinary
  images are compressed as before. Affected: 2.13.0 and earlier. Update
  recommended.
- **Some filters no longer keep anything of a page that may be private.**
  `outline_javascript`, `outline_css`, `hint_preload_subresources` and
  `insert_dns_prefetch`, which are off by default (in 2.10.0 and earlier, they
  did not have to be on in the configuration), could make a part of one
  visitor's page or the names of what it uses available to others. They now
  leave a page alone when it is an error page, sets a cookie, or has
  `Cache-Control: private` or `no-store`, or when the visitor logged in with
  HTTP authentication. The same goes for a page with `Vary: Cookie` or `Vary:
  Authorization` when the visitor sent that header, and for `Vary: *`. On a site
  that sends `Vary: Cookie`, visitors with any cookie, also one for statistics,
  no longer get these optimizations; the others do, and the filters learn from
  them. A personal page without any of these marks cannot be recognized, so mark
  such pages with `Cache-Control: private` before you use these filters. All
  caches start empty after this upgrade, also in memcached and Redis. Affected:
  2.13.0 and earlier. Update recommended.
- **The module follows the server's access rules more strictly.** With
  `MapProxyDomain`, a visitor could reach files on the mapped server that an
  access rule or the mapped directory leaves out, and a visitor or the mapped
  server could influence the answer that other visitors get. A `MapOriginDomain`
  to a directory of the origin could also give access to files outside that
  directory. Also without `MapProxyDomain`, an access rule was not
  applied in every case to `.pagespeed.` addresses on nginx and Apache, and to
  the admin pages on nginx.
  A mapped server now only gets the headers of a visitor that it needs to choose
  a file or a version of it, such as `Accept`, `User-Agent`, `Range` and
  `If-None-Match`. It no longer gets `Referer`, so a mapped server that only
  serves files with a `Referer` of your site has to allow this server in another
  way. Redirects of a mapped server are no longer stored. Affected: 2.13.0 and
  earlier. Update recommended.
- **nginx: a file from a mapped server keeps all its `Cache-Control` rules.**
  When a server named in `MapProxyDomain` sent `Cache-Control` in more than one
  line, only the last line was passed on. A `private` or `no-store` could then
  be missing for a CDN or another cache in front of the server. The module's own
  cache followed all lines. Apache and IIS are not affected. Affected: 2.13.0
  and earlier. Update recommended.
- **Small corrections in how pages and responses are written.** In rare setups,
  text from a visitor could be read in another charset than the page's
  (cross-site scripting; Apache only), an image or stylesheet could be loaded
  that the page's author or its Content-Security-Policy did not intend, or a
  script could stay broken until its cache entry expired. Affected: 2.13.0 and
  earlier. Update recommended.
- **A script or stylesheet is only inlined where that cannot change its
  meaning.** A file is no longer inlined, imported or used for critical CSS when
  it is not served with the content type of a script or stylesheet, or where a
  browser could read it differently inside the page. In rare setups, text from a
  visitor in such a file could run as a script (cross-site scripting). The
  default filters are affected. Affected: 2.13.0 and earlier. Update
  recommended.
- **Scripts and styles in XHTML pages end where browsers end them.** Only pages
  served as XHTML are affected: a page could get a script that its author did
  not intend (cross-site scripting). Affected: 2.13.0 and earlier. Update
  recommended.
- **ASP.NET Core package: the app sees the visitor's own address and scheme on
  optimized requests.** In Inverse mode, the default, the app saw an optimized
  request as coming from the machine itself. A rule that decides by client
  address could then admit visitors it should refuse and refuse visitors it
  should admit, and an app that calls `UseForwardedHeaders()` could take the
  scheme or the host name of such a request from what the visitor sent. A
  stylesheet, script or image that the app serves only to local requests could
  also reach other visitors. The app now sees an optimized request exactly as
  one that is not optimized: the same client address, scheme, `Host` and
  `X-Forwarded-*` headers. It sees the optimizer's own requests for the files it
  rewrites from the address `224.0.0.0`, never as local requests. What the app
  gives only to some addresses also needs `Cache-Control: private` or
  `no-store`; see the upgrade notes. Affected: `WeAmp.PageSpeed.Sidecar` 1.15.0
  to 2.13.0 in Inverse mode. Update recommended.
- **Cross-site scripting in scripts that the module adds to a page is fixed.**
  Under certain conditions, a visitor could be made to run a script in their
  browser on the site's own address. The default filters are affected. Severity:
  medium. Affected: 2.13.0 and earlier. Update recommended. Combined JavaScript
  files get a new address once after the update, so browsers download them
  again. The text of some scripts that the module adds to a page differs from
  before: a site that lists such a script by hash in its
  Content-Security-Policy has to compute the hash again.

### Added

- New histograms of the time to serve an HTML page from the HTML cache and on a miss, split by AI
  agents and other visitors: `daemon_html_latency_served_agent_us`,
  `daemon_html_latency_served_browser_us`, `daemon_html_latency_miss_agent_us` and
  `daemon_html_latency_miss_browser_us`. `daemon_html_latency_markdown_served_us` holds the time for
  Markdown answers. They are recorded on
  Apache, nginx and IIS, not on Envoy.
- Admin console: the HTML cache has a page of its own. Beside the figures that were on the optimizer's
  status page, it shows how long pages took from the cache and on a miss (p50, p90 and p99), for AI
  agents and for other visitors, and how many pages were answered past their lifetime in the grace
  window.
- Apache: `ModPagespeedWebBotAuth on` now checks Web Bot Auth signatures
  against a local key file (`ModPagespeedWebBotAuthKeyDirectoryFile`) or fetched
  key directories (`ModPagespeedWebBotAuthKeyDirectoryUrl`), counts them, serves the counter endpoint (`ModPagespeedWebBotAuthPublicCounter`)
  and sets the `X_VERIFIED_BOT` environment variable, the Apache counterpart
  of nginx's `$x_verified_bot`: the verdict (`human`, `signed-agent`,
  `unknown`) or `<name>, ed25519-verified`, for use in `LogFormat`
  (`%{X_VERIFIED_BOT}e`) and `mod_headers`. `ModPagespeedWebBotAuthBotDetection`
  works as on nginx. Off by default; nothing changes for servers that leave it
  off.
- Web Bot Auth: `WebBotAuthKeyDirectoryUrl` now takes a list of key
  directories, comma-separated or by repeating the directive, up to 16, one
  per host; every URL must be on `WebBotAuthKeyDirectoryAllowlist`. Each
  directory is named by its URL's host, so a `WebBotAuthVerifiedBots` entry
  can name it as `keyid@host`, and keys without a `kid` match by their JWK
  thumbprint. When two directories publish one `kid` with different keys,
  the first listed is used. `WebBotAuthDirectoryHost` is no longer needed; it still renames
  a single directory, and with more than one URL the list is reported at
  startup and not fetched. A list that names a host twice, a non-https URL
  or more than 16 entries is a configuration error.
- Apache: key directories are fetched as on nginx: in the background, once per
  refresh for all child processes on one `FileCachePath`. Requests only use the
  keys that were fetched before.
- nginx and Apache: the new statistic `web_bot_auth_key_directory_fetch_disabled`
  is 1 while key-directory fetches are off for a server because its `FetchHttps`
  setting relaxes the certificate checks.
- Web Bot Auth: requests signed with a key that none of your key sources
  holds are now counted, in the `web_bot_auth_unknown_signer` statistic (with
  `WebBotAuthTelemetry` on) and in the counter document, whose exact form also
  lists up to 32 hosts their `Signature-Agent` claims under
  `unknown_signer_claimed_hosts`. These hosts are the requester's claim, not
  verified. When all 32 places are taken, a new host takes the place with
  the lowest count and continues from that count, so a count can include
  requests of hosts that held the place before, and a host that sends more
  than 1 in 32 of these requests keeps its place. The counter
  document starts counting afresh after the upgrade.
- Web Bot Auth: the new `WebBotAuthAcceptUnknownSigners` option (default off)
  serves such requests as a known agent, like a request whose User-Agent
  names one, and labels them `unverified` in `$x_verified_bot` /
  `X_VERIFIED_BOT`. No key is fetched for them. Anyone can add signature
  headers, so they get nothing that needs a verified signature: no
  `WebBotAuthVerifiedBots` name, no `WebBotAuthBotDetection` and no verified
  count. A signature that fails against a key you hold, or that is malformed
  or expired, stays `unknown`. With the option on, a request whose
  `Signature-Agent` names one of your key directories, with a key id that
  directory has not published yet, reads `key-not-ready` instead.
- A single key without a `kid` in `WebBotAuthKeyDirectoryFile` answers every
  key id, so with such a key no signer is counted or served as unknown.
- **A purge answer says what the purge did.** Besides `success`, the JSON
  answer of a purge from the admin console, and of a `PURGE` request, carries
  `rewrite` (`cleared` or `failed`, the module's own cache), `optimizer_cache`
  (`cleared`, `none_stored`, `not_cleared` or `failed`, the optimizer's HTML
  cache on that cache path) and `cache_path` (`this` when the URL's host is a
  server name on the answering cache path, otherwise `unknown`; the
  whole-server console also answers `other` for a server on another cache
  path). A purge that is refused or does not run answers as before.
- The admin console's `histograms` path accepts `names=`, a comma-separated
  list of histogram names, and then answers only those histograms.
- The admin console's cache answer lists each cache file in `cache_files`,
  with its `path`, `configured_size_bytes`, `reported_size_bytes`,
  `write_buffer_wraps` and `current_entries`; a per-host console lists only its
  own cache file. The configuration answer
  says in `per_host_statistics` whether statistics are kept per host.
- New statistics. Histograms of the time to serve HTML pages that are not
  eligible for the HTML cache or not looked up in it, split by AI agents and
  other visitors: `daemon_html_latency_ineligible_agent_us`,
  `daemon_html_latency_ineligible_browser_us`,
  `daemon_html_latency_uncached_agent_us` and
  `daemon_html_latency_uncached_browser_us`. Counters of HTML cache lookups
  by outcome and client class: `daemon_html_lookup_served_agent`,
  `daemon_html_lookup_served_browser`, `daemon_html_lookup_miss_agent` and
  `daemon_html_lookup_miss_browser`. Counters that split
  `ipro_daemon_served_original` by content type:
  `ipro_daemon_served_original_css`, `ipro_daemon_served_original_js`,
  `ipro_daemon_served_original_image` and `ipro_daemon_served_original_other`.
- Admin `/config` answer: `server_type` names the web server the module runs in ("apache", "nginx",
  "envoy" or "iis").
- Admin: a new `web_bot_auth_signers` page splits the Web Bot Auth counter by signer: each verified
  signer by its registered name or key directory, otherwise by a hash of its key, with its request
  count, and unknown signers by the host they claim. The counts are for the whole server. Exact
  counts, each signer's keyid, the claimed hosts and the day the count started (`since`,
  `YYYY-MM-DD`, UTC) are given only on the whole-server console, and only where admin access is
  restricted. A per-host console, or one with `PublicAdminAccess` on, gets coarse count ranges and
  only the signers named by the server's own configuration.
- Admin console, HTML cache: a "Signed agents" card shows those counts by signer. The Overview's AI
  agent traffic card links to it when signed agents were counted.
- Admin: a new `savings_by_host` page gives, per virtual host, the original and the optimized bytes of
  the images, stylesheets and scripts the module sent, the host with the most original bytes first. Hosts with nothing counted are left out, and past 20 hosts
  the rest are added up under `other`. A per-host console gets its own host only. It needs Apache with
  per-host statistics (`UsePerVHostStatistics`); elsewhere, and on nginx, Envoy and IIS, the answer is
  `{"per_host":false}`. With `PublicAdminAccess` on, internal host names are masked.
- Admin console, whole-server Overview and Savings: "Saved by the module" is split by host where
  `savings_by_host` names at least two hosts. Savings lists the hosts, with a "Not split by host" row
  for hosts without statistics of their own, and follows the host filter. Overview names a host that
  gives at least 75% of the figure ("Mostly www.example.test (83%)").
- Admin console, Overview and Savings: a line gives the saving over the last 24 hours, and Savings also
  over the last 7 days. The figures come from the statistics log, so they include the time before a
  restart, and run up to now. Where the log is too short, Savings says so and names
  `StatisticsLoggingMaxFileSizeKb`: at the default interval, 12 MB normally keeps at least a week.
- Admin console: a whole-server console with `PublicAdminAccess` on opens on a visitor view when its
  address names no page. It shows what the module saved, what the optimizer's cache saved, the share
  of requests served optimized and, where the HTML cache answers pages, the share of pages served from
  it and how quickly they were ready. A button shows one image from the cache beside its optimized
  copy; the cache is read only on that click. "Operator view" opens the full console. An address that
  names a page still opens that page, and a public per-host console still opens on Overview.
- Admin console: a new finding, "Many resource fetches fail", appears when at least 10 of the module's
  resource fetches, and at least 20% of them, failed or got an error status since the web server
  started or reloaded. It says how many could not connect or timed out and how many got an error
  status, and names likely causes, such as an origin that refuses the web server's own requests or
  answers with a 5xx error. Requests for old optimized URLs whose original is gone do not count.
- Admin console, Cache: the share of optimizations that missed their page's deadline, when any did.
  Those resources were sent as they were on that page.
- Admin console, URL detail: a page in the HTML cache now reads "Stored page.", with its size, when it
  was last read and whether there is a Markdown copy for AI agents. A "Purge this URL" link shows where
  purging is on.
- Admin console, Graphs: restarts and reloads are marked on the charts.
- The cache page of the admin console shows the number of entries and of full
  buckets for the main cache file and the small-object file separately, how
  many bytes of old cache files were removed, and how often a cache file was
  opened without a file lock.
- When `DaemonVolumePath` still names a directory that the optimizer has left
  after an upgrade, the log and the admin console say so and name the path to
  set. The web server starts, with in-place optimization off.
- **The admin console says when the web server cannot use the optimizer's
  cache.** When a web server process has not been able to open it for two
  minutes, the Overview shows since when, why, and what to do. The finding
  goes away by itself once the cache is in use again. The same state is in five
  new statistics, `optimizer_volume_*`. On IIS, responses to local requests
  also carry `X-Pagespeed-Init-Status: daemon-volume-unavailable`.
- **Statistics for a stored page that is briefly held by another process.**
  When a lookup in the HTML cache finds the page or its Markdown copy held by
  another process for longer than it waits, the request goes to the origin, as
  before. It is now counted in `daemon_markdown_fallthrough_busy` or
  `daemon_html_fallthrough_busy`, and no longer in the counter for a copy that
  is missing (`absent`).
- **Statistics tell a reload from a restart.** The new `server_start_ms` keeps its value over a reload, `server_reload_generation` counts the reloads, and `child_start_count` counts the serving processes that started. On IIS the worker process counts as the server.
- **Image counter for formats that are not optimized.** `image_rewrites_dropped_unsupported_format` counts SVG and ICO images.
- **Counter for old rewritten addresses.** `num_resource_fetches_original_gone` counts fetches that got a 404 or 410 for the original of a requested `.pagespeed.` address, usually a crawler that asks for an address of a removed file.
- **The statistics JSON names shared values.** On a host's own page, `server_wide` lists the statistics that are read from the whole server, and such a histogram has `"server_wide": true`.
- Admin console on a per-host console: counters, histograms and added graphs whose values are the
  whole server's, such as those of the disk cache, are labelled "whole server".
- **Pages whose Content-Security-Policy uses a nonce get the module's beacons
  and speculation rules.** The scripts of the critical images beacon,
  `add_instrumentation` and `insert_speculation_rules` carry the nonce of the
  response, so image filters learn which images are above the fold on these
  pages too. (Envoy never sends the images beacon.) Before, all three left such
  pages alone. This works when the policy is set by the application or by nginx
  `add_header`, also with `'strict-dynamic'`. The policy must allow requests to
  the site itself (`connect-src 'self'`). A policy from Apache's mod_headers or
  IIS `customHeaders` is not visible to the module. The other filters that add
  scripts still leave these pages alone.
- **Image preloads are kept, and name the optimized image.** A page's `<link
  rel="preload" as="image">` was removed when the module might give the image
  another address. It now gets the same new address as the image in the page, in
  `href` and in `imagesrcset`, so the preload and the image are one download
  (checked in Chromium, Firefox and WebKit). A preload is still removed when its
  image is not in the same part of the page (about 100 KB of HTML) or comes
  after the first 1024 image addresses, when a stylesheet may be its only user,
  when the image was put into the page itself, when it appears in several sizes,
  or when the preload has an `integrity` attribute and its address would change.
  Of the pages that React or another framework hydrates, only those of the
  Next.js App Router keep their image preloads, as described for Next.js pages.
  On the others, the module still removes preloads of images that it can
  rewrite. `PreserveSubresourceHints` works as before. With
  `ImagePreserveURLs` preloads stay as they are, unless a filter that still
  changes image addresses, such as `extend_cache_images`, is enabled by name:
  then they follow the image or are removed like on other pages. Three new
  counters show what happened: `image_preloads_kept`, `image_preloads_changed`
  and `image_preloads_removed`.
- **More responsive images are optimized.** The images in the `srcset` of an
  `<img>` that has no `src` are now recompressed, where before only their cache
  lifetime was extended. When an `<img>` has both `srcset` and `data-srcset`,
  as lazy loading scripts write it, both lists are optimized instead of only
  the first, so pages can now have `.pagespeed.` addresses in `data-srcset` too.
  Images in these lists are never resized. A `data-srcset` that is not a valid
  list, such as JSON or a URL template, is left exactly as written; a `srcset`
  without `src` that is not valid still gets the longer cache lifetime.
- **The `<source>` elements of a `<picture>` are optimized.** The images in their
  `srcset` are recompressed and cached longer. A source with a `type` keeps that
  type: one that says `image/jpeg` is never given a WebP. To leave a picture
  alone, put `data-pagespeed-no-transform` on the `<picture>`, or on its `<img>`
  or a single `<source>`. After the upgrade the server does extra image work
  until these images are in the cache.
- At most 256 image addresses per page are optimized in the lists that are new
  in this release: the `srcset` of an `<img>` without `src`, a `data-srcset`
  without `src` or next to a `srcset`, and the sources of a `<picture>`. Every
  address in these lists counts, also one that is there twice or cannot be
  optimized. Ordinary images do not count: not the `src` of an `<img>`, and not
  the `srcset` next to it. A list that no longer fits is skipped as a whole, and
  a shorter one after it can still fit. Nothing breaks: the skipped images keep
  their original addresses, except that those of a `srcset` without `src` still
  get the longer cache lifetime.
- New option `RewriteDataSrcset` (on by default). Turn it off to leave every
  `data-srcset` exactly as written.
- New option `RewritePictureSources` (on by default). Turn it off to leave the
  `<source>` elements of a `<picture>` exactly as written.
- As before, a preload of such an image in a `Link` response header is not
  changed, so a browser can fetch the original as well as the optimized image.
- `BlockPurges` decides which purges over the network are refused: `none`, `all`,
  or a list of `method` (one URL with the purge method), `console` (everything
  on the admin pages), `api` (the optimizer's API) and `whole` (emptying the
  whole cache). It can be set for the server, for a site and for a directory,
  and the nearest level wins in both directions. A directory never decides about
  a whole purge, and a whole purge that reaches other sites needs their consent
  too. The server-wide console purges or deletes one URL only where its own value
  and that of the site the URL belongs to allow it. For a host that no site
  names, also not with a wildcard, the server-wide value and the site that answers
  decide. A refused purge is answered with 403.
- Purges of many single URLs no longer empty a cache that `BlockPurges` protects.
  The record of purged URLs has a fixed size, and making room in it can empty the
  whole cache. Where a purge of the whole cache is not allowed, a purge that finds
  the record full fails instead: the purge method answers 503, and the console
  shows the reason. Touching `cache.flush` on the server makes room.
- `IgnoreClientDirectives` decides which requests of a client have no effect:
  `none`, `all`, or a list of `reload-html`, `reload-files` and `no-transform`.
  The default is `reload-files`, as before. It can be set for the server, a site,
  a directory, a `location` or a match block.
- `DisableRewriteOnNoTransform off` now also applies to the files the optimizer
  handles: a stylesheet, script or image whose origin sends `no-transform` is
  optimized like any other. It counts for files stored from then on; purge a file
  to apply it at once. The answer then carries no `no-transform`.
- The statistics count refused purges (`purges_blocked`) and requests that would
  have had another answer without `IgnoreClientDirectives`
  (`client_directives_ignored`). The log names the setting that refused a purge,
  at most once a minute per site and kind, and at the start it lists the values of
  both settings in use and those that have no effect.
- The admin console's Cache page says when `BlockPurges` or a public console
  stands in the way of a purge, and names what works on the server instead: a
  command to run there, or `cache.flush`. A console with `PublicAdminAccess on`
  no longer shows purge buttons, also with `BlockPurges none`: that setting only
  makes the server accept the requests.
- The admin console's Configuration page lists which of the settings that relax
  or tighten the safe defaults differ from their default, such as `HonorCsp`
  and `BlockPurges`.
- **The module's statistics are available as Prometheus metrics.** Add
  `?format=prometheus` to a statistics page (`StatisticsPath`,
  `GlobalStatisticsPath`, or the `statistics` page below an admin path) on
  nginx, Apache, IIS or Envoy. The answer is a fixed, documented set of
  counters and histograms named `pagespeed_module_*`: rewrites, bytes
  delivered, cache lookups, fetches, HTML cache and page timings. The access
  rules are those of the page itself, and there is nothing to switch on.

### Changed

- **A module built from a git checkout shows the build stamp `source` in the
  admin console.** The console bundle committed in the source tree now carries
  the fixed stamp `source` instead of a `git describe` version such as
  `v2.12.0-73-g3ed44f2ed`, and it is refreshed at each release. Release
  packages and the release source tarball are unchanged: their console shows
  the release version. To stamp your own build with `git describe`, rebuild
  the console with `CONSOLE_VERSION_STAMP=describe
  pagespeed/system/console/build.sh` before building the module.
- Key-directory fetches always verify the server certificate and host name,
  whatever the server's other fetch settings say. If a server's fetch settings
  would weaken this, key-directory fetches are turned off for that server and
  one line is logged at startup; a local key file still works.
- Key-directory fetches connect directly to the key directory's host. They no
  longer use `FetchProxy` or a proxy from the environment (`https_proxy`,
  `all_proxy`), and there is no setting to send them through one. If your
  server can reach the internet only through a proxy, these fetches now fail:
  allow direct HTTPS connections to the key directory's host, or download the
  keys yourself and set `WebBotAuthKeyDirectoryFile` (on nginx also
  `RslCapKeyDirectoryFile`). Remove the key-directory URL when you do, and
  change any `@<directory host>` in `WebBotAuthVerifiedBots` or `RslCapIssuer`
  to `@file`. You then have to update that file when the keys change. With
  neither, signatures that need a fetched key are not verified, and with
  `RslCapEnforcement` on, requests whose token needs such a key get a 401.
- Web Bot Auth key directories are refreshed by one serving process at a
  time per cache path, instead of by every worker, when shared-memory
  locking is on. The other processes read the keys it cached.
- A key-directory refresh interval above 43050 seconds (about 12 hours) is
  lowered to 43050 seconds, with one line logged at startup, so cached keys
  always outlast the time another process needs to take over refreshing.
- A key-directory fetch now tries each address its host name resolves to, in
  order, until one returns a verified response, all within the fetch's time
  limit. The name lookup counts toward that limit too, so a slow name server
  no longer holds up a worker that is shutting down.
- Web Bot Auth (nginx): the signed `@authority` now keeps a non-default port
  and a trailing dot, as RFC 9421 requires. Signatures that include them now
  verify; signatures that leave them out no longer do. Requests on the
  default ports 80 and 443 are unaffected.
- Web Bot Auth: a signed request no longer reads the metadata cache to find
  a key from a fetched key directory. Each serving process keeps
  an index of the fetched directories' cached keys, rebuilt every few
  seconds, so a lookup costs the same with one directory or sixteen, and
  for a key id no directory has. A key a directory publishes is used within
  seconds of the refresh that cached it, by every process; a directory that
  publishes an empty key set stops answering at the next rebuild.
- Web Bot Auth counter document: `unknown_signer_other_hosts` holds
  requests without a host the table can hold, and requests that arrive
  while another request is writing the place they would take; with many new
  hosts at once across worker processes, that can be a noticeable share.
- **Purging a URL, or the entire cache, from the admin console now also clears
  the optimized copies of CSS, JavaScript and images kept for in-place
  optimization, on every host that uses the optimizer.** Other server
  processes follow within `CacheFlushPollIntervalSec`. A purged file is served
  through the ordinary path until the optimizer has checked it again and made
  a new optimized copy. After a few hundred URL purges, older optimized files
  are refreshed once. Two new statistics: `ipro_daemon_fallthrough_purged`
  counts requests whose optimized copy was older than a purge, and
  `ipro_daemon_purge_epoch_read_failed` counts failed reads of a site's last
  purge time; while those reads fail, the site's optimized files are not
  served.
- **The admin console is redesigned.** The Cache page has Summary, Storage and
  Purge tabs, and "Inspect a URL" there replaces the cache lookup tab. The HTML
  cache report has a page of its own. Graphs is in the sidebar and draws
  counters, rates and bytes from zero. Histograms draws each distribution on one
  time axis. Every page fits a phone.
- Admin: the purge set is now read as `cache?purge_set`, and the console uses that name. The older
  `cache?new_set` still works. If a proxy in front of the console allows admin reads by query, allow
  the new name.
- Statistics log: eleven more counters are logged: `num_resource_fetch_failures`, and counters for
  stored originals by type, requests from AI agents and HTML cache lookups. Their graphs now keep
  their history across a web server restart. The renamed `pcache-cohorts-beacon_*` statistics add twelve
  more. A log sample is somewhat larger for it; at the default interval and size limit the
  log still holds more than a day.
- Admin: with `PublicAdminAccess` on, server paths are shortened to their last part (`…/pagespeed`), and
  cache servers, proxies and loopback or private addresses with a port read `[internal address]`, in
  the configuration, the cache status and the logs. This is best-effort, and request paths in log
  lines may be shortened too. Where admin access is restricted, the full text is shown as before.
- Admin console, Savings: one table, the savings ledger, replaces the separate headline figures. It has
  a row for the module's own rewriting, one for responses from the optimizer's cache and one for the
  optimizer's own count, each with what it counts and since when. The rows are never added up. One
  switch chooses between "Since counting started" and "Recorded history", and is kept in the address.
- Admin console: savings figures have new names. "Saved in delivery by this server" is now "Saved by
  the module", "Saved by the optimizer's cache" is "From the optimizer's cache", "Saved at rewrite
  time" is "Rewrite-time savings", and "Resources not usable for optimization" is "Resources the
  module could not use".
- Admin console, per-host consoles: when the module's own saving for the host is under 1%, Overview and
  Savings lead with the optimizer's own count for that host. It is given in bytes, compression
  included, without a percentage, because the optimizer does not split compression out per host.
- Admin console, Overview: a saving by the optimizer's cache under 1% of the module's saving is no
  longer a headline figure; Savings still shows it. On a server that serves stored HTML pages, that
  tile shows the share of HTML pages served from the cache instead.
- Admin console, Overview: each line of the resources tile gives its base ("10 of 1,204 resource
  fetches"). The tile also counts requests for optimized URLs that were answered "not found".
- Admin console: "Served optimized" is now a share of CSS, JavaScript and image requests only. Stored
  originals of other types no longer lower it.
- Admin console, Rule packs: the page opens with what is configured and what it did, such as pages
  evaluated and changes applied. A pack that the answering server process has not read yet, but that
  today's decision log shows in use, says so. The counters are a table with their meaning. The
  decision log puts rule, action and reason first, wraps long paths instead of cutting them off, and
  shows its filters and its raw-log link only when there is something to filter or read.
- Admin console, Graphs: a graph leads with its average over the range, with the newest interval on its
  own line. Shares are drawn over at least 20 requests or lookups, so they no longer swing between 0
  and 100%. With all counters shown, those with a logged history come first and
  the others are tagged "Live only".
- Admin console: Graphs keeps its time range in the address, so a reload or a shared link opens the
  same range. An address that names a view, section, log source or log level that a page does not have
  is corrected to the one shown.
- Admin console, Statistics: counters that this release never records are left out of the "N of
  M" count.
- Admin console: savings counted by the optimizer say since when its counters
  count ("since the optimizer's counters started 8 d ago"), on Overview,
  Savings and the optimizer page. From optimizer 2.14 these counters survive a
  restart of the optimizer; with an older one the console still says "since the
  optimizer started".
- **The cache has a new file format, and starts empty once after the
  upgrade.** This applies to the module's own cache and to the optimizer's
  cache, which moves from `/var/cache/pagespeed-optimizer/v3` to `v4`.
  Results that are kept in a shared Redis or memcached server are built again
  too. The first visits after the upgrade are slower.
- **Old cache files are removed.** When Apache, nginx or Envoy starts or
  reloads, it deletes cache files in its `FileCachePath` that an earlier cache
  format left behind, and files of another cache size that were not written
  for 24 hours. A file that a process has open always stays, so after a
  graceful reload the old file goes at a later start or reload. This works on
  local file systems only. On IIS it applies to the per-site directories the
  module makes itself, not to a `FileCachePath` you set for a site.
- **An optimizer cache that does not match no longer keeps the web server from
  starting.** When the optimizer has no cache file of the size it publishes,
  or that file is damaged, in-place optimization stays off, the log says why,
  and it comes on by itself once the file is usable. On IIS the site serves
  normally with in-place optimization off. The module never creates or removes
  a cache file in the optimizer's cache directory any more.
- **Animations of more than 36 frames are no longer converted to AVIF.** With
  `convert_to_avif_animated` on, an animation of up to 36 frames is converted
  as before. A longer one is now served as animated WebP where
  `convert_to_webp_animated` is on and the client accepts it, and otherwise
  unchanged. `ImageMaxAnimatedFrames` (default 200) still limits both formats
  and cannot raise the AVIF limit.
- **SVG and ICO images no longer count as unknown.** `image_rewrites_dropped_mime_type_unknown` only counts images whose format could not be recognized. An alert on this counter can need a lower threshold.
- **The whole-server console looks a URL up as its own host does.** It uses the settings of the host in the URL and names that host in the answer. A host that is not configured by its exact name is refused, unless the server has only one site and that has no exact name.
- **A rule pack without a signature is logged less often.** On nginx and Apache the line is written once per version of the pack after each start or reload, no longer once per process.
- Admin console, Overview and visitor view: a saving over little data is no longer the headline. In the
  first 30 minutes after a start or reload, and while the saving covers under 1 MB of originals or is
  under 1%, the tiles show the last 24 hours from the statistics log, where the log has a better
  figure. Without one, a saving close to zero reads "Too early for figures" in those 30 minutes. After
  that, while it covers under 1 MB of originals, it reads "Not enough traffic yet" or, when the module
  processed at least 100 pages and saved under 1%, "Little left to save". Where something you can act
  on holds savings back, such as a domain that is not authorized, the tile names that instead.
- Admin console, Savings and URL detail: SVG and ICO files, which the module never changes, no longer
  ask for action under "Image format unknown". Each reason links to the log entries that name the
  files, where the log has them.
- Admin console: charts and notes say "restart or reload" where they said "restart", because a
  configuration reload also starts the counters again on most web servers. Overview, Savings and
  Histograms say which of the two it was, for example "since the web server reloaded 2 h ago".
- Admin console: the savings tables have one column order: original, sent, saved, smaller by.
- Admin console: "Inspect a URL" accepts an address without a scheme, such as
  `www.example.com/page`, and looks it up as https.
- **Fewer round trips to memcached and Redis for each HTML page.** The records
  that the module keeps about a page (such as its critical images) are now read
  with one request to the external cache, not one after the other. Other
  lookups of several keys at once also take one round trip with Redis for up to
  16 keys (with Redis Cluster, one per server). The `pcache-cohorts-*` hit
  latency histograms now count the time until all records of the page are in.
- **Statistics renamed:** `pcache-cohorts-beacon_cohort_*` (hits, misses,
  inserts, deletes) is replaced by `pcache-cohorts-beacon_asked_css_*`,
  `pcache-cohorts-beacon_css_*`, `pcache-cohorts-beacon_asked_images_*` and
  `pcache-cohorts-beacon_images_*`. What browsers reported is now kept in these
  four records.
- The critical images beacon is left out of a page whose Content-Security-Policy
  does not allow requests to the beacon URL (`connect-src`, or `default-src`
  when there is none). The browser blocked them, and the page was measured again
  and again without a result.
- `client_domain_rewrite` and the experimental image information script are left
  out of a page whose Content-Security-Policy forbids inline scripts. The browser
  blocked them there.
- Tightens which client addresses count as local for the admin pages: only
  `127.0.0.0/8`, `::1` and the IPv4-mapped form of `127.0.0.0/8`.
- On a console with `PublicAdminAccess on`, purging a URL and deleting a cache
  entry are only accepted from the server itself. On Envoy no request counts as
  coming from the server itself. `BlockPurges none` allows them from everywhere
  again. A list with `console` in it, or `all`, refuses them for
  everyone, also for an administrator who opens the console on the server itself.
  Touching `cache.flush` in the `FileCachePath` directory still empties the cache
  there.
- The response to a request with `Cache-Control: no-store` is not stored for
  files either, as it already was not for pages. The request may still be answered
  from what is stored.
- `DaemonServeHonorRequestFreshness` is now an older name for a part of
  `IgnoreClientDirectives`: `on` takes `reload-files` off the list, `off` puts it
  on. Existing configurations keep working.
- Touching `cache.flush` in the `FileCachePath` directory now empties the cache
  with `EnableCachePurge on` as well, and purging a URL afterwards does not undo
  it. A file whose time is in the future is applied when that time comes. If
  `CacheFlushFilename` names `cache.flush` while `EnableCachePurge` is on, the
  file holds the purge record and touching it still does nothing: a warning at
  the start says so. Remove that line to be able to empty the cache with
  `cache.flush`, above all where `BlockPurges` refuses purges.
- **Module scripts, web fonts and `crossorigin` files of a page's own site are
  served optimized with the optimizer.** Chrome and other Chromium browsers send
  an `Origin` header with `<script type="module">`, its imports, web fonts, and
  scripts, stylesheets and images with a `crossorigin` attribute, also when the
  file is on the site itself. Since 2.10.0 every such request was left to the web
  server. Now it is answered from the optimizer's cache when the browser says
  that the request is to the page's own origin (`Sec-Fetch-Site: same-origin`)
  and `Origin` equals the scheme, host and port of the request. Requests from
  other origins still go to the web server, so its CORS headers keep working.
  - Browsers send `Sec-Fetch-Site` only to HTTPS sites and localhost. Behind a
    proxy that ends TLS, `RespectXForwardedProto` has to be on.
  - These answers carry `Vary: Origin`. A CDN that ignores `Vary` can store an
    answer without `Access-Control-Allow-Origin` and give it to another site.
    That could already happen with any request without `Origin`; it can now
    happen more often. If other sites use your fonts or scripts through such a
    CDN, send `Access-Control-Allow-Origin` with every response for those files,
    not only when the request has an `Origin`.
- Admin console, Help and diagnostics: the page no longer refers to support plans. It links to where
  you can ask questions and report bugs, and gives an address for paid support.
- On IIS, a response of a type the module never optimizes, such as an archive, a video or a document, is no longer kept out of the caches of IIS on the first request for its URL.
- **Lookups of many keys in memcached go in groups of 16,** so that other
  lookups can get their turn in between. When a server does not answer, or
  refuses the connection, the rest of the lookup counts as not found. A server
  that accepts connections and never answers now counts in `memcache_timeouts`,
  and is left alone for a while after a few errors, also when many keys are
  looked up.
- **Fewer files are inlined.** Scripts stay external in pages with a
  `<frameset>`. Stylesheets with an `&` stay external in pages served as XHTML,
  and so do scripts and stylesheets with escape codes of the ISO-2022-JP charset
  in all pages.
- **Fetches of optimized resources have the work limits of a page.** The images
  and imports of a stylesheet that is rebuilt for a request load four at a time,
  so the first request for a stylesheet with many images can take longer than
  before. A stylesheet that needs more work than the limits allow is served
  complete, with some or all of its images and imports as they were written.
- **At most 2 MB of large stylesheets are optimized at the same time** in one
  server process, not counting those under 100 kB. The others are served as they
  are and are optimized for a later request. The statistic
  `css_filter_large_put_off` counts them.
- **Repeated attributes of an element are left as written.** When an element has
  the same URL attribute more than once, only the first one, which is the one
  browsers use, is optimized.
- **Very long Content-Security-Policies.** A page whose policies name more than
  2000 sources in all directives together is served without optimized
  resources.
- **`inline_import_to_link` makes at most 1000 links for one page.** A `<style>`
  past that stays as written.
- **A charset of more than 64 characters is ignored,** as in browsers, in the
  headers of a page and in its meta tags.
- HTML cache: in report-only mode the server keeps up to the first 1 MiB of a page while it is being sent (was 64 KiB). What is above 64 KiB counts against the memory budget of the HTML cache, of which these copies use at most half.

### Fixed

- Reading the statistics history for the admin console's graphs no longer
  logs "Slow read operation" warnings, which then showed up in the console's
  messages.
- Admin console, URLs: the filter and the sort now cover the whole URL index, up to 2,000 URLs, instead
  of only the 50 rows on screen. The page says so when the index holds more, or when a busy optimizer
  stopped the read. The index is read again every minute, and at once on Refresh.
- Admin console, URL detail and Savings: a stylesheet or script that is only stored compressed is no
  longer called "Optimized". URL detail reads "Stored compressed. Not rewritten.", and Savings labels
  the optimizer's split by type "Sent uncompressed" and "Sent compressed".
- Admin console, URL detail: a pasted address no longer waits on "Looking up this URL…" while the URL
  index is busy. The page refreshes every 30 s instead of every 10 s. A "Partial" status says which
  copy is not stored. The optimizer's compressed Markdown copies and other internal records have names.
- Admin console, URL detail on a per-host console: the page leads with the module's own answer and says
  that the optimizer's record is on the whole-server console, instead of "Unknown".
- Admin console: images skipped under load ask for action only from 10 skipped images that are at least
  5% of the skipped and rewritten images together. Before, a single one brought advice to raise
  `ImageMaxRewritesAtOnce` or add capacity. The "Image work dropped under load" finding has the same
  threshold.
- Admin console: "Optimizer threads busy" is a finding only after all threads were busy at every check
  for 3 minutes. Before, a short burst of image work was enough.
- Admin console: two people who view the console at the same time no longer get "429 Too Many Requests"
  on the optimizer's status, statistics and cooldowns. A second request waits for the read in progress
  and gets its answer.
- Admin console: the console page is no longer downloaded in full on each
  visit when a compressor such as Apache mod_deflate, mod_brotli or nginx gzip changed its entity tag.
  The server now recognizes the changed tag, and a list of tags, and answers 304 Not Modified.
- Apache: a response that says `PageSpeed: off` is no longer rewritten when
  `MOD_PAGESPEED_OUTPUT_FILTER` is configured twice, for example by the package's server-wide
  `AddOutputFilterByType` line plus one in a virtual host. Before, the second filter instance rewrote
  such a response and replaced its caching headers.
- Admin console: configuration snippets no longer pick a web server from the `Server` response header,
  which a proxy in front may write. They follow your own choice or the web server the module reports,
  and otherwise ask you to choose. On Envoy they say that the tabs are for the other web servers.
- Admin console on IIS: the settings for turning purging on and for `DaemonVolumePath` now have an IIS
  form.
- Admin console: the top bar no longer says "Connected" while the statistics get no answer. It says
  "Partly connected: statistics not answering".
- Admin console, Cache: the page now shows when the entire cache was last purged, also when that was
  done by touching the `cache.flush` file. Help and diagnostics gives the same time.
- Admin console, Cache: the optimizer's count is labelled as stored objects, which is not the number of
  URLs, and a cache file shows its configured size beside the size it reports. The file-system metadata
  cache reads "not in use" instead of "Not configured"; it is set up only with memcached or Redis.
- Admin console: Rule packs, the HTML cache page, Graphs and Statistics say which time zone their times
  are in. Rule packs showed UTC while Logs showed local time; it now shows local time, with UTC on
  hover. Times are in 24-hour form everywhere.
- Admin console, Statistics: counters that hold a moment, such as `process_start_ms`, show a date and
  time, with the raw value on hover.
- Admin console: ages are no longer rounded down to the whole hour ("1 h ago" for 1 h 28 min), a
  duration under ten seconds keeps one decimal, and a share of 99.6% reads "over 99%" instead of
  "100%".
- Admin console on a per-host console: the count of recent warnings says that it comes from the whole
  server's log, and the optimizer's figures by type and by request class are marked "whole server".
- Admin console, whole-server console: the host filter is offered only on pages it narrows, with the
  same hosts on each: those the optimizer served. Under a filter, Logs counts only the lines that name
  that host.
- Admin console, URLs and Logs on a per-host console: opening the page no longer causes a refused
  request (403) in the browser console.
- Admin console: internal names on Histograms, the HTML cache page, the Cache page and the optimizer's
  request classes are put in words.
- Admin console on a phone or a narrow window: tables, tabs, tiles and the top bar fit the screen, the
  URLs page has a "Sort by" control, and links and toggles are easier to tap.
- Admin console with a screen reader: log entries read as a list, links and buttons with the same text
  say what they belong to, and the Overview's findings are read out only when one comes or goes.
- Servers (virtual hosts) that share a `FileCachePath` but have different
  values for `FileCacheSizeKb` or `FileCacheSmallTierPercent` now always share
  a cache with the largest value that one of them sets; the default counts
  only when none of them sets the option. Before, the server that was set up
  first decided, and that could change with every restart, which also started
  a new, empty cache. A warning in the log reports servers that set a smaller
  value than the one used.
- A request no longer waits for minutes while another process creates the
  optimizer's cache file. It waits at most 250 milliseconds, is served without
  the optimizer, and the module tries again about once a minute.
- When the module was upgraded before the optimizer had restarted, in-place
  optimization stayed off until the web server was restarted. It now turns on
  by itself once the upgraded optimizer runs.
- A `FileCacheSizeKb` that is negative or too large to express in bytes is now
  replaced by the nearest valid value, with a warning in the log.
- In-place optimization no longer turns itself off until the next restart when
  the optimizer replaces its cache file, or changes the cache size, while the
  web server is opening that file.
- After a purge of the whole cache, a cache file of an earlier size beside the
  current one no longer keeps in-place optimization off.
- On IIS, a configuration change could in rare cases crash the worker process
  while the HTML cache was in use. The module now stops its background work for
  a site before it releases that site's previous configuration.
- On Apache, a child process that ended while the HTML cache was in use could
  in rare cases crash on its way out, mostly with a slow disk and the prefork
  MPM. The child now stops its background work first, for at most two seconds.
- On Apache 2.4.48 and older with the event MPM, old child processes could stay
  for up to 30 seconds after a graceful restart, waiting for idle connections
  the module had opened to its own server. The module now closes idle fetch
  connections after one second on every MPM and Apache version, as it already
  did on prefork. This applies to all of its fetches, also those from mapped
  origins.
- Apache with the prefork MPM could log a crash of a child process
  ("exit signal Segmentation fault" or "Aborted") when it was stopped with
  `httpd -k stop` or restarted with `httpd -k restart` while handling a
  request. A child could also hang then until Apache killed it. A child that
  is stopped during a request now ends without cleaning up the module's
  memory, so the module's cleanup no longer makes it crash. In rare cases a
  child can still hang until Apache kills it, or crash, when the stop comes
  while it is allocating memory. An idle child could also crash, when a
  background thread received Apache's signal. Those threads no longer receive
  it. A child that was stopped while it was starting could crash too. It now
  finishes starting first.
- With `EnableCachePurge` on, a new server process reads the purge record of a cache directory the
  first time it needs it, also when another cache directory's record was read just before.
- **Graphs and histograms of a host agree with its statistics page.** The statistics log of a host kept 0 for values that belong to the whole server, such as the disk cache counters. The log and the histograms now read them from the same place as the page.
- Admin console on a per-host console: images skipped under load are now counted on Savings and URL
  detail. Before, they were missing there.
- Admin console on a per-host console: where the server keeps no statistics per host, the module's
  figures on Overview, Savings and URL detail are labelled "whole server", which they are. They were
  labelled "this host".
- Admin console: the console no longer stays blank in a browser whose language setting is one that
  JavaScript does not accept. It then shows numbers in the English form.
- Admin console on a per-host console: warnings that are certainly about another host, such as its
  statistics log, are left out of this host's count of recent warnings.
- **`prioritize_critical_css` handles stylesheets that declare no character
  set.** On a UTF-8 page, one non-ASCII character in the critical rules of such
  a stylesheet, for example an arrow in a `content:` value, no longer keeps its
  critical rules from being inlined. The stylesheet has the page's character
  set, as in browsers. On pages in another character set it is left as it is.
- **The debug filter says why critical CSS was not inlined** for a stylesheet:
  its character set, an import, an `@scope` rule without a scope start, or
  nearly all of it being critical.
- **A stylesheet with a byte order mark has the character set that the mark
  names**, also when its `Content-Type` header names another one, as in
  browsers. `inline_css` and `prioritize_critical_css` no longer inline
  such a stylesheet into a page in the header's character set, where its
  non-ASCII characters came out garbled.
- **Apache: `?PageSpeedFilters=+debug` shows the critical images and critical
  CSS data of the page itself.** Such a view used its own, usually empty,
  record and reported that no data was available.
- **Envoy: pages no longer carry the script that measures critical CSS.** Envoy
  has no handler for its reports, so they went to the origin server and
  `prioritize_critical_css` never got any data.
- **Reports from browsers are no longer lost on busy pages.** A page view that
  was under way when a browser's report on critical CSS or critical images was
  stored could undo it, and reports of the two kinds could undo each other.
- **Crawlers and monitors no longer keep a page from being measured.** After six
  page views without a report from a browser, a page was asked to measure its
  critical CSS and images only every 500 seconds. Page views that look like a
  browser opening the page are now timed separately from all others. While no
  reports arrive, the interval grows step by step, to a minute for browsers and
  to 500 seconds for others. Known crawlers and pages fetched in advance are
  not asked. On a page that is measured well, browsers and other clients are
  now each asked once per interval, so the script and a cache write can occur
  up to twice as often as before. On a page that no browser ever reports on,
  for example because a firewall blocks the reports, the script is now added to
  about one page view a minute; a larger `BeaconReinstrumentTimeSec` makes that
  rarer, and turning `prioritize_critical_css` off stops it for critical CSS.
- Apache: a Content-Security-Policy sent by a CGI script or by PHP-FPM is
  honored. Before, the module wrote scripts and styles into such a page that the
  browser then blocked.
- **CSS: combining no longer loses the first rule of a stylesheet.** When a
  stylesheet ended in a stray `;` (or in other text after its last complete
  rule, such as a `//` note), browsers dropped the first rule of the stylesheet
  that was combined after it. Such a stylesheet now stays on its own.
- CSS: an `@import` with media is no longer flattened when the imported
  stylesheet has a rule after a stray `;` or `}`. Browsers ignore that rule, but
  can apply it inside the `@media` block that flattening writes.
- CSS: joining neighbouring `@media` blocks no longer loses a rule when the first
  block ends in an at-rule without a `;`.
- **CSS: a rule after a stray `;` inside a block no longer starts to apply.**
  In `@media`, `@supports`, `@layer` and `@container` blocks, most browsers
  ignore the rule after a `;`. The minifier removed the `;`, so the rule
  started to apply. The `;` and the rule after it are now written as they are in
  the original; the rules around them are still minified, and a `;` at the end
  of the block is still removed. A stylesheet in which the two cannot be kept
  together is left as it is.
- `pagespeed-doctor` no longer advises giving the cache directory of the
  optimizer to the web server user. It did so when that user was not in the
  `pagespeed` group, and after that command the optimizer did not start. The
  doctor now names the missing group membership as the cause, and its command
  also reloads the web server, which the new membership needs. If you followed
  the old advice, run the new `pagespeed-doctor` as root: it recognizes the
  wrong owner and prints the command that gives the directory back to the
  optimizer.
- `pagespeed-doctor` prints the repair commands for all cache directories with
  a problem, not only for the last one.
- When the cache directory of the packaged optimizer is missing,
  `pagespeed-doctor` prints the command that creates it with the right owner. It
  used to advise creating it for the web server user.
- With the Apache package on Enterprise Linux 10 and SELinux enforcing, the
  optimizer worker did not start (`Failed to bind to
  /run/pagespeed-optimizer/notify.sock` in its journal), so in-place
  optimization stayed off. The web server itself kept working. The package's
  SELinux policy now covers Enterprise Linux 10.
- **Envoy: pages on an HTTPS listener are optimized.** Their stylesheets,
  scripts and images were fetched over plain HTTP from the HTTPS port, which
  failed, so the pages were served unchanged.
- **Envoy: no double work on the module's own fetches.** A resource the module
  fetched through its own listener was looked up and recorded a second time.
- **Envoy: the console uses the options of the virtual host and the request.**
  The cache lookup could report a miss for a resource that was in the cache.
- **Envoy: HEAD responses for pages carry the same `Vary` as GET.**
- **HTML cache: a stored page is also removed when its entry is in use at that
  moment.** This applies to a page that is removed because a rule turns the
  cache off for its path, or because the origin answers that the page is gone
  or may no longer be stored.
- **Next.js pages (App Router) no longer download a preloaded image twice.** The
  module removed the page's `<link rel="preload" as="image">` and gave the image
  an optimized address. React then added the preload again with the original
  address, so browsers fetched both files. When the image got another address,
  the preload now stays, with `media="not all"`: React finds it and adds
  nothing, and browsers fetch only what the image asks for: one download instead
  of two, checked in Chromium, Firefox and WebKit on Next.js 14 and 15. A
  preload without `href` in the body of the page is no longer removed either,
  which made hydration fail.
  As before, both files can still be fetched when the image comes more than
  about 100 KB of HTML after its preload, when that much HTML comes before the
  first `self.__next_f` script, when the preload is in a `Link` response header,
  and on pages of the Next.js Pages Router and of other React applications.
- **IIS: a new site uses its disk cache right away.** After a fresh install,
  or for a site added later, the first worker process started the cache before
  the site's cache directory existed. It then kept optimized files in memory
  only, until the application pool restarted.
- **IIS could keep serving a busy page without optimizations** until its cache
  entry expired. The same could happen to stylesheets, scripts and images. The
  page or file itself was intact.
- **IIS: a site's statistics history no longer starts over when its log is
  full.** With `StatisticsLogging` on, the log of one site could not be
  shortened at its size limit (`StatisticsLoggingMaxFileSizeKb`), so the
  console's graphs for the site lost their history, and the log looked empty in
  Explorer. It is now a normal file, `stats_log_<site>_<port>`; the history
  logged before the upgrade is not carried over. The file `stats_log_<site>`
  of an earlier version is no longer used and may be deleted.
- Stylesheets and scripts of the site itself that a page names with an
  `integrity` hash are served with the bytes of the origin. In-place
  optimization replaced them with a minified copy, which browsers then refused;
  JavaScript modules in Firefox and first page views were hit most. The module
  now reads the hashes of `<script>` and `<link>` elements, import maps and
  `Link` response headers in every page before it sends the page, and keeps the
  list in `integrity-pins.v2` next to the file cache, shared by all processes
  of the server. Copies that an earlier version stored are not used. Files
  without a hash are optimized as before. A file that only a script names with
  a hash (`fetch()` with `integrity`), or that is named only by pages the
  module does not parse, is still optimized; exclude it with `Disallow`. A
  browser or CDN can keep a copy from before the update until its lifetime
  ends. New statistics: `integrity_pins_added`, `integrity_pins_no_room`,
  `integrity_originals_served_pinned`, `integrity_originals_served_full_bucket`,
  `integrity_originals_served_wildcard`, `integrity_full_buckets` and
  `integrity_wildcards_active`.
- The list of files with an `integrity` hash has a limit for each site: 4096
  names in one day, where a file on another host counts twice. Of a site past
  it, all stylesheets and scripts are served as the origin sends them until
  the end of the next day, and the log says so once a day with the name of the
  site; other sites of the same cache directory normally keep their own limit.
  On a server with a very large number of sites, some of them can share a
  limit, or all of them can be served this way; the log then says so. If a site
  past its limit names files of another host, all sites of the cache directory
  serve files as the origin sends them to pages of another origin in that time,
  with `Vary: Origin`. As with any file that gets its first hash, a copy that a
  browser or a CDN already holds is not affected: a CDN can hold an optimized
  file from before that time, and with `ModifyCachingHeaders off` a page that
  is kept for more than a day can outlast it. New statistics:
  `integrity_pins_over_budget`, `integrity_originals_served_over_budget`,
  `integrity_originals_served_other_origin`, `integrity_budgets_in_use` and
  `integrity_over_budget_active`.
- Stylesheets and classic scripts with an `integrity` attribute get a
  cache-extended URL whatever the lifetime of the file. Before, a file with
  more than a month of lifetime left kept its own URL, which can answer with a
  minified copy that the browser then refuses. The extended URL always has the
  bytes of the origin and stays on the origin of the page; where that is not
  possible (another host, or a stylesheet whose URLs would have to change) the
  element is left alone.
- A cache-extended URL of a file that has a long lifetime itself is answered
  with that long lifetime. It was answered with `private, max-age=300`.
- **nginx with the optimizer worker: a site that uses `add_header` gets its
  images, stylesheets and scripts optimized in place.** One such header, HSTS
  most often, used to switch that off for every file it was added to. nginx adds
  the header to the optimized answer too, with the value of the location that
  serves it. A header that the origin itself sends still keeps a file on the
  ordinary path; the log names it.
- **nginx with the optimizer worker: `add_header Cache-Control` and `add_header
  Vary` no longer lead to a second line** on files served from the worker's
  cache.
- **nginx: files you store compressed are not compressed a second time.** Without
  a `gzip` directive in the configuration the module turns gzip on, and a
  stylesheet, script or other file whose compression is stated with `add_header
  Content-Encoding gzip;` was then compressed twice, so browsers could not read
  it.
- **nginx: stylesheets, scripts and SVG images are compressed on a stock Debian
  or Ubuntu configuration.** Their `nginx.conf` has `gzip on;` without
  `gzip_types`, and that line used to cancel the module's whole compression
  setup, so with the optimizer worker the optimized files, files with a query
  such as `style.css?ver=6.4` and `.pagespeed.ce.` files were sent uncompressed.
  A `gzip on;` with no other gzip setting now covers stylesheets, scripts and
  SVG images in blocks with `pagespeed on`.
- **nginx: `Vary: Accept-Encoding` is no longer sent twice** when the module set
  up compression and the origin already sends that header.
- **nginx: your own `gzip_proxied` now also works below `pagespeed on;`.** Placed
  after that line, in the same block or in a block around it, and with no `gzip`
  directive before it, the directive had no effect: requests with a `Via` header,
  which many CDNs and proxies add, were answered uncompressed. Your `gzip` lines
  can now go above or below `pagespeed on;`.
- **nginx: a file served in place unchanged answers a browser's revalidation
  with 304.** A stylesheet or script that was already minified was sent again
  in full when the browser asked for it with the `ETag` it had received.
- **nginx: a reload after removing the module no longer crashes the master
  process.** If the configuration had no `gzip` directive while the module was
  loaded, and `load_module` was then taken out with a reload, the next reload
  with a line such as `gzip_types` could end nginx's master process. When you
  remove the module from 2.13.0 or an earlier version, restart nginx instead of
  reloading it.
- **nginx: a reload or stop shortly after a start is no longer ignored.** With
  the module loaded and `daemon off`, as in most containers, a reload or stop
  signal could be ignored until the next signal. It happened when the signal
  came while nginx was still busy with its start or with a reload.
- **nginx: a reload no longer loses requests that are still open.** With the
  module loaded, `nginx -s reload` could close a connection without an answer,
  or cut a page off, when a request arrived or a page was still being sent at
  that moment. The old worker processes now finish those requests, as nginx does
  without the module. They wait at most 60 seconds for the module, or
  `worker_shutdown_timeout` plus 2 seconds if that is shorter. A page or file
  that an old worker process starts to answer after the reload began is sent as
  the original, not optimized.
- **`Cache-Control: no-transform` is honored again with the optimizer.** Since
  2.7.0 a stylesheet, script or image whose origin sends `no-transform` was
  optimized anyway after its first serve from the optimizer's cache. Such a file
  is now sent as the origin wrote it, also when an optimized copy was stored
  before the origin added the directive. With `DisableRewriteOnNoTransform off`
  it is still optimized.
- On IIS, a request with `Cache-Control: no-transform` gets the page as the site
  made it, as on nginx and Apache. `IgnoreClientDirectives no-transform` leaves
  the request header without effect, as before this version.
- **PageSpeed option headers work in any case.** Options sent as request or
  response headers, such as `PageSpeedFilters`, were ignored when the header
  name arrived in lower case, as it always does over HTTP/2 and on Envoy.
  Clients can now switch filters by header on HTTP/2 sites too, as they
  already could by query parameter; `RequestOptionOverride` limits this as
  before. Such request headers are still passed on to the origin server.
- **Files that are stored compressed are no longer sent as if they were plain.**
  This is about stylesheets, scripts and SVG images that a site stores
  compressed and sends with their own `Content-Encoding`. They could reach
  visitors without that header, or with one that did not fit, so the file did
  not work:
  - Apache, nginx: a page that links to a brotli or zstd file got a rewritten
    address for it that was broken for every visitor, or with
    `inline_javascript` the compressed bytes in the page itself.
  - Apache: brotli and zstd files whose coding a header rule states
    (`Header set Content-Encoding br`) were broken at their own address too.
    Without the optimizer, so were `.css.gz` and `.js.gz` files
    (`AddEncoding gzip .gz`), for clients that do not accept gzip.
  - IIS (`customHeaders`): brotli and zstd stylesheets were damaged at their own
    address with the optimizer, gzip stylesheets and scripts without it. Pages
    that link to brotli or zstd files had the same fault as on Apache and nginx.
  The module now leaves brotli and zstd files alone, and the server itself
  answers any URL that ends in `.br`, `.gz` or `.zst`. Gzip files that a page
  links to are still optimized, at their rewritten address, and so are files
  that Apache compresses while sending them. Brotli and
  zstd files are recognized by their name or their contents.
  Two cases are left, both for a compressed file with a plain name such as
  `site.css`: a gzip file on IIS without the optimizer, and any brotli or zstd
  file in a directory that `LoadFromFile` maps. Give the file a name that shows
  the compression, such as `site.css.gz`, or keep a `Disallow` line for it.
  If you cannot update yet, add a `Disallow` line for each kind of file, with a
  `*` at the end so that a link with a query string matches too:
  `ModPagespeedDisallow *.css.br*` on Apache, `pagespeed Disallow *.css.br*;` on
  nginx, and `pagespeed Disallow *.css.br*` on IIS. A file whose name does not
  show the compression needs a line with its own path. Pages that a CDN or
  another cache still holds keep the broken address until they are refreshed,
  also after the update, so purge them there.
- After the optimizer emptied its whole cache, a server process could still serve one old page,
  also much later, and a response that was on its way at that moment could be stored again. Now
  an old page can be served for about one second after the cache was emptied, and a response
  that started before is not stored.
- When the web server may not read the optimizer's `pagespeed-shared.conf`,
  for example because the optimizer was started by hand as root, the server's
  log now says so and what to do. It used to say that agent optimization was
  off.
- Sites with PageSpeed `unplugged` are served normally. In 2.13.0 and earlier
  this did not work on IIS. In 2.13.0 it also did not work on Apache and nginx
  with the HTML cache (`DaemonHtmlCache`) on; on nginx, `pagespeed off` was
  affected in the same way. If you use one of these combinations, we recommend
  updating. Until then, `off` instead of `unplugged` works on IIS and Apache,
  and `pagespeed standby;` works on nginx.
- nginx: a request with a Web Bot Auth signature is now also counted, and
  recognized by `WebBotAuthBotDetection`, when a `rewrite` rule changed its
  URL. Before, only `$x_verified_bot` showed its verdict. A request that nginx
  refuses early and answers with an `error_page` of its own is now counted too.
  Each client request still counts once, whatever internal redirects follow.
- **IIS: missing directories are created on the drive the path names.** For a
  path with forward slashes, such as `D:/logs/site`, the module created
  missing directories on the drive the server process runs from, so writing
  the file failed.
- On IIS, the worker process could crash at an application pool recycle or a
  configuration change while the module was still fetching a resource from the
  site. Fetches still open at that moment are now ended cleanly first, so a
  recycle or a configuration change no longer waits for slow fetches to finish.
- **CSS: an empty fallback in `var()` is no longer lost.** Tailwind CSS v4
  writes `filter: var(--tw-blur, ) var(--tw-brightness, )`, in which a variable
  that is not set counts as nothing. The CSS minifier wrote `var(--tw-blur)`,
  and browsers then drop the whole declaration, so filter, backdrop filter,
  transform and numeric font utilities could stop working. The comma is now
  kept, also in other functions.
- **CSS: imported rules follow the `media` of the `<link>` or `<style>`
  again.** When an `@import` was replaced with the imported rules, these also
  got the `media` value of the element. With
  `<link rel="stylesheet" media="print" onload="this.media='all'">` they stayed
  print-only, with a media query such as `screen and (min-width: 768px)` they
  never applied, and a stylesheet used twice with different `media` could get
  the result of the other one. The value now stays on the element only; the
  media of the `@import` itself are kept as before.
- **A stylesheet that is loaded with `preload` and `onload` is no longer
  removed from the page.** The default filters delete preload hints for
  stylesheets and scripts, because their URLs can change. They also deleted
  `<link rel="preload" as="style" href="a.css"
  onload="this.onload=null;this.rel='stylesheet'">`, a common way to load CSS
  without blocking the page (loadCSS), so the page lost those styles. A preload
  or module preload with an `onload` attribute now stays as it is.
- With `EnableCachePurge on` and more than one `FileCachePath`, an edit of the
  `cache.purge` file of a quiet site takes effect within about five seconds;
  before, requests for a busy site could delay it for as long as they went on.
- nginx and Apache: with `WebBotAuthPublicCounter` on for more than one virtual
  host, each virtual host now gets a counter document with its own list of agents.
  Before, one could get the names configured for another.
- On IIS, a large download that the module cannot optimize was read into memory in full before its first byte was sent. It is now passed straight to IIS.
- On IIS, the worker process could crash while it was being recycled or stopped.
- `inline_javascript` leaves a script with an `onload` attribute as it is.
  Browsers call that handler only for a script loaded from a URL, so after
  inlining it never ran.
- **nginx and Apache: a file proxied with `MapProxyDomain` is no longer passed on
  cut short.** A file that the origin sends too slowly, or breaks off, was passed
  on cut short with status 200. The visitor now gets an error: Apache answers with
  status 502; nginx does the same as long as nothing was sent, and otherwise ends
  the connection, as it does for its own proxying. For large or slow files, raise
  `FetcherTimeOutMs` (5000 by default: 5 seconds for the whole file) in the server
  or virtual host.

  The error also comes for an `https` origin that sends neither `Content-Length`
  nor chunks and closes the connection without ending TLS properly: the module
  cannot tell whether the file is complete. Let that origin send a
  `Content-Length`, or use `proxy_pass` or `ProxyPass` for it. Raising
  `FetcherTimeOutMs` does not help in this case.
- An HTML fragment that starts with a part of a table, such as `<tr>` or `<td>`,
  no longer gets a `<head/>` in front of it. Pages that insert such a fragment
  through a `<template>` element, as htmx does, lost its rows and cells.
- Some PNG images with transparency were damaged when they were made smaller: the
  file was broken, or black and grey pixels became transparent, or partly
  transparent grey pixels became fully transparent. They are now served
  correctly.
- **JavaScript: a line break after an `async function` value is kept.** When a
  script set a variable or a class field to an `async function` and ended that
  line without a semicolon, the minifier removed the line break. The next
  statement then followed on the same line, and the browser refused the whole
  script. The line break now stays.
- HTML cache: a page whose head is larger than 64 KiB is judged by its whole head, up to 1 MiB, so it stays storable with an optimizer that reads the head before it stores a page.
- **IIS: after an upgrade that fails and is rolled back, the sites are served
  without the module until the installer has run again.** Before, every site on
  the server could answer 503 until then. That can still happen when another
  program has the IIS configuration open during setup; run the installer again.
- With the optimizer worker (nginx, Apache and IIS), an optimized CSS,
  JavaScript or image file could be sent without headers the origin set on it.
  Update recommended, in particular for sites whose application sets its own
  headers on such files. Headers set in the server's configuration were not
  affected.
- **ASP.NET Core package: the app starts as the main process of a container.**
  An app that was process 1 of its container, the usual way to run one, stopped
  at startup because the bundled nginx did not start. `docker run --init` or
  `Sidecar.UseLaunchShim = false` is no longer needed for this.
- **ASP.NET Core package: redirects keep the port of the request.** With the app
  on a port other than 80 or 443, for example 8080 or a mapped container port,
  the app received the Host header of an optimized request without its port. A
  redirect the app built from it, such as the one to the login page, pointed at
  the default port. The app now receives the Host header as the browser sent it.
- **ASP.NET Core package: WebSocket connections work with the documented
  setup.** With `UsePageSpeed()` first in the pipeline, a WebSocket handshake
  failed unless the app also called `UseWebSockets()` before it, so SignalR and
  Blazor Server could not use their WebSocket transport and a plain WebSocket
  endpoint answered with an error. WebSocket requests now go straight to the app.
- **ASP.NET Core package: the app starts with `Cache.LogDirectory` set.** With a
  log directory of its own, the app stopped at startup because the bundled nginx
  looked for a folder that did not exist.

### Documentation

- IIS: the installation guide now says that a site needs its own
  `pagespeed.config` to be optimized. The machine-wide file only supplies
  defaults, and a new installation creates a site file in the default web root
  only. Sites that still use an `iiswebspeed.config` keep working with it.
- **The nginx install guide explains compression**: which types the module adds,
  when your own `gzip` directives replace its setup, and how to compress HTML
  only. See "Compression" in `docs/install-nginx.md`.
- The sample configuration in the Apache installation guide works again. Apache
  did not start with it: `ModPagespeedAdminDomains` and
  `ModPagespeedStatisticsDomains` need `Allow` before the host name.
- The sample configurations for nginx, in the installation guide and in the
  packages, no longer load the module a second time. The deb and rpm packages
  load it already, and nginx refused to start with the extra line.

### Upgrade Notes

- **nginx: one cold cache start for servers that set WebBotAuth options.**
  The observe-only `WebBotAuth*` options (every one except
  `WebBotAuthBotDetection`) no longer count towards the configuration
  signature, because they do not change the optimized output. A server block
  that sets any of them gets a new signature once after the upgrade, so its
  cache starts cold once and its optimized resources are rebuilt. Responses
  are unchanged, and nothing needs to be done.
- Web Bot Auth: a key directory URL that is on
  `WebBotAuthKeyDirectoryAllowlist` is now fetched even without
  `WebBotAuthDirectoryHost` (before, nothing was fetched). To keep a URL
  configured but unfetched, remove it from the allowlist.
- Web Bot Auth with fetched key directories: on the first start after the
  upgrade no key index exists yet, so keys from fetched directories are used
  only after the first refresh of each directory, plus up to 5 seconds.
- **The module requires optimizer C API 1.14 or later (packages ship a
  matching optimizer).** With an older optimizer library, or one that lacks the
  per-site purge calls, the web server starts without the optimizer, and the log
  names the version it found or the call it lacks. Optimizer releases from
  2.11.0 on do have these calls, but with an optimizer older than 2.14.0
  in-place optimization stays off, because its cache has another file format.
- **Breaking for scripts that read the optimizer cache lookups:** for a URL the
  optimizer returns no record for, the admin console's
  `v1/daemon/cache/alternates` and `v1/daemon/cache/content` paths now answer
  404 with the reason code `no_record_returned` instead of `not_in_index`. The
  new code makes no claim that the URL was never stored.
- If servers share a `FileCachePath` with different values for
  `FileCacheSizeKb` or `FileCacheSmallTierPercent`, the size of the cache can
  go up or down with the upgrade: it is now the largest value set for that
  path, and the default (1 GB, 10 percent) only if no server sets one. For
  example, a size set in one virtual host now also applies to the servers on
  the same path that set none. The directory needs room for the old and the new
  cache file until the old one is removed. Apache, nginx and Envoy remove it at a
  start or reload when no process has it open any more, on local file systems
  only. On IIS, and on a network file system, delete the old file yourself. To
  choose the size yourself, set it once at the top level, or give a server its
  own `FileCachePath`.
- **Upgrade the module and the optimizer together**, then restart the web
  server. With only one of them upgraded, in-place optimization stays off.
- **nginx with the optimizer: change one line.** If you followed our
  installation guide, your nginx configuration contains
  `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v3/cache;`. The
  packages do not change it. After the upgrade, change it everywhere it occurs
  to `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;`, and
  restart nginx, then `pagespeed-optimizer`. Until then pages are served and
  rewritten as before, but images, stylesheets and scripts requested at their
  own address are not optimized. When nginx starts, it then reports "in-place
  optimization is OFF" and names the new path: in the error log, or in the
  journal (`sudo journalctl -u nginx`) with the nginx of Debian and Ubuntu. An
  Apache `pagespeed_daemon.conf` that you edited needs the same change from
  `v3` to `v4`. Nothing to change on Apache with the packaged file, on IIS, or
  on nginx without that line.
- **The disk needs room for the old and the new cache files** until the old
  ones are removed, which can be up to twice the configured cache size. If
  there is too little room, stop the web server and delete the old cache files
  before you start the new version.
- **Give each web server its own `FileCachePath`.** If two servers share one
  and only one of them is upgraded, the other starts with an empty cache when
  it was stopped while the upgraded one started.
- **Memcached and Redis keep what the old version stored for a while.** The new
  version does not read it. Memcached drops it when it needs the room, and Redis
  after `RedisTTLSec`. Without that setting, Redis only drops it when it has a
  memory limit and an eviction policy such as `allkeys-lru`. With a memory limit
  and the default policy, a full Redis refuses new entries. Without such a
  policy, clean up once no server uses the old version any more. If only
  mod_pagespeed uses this Redis database, delete every key that does not start
  with `v10/`. If other applications use it too, do not delete by that rule:
  their keys do not start with `v10/` either.
- Servers of the old and the new version can share one memcached or Redis. Each
  version only sees what it stored itself.
- After a rollback the file cache starts empty again. In memcached and Redis the
  old version finds its own entries again, also those that you purged in the
  meantime.
- **Critical CSS and critical images are measured again after the upgrade.**
  Data reported by browsers before it is not used. Until a page has new
  reports, `prioritize_critical_css` leaves its stylesheets as they are.
- **nginx configurations with `gzip on;` and no `gzip_types`, `gzip_proxied`,
  `gzip_vary` or `gzip_http_version` now compress more.** In blocks with
  `pagespeed on`, stylesheets, scripts and SVG images are compressed too, with
  `Vary: Accept-Encoding` and a weak `ETag`. HTML, other types such as JSON,
  sites without the module and blocks with `gzip off;` do not change.
  - Clients behind a proxy (requests with a `Via` header) and HTTP/1.0 clients
    get these files compressed as well, which nginx does not do by default. A
    proxy in front that edits stylesheets or scripts, for example with
    `sub_filter`, must ask for them uncompressed:
    `proxy_set_header Accept-Encoding "";`.
  - That costs some CPU per response: in our test about 0.13 ms more for a 28 KB
    stylesheet, which was sent at a fifth of its size.
  - A compressed answer has no `Content-Length` and no byte ranges.
  - To keep the module's types out of a block, add `pagespeed gzip off;`. If you
    added `gzip_types` and the lines next to it as a workaround, they keep
    working and can stay.
- **nginx: `pagespeed gzip off;` now also works next to your own `gzip on;`.** It
  keeps the module from adding types there. Before, it had no effect in such a
  configuration.
- With `EnableCachePurge on`, a `cache.flush` file that is still in the
  `FileCachePath` directory counts from this version on. The cache starts empty
  after this upgrade, so a file with a time in the past has nothing to flush. If
  its modification time is in the future, the cache is emptied again when that
  time comes, and until then the log has a warning: remove such a file before the
  upgrade.
- **`MapProxyDomain` on nginx and Apache: files that were cut short are now
  errors.** If the origin needs more than 5 seconds to send a file, visitors got
  only the first part of it, with status 200. They now get an error. For sites with
  large or slow files, raise `FetcherTimeOutMs`, in milliseconds, in the server or
  virtual host: `pagespeed FetcherTimeOutMs 60000;` on nginx,
  `ModPagespeedFetcherTimeOutMs 60000` on Apache. It applies to everything the
  module fetches for that server. Files over 256 MB cannot be passed on this way,
  whatever the setting; use `proxy_pass` or `ProxyPass` for those.
- nginx: the statistics, console, admin and messages paths and the purge method
  now answer only where the configuration has the module on for that `server`
  block or `location`. Elsewhere they are a 404, or a 405 for the purge method.
  If you read the messages path or purge on a site where the module is not on,
  use a site where it is.
- **cPanel (EasyApache 4): the module's own pages are closed after the update.**
  If you never changed `/etc/apache2/conf.d/pagespeed.conf`, the update does this
  for you. If you did, your file stays as it is and the new one is next to it as
  `pagespeed.conf.rpmnew`. Then add a new block at the end of your own file: a
  line `<IfModule pagespeed_module>`, the six lines below, and a line
  `</IfModule>`. Restart Apache afterwards (`/scripts/restartsrv_httpd`).
  - `ModPagespeedStatisticsDomains Disallow *`
  - `ModPagespeedGlobalStatisticsDomains Disallow *`
  - `ModPagespeedMessagesDomains Disallow *`
  - `ModPagespeedConsoleDomains Disallow *`
  - `ModPagespeedAdminDomains Disallow *`
  - `ModPagespeedGlobalAdminDomains Disallow *`
  - To empty the cache you do not need these pages: run
    `touch /var/cache/mod_pagespeed/cache.flush` as root.
  - These lines do not cover the `PURGE` method, which is off by default. If you
    turned it on, anyone who can reach the server can empty the cache with it,
    other accounts on the server included. The simplest way to stop that,
    from 2.14.0, is `ModPagespeedBlockPurges all` in the server configuration. It
    refuses every purge over the network, and `cache.flush` keeps working. To keep `PURGE` for
    yourself, put this in the server configuration instead, with your own address:
    ```apache
    <Location "/">
      <If "%{REQUEST_METHOD} == 'PURGE' && ! -R '192.0.2.10'">
        Require all denied
        Satisfy All
      </If>
    </Location>
    ```
    Do not use an address of the server itself, such as `127.0.0.1`: every
    account can send requests from there. Use the block as it is: a shorter
    form does not hold on a server with other accounts.
  - To use a page, first replace `Require local` in the `<Location>` blocks of
    that file by a rule for your own address, such as `Require ip 192.0.2.10`.
    With `Require local`, every account on the server can open the page. Then add
    a line with `Allow` and a host name below the `Disallow` line of that page.
    The last line that matches counts, so an `Allow` line that you already have
    must move below the `Disallow` line too.
- **Apache: move four directives from `.htaccess` to the server or virtual host
  configuration.** `ModPagespeedCacheFragment`,
  `ModPagespeedDownstreamCachePurgeLocationPrefix`, `ModPagespeedProxySuffix`
  and `ModPagespeedRemoteConfigurationUrl` are now ignored in `.htaccess`, for
  security. The pages keep working, and the error log names the directive and
  the file. In `<Directory>` and `<Location>` they work as before. An
  `ExperimentSpec` in `.htaccess`, or in a remote configuration on any server,
  can no longer set them in its `options=` either.
- **`LoadFromFile`: files whose address has an escaped character are fetched
  over HTTP.** This concerns addresses such as `100%25.css` or `caf%C3%A9.css`;
  a space (`%20`) is still read from disk. These files can now be optimized, and
  the module sends requests for them to the site's own server. A file whose real
  name contains an escape, such as `a%2Bb.css`, is only found at an address
  where the web server finds it too.
- **`MapOriginDomain`: add the host header to each line that needs it.** Each
  line now keeps its own host header. Before, the last line for a server set it
  for every domain on that server. If several `MapOriginDomain` lines name the
  same server and only the last one gives a host header, add that header to each
  line that needs it.
- nginx and Apache, cache and log folders: if every account can write to the
  folder of `FileCachePath` or `LogDir`, the module closes it at a start or
  reload and replaces the cache files in it. When the server starts as root, the
  folder first gets the user of the server's workers as its owner, so that they
  can go on writing there; nginx did that before, Apache is new. Where that is
  not possible, for example on a network share, or when the folder belongs to
  another account and also holds other files, the module leaves the folder open
  and names it in the error log (on nginx only with `error_log ... warn;`). Then
  give the folder to the user of the server's workers with `chown` and restart
  the server. If another account has to write there, for example to touch
  `cache.flush`, give it access through the group: `chgrp` and `chmod 0775`. The
  module leaves folders with group access or a sticky bit as you set them. It
  cannot close a folder on a mount with fixed rights, and it only logs a warning
  when the configured folder is a link, or when a folder above it is open and
  holds other things too.
- nginx: the history of the console's graphs starts empty once, because every
  account could write to the old statistics logs. Only nginx in the foreground
  (`daemon off`) with a umask of 022 keeps it. The same goes for the decision
  log of the rule packs, if you use it; its old files stay in the log folder,
  under `packs.untrusted-` and a number.
- Two servers that do not start as root, run under different users and share one
  `FileCachePath` through a group no longer share one cache volume. Give each
  its own folder.
- IIS: setup renames the old cache and log folders once, to
  `cache.pre-install-<number>` and `logs.pre-install-<number>`. The cache and
  the history of the console's graphs start empty. Only administrators can open
  the renamed folders; delete them when you no longer need them.
- IIS: before you upgrade, check who owns `pagespeed.config` and
  `iiswebspeed.config` in `C:\ProgramData\We-Amp\PageSpeed` and
  `C:\ProgramData\We-Amp\IISWebSpeed`, with `dir /q`. When the owner is not
  SYSTEM or an administrator, or the file has a second name (a hard link), the
  upgrade stops before it changes anything, and the installed version keeps
  working. The message gives the general steps. To get the name of the file and
  the exact commands in the Application log, source "We-Amp PageSpeed
  Installer", start the installer from an administrator Command Prompt.
- IIS: the upgrade also stops when `We-Amp`, `PageSpeed` or `IISWebSpeed` in
  `C:\ProgramData` is a link to another place. Put the folder with your settings
  there instead. To keep the cache and the logs on another disk, set
  `FileCachePath` and `LogDir`.
- IIS: when setup stops because a folder is in use, the old version may already
  be removed. The sites then run without the module until the installer has run
  again. Close the program that has the folder open, or restart the server, and
  run the installer again. When you start the installer from an administrator
  Command Prompt, the Application log names the folder.
- IIS: an application pool with an account of its own that is not in IIS_IUSRS
  needs rights on the cache and log folders again, or its sites are not
  optimized. The commands are in the
  [installation guide](https://modpagespeed.com/docs/install-iis/#folder-rights).
- **ASP.NET Core package behind a proxy or TLS terminator: list the proxy for
  `UseForwardedHeaders()`.** Optimized requests are now treated as all other
  requests: the app accepts `X-Forwarded-For`, `X-Forwarded-Proto` and
  `X-Forwarded-Host` only from a proxy named in `KnownProxies` or
  `KnownNetworks`, as ASP.NET Core requires for any app behind a proxy. From
  .NET 10 the second list is named `KnownIPNetworks`, and the old name gives a
  build warning there. Before, optimized requests were accepted without it. An
  app that worked only because of that shows it after the upgrade on its pages:
  a redirect loop with `UseHttpsRedirection()`, links that start with `http://`,
  or the proxy's address in place of the visitor's. List the proxy before you
  upgrade. Where its address is not known in advance, as with some load
  balancers and container platforms, clear both lists and make sure the app can
  only be reached through the proxy. There is no setting that brings the old
  behaviour back.
- **ASP.NET Core package: send what the app gives only to some client addresses
  with `Cache-Control: private` or `no-store`.** The optimizer is a shared
  cache: it keeps a stylesheet, script or image that such a cache may keep, and
  gives it to every visitor. A file without a `Cache-Control` header is one of
  those. So a rule by client address in the app needs that header too, also when
  the app refuses everyone else, and `ExcludePaths` is not enough for files.
  This is not new in this version. The README shows how to add the header to
  static files. Adding the header does not remove copies that are already
  stored: if you add it after the upgrade, then also empty the optimizer's cache
  folder (`Cache.FileCachePath`) while the app is stopped, and a CDN in front of
  the app. The app sees the optimizer's own requests from the address
  `224.0.0.0`; do not admit that address to such a file.

### Known Issues

- **JPEG photos with an EXIF orientation can come out turned or mirrored.** Many
  phones store photos this way. The optimized image can lose the orientation
  without its pixels being turned. This is not new in this release. Two
  workarounds, tested on nginx and Apache: exclude those photos with a
  `Disallow` line, or run the optimizer worker and set
  `ImagePreserveURLs on`. With the second, the addresses of images in your pages
  stay as they are, and images are not resized to the size in the HTML.
- **Images saved in a wider colour space lose some colour.** This affects photos
  and other images in JPEG or PNG that use Display P3, as recent phones save
  them, or Adobe RGB, as many cameras can save them. The optimized image no
  longer has the colour profile, so browsers show its colours less saturated.
  This is not new in this release. JPEG photos in CMYK, the format for print,
  that carry a colour profile are affected too: in some browsers their colours
  are then clearly wrong. Two workarounds, tested on nginx and Apache, with and
  without the optimizer worker:
  - For JPEG and PNG: exclude those images with a `Disallow` line whose pattern
    matches your files, for example `pagespeed Disallow "*/photos/*";` on nginx
    or `ModPagespeedDisallow "*/photos/*"` on Apache. They are then served as
    they are, without optimization. This also works for photos that come out
    turned.
  - For JPEG only: keep the profile in every JPEG image. For PNG this does not
    help, only the `Disallow` line does. On nginx:
    `pagespeed DisableFilters strip_image_color_profile,convert_jpeg_to_webp;`
    and on Apache:
    `ModPagespeedDisableFilters strip_image_color_profile,convert_jpeg_to_webp`.
    If you enabled `convert_jpeg_to_avif`, take that out as well. With the
    optimizer worker, also add `pagespeed InPlaceResourceOptimization off;` or
    `ModPagespeedInPlaceResourceOptimization off`. The cost: JPEG images are no
    longer converted to WebP or AVIF, so most browsers get larger files, and
    with in-place optimization off, files requested at their original address
    are not optimized.
- **Animated GIFs that play for ever stop after one play when the module itself
  converts them to WebP.** This happens only with `convert_to_webp_animated` on,
  which is not the default; `RewriteLevel AllFilters` also turns it on. This is
  not new in this release. Workaround: turn that filter off with
  `DisableFilters convert_to_webp_animated`, in the same place where it was
  turned on.

## [2.13.0] - 2026-12-16

### Security

- **The bundled HTTPS fetch library is updated to curl 8.24.0 and the bundled
  libpng to 1.6.59.** curl 8.24.0 includes the fixes for the 38
  vulnerabilities published with curl 8.23.0 and 8.24.0 (CVE-2026-86410,
  CVE-2026-86412, CVE-2026-86413, CVE-2026-86414, CVE-2026-86415,
  CVE-2026-87861, CVE-2026-87862, CVE-2026-87863, CVE-2026-87865,
  CVE-2026-87866, CVE-2026-92386, CVE-2026-92387, CVE-2026-92388,
  CVE-2026-92389, CVE-2026-92390, CVE-2026-92391, CVE-2026-92392,
  CVE-2026-94265, CVE-2026-94266, CVE-2026-107928, CVE-2026-107929,
  CVE-2026-111480, CVE-2026-111481, CVE-2026-111482, CVE-2026-111484,
  CVE-2026-111878, CVE-2026-111950, CVE-2026-111951, CVE-2026-111952,
  CVE-2026-111953, CVE-2026-111954, CVE-2026-115528, CVE-2026-124332,
  CVE-2026-124333, CVE-2026-124334, CVE-2026-124335, CVE-2026-125700 and
  CVE-2026-125701). libpng 1.6.59 includes the fix for CVE-2026-46675 and an
  additional memory-safety fix. These vulnerabilities are not known to affect
  the module as shipped, so this is a hardening update that keeps the bundled
  versions current.
- **Requests with an unusually large number of headers are no longer eligible
  for caching.** This closes a case where a personalised response could be
  cached and served to other users. Such a request is now treated as carrying
  cookies and credentials: its response is neither stored by in-place
  optimization nor given a shared-cache lifetime. A response with an unusually
  large number of headers is not cached either, and the warning about header
  lines past the limit is logged once per message instead of once per line.
  Update recommended.
- **Envoy filter: fixed a per-request memory leak that could exhaust memory
  under sustained traffic; update recommended.** Every request through the
  Envoy filter, including requests with PageSpeed turned off, could leave
  memory behind that was never freed, so a long-running Envoy kept growing
  until it was restarted. The filter now releases that memory when the
  request ends. Two related issues are fixed with it: memory held by an HTML
  rewrite when the client disconnects before the response is complete, and
  a rare stability issue when a client disconnects mid-response. Other
  servers are not affected. Affects releases 2.5.0 through 2.12.0.
- **Image rewriting now also bounds the memory a GIF's declared screen size
  can require; update recommended.**
- **IIS: HTTPS fetches now verify the host name even when self-signed
  certificates are allowed, and the `FetchHttps` setting is honoured.** Update
  recommended. `FetchHttps` keywords on IIS now have the same meaning as on
  Apache and nginx.

### Added

- **A failed purge-epoch read is counted, and purge-epoch failures are logged
  again while they last.** The new statistic `daemon_html_epoch_read_failed`
  counts failed reads of the site's purge-epoch file beside the cache volume;
  while reads fail, the site's cached pages count as purged. The warning for a
  failed purge-epoch read or write is now logged at most once a minute per
  server process for as long as the failures continue, instead of once until
  the operation succeeds. Reads and writes keep separate limits, so failing
  writes do not hide a failing read.
- **The HTML cache names every piece that keeps it from serving agents, with
  its fix.** Serving agents needs an optimizer library with C API 1.15 or
  later, the optimizer running with agent optimization on and deriving
  Markdown copies, `DaemonHtmlCache` set to a serve mode, and `AgentOptimize
  on`. Before, a configuration that missed one of them ran report-only with a
  single log line naming only the first problem, and a serve mode without
  `AgentOptimize on` logged nothing at all. Now the module logs one line per
  missing piece, `DaemonHtmlCache: agent serving is off: <what>; fix: <fix>`,
  when the state changes rather than for each request. Each piece also has a
  statistic, `daemon_html_serve_gap_<code>`, holding the time a virtual host
  was last seen with it (current while at most 10 minutes old), and the
  admin console's HTML cache panel lists them under "Serving is off
  because". The new statistic
  `daemon_optimizer_api_minor` gives the loaded optimizer library's C API
  minor version. Report-only with `AgentOptimize on` is logged as information,
  not a warning. Neither directive turns the other on: set both
  `AgentOptimize on` and a serve mode. What is stored and served does not
  change.
- **Markdown requests are counted by outcome.** Six new statistics show what
  happened to each `GET` that prefers Markdown, sends no `If-None-Match` or
  `If-Modified-Since`, and reaches the Markdown serve path (the serve-variants
  docs list the requests that are not counted):
  `daemon_markdown_unconditional_hit` (the Markdown copy
  was sent), `_miss_no_copy` (the page is stored but has no Markdown copy yet),
  `_miss_no_page` (no servable stored page), `_miss_stale_page` (the stored
  page is stale), `_excluded` (the request or configuration rules Markdown
  out) and `_unmapped`, which should stay at zero. The admin console's HTML
  cache panel shows them with the share of requests answered in Markdown.
  Nothing that is served changes.
- **The HTML cache can answer a stored page for a while past its lifetime
  (`DaemonHtmlCacheGrace`, experimental).** With an optimizer library that
  publishes C API 1.18, `serve-cached-html` answers a page, or its Markdown
  copy, inside a grace window past its lifetime, never past
  `DaemonHtmlCacheMaxAge` and never past the origin's own
  `stale-while-revalidate`, while one request per page per 30 seconds in
  each server process goes to the origin to refresh it. Grace applies under
  `serve-cached-html` only; IIS, which answers Markdown copies only, also
  applies it under `serve-variants`. Pages whose origin says
  `must-revalidate`, `proxy-revalidate` or `no-cache`, and requests that send
  `max-age` or `min-fresh`, get no stale answer. The `Age` header is the
  page's true age, the other headers are those of a fresh answer, and no
  `stale-*` directive is added. Default: 3600 seconds under
  `DaemonHtmlCacheServeScope agents`, 0 under `all`. New counters
  `daemon_html_served_stale_grace_*`, `daemon_html_grace_refresh`,
  `daemon_html_grace_vetoed_*` and `daemon_html_removed_stale_*`; Apache sets
  the note `pagespeed-html-cache` and nginx the variable
  `$pagespeed_html_cache` for the access log.
- **`pagespeed-doctor` checks the agent-serving chain.** When the configuration
  sets `AgentOptimize on` or a `DaemonHtmlCache` serve mode, the doctor now
  reports each link on its own line with a one-line fix: the optimizer
  library's C API version (D13), the optimizer's agent optimization (D14) and
  whether it derives Markdown copies of stored pages (D15), the module's
  directives, `AgentOptimize` and `DaemonHtmlCache` among them ("Module
  directives", D16), `LogDir` for the decision log (D17), and whether the
  web server still uses an optimizer library that was replaced (D18, a
  warning only). The fix lines are the ones
  the module logs and the admin console shows. A configuration without agent
  serving gets the same verdict as before.
- **Opt-in high-density sizes for resized images.** The new
  `ImageResizeTargetDensityPercent` option (100 to 300) sets how large
  `resize_images` makes an image relative to its displayed size. The default
  of 100 keeps today's sizes. 200 serves up to twice the displayed width and
  height, never more than the original, so images stay sharp on high-density
  screens. The cost: visitors on standard-density screens download about
  double the image bytes, and some small images become too large to inline.
  With a setting above 100, the page layout does not change. The `src` of an
  image whose `srcset` lists widths, or that has a `sizes` attribute, is not
  resized. With a density `srcset` (`2x`), or with `responsive_images`, the
  `src` stays at the displayed size. For sharp images on high-density screens,
  `responsive_images` is the better route: it adds a 1x/2x `srcset`, so each
  screen downloads only the size it needs.
- **Path rules for the HTML cache: `DaemonHtmlCachePolicy <pattern> off`.**
  A rule keeps the pages whose path matches the pattern out of the HTML cache:
  they are neither looked up nor stored, in every mode, and a page stored for
  such a path earlier is removed at the next plain request for it. A pattern
  starts with `/` or is `*`, where `*` matches any run of characters; it is
  matched against the path without its query string, ignoring ASCII case, and
  the first matching rule decides. While any rule is set, a path with an
  encoded byte, a dot segment or an empty segment is neither looked up nor
  stored. The directive is accepted for the server and virtual hosts only; a
  virtual host that sets any rule replaces the rules it would inherit, and the
  server warns at startup when inherited `off` rules are dropped that way. A
  refused rule line is logged with its reason and keeps that configuration
  report-only until it is corrected (serving gap `policy_rule_refused`). Apache
  sets the note `pagespeed-html-cache-rule` and nginx the variable
  `$pagespeed_html_cache_rule` to the rule that matched; with optimizer C API
  1.19 or later the decision log names it too. New counters:
  `daemon_html_refused_rule_off`, `daemon_html_refused_rule_noncanonical`,
  `daemon_html_fallthrough_rule_off`,
  `daemon_html_fallthrough_rule_noncanonical` and
  `daemon_html_removed_rule_off`. The diagnostics bundle replaces the rules'
  values. See `docs/html-cache-serve-variants.md`.
- **More keys for HTML cache path rules: `scope=` and `grace=`.** A
  `DaemonHtmlCachePolicy` rule can now set `scope=agents` or `scope=all`, who
  is answered with the stored page on the paths it matches, in place of
  `DaemonHtmlCacheServeScope`, and `grace=N` (0 to 86400 seconds), their grace
  window, in place of `DaemonHtmlCacheGrace`; join several keys with commas and
  no spaces (`scope=all,grace=600`). A rule that opens an agents-only virtual
  host's paths to every visitor does not take that host's explicit grace, and
  turns `DaemonHtmlCacheAgentDefaultMaxAge` off there. On a path holding `;`
  or `\` only `off` applies; a rule's other keys are ignored there (new
  counter `daemon_html_rule_positive_ignored`), so a path that must not be
  cached needs an `off` rule ending in `*`. On Apache a rule inside
  `<ModPagespeedIf>` is refused, and on IIS a line that names the directive
  but is not read as it, such as an indented one, is refused; either keeps the
  configuration report-only, as any refused rule does. `pagespeed-doctor`
  checks the rules of each virtual host in its "Module directives" check
  (D16), and
  `pagespeed-doctor --html-cache-path <path>` shows which rule decides a path
  and the scope and grace it gets. See `docs/html-cache-serve-variants.md`.
- **A default lifetime per path for the HTML cache: `default-max-age=`.** A
  `DaemonHtmlCachePolicy` rule can now set `default-max-age=N` (0 to 86400
  seconds), the lifetime for pages on its paths whose origin sent no caching
  header at all, in place of `DaemonHtmlCacheAgentDefaultMaxAge` there
  (`/docs/* default-max-age=600`). It applies under the conditions of that
  setting (a serving mode with `AgentOptimize on`, an optimizer library with
  C API 1.15 or later, an anonymous request, and no `Cache-Control`,
  `Expires`, `Set-Cookie` or other caching header from the origin or the
  server configuration), except that neither the virtual host's scope nor
  the rule's own `scope=` limits where such a page is stored;
  `DaemonHtmlCacheMaxAge` caps it. Such pages are answered to agents only,
  unless the rule itself also says `scope=all`; they get no automatic grace.
  `default-max-age=0` gives the paths no default lifetime but does not turn
  caching off (use `off` for that). Changing the value leaves only the pages
  stored with it unanswered until they are stored again. New counters
  `daemon_html_would_store_rule_fill` and
  `daemon_html_grace_vetoed_rule_fill`. `pagespeed-doctor` checks the key
  and `pagespeed-doctor --html-cache-path` shows the default lifetime a path
  gets. See `docs/html-cache-serve-variants.md`.

### Changed

- **Latency histograms keep two significant digits over their full range.**
  The Core Web Vitals beacon histograms (`Beacon Reported LCP (ms)`,
  `Beacon Reported INP (ms)`, `Beacon Reported TTFB (ms)`,
  `Beacon Reported CLS (milli-units)`), the beacon load time histogram, the
  resource fetch, rewrite and backend first-byte latency histograms, the image
  rewrite and WebP/AVIF conversion latency histograms and
  `PropertyStoreLatencyAfterFastFinishCalledMs` used evenly wide buckets that
  ended at 5,000: every LCP or INP above 5 seconds fell into one overflow
  bucket, so the 95th and 99th percentiles of a slow site said little. They
  now use buckets one unit wide below 100 and two significant digits wide
  above, up to 1,000,000 (about 17 minutes in milliseconds, or every CLS value
  a beacon may report), so a percentile is within a tenth of the values it
  stands for. A latency that comes out negative because the clock went
  backwards is now counted in the bottom bucket instead of buckets of its own.
  The bucket bounds in the histograms JSON (`start`, `limit`) change; the
  fields do not. Histogram data resets on upgrade, as on every restart.
- **IIS now follows `RespectXForwardedProto` like Apache and nginx.** The
  `X-Forwarded-Proto` request header sets the scheme of the page URL only when
  `pagespeed RespectXForwardedProto on` is set, and only for the values
  `http` and `https` (case-insensitive); any other value is ignored and a
  warning is logged, as on Apache and nginx. On IIS the header changes only
  the scheme: the port the request came in on stays in the URL unless it is
  the default one for the connection (80 for http, 443 for https).
- **Agent traffic is counted on every install, on by default.** Apache,
  nginx, IIS and Envoy now count, once per client request, every `200` HTML
  page response and every Markdown answer from the HTML cache, never a
  `HEAD`, and only where PageSpeed is on, in `daemon_html_agent_class_c1`
  (signed agent, nginx with Web Bot Auth only), `daemon_html_agent_class_c3`
  (a User-Agent naming a known AI agent) or
  `daemon_html_agent_class_c4` (everything else). Images, stylesheets,
  errors and redirects are not counted. Counting needs no optimizer and
  works whatever `DaemonHtmlCache` says, an explicit `DaemonHtmlCache off`
  included. The console's Overview shows the counts and shares in a new
  Agent traffic card. Counting copies no response and writes no log.
  Responses that are not counted are not classified. Measured cost: about
  0.55 microseconds per HTML page uncontended, mostly resolving the agent
  class from the User-Agent, plus one or two
  shared-memory counter increments per page. Under heavy concurrency the
  shared counters can raise that to about 4 microseconds per page in a
  synthetic worst case (8 threads doing nothing but counting). Turn it off
  with `ModPagespeedAgentClassCounters off` on Apache,
  `pagespeed AgentClassCounters off;` on nginx,
  `pagespeed AgentClassCounters off` in the IIS configuration file, and
  `AgentClassCounters: "off"` in a virtual host's `custom_options` in the
  Envoy filter configuration. Where `DaemonHtmlCache` was already on, the
  counters used to count every request; they now count HTML pages and
  Markdown answers only, so their totals drop and the shares move toward
  page traffic.
- **The published VEX statements now name the SBOM's package identifiers.** Every
  package in the SBOM carries a purl, and each VEX product names exactly the
  purl of the package it is about, so `grype sbom:<sbom> --vex <vex>` on the
  release assets applies the documented suppressions.
- Update the bundled giflib to 6.1.3. Scanners no longer report
  CVE-2026-23868, CVE-2026-26740 or CVE-2024-45993 against it; PageSpeed was
  not affected by them.
- **Directives that do nothing now say so.** `DomainShardCount`,
  `ExperimentSlot`, `FinderPropertiesCacheRefreshTimeMs`,
  `NonCacheablesForCachePartialHtml` and the `experiment_http2` filter log a
  deprecation warning, and `StatisticsLogging on` without `LogDir` logs a
  startup warning. Configurations keep loading unchanged. Several option
  help texts and one log message were corrected.
- **Vulnerability scanners match more of the published SBOM.** In
  `pagespeed-1.1-<version>.spdx.json`, the bundled C/C++ components that have
  an NVD CPE now carry it next to their purl, so CPE-based scanners such as
  grype match those components; the rest are identified by their source
  repository and pinned version. The SBOM also lists brotli, which only the
  source-only Envoy filter build uses. The VEX file
  (`pagespeed-1.1-<version>.vex.json`) is updated to cover the new matches.
- **IIS: response headers derived from page content are not sent.** On IIS,
  the HTML rewriter is held until the response headers have been copied in
  the send that starts the rewrite, so response headers that filters derive
  from page content (for example from `<meta http-equiv>` or preload hints)
  are not sent with that response; previously they appeared intermittently on
  large pages.

### Fixed

- **Third-party licence notices are now included in the Windows installer,
  the `pagespeed-lint` archives and beside the bare module downloads.** The
  installer installs `THIRD-PARTY-NOTICES` next to the module (and the
  optimizer's as `optimizer-THIRD-PARTY-NOTICES.txt` when its package carries
  them), the `pagespeed-lint` archives include it, and each
  `libmod_pagespeed-linux-<arch>.so` download is accompanied by
  `libmod_pagespeed-notices-linux-<arch>.tar.gz` with `LICENSE`, `NOTICE` and
  `THIRD-PARTY-NOTICES`.
- IIS: rewritten HTML that IIS dynamic compression compresses no longer goes out with a repeated `Accept-Encoding` token in `Vary`. This relies on the `PageSpeedFinalView` module entry, which runs after compression.
- **Apache prefork: the module's resource fetches no longer hold server
  children idle for seconds.** The fetcher used to keep a finished fetch's
  connection open for reuse for up to about two minutes. On the prefork MPM
  each such connection to your own server held a whole child process until
  `KeepAliveTimeout` ran out, plus up to about 2 seconds of lingering close,
  so a burst of fetches after a restart or cache flush could exhaust a small
  pool and make later fetches time out, leaving rewrites incomplete. Under
  prefork the module now closes a fetch connection after one second without
  use; the only cost is a new connection for a fetch that follows a quiet
  second. The worker and event MPMs, nginx, Envoy and IIS are unchanged.
- **Sticky option cookies keep values that were sent percent-encoded.** An
  option set through the query string with an encoded character, such as
  `PageSpeedFilters=rewrite_css%2Ccombine_css` as browsers and forms send it,
  applied to that request but was dropped on every later request that carried
  only the cookie. The cookie now applies the same options as the query string
  it came from.
- With `lazyload_images` in native mode (the default for browsers that support
  `loading="lazy"`), pages no longer get the no-script fallback block that
  redirects to `?PageSpeed=noscript`. Native lazy loading needs no JavaScript;
  the block is still added for script-mode lazy loading and for other filters
  that need script.
- nginx: when a `server` block has the module on but no `FileCachePath`,
  `nginx -t` now reports `FileCachePath must be set`. The "even for standby"
  wording is used only for `pagespeed standby;`. The configuration is refused
  in both cases, as before.
- **IIS: a cache purge for a URL that a URL Rewrite inbound rule rewrites now
  works.** A `PURGE` (the configured `PurgeMethod`) from a local client for
  such a URL was refused and answered by the site, often with `200`, while the
  stored copy kept being served. The module now judges whether a request is
  local on the headers the client sent, so the `X-Original-URL` header that
  URL Rewrite adds no longer counts as a sign of a reverse proxy. Requests a
  reverse proxy on the same server relays with a forwarding header are still
  refused.
- **`AgentOptimize off` for a path now keeps it out of the HTML cache.** With
  `DaemonHtmlCache serve-variants`, an Apache `<Location>`, `<Directory>` or
  `.htaccess` (or an nginx `location`) with `AgentOptimize off` previously
  still got Markdown answers. Such a path now stores nothing and serves no
  Markdown or cached page, and its HTML has no `Vary: Accept`.
- **Apache and IIS requests no longer wait for the HTML cache's periodic
  work.** With the HTML cache in a serving mode, the periodic purge poll,
  statistics and circuit-breaker checks read and write the site's
  purge-epoch file and the breaker record. They ran on whichever request
  found them due, so on a slow disk that request could wait seconds for the
  file lock and flush. They now run on a background thread in each server
  process, as on nginx.
- Responses fetched with `UseNativeFetcher on` now have the same body size
  limit as the default fetcher; a response over the limit fails the fetch.
- **The IIS installer no longer hides an IISpeed configuration.** On a server
  moving from IISpeed, the installer seeded a default `pagespeed.config` at the
  server level and in the default web root, and because `pagespeed.config` is
  read before `iiswebspeed.config` the sites silently ran with default settings.
  The installer now skips the server-level default when an IISpeed server-level
  file is present (under `%ProgramData%\We-Amp\IISWebSpeed\`, or an
  `iiswebspeed.config` under `%ProgramData%\We-Amp\PageSpeed\`), and skips the
  web-root default on such a server or when the default web root holds an
  `iiswebspeed.config`. A server that already installed an affected version
  keeps the seeded files: remove them to let the IISpeed files apply again.
- Responses fetched with `UseNativeFetcher on` now have the same total
  response-header size limit as the default fetcher; a response whose headers
  are over the limit fails the fetch.
- **The `BlockingRewriteKey` help text names the right header.** It said
  `X-PSA-Pagespeed-Blocking-Rewrite`; it now says `X-PSA-Blocking-Rewrite`, the
  request header the server actually reads. Server behaviour is unchanged.
- **Apache prefork stops and restarts no longer risk a rare child crash or
  hang with the HTML cache on.** The thread that writes the HTML cache
  decision log could take the server's stop signal and run the child's exit
  while a request was still running. It now blocks signals, like every other
  thread the module starts.
- **nginx fetches remote bot-signature key directories only from worker
  processes.** With Web Bot Auth or RSL key-directory warming on and a
  `proxy_cache_path` configured, nginx's cache manager and cache loader
  processes also started a key-directory warmer and fetched the remote key
  directory on its refresh schedule, though they serve no requests. Only the
  worker processes start the warmer now, so there are fewer outbound fetches.
- **Pages with one very large inline script, style, comment or attribute
  are no longer served cut off.** When a single token in an HTML page
  (for example an inline script or a `data:` URI) grew past 10 MB, the
  rest of the page was dropped and closing tags were added after the first
  10 MB. The page is now served whole: from that token on it is passed
  through unchanged and unoptimized.
- **Stylesheets imported into a cascade layer are no longer lost.** With
  `inline_import_to_link` or `flatten_css_imports` enabled, an
  `@import url(...) layer;` was turned into a `<link media="layer">` or
  flattened under a "layer" media query, so its rules never applied. Such
  imports, and imports with a `supports()` condition, are now left as they
  are.
- **`inline_css` no longer turns on disabled stylesheets.** A
  `<link rel="stylesheet" disabled>`, such as a theme or dark-mode sheet a
  script enables later, was inlined into a `<style>` element, which has no
  disabled state, so its rules always applied. Such links are now left as
  they are.
- **End tags are no longer appended after passed-through HTML.** With
  `MaxHtmlParseBytes` set, a page that the parser passed through unparsed
  after the limit (one token over 10 MB, or an end tag that browsers read as
  the end of a `noscript`, `noembed` or `noframes` element) got extra end
  tags written after its own. Such a page is now served with its exact bytes.
- **JavaScript module entry points no longer run twice.** `rewrite_javascript`
  and `extend_cache` renamed the `src` of `<script type="module">`. Browsers
  key modules by URL, so when a lazily loaded chunk imported the entry under
  its original name, the browser fetched and ran it a second time: apps built
  with Vite, Rollup and similar bundlers mounted twice and split their state.
  `rewrite_javascript` and `extend_cache` no longer rename external module
  scripts; inline modules are still minified. A page's own
  `<link rel=modulepreload>` for such a module is now kept: it was removed
  only because the module's URL changed, and the `Link: rel=modulepreload`
  hint that `hint_preload_subresources` sends now names the original URL.
- **`combine_javascript` no longer drops script attributes that matter.** A
  combined script was written as a bare `<script>`, so `nomodule` was lost
  (legacy bundles then ran in modern browsers as well), and `crossorigin`,
  `nonce` and most `data-*` attributes vanished from the page, breaking widgets
  and analytics that read their configuration from
  `document.currentScript.dataset`. A script carrying one of these is now
  left alone and is not combined with its neighbours. Attributes such as
  `id`, `class`, `language` and `fetchpriority`, which content management
  systems put on nearly every script, do not prevent combining.
- **Compressed responses that end early are no longer cached as complete.** A
  gzip or deflate response from the origin that stops before the end of its
  compressed data, or without its gzip trailer, is no longer cached or
  optimized as if it were whole; it is passed on without being optimized. A
  gzip response made of several concatenated members is passed on
  unoptimized too, instead of being cut to its first member.
- **Responses that cannot be decompressed or recorded are not retried on
  every request.** When in-place optimization cannot record a response from
  the origin, for example a gzip or deflate body that is corrupt or ends
  early, it now remembers that for the failed-fetch retry window (5 minutes
  by default) instead of trying again, and logging a warning, on every
  request.
- **Admin console: the connections finding names the right cause, the Statistics header stays in view, and Savings lists images over the resolution limit.**
  The "Optimizer connections" finding now points at the management API
  clients instead of dropped notifications or a limit to raise. The
  Statistics page header stays under the top bar while you scroll (wide
  screens). The Savings page lists images over `ImageResolutionLimitBytes`
  as their own reason. Chart grid lines are dotted in forced-colours mode and
  keep their weight when you zoom the browser. The console's version stamp
  always reads `vX.Y.Z` (or `vX.Y.Z-N-gSHA` between releases); it could show
  `module-vX.Y.Z`.
- **HTML cache decision-log lines are no longer dropped for some paths.** A
  path holding an encoded byte (`%`) is now logged up to that byte, as a path
  with parameters already was, instead of its line being dropped and counted
  in `daemon_html_log_dropped`. A long line, such as one for a long path
  outside ASCII, is no longer dropped either.
- **The console's Rule packs page shows signed packs as verified again.** A
  rule pack that passed signature verification showed as not verified, with
  no `key_id` in the admin view's JSON. It now shows "Verified with key ..."
  with its key id. Verification itself was not affected.
- **A very large inline script or style is no longer moved or removed apart
  from its text.** On a page where one inline script or style passes 10 MB,
  filters that remove or move such elements could separate the tag from
  its content, so that content showed as page text. A style is now served
  exactly as it came in, with the rest of the page. A script is kept with
  its text, and with defer_javascript it is still deferred, so it runs in
  page order after the scripts before it.
- **`rewrite_domains` moves module preload hints along with module scripts.**
  With `MapRewriteDomain`, `<script type="module" src>` moved to the mapped
  host while its `<link rel="modulepreload">` stayed on the original host, so
  the browser fetched the module twice and the preload was wasted. A
  `rel="modulepreload"` link now gets the same host as the module script,
  and stays put when the script does (`integrity=`, an unmapped domain).
  `rel="preload"` links and plain hyperlinks are unchanged.
- **IIS refuses a `ModPagespeedDaemonHtmlCachePolicy:` line.** On IIS such a
  line was read as a match line, so the rule it was meant to be was missing
  without a refusal. It is now refused, like the unprefixed
  `DaemonHtmlCachePolicy:` form.
- **`pagespeed-doctor` reads rules inside an Apache `<Macro>`.** A
  `DaemonHtmlCachePolicy` rule inside a `<Macro>` is no longer reported as
  refused.
- **Every HTML cache fall-through is counted.** In `serve-cached-html`,
  `daemon_html_fallthrough_<reason>` now also counts the optimizer library's
  reasons for not answering a lookup of the stored page from the cache,
  Markdown requests that fall back to the page included (for example
  `absent`, `stale`, `cookie_request`), and `other` for a reason with no
  counter of its own.
- **IIS: a lost optimized copy is written again.** When the optimized copy of
  a resource was lost from the cache, clients that take the optimized copy
  without compression were served the original bytes until the stored
  original expired. IIS now asks the optimizer to write the copy again, as
  Apache and nginx do.
- **Envoy filter: HTML responses with trailers could be sent with an empty
  body.** An HTML response from the origin that ended with trailers reached
  the client without its body. It is now rewritten and sent in full, with
  its trailers after the body.
- **An HTML cache breaker re-arm now reports its real outcome.** An automated
  re-arm (`/pagespeed_admin/html_cache_breaker?rearm=...`) that arrived just
  after a trip could report success without taking effect, leaving the HTML
  cache off. It now answers `refused` with the trip to name, or re-arms when
  it names that trip. If that trip cannot be saved yet, the re-arm answers
  `failed` (`"success": false`), so a script knows to retry.
- **Savings figures no longer count HEAD requests on nginx and Apache.** A
  HEAD answered from the optimizer's cache was recorded as a hit with the full
  body size, although no body was sent, so monitoring probes and link checkers
  inflated the delivered-savings totals. Only responses that send the body
  count now, as on IIS. HEAD requests still count as served requests.
- **Update the bundled Cyclone cache.** Fixes a rare data race when copying
  cached entries into memory, and opening a cache volume that does not exist
  yet without a size no longer leaves an empty file in its place.
- **A cached copy is never served when the freshness check could not confirm
  it may be.**
- **IIS: fixed a rare worker-process crash while a rewritten HTML response was
  being sent.** Update recommended for IIS.
- **Envoy filter: responses that end with trailers are now optimized in
  place, and responses to HEAD requests are no longer rewritten.** A
  cacheable resource whose response ended with trailers was never stored
  for in-place optimization. An HTML response to a HEAD request is now
  passed through unchanged.
- **In-place optimization in Envoy no longer stops recording resources after
  the origin answers some resource URLs with an HTML page.**
- **Envoy filter: fix a rare crash at Envoy shutdown.** PageSpeed's
  background work now stops in step with Envoy's own shutdown.
- **Envoy filter: the `circuit_breaker` setting for resource fetching now
  takes effect.** Before this release it was accepted but had no effect.

### Upgrade Notes

- **HTTPS origins need a certificate with a Subject Alternative Name (Linux).**
  The bundled curl 8.24.0 no longer falls back to the subject Common Name when
  it checks the host name. This affects origin and proxy-origin HTTPS fetches
  by the curl fetcher on Linux for Apache, Envoy and nginx; Windows uses
  Schannel and is unaffected. The host name is still checked with
  `allow_self_signed`, so a self-signed or internal certificate without a
  Subject Alternative Name now fails. Reissue such certificates with a Subject
  Alternative Name that lists the host name.
- **IIS: a refused cache purge is now answered `403`.** When `PurgeMethod` is
  set and the access rules refuse a request with that method, the module now
  answers it with `403` instead of passing it on to the site. If the site's own
  application uses a request method with the same name, set `PurgeMethod` to a
  different name.
- **Apache and IIS: the HTML cache now checks the circuit breaker the way
  nginx does.** A request is not answered from the HTML cache while the
  breaker record cannot be read without waiting; it goes to the origin
  instead. After a breaker re-arm, the first request in a server process
  that finds it waits at most 250 ms for the background check to adopt the
  re-arm; requests that find it while that check runs do not wait. If the
  check cannot adopt it (for example, the purge-epoch file cannot be read),
  the first such request of the next breaker interval waits again, so the
  wait is at most 250 ms per breaker interval (5 seconds at most) in each
  process. A request that is not adopted in time goes to the origin.
- **IIS behind a TLS-terminating proxy: set `RespectXForwardedProto on`.**
  IIS used to apply `X-Forwarded-Proto` whatever `RespectXForwardedProto`
  said. A site behind a proxy that terminates TLS and sends
  `X-Forwarded-Proto: https` now needs `pagespeed RespectXForwardedProto on`
  in its `pagespeed.config` (or the machine-wide one) for the module to keep
  treating its pages as https. Without it, the module uses the scheme of the
  connection from the proxy. If the proxy reaches IIS on a port other than the
  default for that connection (80 for http, 443 for https), that port now
  stays in the URL the module works with. Either bind the site to the default
  port for that connection behind the proxy, or map the public address onto
  the back-end one and fetch the back-end address from the server itself,
  for example for a site on port 8080:
  `pagespeed MapRewriteDomain https://www.example.com https://www.example.com:8080`
  and
  `pagespeed MapOriginDomain http://localhost:8080 https://www.example.com:8080`.
  Rewritten resource URLs then name the public address.
- **With an optimizer library that publishes C API 1.18,
  `DaemonHtmlCache serve-cached-html` with `DaemonHtmlCacheServeScope agents`
  answers agents a stored page past a shorter origin lifetime, up to
  `DaemonHtmlCacheMaxAge`.** A stored page past its lifetime is also removed
  when its origin now answers with something the cache would not store, or
  with a redirect or a 4xx other than 429. Removal on these answers applies
  only while `DaemonHtmlCacheGrace` is not 0. On IIS the same applies to
  Markdown copies under `serve-variants` too. Other modes are unchanged. Set
  `DaemonHtmlCacheGrace 0` to keep the earlier behaviour. With an older
  library nothing changes.
- **IIS: `FetchHttps` now reads like on Apache and nginx.** HTTPS resources are
  fetched only when the value includes `enable` (the default). A value with
  only certificate keywords, such as `FetchHttps allow_self_signed`, now turns
  HTTPS fetching off; write `FetchHttps enable,allow_self_signed`. With
  `allow_self_signed` or `allow_unknown_certificate_authority`, the origin's
  certificate must still name the host in the fetched URL. For a `localhost`
  URL the module connects to `127.0.0.1` (and, if that fails, to `::1`), so
  the certificate must list that address.
  `allow_certificate_not_yet_valid` is not supported on IIS; it is ignored
  with a warning in the log.
- **Envoy: if your filter configuration has a `circuit_breaker` block, it
  now takes effect.** The breaker is off when the block is absent; a block
  without `enabled` turns it on. One breaker covers all origins: after
  `failure_threshold` consecutive failed fetches of resources to optimize
  (default 5), from any origin, PageSpeed stops those fetches on every site
  this Envoy serves, until test fetches succeed `success_threshold` times
  (default 2) after `timeout_ms` (default 30000). Server errors and failed
  fetches count as failures; 4xx responses do not. While it is open,
  resources that need a new fetch are left unoptimized; optimized resource
  URLs that were already handed out are still served, and HTML and proxied
  requests are not affected. PageSpeed's admin and health replies carry an
  `X-PageSpeed-Degraded` header meanwhile, and the breaker logs each change
  of its state, not each fetch. Remove the block, or set `enabled: false`,
  to keep the previous behaviour.

## [2.12.0] - 2026-12-11

### Security

- **The nginx we bundle is updated to 1.30.9**, which fixes seven security
  issues in nginx (CVE-2026-132779, CVE-2026-137663, CVE-2026-141128,
  CVE-2026-141132, CVE-2026-141133, CVE-2026-141135, CVE-2026-141138). This
  covers the native nginx + optimizer packages and the
  `nginx-module-pagespeed-nginxorg` packages; the portable `ngx_pagespeed`
  module tarballs are built against nginx 1.30.9. The per-distribution
  `nginx-module-pagespeed` packages use the distribution's own nginx; apply
  your distribution's nginx security updates. **Update recommended.**
- **mod_pagespeed: fixed issues that could cause shared caches to serve
  incorrect optimized resources.** Affected: 2.11.0 and earlier. **Update
  recommended**; sites behind a CDN or other shared cache should purge cached
  optimized resources after upgrading.
- **mod_pagespeed: Web Bot Auth verified-bot labelling and RSL-CAP issuer
  pinning are stricter when more than one key source is configured.**
  Affected: 2.11.0 and earlier. **Update recommended** for sites that act on
  the verified-bot label (for example rate-limit exemptions or allow rules) or
  that enforce RSL-CAP.
- **The bundled libevent is updated to 2.1.13 and the bundled hiredis to
  1.3.1.** Both are upstream security releases. libevent 2.1.13 fixes
  CVE-2026-63379, CVE-2026-63381, CVE-2026-63382, CVE-2026-63383,
  CVE-2026-63384, CVE-2026-63385, CVE-2026-63387 and CVE-2026-63388; hiredis
  1.3.1 includes upstream security fixes. Affected: 2.11.0 and earlier.
  **Update recommended.**

### Added

- **The HTML cache tells pages with no caching header from `no-cache` pages, and
  can store the first kind for AI agents.** `daemon_html_refused_no_lifetime` is
  now also counted in two parts: `daemon_html_refused_no_lifetime_absent`
  (neither the origin nor the server configuration sent a caching header:
  `Cache-Control` or a targeted one such as `CDN-Cache-Control`,
  `Edge-Control`, `Expires`, `Pragma`, `Surrogate-Control` or
  `X-Accel-Expires`, on nginx even one `proxy_hide_header` hides) and
  `daemon_html_refused_no_lifetime_no_cache` (one was sent, such as `no-cache`
  or `max-age=0`). The module's own `no-cache` on rewritten HTML counts as no
  header. The new `DaemonHtmlCacheAgentDefaultMaxAge` (seconds, default 0, off;
  server or virtual host level only) stores a page of the first kind, requested
  anonymously, with that lifetime under the `DaemonHtmlCacheMaxAge` cap, and
  serves it, and its Markdown copy, only under `DaemonHtmlCacheServeScope
  agents`. Turn it on only if every page without caching headers is the same
  for every anonymous visitor (no variation by IP address, country, language or
  server-side test without a `Vary` or a cookie). It never applies to a page
  with `no-cache`, `private`, `no-store` or `Set-Cookie`, adds no header to any
  response, and has no effect in `report-only`, under scope `all` or with an
  optimizer library older than C API 1.15 (the module logs why, once per
  server or virtual host and worker process). Changing
  it, or a `DaemonHtmlCacheMaxAge` that caps it, leaves the entries it stored
  unserved until the pages are stored again.
  `daemon_html_would_store_agent_default` counts the pages judged storable only
  through it, not the entries written.
- **The HTML cache logs a failed purge-epoch read or write.** When the per-site
  purge-epoch file beside the cache volume cannot be read or written, the
  server's error log now gets a warning naming the site, the volume, the
  operation and the optimizer library's error. Each operation logs once until
  it succeeds again, and reads and writes are limited separately, so a run of
  failed writes does not hide a failed read.
  Before, a failed write was visible only in `daemon_html_epoch_write_failed`,
  and a failed read, which counts every cached page of the site as purged,
  left no trace.

### Changed

- **URLs are now parsed with a parser that follows the WHATWG URL Standard,
  by default.** URLs on internationalized domain names are handled in their
  punycode form, and a configured domain or domain mapping written in Unicode
  is converted to that form. A `Domain` entry written in Unicode that cannot
  be converted is now ignored, with a warning in the log ("... cannot be
  read as an internationalized domain name; it is ignored"); a domain
  mapping that cannot be converted is still refused ("Cannot map ...: not a
  valid domain"). An `Allow` or `Disallow` URL pattern with a Unicode host
  that gets no punycode form matches only the Unicode spelling of a host, and
  is reported with a warning; write it as `scheme://host` to match both.
  Check the log after upgrading. A few rare URL spellings, for example `%2E` or `|`
  inside a path segment, are handled differently.
- **The HTML cache no longer needs the optimizer worker in a Markdown mode.**
  With an optimizer that publishes C API 1.17, `DaemonHtmlCache serve-variants`
  and `serve-cached-html` now read the worker's own statement that it derives
  the Markdown copies of pages the module stores, which it does with
  `--agent-optimize` on in every `--html-mode` but `off`, `full` included.
  Before, the module stayed in `report-only` and logged that the worker's
  `html_mode` is not a Markdown mode unless the whole worker was switched to
  `markdown-static` or `markdown-rendered`, which also stopped HTML
  optimization on the optimizer's own nginx front. With an older optimizer
  worker or library the module keeps that earlier rule.
- **`DaemonHtmlCacheAgentDefaultMaxAge` also stores pages that send only
  validators.** A page whose only caching-related headers are `ETag` and/or
  `Last-Modified` (no `Cache-Control`, targeted `...Cache-Control`,
  `Edge-Control`, `Expires`, `Pragma`, `Surrogate-Control` or
  `X-Accel-Expires`, from the origin or the server configuration) was stored
  with no lifetime, so the HTML cache never answered from it. With the setting
  on, such a page, requested anonymously, is now stored with the setting's
  lifetime for agents, as a page with no caching header is; it keeps its
  validators, and every other refusal still applies. This includes the static
  `.html` files IIS serves with an `ETag` and `Last-Modified` by default. The
  new `daemon_html_would_store_validators_only` (inside
  `daemon_html_would_store`) counts the pages stored with no lifetime this way
  when the setting does not apply, for example in `report-only`.
- **Inline scripts no longer inflate the JavaScript savings statistics.**
  `javascript_total_bytes_saved` and `javascript_total_original_bytes` are
  meant to grow once per script, when it is optimized. They also counted every
  inline `<script>` again on each page view, so on a site with inline scripts
  they kept growing with traffic and could dwarf the image and CSS figures.
  Inline scripts are now counted in two statistics of their own,
  `javascript_inline_total_bytes_saved` and
  `javascript_inline_total_original_bytes`, which grow per page view. The two
  original statistics now cover script files only and will read lower than
  before on such sites; dashboards or alerts built on them may need a new
  baseline.
- **The default of `StatisticsLoggingMaxFileSizeKb` is now 2048** (was 1024).
  With the default sampling interval of ten minutes, a statistics log that has
  filled up once then always holds more than a day of history, about 33 to 67
  hours. Each log file, one for the whole server and one per virtual host, can
  take up to 1 MB more disk space. A configuration that sets the option keeps
  its own value.
- **Latency and size histograms resolve small values.** The cache latency
  and size histograms (`*_hit_latency_us`, `*_insert_latency_us`,
  `*_insert_size_bytes`, `*_lookup_size_bytes`), the HTML rewrite time
  histogram and the fetch latency histogram used evenly wide buckets: 2,000 µs
  wide for cache latencies, 10,000 bytes wide for sizes. Values that are
  mostly far smaller than one bucket all landed in the first bucket, so the
  median and percentiles said little: for example, lookups that all take a few
  tens of microseconds showed a median near the middle of that first bucket.
  These histograms now use buckets one unit wide below 100 and two significant
  digits wide above (100 to 110, 1,000 to 1,100, and so on), so an estimate is
  within a tenth of the values it stands for. Their ranges grow to 10 seconds
  for latencies and 100 MB for sizes. The bucket bounds in the histograms JSON
  (`start`, `limit`) change accordingly; the fields themselves do not.
- **The console's savings headline leads with what optimization saved.**
  Where the optimizer splits its savings, the Overview tile, the Overview
  summary sentence and the Savings page lead with "Saved by optimization",
  and "Saved by mod_pagespeed compression" is its own labelled figure,
  never added into the headline; the combined figure is a footnote. A
  per-site console now also shows what the optimizer's cache saved for that
  site, labelled as including compression. The rewrite-time note no longer
  says every figure is counted once per resource: inline scripts are
  minified, and counted, on every page view the module rewrites. The Savings page shows requests
  waiting to be optimized apart from requests that have nothing stored (typically
  pages), labels the optimizer's by-type table with its own counters, and
  hides a "Not yet attributed" remainder under 1 KB. The HTML cache report
  lists the refusal reasons that are also counted at each cache lookup
  apart, so no reason can exceed the "Refused" total it sits under. The URLs
  column "Variants" is now "Stored entries", which is what it counts.
- **A console its operator marked public (`PublicAdminAccess`) introduces
  itself.** The Overview opens with a short card that the viewer can hide:
  it is the mod_pagespeed admin console for this web server, marked public by
  its operator, with this server's own counters, most of which reset when
  the server restarts. It notes when cache purging is off, and points to
  Savings, and to Graphs and Optimizer status only where they have
  something to show. The "public by
  configuration" finding no longer repeats its title as its message. The URL
  list now starts with the hosts the optimizer served most, within each page
  of the index, names the order in force, and offers a way back to it.
  Support diagnostics say that the web server named comes from the Server
  response header, which a proxy in front of the web server replaces with
  its own.
- **Console tables and labels read better at common widths.** On Savings,
  the per-host table takes the full width below 1200 px instead of breaking
  host names into fragments, and a figure keeps its unit on one line. The
  optimizer's by-type table no longer breaks "JavaScript", long URLs wrap
  inside their own column, and the rule pack decision log keeps each
  decision on one line (a long host or path is shortened, with the full
  value on focus or as its tooltip). The HTML cache report uses the
  console's list and table styles, with its settings under their own
  heading. Histograms show a percentile only as precisely as its bucket
  allows: the value in a narrow bucket, "under N" or the bucket's range in a
  wide one, and a dash for a value outside the recorded range; every
  histogram names its unit, and the table fits a 1440 px window (narrower
  windows scroll it sideways within its frame). Labels use sentence case,
  the backend cache statistics write counts with thousands separators, log
  times say which time zone they are in and show the module's messages to
  the second, and time bases read "For 6 h 50 min, since the web server
  restart or reload". The top bar shows the module's full release,
  pre-release label included. The Overview tile once called "Resource fetch
  failures" is now "Resources not usable for optimization", which is what
  its counter holds: failed fetches and answers that could not be cached,
  remembered ones included, with the two parts shown where the module counts
  them.

### Fixed

- **A refused domain mapping no longer leaves part of itself behind.**
  Before, parts of a refused mapping could stay in effect. Source domains of
  the same directive that were accepted stay mapped, as before.
- **Wildcarded source domains of `MapRewriteDomain` and `MapOriginDomain`
  keep the whole path.** A URL matched by a source such as `*.example.com:*`,
  `http*://example.com` or `[*]` is now mapped to the target with its path
  intact; before, it could come out with a doubled slash
  (`http://localhost//a.css`).
- **Optimized `.avif` and `.webp` image URLs made under the animated
  conversion filters are rebuilt as they were made.** With
  `convert_to_avif_animated` (or `convert_to_webp_animated`) on, an optimized
  `.avif` (or `.webp`) URL for an animated GIF that had to be rebuilt after
  its cached copy was gone could not be produced again, and the original GIF
  was served instead until the image was optimized again for a page. The same
  happened to `.webp` URLs of still graphic PNG and GIF images that
  `convert_to_webp_animated` had converted to lossless WebP. Such URLs are now
  rebuilt the way the page rewrite makes them for a client that accepts the
  format. With an animated conversion filter on, these images are optimized
  once more after upgrading.
- **Histogram medians and percentiles now stay within the recorded minimum
  and maximum.** On the histograms page and in its JSON, the median and the
  90th, 95th and 99th percentile were read off the bucket bounds. A histogram
  could show a median below its own minimum, and tail percentiles far
  below the real values, because the edge of an empty bucket was returned.
  Each estimate is now taken from the bucket that holds the value, and from
  the part of that bucket between the smallest and largest value recorded,
  so it lies between the minimum and the maximum the histogram had when it
  was computed. A percentile is still an estimate: when nearly all values
  fall into one wide bucket, it is spread between that bucket's known ends
  and says little more than the range.
- **The statistics log keeps its recent history when it reaches its size
  limit.** With statistics logging on, a log file that passed
  `StatisticsLoggingMaxFileSizeKb` was deleted and started again from nothing,
  so the admin console's graphs and its savings history lost everything
  recorded so far, at a moment that depended on how full the file happened to
  be. The oldest samples are now dropped instead and the most recent half of
  the limit stays, so a log that has filled up once always covers between half
  the limit and the full limit of the latest samples.
- **The console's "Saved at rewrite time" chart no longer shows a false burst
  of savings.** The chart's history now asks the statistics log for every
  savings family by name, and a figure the log lacks at a sample is a gap
  instead of a zero. A counter the log does not record is drawn from the
  live figures only, and logged samples fill breaks in the live line (a
  hidden tab, a return visit). Graphs opens on the narrowest range that
  holds the whole logged history, up to 24 hours, and a note says how much
  history the log holds, or since when the range has samples. The Savings
  chart draws the logged history at once. The "Served optimized" chart's
  "Last interval" figure reads "No requests" only when neither counter
  moved, and a dash after a reset or a missing sample.
- **Web Bot Auth keys published without a `kid` verify**, matched by their
  RFC 7638 JWK thumbprint; `WebBotAuthVerifiedBots` accepts thumbprints as key
  ids.
- **A per-host console no longer presents whole-server cache counters as
  the host's own.** On Statistics, the file, shared-memory, Cyclone and
  memcached/Redis cache families carry a "whole server" label and a note
  that they are shared by every host; the shared-memory family also says
  that a per-host console shows zeros for it, since it is counted in the
  whole-server statistics only. On Caches, the Cyclone rows for cache hits
  and misses, reads served and evictions say they are for the serving
  process. Where the web server keeps the whole-server console closed to
  visitors (a 403), the per-host console no longer links to it, and its
  URLs page no longer offers a filter for a list it cannot show.

### Upgrade Notes

- **`MapProxyDomain` with a rewrite domain is applied all or nothing.** When
  any part of `MapProxyDomain proxy origin rewrite_domain` is refused, for
  example because the origin is not a valid domain, nothing of it is applied.
  Before, parts of a refused mapping could stay in effect. Check the server
  log for "Cannot map" and "conflicting" messages after upgrading.
- **A second proxy path for the same origin no longer fetches from it.**
  Within one configuration scope (server-wide, one virtual host or server
  block, or one `.htaccess`), `MapProxyDomain` refuses a mapping whose
  origin already has a proxy path, or already has a rewrite domain from
  `MapRewriteDomain`, and logs "conflicting proxies". Before, parts of a
  refused mapping could stay in effect. Now it is not mapped at all, so
  requests to it are no longer proxied. A proxy path in a virtual host for
  an origin whose proxy path is configured server-wide is not affected. To
  serve one origin under two paths, keep one `MapProxyDomain` and send the
  second path to the first with the web server's own rewrite or alias, or
  give each proxy path its own origin path where you control the origin.
- **A domain entry with no host is refused.** `Domain http://` or
  `Domain http://:8080` (a scheme, and perhaps a port, with no host) is
  refused with a warning instead of being accepted as an entry that matches
  nothing.
- **The optimization cache and the HTTP cache start empty after upgrading to
  this version.** The new URL parser spells some URLs differently, so entries
  written by earlier versions are no longer read. Every resource is fetched
  and optimized again once, the first time it is needed; expect more origin
  fetches and optimization work for a while after the upgrade. Nothing needs
  to be done.
- **The HTML cache can start storing and serving after upgrading both this
  module and the optimizer.** A site set to `DaemonHtmlCache serve-variants` or
  `serve-cached-html` that stayed in `report-only` only because the optimizer
  worker ran with `--agent-optimize` in `--html-mode full` starts storing pages
  and serving from the HTML cache (the Markdown copies, and with
  `serve-cached-html` the stored pages too) once this module and an optimizer
  that publishes C API 1.17 are both installed, with no configuration change.
  If you relied on that to keep the HTML cache from storing or serving, set
  `DaemonHtmlCache report-only` explicitly before upgrading.
- **`DaemonHtmlCacheAgentDefaultMaxAge` covers more pages after upgrading.** A
  site that already sets it now also stores pages that send an `ETag` or
  `Last-Modified` and no caching header: HTML from frameworks that send an
  `ETag` with no `Cache-Control` (Express `res.send`, for example) starts
  being answered to agents from the cache for the setting's number of
  seconds. To see which pages this adds before upgrading, run the new version
  in `report-only`, or with the setting at 0, and read
  `daemon_html_would_store_validators_only`.
- **Web Bot Auth with both a local key file and a fetched directory: qualify
  `WebBotAuthVerifiedBots` entries.** Write each entry as `keyid@file=name`
  or `keyid@<WebBotAuthDirectoryHost>=name`, or use the key's JWK
  thumbprint as the key id. Any other entry is labelled `signed-agent`, not
  a verified bot, and a warning is logged when the configuration is loaded.
- **RSL-CAP with both `RslCapKeyDirectoryFile` and `RslCapKeyDirectoryUrl`:
  qualify `RslCapIssuer`.** Write it as `issuer@file` or
  `issuer@<RslCapDirectoryHost>`. An unqualified pin accepts no token
  (`401`), and a warning is logged when the configuration is loaded.

## [2.11.0] - 2026-12-05

### Security

- Security: fixed cross-site scripting issues in HTML parsing and rewriting.
  Affected: 2.10.0 and earlier. Update recommended.
- Security: fixed shared-cache issues that could serve a response meant for
  one visitor to other visitors. Affected: 2.10.0 and earlier. Update
  recommended.
- Security: fixed access-control issues. Affected: 2.10.0 and earlier.
  Update recommended.
- Security: request options from a URL, a request header or a cookie now
  enable core filters only, unless the operator allows more. Affected: 2.10.0
  and earlier. Update recommended.
- Security: fixed issues that let a request crash a server process or use
  excessive memory or CPU time. Affected: 2.10.0 and earlier. Update
  recommended.
- Security: fixed URL-handling issues that could store, serve or authorize a
  resource under the wrong URL or host. Affected: 2.10.0 and earlier. Update
  recommended.
- Security: fixed an information disclosure issue in PNG optimization.
  Affected: 2.10.0 and earlier. Update recommended.
- Security: Discovered by Anthropic's OSS Scanner, as vulnerabilities
  ANT-2026-0BSV75LX, ANT-2026-1XD4C6Z1, ANT-2026-2EPGM69B, ANT-2026-2I0OHOGW,
  ANT-2026-2PE7TWS9, ANT-2026-3QIHG437, ANT-2026-4TRX91MO, ANT-2026-72MKDU8X,
  ANT-2026-BDLBOTGK, ANT-2026-BQDBKGBC, ANT-2026-CMGZOLUM, ANT-2026-D3KBRI6P,
  ANT-2026-DDNMEDDY, ANT-2026-E7H0RROW, ANT-2026-ENSCJ6SY, ANT-2026-EVVR95IL,
  ANT-2026-FBIMSEPS, ANT-2026-FJU4VV9W, ANT-2026-IFBOMZNK, ANT-2026-IU1TBCM8,
  ANT-2026-IUQWR1FC, ANT-2026-JHWOIOWR, ANT-2026-K9LWMH2C, ANT-2026-KD2446DW,
  ANT-2026-LISMB5J7, ANT-2026-MTHMPWVK, ANT-2026-O92QBKJP, ANT-2026-OGSG48WY,
  ANT-2026-OJ9CMNVH, ANT-2026-RR42K3M2, ANT-2026-TU4SHQ74, ANT-2026-U6QDC7K7,
  ANT-2026-VO9984CK, ANT-2026-VZV1HJ12, ANT-2026-W711QMY5, ANT-2026-W7M7VA8A,
  ANT-2026-YNB53YIM, and ANT-2026-ZQHDCVCU. We thank the scanner team for the
  reports. The scanner also reported ANT-2026-3Z0ZEM0D, which this release
  fixes as a bug.

### Added

- **Statistics for optimized responses served from cache.** New variables on
  the statistics page count the sizes of optimized images, stylesheets and
  scripts each time one is sent on a rewritten URL, from the cache as well:
  `image_served_original_bytes` and `image_served_optimized_bytes`, and the same
  pair for `css` and `javascript`. They keep counting after the server is
  reloaded, or restarted with its cache kept, when every optimized resource is
  answered from the cache. The existing `*_total_bytes_saved` counters keep
  their meaning: bytes saved at the time a resource is optimized, once per
  resource. The admin console describes the new variables.
  Limits: the sizes in these variables are before compression. HEAD, range and
  conditional (304) requests are excluded. A response answered by a browser
  cache or by a cache in front of the server never reaches these counters.
  Combined stylesheets and scripts are usually not counted yet. Responses
  answered from the optimizer cache are counted in variables of their own,
  `ipro_daemon_served_*_bytes`.
- **Served-size statistics also count resources optimized in place.** The
  `image_served_*_bytes`, `css_served_*_bytes` and `javascript_served_*_bytes`
  variables now grow as well when an image, stylesheet or script is sent
  optimized under its own URL (in-place optimization), and when a rewritten URL
  that names an outdated hash is answered with the current optimized content.
  Responses that fall back to the unoptimized resource, because the optimized
  version was not ready in time or the resource could not be improved, are not
  counted.
  For a stylesheet whose URLs are corrected on the way out, the optimized size
  is that of the body sent.
- **Served-size statistics count combined scripts and stylesheets that were minified first.**
  A combined script or stylesheet made from files that were minified before
  being combined now counts in `javascript_served_*_bytes` or
  `css_served_*_bytes` with the size of the files it started from, each time it
  is sent. Before, such a response was measured against its already-minified
  parts, so its saving was understated, and a combined script was usually not
  counted at all. The same holds for any optimized resource made from another
  optimized resource. A combination of files that were not optimized first is
  still not counted, because combining saves requests, not bytes; the exception
  is a combined script when JavaScript minification is on, since the combiner
  then minifies the scripts itself.
- **Served-size statistics for responses answered from the optimizer cache.**
  When an optimized image, stylesheet or script is answered from the optimizer
  cache, its sizes are now counted each time it is sent, in six new variables on
  the statistics page: `ipro_daemon_served_image_original_bytes` and
  `ipro_daemon_served_image_optimized_bytes`, and the same pair for `css` and
  `js`. Before, such a response moved `ipro_daemon_served_image` (or `_css`,
  `_js`) and no size variable. They are a family of their own next to
  `image_served_*_bytes`, `css_served_*_bytes` and `javascript_served_*_bytes`:
  a request is answered either by the server's own rewriting or from the
  optimizer cache, never both, so no response is counted twice.
  Limits: HEAD, range and conditional (304) requests are excluded. A response
  sent uncompressed is measured against the uncompressed original. A stored
  compressed copy (`DaemonServeStoredEncodings`) is measured against the
  original in that same compression when the cache entry records that size, and
  is not counted when it does not, so with that option on these figures can be
  sizes after compression, and the original's compressed size is approximate.
  Applies to nginx, Apache and IIS.
- **The admin console shows delivered savings.** The Savings page opens with a
  new card, Delivered savings: per type (images, CSS, JavaScript) the size of
  the originals, the size sent and how much smaller that was, counted each time
  an optimized response is sent, from the cache as well. Responses the server
  optimized itself and responses answered from the optimizer cache are shown
  side by side and never added together; the second can be in sizes after
  compression, and the card says so. A type sent larger than its originals shows
  as a negative saving. Before, the page showed only what was saved at the
  moment a resource was optimized, which stands still on a warm cache and read
  as little or no savings while the site served optimized resources all day.
  That figure is still there, now titled "Saved at rewrite time" and described
  for what it counts.
  After a restart or reload the counters start again from zero: the card then
  says that nothing was sent yet instead of showing 0%, and holds back
  percentages for the first 15 minutes. With statistics logging on
  (`StatisticsLogging on` and a `LogDir`), it also shows the same figures over
  the history the statistics log holds, restarts included; with logging off it
  says which settings turn it on. The Overview's first tile and its status
  sentence state what the server's own rewriting saved in delivery once an
  optimized response was sent, and the Savings chart draws that as a third
  line, which goes below zero while responses go out larger than their
  originals.
- **Releases carry SLSA build provenance.** Each module release, and each
  nginx.org package release, now includes `multiple.intoto.jsonl`, an SLSA
  build provenance statement for its files that `slsa-verifier` checks;
  SECURITY.md has the command.
- **`DaemonHtmlCache serve-variants` (experimental) stores HTML pages and
  serves their Markdown copies on Apache and nginx.** In this mode the server keeps a copy
  of each HTML page that its headers allow a shared cache to keep, and answers
  a request that prefers `text/markdown` with the Markdown copy that the
  optimizer worker derives from it; every other request gets the HTML page,
  unchanged. It needs `AgentOptimize on`, an optimizer library that publishes
  C API 1.15 and a worker started with `--html-mode markdown-static` (or
  `markdown-rendered`) and `--agent-optimize`. After upgrading, stop the web
  server and the pagespeed-optimizer service, then start the optimizer and
  then the web server. A graceful reload is not enough. Start with
  `report-only` and read its counters and decision log first. Without those
  conditions the mode runs as `report-only` and logs why when the state
  changes. IIS serves Markdown copies too (see its
  own entry). On Envoy, which has no HTML cache, each HTML response is counted
  as `daemon_html_unavailable`. The Apache and nginx entries in this section
  list what each server stores and serves, and the guide in
  `docs/html-cache-serve-variants.md` covers the steps and the limits.
  `serve-cached-html` is a mode of its own (see its entries).
- **The HTML cache decision log names what the server configuration added.**
  With an optimizer library that publishes C API 1.14, a report-only line on
  Apache carries `vhost_added`: the names (never the values) of the response
  headers that the server's own configuration, such as `mod_headers` or
  `mod_expires`, added or changed after the module recorded the response.
  nginx reads a single header view, so its lines carry no `vhost_added`.
- The admin console's HTML cache panel (experimental) now covers `DaemonHtmlCache
  serve-variants`: the mode, entries stored and removed, Markdown answers
  (these count once a server stores and serves), why requests fell through to
  the page, and the reasons the policy refuses a store. It names the states
  in which serving is not active (optimizer library below 1.15, the
  optimizer not in a markdown mode, the optimizer's agent-optimize off) and
  shows the counters that should stay at zero as warnings. Every new counter
  is described on the statistics page.
- **`DaemonHtmlCache report-only` (experimental) works on IIS.** The IIS module now evaluates
  the HTML pages it rewrites, as Apache and nginx do, instead of counting them
  as `daemon_html_unavailable`: the `daemon_html_*` counters count and the
  decision log writes a line for each page. Nothing a client receives changes.
  The evaluation reads the response twice: as the page's handler produced it,
  and as IIS sends it, after the site's `customHeaders` and dynamic
  compression, so an operator `Cache-Control: no-store` set in `customHeaders`
  is seen. A page that static compression served compressed is evaluated on
  its decoded bytes.
- **Apache: `DaemonHtmlCache serve-variants` (experimental) stores pages and serves their
  Markdown copy.** With `ModPagespeedDaemonHtmlCache serve-variants`,
  `ModPagespeedAgentOptimize on` and an optimizer worker in a Markdown HTML
  mode with agent-optimize on, Apache now keeps a copy of each HTML page it
  serves that its headers allow a shared cache to keep, and answers a
  request that prefers `text/markdown` with the Markdown copy the worker
  derives from it. What an operator can rely on:
  - Only pages requested under one of the virtual host's own configured
    names (`ServerName` or an exact `ServerAlias`) are stored or served;
    wildcard aliases and requests that reach the default host are not.
  - Headers your configuration adds after the page leaves the origin
    (`Header set Cache-Control no-store`, `private`, `Vary: Cookie`, a
    shorter `max-age`) are honoured: the page is refused, or kept for the
    shorter lifetime. Those headers never become part of the stored copy.
  - Access, authentication and authorization run before any Markdown
    answer; a request with cookies, credentials, `Range`, `If-Range` or
    `Origin` gets the HTML page.
  - The Markdown answer carries exactly `Content-Type`, `Content-Length`,
    `Cache-Control: private`, one `Vary` line, `X-Robots-Tag: noindex`,
    `Age` and a weak `ETag`, and is never compressed or rewritten by another
    output filter. Headers your configuration adds to every response
    (`Header always set`, including `Strict-Transport-Security`) are not
    sent with it. A matching `If-None-Match` gets a `304`, also for a page
    served through `DirectoryIndex`.
  - A URL purge (the purge method or `?purge=`), a global purge and a touch
    of `cache.flush` remove or fence the stored copy; a URL purge that cannot
    remove it fails.
  - Markdown is served with in-place optimization off, and never under a
    location where PageSpeed is off.
  - A site whose server configuration adds `CDN-Cache-Control` or
    `Surrogate-Control` to every HTML response gets no HTML cache: its pages
    are not stored.
  Without a worker in a Markdown mode, or with an optimizer library that
  does not publish the HTML serve set, the mode stays report-only and logs
  why when the state changes.
- **nginx: `DaemonHtmlCache serve-variants` (experimental) stores pages and serves their
  Markdown copies.** With `AgentOptimize on`, an optimizer library that
  publishes C API 1.15 and an optimizer worker running with
  `--html-mode markdown-static` (or `markdown-rendered`) and
  `--agent-optimize`, nginx now stores an HTML page it served under one of
  the server block's exact `server_name` entries, and answers a request that
  prefers `text/markdown` with the page's Markdown copy once the worker has
  derived it. A page is stored only when both the response as the origin sent
  it and the response after the server's own header configuration
  (`add_header`, `expires`) allow it. An `add_header Cache-Control` adds a
  second `Cache-Control` line beside the origin's, and two different `max-age`
  values leave the page with no lifetime, so it gets no Markdown copy: set the
  lifetime at the origin. `proxy_hide_header` does not hide a `Set-Cookie`,
  `Cache-Control`, `Vary` or `Pragma` from that decision. The Markdown answer
  carries exactly
  `Content-Type`, `Content-Length` (when no body filter changed the body),
  `Cache-Control: private`, one `Vary` line, `X-Robots-Tag: noindex`, `Age` and
  an `ETag`, whatever `add_header ... always`, `expires` or another filter
  adds, and is never compressed. Access rules and authentication run before
  it. A URL purge removes the stored page and its copy; a global purge, by
  the admin page or `cache.flush`, fences everything stored before it, on
  every worker. A static file nginx serves without an upstream
  `Cache-Control` has no lifetime of its own (`expires` is applied after the
  store decision) and is not stored. Only a request nginx answers on a first
  pass, under the URL exactly as sent, is stored or served: a page reached
  through an internal redirect (`index`, `try_files` to another file or a
  named location, `error_page`, `X-Accel-Redirect`), a percent-escaped path,
  a path with a dot segment or merged slashes, and a request line naming
  another host than `Host` are neither. The Markdown serve needs nginx
  1.13.10 or later. A 304 nginx answers for a page carries no `Vary: Accept`; a
  cache keeps the `Vary` of the 200 it revalidates.
- **nginx: the HTML cache decision log names what the server configuration
  added.** With C API 1.14, nginx's report-only lines now carry `vhost_added`
  as Apache's do: the names of the response headers `add_header` or
  `expires` added or changed.
- **`DaemonHtmlCache serve-variants` (experimental) works on IIS.** With `AgentOptimize on`,
  the IIS module stores the HTML pages it serves and answers an agent that
  asks for `text/markdown` with the page's Markdown copy, as Apache and nginx
  do. Notes for IIS:
  - A page is stored and served only for a host name one of the site's
    bindings names. A binding with an empty host name (`*:80:` or an address
    only) vouches for no name.
  - Only the plain spelling of a URL path is stored or served: lowercase
    ASCII, without percent-escapes, merged or doubled slashes,
    dot segments, 8.3 short names, a trailing dot, `;` parameters, `::$DATA`
    or path info after the file. IIS reads all of these as the same file, so
    a purge of one spelling could otherwise leave another serving. A site
    whose URLs carry capitals or non-ASCII characters gets no Markdown copy
    for them.
  - The Markdown answer carries only its own header set: the site's
    `customHeaders` (for example `Strict-Transport-Security` and
    `X-Content-Type-Options`) are not on it. IIS never compresses it: a
    brotli or gzip copy is sent as the optimizer stored it.
  - The answer is sent by the `PageSpeedFinalView` module entry, which the
    installer lists first. Each worker process serves Markdown for a site
    only after it has seen that entry run for one of the site's responses;
    a site without it gets HTML. Where another module replaces the answer
    first (a custom error page with `existingResponse="Replace"`) or a
    compressor encodes it, that request gets the error and every later one
    the page's HTML (logged once). Never a Markdown answer with the site's
    own headers on it.
  - Every HTML response of such a site is kept out of IIS's kernel and
    output caches, so an agent is never answered with cached HTML.
  - Each worker process reads the site's bindings once: a binding added or
    removed takes effect when the application pool recycles. An HTML page
    IIS cached before the option was turned on is answered from that cache
    until it expires; recycle the pool after turning it on.
  - On a site with inbound URL Rewrite rules, a `PURGE` request may be
    answered by the site itself and purge nothing; use the admin purge
    (`/pagespeed_admin/cache?purge=<url>`), which works there.
  - A `Range` or `If-Range` request is answered by IIS, never from a copy;
    one that asks for Markdown counts `daemon_markdown_fallthrough_range`.
  - `Vary: Accept` is added to the HTML pages the module rewrites; a page it
    passes through unchanged (a HEAD, an AJAX request, a disallowed URL)
    does not get it.
- **The cached HTML mode's settings (experimental) are accepted on every
  server.**
  `DaemonHtmlCacheServeScope agents|all`, `DaemonHtmlCacheMaxAge` (0 to 86400
  seconds, default 3600; it only ever shortens the lifetime the origin gives
  a page), `DaemonHtmlCacheCredentialed anonymous-only|explicit-public`,
  `DaemonHtmlCacheIgnoreCookies on|off` and the repeatable
  `DaemonHtmlCacheIgnoreCookie <name|prefix*>` (one name or prefix per line;
  on Envoy, where a virtual host option is set once, a comma-separated list)
  are accepted on Apache, nginx, IIS and Envoy. `DaemonHtmlCacheCredentialed`
  and the two ignore-cookie settings take effect in this release with an
  optimizer library that publishes C API 1.15. `DaemonHtmlCacheServeScope`
  and `DaemonHtmlCacheMaxAge` apply to the stored-page answer of
  `DaemonHtmlCache serve-cached-html`, which Apache and nginx give.
  An invalid value is refused, as for any other directive: a configuration
  error on Apache and nginx, a logged and skipped line on IIS and Envoy.
- **The HTML cache (experimental) counts requests by agent class.** On a server with
  `DaemonHtmlCache` on, each request is classified once, internal redirects
  included: `daemon_html_agent_class_c3` counts a `User-Agent` that names a
  known AI agent product token (from a list compiled into the module, matched
  as whole tokens, case-insensitively), `daemon_html_agent_class_c1` a request
  with a valid Web Bot Auth signature (nginx with `WebBotAuth on`), and
  `daemon_html_agent_class_c4` every other request.
  `daemon_html_agent_class_c1_not_ready` and
  `daemon_html_agent_class_signature_failed` count requests whose signature
  verdict was not available or did not verify; they get their `User-Agent`'s
  class. The class is what the client claims and changes nothing in this
  release; it is the input of the upcoming serve scope.
- **`DaemonHtmlCache serve-cached-html` (experimental) is a mode of its
  own.** With an optimizer library that publishes C API 1.15 the mode serves
  the Markdown copies of stored pages exactly as `serve-variants` does and, on
  Apache and nginx, also answers HTML requests from the stored page (see their
  entries). On IIS it serves the Markdown copies only: an HTML request goes to
  the origin, as with `serve-variants`. `DaemonHtmlCacheCredentialed` takes
  effect with a 1.15 library, in `serve-variants` and in `serve-cached-html`.
  `DaemonHtmlCacheServeScope` and `DaemonHtmlCacheMaxAge` are passed to the
  library and apply to the stored-page answer on Apache and nginx; on IIS they
  change nothing. `DaemonHtmlCacheIgnoreCookies`
  and `DaemonHtmlCacheIgnoreCookie` take effect with a 1.15 library too (see
  the cookie and credential policy entry). The same lines load as before, and
  a line that failed to load still fails.
- **The HTML cache (experimental) sends the Markdown copy compressed when the client asks
  for it** (Apache, nginx and IIS). With an optimizer library that publishes
  C API 1.16, a request for a page's Markdown copy that accepts `br` or
  `gzip` gets the brotli or gzip copy the optimizer stored beside the plain
  one, chosen by the request's `Accept-Encoding` (q-values honoured,
  `identity;q=0` and `*` included). The copy is compressed once by the
  optimizer, never per request, and the server's own compression
  (`mod_deflate`, `mod_brotli`, nginx `gzip` and `brotli`, IIS dynamic
  compression) never compresses it again. A coded answer carries
  `Content-Encoding`, the coded length and an entity tag of its own, so a
  `304` is answered for the coding the client holds; every Markdown answer
  now lists `Accept-Encoding` in its `Vary` line. A page whose plain copy
  was stored before the optimizer wrote coded copies gets them after its
  first Markdown request: the module asks the optimizer once per page. A
  request that accepts no coding the copy exists in goes to the origin. New
  counters: `daemon_markdown_served_br`, `daemon_markdown_served_gzip`,
  `daemon_markdown_served_identity`, `daemon_markdown_encoded_copy_missing`,
  `daemon_markdown_encoded_copy_unbound`,
  `daemon_markdown_compress_demand_sent`, `daemon_markdown_coded_fallback`
  (nginx sent the plain copy because a body filter such as `sub_filter`
  would have rewritten the compressed one) and
  `daemon_markdown_fallthrough_no_acceptable_encoding`. With an older
  optimizer library the plain copy is sent exactly as before.
- **`serve-cached-html` (experimental) can answer HTML requests from the
  stored page (engine).**
  With a C API 1.15 library, the HTML cache engine can now answer a request
  from the stored origin page, for the server to replay through its rewriter.
  It only does so when every one of these holds: the library says the entry is
  fresh, under the `DaemonHtmlCacheMaxAge` cap and never past the origin's own
  lifetime; it is never revalidated, and a conditional request always goes to
  the origin. The entry was recorded anonymously under the current credential
  policy, and that is checked again before the answer is sent. The answer never
  carries `Set-Cookie`, `ETag` or `Last-Modified`. A served page is never
  recorded or stored again. Under the default scope `agents`, a request from an
  unknown agent with no Markdown preference reads nothing from the cache. A
  Markdown request whose copy cannot be served may get the page instead. A
  `POST`, `PUT`, `DELETE` or other unsafe request answered with a success or
  redirect status at once fences the page in this process, plus up to two
  same-host targets that its `Location` and `Content-Location` lines name
  (relative references resolved against the request), and removes them from
  the cache. New counters report pages served by agent class, the agent HTML
  requests evaluated, a sampled estimate of what scope `all` would serve,
  unsafe-request invalidations, and checks that must stay at zero.
  Apache and nginx send these answers and invalidate on unsafe requests (see
  their own entries). IIS does not: there no HTML response changes, and a
  request without a Markdown preference is counted as before.
- The admin console's HTML cache panel (experimental) now covers `DaemonHtmlCache
  serve-cached-html`. It shows the mode (the console no longer reads it as an
  unknown value), the scope, the longest a stored page is served, the
  credentialed option, the ignore-list switch and the cookie names added to it;
  the stored pages served by class of request, the agent HTML request count and
  the share served from the stored page; the shadow sample with its size, the
  share scope `all` would serve and the pages whose origin body then differed; the
  new fall-through and refusal reasons; unsafe-method invalidations; and the
  counters that must stay at zero as warnings. With an optimizer library below
  C API 1.15 it says that nothing is stored or served. Every new counter is
  described on the statistics page. No page body, cookie value, client address
  or user agent is shown.
- **The HTML cache (experimental) stops serving a site by itself when an invariant check fails
  (circuit breaker).** The first time a check that correct code never fails
  moves for a site, the site drops to a safer mode: to `report-only` (nothing
  served from the cache, Markdown copies included, and nothing stored) when a
  stored page could have reached another client, or to `serve-variants`
  (Markdown copies still served) when the path that answers with stored pages
  misbehaved. The trip applies at once in the server process that saw it, and
  every other process serving the site reads it again before it decides its
  first request more than five seconds (the purge-poll interval when shorter, at
  least one second) after its last read. It is kept in a small file beside the
  optimizer's volume, so restarts, configuration reloads and package upgrades do
  not clear it; a file that cannot be read counts as tripped. One error line is
  logged per trip, and the HTML cache panel of the admin console shows what
  tripped, when, the mode it dropped to, and a re-arm action. Re-arming names
  the trip it clears and is refused if a newer one landed since; re-arming the
  stronger class also purges the site's stored pages. A purge request can re-arm
  as well (`rearm=<generation>:<trip time>`). Deleting the trip file or changing
  the volume path starts from not tripped. New counters report trips by class,
  re-arms made and refused, unreadable records and failed writes.
- **On Apache and IIS, every page in the HTML cache (experimental) is bound to the target
  the server ran.** With a C API 1.15 library, each stored page records, beside the
  credentialed policy, the target its request ran: on Apache the handler,
  file, path info and query, read once at the module handler's entry; on
  IIS the URL the request executes after URL Rewrite. A page, and its
  Markdown copy, are only ever served to a request the server sends to the
  same target. A rewrite rule that sends some visitors to another target
  never hands them that target's page; a rule that changes the answer
  without changing the target, such as an environment variable a script
  reads, is not covered and stays with the pages that personalise without
  `Vary`. On Apache the method the cache checks is the client's own. A
  request whose target cannot be bound is never looked up or stored, and on
  IIS a response whose URL another module changed after the target was read
  is never stored; both are counted in `daemon_html_internal_refused` with
  the cause in the decision log. New counters report pages stored and served for
  rewritten requests (`daemon_html_internal_stored`,
  `daemon_html_internal_served_html`, `daemon_markdown_internal_served`)
  and stores that replaced a page recorded for another target or under
  other settings (`daemon_html_restored_stamp_mismatch`).
- **Apache: `DaemonHtmlCache serve-cached-html` (experimental) answers HTML requests from the
  stored page, through the rewriter.** With `ModPagespeedDaemonHtmlCache
  serve-cached-html` and a C API 1.15 optimizer library, Apache now answers an
  HTML request the HTML cache allows (by default a known AI agent's) from the
  stored origin page instead of the origin. What an operator can rely on:
  - The answer runs after httpd's access, authentication and authorization
    checks, so access control added after a page was stored still applies.
    It also runs ahead of `mod_proxy`, so a proxied origin is served from the
    cache too. A request with a TLS client certificate (read from `mod_ssl`) is
    treated like an authenticated one: it is never stored or answered from the cache.
  - The stored page enters the response where the origin's page met the
    module's HTML rewriter: the page is rewritten again, and `mod_expires`,
    `mod_headers` (`Header add`), `mod_deflate` and any other stage after the
    rewriter run as they do for the origin's answer, so the response carries
    the same headers and the same compression. Stages configured ahead of the
    rewriter (for example SSI with `INCLUDES`, `Substitute` or
    `mod_proxy_html`) are not run again on their own output. A stored page is
    answered with `Age` and the origin's `Cache-Control` and `Expires` lines,
    and never with a stored `Set-Cookie`, `ETag` or `Last-Modified`.
  - The rewriter must be in the request's filter chain under its own name
    (added with `AddOutputFilterByType MOD_PAGESPEED_OUTPUT_FILTER ...` or
    `SetOutputFilter`). When it is not, for example when it sits inside a
    filter chain you declared yourself, the request goes to the origin as
    before (`daemon_html_fallthrough_no_rewriter_filter`).
  - A page answered from the cache is never recorded or stored again, so
    its lifetime ends on time. A page whose origin sends
    `Cache-Control: no-transform` is never stored on Apache, because that
    line turns the rewriter off for the page.
  - A `POST`, `PUT`, `DELETE` or other unsafe request answered with a success
    or redirect status invalidates the stored page of its URL and of up to
    two same-host `Location` and `Content-Location` targets, including
    redirects answered by `mod_alias`, `mod_rewrite` and CGI scripts. It takes
    effect at once in the server process that answered the request, and in
    the other server processes within the cache's maximum age
    (`DaemonHtmlCacheMaxAge`, or the page's own lifetime when shorter). This
    invalidation also applies with `serve-variants` on Apache, where it
    removes the page's Markdown copy with it.
- **nginx: `DaemonHtmlCache serve-cached-html` (experimental) answers HTML requests from the
  stored page, through the rewriter.** On nginx 1.13.10 and later, with a C API
  1.15 optimizer library, an HTML request the HTML cache allows (by default a
  known AI agent's, see `DaemonHtmlCacheServeScope`) is answered from the
  stored origin page instead of the origin. What an operator can rely on:
  - The answer runs after nginx's access phases (`allow`/`deny`,
    `auth_basic`, `auth_request`), so access control added after a page was
    stored still applies. A request with a TLS client certificate is treated
    like an authenticated one: it is never stored or answered from the cache.
  - The stored page enters the response where the origin's page met the
    module's HTML rewriter: the page is rewritten again, and `add_header`,
    `expires`, `gzip` and every other stage after the rewriter run as they do
    for the origin's answer, so the response carries the same caching headers
    and the same compression as a miss. Body filters nginx runs ahead of the
    module (`sub_filter`, SSI) are not run again on their own output. A page
    whose output includes a subrequest's (SSI `include`, `add_before_body`,
    `add_after_body`) is never stored, since the included part's own caching
    rules would not be respected (`daemon_html_refused_subrequest_output`).
    Output that a scripting module composes before the response header is
    sent cannot be told apart from the page's own and is the operator's
    responsibility. A stored page is never answered with a stored
    `Set-Cookie`, `ETag` or `Last-Modified`.
  - A page answered from the cache is never recorded or stored again, so its
    lifetime ends on time. A page whose origin sends
    `Cache-Control: no-transform` is never stored, because that line turns
    the rewriter off for the page. A page nginx answered from its own cache
    (`proxy_cache`, `fastcgi_cache`) as a stale, updating or revalidated copy
    is never stored (`daemon_html_refused_upstream_cache`).
  - The cache reads for a serve, Markdown copies included, no longer run on
    nginx's event thread: they run on a queue of their own. A request whose
    read cannot be queued (64 pending in one worker) goes to the origin
    (`daemon_html_fallthrough_serve_queue_full`); a client that goes away
    while its read is pending is let go once the read finished.
  - A `POST`, `PUT`, `DELETE` or other unsafe request answered with a success
    or redirect status invalidates the stored page of its URL and of up to
    two same-host `Location` and `Content-Location` targets. It takes effect
    at once in the worker that answered the request, and in the other
    workers within the cache's maximum age (`DaemonHtmlCacheMaxAge`, or the
    page's own lifetime when shorter). This invalidation also applies with
    `serve-variants` on nginx, where it removes the page's Markdown copy with
    it.
  - In `serve-cached-html` a request the cache's request checks refuse (an
    AJAX marker, a header the cache key does not contain, a credential) is
    evaluated at the serve and again when its answer is recorded, and the
    `daemon_html_refused_*` counters count each evaluation.
  - Before nginx 1.13.10 nothing is served from the cache, and each worker
    logs one warning.
- **Apache: pages a front controller's rewrite answers are stored and served
  from the HTML cache (experimental).** A request that a `RewriteRule` in `.htaccess` or a
  `<Directory>` block sends to a local script, such as the stock WordPress
  rules, is stored and served under the URL the client asked for. The page is
  bound to the handler, file, path info and query the redirected request ran,
  and is answered only after that request's own access, authentication and
  authorization checks ran; a user the server authenticated on any pass of
  the request counts as a credential. A rule that sends some visitors to
  another script never hands them the other script's page. Requests that go
  through more than one internal redirect, an `ErrorDocument`, or a redirect
  another handler made (an `Action` handler, a CGI script's local
  `Location`) are never stored or served. Each is counted in
  `daemon_html_internal_refused` once, when its response would otherwise be
  stored, with the cause in the decision log; a HEAD, a 304, a response that
  is not a 200 HTML page and a subrequest are refused but not counted. An unsafe request (`POST`, `PUT`, `DELETE`, ...) that ends
  in an internal redirect invalidates the client's URL once, with the
  client's method, also where the server rewrote the method of the
  redirected request. With `mod_expires` loaded, a page whose script sends
  its own `Cache-Control` gets a second one from `mod_expires` and is not
  stored; a script that sends none gets its lifetime from `mod_expires`.
- **nginx: pages behind a front controller are stored and served by the HTML
  cache (experimental).** WordPress, Drupal and Laravel pretty URLs reach `index.php` through
  an internal redirect (`try_files $uri $uri/ /index.php?$args;`, or the
  `index` directive for a directory URL). With a C API 1.15 optimizer
  library such a page is now stored and served under the client's URL, for
  both the HTML page and its Markdown copy. What an operator can rely on:
  - The page is bound to the URI the redirect sends the request to, its
    arguments and the file that URI maps to under the location's `root` or
    `alias`: a rule that sends some visitors elsewhere (a `map` or `geo`
    value in the `try_files` fallback, or a document root chosen per
    request) never hands them another target's page. A value that reaches
    the application without changing that URI or file, such as a header or
    a `geo` value passed in a `fastcgi_param` or to a `proxy_pass` upstream,
    is not covered: such pages share one entry, like pages that personalise
    without `Vary`.
  - A redirect a script makes in the content phase without an upstream
    (Lua `ngx.exec`, njs `r.internalRedirect`) is treated as one hop: the
    script runs on every request before the cached answer is given.
  - The cached answer is given in the target's location, after its access
    phase: `allow`/`deny`, `auth_basic` and `auth_request` there apply to a
    stored page as they do to the origin's.
  - Only one redirect from the client URL qualifies, and only one that the
    module saw start from the client's own request. `error_page` (except
    `error_page 404 = /index.php` with `recursive_error_pages on`, which nginx
    makes indistinguishable from `try_files`), `X-Accel-Redirect`, named
    locations, a `rewrite` ahead of the redirect and a second redirect are
    never stored or served (`error_page 404 =200` included). Each is counted
    once in `daemon_html_internal_refused`, with the cause in the decision
    log, when its response would otherwise be stored; a HEAD, a 304, a
    response other than a 200 HTML page and a subrequest are refused without
    being counted.
  - Every check reads the client's own method: a `POST` that `error_page`
    sends on as a `GET` is never answered from the cache, and invalidates the
    stored page of its URL once. A `POST` that a `rewrite` sends elsewhere
    before the cache's serve point invalidates its URL too.
  - With an older library nothing internally redirected is stored or served;
    pages nginx answers without a redirect are unchanged.
- **nginx: nothing is stored in the HTML cache before nginx 1.13.10**, where
  nothing is served from it either, so an upgrade never serves a page stored
  there. The warning about this is logged only when the HTML cache serves.
- **Source builds can try an alternative, standards-based (WHATWG) URL parser**
  with the Bazel flag `--//pagespeed/kernel/http:url_backend=ada`. It is
  experimental and meant for testing. Default builds and all published packages
  are unchanged.

### Changed

- **The in-place recorder no longer holds HTML responses in memory.** With the
  optimizer service in use, Apache, nginx and IIS used to accumulate each HTML
  response they passed through the in-place recorder before refusing it, since
  HTML is never recorded there. The recorder now decides from the response
  headers and holds none of the page. Recording of stylesheets, scripts and
  images is unchanged.
- **Apache and nginx no longer read through responses the in-place recorder
  will not keep.** With the optimizer service in use, an HTML page, a response
  past the recording size limit, or one whose recording has already failed is
  now passed on without its body being read for the recorder: Apache no longer
  pulls a static file into memory for it, and nginx finishes it at once without
  taking room in its recording queue. Under load, HTML traffic can therefore no
  longer crowd out the recording of stylesheets, scripts and images
  (`ipro_daemon_record_dropped`). What is recorded is unchanged.
- **Validators the module issues itself never reach the origin.** When a
  request's `If-None-Match` names an entity tag reserved for the module (one
  whose opaque tag starts with `psh-` or `psm-`, weak or strong), the module
  now removes `If-None-Match` and `If-Modified-Since` from the request before
  any handler evaluates them or any proxy forwards them, on Apache, nginx, IIS
  and Envoy, whatever the configuration. Every other validator is forwarded
  unchanged.
- **`Vary: Accept` on every HTML response in serve-variants mode.** With
  AgentOptimize on and `DaemonHtmlCache` at `serve-variants`, every rewritten
  HTML response now carries `Vary: Accept`, not only one to a request that
  asks for Markdown.
- **The HTML cache (experimental) stores and answers anonymous requests only, for the page
  and its Markdown copy alike.** With an optimizer library that publishes C
  API 1.15, in `DaemonHtmlCache serve-variants` and `serve-cached-html` on
  Apache, nginx and IIS:
  a request with `Authorization`, `Proxy-Authorization` or an authenticated
  user is never stored and never looked up. A request with a cookie is stored
  and looked up only when every cookie is on the ignore list in force: the
  built-in list of analytics cookies (`DaemonHtmlCacheIgnoreCookies on`, the
  default: `_ga`, `_ga_*`, `_gid`, `_gat`, `_gat_*`, `_gcl_*`, `__utma`,
  `__utmb`, `__utmc`, `__utmt`, `__utmt_*`, `__utmv`, `__utmz`, `_fbp`,
  `_fbc`, `_hjid`, `_hjSession_*`, `_hjSessionUser_*`, `_hjFirstSeen`,
  `_hjAbsoluteSessionInProgress`, `_hjIncludedInPageviewSample`,
  `_hjIncludedInSessionSample`, `_hjTLDTest`, `_hjLocalStorageTest`,
  `_hjSessionStorageTest`, `_hjCookieTest`, `_hjViewportId`,
  `_hjRecordingEnabled`, `_hjRecordingLastActivity`, `_hjUserAttributesHash`,
  `_hjClosedSurveyInvites`, `_hjDonePolls`, `_clck`, `_clsk`, `_pk_id.*`,
  `_pk_ses.*`, `_pk_ref.*`, `_uetsid`, `_uetvid`, `_uetmsclkid`) and the
  `DaemonHtmlCacheIgnoreCookie` additions. Any other cookie, a session
  cookie whatever the additions say, a cookie line that does not parse, a
  `Cookie2` line, or more listed cookies than the cache can check sends the
  request to the origin. `DaemonHtmlCacheCredentialed explicit-public` lets a request with
  other cookies be stored and answered when the origin marks the page
  `public` or gives it an `s-maxage`, as before. A page that repeats the
  value of a listed cookie is not stored. A request that carries a header the
  cache key does not contain (`X-Forwarded-Host`, `X-Host`,
  `X-Original-Host`, `X-Original-URL`, `X-Rewrite-URL`, `X-Forwarded-Port`,
  `X-Forwarded-Scheme`, `X-Forwarded-Prefix`, `X-HTTP-Method-Override`,
  `X-Method-Override`, `Forwarded`, `X-Forwarded-Ssl`, `Front-End-Https`,
  `X-HTTP-Method`, `X-Forwarded-Protocol`, `X-Url-Scheme`,
  `X-Forwarded-Server`, `X-Original-URI`, `X-Forwarded-Uri`, in either
  spelling with `-` or `_`), an AJAX marker, or an `X-Forwarded-Proto` other
  than the scheme the server keys on, or whose path has a `;` parameter, an
  encoded slash or backslash, a dot segment or a static-asset extension, is
  neither stored nor answered. `X-Original-URL` passes when every value of
  it equals the request target the page is keyed on, byte for byte, as IIS
  URL Rewrite sends on a rewritten request; any other value is refused. Each
  stored page records whether it came from an anonymous request and under
  which of these settings; a page stored under other settings, or by an
  earlier release, is never answered and is stored again on its next miss.
  The refusals are counted in
  `daemon_html_refused_auth`, `daemon_html_refused_cookie_request`,
  `daemon_html_refused_cookie_echo`, `daemon_html_refused_request_header`
  and `daemon_html_refused_path` (once at the store and, for a Markdown
  request, once at the lookup; an `Authorization` request now counts in
  `daemon_html_refused_auth` instead of `daemon_html_refused_auth_request`),
  the decision log names the cookie or header (never its value), and
  `daemon_html_upgrade_restores` counts pages stored again after an
  upgrade. `report-only` applies the same request policy, so its report
  says what serving would do. Every port counts both `Authorization` and
  `Proxy-Authorization`. With an older optimizer library every cookie counts
  as a cookie, as before.
- **A session-shaped `DaemonHtmlCacheIgnoreCookie` entry now logs a warning
  (HTML cache, experimental).**
  With the optimizer library released with this release or later, the HTML
  cache treats the exact names `sid`, `auth`, `token` and `jwt` (in any
  case) and session names written with `.` for `_` or the reverse, such as
  `connect_sid`, `laravel.session` or `wordpress.logged_in_<hash>`, as
  session cookies, which are never ignored. A `DaemonHtmlCacheIgnoreCookie`
  entry naming such a cookie is still accepted, so the configuration keeps
  loading, but it has no effect: on Apache, nginx and IIS the server logs
  one warning naming the entry when a worker or child process sets up its
  HTML cache (not during `nginx -t` or `apachectl -t`). A prefix entry
  (ending in `*`) logs an informational note, since it may match
  session-shaped names, which are never ignored; it keeps working for the
  names that are not. With an older optimizer library such entries are
  accepted silently and still take effect. An entry that was refused before
  is refused as before. The first time a server runs this release with that
  optimizer library, each stored page is recorded again once before it is
  served (twice if the module and the library are upgraded separately).
- **In-place optimization and the HTML cache use only the canonical request
  path.** In-place resource optimization and the HTML cache now only store or
  serve a response when the request path is already in its canonical form, on
  every port; any other spelling of a path (a dot segment, a backslash, a
  fragment anywhere in the target, query included) is passed to the server or
  origin as before, without being optimized or cached. On Envoy, set
  `normalize_path: true` on the HTTP connection manager, as the sample
  `pagespeed-envoy.yaml` now does, so such requests are normalized and
  optimized too.
- **The Apache HTML cache no longer stores pages under escaped or non-ASCII
  paths, or under paths with runs of slashes.** A page is stored or served
  only when the path as sent is exactly the path httpd decoded it to, as on
  nginx; other pages are served by the origin as before.
- **A response the server took from another file is no longer recorded in
  place.** On nginx, when `rewrite ... break` or `try_files` answers a request
  from another file, or with another query, without an internal redirect,
  in-place resource optimization does not record that response under the
  requested URL. On Apache, a request that `mod_rewrite` rewrote (including a
  `[P]` rule in a directory), that a fixup mapped to another file or handler,
  or that was redirected internally is still looked up, but not recorded. On
  IIS, a request that a URL Rewrite rule sent to another path or query is not
  recorded. As a result, static assets that are only reachable through such a
  rewrite are no longer optimized in place; serve them under their own URL to
  keep that.
- **The HTML cache is marked experimental, and `DaemonHtmlCache report-only`
  does nothing without a library that can report.** The directive's help, the
  guide in `docs/html-cache-serve-variants.md` and the admin console's HTML
  cache panel say the HTML cache is experimental: its behaviour, counters and
  decision log may change between releases. `DaemonHtmlCache` stays `off` by
  default on Apache, nginx, IIS and Envoy. `report-only` reports only with an
  optimizer library that publishes the HTML store policy (C API 1.12 or
  later); without one it now does nothing at all: no per-request work, no
  counters and no warning (before, it counted each HTML response in
  `daemon_html_unavailable`). On Envoy, which has no HTML cache,
  `report-only` does nothing, and only `serve-variants` and
  `serve-cached-html` count `daemon_html_unavailable`. The serving modes are
  unchanged. The admin console's panel, when the HTML cache is off, suggests
  `DaemonHtmlCache report-only` as the first step.
- **Much lower disk write load on recent Linux kernels.** The shared cache
  volume was mapped with a huge-page hint, so on filesystems with large
  page-cache folios (xfs, and ext4 on recent kernels) every small cache
  update, such as a hit count, dirtied and wrote 2 MiB, and a low request rate
  could saturate a small disk. The hint is gone, and hit counts are no longer
  followed by an fsync of the whole volume every second. Cold reads now read
  only the pages they touch instead of the 2 MiB around them.
- **A request may enable core filters only, unless the operator allows
  more.** By default the PageSpeed query parameters, request headers and
  cookies of a request may still switch PageSpeed off or on where the
  configuration allows (`PageSpeed=off|on|noscript`), disable any filter
  (`PageSpeedFilters=-combine_css`) and enable filters of the
  `CoreFilters` set. A request to enable any other filter (for example
  `PageSpeedFilters=+debug`) or to set any other option (for example
  `PageSpeedJsInlineMaxBytes`, `PageSpeedEnrollExperiment`) is ignored:
  the parameter is still removed, the rest of the request applies, and the
  page is served normally instead of being refused. The new option
  `AllowAllRequestOptions on` (server, virtual host or directory scope;
  never settable from a request) restores the earlier behaviour. A request
  that carries the configured `RequestOptionOverride` token may still enable
  every filter and set every option, and option headers sent by the origin
  in its response are not limited.
- Apache: a request the server answers with a local error page
  (`ErrorDocument`) is left to Apache: the visitor gets the error page, not
  an optimized resource, in-place optimized content or proxied content. A
  request that a rewrite or an internal redirect sends to another file or
  server is served as Apache serves it, without in-place optimization.
- **`.pagespeed.` URLs longer than PageSpeed writes are no longer rebuilt.**
  PageSpeed never writes a rewritten URL whose path is longer than
  `MaxUrlSize` or whose last segment is longer than `MaxSegmentLength`. A
  requested URL over either limit now gets the usual not-found response, and
  the filters that turn rewritten URLs in a page back into their originals
  leave it as it is. Only the path is measured, so URLs written for a
  rewrite or shard domain are still served under a longer origin host name.
  A combined stylesheet or script that would be larger than the largest
  response the cache stores is no longer built, and the page keeps its
  separate links. In-place optimization is not affected.
- A conditional request for an optimized resource whose original response
  cannot be shared between visitors now gets a plain 304 with no caching
  headers, as an original sent with no-store already did.
- **WebP conversion has a 5 second timeout by default.** `WebpTimeoutMs`
  defaults to 5000 instead of no timeout, as `AvifTimeoutMs` already does. An
  image whose conversion takes longer is served in its own format.
- **In-place optimization: requests with an unusual `Host` header are now
  handled consistently.** With Apache `UseCanonicalName On`, in-place
  optimization applies to the `ServerName` only, not to a `ServerAlias`. A
  request with PageSpeed query parameters is still answered from the in-place
  entry of the URL without them, but no longer creates that entry: such a
  resource is optimized once its plain URL has been requested.
- nginx: the module answers its own URLs (optimized resources with
  `.pagespeed.` in the name, `MapProxyDomain` paths and cache purge
  requests) only for the request as the client sent it, not after nginx
  sends the request elsewhere with an internal redirect (`error_page`,
  `try_files`, `index`, a named location). Pages reached that way are still
  optimized. In a location configured `pagespeed off` or
  `pagespeed EnableRewriting off`, a request's `PageSpeed=on` (query
  parameter, header or cookie) no longer turns the module on. A request's
  `PageSpeed=unplugged` acts as `off`.
- On Apache, Envoy and IIS, a request's PageSpeed=on no longer enables the module
  where the configuration turns it off, matching nginx.
- Requests the module proxies for `MapProxyDomain` no longer pass on the
  visitor's client-address headers to the mapped origin, as they already do
  not pass on cookies and credentials. `X-Forwarded-Proto`,
  `X-Forwarded-Host` and `Via` are still passed on.
- When a filter removes or moves an element in text that is not well-formed
  HTML, an empty comment (`<!---->`) can now take the element's place.
- **In-place optimization no longer optimizes responses that set a cookie, and
  adds its shared-cache lifetime (`InPlaceSMaxAgeSec`) only to responses a
  shared cache may keep for other visitors.** A response with `Set-Cookie` is
  served as the origin sent it. The `s-maxage` is added only to a successful
  response that a shared cache may keep for other visitors under the origin's
  own caching headers. An optimized resource whose options came from request
  headers or cookies is served with `private` and no longer than the implicit
  cache lifetime. When the module proxies resources (for example through
  `MapProxyDomain`), a response that sets a cookie is fetched from the origin
  for every request. On nginx and Apache, a stylesheet, script or image that
  states no cache lifetime and is requested with a cookie is not optimized in
  place; give such resources a `max-age` or `Expires` to have them optimized
  for all visitors. The HTTP cache starts empty after the upgrade.

### Fixed

- **IIS no longer falls back to a time-based key for beacon nonces.** When the
  system random number generator is unavailable, nonce generation now fails
  closed instead of using a key derived from the clock.
- **`FetchWithGzip on` now works for compressed resources.** On ports that
  fetch with the libcurl-based fetcher (Apache, IIS, Envoy, and nginx when it
  uses that fetcher), a resource the origin served gzip- or deflate-compressed
  was decoded twice. Where the module itself needed the content, the fetch
  failed and the resource was not rewritten. Where the request accepted gzip,
  the fetch succeeded but handed on the decoded body still labelled as
  compressed, and that response could be stored in the cache, so clients that
  accept gzip could receive a body they cannot decode. This happened with
  per-virtual-host statistics on or off. The body is now decoded exactly once,
  and a request that accepts gzip gets the compressed bytes as the origin sent
  them.
- **A URL purge matches the URL however its host is spelled.** A purge of
  one URL, from the admin console or the PURGE method, now also purges the
  URL with its host in lowercase and a default port (`:80` for http, `:443`
  for https) removed, so purging `http://Example.com:80/page` also covers
  `http://example.com/page`. An already normal URL still takes one entry in
  the purge set.
- **The portable nginx module tarball names the right nginx.** Its README said
  the module was built for nginx 1.30.3 while the module is built for the
  nginx the release bundles (1.30.7 in 2.10.0). The README now names that
  version, and the release checks that the README, the module and the build
  agree on both architectures. The nginx.org install docs name 1.30.7 too.
- **The HTML cache (experimental) never stores or answers a script's request.** A request
  whose `X-Requested-With` contains `XMLHttpRequest` anywhere in its value
  (compared without regard to case, so also when repeated lines were joined
  into one value), or that carries
  a non-empty `X-MicrosoftAjax` or `X-Prototype-Version` header, is no longer
  stored by `DaemonHtmlCache serve-variants` on Apache and nginx. A page
  fragment an origin returns to such a request can therefore no longer be
  kept under the page's address or become the source of its Markdown copy.
  On Apache, nginx and IIS, such a request is also never answered with the
  Markdown copy; it goes to the origin. Another `X-Requested-With` value,
  such as the application name an Android WebView sends, is not affected.
  Each refusal is counted in `daemon_html_refused_request_header` at the
  store and, for a Markdown request, in
  `daemon_markdown_fallthrough_request_header` (with optimizer C API 1.15 also
  in `daemon_html_refused_request_header`) at the lookup. In
  `report-only` these requests are no longer evaluated: they are left out of
  `daemon_html_evaluated` and the report's refusal reasons, and count only in
  `daemon_html_refused_request_header`.
- **Quieter, more accurate log messages.** A slow file operation (over
  `SlowFileLatencyUs`) is now logged once, as a warning rather than an error,
  without the trailing newline that added an empty entry to the message
  history. `DaemonHtmlCache` no longer reports "serving is unavailable ()"
  with an empty reason. The per-request filter-setup and resource-fetch
  success lines are now debug output. On Apache, a request whose last path
  segment names an admin handler (`mod_pagespeed_statistics` and similar),
  on a path with no such handler configured or where the matching
  `*Domains` setting refuses access, is answered 404 instead of 403, as on
  nginx and IIS, without the "AH00132 ... (null)" error line.
- **Apache: module log lines reach the error log and the console again.** After
  Apache started or did a graceful restart, its children wrote mod_pagespeed
  warnings and other log lines raw to standard error: without a timestamp,
  ignoring `LogLevel`, and missing from the console's message history. They
  go through the Apache error log again. nginx and IIS were not affected.
- **Expected misses no longer look like errors in the log.** A request for a
  `.pagespeed.` URL whose original the origin answers 404 or 410 for (common
  for old URLs that crawlers keep requesting) no longer logs three warnings.
  It logs "serving 404: original of <url> no longer exists" at info, and on
  Apache the `resource_404_count` line, which keeps the exact request path,
  is logged at info too. Any other answer for the original still logs a
  warning: a different 4xx (such as 401, 403 or 429) with its status, and a
  failed fetch (a 5xx, a connection error, a timeout) as before. A
  cache-extended URL whose input already has a long lifetime logs "not
  cache-extended: already has a long lifetime" at info instead of a "failed
  while fetching" warning.
- **A fetch cancelled at shutdown is no longer logged as a failure.** When a
  server process exits while a background fetch is still queued or in flight,
  the log now says "Fetch cancelled: fetcher shutting down: <url>" at info,
  instead of a "Fetch failed (Operation was aborted by an application
  callback)" warning. These cancellations are now counted in
  `curl_fetch_cancel_count`.
- **An end tag inside a `<template>` no longer closes elements outside it.**
  A stray end tag in template content, such as a `</div>` with no open `<div>`
  inside the template, used to end the template and the outer element early
  in the parsed page, which filters then saw. Such a tag now stays inside the
  template, as browsers treat it. The HTML written out is unchanged.
- **Stylesheets inside `<template>` and declarative shadow DOM stay where they
  are.** `move_css_to_head` and `move_css_above_scripts` no longer move a
  `<style>` or `<link rel="stylesheet">` out of a `<template>` (including
  `<template shadowrootmode>`), and no longer use a `<script>` or `</head>`
  inside one as the place to move page styles to. `combine_css` does not
  combine a stylesheet inside a template with others, `prioritize_critical_css`
  leaves stylesheets inside templates alone, and `combine_heads` no longer
  merges a `<head>` found inside a template into the page's head. Styles
  outside templates are optimized as before. (#1013)
- **A stylesheet with a parent-scoped `@scope` rule keeps its place.** An
  `@scope { ... }` rule without a scope-start selector applies to the subtree
  of the parent element of its `<style>` or `<link>`. `move_css_to_head` and
  `move_css_above_scripts` leave such an inline `<style>` in place, `combine_css`
  no longer appends such a stylesheet to a combination that starts at another
  link, and `prioritize_critical_css` leaves such a stylesheet as it is. A
  linked stylesheet is still moved by `move_css_to_head`, whose decision is
  made before the stylesheet's content is known. (#1013)
- **`</template>` now closes a template from inside SVG or MathML HTML content.**
  When an HTML element was left open inside SVG `<foreignObject>` or a MathML
  text integration point within a `<template>`, the `</template>` end tag did
  not close the template, so the rest of the page was parsed as template
  content and filters skipped it. The template now ends at `</template>`, as
  browsers treat it. The HTML written out is unchanged.
- **Scripts, images and iframes inside `<template>` and declarative shadow DOM
  are left as they are.** `combine_javascript` no longer combines a script
  inside a `<template>` (including `<template shadowrootmode>`) with page
  scripts or across a template. `defer_javascript` no longer defers scripts or
  rewrites `onload` handlers inside templates. `lazyload_images` (in both
  modes), `dedup_inlined_images`, `defer_iframe` and `inline_preview_images`
  leave images and iframes inside templates untouched. None of these filters
  inserts its helper script inside a template any more: before, a helper
  placed in a plain template never ran, which could stop the feature from
  working for the whole page. Content outside templates is optimized as
  before. Scripts in a declarative shadow root run while the page is parsed,
  so with `defer_javascript` they now run before the page's deferred scripts;
  such a script must not depend on a deferred script. (#1014)
- **Lower memory use when checking very large inline styles for `@scope`.**
  The check that keeps a stylesheet with a parent-scoped `@scope` rule in
  place now uses at most 1 MiB, however large the style and however many
  comments it holds. A style that would need more is treated as having such
  a rule, so it stays where it is.
- **Filters that add content to the page's `<head>` or `<body>` no longer pick
  one inside a `<template>`.** `insert_dns_prefetch`, `insert_amp_link`, the
  noscript redirect handling (`handle_noscript_redirect` and the redirect
  `<noscript>` added for script-dependent filters) put their tags into the
  page's own `<head>` or `<body>`, not into a `<head>` or `<body>` inside a
  template (including `<template shadowrootmode>`), where they had no effect.
  An `amphtml` or canonical link inside a template no longer counts as the
  page's own. `critical_images_beacon` leaves images inside templates as they
  are and no longer inserts its script before such an image. The redirect
  added when a page exceeds the HTML size limit is placed after the template
  instead of inside it. (#1024)
- **An end tag omitted at end of input is written when content is added after it.**
  When a page ended inside an open element such as `<template>`, `<textarea>`,
  `<title>`, `<noscript>` or `<math>`, a script that a filter added at the end
  of `<body>` was written after it with no end tag in between, so browsers
  read the script as part of that element instead of running it. The missing end
  tags are now written before the added content. Pages that get nothing added
  after such an element are written out unchanged.
- **Table end tags now close the cell, row or table from inside SVG or
  MathML HTML content.** When an HTML element was left open inside SVG
  `<foreignObject>` or a MathML text integration point within a table cell,
  `</td>`, `</th>`, `</tr>`, `</tbody>`, `</thead>`, `</tfoot>`, `</caption>`
  and `</table>` did not close the cell, so the rest of the page was parsed
  as SVG or MathML content and a following `<template>` was not treated as a
  template. Browsers close the cell there; the parser now does too. The HTML
  written out is unchanged, apart from the spelling of the end tags that
  close: they are written from the start tag's name, as for every other end
  tag.
- **Table end tags and `</template>` inside `<noscript>`, `<noembed>`,
  `<noframes>` or `<plaintext>` are now kept as text.** Browsers parse the
  content of these elements as text, so such an end tag does not close a
  cell or template around them; the parser no longer does either. The
  handling of `</noscript>`, `</noembed>` and `</noframes>` is unchanged.
- **A `<base>` inside `<template>`, `<noscript>`, `<noembed>` or `<noframes>`,
  or after a `<plaintext>`, no longer sets the page's base URL.** Browsers
  ignore a `<base>` in a template's content, and a browser that runs scripts
  reads the content of `<noscript>`, `<noembed>` and `<noframes>` as text, as it
  does everything after a `<plaintext>` start tag. Relative URLs after such a
  `<base>` are now resolved against the page URL, as browsers do. Because a
  browser that runs no scripts may still use a `<base>` inside one of the last
  three (or after a `<plaintext>` inside a `<noscript>`), such a page is now
  handled as having a base URL that cannot be checked: relative URLs are left as
  written, URLs are not trimmed, and URLs in CSS in the page, and in CSS inlined
  into it, are written absolute.
- **`<template/>`, `<title/>`, `<script/>`, `<style/>`, `<textarea/>`,
  `<xmp/>`, `<iframe/>`, `<noscript/>`, `<noembed/>` and `<noframes/>` keep
  their content.** Browsers ignore the slash on these start tags, so the
  element stays open up to its end tag. The parser closed it at once and
  treated what followed as markup of the page; it now keeps it open, as
  browsers do. The slash is written back, so the HTML written out is
  unchanged, except that a space before `/>` is dropped and one is added
  after a last attribute that has no value or no quotes (`<template a/>` is
  written `<template a />`). In XHTML served as XML, and in SVG and MathML,
  the slash still closes the element. Other elements, such as `<div/>`, are
  unchanged.
- **A cell or row end tag in a template's content now closes the cell or row
  from inside SVG or MathML content.** Browsers create a `<td>`, `<th>` or
  `<tr>` directly in a template's content (or in rows and sections there) and
  close it on its end tag, as in a table. The parser kept that end tag as text,
  so what followed stayed SVG or MathML content and a later `</template>`
  could end the outer template. Under another element in a template, where
  browsers drop the cell, nothing changes.
- **End tags with attributes, and tag names with characters such as `&` or
  `.`, are read as browsers read them.** Browsers ignore attributes after an
  end tag's name (`</p class="x">` ends the paragraph), and a tag name runs to
  whitespace, `/` or `>` (a NUL byte is part of it). The parser read such an
  end tag, or a start tag such as `<a&`, as text and parsed what followed it
  as markup. The HTML written out is unchanged.
- **XHTML pages served as XML are parsed as XML on nginx, Envoy and other
  servers that rewrite through the proxy path.** Before, only Apache passed
  the response's content type to the parser, so elsewhere an XHTML page was
  parsed by HTML rules, where `<script src="a.js"/>` would take the rest of
  the page as script text.
- **`<![CDATA[` in HTML content is read as browsers read it.** Outside SVG and
  MathML content, and outside XML documents, browsers do not honor a CDATA
  section: `<![CDATA[` starts a comment-like run that ends at the first `>`,
  and what follows is markup. The parser read up to `]]>`; it now does as
  browsers do. CDATA in SVG, MathML and XML is unchanged, and the HTML written
  out is unchanged.
- **A block-level start tag now closes an open paragraph through inline
  elements, as browsers do.** In `<p><span><div>`, the parser kept the
  paragraph and the `<span>` open around the `<div>`, so a later `</span>`
  could close an element that browsers still have open, such as an
  `<svg>`, and what followed was parsed in the wrong context, where filters
  skipped it. The `<div>` (and the other block-level elements that close a
  paragraph) now closes the `<p>` and the inline elements inside it; their
  end tags later in the page are kept as text. A formatting element such as
  `<b>` or `<a>` in between, and `<table>` in quirks mode, keep the
  paragraph open as before; where browsers have closed that paragraph, a
  later `</p>` or block start tag no longer closes the elements opened
  after it. The HTML written out is unchanged.
- **HTML inside inline SVG and MathML is now read as browsers read it, or
  left as it is.** Inside the HTML part of an SVG or MathML element, such as
  `<foreignObject>`, a start tag written as `<div/>` or `<span/>` now leaves
  the element open, as browsers do (they ignore the slash on these
  elements), and the slash is written back. `<plaintext/>` stays open
  everywhere. While SVG or MathML content is open, the rest of the page is
  now served as it came in from markup that browsers may build a different
  structure from: an end tag that closes nothing, or that closes the SVG or
  MathML element through an HTML element's end tag; a start tag that
  browsers ignore or handle apart there, such as a nested `<button>`,
  `<form>` or `<table>`, or `<body>`; and an element closed by another
  tag where browsers keep it open or reopen it, such as `<b>` or `<q>` at a
  `<li>`.
  The same holds when a `<noscript>`, `<noembed>`, `<noframes>` or
  `<plaintext>` is open together with SVG or MathML. Well-formed inline
  SVG and MathML, and well-formed HTML inside `<foreignObject>`, are
  optimized as before; on pages without SVG or MathML only `<plaintext/>`
  changes.
- **Filters leave the content of `<noscript>`, `<noembed>` and `<noframes>`
  in place.** Browsers read that content as text (`<noscript>` when scripts
  are enabled). `combine_heads` no longer merges a `<head>` found there into
  the page head, `move_css_to_head` and `move_css_above_scripts` no longer
  move a `<style>` or stylesheet link out of a `<noembed>` or `<noframes>`
  (nor use a `</head>` or `<script>` inside one of the three as the place to
  move styles to), and `combine_css` and `combine_javascript` treat a
  stylesheet or script inside a `<noembed>` or `<noframes>` as a barrier, as
  they already did for `<noscript>`. Meta tags, resource URLs and inlined
  images inside a `<noembed>` or `<noframes>` likewise no longer set response
  headers (`convert_meta_tags`), feed DNS prefetch or preload hints, or serve
  as the source for deduplicated images. A page whose first lazy-loaded
  image sits inside a `<noembed>` or `<noframes>` no longer leaves its other
  images unloaded: `lazyload_images`, `inline_preview_images` and
  `defer_iframe` leave images and iframes there as they are and add their
  scripts outside, and `prioritize_critical_css` and its beacon skip
  stylesheets there, as they did for `<noscript>`. The critical images beacon,
  `prioritize_critical_images` and the redirect added when a page exceeds the
  HTML size limit likewise leave the content of all three elements alone, so
  critical image data is collected when the page's first image sits inside a
  `<noembed>` or `<noframes>`.
- **The parser now serves the rest of a page as received where it would
  read a `<noscript>`, `<noembed>` or `<noframes>` differently from
  browsers.** Browsers that run scripts end a `<noscript>` (and every
  browser ends a `<noembed>` or `<noframes>`) at the first matching end tag
  in its raw text. Where that end tag is not one the parser reads as such,
  or where the parser would end the element at a different end tag, the
  parser serves the rest of the page as received, from the markup that
  holds that end tag on, and treats the page's base URL as not known, as
  for a `<base>` inside a `<noscript>`. The same now holds for the rest of
  a page past the parse size limit or the nesting limit, unless the page's
  `<base>` comes before that point.
- **A `<style>` or an HTML comment inside a `<noscript>`, `<noembed>` or
  `<noframes>` is now left as written.** `rewrite_css` no longer minifies
  such a `<style>`, `outline_css` no longer moves it to an external file,
  and `remove_comments` no longer removes such a comment, as for scripts
  there. Images and links inside these elements are optimized as before.
- **A `<base>` that comes after a `<table>`, `<select>` or `<frameset>` in the
  page no longer sets the page's base URL; the base URL is treated as not
  known.** Browsers may move or drop a `<base>` after these tags, or close an
  element there that the parser keeps open, so which `<base>` they use is not
  certain. The same holds for a `<base>` followed by a `<frameset>`. Such a
  page is now handled like one with a `<base>` inside a `<noscript>`:
  relative URLs are left as written, URLs are not trimmed, URLs in CSS in the
  page are written absolute, and rule packs skip a page where such a `<base>`
  comes before the end of the head. A `<base>` that comes before any table or
  select is used as before, unless a `<frameset>` follows it.
- **The HTML cache (experimental): `report-only` now counts the same refusals
  serving would apply.** A page
  that repeats the value of a listed analytics cookie (such as `_ga`) was
  counted in `daemon_html_would_store`, in `report-only` and, although it was
  never stored, while serving too; in every mode it now counts in
  `daemon_html_refused` and `daemon_html_refused_cookie_echo` instead, also
  when the value comes late in a large page. A request the request policy
  refuses at the store, for example for a forwarding header such as
  `X-Forwarded-Host`, for its path or, while serving, for its credentials, now
  also counts once in `daemon_html_evaluated` and `daemon_html_refused`, as
  every other refusal does; a lookup's refusal still counts only in its
  reason's counter. The would-store numbers of `report-only` now match what
  serving keeps. The check of a page for listed cookie values now costs time
  in proportion to the page, whatever values a request sends; a request whose
  listed cookie values are more than 4 KiB long together (with their
  percent-decoded forms) is now treated as carrying a cookie outside the
  ignore list, as one with more than 32 such values already was.
- **Wildcard domain entries match on scheme, host and port only.** An entry
  with `*` or `?` in `Domain`, `MapRewriteDomain` or `MapOriginDomain`, such
  as `*.example.com`, `example.*` or `www.example.com*`, now matches a URL
  by its scheme, host and port alone; userinfo text (`user:password@` in
  front of the host) no longer takes part in the match. A `?` in the source
  domain of a mapping is now always a wildcard character, so
  `MapRewriteDomain http://a a?b.com` maps hosts such as `axb.com` to `a`.
- **An in-place optimized resource expires with the file it was made from.**
  After the origin replaces a stylesheet or script, the new file is optimized
  in its place once the old one has expired.
- **A stylesheet keeps its `@import` when the imported file cannot be
  flattened under load.** The file is flattened by a later request.
- **The inline preview of an image uses the image conversion limits.** The
  preview applies `AvifTimeoutMs`, `WebpTimeoutMs` and
  `ImageMaxAnimatedFrames` like the image itself, and is never an animated
  AVIF.

### Documentation

- **The savings statistics are documented.** `docs/operations-monitoring.md`
  has a new section that explains the two kinds of savings numbers: saved at
  rewrite time (`*_total_bytes_saved`, once per resource) and delivered
  (`*_served_*_bytes` and `ipro_daemon_served_*_bytes`, each time an optimized
  response is sent). It covers when the optimizer-cache figures are in sizes
  after compression, which requests and responses are not counted, that the
  counters start from zero at a restart and how the admin console shows that,
  the two settings statistics logging needs, and that the module's cache starts
  empty after upgrading.
- **An operator guide for the HTML cache (experimental).**
  `docs/html-cache-serve-variants.md` describes `report-only`, the first step
  (what it does and what it costs once turned on), and gives the opt-in steps for
  `DaemonHtmlCache serve-variants` (optimizer first,
  `report-only` before `serve-variants`), what is stored and served on Apache
  and nginx, the headers on the Markdown answer, purging, limits and the
  counters to watch.

### Upgrade Notes

- **The optimization cache starts empty after upgrading to this version.**
  Entries written by earlier versions are no longer used: every resource is
  fetched and optimized again once, the first time it is needed, and the old
  entries age out of the cache on their own. Expect more fetches from the
  origin and more optimization work for a while after the upgrade. Nothing
  needs to be done. The entries of the previous version are no longer used but
  keep occupying cache space, within the configured cache size limit, until
  normal eviction removes them; to get the space back at once, clear the
  PageSpeed cache directory while the server is stopped. Servers of this
  version and of an earlier one that share a cache no longer read each other's
  entries.
- **Servers that ran with `FetchWithGzip on`: do not reuse their cache after a
  rollback.** Earlier versions could store responses whose body was not
  compressed although they were labelled gzip (see the fix for
  `FetchWithGzip on`). This version does not read cache entries written by
  earlier versions, so nothing needs to be done when upgrading. If you go back
  to an earlier version, clear the PageSpeed cache first, because that version
  reads its old entries again.
- **IIS: the installer adds a second module entry, `PageSpeedFinalView`.** It
  loads the same `pagespeed_iis.dll` and only reads the response as IIS sends
  it; the HTML cache needs it to see headers that IIS adds after the module
  has run, such as `customHeaders`. The installer registers it as a global
  module and puts it first in `system.webServer/modules`; an upgrade and an
  uninstall handle both entries. If you register the module by hand, add it
  the same way, first in the list:
  `appcmd install module /name:PageSpeedFinalView /image:<path to pagespeed_iis.dll> /add:false`
  then
  `appcmd set config -section:system.webServer/modules "/+[@start,name='PageSpeedFinalView']" /commit:apphost`.
  A site that removes the entry from its module list keeps working; its HTML
  cache report then reads only the headers the module received, and the
  module logs that once.
- **IIS with Shared Configuration: upgrade every server together.** The
  installer writes the `PageSpeedFinalView` entry into `applicationHost.config`,
  so with a shared configuration every server sees it at once. A server still
  running an earlier version of the module loads that version for both
  entries and runs it twice per request. Upgrade all servers that share the
  configuration together, or take the servers not yet upgraded out of
  rotation until they are.
- **The cached HTML mode and the credentialed policy of the HTML cache
  (experimental) need optimizer C API 1.15.** With an older optimizer library neither `serve-variants` nor
  `serve-cached-html` stores or serves anything (see the entry on serving
  from the HTML cache), and `DaemonHtmlCacheCredentialed`,
  `DaemonHtmlCacheIgnoreCookies` and `DaemonHtmlCacheIgnoreCookie` have no
  effect. Upgrade the optimizer first, then the module.
- **What the cookie and credential policy of the HTML cache (experimental)
  changes for `serve-variants`.**
  With an optimizer library that publishes C API 1.15: a page the origin
  marks `public` is no longer stored for a request with a cookie outside the
  ignore list, and such a request no longer gets the Markdown copy, unless
  you set `DaemonHtmlCacheCredentialed explicit-public`. A request that
  carries only listed analytics cookies is now stored and answered without
  `public`. A page stored before the upgrade is not answered as Markdown
  until its next miss stores it again. Behind a TLS-terminating proxy, set
  `RespectXForwardedProto on` (Apache, nginx and IIS key the page on the
  forwarded scheme then), but only where every request reaches the server
  through that proxy and the proxy sets the header itself; otherwise the
  forwarded scheme differs from the one the server keys on, nothing is
  stored or answered on that virtual host or site, and the server logs one
  warning saying so. `report-only` applies the same request policy, so its
  numbers change with a 1.15 library too: a request that carries only
  listed analytics cookies counts as one that would be stored, and a request
  the policy refuses for a request header, its path or a mismatched
  `X-Forwarded-Proto` is no longer evaluated (it counts in
  `daemon_html_refused_request_header` or `daemon_html_refused_path`
  instead of `daemon_html_evaluated`). On IIS, URL Rewrite adds
  `X-Original-URL` to a rewritten request, holding the request target as the
  client sent it; such a request is stored and answered as before. A request
  whose `X-Original-URL` differs from its target (another path or query,
  another case or percent-encoding, a second value that differs) is neither
  stored nor answered, and the site logs one warning saying so. A
  `DaemonHtmlCacheIgnoreCookie` addition that is `*` alone, has fewer than 3
  characters before its `*`, or matches or covers a session cookie name
  fails the configuration on Apache and nginx (the
  configuration test included); on IIS it is written to the event log as
  an error, whatever `UseEventLog` says, and the site's HTML cache stores
  and answers nothing. A configuration test on a server without the
  optimizer library does not check the additions; the server then checks
  them when it starts with the library. If you roll the module back
  past this release, purge each site's HTML cache after the rollback.
- **Apache and IIS bind every stored page to its target.** On Apache, a
  deploy that changes the document root or the handler stores every page
  once more, and servers that share a cache volume with different document
  roots or handlers replace each other's pages.
- **Serving from the HTML cache (experimental) needs optimizer library C API 1.15 or later,
  on every server.** With an older library a vhost in `DaemonHtmlCache
  serve-variants` or `serve-cached-html` runs report-only on Apache, nginx
  and IIS alike: nothing is stored or served from the HTML cache, Markdown
  copies included, one warning names the library's version, and requests
  and responses are counted in `daemon_html_serve_unavailable`
  (`serve-variants`) or `daemon_html_serve_cached_html_unavailable`
  (`serve-cached-html`). Upgrade the optimizer first, then the module.
- **Some domain mappings are now refused.** `ShardDomain`, `MapProxyDomain`
  and the alternate origin domains of an `ExperimentSpec` refuse a source
  domain with a wildcard (`*` or `?`) in it. This changes behaviour for a
  `?` source domain whose text before the `?` names the target's own origin,
  such as `ShardDomain a a?b.com`: before, it was accepted and authorized
  without being mapped; other wildcarded source domains were already
  refused. A domain mapping whose source or target domain is not a valid
  URL, for example a host name with non-ASCII characters (write it in its
  `xn--` form) or a port above 65535, is refused as well. A refused mapping
  is logged and authorizes nothing; the other domains of the same directive
  are still mapped. Check the server log for "Cannot map" messages after
  upgrading.
- **A source domain that is not mapped is no longer authorized.** A source
  domain whose mapping fails on a shard or proxy conflict is no longer
  authorized; it is logged with a "conflicting" message rather than "Cannot
  map". A mapping that accepts none of its source domains no longer
  authorizes its target domain.
- **The HTML cache is experimental and off by default.** Set
  `DaemonHtmlCache report-only` first to see what could be cached. With an
  optimizer library that publishes the HTML store policy (C API 1.12 or
  later), `report-only` counts each HTML response the policy would store or
  refuse and writes a decision log under `LogDir`; without one it does
  nothing. An explicit `report-only` without such a library is now silent:
  it no longer counts `daemon_html_unavailable` or warns that `LogDir` is not
  set. It never stores or serves a page, never changes a response or its
  headers, and sends nothing to the optimizer worker. The serving modes
  (`serve-variants`, `serve-cached-html`) need a library with C API 1.15 or
  later. What `report-only` costs once you turn it on, on Apache, nginx and
  IIS with a 1.12 or later library (on Envoy it never reports):
  - For every request the module handles, images and stylesheets included:
    the request's `User-Agent` is classified against the built-in list of AI
    agent tokens and counted in `daemon_html_agent_class_*`; on nginx the main
    request's URL is parsed and its host checked; on Apache the
    handler, file, path info and query of the request are noted; on IIS
    the URL the request executes is read.
  - For each HTML response the module rewrites (a `200` with a body, not a
    `HEAD`): the request's facts and the response's header lines are copied
    (as the origin sent them and as the server sends them; on Apache also a
    baseline, and a small per-response object is allocated), up to the first
    64 KiB of the body is copied, and the library classifies the response.
    With C API 1.15 or later the request policy (credentials, request headers,
    path) is also evaluated and the body is scanned for the values of listed
    analytics cookies the request carries.
  - Where `LogDir` is set, a decision log is written to
    `<LogDir>/daemon-html/decisions-YYYY-MM-DD.jsonl`, at most 100 lines per
    second per server process and about 50 MB per day, and 14 days of files
    are kept (at most about 700 MB per `LogDir`); without `LogDir` a warning
    says the decision log is off. Setting the mode back to `off` stops new
    lines but leaves the existing day files in place. The daily cap is
    shared by every server process and virtual host that writes to that
    `LogDir`: a burst of traffic can reach it early, and the day's later
    decisions are then dropped (disk use stays bounded; the drops, like those
    over the per-second limit, count in `daemon_html_log_dropped`). Each line
    records the request's host and path (cut at the query string, fragment or
    `;` parameters, which are never written), so treat the log like an access
    log.
- **Restart fully after upgrading to get the lower disk write load.** After
  upgrading, stop the web server and the pagespeed-optimizer service, then
  start the optimizer and then the web server. A graceful reload is not
  enough. No cache action is needed on upgrade. For the lower disk write load
  to take full effect, clear the operating system's page cache or reboot after
  the restart.
- **Debug links and test setups that enable non-core filters per request
  need a setting.** If you use `?PageSpeedFilters=+debug` or enable other
  non-core filters or options from a URL, a header or a cookie, either
  configure a `RequestOptionOverride` token and add
  `PageSpeedRequestOptionOverride=<token>` to those requests (recommended
  on production sites), or set `AllowAllRequestOptions on` where requests
  should keep full control, for example on a test server
  (`ModPagespeedAllowAllRequestOptions on`, `pagespeed AllowAllRequestOptions
  on;`, `pagespeed AllowAllRequestOptions on` in IIS `pagespeed.config`, or
  `custom_options: {AllowAllRequestOptions: "on"}` in an Envoy virtual
  host). Without either, such requests are served with the configured
  filters.
- Apache: on a site that refuses or answers as not found requests for
  files that are not on disk before mod_pagespeed handles them, and that
  has a local `ErrorDocument` for that status, URLs of optimized resources
  (names containing `.pagespeed.`) and the module's own paths under those
  locations now get the error page instead of the optimized resource. To
  check, look for rules that return 403 or 404 for paths missing on disk,
  such as `RewriteCond %{REQUEST_FILENAME} !-f` with `[R=404]` or `[F]`, in
  places that also set a local `ErrorDocument`, and request a page's
  optimized resources after the upgrade. To fix, exempt those URLs from the
  rule, for example with `RewriteCond %{REQUEST_URI} !\.pagespeed\.`.
- If images need more than 5 seconds to convert to WebP, raise `WebpTimeoutMs`;
  a negative value turns the timeout off.
- nginx: on a site whose configuration answers requests before
  mod_pagespeed does and passes them on through an internal redirect (for
  example a `return` combined with `error_page ... = @name`), URLs of
  optimized resources (names containing `.pagespeed.`) and `MapProxyDomain`
  paths reached that way now get the server's own response instead of the
  module's. To check, look for `return` that applies to those
  URLs together with an `error_page` that sends them to another location,
  and request a page's optimized resources after the upgrade. To fix,
  exempt those URLs from the rule, for example with a
  `location ~ "\.pagespeed\."` that does not return.
- nginx: where a location that URLs of optimized resources fall under has
  `pagespeed off` and passes requests on to another location where the
  module is on (with `try_files`, or with `error_page` and a bare `=`),
  those URLs now get the other location's own response, so the pages lose
  their optimized stylesheets, scripts and images. To fix, use
  `pagespeed standby` instead of `pagespeed off` in the first location: it
  serves optimized resources and rewrites nothing.
- Apache: with `ModPagespeed off`, a request's `PageSpeed=on` no longer
  turns the module on. Sites that relied on this should use
  `ModPagespeed standby`.
- Envoy: on a virtual host with `enabled: false`, a request's
  `PageSpeed=on` no longer turns the module on. Sites that relied on this
  should use `custom_options: { EnableRewriting: "standby" }` instead.
- IIS: with `pagespeed off`, a request's `PageSpeed=on` no longer turns the
  module on. Sites that relied on this should use
  `pagespeed EnableRewriting standby`.
- Apache and IIS: where the configuration turns the module off, an
  application's own `PageSpeed: on` response header no longer turns it on,
  as on nginx. Use standby there too.
- Pages that use defer_javascript and are held in a downstream cache, such as a
  CDN or proxy cache, must be refreshed after the upgrade: until then their
  element onload handlers do not run.
- A client-address header added to the module's own fetches with
  `CustomFetchHeader` is now honoured by mod_remoteip (Apache) and realip
  (nginx) for those fetches, so access rules judge them by that address.
- If a front proxy on the same host passes the client address to this
  server, use a standard client-address header such as `X-Forwarded-For` or
  `X-Real-IP` for `RemoteIPHeader` (Apache) or `real_ip_header` (nginx).
- If you run mod_pagespeed with the pagespeed-optimizer worker, upgrade the
  worker to the release of the same version: it stores everything under new
  cache keys, so resources recorded by earlier versions are fetched again. No
  purge is needed.

### Known Issues

- nginx: with the realip module, set `set_real_ip_from` and
  `real_ip_header` at `http` or `server` level; the module takes the client
  address from the server-level realip configuration.

## [2.10.0] - 2026-11-23

### Security

- Security: fixed a cross-site scripting issue in HTML rewriting. Affected: 2.9.2 and
  earlier. Update recommended.
  Reported by Inanna (@inanna-malick).

### Added

- **New `pagespeed lint` checks an Apache configuration without starting Apache.**
  It reads a configuration file, the `Include` files it pulls in (`--root` sets
  their base directory) and any `.htaccess` files named with `--htaccess`. It
  reports unknown or misspelled directives, invalid values, wrong argument
  counts, unknown and deprecated filter names, retired options, and directives
  in places Apache or the module rejects, each with a rule id, file and line.
  It uses the module's own option parser and makes no network connections.
  Values are shown only for options known to be safe to print; all others
  appear as `<masked>`. Example: `pagespeed lint --root /etc/apache2 apache2.conf`.
  Output is JSON (schema `pagespeed-lint/1`) with `--json` or when piped. Exit
  status is 0 when clean, 1 when findings reach `--fail-on` (default `error`),
  2 for a usage or read error, 3 for an internal error. Download it from the
  release assets as `pagespeed-lint-<version>-linux-x86_64.tar.gz`,
  `-linux-aarch64.tar.gz` or the signed `-win-x64.zip`.

### Fixed

- **Apache no longer prints the deprecation warning for `ModPagespeedIncreaseSpeedTracking` twice.** The directive was registered twice; it is still accepted and ignored.
- Fixed: with the optimizer daemon serving in-place resources, a cross-origin
  CORS request (a web font, a `crossorigin` or module script, a `fetch()`) could
  be answered with a stored copy that had no `Access-Control-Allow-Origin`, so
  the browser blocked it when the origin sends that header only to requests
  carrying `Origin`. Such requests are now answered by the server itself, with
  its own CORS headers, and their responses are not stored as the copy other
  requests are served from. `InPlaceCorsGuard off` restores the old behaviour.
- Fixed: with the Web Bot Auth counter on, `nginx -t` no longer creates the
  counter file in the cache directory, and nginx started as root gives that
  file to the worker user (`user`), as it does the cache files, also when an
  earlier root start left a root-owned one behind.

### Removed

- Removed: the demo configuration and the Optimize for Bandwidth example page no longer
  enable or demonstrate the retired `in_place_optimize_for_browser` filter, which has no effect.

### Documentation

- IIS: the install guide now explains how the module works with IIS output-cache
  profiles. A profile without `location="Any"` or `location="Downstream"` makes IIS
  send `Cache-Control: no-cache` or `private`, so the stylesheets, scripts and images
  it covers are served unoptimized; the guide says how to set the profile so they are
  optimized in place.

## [2.9.2] - 2026-11-18

There is no module release 2.9.1; the module moves from 2.9.0 to 2.9.2 to
pair with pagespeed-optimizer 2.9.2.

### Security

- **The nginx we bundle is updated to 1.30.7, nginx's security release of
  2026-11-18, which fixes nine security issues in nginx: memory-safety issues
  (among them in HTTP/2, HTTP/3, the resolver and the mail proxy), two
  TLS-verification and access-restriction bypasses in the stream module, and a
  denial-of-service loop (CVE-2026-125283, CVE-2026-123007, CVE-2026-123633,
  CVE-2026-121810, CVE-2026-123634, CVE-2026-113425, CVE-2026-120967,
  CVE-2026-123640, CVE-2026-118899).** This covers the sidecar native pair;
  the portable `ngx_pagespeed` module tarballs are built against nginx 1.30.7.
  **Update recommended.** The per-distribution `nginx-module-pagespeed`
  packages build against the distribution's own nginx, which the
  distribution's security updates cover.

### Changed

- **The packages pair with `pagespeed-optimizer` 2.9.2.** Its container images
  bundle nginx 1.30.7 (see Security), and its images and ASP.NET Core package now
  include the console and workbench fix of `pagespeed-optimizer` 2.9.1.

## [2.9.0] - 2026-11-17

### Security

- **Fixed several cross-site scripting issues in how HTML, scripts and stylesheets are rewritten, including CSS inlining on HTML pages.** Affected: 2.8.2 and earlier. Update recommended.
- **Fixed shared-cache issues that could serve a response meant for one visitor to other visitors.** Affected: 2.8.2 and earlier. Update recommended.
- **Fixed issues that let one site's cached responses or restricted content be served on another site or to clients it was not meant for, in multi-site setups.** Affected: 2.8.2 and earlier. Update recommended.
- **Fixed memory-safety issues that page content could trigger while a page was being optimized.** Affected: 2.8.2 and earlier. Update recommended.
- **Fixed a response-framing issue that could affect proxies and caches in front of the server.** Affected: 2.8.2 and earlier. Update recommended.
- **Fixed a local privilege-escalation issue in cache file handling when the server is started as root.** Affected: 2.8.2 and earlier. Update recommended.
- **Fixed disclosure of visitor credentials to mapped hosts (MapProxyDomain) and of the option-override token to clients.** Affected: 2.8.2 and earlier. Update recommended.
- **Bounded the memory, CPU and connections that a single page or request can use, and hardened resource and beacon handling.** Affected: 2.8.2 and earlier. Update recommended.

Discovered by Anthropic's OSS Scanner, as vulnerabilities ANT-2026-3GXZ2FJ4, ANT-2026-5VWO29MF, ANT-2026-93QF8A08, ANT-2026-BUV08RGL, ANT-2026-CE1K91NK, ANT-2026-E36DA7HW, ANT-2026-EVRV1GOT, ANT-2026-GA2NW51K, ANT-2026-GCMBO647, ANT-2026-H715O8QA, ANT-2026-J4OONKYD, ANT-2026-JJRHGNWJ, ANT-2026-KFGRNMLQ, ANT-2026-L2JPNWZK, ANT-2026-LKCRXG9W, ANT-2026-N0QLFDLF, ANT-2026-OJ2VYK4V, ANT-2026-QUU5BK5O, ANT-2026-RIRYHATG, ANT-2026-W5KWJX8Y, ANT-2026-WBIXUP2I, ANT-2026-WCV97OJ0, ANT-2026-Y0MQRQHL, ANT-2026-YBMNZDA9, ANT-2026-YS3L5B90, ANT-2026-YVZP8N68, ANT-2026-Z97AV5ZJ, and ANT-2026-ZWGW37QM. We thank the scanner team for the reports.

We also thank Inanna Malick (@inanna-malick) for reporting an issue fixed in this release ([GHSA-r7cw-qqxf-xrf7](https://github.com/We-Amp/mod_pagespeed/security/advisories/GHSA-r7cw-qqxf-xrf7), fix [f778972](https://github.com/We-Amp/mod_pagespeed/commit/f7789722479614886b614791c53dc37dbaa97795)).

### Added

- **Sigstore signature and build provenance for every release.** `SHA256SUMS`
  now also has a keyless Sigstore signature (`SHA256SUMS.sigstore.json`), every
  module file has a build provenance attestation, and every module package has
  an SBOM attestation, verifiable with `cosign verify-blob` and
  `gh attestation verify`. The PGP signature (`SHA256SUMS.asc`) and the
  existing `sha256sum` and `gpg` checks work as before. `SECURITY.md` lists the
  commands.
- **`pagespeed-doctor` tells you whether mod_pagespeed works, and if not, why.** The Apache and nginx packages now install a read-only check, run as `sudo pagespeed-doctor`. It reports whether the module is loaded (and loaded once), whether the config test passes (naming a removed, misspelled or misplaced pagespeed option, with the closest valid name), whether the module answers and optimizes the test page (and the counter that explains it when it does not), whether the cache directory is writable by the web server user with no root-owned files, and whether the optimizer worker is reachable. `--json` gives the same result for scripts; the exit code is 0 for working, 1 for warnings, 2 for failures. It changes nothing, talks only to the local server, redacts option values that could hold secrets, and runs the config test only where it can keep it from writing to the cache directories.
- **A PNG photo that the photo check misses can now be served as lossy WebP (new option, off by default).** PNGs that are not detected as photographs are stored as lossless WebP, which for a smooth, photographic image the check calls graphics can be many times larger than a lossy file that looks the same (one 1200 px photo went from 776 KB to 27 KB). Set `PngLossyFallbackMaxSizePercent 20` (nginx: `pagespeed PngLossyFallbackMaxSizePercent 20;`) to try lossy WebP for such an opaque PNG and serve it when the lossy file is at most that percentage of the lossless one and no 32x32 tile of the decoded result falls below 29.5 dB PSNR against the original. Text, screenshots, charts and UI that happen to look noisy stay lossless: the trial only runs when the lossless WebP is at least 64 KiB and 250000 bytes per megapixel (`PngLossyFallbackMinBytesPerMegapixel`, 0 removes that gate), and not at all when the WebP quality is below 50, the image has transparency, or PNG-to-JPEG/WebP conversion is off. AVIF output for these images stays lossless. The option has directory scope, so `PngLossyFallbackMaxSizePercent 0` opts a location out. With the debug filter on, the page names why an image was or was not converted; the `image_png_lossy_fallback_attempted`, `image_png_lossy_fallback_adopted` and `image_png_lossy_fallback_rejected_quality` statistics count the trials.

### Changed

- **HTML past 64 MiB is served unoptimized.** On every port the first 64 MiB of an uncompressed page are optimized and the rest is passed through byte for byte. Compressed pages are still cut off where they inflate past 64 MiB.
- **Apache: an HTML response larger than 1 MiB is sent as it is optimized**, about 1 MiB at a time, rather than in one piece at the end. Its headers go out with the first piece, so it is sent chunked rather than with a Content-Length. Responses of up to 1 MiB are unchanged.
- **More than 64 KiB of whitespace before the root element ends the wait for AMP detection**, as comments and directives already do: the document is taken not to be AMP.
- **The diagnostics bundle on the Support page redacts more** before you copy
  or download it. It redacts more credential forms, including session ids,
  signatures and a password in an address without a user name, and it removes
  fragments and path parameters from addresses. With the configuration text
  added, it keeps only the values of options known to be safe to share (also
  in experiment settings), the domain mappings keep their shape with every
  domain and host replaced, the URL patterns in the cache invalidation,
  rejected request and caching wildcard sections are replaced, and a rejected
  request entry keeps only its header name. The configuration text now starts
  each experiment on a line of its own.
- **Resources proxied through MapProxyDomain are fetched from the mapped host with gzip or no compression.** A visitor whose browser also offers brotli or zstd receives the resource gzipped, or uncompressed when gzip is not offered.
- In-place optimization and proxying of mapped domains no longer cache the copy of a stylesheet, script or image served to a visitor when its response has a `Vary` on anything other than `Accept-Encoding` (for example `Vary: Accept`, `Vary: Origin` or `Vary: User-Agent`), whether or not `RespectVary` is on. Such resources get fewer cache hits and may no longer be optimized in place.
- In-place optimization and proxying of mapped domains share a response fetched for a visitor whose request carried a cookie only when the origin marks it shareable: a page or other non-static response needs `Cache-Control: public` or an `s-maxage` above zero, and a stylesheet, script or image needs a lifetime the origin stated (`max-age`, `s-maxage`, or `Expires` without `Cache-Control`). Entries stored by earlier versions on these paths are fetched again once after the upgrade.
- Responses whose caching headers state a lifetime the module cannot read now count as already expired. Readable lifetimes are honored as stated; when there are several, the shortest one applies.
- Assets served with an unrecognised Content-Type are no longer optimized.
- Scripts that contain non-ASCII bytes are combined only when the script and
  the page are UTF-8; pages served as `application/ce-html+xml` are rewritten
  as XHTML; URLs inside CSS comments are no longer rewritten; and scripts
  inside `<noscript>`, `<noembed>` and `<noframes>` are no longer inlined or
  minified.
- **A negative rewrite deadline no longer makes a resource request wait for ever.** With `RewriteDeadlinePerFlushMs` or `InPlaceRewriteDeadlineMs` below zero, a request for a rewritten resource that had to be rebuilt waited, without limit, for its turn in the background optimization queue, and could hold up a page behind image optimization for other pages. It now waits up to the new `NegativeDeadlineFetchWaitMs` option (1000 ms by default, never more than `FetcherTimeOutMs`; server or virtual-host configuration only), then serves the original resource, cacheable only privately and for at most 5 minutes, while the optimization finishes in the background. The same applies to the inputs of a combined stylesheet or combined script request: the combination is then made from the original input, and is cacheable only privately for at most 5 minutes; the optimization finishes in the background, so a later request is served the optimized file. Rewriting of HTML pages is unchanged.
- **A per-host purge from the admin console is refused when the purge set is full.** The console answers with an error; a purge from the global admin console clears the set.
- **Work limits set in .htaccess files, and in ExperimentSpec arms on all servers, are capped at the configured values.** CssParseMaxBytes, DebugOutputMaxBytes, MaxHtmlParseBytes and ImageResolutionLimitBytes can be lowered there but not raised above the virtual host's values (for an experiment arm, the values of the configuration it runs under). To raise them, change them in the server or virtual-host configuration.
- Resources the module fetches itself send the page's origin as the Referer instead of the visitor's Referer.
- With `resize_rendered_image_dimensions` enabled, an image is now resized to
  its rendered size only once several recent beacon results agree on that
  size, instead of following the last result. Resizing starts after a few
  page views rather than the first one, and sizes stored by an earlier
  version are collected again.
- With `UrlSigningKey` set, a request for an optimized (`.pagespeed.`) URL with an invalid or missing signature is now answered with 403 Forbidden. `AcceptInvalidSignatures` keeps its current behavior.
- **The nginx module package now recommends the matching optimizer.** The deb
  and rpm of `nginx-module-pagespeed` recommend `pagespeed-optimizer` at the
  same release, so a normal `apt install` or `dnf install` pulls the worker in.
  It stays optional: with `--no-install-recommends` or
  `--setopt=install_weak_deps=False` nginx runs with classic in-place
  optimization.
- **Stylesheets that contain a "<" are inlined on HTML pages only when the page's character set is known.** `inline_css`, `prioritize_critical_css` and `rewrite_css` handle such stylesheets (for example `@property` syntax descriptors from Tailwind CSS 4, or range media queries) on HTML pages that declare their charset as UTF-8, windows-125x or ISO-8859-x, in the response headers or in a meta tag near the start of the page, and only when the stylesheet is ASCII or valid UTF-8; other pages, and XHTML, keep such stylesheets as they are. A "<" in a CSS string or comment is written as the CSS escape `\3c `, which means the same; a script that reads such a string from a custom property sees the escape.

### Fixed

- nginx and Apache: idle CPU and thread count no longer grow with the number
  of server blocks or virtual hosts that use the optimizer. Server blocks and
  virtual hosts that name the same `DaemonSocketPath` and `DaemonVolumePath`
  now share one connection to the optimizer's cache, so an nginx worker or an
  Apache child process runs one set of background threads per cache volume
  instead of one per server block or virtual host (#627).
- **A failed response-header serialization no longer stores a silent,
  headerless value.** When response headers could not be serialized into
  the shared HTTP value, the empty result could read back as a valid
  response with no headers; the value is now dropped, so the lookup
  fails and the content is fetched again.
- **nginx now accepts deprecated option names with a warning, as Apache does,
  instead of refusing to start.** A configuration that still names a removed
  option, such as `pagespeed FileCacheInodeLimit` or
  `pagespeed FileCacheCleanIntervalMs`, used to fail `nginx -t` after an
  upgrade. Such names are now ignored, and the configuration test logs one
  warning per name saying it is deprecated and has no effect. A deprecated
  name is accepted only where the option itself was valid, so a server-level
  name inside a `location` block is still refused, as in Apache. Names that
  were never options still fail the configuration test.
- Stylesheets served in place of an optimized version, when the optimization could not be done, now always carry a Content-Encoding and Content-Length that match the body sent.
- Cache-extended stylesheets and scripts no longer wait for image optimization
  to finish. Before, a page with many images to optimize could hold back its
  render-blocking stylesheets and scripts for seconds on the first visits;
  they are now served right away.
- An idle cache no longer wakes up about 20 times a second.
- **Envoy and IIS now say when a configured option name is deprecated.** A
  configuration that still names a removed option, such as
  `pagespeed FileCacheInodeLimit`, was already accepted on these ports but
  produced a generic "unknown option" warning. It now logs the same message as
  nginx: the option is deprecated, has no effect, and should be
  removed from the configuration. Names that were never options still warn as
  before.
- **Combined stylesheets and scripts no longer answer 404 when an input is
  briefly unavailable.** Before, once a combined CSS or JavaScript file was
  no longer cached and one of its inputs could not be fetched at that moment,
  the combined URL answered 404 and the page lost all of its styling or
  scripts. The combined URL is now served with the inputs that can be fetched,
  with a short private lifetime, and is complete again once the missing input
  is back.
- **Proxied resources no longer answer 404 after cache loss when a
  `LoadFromFile` prefix overlaps a `MapProxyDomain` path.** A resource under
  a proxied path is now rebuilt from the proxied origin instead of being read
  from a local file that does not exist.
- **A `LoadFromFile` rule written for a `MapProxyDomain` origin now also
  applies when a proxied resource is rebuilt after cache loss.** Previously
  the rule applied while the HTML was rewritten but not on rebuild, so the
  rebuild fetched the origin over the network instead of reading the file.
- **In-place optimization no longer serves a script, stylesheet, image or font
  without the CORS headers a cross-origin request needs.** A request that
  carries `Origin` (a `crossorigin` or module script, a web font, a `fetch()`)
  is given an in-place copy only when the copy's own
  `Access-Control-Allow-Origin` is `*` or names that origin (for a request
  sent with cookies or credentials, only when it names that origin and the
  copy allows credentials, as browsers require). Otherwise the
  server answers it directly, or, when proxying, the resource is fetched for
  that visitor and not stored for others. Responses whose
  `Access-Control-Allow-Origin` names one origin, or that carry `Vary: Origin`,
  are no longer optimized or recorded in place. Origins that send
  `Access-Control-Allow-Origin: *` keep full optimization. The new
  `InPlaceCorsGuard` option (on by default) turns this off, and the
  `in_place_cors_declined` statistic counts the requests it passed on.
- **Combined scripts keep running when an input is served unoptimized.** A
  combined JavaScript file declares each script under a name the page then
  evaluates. When a script inside the combination was itself a minified
  script (as in pages rewritten by older versions) and could only be served
  unminified, or had changed since the page was rewritten, the combined file
  declared it under another name and the page's scripts failed with a
  `ReferenceError`. The combined file now always uses the name the page
  expects.
- **Image sprites no longer answer 404 when an image is briefly unavailable.**
  Before, once a sprite was no longer cached and one of its images could not
  be fetched at that moment, the sprite URL answered 404. The sprite URL is
  now answered with a transparent image, so the page shows nothing in those
  places instead of the wrong image, with a short private lifetime. The full
  sprite is served again once the image is back.
- CSS minification no longer rewrites `flex: 1 0px` to `flex: 1 0`, which
  changed the shrink factor and the flex basis. Zero units are now kept
  inside the `flex` shorthand.
- The message that explains why a script was not combined now always stays on one line.
- A start or config test as root no longer leaves a cache file the workers
  cannot use: nginx and Apache started as root create the cache files for
  the worker user (`user` in nginx, `User`/`Group` in Apache), also after an
  earlier start as root. A cache path that cannot be used as configured is
  reported.

### Upgrade Notes

- After upgrading, optimized resources are recomputed once: each stylesheet,
  script and image is optimized again the first time it is requested, so
  expect extra CPU use, and some responses served as the original, until that
  completes. Origin files still fresh in the HTTP cache are not fetched again.
- **With `MapProxyDomain`, a resource under a proxied path is now fetched from
  the proxied origin, or through a `LoadFromFile` rule written for that
  origin, even when a `LoadFromFile` rule also covers the proxy path itself.**
  This applies when a resource is created as a rewrite input, for example when
  a rewritten resource is rebuilt after cache loss. During HTML rewriting the
  input is the origin URL, so rewritten URLs do not change. If you mirrored
  proxied files under the document root to avoid origin fetches, those files
  are no longer read, and you will see more origin fetches in that setup
  unless you add a `LoadFromFile` rule for the origin.
- **With `MapProxyDomain`, a `LoadFromFile` rule for the proxied origin now
  also takes effect when a rewritten resource is rebuilt.** If you have such a
  rule, rebuilt resources are read from the mapped files instead of being
  fetched from the origin, which matches how they are read during HTML
  rewriting. A `LoadFromFile` rule that covers only the proxy path itself is
  still ignored for proxied resources.
- **Negative rewrite deadlines now mean "wait up to a bound, then serve the original".** If you set `RewriteDeadlinePerFlushMs` or `InPlaceRewriteDeadlineMs` below zero to wait for optimization, requests for rewritten resources (`.pagespeed.` URLs and in-place resources) now wait up to `NegativeDeadlineFetchWaitMs` (new; 1000 ms by default, at most `FetcherTimeOutMs`, server or virtual-host configuration only) and then serve the original, with `Cache-Control: private` and a lifetime of at most 5 minutes, instead of waiting indefinitely. The same holds for the inputs of a combined stylesheet or script request. To wait longer, raise `NegativeDeadlineFetchWaitMs` (at most `FetcherTimeOutMs`). Rewriting of HTML pages still waits as before.
- **An ExperimentSpec in the main configuration that sets options above directory scope now fails at load.** Set such options outside the ExperimentSpec.
- **Apache: .htaccess files with MapOriginDomain, MapProxyDomain or CustomFetchHeader now give a 500 error.** Move these directives to the server or virtual-host configuration.
- **An ExperimentSpec that sets an alternate origin domain is now refused in
  .htaccess files (500 error) and in remote configuration.** Set it in the
  server or virtual-host configuration.
- **MapProxyDomain fetches no longer forward visitor cookies or credentials.**
  A site whose mapped host relies on receiving them needs to change its setup.
- **Choose a new RequestOptionOverride token after upgrading** if you set one.
  On IIS, do not send the token in a response header: IIS does not read it
  from responses, and web.config customHeaders send it to every client.

## [2.8.2] - 2026-11-13

### Added

- **Inspect a URL in the admin console.** Paste a URL on Overview or URLs to
  see what the module holds for it, the usual reasons it is not optimized with
  a documentation link each, and, on the whole-server console, the optimizer's
  record including any cooldown. A per-host console links to the same URL on
  the whole-server console. Each URL in Logs has an "inspect" link, and Logs
  can be filtered by URL.
- **Findings come with the setting to paste.** A finding whose fix is a
  configuration setting shows it for Apache, nginx or IIS, with a copy button.
  The tab follows the web server named in the response's Server header and
  remembers your choice.
- **URL detail opens with a verdict.** One line says whether the URL is
  optimized, not optimized yet, in cooldown or unknown, and says why when it
  cannot tell. A "Back to …" link returns to the list, log filter or page you
  came from.
- **The admin console Configuration page can be searched and compared.** A
  filter box narrows the text to matching lines and says how many match, Copy
  copies the whole text, and lines that differ between the server's
  configuration and the one in effect for this request are marked "differs".
  When the text has its usual shape, filters show as a list and options as a
  table; any other text is still shown and searched line by line.
- **The Support page always shows a diagnostics bundle you can copy or
  download.** It holds what support needs to act: the console's scope, start
  times, findings, the optimizer's checks, a dozen key counters, the cache and
  purge summary, up to 50 recent warnings and errors from the log, the browser
  and the detected server, and it ends with a list of what was left out. By
  default query strings are removed, and public client addresses in the log
  lines are masked. Cookie and authorization header values, bearer tokens and
  passwords inside addresses are replaced. The configuration text is included
  only when you turn it on, with the values of secret-looking options
  replaced. Review the bundle before you share it.
- **The Overview says what changed since your last visit**, for example that
  the web server restarted or reloaded, the configuration changed, or the
  module or optimizer version changed. The record is kept only in your
  browser; a first visit, or a visit where nothing changed, shows nothing.
- **Savings explains why some content was not optimized.** A "Not optimized,
  by reason" list names each reason the module counted, such as hosts it is
  not authorized to rewrite, resources whose caching headers make them unsafe
  to optimize, CSS or JavaScript the parser or minifier could not process, and
  image work dropped under load, with a fix for each. Image work dropped under
  load is also an Overview finding while it keeps happening.

### Changed

- **Admin console dark mode has depth.** The page, sidebar, cards and table
  rows are now separate shades, so cards and row dividers stay visible.
- **The admin console stays usable in Windows high-contrast mode.** The current
  page, the selected tab and pressed toggles keep a visible highlight under
  forced colours.
- **The admin console Overview answers first.** It opens with one sentence that
  says whether the console is working, with the main figure and the time it
  covers, followed by a row of headline tiles: savings from rewriting, savings
  by the optimizer's cache, resource fetch failures and the optimizer's state.
  When a finding needs action, the findings count carries a Warning or Error
  badge and links to the findings. A fresh install lists next steps instead of
  empty figures.
- **Each cause is listed once.** A log warning that already has its own finding
  is no longer repeated under "Warnings in the log", and quoted log text is
  folded under the written cause.
- **Savings reads at a glance.** The split bars show three named shares with a
  legend, the per-host breakdown has its own card, the columns stay balanced,
  and while the optimizer is still warming up the page says it is too early
  for a percentage instead of showing a dash.
- **One vocabulary across the admin console.** Each figure has one name on
  every page ("Saved by rewriting", "Saved by the optimizer's cache", "Served
  optimized"), the host control is called "Host filter", Logs moved to the top
  of the menu, health checks have plain names, and an optimizer that does not
  answer is described the same way everywhere. The About page maps the old
  console's page names to the new ones.
- **Admin console pages share one look.** Tables, cards, badges, notes and
  headings are styled the same on every page, and body text is a steady
  14 px.
- **The admin console top bar shows connection and scope.** A pill reads
  "Connected" or "Reconnecting…", a chip names the scope (whole server or the
  host), and with no optimizer configured its menu group is muted and marked
  "not configured".
- **The auto-refresh control says whether it is on or off**, a pause is
  remembered across reloads, and a refresh you ask for reports whether it
  worked: "Refreshed", "Partly refreshed", "Server busy" or "Refresh failed".
- **The admin console Statistics page groups counters by what they measure.**
  Before, counters were grouped by the first word of their name, which gave
  dozens of small groups such as "Not", "In", "Show" and "Num". Now there are
  about twenty named groups, most useful first: page rewriting, in-place
  optimization, the optimizer's serving and HTML cache, rule packs, each cache
  backend, origin fetches, images, CSS, JavaScript, purges and the server
  process. Counters a newer module adds before the console knows them are
  listed last, under "Other". Screen readers announce each group's size as a
  number of counters.
- **Every counter on the Statistics page has its own description**, including
  the rule pack counters, the per-page rewrite limits, each reason the HTML
  cache report gives for not storing a page, and the CSS parse size limit.
- **Admin console charts use their own palette and a second channel.** Series
  no longer borrow the status colours; a second series is dashed, so the two
  can be told apart without colour, the grid is fainter than the data, and the
  latest value is shown as a figure in the card header. Charts redraw when you
  switch between light and dark or turn on forced colours, where they use the
  system colours.
- **Keyboard shortcuts in the admin console can be turned off**, from the
  shortcuts dialog; the choice is remembered in the browser. The dialog lists
  only the pages the open console has, and `g p` opens Rule packs. A focused
  checkbox or radio button no longer pauses the shortcuts; text fields,
  drop-down lists and editable text still do.

### Fixed

- **The admin console no longer looks healthy while the server is down.** When
  the module stops answering, Overview says "Status unknown" with the time of
  the last answer instead of a green verdict, and the optimizer's state is
  marked "last known". The "updated N s ago" stamp now counts up on every page
  and says "refresh overdue" once three refreshes have been missed.
- **A page that fails to load explains why.** Instead of a raw message such as
  "HTTP 404: Unknown admin page", the console names what could not be read, the
  likely cause (no answer, not available on this server, sign-in or address
  restriction, server or proxy error), a docs link and a "Try again" button.
  The original message stays available under "Technical details".
- **Optimizer status and Overview agree.** Without an optimizer configured the
  page shows one explanation with a docs link instead of "Optimizer unreachable"
  above empty sections, and an optimizer that is running but did not answer one
  refresh is no longer reported as stopped.
- **Admin console view controls no longer reload the page.** Changing the Logs
  source or "Group repeats", or the Rule packs log selection, keeps the filter
  text, chosen levels, expanded rows, scroll position and keyboard focus, and
  no longer adds a Back step per change.
- **The admin console menu at phone width and high zoom behaves like a drawer.**
  When closed it is out of the tab order; when open, focus moves into it, the
  page behind cannot be reached, Escape closes it and focus returns to the
  menu button.
- **Rule packs no longer shows one pack selected while the table still shows
  another** after a failed read; a note names both until the read succeeds.
- **Every admin console control shows where the keyboard is.** Text fields,
  selects, tabs and menu links draw a complete focus ring, also in Windows
  high-contrast mode, where the current page, selected tab and chart bars now
  stay visible. At 320 px wide (400% zoom) the pages no longer scroll sideways.
- **Admin console screen-reader support.** Filter result counts are announced
  after typing stops, table headers carry their scope and row headers name the
  row, the Savings tables are named, and small controls meet the 24 px target
  size.
- **A paused admin console no longer claims to be connected.** With
  auto-refresh off the top bar reads "Paused", after turning it back on it
  reads "Checking…" until the server answers, and the outage banner says how
  to try again instead of promising automatic retries.
- **The admin console fits a wider system font.** The top bar, the Overview
  and Savings tables and the Savings legend keep their layout when the
  operating system's interface font is wider than usual.
- **Savings no longer shows a negative "Not yet attributed" amount.** When the
  responses the optimizer's split does not cover came out larger than their
  originals, the remainder read as a small negative number such as −29 B. It
  now shows 0 B, and says how much larger the rest came out when the
  difference is more than 1% of the original bytes.
- **Critical CSS is now inlined for HTML pages whose stylesheet contains a
  "<".** On HTML pages, a stylesheet with `@property` syntax descriptors such
  as `"<length>"` (Tailwind CSS 4 emits these) or range media queries such as
  `@media (width < 600px)` was never inlined by `prioritize_critical_css` or
  `inline_css`, and an inline `<style>` with such rules was not minified. A
  stylesheet that could end the inline `<style>` element early is still kept
  external, and the debug message says why. XHTML pages keep the previous
  behaviour. Affected: 2.8.1 and earlier.

## [2.8.1] - 2026-11-09

### Fixed

- **After a cache flush through `cache.flush`, every server process serves the
  flushed state.** A server process could keep serving cache entries from before the
  flush, so a page could switch between results (for example between deferred and
  render-blocking stylesheets) depending on which process served it. Affected: 2.8.0
  and earlier.
- The console's cache URL detail page shows each URL's variants and previews again.
  Affected: 2.8.0.
- CSS rewriting no longer breaks rules for class and id names that start with a
  digit, such as Tailwind's `2xl:` responsive utilities. Before, browsers ignored those
  rules. Affected: 2.8.0 and earlier.
- IIS: visitors could sometimes get a page without optimization from IIS's response
  caches. Those pages are now optimized.
- IIS: requests that arrive over IPv6 with an IPv6 address as the host (for example
  `http://[::1]/`) on the default ports are now optimized. Before, they were served
  without optimization and the admin pages answered 404.
- IIS: `pagespeed RemoteConfigurationUrl <url>` in `pagespeed.config` now takes
  effect. See Upgrade Notes.
- **The ASP.NET Core sidecar starts on Debian 13 and Ubuntu 26.04.** The nginx
  bundled with `WeAmp.PageSpeed.Sidecar.NativeAssets.Linux` needed `libpcre.so.3`,
  which those releases no longer ship. The bundled nginx now carries PCRE2 10.49
  statically linked and needs no PCRE library on the host, so the `libpcre3`
  prerequisite is gone. Tested on Debian 11, 12 and 13 and Ubuntu 26.04.

### Changed

- IIS: `UsePerVHostStatistics` and `CreateSharedMemoryMetadataCache` are not
  supported on IIS. Setting either now logs a warning at configuration load that it
  has no effect, instead of being accepted silently. Invalid values are still
  rejected.

### Upgrade Notes

- **IIS: check `pagespeed.config` for a `pagespeed RemoteConfigurationUrl` line
  before you upgrade.** 2.8.0 and earlier ignored that line silently; only the form
  without the `pagespeed` prefix worked. From 2.8.1 the module fetches and applies
  the remote configuration it names. Requests may wait up to
  `RemoteConfigurationTimeoutMs` (1 second by default) while it is fetched or
  refreshed, and when a fetch fails the module uses the local configuration, or the
  last good remote copy. Remove the line if you do not want remote configuration.
- Install the module and `pagespeed-optimizer` 2.8.1 together. The admin console's
  list of a URL's variants needs both at 2.8.1.
- The cache is kept across the upgrade.

## [2.8.0] - 2026-11-05

### Security

Discovered by Anthropic's OSS Scanner, as vulnerabilities ANT-2026-0S05PU3F, ANT-2026-14RH9A6G, ANT-2026-1KNB25NP, ANT-2026-1UEL65XQ, ANT-2026-2ENVI6Y8, ANT-2026-2UMXI0CU, ANT-2026-3V8TBV0M, ANT-2026-4DHCDTO1, ANT-2026-63KEF12V, ANT-2026-7WDBOHQE, ANT-2026-8TUUI9SP, ANT-2026-ADRH50SF, ANT-2026-ANJU0AJJ, ANT-2026-AXLAULVI, ANT-2026-CXXZERMM, ANT-2026-E0YS05DA, ANT-2026-F9XA9QZT, ANT-2026-GBL6KS5Z, ANT-2026-GHH8ZRZQ, ANT-2026-GT69ZXBA, ANT-2026-GYB0WEBP, ANT-2026-I04H8ECV, ANT-2026-I99F82VL, ANT-2026-J9104QFK, ANT-2026-JS5S4FY8, ANT-2026-K4FEBWLL, ANT-2026-LUNJX7VG, ANT-2026-MOQVERBF, ANT-2026-N3ZEFVHQ, ANT-2026-NUYS6G5X, ANT-2026-O4L9FD3Y, ANT-2026-O9ZNTSJO, ANT-2026-OF3Q0VK8, ANT-2026-PAJ6XTED, ANT-2026-PQ4KEW95, ANT-2026-Q62IVSHN, ANT-2026-R5383I2X, ANT-2026-RIRYHATG, ANT-2026-SG3VWBO8, ANT-2026-SQJKH8Z4, ANT-2026-UWLNI6WG, ANT-2026-VIQSI8GY, ANT-2026-WOVG5M0P, ANT-2026-WT6VHC24, ANT-2026-XICYWB0G, ANT-2026-XSFSLU2S, ANT-2026-XTE7D2BW, ANT-2026-Y5L4AS94, ANT-2026-ZAY791Q4, and ANT-2026-ZUI2KO6Y. We thank the scanner team for the reports.

- Reduced the memory that Apache takes to optimize a single large uncompressed HTML page. Affected: 2.7.0 and earlier. Update recommended for Apache sites.
- Hardened Apache in-place optimization so that an incomplete response is no longer stored or served as a complete resource. Affected: 2.7.0 and earlier. Update recommended for Apache sites.
- Corrected the caching of flattened stylesheet imports so that imports with different media lists no longer share a result. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Corrected the rewriting of imported stylesheets so that one stylesheet's optimized result no longer picks up another's image URLs. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Bounded the memory used for media lists on stylesheet rules and imports; stylesheets over the bound are served unmodified. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Bounded the work and memory of stylesheet import flattening; stylesheets over the bounds are left unflattened. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Bounded the memory used to collect preload hints for a stylesheet's imports and fonts; hints beyond the bound are no longer collected. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened CSS rewriting so that the memory one stylesheet can take from a server worker is bounded; a new directive sets the size the rewriter parses (2 MiB by default), and larger stylesheets are served unmodified. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened debug mode: the debug output written into one page is now bounded by a new directive. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened the access rules for files loaded directly from disk, and the handling of user-supplied files. Affected: 2.7.0 and earlier. Update recommended for sites that use LoadFromFile settings or serve user-supplied files.
- Hardened filter configuration so that filters the configuration forbids stay off. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- IIS: hardened request handling so that a client refused by an IIS access rule can no longer receive optimized or cached content for the URL it was refused. Affected: 2.7.0 and earlier. Update recommended for IIS sites that restrict access with IIS rules.
- Hardened request handling on IIS so that the module's own fetches no longer let a remote client obtain an optimized copy of a resource that IP and Domain Restrictions limit to local clients. Affected: 2.7.0 and earlier. Update recommended for IIS sites.
- Hardened request handling on IIS so that a request can no longer stop the worker process. Affected: 2.7.0 and earlier. Update recommended for IIS sites.
- Hardened optimized image and stylesheet URLs so that the options they carry can no longer change the limits the server applies. Affected: 2.7.0 and earlier. Update recommended for sites that set `AddOptionsToUrls on`.
- Hardened JPEG recompression so that a JPEG that cannot be recompressed no longer leaks worker memory. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened JPEG decoding so that the work spent on a single image is bounded. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened request-supplied options so that a request can no longer raise the inline and flatten size thresholds above the configured values, which reduces how much a single response can inline. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened image inlining so that the image bytes inlined into one page or stylesheet are bounded by a configurable budget, which reduces how much memory a single response can use. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened image handling so that a crafted image can no longer stop a server worker or exhaust its memory. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened the handling of compressed responses so that the memory a small compressed response can cost a server worker is bounded. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Apache: a small origin response can no longer stop a child process. Affected: 2.7.0 and earlier. Update recommended for Apache sites.
- nginx: hardened the handling of origin response headers, so that a response can no longer stop a worker or expose worker memory to clients. Affected: 2.7.0 and earlier. Update recommended for nginx sites.
- Reduced the memory and CPU that a single HTML page can take from a server worker while it is optimized. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Fixed several cases where crafted site content could stop a server worker or exhaust its memory. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Reduced the cases in which inline script minification could change how a browser reads the page around a script. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened stylesheet handling so that inline styles, inlined stylesheets and critical-CSS summaries are no longer written into a page when they contain characters that a browser could read as markup. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened the outline filters so that they respect a page's Content-Security-Policy for scripts and styles. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened the decoding of rewritten resource URLs so that only names on the URL's own origin are decoded. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Reduced differences between the HTML parser and browsers in where some elements end. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Reduced the memory a single view of a crafted page can take from a server worker, which could stop the worker. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Fixed a case in which a page could stop a server worker. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened request handling on nginx and Apache so that the module's own fetches no longer let a remote client obtain an optimized copy of a resource that the server restricts to local clients. Affected: 2.7.0 and earlier. Update recommended for nginx and Apache sites.
- Hardened the separation between sites served by one nginx or Apache server, reducing the ways a request to one site could read or replace optimized resources cached for another. Affected: 2.7.0 and earlier. Update recommended for nginx and Apache servers that host more than one site.
- With in-place optimization handed to the optimizer worker, the module now keeps the worker's cached resources apart per site, so a request admitted by one server block, virtual host or IIS site can no longer be answered with, or replace, a resource cached for another site on the same worker. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened image spriting so that a request for a sprite of many images can no longer occupy a server worker for a disproportionate time. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Optimized resources and pages are now built only from content the server serves to any client, so content restricted to some clients can no longer appear in optimized output for others. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened stylesheet import flattening so that its work stays proportional to the stylesheet and its cached results match each importing page. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened optimized stylesheets and resources so that requests for optimized URLs can no longer change how other pages reference them. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened HTML parsing so that inline SVG and MathML are read as browsers read them, and optimizations no longer treat their content as page styles or scripts. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened in-place optimization on Apache and IIS so that a response is stored and served only under the path the server itself routes the request to. Affected: 2.7.0 and earlier. Update recommended for Apache and IIS sites.
- Responses an origin marks as private or not storable are no longer kept in the shared cache when a server directive rewrites their caching headers for browsers. Affected: 2.7.0 and earlier. Update recommended for nginx and Apache sites.
- Bounded the memory and work a single page can cause while it is optimized. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.
- Hardened image resizing so that the work spent reading image dimensions from a page is bounded like stylesheet parsing. Affected: 2.7.0 and earlier. Update recommended for nginx, Apache and IIS sites.

### Added

- **New directive `CssParseMaxBytes`, default 2097152 (2 MiB).** Every filter that parses a stylesheet as a root leaves one larger than this unmodified: an external stylesheet, one inlined in the page, and the top-level stylesheet of an import flattening alike. It is not parsed, rewritten, flattened, combined, summarized for critical CSS or scanned for fonts, and its imports are not fetched; the `css_filter_parse_max_bytes_exceeded` statistic counts these. The `style` attribute of an image is covered too: one longer than this is not read for the image's dimensions, so the image is not resized from it, and the statistic counts it when images are resized. Parsing costs memory many times a stylesheet's size, so an operator who sets a larger value, or zero or less for no limit, accepts that memory cost in every server worker. It is set in the server or directory configuration, not per request.
- **New directive `DebugOutputMaxBytes`, default 1048576 (1 MiB).** It bounds the bytes of debug comments the `debug` filter writes into one document. Once the budget is spent, no further debug comments are written and one final comment says the output was truncated at the limit. Zero or less means no limit. It is set in the server or location configuration and cannot be changed by a request.
- **New directive `DocumentImageInlineMaxBytes`, default 4194304 (4 MiB).** It bounds the image bytes inlined into one page or one stylesheet, images inlined into CSS included. Once the budget is spent, further images keep their URL, with no error and no partial inlining. A request may lower it, never raise it.
- **The nginx module is available for Ubuntu 26.04**, for its stock nginx, in the
  same `nginx-module-pagespeed` package as on other Ubuntu releases.
- **nginx.org's nginx on Enterprise Linux 9.** The nginx.org module package
  `nginx-module-pagespeed-nginxorg` is now also available for AlmaLinux, Rocky
  Linux and RHEL 9 (x86_64), for nginx.org's stable nginx. Like the Debian and
  Ubuntu builds, each build is for one nginx version. Because dnf otherwise
  refuses a whole `dnf update` while nginx.org is one nginx release ahead of the
  matching build, the package installs a small dnf plugin that holds nginx (and
  nginx.org's module packages for it) until that build is available; every other
  update goes through, and `dnf check-update` still lists the pending nginx. To
  take an nginx update first, for example a security fix, run
  `dnf upgrade nginx --allowerasing`, which removes the module package. The
  plugin is removed with the package. Tested on AlmaLinux 9; updates through
  PackageKit or Cockpit, and Rocky Linux and RHEL, are not tested yet. Details:
  docs/install-nginx.md.
- The admin console now shows how much of the saving on responses served from
  the optimizer's cache came from compression applied by mod_pagespeed and how
  much from its optimization; your web server's own compression on other
  responses is not counted. The two parts, plus a share not yet attributed,
  add up to the total saving. The total now counts HTML that the optimizer
  makes larger, for example by inlining above-the-fold CSS or adding preload
  hints; earlier versions counted that as zero, so the total can read lower
  than before without anything optimizing less. After the update the caches
  start cold, so the split fills in as pages are re-optimized; until then the
  console shows the total only.

### Changed

- **The Apache module packages no longer carry debug information**, which makes
  them smaller to download and install. The debug information is published next
  to each release, as `libmod_pagespeed-debug-linux-<arch>.tar.gz`, for crash
  analysis.
- **The Envoy port is documented as experimental.** Its README, install page and
  sample configuration now say so, and the Envoy port is excluded from the
  release security statements.
- **Apache: an uncompressed HTML page larger than 1 MiB is flushed through the rewriter every 1 MiB**, as a compressed page is. A page of 1 MiB or less is unaffected. On a larger uncompressed page, edits to the response headers from markup after the first 1 MiB are lost, including the `Link` headers that rule packs add, and optimizations that span the page, such as combining, work per window.
- **Apache: when an HTML response's headers arrive from the origin ahead of its first body byte, they now go out with the first body bytes** rather than at once. A page the origin then sends in one piece arrives with a `Content-Length` where it was chunked before.
- Stylesheets with very long media lists relative to their size are now served unmodified.
- Stylesheets with more than 100 imports in total, or with more imported CSS than the flattening limit allows for, are no longer flattened.
- CssFlattenMaxBytes can no longer be set per request through query parameters, request or response headers, or cookies; set it in the server or directory configuration.
- Preload hints may be omitted for stylesheets with very many imports, fonts or image references.
- **The `debug` filter shows image debug messages only for images optimized while debug was on.** An image optimized while debug was off does not show the image debug messages stored with the optimized image on a later debug request until its cached result expires or the cache is flushed; the per-request inlining note still appears.
- **Scripts and stylesheets need a matching origin type to be optimized.** Scripts and stylesheets are now minified, rewritten and combined only when the origin labels them with a script or stylesheet Content-Type; resources with a missing, unrecognized or different type are left as they are.
- **Optimized stylesheet URLs no longer carry `CssFlattenMaxBytes`.** Each server applies its own configured value, as for the other server limits. Where a site sets `AddOptionsToUrls` and `CssFlattenMaxBytes` explicitly, previously emitted URLs that include it are refused as carrying an invalid option segment and served with the server's configured values, and any other option such a URL carries is ignored, until the page is regenerated at the next metadata refresh.
- **IIS: PageSpeed serves a request only after IIS has admitted it.** Optimized resources, in-place optimized responses, the admin, statistics and console pages, beacons and static assets are now served after IIS authentication and authorization, instead of at the start of the request. IIS access rules (IP and Domain Restrictions, Request Filtering, URL Authorization, and Windows, Basic or Forms authentication) now apply to these responses as they do to the rest of the site, so a site that requires sign-in now asks for it on these responses too. URL Rewrite rules that end a request (a redirect, an abort or a custom response) and Dynamic IP Restrictions now apply to these responses as well; a rewrite that only changes the URL leaves them served for the original URL, as before. Admitted requests are served as before.
- **On IIS the module's own fetches no longer count as local clients.** The module's fetches of a site's own resources now appear as the address 224.0.0.0 to IP and Domain Restrictions and in the IIS request log (c-ip 224.0.0.0), so a rule that admits only local clients (loopback or the server's own address) refuses them. Rules that admit by address more widely, such as an allow list with unlisted addresses denied, likewise refuse the module's fetches. There is no supported way to re-admit the module's fetches.
- **Optimized image and stylesheet URLs no longer carry `ImageResolutionLimitBytes`, `ImageMaxRewritesAtOnce`, `MaxSegmentLength` or `MaxUrlSize`.** Each server applies its own configured value. Where a site sets one of these explicitly, previously emitted URLs that include it are served with the server's configured values, and any other option such a URL carries is ignored, until the page is regenerated.
- **A progressive JPEG with more than 100 scans is no longer optimized.** It is served as it is. Encoders emit about ten scans.
- **Request-supplied size thresholds can only lower the configured ones.** `PageSpeedImageInlineMaxBytes`, `PageSpeedCssImageInlineMaxBytes`, `PageSpeedCssInlineMaxBytes`, `PageSpeedJsInlineMaxBytes`, `PageSpeedGoogleFontCssInlineMaxBytes` and `PageSpeedCssFlattenMaxBytes`, given as query parameter, request or response header, cookie, or in the options segment of an optimized URL (`AddOptionsToUrls`), are capped at the value the server is configured with; a request that asks for more gets the configured value. A value written by another server is capped at this server's configuration.
- **A page or stylesheet now inlines at most 4 MiB of images by default.** Images beyond that keep their URL. Set `DocumentImageInlineMaxBytes` to change the limit.
- **Compressed HTML that inflates past 64 MiB is cut off.** nginx, Apache and IIS stop at that point, log a warning and end the response normally, as they do for a corrupt compressed page, so a downstream cache allowed to store the page can keep the shortened copy. Uncompressed pages are unaffected.
- **Apache: a compressed HTML page is flushed through the rewriter every 1 MiB**, so optimizations such as combining work per window on pages larger than that, and markup after the first window no longer changes response headers.
- **A response that begins with more than 64 KiB of whitespace is no longer rewritten.** It is still served, without optimization.
- **JPEGs over 16384 pixels a side or 100 megapixels are no longer recompressed or converted to WebP**, whatever the configured resolution limit. They are served as they are.
- **A cached compressed body that inflates past `MaxCacheableContentLength`, or 256 MiB at most, stays compressed** for a client that does not accept compression, and a fetched body that inflates past 256 MiB fails like a corrupt one.
- **A page is recognized as AMP only if its `<html>` element comes within about the first 64 KiB.** A later one is optimized as an ordinary page, which can fail AMP validation.
- **A page with more than 32 Content-Security-Policy policies no longer has its resources optimized.** It is still served.
- **A `<base href>` longer than `MaxUrlSize` is not used,** and relative URLs on that page are left as they are.
- **Resource URLs on an element with more than 256 attributes, and `srcset` candidates past the first 256, are left as they are.**
- Inline `<style>` blocks, style attributes, and stylesheets selected for inlining, that contain a `<` (for example range media queries) are now left as they were instead of being minified or inlined.
- After this update, each stylesheet, script and image is optimized again the first time it is requested, because optimization records cached by earlier versions are no longer used. Expect extra CPU use, and some responses go out without optimization until this completes; the upgrade notes cover the caches.
- `outline_javascript` and `outline_css` leave inline scripts and styles in place on pages that carry a Content-Security-Policy governing scripts or styles respectively.
- **The module's own fetches no longer count as local clients.** On nginx and Apache the module's fetches of a site's own resources now appear as the address 224.0.0.0 to access rules and in the access log, so resources in a location restricted to local clients are no longer optimized through the module's fetches. Setups that admit or limit clients by address will notice this: allow or deny rules wider than one location (for example an intranet-wide allow list), virtual hosts that only admit loopback clients behind a local proxy, and rate-limit or firewall allowlists in the server configuration keyed on 127.0.0.1. In those setups the resources under the rule are no longer optimized, or the module's fetches are limited. There is no supported way to re-admit the module's fetches.
- **Optimized resources are cached per server block or virtual host by default.** A server block or virtual host without a `CacheFragment` now gets one derived from its server names and listen addresses, and logs it at startup. An optimized resource URL produced by one block and requested through another is now rebuilt by that block, or answered with 404 if it cannot rebuild it. Blocks that should share optimized resources, such as a site and its static or CDN host on separate blocks, need the same `CacheFragment`. A `CacheFragment` set in the nginx `http` block or for the whole Apache server is still shared by every block that inherits it; startup warns about it.
- **Each IIS site has its own cache.** An IIS site without a `CacheFragment` now gets its own cache keyspace, named by the site's id and name and shared by all of its applications, so the cache starts cold once after this update. A site that is renamed, or deleted and created again under a new name, also starts cold. A site deleted and created again under the same name and id keeps its earlier cache; flush the cache when a site is recreated for a different owner.
- **The module needs the matching optimizer release.** With in-place optimization handed to the optimizer worker, the nginx, Apache and IIS modules now need the optimizer release that ships with them (library API 1.12); with an older optimizer, in-place optimization stays off and the server logs why. Resources the worker cached for these modules start cold once after the update; no purge is needed.
- A conditional request for an optimized resource now gets a 304 that carries
  the same caching headers as the full response, so browsers that cached it
  earlier learn its long lifetime after one revalidation, and those that
  honour `immutable` (Firefox, Safari) stop revalidating it. Resources whose
  input does not allow long caching, and entries cached before the upgrade,
  still get a plain 304 until they are optimized again.
- **On Apache, rewritten HTML keeps `private` and `no-store`.** mod_pagespeed now keeps `private` and `no-store` from any Cache-Control header on the HTML it rewrites, so rewritten pages keep the origin's and the server configuration's private and no-store.
- **Resources the server restricts to some clients are no longer optimized.** A resource in a location that refuses clients without credentials or from other addresses is no longer combined, inlined, minified or optimized in place, for any client; clients the location admits get it as the server serves it. Building an optimized resource, the first time and again after its input expires, makes one extra request to the site, which the server answers as for any client. When the site answers with an error, a stale copy is served in its place only if the module fetched that copy itself; otherwise the request fails as the site's response did. If the module cannot fetch the site's own resources (for example, because its fetch configuration is broken), it no longer optimizes them in place.
- **Stored copies follow the stricter caching headers.** Storing follows whichever of the origin's and the server's caching headers is stricter: on sites where a server directive sets the caching headers of an origin's responses for browsers, the copies kept for in-place optimization are stored only when both allow it, and expire with the shorter of the two freshness lifetimes; responses still carry the directive's headers. Responses whose origin states no caching are unchanged. The optimization cache starts cold once after this update.
- **On very large pages, some resources are now optimized over the next views instead of the first.** The optimization of one page shares a fixed limit on the input it loads at once and in total and on the rewrites it starts; what is left over keeps its original URL on that view, is not cached as a failure, and is optimized on a later view, since resources already optimized cost nothing. The new statistics `rewrite_budget_input_bytes_hits`, `rewrite_budget_input_loads_hits`, `rewrite_budget_contexts_hits` and `rewrite_budget_partition_entries_hits` count how often this happens; with the debug filter on, such an element carries a comment saying so.
- **On nginx, mod_pagespeed now processes a page after nginx's SSI, sub_filter, charset and addition filters.** This applies to the packaged module and to builds from the module's `config` file. Stylesheets, scripts and images that SSI includes or sub_filter inserts are now optimized, and the charset directive's choice is kept on rewritten HTML. The other side of the change: sub_filter no longer sees mod_pagespeed's output, so a sub_filter that edited the rewritten page (for example the optimized resource URLs or the script mod_pagespeed adds) no longer matches it. Header modules such as headers-more now run before mod_pagespeed too, so their caching headers on rewritten HTML are replaced exactly like those from `add_header`. `expires` and `add_header` no longer override mod_pagespeed's Cache-Control on rewritten HTML: a rewritten page carries one Cache-Control line, `max-age=0, no-cache`, with no `Expires`, and other Cache-Control values from `add_header`, a header module or the origin are replaced, except that `no-transform` stays on that line (as do `private` and `no-store`). A response marked `Vary: Accept-Encoding` by mod_pagespeed no longer gets a second Vary line from `gzip_vary`. `pagespeed InPlaceSMaxAgeSec` now takes effect: the first time mod_pagespeed serves a resource it has not optimized yet (in-place optimization) and records it itself rather than through an optimizer worker, it adds `s-maxage` (10 seconds by default) to the Cache-Control so shared caches fetch the optimized version soon. It is added when the response states no Cache-Control lifetime, it shortens a longer `s-maxage` to 10 and is added next to a `max-age` above 10 seconds (a `max-age` or `s-maxage` of 10 seconds or less is left alone), and it is never added to a response marked `private`, `no-store`, `no-cache` or `no-transform` or to the answer to a request that carried `Authorization`. Set `pagespeed InPlaceSMaxAgeSec -1;` at http or server level to turn it off. To keep the old caching headers on HTML, set `pagespeed ModifyCachingHeaders off;`: rewriting continues and every Cache-Control line is kept as it was (at http or server level this also turns off the `s-maxage`); `pagespeed off;` in a location also keeps them but turns rewriting off there. There is no option to restore the old filter position itself.
- **On nginx, rewritten HTML keeps `private` and `no-store`.** When `add_header`, a header module or the origin states `private` or `no-store` on the page's Cache-Control header, it stays on the one Cache-Control line mod_pagespeed writes for the rewritten page (for example `max-age=0, no-cache, no-store`), also when `MaxHtmlCacheTimeMs` is raised, so rewritten pages keep the `private` and `no-store` you set. `pagespeed ModifyCachingHeaders off;` keeps every Cache-Control line as it was.

### Fixed

- **Apache: an optimized HTML page now carries the `Vary` names it depends on when the origin flushes the response early.** Before, such a page could go out without them, and a shared cache could then serve one visitor's version of it to another.
- **A cache operation that hits an allocation failure no longer throws out of the Cyclone cache.** A read that runs out of memory is now a cache miss and a write that does is a failed write, each with a log line, instead of an exception reaching the caller.
- Envoy (experimental): replies to the administrative pages are now sent from the request's own thread, so an administrative request no longer stops the proxy.
- Envoy (experimental): **Touching `cache.flush` in the cache directory flushes the cache, for hosts with `virtual_hosts` options too.** The filter never checked the file, so a flush had no effect on a running Envoy; and options for a virtual host were kept from its first request, so they would not have seen a later flush either.
- **Fixed a possible crash under heavy fetch load.** When a resource fetcher finished a fetch immediately, a long queue of waiting fetches for one host was started one nested call at a time, which could overflow a small thread stack (IIS worker threads have 512 KB). The queue is now drained in a loop, in the same order.
- **Fixed HTTPS fetches that were scheduled and then failed at once** when the `FetchHttps` setting held only options such as `allow_self_signed` without `enable`; the system fetcher now reports HTTPS as unsupported in that case, so those resources are skipped instead.
- **On nginx, a cache purge or flush now applies under every `location`.** Under a location with `pagespeed` settings of its own (for example `pagespeed standby;` for the server and `pagespeed on;` in `location /`), a purge, a whole-cache purge from the admin console or a touched `cache.flush` reported success, but the purged content kept being served until the cached copies expired on their own.
- **Pages hydrated by a client-side framework are no longer broken by rewriting.** Changing an inline style or a stylesheet, or adding a script or renaming an element inside the framework's markup (defer_javascript, the critical image beacon), could make the HTML differ from what the framework rendered: React 18 and later then fell back to rendering on the client, and a changed stylesheet or async script URL could load a second copy. The module now recognizes these pages from the response and leaves those parts alone. `DetectHydratedPages off`, set server-wide, restores the earlier behaviour.
- **The JavaScript minifier no longer reports success on a script whose last string literal is cut off at an escaped quote.** Scripts in legacy multibyte encodings where a string ends in a 0x5C trail byte and no later quote follows are now left unminified, with the original code kept.
- **A fallback image no longer sticks in a shared cache.** While a client's own
  image variant was being written, the variant served in its place carried the
  image's full cache lifetime, so a cache such as nginx proxy_cache could keep
  handing a desktop client a phone-sized image until it expired. Such a response
  now has a lifetime of at most 60 seconds; the client's own variant keeps the
  full lifetime.
- A fragment-only reference in CSS, such as url(#id) naming an SVG mask, now stays a fragment reference when a stylesheet is cache-extended, combined, inlined, outlined, reduced to its critical rules or rewritten without being parsed, and when stylesheet references are made absolute, also with rewrite domains or shards set.
- url() references inside CSS functions are now resolved like other references.
- **Status 307 and 505 responses now carry their standard reason phrases.** Where the module sets the
  reason phrase from the status code, a 307 response reported `OK` and a 505 response reported
  `Internal Server Error`; they now read `Temporary Redirect` and `HTTP Version Not Supported`. A
  Content-Type merged from a page's meta tag that names no charset no longer ends in a stray `;`.
- IIS: a stylesheet, script or image that the module optimizes in place is no longer kept in IIS's own response caches (the HTTP.sys kernel cache and the output cache), which could keep handing out the unoptimized copy. Other files, and paths excluded from optimization with Disallow, keep IIS's caching.
- **JSON-LD blocks that hold a very small number are no longer left unchanged on builds that use libc++,
  such as macOS builds.** A number that underflows to a subnormal value, such as `1e-320`, made the
  strict JSON reader refuse the whole block there, so the JSON-LD rule skipped it; such numbers are now
  read as on other builds.
- **PageSpeed option values wrapped in more than one layer of quotes are now read correctly.** A
  value in a query parameter, cookie or header that ends in two or more layers of quotes, such as
  `PageSpeedFilters=''rewrite_css''`, kept a layer of quotes and was not applied; it is now fully
  unwrapped. Values with one layer of quotes behave as before.
- **On nginx, `ModifyCachingHeaders off` no longer changes the caching headers of `.pagespeed.` resources.** Optimized resources are sent with their normal caching headers (long-lived when the hash matches, short and private for the fallback), as with the setting on; HTML keeps the headers you set. The option no longer applies to `.pagespeed.` resources, as on Apache and IIS.

### Upgrade Notes

- A `LoadFromFileMatch` replacement that contains `/./` or `/../` no longer loads from file; the resource is fetched over HTTP instead.
  File-load rules and mapped file names are now compared in normalised form; rules written with single slashes are unaffected.
- Where `ForbidAllDisabledFilters` is on, query parameters, request headers, cookies and lower configuration scopes (such as a per-directory `.htaccess` file) can no longer turn on any filter that is off at that point, including filters that are off only because the rewrite level leaves them out; they can still turn filters off.
  To run such a filter there, enable it in the same scope that sets `ForbidAllDisabledFilters`, or above it.
- The optimization cache starts cold after this update; expect more load until it refills, and on a cluster update one node at a time. Adding or removing a server name or listen address later starts that block cold again.
  Nodes that share a cache and list their own names or addresses in `server_name`, `ServerName`, `listen` or `<VirtualHost>` derive different keyspaces; set the same `CacheFragment` for that block on every node to keep sharing.
  No module cache purge is needed on upgrade: the update retires the cache entries stored by earlier versions.
  Flush the module cache before any downgrade (touch `cache.flush` in the `FileCachePath`, or, with `EnableCachePurge on` or a `CacheFlushFilename` set, purge the entire cache from the admin page), so that the earlier version does not serve entries stored before the update.
  Purge downstream caches such as a CDN if your site was affected by the issues in the security section, because copies they stored before the update remain until they expire.
- Detected hydrated pages keep stylesheet and script URLs and inline styles unchanged; images are still optimized, so CSS and script savings may drop. Detection can miss pages: disable the listed filters there. Purge CDN HTML.
- On nginx, `expires` and `add_header Cache-Control` no longer give a longer
  lifetime to an image served for another device class. That response goes out
  with one `Cache-Control` line: every configured directive is kept and each
  `max-age` and `s-maxage` is shortened to 60 seconds or less. Responses
  marked `private`, `no-store` or `no-cache`, or with an unreadable lifetime,
  are left as configured, and all other responses keep the lifetime they had.
- Resources in locations that require sign-in or admit only some addresses are no longer optimized, and pages no longer inline or combine them; expect lower savings where such resources are linked from open pages. To have a resource optimized, serve it to any client.
  Optimized results stored before the update are rebuilt the first time they are requested.

## [2.7.0] - 2026-10-31

### Security

- **Admin: harden cache actions and configuration output on exposed consoles.** Deleting a single cached URL from the admin console now requires `EnableCachePurge`, like purge. Key and credential values now show as `***` in configuration output. Update recommended for any console reachable beyond localhost.
- **IIS: access restrictions on the admin pages.** This release tightens which request paths the IIS module serves as its admin and global admin pages. Affects the IIS module in releases up to and including 2.6.0. **Update recommended.**
- Hardened response caching so responses to requests other than GET and HEAD are never stored in or served from the cache. Update recommended.
- **Admin: bounded expensive console reads and deduplicated repeated log lines.** Update recommended.
- **IIS: access options for the admin, statistics and diagnostic pages.** A request relayed by a reverse proxy on the same server is no longer treated as local, and `AdminDomains` and `StatisticsDomains` now apply on IIS. The new site option `TreatProxiedRequestsAsLocal` restores the previous behaviour. Update recommended for IIS sites that run behind a reverse proxy.
- **Hardening for slow HTTP/2 clients with zero-copy serving.** Update
  recommended for nginx sites that use `CycloneZeroCopyServe`. The new
  `zerocopy_serve_stall_timeouts` statistic counts streams ended this way.
- nginx: fixed memory-safety issues when a client closes its connection while a response is still being prepared, which could stop a worker. Affected: 2.6.0 and earlier. Update recommended for nginx sites. (ANT-2026-FKYTGW3G, ANT-2026-D2CGZAXQ)
- nginx: in-place optimization now stores a response only under the URL it was fetched for, so a crafted request can no longer place content under another URL. Affected: 2.6.0 and earlier. Update recommended for nginx sites. (ANT-2026-YDZ31UJD)
- In-place optimization no longer stores a compressed origin response under
  the wrong encoding, which could leave stylesheets and scripts unreadable for
  every visitor. Affected: 2.6.0 and earlier, where the origin compresses with
  brotli or zstd. Update recommended for nginx and Apache sites that proxy to
  an origin. (ANT-2026-DODNRAXY)
- Hardened the handling of optimized resource URLs so that a single crafted request can no longer stop a server worker or exhaust its memory. Affected: 2.6.0 and earlier. Update recommended for nginx, Apache and IIS sites. (ANT-2026-9KEPAA75, ANT-2026-O8N7KFK0, ANT-2026-DGDUO0GS)
- Hardened the optimization cache so that a request for a crafted optimized resource URL can no longer change which script, stylesheet or image other visitors receive. Affected: 2.6.0 and earlier. Update recommended for nginx, Apache and IIS sites. (ANT-2026-7XM52IDN, ANT-2026-S7LKX6K7, ANT-2026-DCJ2Z3D4, ANT-2026-XB6YFWVT)
- nginx: corrected a regression in a 2.5.0 hardening change that let a single
  oversized request briefly stall a worker. Affected: 2.5.0 to 2.6.0. Update
  recommended for nginx sites. (ANT-2026-OVE7NGRH)
- Responses to requests that carry an `Authorization` header no longer get a
  cache lifetime that lets a shared cache, such as a CDN or a caching proxy,
  store them and serve them to other clients. Affected: 2.6.0 and earlier.
  Update recommended for nginx and Apache sites behind a shared cache. (ANT-2026-RC2EIY9O)
- Corrected a regression in a 2.5.0 hardening change that could serve a small
  inline script to a page in a different character set than the one it was
  checked in, so that on sites that mix character sets, page text could be read
  as script. Affected: 2.5.0 to 2.6.0. Update recommended for sites with pages
  in more than one character set. (ANT-2026-O0ZSTJDY)

### Added

- `extend_cache_images` now also covers SVG images: they get a content-hashed URL and a long cache lifetime, with the bytes and the `image/svg+xml` content type unchanged. SVG referenced from stylesheets is covered too. SVG is still never inlined, resized or recompressed. Originally reported at https://github.com/apache/incubator-pagespeed-mod/issues/1221.
- **Redis authentication, and Unix sockets for Redis and memcached.** The new
  `RedisPassword` option (with an optional `RedisUser` for Redis ACL users)
  makes the Apache, nginx and IIS modules authenticate after every connect
  and reconnect, so a Redis server that requires a password can be used as the
  external cache. The password is never logged and shows as `***` in
  configuration output. `RedisServer` and `MemcachedServers` also accept
  `unix:/path/to/socket` (not available on Windows).

### Changed

- **The admin console explains views the server has turned off.** When a web server or proxy in front of the console refuses a read-only view (Logs, Configuration, URLs, Rule packs, or the message-log findings on Overview), the page now says "Not available on this console. The server administrator has turned this view off." with a link to the documentation, instead of an error. The console no longer asks for that view again, shows no reconnect banner, and marks the page "off" in the sidebar.
- `inline_google_font_css`: a Google Fonts loader URL without a `display=` parameter is now requested with `display=swap`, so the inlined `@font-face` rules carry `font-display: swap` and text stays visible while the web font loads. An explicit `display=` in the page is kept as written. Originally reported in the archived upstream repository: https://github.com/apache/incubator-pagespeed-mod/issues/1867
- **`local_storage_cache` is retired; it is accepted and ignored with a warning.**
  The filter kept inlined CSS and images in the browser's local storage and
  tracked them in a cookie that could grow until the server refused requests
  with "400 request header too large". Existing configurations keep loading:
  the filter name is still accepted in every configuration syntax, in
  `EnableFilters` and in query parameters, and now logs one warning that it has
  no effect. Pages no longer get the local-storage cookie or the inline script,
  and the `num_local_storage_cache_*` statistics are gone. Remove the filter
  from your configuration. Reported in the archived upstream repository:
  https://github.com/apache/incubator-pagespeed-mod/issues/1528,
  https://github.com/apache/incubator-pagespeed-mod/issues/1275 and
  https://github.com/apache/incubator-pagespeed-mod/issues/1880
- **Response headers no longer include the product version by default.** The
  `X-Mod-Pagespeed` (Apache) and `X-Page-Speed` (nginx, IIS, Envoy) headers now
  report `on`; detection by the presence of the header is unchanged. Set the
  new server-wide option `ExposeVersionInHeaders on` to restore the version
  (`ModPagespeedExposeVersionInHeaders on` in Apache, `pagespeed
  ExposeVersionInHeaders on;` in nginx). An explicit `XHeaderValue` still wins.
- packaging: the nginx distro packages and the sidecar module are now built with full RELRO like the other artifacts
- **IIS honours `NumRewriteThreads` and `NumExpensiveRewriteThreads`.** The two directives had no effect on IIS, so the optimization pools always had their built-in size. They now set the pool sizes of each site, in each worker process, read from the machine-wide `pagespeed.config` or the site's own file (the site's wins); `auto` or unset keeps the built-in size, and the startup log reports the sizes in use.
- `rewrite_images`: inlined images now keep their `width` and `height` attributes. They used to be removed when they matched the image, so browsers could not reserve layout space before the image decoded; keeping them avoids layout shift (CLS). Thanks to the reporters of apache/incubator-pagespeed-mod#2073 and #2068 (https://github.com/apache/incubator-pagespeed-mod/issues/2073, https://github.com/apache/incubator-pagespeed-mod/issues/2068).
- **nginx sizes its optimization threads from the machine.** Without `NumRewriteThreads` and `NumExpensiveRewriteThreads`, each nginx worker ran one thread in each of the two optimization pools, whatever the hardware. Each worker now gets half the CPU cores nginx may use (container CPU limits and CPU affinity included) divided by `worker_processes`, and at least one thread, as Apache already does with its child processes. A server with few workers on a many-core machine optimizes faster after this change and uses more CPU while its cache warms; `worker_processes auto`, servers with as many workers as cores, and servers that set `worker_cpu_affinity` keep one thread per pool. The two directives still set the counts explicitly, and the startup line "PageSpeed optimization threads: ..." now reports the worker count it divided by.
- The admin console now labels the statistics time base "web server restart or reload", because a graceful configuration reload also starts the counters over and the console cannot tell the two apart.
- nginx: with buffered proxying, rewritten HTML that a slow client has not yet read is now sent when the origin delivers more of the page or finishes, instead of as soon as the client can read it, so it can wait while the origin pauses. The page still arrives complete.
- **In-place optimization no longer records origin responses with a content
  coding the server cannot decode**, such as brotli, zstd or several codings
  stacked. Such URLs are served as the origin sends them until the origin
  negotiates gzip or no compression. See Upgrade notes.
- **A request for a combined resource no longer fills the cache entry that page rewriting uses**, so the first page view after the cache is emptied performs its own combine.
- **Combined-resource URLs beyond the size limits the server itself generates are refused.** Pages never produce such URLs.
- **A URL fragment no longer counts when the file type of a rewritten resource is inferred from its URL.** This affects edge cases only.
- **Responses to authenticated requests, whether by an `Authorization` header or by the web server's own authentication, no longer get the short shared-cache lifetime used for in-place optimization.** The configured in-place lifetime is unchanged for other responses.

### Fixed

- **`combine_javascript` no longer breaks scripts that declare top-level `const`,
  `let` or `class`.** The combined scripts run through `eval()`, which kept
  those declarations private, so a later script could no longer see a
  function declared as `const checkForm = ...`. Such scripts are now left
  uncombined. Thanks to the original reporter:
  https://github.com/apache/incubator-pagespeed-mod/issues/1887
- **`rewrite_css` keeps CSS custom properties exactly as written.** Custom
  property names such as `--Test` and `--test` stay distinct instead of being
  lowercased into one, and their values are no longer minified: `--gap: 0px`
  keeps its unit and `--c: #ff0` keeps its colour notation, so scripts and
  `var()` consumers see what the stylesheet author wrote. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1971 and
  https://github.com/apache/incubator-pagespeed-mod/issues/2066.
- CSS parser: recover from a stray semicolon after the last rule of a sheet. A sheet such as `a{b:c};` previously failed to parse as a whole and was served unoptimized.
- **IIS accepts a UTF-8 byte order mark at the start of `pagespeed.config`.** A file saved by Windows PowerShell 5.1 or an editor that adds the mark used to lose its first directive with only a confusing unknown-option warning, which could leave the module off or without its optimizer service. The mark is now skipped and a notice is logged; a UTF-16 file is refused with a clear warning.
- **In-place optimization no longer floods the message history.** Every
  in-place hit and miss used to write an informational line into the shared
  message history, pushing real warnings and errors out of the console's
  Messages page within seconds on a busy site. Those per-request lines are now
  written at debug level on nginx, Envoy and IIS (visible with the debug log
  level); the `ipro_*` statistics remain the counters. Reported at
  https://github.com/apache/incubator-pagespeed-ngx/issues/1720.
- **JavaScript minification keeps licence comments.** `rewrite_javascript` used to remove every comment except IE conditional-compilation comments, which dropped the copyright notices that many libraries' licences require in redistributed copies. Block comments that start with `/*!` or contain `@license` or `@preserve` are now kept, in single-file and combined output alike; ordinary comments are still removed. Originally reported in the archived upstream repository: https://github.com/apache/incubator-pagespeed-mod/issues/1800 (see also https://github.com/apache/incubator-pagespeed-mod/issues/520)
- **Redirects no longer pick up repeated or unwanted PageSpeed query parameters.** When the module strips its own query parameters (for example `?PageSpeed=noscript`) and the origin answers with a same-site redirect, it still adds them back to `Location` so the redirected request keeps its options, but now only if the target does not already carry them, and before any `#fragment`. A redirect that points at the original URL with those parameters removed (for example `/?PageSpeed=noscript` to `/`) is left as the origin wrote it, so sites can keep those URLs out of search indexes. Redirects to another host are untouched. Reported in https://github.com/apache/incubator-pagespeed-mod/issues/1622 and https://github.com/apache/incubator-pagespeed-mod/issues/1024.
- **A failed `nginx -s reload` no longer leaks memory or disturbs the running
  configuration.** Each configuration cycle now owns its own optimizer state, so
  a reload that fails to start leaves the live cycle's state tracked for a clean
  shutdown and releases the state it had built, including when the new
  configuration has no pagespeed server.
- **AVIF images are no longer optimized twice under two cache keys.** With AVIF recompression on and animated AVIF conversion off, a client that accepts animated AVIF was keyed separately from other AVIF clients although both received identical output. They now share one cache entry, as WebP clients already do.
- **Resource and admin responses carry each header once.** An
  `AddResourceHeader` for a header the origin already sent (for example
  `Access-Control-Allow-Origin`) now replaces it instead of sending two values,
  and, on Apache, `X-Content-Type-Options: nosniff` is no longer repeated on the
  admin and daemon JSON responses or on in-place optimized responses. Reported upstream in
  https://github.com/apache/incubator-pagespeed-mod/issues/1760 and
  https://github.com/apache/incubator-pagespeed-mod/issues/1988.
- **Inline scripts and styles are minified again under a Content-Security-Policy that uses nonces or `'unsafe-inline'`.** Previously any `script-src` or `style-src` made the module leave inline blocks untouched. It now backs off only when the policy lists hash sources (a hash covers the exact original bytes) or does not allow inline blocks; the `nonce` attribute is kept as is.
- **The error for render-only directives no longer names a retired product.** The message now points at the optimizer worker instead. Fixes #244.
- nginx: the native fetcher connects to IPv6 origins; IPv4 addresses are preferred when a host has both.
- **The optimizer cache now re-asks for resources it served as unoptimized originals, and marks image originals as negotiable.** A resource the module stored while the optimizer worker was stopped no longer waits for its stored copy to expire: a later request asks the worker again, at most once per URL every ten seconds, and the new `ipro_daemon_served_original_only` statistic counts serves answered from an entry that has no optimized variants. An image served as its original now carries the same image-selection `Vary` header (`Accept, Save-Data, User-Agent, Sec-CH-DPR`) as an optimized variant, so a shared cache no longer keeps the original after AVIF or WebP variants exist. Fixes #451, fixes #452.
- **A/B experiments on IIS now apply the visitor's arm to the HTML.** Visitors were given an experiment cookie, but the page was rewritten without that arm's filters, so experiment results on IIS were not meaningful. The arm's settings are now applied to the rewritten HTML, and the cookie is still written once. https://github.com/We-Amp/mod_pagespeed/issues/312
- **Image handlers no longer throw "pagespeed is not defined" when the support script is missing.**
  The `onload` and `onerror` handlers that the critical-image beacon, lazy-load and delay-images
  filters add to `<img>` elements now check that the support script ran before calling it, so a
  page where that script is blocked, deferred or stripped by another tool no longer logs a
  `ReferenceError` for every image. Originally reported at
  https://github.com/apache/incubator-pagespeed-mod/issues/1316 and
  https://github.com/apache/incubator-pagespeed-mod/issues/1977.
- **Large cached responses served with `CycloneZeroCopyServe` over cleartext HTTP/2
  no longer stall after the first 64 KB** when the client reads quickly.
- **The admin console states what its numbers measure.** Savings headlines on the Overview, Savings and Optimizer pages now say they are measured in transfer bytes and include compression. Warning counts say how far back the retained log really reaches when it is younger than 15 minutes. Chart time axes no longer repeat a label, the Graphs page opens on the narrowest range that has history and shows how often history is logged, a share with no requests reads "—" instead of an older interval's figure, and the Savings page labels module counters and optimizer counters separately. The admin JSON now reports the host name without a trailing ":0" when the server has no explicit port.
- **CSS minification keeps licence comments.** `rewrite_css` used to remove every comment, which dropped the copyright and licence notices that many stylesheets must carry in redistributed copies. Comments that start with `/*!` or contain `@license` or `@preserve` are now kept verbatim, at the top of the minified stylesheet (after any `@charset` rule), including when stylesheets are combined or `@import` rules are flattened; ordinary comments are still removed.
- Remote configuration that starts with a UTF-8 byte order mark now applies as if the mark were absent. A remote file saved as UTF-16 or UTF-32 is ignored with a warning that says so.
- **Redirects recognise equivalent query strings when PageSpeed parameters are added back.** A same-site redirect that differs from the request only in parameter order, in `a` versus `a=`, in `+` versus `%20`, or in the PageSpeed parameters themselves is left as the origin wrote it, and a redirect that already carries a PageSpeed parameter no longer gets it added again when it is written with the other prefix (`ModPagespeed` or `PageSpeed`) or with the option name in a different case.
- **IIS applies the machine-wide `MessageBufferSize` and `UseNativeFetcher` to every site.** Set in the machine-wide `pagespeed.config`, they were picked up only by the first site in a worker process and could be lost after a configuration file was edited; the other sites used the built-in defaults. Every site now gets them. https://github.com/We-Amp/mod_pagespeed/issues/511
- **IIS experiments keep their arm when remote configuration is in use.** With a remote configuration source and `RunExperiment on`, the options fetched from the remote source dropped the visitor's experiment arm, so the arm's id was missing from rewritten resource URLs and the experiment statistics did not count the request. The arm is now kept. https://github.com/We-Amp/mod_pagespeed/issues/510
- **Inline scripts added by the image and iframe filters no longer throw when the support script is missing.**
  The small scripts that the lazy-load, delay-images, inline-image deduplication and deferred-iframe
  filters add to the page now check that the support script ran before calling it, so a page where
  that script is blocked, deferred or stripped by another tool no longer logs a `ReferenceError`.
  Deduplicating an inlined image now needs the image to be a little larger before it pays off, because
  the restoring script is slightly longer.
- The per-server statistics page now reports the disk-cache counters (`cyclone_cache_*` and `file_cache_*`) instead of 0 whenever per-virtual-host statistics are on, which is the nginx default. The disk cache is shared by every server, so these counters show server-wide totals.
- **The Caches page labels its backend figures by what they measure.** The "Disk cache hits" row counted every read the cache served, from memory or from disk, so it now reads "Reads served (RAM + disk)". The "Disk cache misses" row was never counted and always showed 0, so it is gone. The block also says which figures belong to the server process that answered, counted since it started, and which describe the whole cache file; the Statistics page shows totals for all processes.
- **Stylesheets and scripts with an `integrity` attribute are no longer changed.**
  `rewrite_css` used to minify such a stylesheet, so the browser refused it and
  the page rendered unstyled; it now leaves it as written. `rewrite_domains`
  no longer moves an `integrity` stylesheet or script to another host, where
  the browser would block it, and `outline_css` and the `@import`-to-link
  conversion no longer turn a `<style integrity>` into a blocked `<link>`.
  `inline_css` and `inline_javascript` no longer inline a stylesheet or script
  that has `integrity`: inlining dropped the integrity check the page asked
  for, so these now stay external files.
- The JavaScript minifier now minifies scripts and ES modules that destructure in a `for (let {a} of xs)` or `for (let [a] of xs)` loop header. Before, such a file was reported as having a parse error and was served unminified.
- The whole-server console's Rule packs page now lists the packs each virtual host configures, with their state, and shows those hosts' decision logs, instead of reporting that no rule pack is configured.
- **Admin console layout and accessibility.** The Histograms table scrolls inside its frame instead of widening the page; the Histograms tables and the Configuration text are named, keyboard-focusable regions, and the Statistics regions have unique names (the JavaScript and Memcached counter families are no longer listed twice). Long counter lists start collapsed, apart from the key counters, and a search opens the matching families. Backend statistics print sizes as MB and each path once, and note that some counters are kept per web-server process, so they can differ from Statistics. Savings figures keep their unit on one line, the Optimizer status row headers match their rows, and its version reads like the module's ("v2.6.0"). The keyboard shortcut help now says where Refresh applies.
- **Windows: the cache now works when the cache directory path contains
  non-ASCII characters (Cyclone cache library updated).**
- **HTML proxy path: the Vary tokens for rewritten HTML are added before the
  response is handed to the rewriter thread.** A page that is passed through
  unparsed because it exceeded the learned HTML parse-size limit now carries
  the same Vary tokens as its rewritten form, and the response headers are no
  longer updated by one thread while the fetch thread is still reading them.
- **nginx: the thread-sizing summary is now logged at notice level instead of warn on every start and `nginx -t`.**
- **The recorder now recognises stacked content codings** on the
  optimizer-served path as well, so a response in a coding it cannot decode is
  never recorded as plain.
- **nginx no longer logs a misleading "incomplete/truncated response"
  warning** when in-place recording skips a response early, for example one
  whose content type is not optimized or whose content coding the server
  cannot decode.

### Upgrade Notes

- **If a script or monitor reads the version from the `X-Mod-Pagespeed` or
  `X-Page-Speed` header, set `ExposeVersionInHeaders on` in the server-wide
  configuration as part of the upgrade.** The option is accepted only
  server-wide (a use inside a virtual host or server block fails the
  configuration test), and releases older than this one reject it as unknown,
  so add it with the upgrade, not before.
- **IIS: admin pages behind a reverse proxy on the same server.** Requests that carry forwarding headers (such as `X-Forwarded-For` or `X-ARR-ClientIP`) no longer count as local, for the admin, statistics, console and message pages and for the start-up diagnostic page. To keep using them through such a proxy, add `pagespeed TreatProxiedRequestsAsLocal on` to the site's `pagespeed.config`, or allow a host with `pagespeed AdminDomains allow <host>` (`StatisticsDomains`, `ConsoleDomains` and `MessagesDomains` for the other pages).
- **nginx servers with fewer workers than half their CPU cores run more optimization threads after the upgrade**, including servers on the compiled-in default of one worker. To keep the previous one thread per pool, set `pagespeed NumRewriteThreads 1;` and `pagespeed NumExpensiveRewriteThreads 1;` in the http block. The startup line "PageSpeed optimization threads: ..." shows the counts in use.
- **In-place optimization behind an origin that compresses only with
  brotli.** Such an origin's responses are now served unoptimized. To keep
  optimizing them, let the origin answer the server's own fetches with gzip or
  without compression.

## [2.6.0] - 2026-10-28

### Security

- **nginx: fixed an HTTP request handling issue on persistent connections that could affect deployments behind a reverse proxy.** Update recommended.

### Added

- **`PublicAdminAccess` declares an intentionally public admin console.**
  A new process-scope option, default off. When on, the module stops
  logging the "intended for loopback" warning for admin handlers (one
  informational line is logged instead), and the console's Overview shows
  an informational "This console is public by configuration" finding in
  place of "Admin console reachable from the network". Access control is
  unchanged. Apache: `ModPagespeedPublicAdminAccess on`; nginx:
  `pagespeed PublicAdminAccess on;` (set it in the main context).
- **IIS reports an optimizer service it cannot use where administrators
  look first.** A worker process that starts with a configured optimizer
  service it cannot use (the service stopped, one of
  `DaemonSocketPath` / `DaemonVolumePath` missing, a missing or outdated
  client library, a package fault) serves normally with in-place
  optimization off, and until now the only place that said so was the
  admin console's message history. One Windows event-log warning is now
  written for each such configuration when a worker starts in that state,
  whatever `UseEventLog` says (like the volume-split entry). For a stopped
  service it says the module checks for the service again every 30 seconds
  and turns it on once it answers (one informational entry follows when a
  later check reattaches the service); for the other verdicts it names both
  configured paths and says the module does not check again: correct the
  cause in the entry, then recycle the application pool. Local requests
  also carry `X-Pagespeed-Init-Status: daemon-unavailable` on normal
  responses for every one of these verdicts, and the response carrying it
  is never cached, so it cannot reach a visitor. Apache and nginx are
  unchanged: their error log already carries the line.

### Changed

- **nginx: `pagespeed` settings in a `location` block now also apply inside
  its nested locations and its `if` blocks.** Until now a nested `location`,
  or an `if` or `limit_except` block inside a location that sets `pagespeed`
  directives, silently ran with the server-level settings only, so pages an
  operator had excluded with `pagespeed off` on the location, or narrowed
  with `pagespeed Allow` and `pagespeed Disallow`, filter or caching
  settings, could still be optimized. A nested block that sets no `pagespeed`
  directives of its own now inherits the enclosing location's settings,
  matching how every other nginx module's directives behave there. Operators
  who relied on a nested block escaping the enclosing location's settings
  must now set the directives in the nested block itself.
- **Module log and error messages name the optimizer rather than "the
  daemon".** The refuse-to-start message for a split cache volume (with
  its IIS event-log and error-page counterparts), the volume-open
  messages, the socket reachability messages, the in-place serve log
  lines and the admin proxy's error bodies now say "the optimizer
  worker", "the optimizer" or a "module and optimizer package pair",
  the wording the admin console already uses. Directives
  (`DaemonSocketPath`, `DaemonVolumePath`, ...), statistics, the
  `/v1/daemon/*` endpoints and their error codes are unchanged.
- **The ASP.NET Core sidecar package's user-visible strings name the product
  mod_pagespeed.** The NuGet package description, the options validator's
  error message for using the sidecar off Linux, and the build warning for
  publishing with an unsupported runtime identifier now say mod_pagespeed
  where they said "ModPageSpeed 2.0".
- The admin console calls the optimizer process the optimizer or worker.
  Card headings, empty states, alerts and help text no longer say "daemon";
  the cache-generation refusal the module logs when the web server and the
  optimizer disagree about the cache directory is reworded to match. The
  `/v1/daemon/*` console endpoints, the `daemon_unreachable` error codes and
  the `ipro_daemon_*` statistics keep their names.
- **Package descriptions name the product mod_pagespeed.** The
  `mod-pagespeed` and `nginx-module-pagespeed` packages now describe
  themselves as "mod_pagespeed web page optimization module for Apache
  httpd" and "... for nginx" in `apt show` and `dnf info`, instead of
  "Apache 2 module to optimize web content" and a summary that repeated
  the package version.
- The `mobilize` filter is now a no-op. It had no rewriting behaviour of its
  own. Existing configurations keep loading: `mobilize` can still be named
  and now logs a warning that it has no effect, and `LogMobilizationSamples`
  is accepted and ignored with a warning. Enabling `mobilize` no longer adds
  a `head` element to pages that lack one, and no longer makes the server look
  up a per-origin property cache page for each request.
- The `insert_ga` filter is now a no-op. It injected a Universal Analytics
  tracker, and Universal Analytics was discontinued in July 2023. Existing
  configurations keep loading: `insert_ga` can still be named, and it now
  logs a warning that it has no effect. `AnalyticsID` and `UseAnalyticsJs`
  are likewise accepted and ignored with a warning, as is the `ga=` component
  of an experiment spec. Use your own analytics snippet.
- **Building from source: the Bazel build is bzlmod only.** Every
  dependency is declared in `MODULE.bazel` (Bazel Central Registry modules
  plus a module extension for the rest), with a committed
  `MODULE.bazel.lock`. The `WORKSPACE` files and
  `scripts/use-envoy-workspace.sh` are removed. The packages and images are
  unchanged.
- **Building from source: the Closure Compiler is no longer a build
  dependency.** The rewriter's client scripts are built with a pinned
  esbuild, so building from source no longer needs Java or the Closure
  Compiler. The shipped scripts behave the same and keep their public names; the
  deferred-JavaScript script is larger (about 8 KB raw, 1 KB gzipped).
- **Building the Envoy filter from source works again, against Envoy 1.40.1.**
  Build it with `bazel build --config=envoy-filter
  //pagespeed/envoy:envoy_pagespeed //pagespeed/envoy:pagespeed_filter.so`.
  The filter remains experimental and ships in no package; it is built and
  tested nightly, not on every change.
- **Updated bundled libraries.** The Apache, nginx and IIS modules are built
  with BoringSSL 0.20260929.0 (was 0.20260508.0), Abseil 20260817.0 (was
  20260107.1), Protocol Buffers 35.1 (was 31.1), GoogleTest 1.18.0 (was
  1.17.0, tests only) and fmt 12.2.0 (was 12.1.0).
- **A client reload no longer bypasses the optimizer's cached copy of a
  resource unless you ask for it.** Before, on Apache, nginx and IIS, a
  request with `Cache-Control: no-cache` or `Pragma: no-cache` was sent to
  the origin instead of being served from the optimizer's cache (Apache and
  IIS missed the capitalised `No-Cache`), and `Cache-Control: max-age=0`
  never was. Now all of these are served from the cache by default. The
  new option `DaemonServeHonorRequestFreshness` (Apache:
  `ModPagespeedDaemonServeHonorRequestFreshness`; nginx:
  `pagespeed DaemonServeHonorRequestFreshness on;`; IIS:
  `pagespeed DaemonServeHonorRequestFreshness on`; per server or site, default off)
  turns the bypass back on: with it on, `Cache-Control: no-cache` in any
  letter case, `Cache-Control: max-age=0` and `Pragma: no-cache` (only when
  the request carries no `Cache-Control`) go to the origin on every port.
- **Cyclone cache library updated: on Windows the cache volume can now be
  replaced by a full purge while the module has it open.**

### Fixed

- **nginx: a remote configuration refresh no longer pauses the worker when
  the native fetcher is in use.** With `RemoteConfigurationUrl` and
  `UseNativeFetcher on`, each refresh used to hold up every connection on
  the worker for the full `RemoteConfigurationTimeoutMs`. With the default
  file cache, requests during a refresh now use the local configuration
  and later requests the refreshed copy; with an external cache
  (memcached or redis) the module still waits up to the timeout and warns
  about the combination at startup. With the default fetcher a refresh
  can still delay requests by up to the timeout.
- **Apache with the optimizer: stylesheets and scripts compressed by
  mod_deflate or mod_brotli are now recorded and optimized.** The body
  capture runs before the server's compressor, so it records the
  uncompressed bytes, but the finalized headers it reads afterwards carry
  the compressor's `Content-Encoding`, and the record was refused as
  content-encoded. On a stock Apache lane every stylesheet and script a
  browser requested met that refusal, so browser traffic never fed the
  optimizer. The record now carries the encoding the bytes were captured
  under (none), and the optimizer serves the stylesheet or script optimized;
  the compressor still compresses the response on the way out.
- **A changed optimized resource is no longer answered `304 Not Modified`
  when its origin sends neither `ETag` nor `Last-Modified`.** Its derived
  validator was built from the response length alone, so when the content
  changed to a version of the same optimized length a revalidating browser
  kept the old script, stylesheet, image or page. Such a response now
  carries no `ETag` at all, so a stale copy can never be confirmed. After
  the upgrade clients may download these resources once more, and
  resources with no validator are revalidated with a full response until
  the optimizer has processed them again. Applies to Apache, nginx and IIS
  with the optimizer worker. Update recommended. No configuration change
  and no cache purge required.
- **IIS: the entity tag now travels under its standard `ETag` name.**
  The module's header table spelled it `E-Tag`, so clients could get a
  non-standard header instead of a usable validator, and rewritten HTML
  kept the origin's `ETag` for a body it no longer describes.
- IIS: a `HEAD` request for a resource that is not in the in-place cache
  is no longer counted and logged as a failed recording.
- **`prioritize_critical_images`: the `Vary` header of HTML no longer depends
  on cache state.** With Save-Data image qualities in effect, pages handled by
  this filter carried `Vary: Save-Data` only once browsers had reported which
  images are critical. Right after a cache purge the same page went out
  without it, so a shared cache could key the page inconsistently. The page
  now carries `Vary: Save-Data` whenever the filter and critical-image
  reporting are enabled, whatever the cache state.
- **IIS and Apache pick up an optimizer service that starts or restarts after
  the web server, without a restart.** A worker that started while the
  service was not running kept in-place optimization off until its
  application pool was recycled or the web server was restarted. The module
  now checks for the service again every 30 seconds and turns in-place
  optimization back on once it answers, with one info line saying so; the
  volume split and every other configuration or package fault are still
  final until a restart. A worker whose first volume open after such a
  recovery detects a cache-layout split also removes the stray volume file
  that open created, the same way a refusing start-up check does, so a later
  pool recycle or restart cannot quietly attach to it.
- **nginx picks up an optimizer worker that starts after nginx, without a
  reload.** A worker process that started while the optimizer was not
  running kept in-place optimization off until nginx was reloaded or
  restarted. While requests arrive, each nginx worker process now checks
  for the optimizer again at most once every 30 seconds, off the request
  path, and turns in-place optimization back on by itself once the
  optimizer answers, with one info line in the error log saying so. The
  volume split and every other configuration or package fault remain final
  until a restart, as before.
- **Responses served from the optimizer volume's stored original are no
  longer counted or tagged as optimizer output.** With the optimizer
  service stopped, every recorded URL was answered with the stored
  original's own bytes while the `ipro_daemon_served` statistic climbed and
  the response carried the `W/"ps-` ETag that marks optimized output, so an
  outage read as healthy. `ipro_daemon_served` now counts optimized
  variants only; a new `ipro_daemon_served_original` counter counts
  responses answered with the stored original (no variant exists for the
  URL yet), and those responses carry the origin's own weak ETag instead.
  An origin that sent no ETag, or a malformed one, now yields a response
  with no ETag at all, where before it always carried the derived tag.
  Applies to Apache, nginx and IIS.
- **`resize_rendered_image_dimensions` now uses the largest size of an image
  that appears more than once on a page, as documented.** Previously the size
  of its first appearance was used even when a later one was larger, so the
  larger appearance could be served a smaller image that the browser scaled
  up.
- nginx: fixed a denial-of-service issue in the admin endpoints; update recommended.
- **Apache subrequests, such as server-side includes, no longer go through
  in-place optimization under the including page's URL.** The page and its
  included resources are handled only on their own requests.
- **IIS no longer risks a worker process failure when a site whose module
  startup failed is recycled or its configuration is fixed.** A site that
  started with a `pagespeed.config` that failed initialization (for example
  a missing or unwritable `FileCachePath`) kept its half-initialized state
  in the worker process. Repairing the file or recycling the application
  pool released that state and could take the worker process down,
  counting towards rapid-fail protection. The state now starts out empty,
  so a failed startup is released cleanly.
- **Resources recorded from sites that share a host name but use different
  ports are no longer served to each other.** The host half of the
  optimizer cache key now carries the site's port, so a site on
  `http://example.com/` and a site on `http://example.com:8080/` no longer
  resolve to the same entry; before, either could be served the other's
  script, stylesheet or image out of the shared cache. Operators serving
  one host name on several ports should purge the optimizer cache once
  after upgrading, because existing entries may already be mixed.
- **A failed read of a stored original no longer lets an optimized variant
  through without the origin's headers.** Before serving from the optimizer
  cache, the module reads the stored original to learn whether the origin
  sent headers a cached response cannot reproduce (for example
  `Access-Control-Allow-Origin`) or `Vary: Accept`. When that read failed
  with busy, an I/O error or a corrupted entry, the failure was treated as
  "the origin sent no such headers" and the optimized variant was served
  without them, for its full cache lifetime. Any such read failure now
  falls through to the origin for that request, like a cache miss. Applies
  to Apache, nginx and IIS with the optimizer worker.
- **Resources whose origin states its lifetime only with `Expires` are
  served with that lifetime, not a default.** When recording a response,
  the module stored the origin's lifetime from `Cache-Control` only; a
  response that stated it only with `Expires` was stored as if it had none,
  and the optimizer's freshness evaluation then applied its type defaults
  (300 seconds for CSS and JavaScript, 3600 seconds for images), so a
  change at the origin could stay hidden behind a much longer emitted
  `Cache-Control` lifetime. The recorded entry now carries the lifetime
  derived from `Expires` relative to the response `Date` (an `Expires`
  already in the past is recorded as not freshly cacheable), so the served
  `Cache-Control` matches what the origin granted. Applies to Apache,
  nginx and IIS with the optimizer worker.
- IIS: native memory no longer grows with every response recorded for
  in-place optimization.
- IIS: the per-request context is freed on every early-exit path.
- **Lower request latency on Apache and IIS with the optimizer worker.**
  Requests no longer wait on one another to reach the optimizer cache. While
  the cache is being opened, for example right after a full cache purge,
  other requests are answered by the origin instead of waiting. When the
  optimizer worker was not running at server start, the periodic check for it
  no longer holds a request for up to two seconds.
- **The ASP.NET Core sidecar no longer leaks a stuck `nginx -t` config
  validation.** When the pre-launch `nginx -t` did not finish within its
  budget, startup failed with a bare cancellation error, the validation process
  was left running and whatever it had printed was discarded. The sidecar now
  kills the process (a cancelled application shutdown kills it too) and fails
  with a timeout message that reports the elapsed time and the output captured
  so far. The budget is configurable through
  `PageSpeed:Sidecar:ConfigValidationTimeoutMs` (default 60 seconds, previously
  a fixed 15 seconds); `nginx -t` on a healthy host finishes well under a
  second, so the new default only changes behaviour on hosts too loaded to
  finish at all. Non-positive values are rejected at startup.
- **IIS: the module can now reach an optimizer worker that runs under
  another account.** The module's check for the worker's pipe asked for
  more access than the worker grants other accounts, so with the module in
  an application pool identity and the worker under a service account every
  daemon-backed request reported `X-Pagespeed-Init-Status:
  daemon-unavailable`. The check now asks only for read and write access.
- **Apache: rewritten HTML no longer keeps an origin Cache-Control or Expires
  set by php-fpm, CGI or "Header always set".** Such values sit in
  `err_headers_out`, which httpd merges into the response at send time, so a
  rewritten page could carry the origin's `Cache-Control: public, max-age=600`
  (and an `s-maxage`) next to the module's `max-age=0, no-cache`, plus the
  origin's `Expires`: a shared cache taking the first `max-age` it saw could
  store the page for the origin's lifetime. The module now computes its
  no-cache value from both tables, unsets Cache-Control, Expires, ETag and
  Last-Modified in both, and skips HTML already rewritten upstream when the
  `X-Mod-Pagespeed` header arrives in `err_headers_out`. mod_php, which
  writes `headers_out` directly, was never affected.
- **`nginx -t` no longer creates the file cache's volume files.** A
  configuration test now only validates the configuration, so it no longer
  takes a minute on a slow disk or times out the ASP.NET Core sidecar's startup
  validation. Normal startup still creates and checks the volumes.
- **IIS event-log entries for an unusable optimizer service always name
  the cause.** A second configuration that hits an already announced cause
  now gets an entry naming its own cause, and an unset
  `DaemonSocketPath` or `DaemonVolumePath` is shown as `(not set)`.
- **ASP.NET Core sidecar: a restart that misses its startup deadline is
  stopped and retried, and shutdown stops a restarting sidecar.** A restart
  that missed its startup deadline while the new optimizer process was still
  running used to leave the manager parked in "restarting" for the life of
  the app: requests bypassed optimization, health checks reported degraded
  and shutdown skipped the graceful stop. The slow process is now stopped and
  restarted again, each attempt counting toward the restart-attempt limit, so
  a host whose restarts are always slow ends in the failed state instead of
  a silent bypass: raise `StartupTimeoutMs` on such hosts. A restarting
  sidecar is stopped on shutdown like any other state.
- **nginx: reload, worker exit and Web Bot Auth key-file robustness.**
  Reloading with `master_process off` no longer crashes: the reload is
  refused with an error and pagespeed stays off until nginx is restarted; a
  worker exiting with work outstanding no longer crashes; the Web Bot Auth
  key file is rechecked at most every 5 seconds instead of on every signed
  request.
- **nginx stores newly seen resources from a background thread when
  in-place optimization runs without the optimizer service.** Recording a
  cache miss no longer adds latency for other clients on the same worker.
  Under heavy load a recording may be skipped (counted in
  `ipro_classic_record_dropped`); the resource is recorded on a later
  request.
- **On IIS, rewritten HTML keeps the origin's no-store and related caching
  directives, and ModifyCachingHeaders off is honoured for HTML.** Rewritten
  HTML went out with a bare `Cache-Control: no-cache`, dropping the
  `no-store` (and `no-transform`) the origin had sent, so pages marked
  never-store could land in browser disk and back/forward caches; IIS now
  sends the same disabled-caching `Cache-Control` as the Apache and nginx
  ports, which keeps those directives. `ModifyCachingHeaders off` was
  ignored for HTML requests that did not go through the classic in-place
  lookup (optimizer-service sites, in-place optimization off, POST
  requests): those still received `no-cache` and lost `Expires` and
  `Last-Modified`. The option now comes from the options resolved for the
  response, as on the other ports.
- **ASP.NET Core (Inverse mode): optimized requests keep the client's scheme
  behind a TLS terminator.** When the middleware forwarded an optimizable
  request to the bundled nginx, it replaced any inbound
  `X-Forwarded-Proto` with the loopback connection's `http`. An app deployed
  behind a TLS terminator or load balancer (the documented HTTPS setup, with
  `UsePageSpeed()` before `UseForwardedHeaders()`) therefore saw `http` on
  every optimized request: with `UseHttpsRedirection()` every optimized page
  redirected to itself in a loop, and absolute URLs the app built (canonical
  links, OAuth redirect URIs, `Location` headers) came out as `http`. The
  middleware now passes an inbound `X-Forwarded-Proto` through unchanged on a
  plain-HTTP connection and uses the request's own scheme when the header is
  absent; on an HTTPS connection the request's real scheme always wins, so a
  client-supplied header cannot downgrade it. Local HTTP testing was never
  affected.
- **ASP.NET Core: `ExcludePaths` now means one thing.** The option was
  documented as regular expressions, but the middleware matched each entry as
  a path prefix or a glob while the generated nginx configuration pasted it
  verbatim into a regex `location`. Which syntax an operator followed decided
  the failure: `*.json` produced an invalid nginx configuration so the
  application refused to start; `/admin/*` also turned optimization off for
  unrelated paths such as `/docs/administration`; and the documented
  `^/api/` never matched in the middleware, so those requests paid the extra
  loopback hop for nothing. Every entry is now a path prefix (`/api/`) or a
  glob (`/admin/*`, `*.json`; `*` matches any sequence, `?` any single
  character), and the middleware and the generated nginx configuration
  apply every entry the same way, excluding exactly the same paths.
  **Action required on upgrade:** regular-expression entries are no longer
  supported. An entry that starts with `^`, ends with `$`, or uses
  characters outside the allowed set is rejected at startup with a clear
  message naming the accepted syntax; the documented example `^/api/`
  becomes `/api/`. A regular expression built only from allowed characters
  is not rejected: it is read as a glob, in which `.` is a literal dot, so
  the regex form `/api/.*` matches only paths starting with `/api/.` and
  must be rewritten as the prefix `/api/`; a startup warning flags entries
  containing `.*` or `.+`.
- **Conditional requests to resources served from the optimizer cache
  follow HTTP more closely.** If a request carries both `If-None-Match`
  and `If-Modified-Since`, only the entity tag is used, as HTTP requires.
  Before, a resource that had changed but kept an older modification date
  could be answered `304 Not Modified`, and the client kept the outdated
  copy. Entity tags that contain a comma are now recognized, so such a
  resource is revalidated with a `304` instead of being sent in full, and
  `If-None-Match: *` is answered with `304 Not Modified` when the resource
  is served from the cache. Applies to Apache, nginx and IIS with the
  optimizer worker. Update recommended.
- **A stored original that is re-recorded while it is being served goes
  out with the headers of the copy actually sent.** In a narrow timing
  window the response could miss `Vary: Accept`, or go out when the new
  copy should have been passed to the origin. Applies to Apache, nginx
  and IIS with the optimizer worker.
- **Apache: in-place `s-maxage` no longer produces two `Cache-Control`
  headers when the origin sets it outside the normal header table.** A
  `Cache-Control` written by php-fpm, CGI or `Header always set` was not
  seen when the module added `s-maxage` to a static resource, so the response
  carried both the origin's header and the module's. The origin's directives
  are now merged with `s-maxage` into a single `Cache-Control` header.
- **On IIS, editing `pagespeed.config` while the site is serving traffic no
  longer risks a stalled or failed worker process.** The previous
  configuration is now retired in the background once its last request has
  finished, and other requests no longer wait while that happens. Also
  fixed: a worker process could fail at application pool recycle after a
  site whose `pagespeed.config` could not be read, either on first use or
  after an edit.
- **nginx: an admin POST refused for its body no longer strands the request's
  fetch.** An oversized or unreadable body on an admin POST was answered
  413, but the fetch object created for the request was never completed: it
  leaked a little memory per request and held every later graceful stop or
  reload of that worker for the full 30-second shutdown budget. The fetch is
  now completed on the refusal path.
- **nginx: a request whose scripted option value is invalid is served without
  optimization instead of dropped.** With `ProcessScriptVariables` on and a
  `pagespeed` directive whose value comes from an nginx variable, a value the
  configuration rejects for that request (for example one derived from a
  `$arg_*` or `$http_*` variable) closed the connection and leaked the
  request's option copies. The request is now served unoptimized.
- **nginx: the message-history endpoint reports its refusals.** A non-GET
  request to the grouped message history, or a second one while a grouped
  read was in flight, answered 200 with the error JSON. The endpoint now
  sends the status the shared handler produced (405 with
  `Allow: GET, HEAD`, or 429 when busy), so monitoring and scripts see the
  failure.
- **IIS: requests no longer stall for one second when another module
  raises a custom notification.** The module subscribed to custom
  notifications and its handler slept one second on every one another
  module raised, although it never raises a custom notification itself;
  the subscription and the handler are gone.
- **nginx: in-place optimization of images and resources no longer stalls.**
  A worker could exit while finishing the recording of a newly seen
  resource without the optimizer service, which dropped the connections it
  was serving and kept the resource from being optimized.
- **A second web server process can no longer pick up the cache file
  another one is discarding.** When the module and the optimizer disagree
  on the cache layout, the module discards the cache file its check
  created; until now a second worker process starting at that same moment
  could attach to that file instead and run without in-place optimization
  until it restarted. Opens of the shared cache volume are now coordinated
  between the web server's processes, so no process can pick up a file
  that is being discarded. On Windows a small hidden lock file
  (`.pagespeed-module-open.lock`) now appears in the optimizer's cache
  directory; it is expected and can be left in place.
- **Apache: a proxy request that fails `ModPagespeedProxyAuth` is now
  rejected with a real 403.** With the directive set to a cookie name and
  no redirect, a client without the cookie was answered with `200` and an
  empty body, which downstream caches could store. The response now
  carries status 403.
- **Apache: the module's own 404 responses now use the site's
  `ErrorDocument`.** Unknown `.pagespeed.` resources and missing static
  assets were answered with Apache's built-in error page, ignoring an
  `ErrorDocument 404` configured for the site. Those requests now return
  `HTTP_NOT_FOUND`, so the error document applies; the
  `resource_404_count` and `slurp_404_count` statistics are still counted.
- **Apache: responses proxied with `ModPagespeedMapProxyDomain` no longer
  pass the origin's cookies to browsers.** The origin's `Set-Cookie` and
  other hop-by-hop headers were copied through to the client under the
  proxying site's own domain. They are now removed before the response
  headers are handed to Apache; on proxied HTML this also drops the
  module's own experiment-assignment cookie, which shares that response
  with the origin's headers.
- **Apache: `<Files>` and `<FilesMatch>` sections now apply to `.pagespeed.`
  URLs.** The module's map-to-storage hook ran only the directory walk, so
  per-file configuration was skipped when a resource was served through its
  rewritten URL. The file walk runs as well now, with the real resource
  name in place of the one-character stand-in the directory walk truncates
  it to.
- **Apache: no per-request memory growth on keep-alive loopback
  connections, and deprecated-filter warnings are logged once.** The
  loopback request rewrite allocated from the connection pool on every
  request, so long-lived keep-alive connections grew without bound with
  `MaxKeepAliveRequests 0`; the allocations now come from the request pool.
  A deprecated filter enabled in `.htaccess` also logged a warning on every
  request to that directory; the warning now fires once per filter name per
  configuration load, and once per process for per-request configuration
  such as `.htaccess` files and `PageSpeedFilters` query parameters.
- **ASP.NET Core sidecar: invalid timing options fail at startup, a failed
  sidecar stops repeating its error, health probes only accept this app's own
  sidecar, and the per-start socket temp directory is removed on shutdown.**
  `PageSpeed:Sidecar:HealthCheckIntervalMs`, `HealthCheckTimeoutMs` and
  `ShutdownTimeoutMs` must be positive and at most ten minutes.
- **Rewritten HTML now names every request header that changes it in `Vary`.**
  With image optimization on, the markup chosen for a page can differ by the
  browser's image-format support (`Accept`), its data-saver preference
  (`Save-Data`) and its device (`User-Agent`). Pages rewritten with these
  optimizations now carry `Vary` naming exactly those headers. The value
  depends only on your configuration, not on the request or on cache state.
  With the default settings HTML is still served as not cacheable by shared
  caches, so most sites see no change. If you let a CDN or shared cache store
  rewritten HTML (for example with `ModifyCachingHeaders off` and a public
  `Cache-Control`), this stops one visitor's page from being served to
  another. Expect fewer HTML hits on caches that key on the full
  `User-Agent`. To keep HTML hit rates high, use `ImagePreserveURLs on` with
  the optimizer worker installed so images are selected at their own URLs, or
  normalize these headers at the cache as described in the deployment guide.
  Update recommended for sites that cache HTML at a CDN or proxy.
- **nginx workers that start together no longer serve the original pages, without optimization, during the first seconds after a restart.**
- IIS: rewriting pages that the application flushes in several parts could crash the worker process or corrupt the response under load. Affected: all releases with the IIS port up to 2.5.2. Update recommended.

### Removed

- The unbuilt `css_minify_main` and `js_minify_main` command-line sources are
  gone from the source tree; they have had no build target since the Bazel
  build.
- The Debian and RPM package build scripts now stop with an error when
  `pagespeed_libraries.conf` is missing, instead of silently producing a
  package without it.
- The admin console no longer lists the `inserted_ga_snippets` statistic.
  The counter could only ever be increased by `insert_ga`, which is now a
  no-op, so it would have stayed at zero forever.

## [2.5.2] - 2026-10-22

Corrected after release (2026-10-22): the sidecar NuGet packages and the
scope of the nginx 1.30.6 update.

There is no module release 2.5.1; the module moves from 2.5.0 to 2.5.2 to
pair with pagespeed-optimizer 2.5.2.

### Security

- **The nginx we bundle is updated to 1.30.6, which fixes two memory-safety
  issues in nginx (CVE-2026-15176, CVE-2026-93479).** This covers the
  container images and the sidecar native pair; the portable
  `ngx_pagespeed` module tarballs are built against nginx 1.30.6.
  **Update recommended.** The per-distribution `nginx-module-pagespeed`
  packages build against the distribution's own nginx, which the
  distribution's security updates cover.
- **The packages pair with `pagespeed-optimizer` 2.5.2, whose bundled libpng
  is updated to 1.6.58 to fix memory-safety issues in PNG decoding, one of
  them reachable on arm64 when an origin PNG with a palette is optimized
  (CVE-2026-33636, CVE-2026-33416, CVE-2026-34757).** **Update
  recommended.**

### Added

- **nginx packages: the admin-page restriction is installed as a config
  file.** `nginx-module-pagespeed` now installs
  `/etc/nginx/snippets/pagespeed_admin_localhost.conf`, the `location`
  blocks that limit `/pagespeed_admin` and `/pagespeed_global_admin` to
  localhost. Before, the blocks shipped only as a sample under
  `/usr/share/doc/`, which minimal images such as the Ubuntu container images
  do not install. The file is not included anywhere on its own: add
  `include /etc/nginx/snippets/pagespeed_admin_localhost.conf;` to each
  `server {}` block that serves the admin pages. It is a conffile on Debian
  and Ubuntu and `%config(noreplace)` on Enterprise Linux, so your edits
  survive upgrades. A copy you made earlier at
  `/etc/nginx/snippets/pagespeed_admin_restrict.conf` is left alone; include
  one of the two. The file's text is never changed in place (a changed
  snippet would ship under a new file name); should it ever change and you
  edited your copy, Debian/Ubuntu ask which
  version to keep (or follow `--force-confdef`/`--force-confold`) and EL
  writes the new one as `.rpmnew`. Remove the `include` lines before purging
  (deb) or removing (rpm) the package, or `nginx -t` fails.

### Changed

- **ASP.NET Core sidecar (`WeAmp.PageSpeed.Sidecar`,
  `WeAmp.PageSpeed.Sidecar.NativeAssets.Linux`): the packages will move to
  the product version.** They will be versioned with mod_pagespeed itself,
  and the fourth-digit packaging revisions (1.15.0.1 to 1.15.0.7) end: a
  sidecar fix will ship with a product release. 2.5.2 releases the native
  pair the packages will carry (nginx 1.30.6, the module built against it
  and the launch shim), built and tested with live nginx tests, as module
  release assets. The sidecar NuGet packages themselves follow in a later
  release; until then 1.17.0 remains the latest sidecar package.

### Fixed

- **A shared cache or CDN in front of the server could hand one device's
  optimized image to another.** With the optimizer daemon attached, an image
  served at its original URL is chosen by the device class and Save-Data as
  well as by `Accept`, but the response named only `Accept` in `Vary`, so a
  cache could give a phone-sized image to desktop browsers, a full-size one
  to phones, or the Save-Data copy to every client. These responses now carry
  `Vary: Accept, Save-Data, User-Agent, Sec-CH-DPR` on Apache, nginx and IIS,
  on the 200 and on the 304, the same list the optimizer uses, and the pixel
  density follows a `Sec-CH-DPR` hint when the browser sends one, as it does
  on the optimizer. Browser caches were not affected. A cache that honours
  `Vary` (Varnish, Fastly, nginx) now keeps more copies of each image, so its
  hit rate for them drops; keying it on a device class wins that back. A
  cache that ignores `Vary` by default (Cloudflare, Amazon CloudFront) still
  hands one device's image to another until it is configured to key on the
  device class, `Accept` and `Save-Data`, or to skip these images: see
  [Behind a shared cache or CDN](docs/daemon-adapter-deployment.md#behind-a-shared-cache-or-cdn).
  **Update recommended for sites behind a shared cache or CDN.**

- A read from the optimizer worker that timed out could be reported as a
  dropped connection when the host's clock ran slow; it is now reported as a
  timeout whenever the transfer itself timed out.

- **IIS installer: a rebuilt installer of the same version now upgrades the
  installed one.** Before, a second build of the same version (a reissued
  installer) installed beside the first, leaving two entries in Programs and
  Features. The installer now carries a build number as the fourth part of its
  version (shown as the version in Programs and Features; a rebuild leaves the
  product version, the file name and the `X-Page-Speed` header unchanged), a
  build of the same version replaces the installed one, keeping
  `pagespeed.config`, the optimizer service's start type and its cache size,
  and an older build or version is refused. After installing a rebuilt
  installer, do not re-run an older installer of the same version; uninstall
  first. Installers up to and including 2.5.0 cannot recognize a rebuild and
  install beside it; if two entries appear after running one, uninstall both,
  then install 2.5.2 again. A later build also removes both entries when it
  upgrades.

### Documentation

- **How to verify a release is documented in `SECURITY.md`:** check
  `SHA256SUMS.asc` against `RELEASE-SIGNING-KEY.asc` (fingerprint
  `411D EFDB 5713 51D2 B25A EFCC 9C02 B5BD CCE7 5313`), then the files against
  `SHA256SUMS`.

- **The sidecar's supported hosts are Debian 11 and 12 and Ubuntu 20.04 to
  24.04.** The binaries need glibc 2.31 or newer, and the bundled nginx links
  `libpcre.so.3`, which only the `libpcre3` package provides: Debian 13 and
  Ubuntu 26.04 no longer ship it, and Enterprise Linux and Amazon Linux never
  had it under that name, so the RHEL and AlmaLinux 9 and Amazon Linux 2023
  hosts named earlier are not supported. (`libcrypt.so.1`, the other library
  nginx links, is available on all of them, from `libxcrypt-compat` on EL9
  and Amazon Linux 2023.) The pair is built on Ubuntu 20.04, which is past
  its standard support; it is the build base that sets the glibc 2.31 floor,
  and nothing of it ships beyond that.

- **The shipped `pagespeed.conf` no longer says in-place optimization never
  varies by request header.** That holds only for the module's own in-place
  path. With the optimizer daemon attached, as the packages that depend on
  pagespeed-optimizer configure it, images at their original URLs are served
  in the format the request's `Accept` header selects, with `Vary: Accept`:
  WebP for `*/*`, `image/*` or no `Accept` header, AVIF only when
  `image/avif` is named, and the original format otherwise. The comment now
  describes both paths. The help text of the retired `AllowVaryOn` and
  `PrivateNotVaryForIE` directives (and of the `private_not_vary_for_ie`
  flag) and the deprecation warning for the
  `in_place_optimize_for_browser` filter made the same claim and are
  corrected; this is a text change only, and behaviour is unchanged.

## [2.5.0] - 2026-10-19

### Security

- **Image optimization: specially crafted images could make a worker process
  exit or consume unbounded memory (denial of service), and certain GIF
  images could expose process memory in optimized output.** Malformed and
  oversized GIF, PNG, WebP and JPEG inputs are now rejected up front, and a
  failed conversion keeps the original image. Affects the module in releases
  up to and including 1.19.0 with image optimization enabled, and, for the
  crafted-image items, the optimizer worker up to and including 2.4.0.
  **Update recommended.**
- **Resource exhaustion from crafted inputs.** The time spent parsing
  JavaScript and CSS, the size of decompressed resources and of compressed
  cache entries, spooled request bodies in the nginx module and the image
  sprite canvas are now bounded. Affects the module in releases up to and
  including 1.19.0 and, for JavaScript parsing, the optimizer worker up to
  and including 2.4.0. **Update recommended.**
- **Memory-safety defects under concurrent load in background cache
  refresh, the fetcher and cache shutdown could corrupt memory or leak
  resources.** Affects the module in releases up to and including 1.19.0.
  **Update recommended.**
- **Cached-resource handling: crafted cache contents could cause
  out-of-bounds memory reads.** Corrupt cache entries are now rejected
  before any of them is served. Affects the module in releases up to and
  including 1.19.0. **Update recommended.**
- **Disk cache: damaged or stale cache contents could be served, and a
  damaged cache file could terminate the worker process.** Affects the
  module in releases up to and including 1.19.0. **Update recommended.**
- **nginx module: a truncated origin response could be cached as
  complete.** Affects the module in releases up to and including 1.19.0.
  **Update recommended.**
- **Shared caching: certain origin responses could be stored or served
  with a longer lifetime than the origin allowed, including responses
  marked private.** Affects the module in releases up to and including
  1.19.0. **Update recommended.**
- **Signed resource URLs: the server log could contain information that
  lets someone with log access construct valid signed URLs.** The log no
  longer records it. Affects the module in releases up to and including
  1.19.0 with URL signing enabled. **Update recommended.**
- **Measurement proxy and beacons: the proxy password and beacon nonces
  were weaker against guessing than intended.** Affects the module in
  releases up to and including 1.19.0. **Update recommended.**
- **Image spriting: crafted sprite input could corrupt memory.** Affects
  the module in releases up to and including 1.19.0. **Update
  recommended.**
- **Statistics admin page: a damaged statistics log file could hang the
  page.** Affects the module in releases up to and including 1.19.0.
  **Update recommended.**
- **IIS module and Windows shared memory: certain requests or configuration
  values could abort the worker process, very large or chunked origin
  responses could be truncated or mishandled, memory pressure could crash
  the worker process, and several lifetime and cross-process defects were
  fixed.** When memory runs out the connection is now reset, including for
  in-place fetches that previously fell back to the original file. Affects
  the module in releases up to and including 1.19.0. **Update
  recommended.**
- **ASP.NET Core sidecar (`WeAmp.PageSpeed.Sidecar`): the generated sidecar
  configuration could briefly be readable by other local users, the sidecar
  information endpoint did not require authorization, and a loopback-only
  check could be satisfied by a remote client.** The configuration
  directory and file are now created owner-only and replaced atomically,
  `MapPageSpeedInfo` requires authorization by default, and loopback checks
  use the connection's own address. Affects `WeAmp.PageSpeed.Sidecar` up to
  and including 1.17.0; the fixes are in this source release and an updated
  package follows separately, as `WeAmp.PageSpeed.Sidecar` 2.5.1 (see
  Unreleased). **Update recommended.**

### Changed

- **One version number.** The packages move from 1.19.0 to 2.5.0 and the
  product from 2.4.0 to 2.5.0: from this release on the module packages,
  the optimizer packages, the container images, the NuGet packages, the
  Helm chart's application version and the version header all carry 2.5.0.
  A package pin, image tag, NuGet version range or header match on `1.`
  needs updating before the upgrade. The ABI, the configuration directives
  and the module-to-worker handshake are unchanged.
- **The disk cache moves to a new on-disk format, so the cache starts empty
  after upgrading** (expect a one-time rise in origin fetches). The previous
  cache file is left on disk and can be deleted once no process of the
  previous version runs. During a rolling restart old and new processes use
  separate cache files, so disk use temporarily doubles, and with several
  worker processes the hit rate stays low until all of them run the new
  version. Rolling back finds the previous cache file intact. The optimizer
  worker moves its cache to `/var/cache/pagespeed-optimizer/v3` for the same
  reason and publishes cache-directory generation 3; this module is built
  for generation 3 and the packaged `pagespeed_daemon.conf` points
  `ModPagespeedDaemonVolumePath` at `/var/cache/pagespeed-optimizer/v3/cache`.
  If you set `ModPagespeedDaemonVolumePath` (Apache) or `pagespeed
  DaemonVolumePath` (nginx) yourself, change `v2` to `v3`: a module and
  worker on different generations refuse to attach, loudly, and in-place
  optimization stays off until they agree. Install the module and the
  worker as the matching pair the packages already require.
- The EL8 and EL10 Apache packages now require the matching
  `pagespeed-optimizer` package and ship the worker configuration and
  SELinux policy; they were built without them.
- A build from source reports 2.5.0, the same version as the packages.
- Resources whose gzip-compressed body would decompress to more than
  `MaxCacheableContentLength` (default 16 MB) are no longer optimized; they
  are served unmodified. Compressed metadata-cache entries that would
  decompress past the larger of `MaxCacheableContentLength` and 16 MB are
  treated as cache misses.
- A negative `MessageBufferSize`, or one above 1 GiB, is now a configuration
  error on all servers, IIS included.
- Image spriting now honours `ImageResolutionLimitBytes`, like image
  rewriting.
- The nginx module's native fetcher rejects an incomplete origin response
  instead of caching it.
- The nginx module reads its local signed-agent key file once per change
  instead of once per request.
- The nginx module rejects spooled request bodies over 128 KiB for its own
  handlers, matching Apache, and answers an admin POST whose body could not
  be loaded with 413.
- ASP.NET Core sidecar: `MapPageSpeedInfo` requires authorization by
  default; apps without authentication pass `requireAuthorization: false`.
  With `UseForwardedHeaders()` before `UsePageSpeed()`, raw-origin requests
  are rejected with 421; call `UsePageSpeed()` first. Client-supplied
  `X-Original-For`, `X-Original-Proto` and `X-Original-Host` headers are no
  longer relayed to the origin hop.
- Source builds: the nginx build script verifies the nginx download against
  a pinned digest, the container build script configures the LLVM package
  source instead of running a downloaded installer, the Enterprise Linux
  toolchain signing key is fetched over HTTPS, and the Apache development
  install stages configuration in `$TMPDIR/mod_pagespeed.install.<user>`
  (default `/tmp`, override with `STAGING_DIR`) and refuses a missing or
  foreign-owned staging directory.
- `IproMaxResponseBytes 0` (unlimited) no longer stops in-place optimization
  of responses that send a Content-Length; oversized responses are rejected
  as soon as their headers arrive.
- JavaScript inlining declines scripts whose character set differs from the
  page's unless the content is plain ASCII.
- The size-limit redirect script is not injected when the page's
  Content-Security-Policy forbids inline scripts.
- Cookie names are matched case-sensitively when a cookie is removed.
- Redis Cluster: invalid redirections and slot maps are rejected and the
  number of cluster connections is capped.
- `s-maxage` is honored for shared-cache freshness; it can only shorten the
  lifetime set by `max-age` or `Expires`, and `s-maxage=0` keeps a response
  out of the cache. Setting the in-place `s-maxage` window option to 0
  therefore also stops in-place recording. Unoptimized in-place responses
  carry the in-place `s-maxage` window (default 10 s) in their cached
  lifetime.
- A response header line longer than 64 KiB is dropped and the response is
  served as `max-age=0, no-cache`.
- Package descriptions and the render-only directive message no longer name
  the 1.15 line; they carry the build's version or say "mod_pagespeed".
- The admin console's description of the disk cache failures statistic now
  says that writes skipped under momentary contention are not counted.

### Fixed

- **Moving from Google's archived package works in one step.** The
  `mod-pagespeed` deb now declares `Conflicts` and `Replaces` for
  `mod-pagespeed-stable` and `mod-pagespeed-beta`, so
  `apt-get install mod-pagespeed` removes the archived 1.13.35.2 package and
  takes over its files in the same run; before, apt stopped with "trying to
  overwrite '/etc/apache2/conf-available/pagespeed_libraries.conf'" and left
  the package half-installed. The rpm declares `Conflicts` (below 1.15) on
  the same names: on Enterprise Linux the move is
  `dnf swap mod-pagespeed-stable mod-pagespeed`, and a `dnf upgrade` never
  replaces Google's package unasked. Both packages also ship
  `mod_pagespeed_ap24.so` as a link to `mod_pagespeed.so`, so a kept, edited
  Google configuration that still loads the module under that name keeps
  working.
- Disk cache: an unexpected internal failure in the cache library, such as
  running out of memory, is now reported as a failed read or write instead
  of being able to terminate the worker process.
- Disk cache: a write skipped because of momentary contention (another
  writer of the same entry, or another process holding the cache's locks)
  no longer counts in `cyclone_cache_failures` or logs a warning, so that
  statistic again means an unwritable or unhealthy cache. A read of a
  damaged entry, or one the disk could not deliver, is still served as a
  miss and is now logged (sampled, one in every 1024 such reads per cache).
- Shutting down a memcached or Redis cache with lookups still queued no
  longer aborts the process, disk cache shutdown waits for in-progress
  operations, and a task sequence no longer hangs at shutdown.
- ASP.NET Core sidecar: the sidecar manager no longer raises `StateChanged`
  while holding its lock, a sidecar startup timeout is reported as a
  timeout, and requests carrying client-supplied `X-Original-*` headers are
  no longer wrongly rejected.
- Parallel resource fetches for one page no longer race on the per-request
  set of authorized origins; a rejected proxied request no longer leaks its
  property-cache lookup state.
- Very large values in the two-tier cache are stored in the large-object
  tier.
- The nginx module's automatic gzip setup survives configuration reloads.
- A rewritten attribute value that needs quoting is always quoted.
- A domain mapping that fails validation no longer leaves the target domain
  authorized for fetching, and no longer applies its host header.
- Signed-agent verification accepts a key directory only from a successful
  (200) response; a redirect or error response is rejected without being
  read. Key directories using `\uXXXX` escapes in key ids now match
  correctly; malformed escapes reject the document.
- An in-place optimized response whose body exceeds the cacheable size is
  passed through consistently instead of with a mismatched length.
- The configured beacon URL is escaped correctly in the injected
  instrumentation script.
- Cache keys in cache write-failure warnings are escaped.
- JavaScript minification in XHTML pages no longer produces markup that
  breaks the page for some bracket patterns.
- Apache: logging an empty message is handled correctly.
- The IIS module no longer leaks memory on every gzip or deflate response it
  rewrites; destroying an unjoined background thread on Windows no longer
  ends the worker process.
- Posting to the background event loop no longer blocks when the loop is
  busy; proxied HTML with a zero flush buffer limit no longer exhausts
  memory; shared-memory runtimes created at the same time no longer risk
  sharing segment names.
- nginx: fetcher shutdown and memory-pressure serve paths no longer crash
  the worker.
- A long-running worker watching frequently republished rule packs no
  longer grows memory without limit.
- In-place optimization: an origin that fails mid-response no longer leaks
  resources or leaves the client without a response.
- Cache inspection output keeps multi-byte text intact; duplicated keys in
  a memcached multi-get are all answered; directory walks for cache
  cleaning skip files that disappear during the walk.
- Link header repair considers every `rel` parameter of a link-value.
- End-to-end response headers are no longer wrongly removed from cached and
  forwarded responses.
- Version comparison in the install helper scripts detects "greater than".

## [2.4.0] - 2026-10-14

### Added

- Rule packs: a server can run several packs. Repeat `RulePackFile` to load
  more than one pack; Apache, nginx and IIS take the same repeated line.
  Envoy takes one `RulePackFile` per virtual host. A scope takes at most
  eight files, and a ninth is a configuration error. Two lines that name the
  same path count once. A virtual host that sets `RulePackFile` uses its own
  list and ignores the server-wide one; one that sets none inherits the
  server-wide list.
- Rule packs: packs run in configuration order, and the first pack wins.
  When a pack's rule applies to a page, that pack claims the kind of element
  (and, for a canonical rule with `link_header: match`, the `Link` header).
  A later pack's rule of the same kind changes nothing and is logged with
  action `none`, reason `claimed` and a `claimed_by` field naming the first
  pack. This holds in report mode too: a first pack in report mode keeps a
  later pack in enforce mode off that kind. When two packs carry rules of
  one kind in different modes, the server logs one `rule pack overlap`
  warning per process that names the owning pack. Each pack reads the page
  as the origin sent it and does not see what an earlier pack inserted.
- Rule packs: every pack on a server needs its own id. A file whose pack id
  is already used by an earlier file is refused and logged once per process
  and file version; the earlier pack keeps working.
- Rule packs: a pack id can be any 1 to 64 lowercase letters, digits or `-`,
  not only `edge-seo`.
- Rule packs: each pack writes its own decision log under
  `<LogDir>/packs/<pack-id>/`, and a `claimed` line goes to the log of the
  pack that was kept off the page.
- Rule packs: two new statistics, `rule_pack_decisions_claimed` (a rule kept
  off a page by an earlier pack) and `rule_pack_refused_duplicate_id` (a
  file refused for a duplicate pack id).
- Rule packs: packs signed with the We-Amp publisher key (key id `we-amp`)
  verify without a `RulePackTrustKey` line. `RulePackTrustKey` lines add
  your own keys beside the built-in one, and a key you list with the id
  `we-amp` replaces it. `RulePackRequireSigned` is unchanged.
- Rule packs: the admin page (`/pagespeed_admin/rule_packs`) lists every
  `RulePackFile` of the host in load order, with each pack's id, version,
  publisher, SHA-256, load state, last error, warnings and licence fields,
  and the overlap warnings. `?pack=<id>` picks the pack whose decision log
  is shown. The page also shows `RulePackRequireSigned`.
- Rule packs: `/pagespeed_admin/rule_packs?json=1` returns the same status
  as one JSON document for scripts and monitoring: the configuration, every
  pack, the overlap warnings, the `rule_pack_*` statistics and the selected
  decision-log lines. It carries a `schema` number (`1`) that changes only
  when a key is removed or changes meaning.
- Admin console: a Rule packs view shows the configuration, every pack in
  load order with its state, the overlap warnings, the counters and the
  newest decisions, with filters by pack, action, reason and rule. It
  replaces the console's link to the server-rendered page, which stays
  available.

### Changed

- Rule packs: every `RulePackFile` line of a scope is now loaded, in order.
  Earlier releases used only the last one. In 1.18.0 every pack had the id
  `edge-seo`, so on a host whose lines name two different files the first
  file now runs and the second, the one earlier releases used, is refused as
  a duplicate id. Remove any stray extra `RulePackFile` line before you
  upgrade. A configuration with one `RulePackFile` line needs no change: the
  pack, its id, the decision log path and line format, the counters and the
  admin page's `?raw=1` output are as they were.
- Rule packs on Apache: a `HEAD` response carries the origin's `Link`
  header, not the one the pack writes for `GET`, because the pack edits the
  header while it reads the HTML body. A crawler that probes with `HEAD` can
  see a different canonical than a browser does. Check canonicals with
  `GET`.

### Fixed

- With `hint_preload_subresources` enabled, an author-written `<link
  rel=modulepreload>` hint is now removed when it names a module script that
  has been rewritten (its URL changed), so browsers no longer fetch the
  original module in addition to the rewritten one. Hints for imported
  modules, whose URLs are never rewritten, are kept.

## [2.3.0] - 2026-10-12

### Security

- **Image optimization: some animated images could tie up a server worker
  (resource exhaustion).** Animated image conversion now stops at a
  configurable frame limit. Affects releases up to and including 1.17.0 with
  image conversion enabled. **Update recommended.** Animations above the
  limit are no longer converted; see the breaking-change note under Changed.
- **Envoy filter: dependency updated to Envoy 1.37.6.** It fixes the Envoy
  security advisories published on 2026-08-26. Releases up to and including
  1.17.0 build the Envoy filter against Envoy 1.37.5 or older, which lack
  these fixes. **Update recommended.**
- **The sidecar's build recipe moves the bundled nginx to 1.30.5.** It
  carries the upstream fix for CVE-2026-90439 in nginx's HTTP/3 module. The
  bundled nginx is not built with HTTP/3, so it was not affected; the update
  keeps vulnerability scans clean. Correction: no sidecar package was
  published with this release. The current `WeAmp.PageSpeed.Sidecar` 1.17.0
  bundles nginx 1.30.4. The next package, 2.5.1, bundles nginx 1.30.6,
  which carries the 1.30.5 fix.

### Fixed

- On Apache, a HEAD request or an empty-body HTML response no longer loses the
  origin's `Link`, `Set-Cookie` and other response headers.
- JavaScript minification now handles a comment between the `*` of an object
  or class generator method and its name (for example `{ */* c */await(){} }`).
  Such scripts were previously left unminified when the method was named
  `await` or `yield`; they are now minified like the same code without the
  comment.
- The Debian/Ubuntu package upgrade no longer re-enables the module, or the
  `pagespeed_libraries` and `pagespeed_daemon` confs, that you disabled with
  `a2dismod` or `a2disconf`. They are enabled on a first install or a
  reinstall after removal (the daemon conf is also enabled once when upgrading
  from a release that did not ship it); upgrades and `dpkg-reconfigure` leave
  your choice alone. The package does not restart Apache: run
  `systemctl restart apache2` after the first install. If you removed the
  package with 1.17.0 or earlier and reinstall it, run `a2enmod pagespeed`
  once; newer removals are re-enabled automatically.
- The built-in fetcher no longer takes a `100 Continue` or `103 Early Hints`
  interim response for the final response: the origin's real status and
  headers are used. Before, such a fetch completed with the interim status and
  headers only.
- The log line for a fetch that failed in the built-in fetcher now carries
  libcurl's own explanation and, when a proxy refused the `CONNECT` request of
  an HTTPS fetch, the proxy's answer to `CONNECT`, for example
  `proxy CONNECT response 405`.
- Fetch, rewrite and shutdown deadlines are no longer cut short or stretched
  when the system clock is adjusted.
- On Windows, AVIF conversion (and WebP conversion when a WebP time limit is
  set) is no longer abandoned as timed out right away.
- The release `SHA256SUMS` file lists each downloadable file once, under the
  name it has on the release page, so `sha256sum -c SHA256SUMS` works on the
  downloaded files as they are. Earlier releases could list a file twice, or
  under a name with `~` where the download has `.`.

### Added

- **Rule packs.** The new `rule_packs` filter applies a rule pack, a JSON file
  of rules for the head of your HTML pages, on Apache, nginx and IIS. See the
  rule packs guide.
  - What it does and how to turn it on. A rule can add a missing canonical
    link, title, meta description, hreflang cluster or JSON-LD block and
    remove exact duplicates (`keep`, the default), also remove unusable,
    empty or misplaced copies (`repair`), or make the page carry exactly the
    rule's value (`replace`). A canonical rule can also keep the
    `Link: rel="canonical"` response header in line with the page. Nothing
    else in the page is edited, and applying a pack fetches nothing over the
    network. The pack id must be `edge-seo`; one pack file per server or
    virtual host. The filter is off by default and in no rewrite level: turn
    it on with `EnableFilters rule_packs` and point `RulePackFile` at the
    pack, both in the server or virtual-host scope (Apache:
    `ModPagespeedEnableFilters rule_packs` and `ModPagespeedRulePackFile`;
    nginx: in the `server` block; IIS: at the top level of the site's
    `pagespeed.config`). `RulePackFile` and `RulePackMode` cannot be set in
    `.htaccess`, `<Directory>`, an nginx `location` block or an IIS match
    block; in `.htaccess` such a line makes Apache answer 500 for that
    directory.
  - Modes and enforcement. A pack starts in report mode: it records what it
    would change and serves the page unchanged. A rule changes pages only
    when `RulePackMode enforce`, the site's `mode` and the rule's `enforce`
    all say so. A pack that fails to load leaves the last good pack in use
    (or the filter off when there is none), and the filter is designed not
    to fail a response: a page, or the part of a page, it cannot edit safely
    is left as the origin sent it.
  - Reload and cache signature. A changed pack file is picked up on a
    reload, or by a server process the next time it needs the pack once
    10 seconds have passed since its last check, so processes can disagree
    for up to 10 seconds. Enabling the filter on a server changes its cache
    signature, so that server's cached resources are rebuilt once.
  - Apache early flush. On a host whose pack has a canonical rule with
    `link_header` set to `match`, response headers go out with the first
    body bytes or at the end of the response, not on an early flush, so that
    the `Link` header can still be edited. An origin that flushes its headers
    early to start browser preloads loses that head start on such a host; a
    pack without that rule leaves early flushes alone, except that the first
    response in each server process can still be held until the pack has
    been read.
  - Decision log. Decisions are written to
    `<LogDir>/packs/<pack-id>/decisions-YYYY-MM-DD.jsonl` (UTC dates; repeats
    are suppressed per process; count distinct keys, not lines): about
    50 MiB per day across all server processes (after that the rest of the
    day's lines are dropped and counted), the newest 14 calendar days kept
    (today and 13 earlier), no log when `LogDir` is empty. Do not rotate or
    delete the current day's file. Lines carry the request path with its
    query string and, for removed elements, their values in clear text, but
    no client address, cookies or user agent; files are created mode 0640 on
    Linux and macOS. Treat the log like an access log. Requesting a page
    with `?PageSpeedFilters=+debug` shows a comment before each change the
    pack makes, or would make in report mode.
  - Admin page. A read-only Rule packs page in the admin pages
    (`/pagespeed_admin/rule_packs`), behind the same access restrictions as
    the other admin pages and reachable from the admin console's sidebar. It
    shows, for the virtual host you ask, whether the filter is on, the pack
    file and mode, the pack the answering server process has loaded (id,
    version, publisher, hash, load state, last load error), the
    `rule_pack_*` statistics, two static links, to the packs catalogue and to
    the documentation (the server makes no request for them), and the newest
    lines of today's (UTC) decision log, filtered with `?rule=`, `?action=`,
    `?reason=` and `?limit=` (default 100, up to 1000), or as plain text with
    `?raw=1`.
  - Statistics. `rule_pack_*` statistics, per virtual host with
    `UsePerVHostStatistics on`, for pack loads and load errors, pages
    evaluated, modified and that would be modified, pages skipped (host not
    listed, no head, malformed head, not rewritable, size limit), decisions
    applied and that would apply, late elements removed and left in place,
    `Link` header changes, and decision-log lines written and dropped. There
    are no per-rule counters; the decision log has the per-rule detail.
  - Limits. A pack loads only within 1 MiB, 200 rules and 50,000 table
    entries. A page gets at most 64 KiB of added content, and a value longer
    than 2,048 bytes for a URL, 300 characters for a title, 1,000 characters
    for a description or 16 KiB of expanded JSON-LD is not applied. The full
    list is in the rule packs guide.
  - Signed packs. A pack file may carry an Ed25519 signature in a `.sig`
    sidecar; `RulePackTrustKey` names a trusted publisher key and
    `RulePackRequireSigned` (off by default) refuses a pack without a valid
    signature. With `RulePackRequireSigned` off, a pack without a valid
    signature still loads and logs a warning once per file version per
    server process; a second warning gives the reason when a signature file
    is present but fails its check. Six `rule_pack_*` statistics count the
    outcomes, and `tools/rule-packs/sign-pack.sh` in the source tree signs
    and verifies packs. See the "Signed packs" section of the rule packs
    guide.
  - Licence fields. The `pack` object may carry a `license` object with an
    `entitlement` name, an `expires` date (`YYYY-MM-DD`) and a `terms` URL
    (`https://`). The module checks their format and writes them to the
    server log (at info level) once per pack version per server process,
    when that version is first used; they are informational and do not
    change what the pack does. The top-level key `signature` is reserved; a
    pack that uses it does not load.
- Each release now also publishes its software bill of materials (SPDX) and
  its vulnerability exploitability statements (OpenVEX) as release assets,
  `pagespeed-1.1-<version>.spdx.json` and `pagespeed-1.1-<version>.vex.json`.
  They are signed like the packages and listed in `SHA256SUMS`.
- The nginx module tarball and the legacy IIS zip now carry `LICENSE`,
  `NOTICE` and `THIRD-PARTY-NOTICES` at the top of the package directory, as
  the deb and rpm packages already do.

### Changed

- **Breaking: the optimizer daemon no longer serves HTML on Apache, nginx and
  IIS.** Every HTML response is rewritten by the module's filter chain. CSS,
  JavaScript and images are served by the daemon as before. On a host with
  the daemon enabled, the `ipro_daemon_fallthrough` statistic now rises on
  HTML requests, and HTML no longer gets the optimizer's own HTML
  improvements (such as critical CSS and LCP hints); it keeps the module's
  own HTML rewriting.
- **Breaking: animated images above a frame limit are no longer converted.**
  An animated GIF with more frames than `ImageMaxAnimatedFrames` (default
  200; 0 or a negative value disables the limit; it can be set in the
  server, virtual-host or directory configuration, but not through query
  parameters or request headers) is served unconverted. Animations with more
  than 200 frames are therefore no longer converted unless you raise or
  disable the limit.

## [2.2.0] - 2026-10-06

### Security

- **nginx: certain requests could make a worker process exit (denial of
  service).** An unauthenticated request could cause an nginx worker process
  to exit; nginx restarts the worker, but requests it was serving are lost.
  Affects the nginx module in releases up to and including 1.16.0. **Update
  recommended.**
- **Apache: certain requests could make a child process exit (denial of
  service).** A request could cause an Apache child process to exit; Apache
  replaces it, but requests it was serving are lost. Affects releases up to
  and including 1.16.0. **Update recommended.**
- **Information disclosure between sites on per-host admin consoles.** A
  per-host admin console's cache cooldown list could include entries that
  belong to other sites on the same server. A per-host console now lists
  only its own site's entries; the full list stays on the whole-server
  console. This matters where per-host consoles are given to different
  people. On IIS and Envoy a per-host console lists no cooldowns for now.
  Affects 1.16.0 with the optimizer in use. **Update recommended.**
- **HTML rewriter: some pages could make a server worker process exit (denial
  of service).** Some pages served through the rewriter could make the server
  worker process handling them exit, losing the requests it was serving.
  Affects releases 1.15.0+r20 through 1.16.0. **Update recommended.**
- **nginx: access restrictions on the admin, statistics, console and message
  pages.** This release addresses an access-restriction bypass affecting these
  pages in the nginx module and updates the access-restriction example in the
  packaged snippet and the documentation. Affects the nginx module in releases
  up to and including 1.16.0 where access to these paths is restricted in
  the nginx configuration. **Update recommended.** After updating, replace your
  access rules for these paths with the updated example, in every `server`
  block; rules already in your configuration are not changed by the update.

- **nginx: cache integrity in in-place resource optimization.** A request
  could affect what in-place optimization stores and serves to other visitors.
  Ordinary page and resource requests behave as before, and the admin pages,
  beacons, cache purge, `.pagespeed.` resources and HTML rewriting are not
  affected. Affects the nginx module in releases up to and including 1.16.0
  with in-place optimization enabled (the default). **Update recommended.**

- **nginx: information disclosure in in-place resource optimization.** In some
  nginx configurations, in-place optimization could make content available
  that the configuration does not expose directly. Affects the nginx module in
  releases up to and including 1.16.0 with in-place optimization enabled (the
  default). **Update recommended**, and flush the PageSpeed cache once after
  updating (touch `cache.flush` in the `FileCachePath` directory, or purge `*`
  when `EnableCachePurge` is on) so that entries recorded by earlier releases
  are dropped.

- **Admin console hardening.** Actions in the admin console can no longer be
  triggered from other sites, and admin responses are hardened against use
  from other sites. Affects releases up to and including 1.16.0 where the
  admin console is reachable beyond loopback. **Update recommended.** Scripted
  purges and some monitoring probes need a change: see the breaking-change
  notes under Changed and the documentation.

- **The bundled HTTPS fetch library is updated to curl 8.22.0.** This
  addresses nine curl vulnerabilities published on 2026-09-02
  (CVE-2026-19931, CVE-2026-18924, CVE-2026-82209, CVE-2026-80229,
  CVE-2026-80230, CVE-2026-80231, CVE-2026-80255, CVE-2026-82208 and
  CVE-2026-13608), every one of which curl's own vulnerability database
  records as fixed in 8.22.0. No exploitation is known; update recommended.

### Fixed

- Envoy: hardened the filter's request-header handling.
- With the optimizer in use, a stylesheet or script whose optimized copy had
  gone missing from the optimizer's cache was served unoptimized until the
  URL was purged. On Apache and nginx the module now notices when it serves
  the stored original of such a URL and asks the optimizer to optimize it
  again, about once per URL every 10 seconds per server process; the
  response itself is unchanged, and content the optimizer leaves
  unoptimized on purpose is not asked for. On IIS nothing is asked for yet.
  This takes effect with an optimizer that includes the matching fix, which
  also optimizes such a URL again on its own when the stored original
  expires; an older optimizer ignores the request. When the optimizer runs
  with gzip compression turned off, the module cannot recognise such a URL
  and does not ask; it is optimized again when its stored original expires.
  Images are not covered. Two statistics count the requests:
  `ipro_daemon_heal_notified` and `ipro_daemon_heal_notify_failed`.
- With the optimizer in use, purging the optimizer's whole cache left the
  web server on the deleted cache file: nothing was optimized any more, and
  copies stored before the purge could still be served, until the web
  server was restarted. The module now notices within a second that the
  optimizer replaced its cache, stops using the old file at once (requests
  are answered by the origin meanwhile) and opens the new one, at the cache
  size the optimizer uses now. In the ordinary case no restart is needed. On
  IIS a full purge still needs an application-pool recycle: Windows usually
  cannot delete a cache file that worker processes hold open. A worker
  process that starts
  after the optimizer was given another cache size now opens the cache at
  that size too, instead of the size the server read when it started. A
  cache file kept from an earlier cache format is left alone and does not
  get in the way. Whenever the module cannot be
  sure it is on the optimizer's current cache file it does not use the
  cache. Before every open it checks that the optimizer's cache file is
  there, and afterwards that the open did not create one; if it did, or a
  file changed during the open, that worker process logs one error naming
  the files, stops using the optimizer's cache until it is recycled, and
  leaves every file in place (the module deletes nothing). A worker process
  also stops using the cache until it is recycled, or the web server is
  restarted, in these cases: a second full purge lands in the few
  milliseconds in which it is opening the cache after the first; the
  optimizer stays unavailable after a purge for longer than the usual
  retries; two cache files of the current format are present after a purge;
  or it has followed four full purges (below). The old file stays open in
  each worker process until that process ends, because a response still
  being recorded may use it: every full purge therefore keeps one more
  cache file's worth of disk space in use on the host, and of address
  space in each worker process for each virtual host that uses the
  optimizer, until the worker processes are recycled. A virtual host in a
  worker process follows four full purges this way. At the fifth it stops
  using the optimizer's cache in that process (requests are answered by the
  origin) and logs one error; at that point up to five times the configured
  cache size of disk is held, and as much address space per virtual host
  in each worker process. Reloading or restarting the web server releases
  it. Sites that purge the whole cache routinely should reload the web
  server along with it.
- With the optimizer in use, an optimized copy the optimizer wrote at the
  same moment the module recorded the same URL's original could be dropped
  from the shared cache without any error, and the URL was then served
  unoptimized. The bundled cache library now notices that another process
  changed the entry between a write's two steps and redoes the write. The
  optimizer needs the matching version for its own writes: a process still
  on the older library can drop a copy the same way, so update the module
  and the optimizer together. The cache's on-disk format is unchanged and
  nothing needs to be configured. The same library update stops every open
  cache from starting a background monitor thread and an idle worker
  thread that never had work, closes a moment right after an entry was
  recorded again in which the in-memory tier could briefly serve the
  entry's previous version, and makes it safe for a process to exit while
  a cache is still open.
- **Apache and nginx: a worker process could hang right after it started
  and keep its slot.** The server's parent process keeps the module's file
  cache open, and a worker process created at an unlucky moment could start
  with one of the cache's internal locks already taken. Such a worker
  stopped at its first cache lookup that needed that lock. On Apache that
  can be during the worker's own start-up, and then it never served a
  request. It was most visible after `apache2ctl graceful` (which log
  rotation runs): the stuck worker stayed behind, and later graceful
  restarts did not remove it. A full restart of the web server cleared it.
  A worker could also stop the same way while it was shutting down. The
  bundled cache library now finishes its background work before a worker
  process is created. Affects the Apache and nginx modules in 1.15.0 and
  1.16.0. Update recommended.
  The same library update makes it safe to stop the file cache while other
  threads are still reading from or writing to it, which in the module
  happens only while a worker process shuts down; a write that comes too
  late is dropped. It also fixes a crash at exit in builds that hash cache
  keys with OpenSSL; the module's builds use the hash of their bundled TLS
  library and were not affected. The cache's on-disk format is unchanged,
  the existing cache is kept, and nothing needs to be configured. IIS and
  Envoy are not affected.
- `prioritize_critical_css` no longer trusts what browsers reported when it
  does not describe the page any more. After a deploy that adds rules, the
  new rules are kept in the inline block until a browser has reported on
  them, and the page's stylesheets stay blocking until the first such
  report arrives (a few page views); a report that was requested before the
  change is ignored. A report that had to be cut short because the page has
  more matching selectors than one report can carry is no longer taken for
  a complete one: such a page keeps blocking stylesheets until a complete
  report arrives (see the `beacon_overflow_count` statistic). Previously
  rules could be missing from the first paint in both cases until the full
  stylesheet arrived. After a page's markup changes without its stylesheets
  changing, rules that newly apply can be late until a visitor's browser
  reports on the new markup; the module now asks for a report again after
  about a minute by default (twelve `BeaconReinstrumentTimeSec`, it was a
  hundred), and at once after a report that shows a rule newly applying;
  when the visitor who is asked does not report, the wait is longer.
  Reports collected by earlier releases are not reused, so after updating
  each page is optimized again once its visitors' browsers have reported.
  Browsers are no longer asked about the selectors of inline `<style>`
  blocks, which the filter leaves as they are: a page whose inline blocks
  differ from one response to the next (generated class names) is therefore
  optimized like any other, and a page with inline blocks only is not
  instrumented.

- **Apache: reports from phones and tablets are used.** The module keeps
  what browsers report for `prioritize_critical_css` and for the filters
  that use critical-image reports (such as `prioritize_critical_images`)
  per device class: phone, tablet and desktop. On Apache every page view was
  treated as a desktop one when that data was looked up, while a report was
  filed under the class of the browser that sent it. Reports from phones and
  tablets were therefore ignored, and those visitors were served
  critical-CSS and critical-image data computed from desktop browsers; a
  site visited mostly from phones could stay on blocking stylesheets for a
  long time, until a desktop browser happened to report. Page views are now
  looked up under the visitor's own device class, as on nginx, IIS and
  Envoy, which were not affected. After updating, an existing Apache site
  sees phones and tablets warm up once: their pages get ordinary stylesheets
  and ordinary image handling until the first report from a browser of that
  device class arrives, normally within a few page views. Desktop page views
  are not affected, and no page is shown without its styles at any point.

- **A refused optimizer cache now shows in the admin console's message
  history.** When the web server starts with in-place optimization off
  because it cannot use the optimizer daemon's cache (for example after an
  upgrade left the two cache layouts out of step), Apache and nginx logged
  the reason only to the web server's error log: the check runs before the
  message history exists. Each serving process now repeats the reason once,
  as a warning, where the admin console can see it.

- **CSS parser diagnostics for unsupported modern syntax no longer flood the
  web server's error log at the default log level.** The legacy parser emits
  one verbose note per declaration it cannot interpret (for example
  `color-mix()`, `calc(var(--x))` or `margin-block-*` values); those notes
  were reported as ordinary info-level messages, so a site using modern CSS
  could generate thousands of error-log lines per day even at `LogLevel
  warn`. Verbose diagnostics now appear at debug level only, and only where the server provides a log sink for them.

- **A resource fetch that times out, cannot connect or is answered 5xx is
  remembered for ten seconds, not five minutes.** When the module could not
  fetch the original of a `.pagespeed.` resource because the origin stalled,
  the failure was recorded like a missing file: a made-up 404 from the fetcher
  counted as a real one, so one five-second stall turned into a five-minute
  404 for that resource (and the in-place optimizer remembered a 5xx for as
  long). Such failures describe the origin's condition at that moment, not
  the resource, and are now retried after ten seconds. A 404 or 410 the
  origin actually sent is still remembered for `MetadataInputErrorsCacheTtlMs`
  (five minutes by default).

- **IIS: the user-mode cache time-to-live for optimized resources is now
  applied.** It was left unset while the kernel-mode value was overwritten.

- **Apache: option response headers such as `PageSpeed: off` no longer reach
  the client when they switch optimization off for a response.** They are a
  server-side control channel.

- **nginx: option response headers such as `PageSpeed: off` no longer reach
  the client.** They are a server-side control channel.

- **Remote configuration is applied only from a successful response.** A
  `RemoteConfigurationUrl` answered with any status other than 200 (or a 304
  revalidating the cached copy), for example 403 or 410, is no longer applied,
  even when its body is a valid configuration.

- **Remote configuration keeps its last good copy when a refetch fails.**
  Once the cached configuration expires, a refetch that fails (an error
  status or an unreachable server) no longer drops it: the last good copy
  keeps applying, for up to one day past its expiry, until a refetch
  succeeds. `ServeStaleIfFetchError off` turns this off.

- **The console's Graphs page no longer re-requests its data continuously.** It re-armed its own poll after every response and issued hundreds of requests per second for as long as the page was open; it now polls every 5 seconds. Update recommended where the console's Graphs page is used.
- **The nginx module's message-history endpoint returns the same JSON as the
  Apache and Envoy modules** instead of an HTML page.

- **IIS: the message-history endpoint is served, and IPv6 loopback counts as
  local for the admin pages.**

- **The admin console's daemon panels are reached only as
  `v1/daemon/<endpoint>` directly under the admin path, and a daemon endpoint
  can never reach the module's own admin pages.** The admin path may be
  mounted at any depth (for example `/alt/admin/path`).

- **The admin console's daemon panels now say why the optimizer is
  unavailable** — not configured, unreachable, or an optimizer version
  without the endpoint — instead of one generic message.

- **The global admin console's graphs and console pages now plot the
  aggregate, not the serving vhost.**

- **Apache: the module warns at startup when a virtual host cannot get its
  own statistics** (per-vhost statistics enabled, but the host carries no
  ModPagespeed directive) and says how to fix it.

- **IIS: the installer's permission grants on the cache and logs directories
  now take effect.** The installer is meant to give the IIS worker processes
  (`IIS_IUSRS`, and `NETWORK SERVICE` for older application pool setups)
  modify rights on `C:\ProgramData\We-Amp\PageSpeed\cache` and read and
  write rights on its `logs` directory. Those grants failed silently on every
  install, so both directories kept only the rights they inherit from
  `C:\ProgramData`. Most installs worked anyway, because an application pool
  identity can create files there through the inherited rights; an install
  where those inherited rights had been tightened got the
  `cache-path-not-writable` diagnostic page instead. Installing or repairing
  this release applies the grants.

- **Apache: a start refused because the module's cache volume did not match
  the optimizer daemon's no longer leaves its own file behind.** When opening
  the daemon's cache volume at the size the daemon publishes would create a
  second volume file, the server still refuses to start — and now removes the
  file that attempt created, or says what became of it: still there, not
  confirmed gone, or left in place because another user or process holds it
  (most likely the daemon's own new volume, which must not be removed).
  Before, the file always stayed, and the next start attached to it without
  refusing and ran on a separate cache the daemon never reads. If a start
  with 1.16.0 refused with "created a SECOND volume file (…)", stop the
  optimizer daemon, remove the file that message named, then start the daemon
  and then the server.
- **Apache with the optimizer daemon: stylesheets and scripts served from the
  daemon's variants no longer re-notify the daemon on every request.** Every
  such response was classed a fallback and asked the daemon again for a
  variant it already had: one notification per request on the request path,
  answered and logged by the daemon each time, and an
  `ipro_daemon_fallback_notified` counter that climbed with traffic instead of
  signalling real fallbacks. Responses were correct and do not change; images
  were not affected. Affects the Apache module with `DaemonSocketPath` and
  `DaemonVolumePath` set.
- **IIS: `UseEventLog on` writes to the Windows event log again.** In
  previous releases the directive parsed and did nothing: the module wrote
  no entry under the `PageSpeed` source at all. It now writes the module's
  warnings and errors there, one entry per distinct message per worker
  process and at most a thousand of them, with informational messages left
  out (they are per-request). A fatal is written whatever the directive
  says. With the directive off or absent, the first suppressed warning and
  the first suppressed error each write one entry saying so and where the
  messages can be read instead. Messages from before the directive's value
  is known in a worker process are not written; where the directive sits
  inside a host- or path-matched block, that covers the module's start-up
  messages, which the message history at `/pagespeed_message` carries as
  before. A real fault still reaches the event log: an unreachable
  `FileCachePath`, for instance, writes its error under the `PageSpeed`
  source, which is how an operator tells a quiet log apart from a silent
  one. The event source is not registered by the installer yet, so Event
  Viewer prefaces each entry with a note that it cannot find the
  description; the message itself is intact.

- **nginx: the module's filters run at their intended place in nginx's filter
  chain.** In previous releases the dynamically loaded module ran ahead of all
  of nginx's own output filters instead of immediately before compression.
  What that fixes:
  - An `expires` or `add_header Cache-Control` directive no longer overrides
    the caching headers of rewritten HTML (`Cache-Control: max-age=0,
    no-cache`) or of `.pagespeed.` resources (one year, immutable). Before, a
    location with `expires 1h` made rewritten HTML cacheable for an hour and
    cut optimized resources down to an hour.
  - Responses the module serves carry exactly one `Vary: Accept-Encoding`
    line (uncompressed responses carried two), and `add_header` values are no
    longer added to them a second time — a doubled
    `Access-Control-Allow-Origin` is rejected by browsers. A response whose
    own `Vary` lists `Accept-Encoding` among other tokens states that token
    once as well.
  - Content brought in by SSI includes, `sub_filter` and `addition` is
    optimized with the rest of the page; the module used to see the page
    before nginx expanded it.
  - The module's body filters no longer read static files synchronously on
    the event loop; nginx's copy filter delivers them in memory, as it does
    for its own filters.
  - Responses that in-place optimization is still working on carry
    `s-maxage` (`InPlaceSMaxAgeSec`, default 10) so that shared caches fetch
    them again once optimized; the old position kept this from taking effect.
  `If-None-Match` on `.pagespeed.` resources still answers `304`, and the
  `charset` directive still applies to rewritten HTML. The position applies
  to the dynamically loaded module, which is what the packages ship; a build
  that links the module into nginx statically keeps its previous position.

- **A server start or configuration test can no longer hang on the optimizer
  daemon's socket.** When the daemon directives are set, the module probes
  the daemon's notification socket while the server starts. The probe used a
  connect with no time limit, so a daemon that existed but was not accepting
  connections (stopped, or overloaded) could hold the start or a config test
  indefinitely. The probe now gives up after two seconds, reports that the
  daemon did not accept a connection, and the server starts with in-place
  optimization through the daemon off, as it already does for a daemon that
  is not running. A missing socket, a permission problem and a refused
  connection are reported at once, with the same messages as before. A
  daemon that does not accept costs those two seconds once per start, not
  once per virtual host: the timed-out answer is remembered per socket path
  for ten seconds.

- **Admin console text is readable in the light theme.** Secondary text
  (timestamps, hints, empty states, table headers) and warning and success
  text now meet the WCAG AA contrast ratio in both the light and the dark
  theme; before, several were well below it on white.

- **The Caches page cannot hang on an unusual cache description,** and it
  describes the cache layers correctly (write-through pairs, the shared-memory
  block size, disk-cache tiers, L1/L2 roles). Its views are proper tabs that
  work with the arrow keys, and on a server where cache purging is off the
  purge views are hidden and the page says how to turn purging on.

- **The Graphs page says why it is empty.** It used to report a missing
  graphs endpoint whenever it had nothing to draw. It now tells apart a server
  without graphs, a statistics log with no samples yet, and a log with no
  samples in the chosen range; on the global console it explains that with
  per-virtual-host statistics enabled the whole-server log stops receiving
  samples and links to this host's own console. With the per-interval view on,
  graph titles name the interval (for example "per 1 min interval").

- Graphs JSON reports a counter missing from a statistics-log segment as null
  instead of an invented 0; charts show a gap rather than a dip.

- With per-virtual-host statistics enabled, the whole-server statistics log
  keeps receiving samples, so the whole-server console's Graphs page has
  history again.

- **HTTPS resources that mod_pagespeed fetches from its own server no
  longer fail certificate verification.** For a resource on an origin that
  no domain directive (such as `ModPagespeedDomain`) names, mod_pagespeed
  connects to its own server's IP address and sends the site's name in the
  `Host` header. The serf-based fetcher of earlier releases sent that name
  as SNI and checked the certificate against it. The curl fetcher took both
  from the URL, that is, the IP address: the server presented its default
  certificate, verification failed with curl error 60, and the resource
  stayed unoptimized. When the URL names the server by IP address, the
  fetcher now takes the TLS server name from the `Host` header, as serf did,
  and still connects to that address. This also applies to an HTTPS origin
  that `MapOriginDomain` maps to an IP address. Such an origin must present
  a certificate for the site's name, the name sent in the `Host` header; a
  certificate that names only the IP address no longer passes. Fetches to a
  host name, and fetches through a proxy, are unchanged.

- **HTTPS fetches through a proxy work.** With `ModPagespeedFetchProxy`, or
  a proxy from the environment, an HTTPS fetch goes through a CONNECT
  tunnel. The fetcher took the proxy's answer to CONNECT for the origin's
  response headers and ignored the real ones, so every such fetch ended with
  status 0. The proxy's answer now stays with libcurl.

- **The source tree builds with Bazel when `VERSION` has no `PRERELEASE=`
  line.** A final release's `VERSION` file can leave that line out. The step
  that writes `version.h` then stopped with `PRERELEASE: unbound variable`,
  and the module did not build from source. A missing line now means a final
  release.

- **HTTPS fetches work with a certificate directory alone.** With
  `ModPagespeedSslCertDirectory` set and no `ModPagespeedSslCertFile`, as in
  the configuration the Debian and Ubuntu packages install, the fetcher
  passed an empty CA file name to libcurl, and every HTTPS fetch failed with
  curl error 77 (`CURLE_SSL_CACERT_BADFILE`). The fetcher now uses the
  directory on its own.

- **A server process that dies while holding a shared-memory lock no longer
  hangs every other process.** The mutexes the Apache and nginx modules keep
  in shared memory (metadata cache sectors, statistics, the message buffer,
  named locks) were not robust. When a server child process terminated while
  one of its threads held such a mutex, for example when it was killed by a
  signal or crashed, the mutex stayed locked for good: every thread of every
  process that needed it blocked, and the sites hung until the server was
  restarted. The next process to lock such a mutex now takes it over and logs
  a warning. This needs robust mutexes, which Linux and FreeBSD have; on
  macOS such a mutex still stays locked. A metadata cache sector taken over
  this way is disabled and acts as empty until the next restart, as its
  contents may have been left half-updated. A server that hangs this way at
  the time of the upgrade needs a full stop and start: a graceful restart
  gives the new child processes robust mutexes, but the old, stuck ones keep
  waiting on the old mutexes.

- **A process that dies while reading from the shared-memory cache no longer
  hangs the next writer.** A process or thread that terminated while it
  copied a value out of the cache left that entry marked as being read for
  good, and the next write or delete of the same key waited for it forever:
  the request hung, and an Apache child stuck this way did not exit on a
  graceful restart. A writer now gives up after one second, logs a warning
  and drops the write. That key is no longer kept in the shared-memory cache
  until the server is restarted; it is still served from the file cache or
  the external cache.

- Thanks to [@trcyberoptic](https://github.com/trcyberoptic), who contributed
  the HTTPS fetch, shared-memory and source-build fixes in this release.

### Added

- `CriticalCssAboveTheFoldOnly` (default off) makes
  `prioritize_critical_css` inline only the rules for the first screen, as
  releases since 1.15.0+r18 did. Choose it when the smallest inline block
  matters more than content further down being styled from the first paint.
  Apache: `ModPagespeedCriticalCssAboveTheFoldOnly on`; nginx:
  `pagespeed CriticalCssAboveTheFoldOnly on;`; IIS:
  `pagespeed CriticalCssAboveTheFoldOnly on`. `prioritize_critical_css`
  depends on the beacon and therefore does nothing on Envoy, where this
  setting has no effect either.

- The whole-server admin console has a host lens: a Host selector in the
  top bar (in the menu on a phone) narrows the URL index to one site and the
  Logs timeline to the entries that name it. The lens follows the optimizer's
  own rule for host names: every site the optimizer lists can be chosen —
  names with an underscore and sites configured by address, such as
  `[2001:db8::1]`, included — and a `lens=` link is read the way the
  optimizer names a host (case, a port and a trailing dot do not matter); a
  value the optimizer would never list is ignored. The choice is part of the
  page address, so a link can be shared, and the browser remembers it: while
  the lens is on the console's address always carries it — also after typing
  an address or following a link without it — updated in place, so Back and
  Forward are unaffected and a cleared lens stays cleared. Pages without
  per-site figures say so while the lens is on. Per-host consoles are
  unchanged.
- A per-host console's Savings and Graphs pages show the optimizer's row
  for the site the console belongs to — also when that is the site's
  primary name rather than the name the console was opened under —
  labelled with that name; when the site has no name of its own, or the
  optimizer has no row for it yet, the card stays muted, and the Graphs
  page says its optimizer savings chart covers the whole server. With an
  older module the console matches its own name, as before.
- With an optimizer that reports serve savings per host, the admin
  console's Savings page lists them per site on the whole-server console,
  leads with the selected site's figures when the host lens is on, and —
  on a per-host console — shows that site's own optimizer savings instead
  of only the server-wide total. An older optimizer is told apart and
  nothing else changes.
- With an optimizer package that records serve savings per host, the module
  now names the host each response from the optimizer's cache was served
  for, so the optimizer's statistics — and the admin console — can show
  those savings per site. With an older optimizer package the serve is
  recorded as before, without the host. Apache, nginx and IIS.

- The admin console's Support page has a "Copy diagnostics" action: it copies
  the module and console builds, the optimizer's version, a SHA-256
  fingerprint of the configuration and the last 50 warnings and errors as
  plain text, for a support request. Nothing is sent anywhere; a browser that
  refuses the clipboard shows the text to copy by hand.

- The admin message history can answer grouped by kind of message
  (`message_history?grouped=1`): one row per message template — URLs,
  hexadecimal identifiers and numbers folded, so repeats of one message share
  a row — with its level, how often it was logged and when last, and with
  `window_s=<seconds>` how often within that recent window. The ungrouped
  answer is unchanged.
- Every headline number on the Overview and Savings pages now states the window it counts over — since the module's restart or since the optimizer's — and a freshly restarted optimizer shows a "warming up" marker instead of percentages, with the raw counts kept. Each card carries a scope chip saying whose traffic it covers, the optimizer's server-wide cards are visibly muted on a per-host console with a link to the whole-server view, and the Overview's cache-serve figure is a link into the Savings page carrying its own percentage.

- The Savings page explains each content type with a split of where its traffic went — already optimal (with the resources and original sizes behind that verdict), optimized and served, served compressed, and not yet optimized — instead of showing a bare percentage that reads as zero work; the byte figures say whether they are optimized bytes or transfer bytes of compressed copies. The cache hit rate moved to the optimizer card, is computed over optimizable types only, names how many requests it excludes (not optimizable or not recorded), and keeps the previous all-requests rate with its own label when the module is older than the split counters. A real but tiny saving reads "<1%" instead of "0%".

- The statistics JSON the admin console reads now includes a start-time gauge: when the module's shared statistics were initialised, so every counter the console shows can state the window it counts over. It reads as a gauge and is set once, in the root process.

- The daemon-serve statistics now split by content class: cache serves count per CSS, JavaScript, image and other, and fall-throughs per CSS, JavaScript and image (learned from the origin response, so a fall-through whose type is never known stays only in the total). The existing totals are unchanged, and a cache-serve hit rate over optimizable types can now be computed from them.

- **In-place serving can send the optimizer's stored gzip and brotli copies
  (Apache and nginx, off by default).** With
  `ModPagespeedDaemonServeStoredEncodings on` (nginx:
  `pagespeed DaemonServeStoredEncodings on;`), a stylesheet, script or SVG
  image the optimizer has stored compressed is sent to a client that lists
  `br` or `gzip` in `Accept-Encoding` as that stored copy — with
  `Content-Encoding`, `Vary: Accept-Encoding` and a validator of its own —
  instead of being compressed again on the way out. A client that does not
  list the coding by name, HTML, and resources without a stored copy get
  exactly the response they get today, and so does every request with the
  directive off. With it on, the optimizer's serve statistics count the
  bytes actually sent: `serve_savings.<type>.optimized_bytes` becomes the
  compressed size for these serves, measured against the uncompressed
  original, and `by_encoding` shows how many went out under each coding. The
  default changes to on in a later release. Not available on IIS in this
  release.

- The whole-server admin console can read the optimizer's recent log (GET v1/daemon/logs with validated since/limit parameters); the per-virtual-host console answers it 403, an optimizer without the log endpoint answers 501 endpoint_unsupported_by_daemon, and an answer larger than the proxy accepts is 502 response_too_large.

- The whole-server admin console can page the optimizer's cached-URL index (GET v1/daemon/cache/urls with validated offset/limit/hostname parameters); the per-virtual-host console answers it 403.

- The whole-server admin console can read which cached variants the optimizer holds for a URL (GET v1/daemon/cache/alternates); a cached entry is named by its path, host and scheme (url, hostname, scheme — all required and validated), and a URL the optimizer holds nothing for answers 404 "not_in_index".

- The whole-server admin console can read a cached image variant's bytes (GET v1/daemon/cache/content?url=…&hostname=…&scheme=…&alternate_id=…); only image/png, image/jpeg, image/gif, image/webp and image/avif are served, every response carries content-sniffing, script-execution, framing and cross-origin hardening headers, at most two reads (32 MiB) run at once per server worker process (whatever the number of virtual hosts), and a variant over the 16 MiB cap is an error, never a truncated image.

- **The admin console opens on an Overview page.** One screen says whether the
  module is working and what it has saved, whether the optimizer daemon is
  running, not configured, unreachable or too old for this console, what the
  optimizer saved on the responses it served, and which scope (this virtual
  host or the whole server) the figures cover. Statistics moves to the second
  navigation item; links lead to the detail pages.

- **The Overview raises alerts.** Rules for the optimizer (failing health
  checks, failed cache writes, new errors, compressed origin responses, busy
  threads, saturated connections, a stopped browser, unreachable, or too old
  for this console) and for the module (new resource fetch failures) show as
  a ranked list, errors first, with a link to the page that has the detail.
  Alerts based on counters fire only on an increase between two refreshes and
  stay visible for a minute; a dismissed alert returns only after its
  condition has cleared and come back. No optimizer configured raises nothing.

- The console has a Savings page answering "how much am I saving?": module rewrite savings and optimizer cache-serve savings, each labelled, with a live chart of the savings rate per second. It is reachable at #/savings, in the navigation after Overview, and via g then v.

- The Graphs page draws real time series with axes and time labels: the statistics log's history for the chosen range, with the live poll merged into the same lines. Counters show rates per second once the module names its gauges (gauges always draw raw), a counter reset shows as a gap instead of a spike, an idle or missing log no longer blanks the page while live counters exist, and long counter lists page through a "Show more" button.

- The daemon cache panel's serve savings end in a total row, and the raw counters are one click away behind a disclosure.

- The Statistics page shows when its counters were captured, on builds that report it.

- The whole-server admin console gains a URLs page that pages the optimizer's cached-URL index, with client-side filter and sort of the current page (labelled as such), cooldown badges, and clear explanations when the module or optimizer cannot serve the index or the console is per-virtual-host.

- The whole-server admin console gains a URL detail view: the optimizer's cached variants for one URL with format, quality and content-class badges, freshness, an in-cooldown banner, and image previews loaded two at a time (a busy server is retried); the URLs page rows and the Cache page's lookup result link to it.

- The URL detail view can compare a cached variant with its original in an accessible before/after diff: a keyboard-operable slider (arrow keys, Home/End) and a manual blink toggle.

- **IIS: the optimizer, installed with the module and off until you turn it
  on.** The IIS installer now also installs the PageSpeed optimizer as the
  Windows service `WeAmpPageSpeedOptimizer`, disabled, under its own virtual
  account, with its cache volume directory and log. Turned on and pointed at
  with the `DaemonSocketPath` and `DaemonVolumePath` directives, it takes over
  in-place optimization: the module records each eligible resource, the
  optimizer builds optimized variants of it, and the module serves the variant
  that fits each client from the optimizer's volume. The optimizer needs no
  Visual C++ runtime. An upgrade or repair keeps an optimizer you turned on
  running, and keeps the cache size you chose (`OPTIMIZERCACHESIZE`, 1 GiB by
  default). Existing installs that do not turn it on behave exactly as before.
  See `docs/daemon-adapter-iis.md`.

- **nginx: the module can now work with the optimizer daemon.** Point a
  server block at the daemon with `pagespeed DaemonSocketPath` and
  `pagespeed DaemonVolumePath` — the daemon's notification socket and its
  shared cache volume — and the module records each eligible in-place
  response into the optimizer's cache and answers in-place requests from
  the optimizer's variants, as the Apache module does: the optimizer
  builds optimized variants of the recorded resources, and the module
  serves the variant that fits each client from the optimizer's volume.
  The daemon relationship is resolved in the master process and the cache
  volume is opened once per worker process; nothing on this path blocks
  nginx's event loop. With both directives unset the classic in-place path
  is unchanged. See `docs/install-nginx.md`.

- **The admin console says when it cannot reach the server.** A banner above
  the page names the problem, says when the figures on screen were last
  refreshed, and offers "Retry now"; the page keeps its last data and retries
  on its own, less often the longer the outage lasts. The top bar shows
  "connected" or "reconnecting" instead of a fixed "running". An unreachable
  optimizer daemon stays a panel state and does not raise the banner, while a
  reverse proxy or load balancer answering with its own 502/503/504 counts as
  an outage, so the banner holds steady behind a gateway too. Requests
  that get no answer within 15 seconds count as unanswered.

- **Messages can be opened filtered by severity.** A link such as
  `#/messages?level=error` opens the Messages page showing errors and anything
  more severe; the Overview's fetch-failure figure and alert open it at
  warnings and worse. Each message now shows its time once (in the browser's
  time zone, with the server's UTC time on hover) instead of twice.

- **Keyboard shortcuts in the admin console.** `?` lists them (also from the
  new button in the top bar), `r` refreshes the page's data, `/` jumps to the
  page's search box, and `g` followed by a letter opens a page (for example
  `g s` for Statistics, `g d` for Daemon Status). They never fire while typing
  in a field or with Ctrl, Alt or Cmd held.

- The statistics JSON now reports the console scope, the instance's host identity, a capture timestamp, and which counters are gauges; counter names are escaped, and a reply with no plain variables is no longer invalid JSON.

- The statistics JSON includes the timed counters (such as num_rewrites_executed) as totals since start.

- The per-vhost cache JSON reports backend statistics for the vhost's own cache path; the global view is unchanged.

- Optimizer Logs page in the whole-server admin console (#/logs, "Optimizer daemon" group, shortcut g l): the optimizer's recent log, refreshed every 3 seconds and catching up when the optimizer logs faster than that, with level and text filters, follow mode with jump-to-newest, and markers where entries were dropped or the optimizer restarted. Needs an optimizer and a module that provide the log; otherwise, and on a per-host console, the page explains why it is empty. A control character embedded in a logged message (for example a line break) renders as a visible symbol instead of blank space, and each entry has a visible divider, so one entry's text can never be mistaken for another log line.

- The overview's "Optimizer errors" alert links to the Optimizer Logs page filtered to errors, and the Messages and Optimizer Logs pages cross-link so an operator can tell the module's own log from the optimizer daemon's.

### Changed

- The Apache and nginx modules no longer leave any symbol of their bundled
  TLS library for the web server to resolve, and no longer export internal
  linker-section symbols. This is now verified for every release.

- `prioritize_critical_css` fetches each full stylesheet from the place its
  `<link>` had in the page instead of discovering it only after the page has
  been parsed: the stylesheet is preloaded there and takes effect there as
  soon as it has arrived, so the full styles land sooner and the order in
  which a page's rules apply is exactly the page's own. A `<noscript>` copy
  of the link follows each preload. Inline `<style>` blocks are now left in
  place and complete (one that contains an `@import` therefore blocks as it
  does without the filter), and alternate, print-only and `<noscript>`
  stylesheets are no longer moved. `@keyframes` now stay in the inline
  rules, so animations start with the first paint. A stylesheet keeps its
  ordinary blocking `<link>` when it still has an `@import` the server could
  not merge into it, when nearly all of it would be inline anyway, or when
  its `<link>` carries an event-handler attribute, a `title` (a named set
  of stylesheets) or `disabled`. The
  `<noscript class="psa_add_styles">` blocks at the end of the body are
  gone; a page script that looked for them finds the deferred stylesheets
  as `link[data-pagespeed-deferred-css]`. The small inline script that
  turns the stylesheets on now sits ahead of the first of them instead of
  at the end of the body, and turns on whatever is in the page whenever it
  runs; if something in front of the server delays inline scripts, the
  full styles arrive when it does. Content a script adds while the page is
  loading takes its rules from the full stylesheet.
  If the stylesheet request fails, the link becomes an ordinary stylesheet
  link at once, as on a page without the filter; a browser without preload
  support gets the stylesheet when the document has been parsed.

- `prioritize_critical_css` now inlines the rules for everything in the
  page, not only for the first screen. Since 1.15.0+r18 only rules whose
  selectors matched in the first screen were inlined, so on a slow
  connection content further down could be shown partly styled, and then
  move, while the full stylesheet was on its way. The inline block is
  larger for it (on a long
  page with a 110 KB stylesheet: about 58 KB instead of 46 KB, about 1.6 KB
  more compressed, estimated). A selector a visitor's browser cannot parse
  is now treated as needed. Pages pick the new rule up as visitors' browsers
  report again; see `CriticalCssAboveTheFoldOnly` to keep the smaller block.
  What the inline rules cover is the page as visitors' browsers last saw
  it: content a script adds while the page is loading takes its rules from
  the full stylesheet, and for pages whose markup differs from visitor to
  visitor under one URL the filter is best left off. The browser reports
  which rules the page uses once it has loaded, so content that a script
  removes, hides or gives other class names before then (a loading overlay,
  a `loading` class on the body) can be painted without the rules that
  applied only to its earlier state, until the full stylesheet arrives.

- Admin console layout: the sidebar always runs the full height of the
  window, the top bar and every row of buttons, filters and toggles use one
  even spacing and one control height, and "whole server" / "this host"
  chips and the top bar's console label appear only where they tell the
  two scopes apart.
- Admin console pages now use the full width of the window and line up
  with the top bar: cards, charts, statistics groups and the optimizer
  status sections share the width in columns, tables use it in full, and
  text keeps a readable line length. Rows of controls are grouped, the
  sidebar highlights the whole row of the current page, and buttons inside
  list rows use one compact size.
- Serve savings per host now name only a host name the server's
  configuration lists for the site that served the response: the
  request's host when it is one of the site's exact names (Apache
  `ServerName` or `ServerAlias`, nginx `server_name`), otherwise the site's
  own primary name. A request that reached a site through a wildcard alias,
  a regular expression, or because the site is the default one, counts under
  that site's name, and a host name a visitor sends is never listed on its
  own. A site reached under several exact names has one row per name used.
  On Apache a site is listed under its `ServerName` only when its
  configuration states one; a virtual host (or a main server) without a
  `ServerName` of its own, on any address, records its serves under
  "other", whatever name httpd derives for it (a request for one of its
  exact `ServerAlias` names still counts under that name). The same holds
  for any site without a usable name of its own (nginx `server_name _;`,
  or only wildcard and regular-expression names): give each virtual host
  its own `ServerName` to have it listed. Apache and nginx; on IIS every
  serve is recorded under "other" for now, as the module does not yet read
  IIS site bindings.
- A per-host admin console now receives only its own site's row of the
  optimizer's serve savings per host (v1/daemon/stats); every other site's
  serves are added to "other", so the figures still add up, and the
  whole-server console's answer is unchanged. When the optimizer's answer
  cannot be read, a per-host console is told the optimizer is unreachable
  instead of being sent the answer as it was. A per-host console opened
  under one of a site's exact names sees the row of that name. On IIS and
  Envoy a per-host console shows no per-site row.
- The admin console's three optimizer pages (status, back-pressure, cache)
  are one "Optimizer status" page with Health, Load and Cache sections; old
  links and bookmarks land on the matching section.
- The admin console's sidebar is grouped as Overview, Savings, URLs; Module
  (Statistics, Histograms, Caches, Configuration); Optimizer (Status, Logs);
  Help. Each entry shows its keyboard shortcut. Graphs is a view of
  Statistics, and the old Console page's address opens Statistics with its
  "Δ since open" column on.
- The admin console's Messages and Optimizer Logs pages are one "Logs"
  page: the module's messages and the optimizer's log on one timeline,
  newest first, with a source filter, one level filter, repeats grouped per
  source (one tick shows every entry) and dates on every time. The
  optimizer's log on its own with grouping off is the live stream it was
  before: oldest to newest, following the newest entry, with "Jump to
  newest" and its restart and gap markers. Links to the old Messages page
  keep their level and open the module's messages.
- The admin console's Graphs view opens on six charts — in-place
  requests, module and optimizer savings per second, the optimized-copy hit
  rate, resource fetch failures and the optimizer's jobs in progress — with
  history from the statistics log where it has one. "Add a counter" puts
  any other counter next to them (the address keeps the choice), charts
  without data yet are listed instead of drawn empty, and every counter is
  one link away.
- The admin console's Overview lists findings instead of a single health
  line: each says what is wrong, how to fix it and where to read more, worst
  first — among them the admin pages being reachable from another address,
  the optimizer's cache not being in use, a recently started or briefly
  unreachable optimizer, a development build, and the warnings logged in the
  last 15 minutes, grouped by kind. A finding can be acknowledged; it then
  waits in a collapsed group, and returns if its condition clears and comes
  back. The summary line counts the findings, those that need action and
  the warnings and errors logged in the last 15 minutes. With nothing to
  report, the Overview says "No findings" and since when its counters run;
  when the message log cannot be read it says the findings are unavailable
  instead.
- The admin console's Messages page shows warnings and errors by default
  (Info is one tick away), folds repeats of one message into a single row
  with a count and the time of the last one — the individual entries are a
  click away —, no longer repeats the severity inside the text, and turns
  http and https addresses in messages into links.
- The admin console's Optimizer Logs page shows the date with each time.
- The console now shows one consistent set of versions: the About page and the keyboard-shortcuts dialog list the module build (with a visible warning when it was built with uncommitted changes), the optimizer's version and commit, and the console build; the top bar shows the friendly tag form of the module build with the full build stamp in its tooltip, instead of the long stamp itself. Overview, Savings and About now use the same page header, content width and number formatting as the rest of the console.

- The Savings chart's title now names the window and sample interval its data actually covers ("Last 6 min · 10 s samples") instead of a fixed "last hour", the y-axis carries a bytes-per-second unit, a pause in sampling breaks the line instead of bridging it with a straight segment, and the legend moved inside the card showing each series' latest value rather than placeholders under the card border. Charts also expose their summary as text for assistive technology and copy/paste.

- **Breaking: purging through `pagespeed_admin/cache?purge=` with a GET no
  longer works** (it answers 405). Send a POST with the
  `X-Requested-With: XMLHttpRequest` header instead; purge the whole cache
  (`purge=*`) from the global admin page (`pagespeed_global_admin`). Scripts
  can keep using the `PURGE` request method (`PurgeMethod`), which is
  unchanged. A per-host admin page now purges only its own host's URLs: a
  script that purges another host's URL through it must use that host's
  admin page or the whole-server admin page.

- **Breaking for monitoring probes:** the admin console's optimizer status
  paths (`v1/daemon/health`, `stats`, `cooldowns`) answer a request that
  carries a query string with a 400 and a reason code instead of ignoring
  the query string. A probe that appends a cache-buster to
  `v1/daemon/health` must drop it.

- nginx: in-place optimization no longer applies to requests that nginx
  redirects internally. Resources referenced from rewritten HTML are
  optimized as before.

- **nginx: `add_header` and optimized resources.** Responses the module
  generates (`.pagespeed.` resources and in-place optimized responses) do not
  pass nginx's headers filter. They carry the headers of the origin response
  they were made from — including what your `add_header` directives put on
  it — exactly once. A resource read with `LoadFromFile` has no origin
  response to inherit from: use `pagespeed AddResourceHeader` for a header
  that must be on every optimized resource. In-place optimization records the
  response as served, so caching headers set by `expires` or `add_header` are
  what it sees.

- **Admin console chrome now reflects the 2.1 product identity.** The console's
  checked-in copy of the product facts (names, canonical URLs) was behind the
  upstream single source; it is synced and the console bundle rebuilt.

- **The admin console's Configuration page says which scope it shows** (this
  virtual host or server-wide) and can show the options in effect for the
  request, not only the server configuration. The Statistics page names the
  host as well, and a console at a renamed global admin path says it shows
  the whole server.

- **The admin console's Messages page fetches only new messages on each
  refresh** and says that the buffer is process-wide (all virtual hosts).

- **The admin console's histograms are served as data, not as an HTML table
  wrapped in JSON**; the page is lighter and no longer scrapes markup. Tools
  reading the `histograms` endpoint get an array of objects.

- **The admin console refreshes more gently.** Each page makes one request at
  a time, waits longer after each failed refresh (up to a minute), makes no
  requests while its browser tab is hidden and refreshes as soon as it is
  shown again; the Overview does the same when the server does not answer.
  Pages open at the same time share a read that is already under
  way, and a busy answer from the optimizer daemon (another tab reading the
  same panel) no longer shows as a failed refresh. The Caches page keeps
  showing its last data when a refresh fails, like every other page.

- **The admin console is easier to use with a keyboard or a screen reader.**
  The navigation is grouped into Module, Optimizer daemon and Help pages, its
  items are links that mark the current page, and a "Skip to content" button
  leads the tab order. Moving to a page puts focus on its heading and names it
  in the browser tab; every control shows a focus ring; an error that leaves a
  page empty is announced; headings no longer skip levels. If reading the
  configuration fails when the console first opens, it is retried once the
  connection to the server is next seen restored.

- **Daemon Cache shows serve savings per content type, as the module records
  them.** The optimizer serves no page responses itself; the web server's
  module serves optimized responses from the optimizer's cache and records
  each one. The panel now says so, shows responses, original and served bytes
  and the saving for each content type served, and names the types with
  nothing recorded instead of listing rows of zeros. Daemon Status shows each
  health check as "Pass" or "Fail" (with the reason when the optimizer gives
  one) instead of raw JSON, and Daemon Back-pressure explains what the
  "skipped" notification counts mean. A negative byte count from the optimizer
  can no longer make the Overview's saving exceed the original size.

- **Admin console tables work from the keyboard.** Sortable column headers
  on Statistics and Console are buttons and announce the current order, and a
  histogram can be chosen with the keyboard. Statistics shows the counter
  descriptions by default (the choice to hide them is remembered), and on a
  phone counter names wrap between words instead of mid-word.

- **About shows the optimizer daemon's version and a documentation link;**
  it no longer repeats the console's build version. The Support page's text no
  longer ends in a double full stop.

- **Plan for this before you upgrade: the disk cache starts empty again, and
  the optimizer's cache directory moves to `v2`.** The cache library moves
  to on-disk format 8 (CRC-32C checksums). The module's own cache
  (`ModPagespeedFileCachePath`) opens a new file beside the old one, which is
  left on disk for a warm rollback; delete it once you will not roll back.
  The optimizer daemon moves its cache to
  `/var/cache/pagespeed-optimizer/v2` and publishes cache-directory
  generation 2; this module is built for generation 2 and the packaged
  `pagespeed_daemon.conf` points `ModPagespeedDaemonVolumePath` at
  `/var/cache/pagespeed-optimizer/v2/cache`. If you set that directive
  yourself, change `v1` to `v2`: a module and daemon on different
  generations refuse to attach, loudly, and in-place optimization stays off
  until they agree. Install the module and the daemon as the matching pair
  the packages already require.

- **A cache write or delete that loses a cross-process lock wait now fails
  instead of overlapping.** Under heavy write traffic one server process
  could take the disk cache's lock from another process that still held it.
  A process now waits for a live holder; a write or delete that has waited
  250 ms in total gives up. The write is not stored (the entry is fetched
  and written again on a later miss), and the delete is no longer counted
  in `cyclone_cache_deletes` as if it had happened. The same applies to the
  steps a write takes before storing: when the module cannot confirm the
  target slot is empty, or cannot remove the entry already in it, the write
  is dropped instead of stored over the live entry.

- **After the disk cache wraps, entries from the previous lap stay readable
  until overwritten** (wrap retention, now the default), so hit rates no
  longer dip just past a wrap.
- The admin console gets a shared visual foundation: one monospace stack
  (system fonts, no more Courier fallback), tabular digits, one page width,
  and a top bar that stays dark and legible in dark mode.
- The console's pages share one header, width, number format and phone
  layout: statistics group into collapsible families with an optional
  "Δ since open" column (the old Console page now points there), histograms
  gain a unit column and readable digits, the caches and daemon panels drop
  icons and inverted labels for words, message and optimizer-log levels
  share one colour palette, and phones get a closing drawer with card
  tables and page scrolling.

## [2.1.0] - 2026-09-17

### Added

- **Every Linux module package now also carries `THIRD-PARTY-NOTICES`.** The
  Apache module deb and rpm and the nginx module deb and rpm install it next
  to `LICENSE` and `NOTICE` under `/usr/share/doc/<package>/`: the full
  attribution for every statically linked third-party component — license,
  copyright holders, and for the BSD/MIT/Zlib-class licenses the license
  text itself, quoted from the pinned upstream, since those licenses'
  terms require the text to accompany a binary redistribution — including
  the required Independent JPEG Group statement for the statically linked
  libjpeg-turbo. The file is curated from and continuously cross-checked
  against the drift-gated SBOM (`sbom/pagespeed-1.1.spdx.json`) by a new CI
  gate, `tools/sbom/check-third-party-notices.py`, which fails the build
  when the notices and the SBOM disagree in either direction. The root
  `NOTICE` was corrected in the same pass: stanzas for code no longer in
  the tree (serf, the chromium family, closure_library, base64, modp_b64,
  apr_memcache2) were removed, the remaining stanza paths now match the
  live tree layout, and stanzas for the vendored css_parser (+ its nested
  Lucent `utf` library) and redis-crc were added. The googleurl (gurl)
  dependency moved from `WORKSPACE` into `bazel/repositories.bzl` so this
  chain covers it; it had shipped statically linked with no attribution the
  gate could see.

- **Every module package now carries the license text and the attribution
  notices.** The Apache module deb and rpm (including the cPanel EasyApache 4
  build), the nginx module deb and rpm and the IIS installer include the
  Apache License 2.0 text (`LICENSE`) and the attribution notices (`NOTICE`):
  under `/usr/share/doc/<package>/` on Linux, next to the module DLL on
  Windows. Previously only the NuGet package shipped them.

- **The module deb and rpm packages now install the daemon configuration.**
  `pagespeed_daemon.conf` — `/etc/apache2/conf-available/` on Debian/Ubuntu
  (enabled by the package with `a2enconf`, a dpkg conffile) and
  `/etc/httpd/conf.d/` on the Red Hat family (`%config(noreplace)`) — sets
  `ModPagespeedDaemonSocketPath` and `ModPagespeedDaemonVolumePath` to the
  optimizer package's defaults inside `<IfModule pagespeed_module>`, so an
  upgrade from 1.15 reaches the daemon without hand-editing. The name sorts
  after `pagespeed.conf`, which on the Red Hat family is the file that loads
  the module. Existing hand-written directives keep working; where both set
  the same directive the packaged file, read later, is the effective value.

- **The module now records the serve-time bandwidth savings it produces into
  the optimizer daemon's statistics.** In the topology where the daemon only
  writes optimized variants and the module serves them in place, the daemon
  never answers a request itself, so its serve-savings counters (original vs
  optimized bytes and hit counts, per content type) previously stayed at zero
  forever. The module now records each optimized in-place serve through the
  daemon's published client interface, so those counters reflect real traffic
  and the daemon cache console panel has live data in this topology.
  Only serves of worker-produced optimized variants with a recorded origin
  size are counted, matching the gate the daemon's own front ends apply.

- **The admin console can now show the optimizer daemon's status, cache
  statistics, and back-pressure state.** Three read-only endpoints under the
  admin path — `v1/daemon/health`, `v1/daemon/stats`, and
  `v1/daemon/cooldowns` — proxy the daemon's management API over its unix
  socket, configured with the new `DaemonApiSocketPath` directive
  (Apache/nginx/Envoy; default `/run/pagespeed-optimizer/api.sock`, empty
  disables). The proxy is read-only by construction: GET/HEAD only, the
  upstream path comes from a fixed allow-list, and no client query string,
  headers, or body reach the daemon. When the daemon is unreachable the
  endpoints answer 502 so the console panels can render that state.

- **The admin console now shows the optimizer daemon alongside the module.**
  Three read-only panels — daemon status (health, version, uptime, checks,
  browser-analysis state), daemon cache (entries, size, serve-savings
  counters), and daemon back-pressure (thread-pool occupancy, dropped
  notifications, cache cooldowns) — poll the daemon's management API through
  the module's `/v1/daemon/` endpoints. When the daemon is unreachable or not
  configured the panels say so plainly; the module's own pages are unaffected.

- **The admin console's navigation now carries a dismissible Support panel**
  pointing at support subscriptions; the dismissal is remembered.

### Changed

- **The admin console's product-facts data no longer carries the retired
  license pricing.** The console now syncs its facts copy verbatim from
  `shared/product-facts.mjs` at the pagespeed-optimizer repo root — the
  identity-only, pricing-free module (names, canonical URLs, the one
  product statement, the support-terms URL) that replaced the website's
  much larger facts file as the sync source. The per-site license ladder,
  its dollar figures and the launch-promo metadata are gone from the
  shipped copy. The console UI is unchanged: it renders only product names
  and URLs from this file, and the rebuilt `admin_console.html` differs
  only in its version stamp.

- **Plan for this before you upgrade: the disk cache starts empty.** This
  release moves to a new on-disk cache format. The new binaries open a new
  cache file instead of converting the old one, so every deployment begins
  with a cold cache that refills as traffic arrives. Nothing is lost that
  cannot be rebuilt and no configuration change is needed, but expect a
  temporary drop in cache hit rate and a matching rise in origin fetches and
  optimization work until traffic has warmed the cache again — so upgrade at
  a quiet hour if your origin is sensitive to that.

  **Check free space first: the cache directory holds two cache files at
  once.** The previous file is not removed, and the new one grows to the full
  configured cache size as it fills, so the directory needs room for both —
  free space of at least the configured cache size (`ModPagespeedFileCacheSizeKb`,
  or the optimizer daemon's cache size where the daemon owns the volume) on
  top of what the existing cache already occupies. **If the directory is sized
  for exactly one cache file, delete the old file before starting the new
  binary, not after.** On Linux the new file is allocated sparsely, so a
  directory that is too small does not fail at startup — it fills up hours
  later, mid-traffic, as the cache warms. On Windows the space is taken at
  once. Nothing in the product checks free space for you.

  The cache directory holds files named `<cache name>-<format number>-<hash>`;
  the one to remove is the one with the **lower** format number, and it should
  be removed with the server (or, on the daemon topology, the daemon) stopped,
  since a running process holds its file open and the space is not returned
  until it exits. Removing it gives up the warm rollback described next, so on
  a directory with room for both, keep it until you are confident you will not
  roll back.

  Downgrading is safe and warm as long as the old file is still there: an
  earlier binary reopens its own previous cache file untouched.

  **Where the optimizer daemon is in use, upgrade and start the daemon
  first.** The daemon owns the cache volume and the Apache module attaches to
  it; Apache restarted after the daemon package is upgraded but before the
  daemon has restarted and created its new-format volume will refuse to
  start, and say so, rather than quietly running a cache of its own. Starting
  the daemon and restarting Apache clears it.

  **At boot there is nothing to do for Apache, and nothing to do for nginx
  from a packaged 2.1 optimizer onward.** The optimizer service counts as
  started only once its notify socket exists, and is ordered ahead of
  apache2/httpd and — new in 2.1 — nginx, so those web servers are not
  released until the cache volume is there. A host still carrying a 2.0-era
  optimizer package has the Apache-only ordering, so an **nginx** deployment
  that upgrades this module before the optimizer is raced at every boot rather
  than once at upgrade. A web server under any other unit name is not ordered
  against the daemon; add an ordering drop-in. The ordering never makes one
  service require the other — each still starts without the other.

- **The cache now refuses a single object larger than 64 MiB (67,108,864
  bytes).** The cache library enforces a per-object ceiling it previously
  declared but never applied. There is no directive to raise or disable it in
  this release.

  **Most deployments cannot reach it.** `ModPagespeedMaxCacheableContentLength`
  defaults to 16777216 (16 MiB) and is applied to the HTTP cache, so a larger
  response is already excluded long before the new ceiling. You are exposed
  only if you have raised that directive above 67108864, or set it to `-1`
  (unlimited).

  **What you would see.** An affected response is simply never cached. It is
  fetched from the origin on every request — permanently, not as part of the
  post-upgrade warm-up — while everything else caches normally. Each refusal
  increments `cyclone_cache_failures`, and a warning naming the size limit is
  logged (sampled, one in every 1024 write failures).

  **Telling it apart from a genuinely full cache.** A full or unwritable cache
  fails *every* write: `cyclone_cache_failures` climbs with all traffic, the
  hit rate collapses across the board, and nothing new is stored. The size
  ceiling fails only the over-size objects: ordinary pages, scripts, styles
  and images keep being cached and the hit rate for them is unchanged. The log
  message distinguishes the two — an over-size write now says so, where it
  previously reported "cache may be full" and pointed at the one remedy that
  cannot help (enlarging the cache does not raise a per-object bound).

  **If you were relying on caching larger objects,** set
  `ModPagespeedMaxCacheableContentLength` to 67108864 or less. That excludes
  those responses before they reach the cache, so the work of trying is not
  spent on every request; they are then served straight from the origin, as
  they will be in any case.

- License — Apache License 2.0 (was BUSL-1.1). Every feature is available to
  everyone. Every file now carries an SPDX `Apache-2.0` header or is a
  documented exception, verified with Apache RAT (Release Audit Tool).

- The bundled Cyclone cache library, statically linked into every shipped
  module, is licensed under the Apache License 2.0, matching the rest of the
  distribution. `NOTICE` and the SBOM record it.

### Fixed

- **The admin console no longer reports a version stamp that exists in no
  commit.** The console bundle shipped with the product-facts sync carried a
  `-dirty` build stamp because it had been built with uncommitted changes in
  its worktree; the About page and the top bar displayed that stamp. The
  bundle is rebuilt from a clean checkout and now reports the release
  version. Bundle content is otherwise unchanged.

- **A URL whose optimized variants were re-recorded many times could
  permanently stop accepting new ones.** Every re-record used to leave the
  superseded copy linked behind the new one, so the stored chain for that URL
  grew on every refresh while the number of distinct variants stayed put,
  until it reached its limit and every further write to that URL was refused.
  The URL then froze: reads kept succeeding, so nothing looked wrong, but the
  browser was served an increasingly stale version that was never replaced.
  Superseded copies are now unlinked as the replacement is written, so the
  chain no longer grows with refreshes, and a chain that does reach the limit
  resets and accepts writes again instead of staying frozen.

- **A cache volume path whose name ends in a dot now attaches to the
  optimizer daemon's volume instead of disabling in-place optimization.**
  For a trailing-dot name (for example `.../cache.`) the daemon writes its
  volume as `cache-<format>-<hash>.` — the trailing dot is a bare-dot file
  extension — while the module looked for names starting with the whole
  `cache.` stem, a shape the daemon never writes. The module concluded the
  volume did not exist and logged the misleading advice to "start the
  daemon first" while the daemon was running and healthy, silently keeping
  in-place optimization off. The module now mirrors the daemon's filename
  split for the trailing-dot case, so such a volume path attaches like any
  other. Extensionless and ordinary-extensioned paths were never affected.

- **A cache volume path with a file extension now attaches to the optimizer
  daemon's volume instead of disabling in-place optimization.** With the
  daemon directives pointing at an extensioned path (for example
  `.../cache.vol`), the module looked for the volume under a filename the
  daemon never uses, concluded the volume did not exist, and logged the
  misleading advice to "start the daemon first" while the daemon was running
  and healthy — in-place optimization stayed off with no real cause reported.
  The module now recognizes the filename the daemon actually writes, so an
  extensioned volume path attaches like any other. Installations using the
  packaged default path (extensionless) were never affected.

- **An image optimized in place at its original URL no longer permanently
  falls back to serving from the origin once its cache entry ages out.**
  When the optimizer daemon was in use, an optimized URL was served from
  cache only until its freshness lifetime elapsed; after that, every request
  went back to the origin and was never re-optimized, because the optimizer
  treated the URL as already processed. The server now tells the optimizer
  when it declines an aged-out variant for genuine expiry, so the optimizer
  discards the stale variants and rebuilds them from the freshly fetched
  original. Client reloads (Ctrl+F5) and origin `no-cache` responses do not
  trigger this, so a plain browser reload can never evict a URL's optimized
  variants. Affected only deployments running the optional optimizer daemon;
  the classic in-place cache was not affected.

- **A cached WebP or AVIF image selected by one browser's Accept header can
  no longer be reused for a browser that did not advertise the format, when
  the origin spells its Vary header differently.** The cache-validity check
  that keeps format-negotiated images from crossing clients matched the
  entry's `Vary` value byte-for-byte, so two legal origin spellings slipped
  past it: a lowercase `Vary: accept` (header-field tokens are
  case-insensitive) and `Vary: *`. With either, a stored WebP/AVIF response
  could be served to a client whose own request would not have selected it —
  bytes it may not decode. The check now matches the `Accept` token
  case-insensitively and treats `Vary: *` as never reusable as-selected for
  a client that did not advertise the format. Deployments in front of
  origins that emit either spelling should update; nothing changes for
  clients that do advertise the format, and `.pagespeed.` resource URLs
  were never affected (their format is committed in the URL).

### Added

- **The Debian package can declare an exact-version dependency on
  `pagespeed-optimizer`.** `install/debian/build.sh -d <version>` adds
  `pagespeed-optimizer (= <version>)` to the module package's Depends: the
  module serves through the optimizer daemon, and the pair is only supported
  at matching versions, so installs, upgrades, and rollbacks move both
  packages together. Omitting `-d` packages without the dependency (with a
  warning), which keeps synthetic upgrade-test and pre-daemon builds working
  unchanged.

- **Apache now serves optimized responses from the optimizer daemon's cache.**
  With the two daemon directives set, an in-place-eligible request is answered
  from the daemon's shared cache when there is something there to answer it
  with, and the response is recorded only when there is not. Together with the
  recording change below this completes the in-place path over the daemon's
  cache: a response goes in on its way out, and later requests for it come back
  optimized.
  **It is still not the time to enable them**, for the reason under the
  recording entry: a request the cache cannot answer is still recorded, so a
  hot URL whose optimized form does not exist yet is recorded once per request
  per process and superseded copies of its body accumulate.
  What a deployment can observe from the outside:
  - The bytes served are the variant the daemon produced for THIS request's
    capabilities, chosen from the request headers alone. A variant in an image
    format the request did not advertise is never served: if the only variant
    that exists is one this client cannot decode, the request is answered as it
    would have been with no daemon configured at all.
  - When no variant fits, the ORIGINAL — the bytes the origin sent — is served
    from the cache. That saves a trip to the origin; it is not an optimized
    response and is not counted as one.
  - When neither exists, or the entry has aged out, or the client asked for a
    reload, the request is served by the ordinary path exactly as it would be
    on a server with no daemon.
  - `Vary: Accept` is emitted on a response whose bytes were chosen from the
    request's `Accept`, and on a response whose origin negotiates on `Accept`
    itself, and on nothing else. Both matter: the second is what keeps a cache
    in front of this server from handing one client's representation to
    everybody. It is emitted with whichever copy is sent — the origin's own
    bytes, or an optimized one where such a copy exists — because the fact
    that the origin negotiates is recorded with the resource rather than with
    a copy. In practice a resource whose origin negotiates on `Accept` is
    served as the origin's own bytes today: the optimizer deliberately derives
    no optimized copies for one, precisely because they would all descend from
    whichever representation the first requester happened to elicit.
  - Every response served from the cache carries an `Age` saying how old the
    stored copy is, so a cache in front of this server does not add the full
    lifetime again on top of time already spent.
  - Responses carry a **weak** `ETag` derived from the stored entry, and an
    `If-None-Match` carrying one gets a `304`. It is the same tag ModPageSpeed
    2.0's own front end emits for the same entry, so a client that revalidates
    against either gets a consistent answer. A conditional request carrying the
    ORIGIN's own `ETag` does not match it — that tag is for a different
    representation — and gets the full response once.
  - `Last-Modified` is emitted only when what is served is the origin's own
    bytes, and an `If-Modified-Since` is answered on exactly those responses.
    An optimized variant is not the representation the origin's validator
    describes, so it carries no `Last-Modified` and a conditional over one
    gets the full response.
  - `Cache-Control` is built from the origin state stored with the entry, by
    the daemon's own rules, so this module and the daemon cannot disagree about
    how long a response is good for. A `stale-while-revalidate` is never
    synthesized: authorizing a cache downstream to serve stale bytes is the
    origin's call, not this server's. An origin's `no-cache` is passed on
    rather than dropped.
  - Two statistics counters, `ipro_daemon_served` and
    `ipro_daemon_fallthrough`, report how many in-place-eligible requests this
    substrate answered and how many it passed through. They are separate from
    `ipro_served` / `ipro_not_in_cache` / `ipro_not_rewritable`, which count the
    classic in-place path and stay at zero on this one.
  - When the cache answers a request with a variant that is not the one this
    request's capabilities name — a **fallback hit**, for example a request
    answered with the desktop copy because no smaller-screen copy exists yet —
    the request is served, and the module now also asks the daemon, once and
    without waiting for an answer, to build the variant this client named.
    Previously nothing asked: a serve records nothing, so such a family only
    converged if a cache miss happened to come first. No ask is made for a
    resource whose origin negotiates on `Accept` itself, because the daemon
    deliberately builds no variants for one — asking would be permanent
    per-request traffic for work that never happens. Two statistics counters
    observe the mechanism: `ipro_daemon_fallback_notified` counts the asks,
    and `ipro_daemon_fallback_notify_failed` counts asks that could not be
    delivered — a failed send is fire-and-forget, so without the second
    counter a dead notification channel would be indistinguishable from a
    quiet converged family. Neither is part of the served/fell-through
    partition above, because every fallback hit is already a serve.
  - Which variant is chosen ignores the request's `Accept-Encoding`: the
    selection is made as though the client asked for uncompressed bytes, so
    what comes back is the daemon's uncompressed variant and compression on
    this path stays exactly where it already was. This matters for what you
    observe: a browser advertises `br`, and without this the daemon would
    offer its pre-compressed copy, which this module will not emit — every
    such request would have been answered with the unoptimized original
    instead, and nothing in the counters would have said so.
  What a response carries is composed from the entry — its content type, its
  caching state and the validators above. A header the origin sent that is
  outside that set cannot be reproduced, and the entry below is what the
  substrate now does about it.

- **A response whose headers this substrate cannot reproduce is served
  unoptimized instead of served with those headers missing.** Previously such a
  response was recorded, optimized and served from the daemon's cache like any
  other, and the headers it carried that a cache entry cannot hold were dropped
  from every later response — silently, with nothing in a log or a counter to
  say so. A resource whose origin sent a CORS grant, a security policy or any
  custom header was served without it for as long as the entry lived.
  Now the module classifies the origin's headers at the moment the response is
  first seen — the only moment they are still visible — and marks the stored
  entry when it finds one it could not put back. Requests for a marked URL are
  answered by the ordinary path, exactly as on a server with the daemon
  directives unset: unoptimized, but complete.
  What is reproduced, and so still served from the cache: `Content-Type`,
  `Content-Length`, `ETag`, `Last-Modified`, `Expires`; `Cache-Control`, rebuilt
  from the origin's lifetime and cache directives, though not directives outside
  that set such as `immutable` or `stale-while-revalidate`; `Vary` on
  `Accept-Encoding` and on `Accept` — the latter re-emitted from the recorded
  fact that the origin negotiates, on optimized responses as well as on the
  origin's own bytes, though what is reproduced is that fact and not a second
  representation fetched from the origin; and the headers the server puts on
  every response on its way out, including `Date`, `Server`, `Age` and
  `Accept-Ranges`. Anything else — `Set-Cookie`, `Content-Encoding`, a `Vary` on
  another axis, a CORS or security header, a custom header — makes the response
  fall through.
  Two things to plan around. A resource that used to be optimized in place may
  now be served unoptimized; that is the intended direction, and the response is
  correct where before it was quietly incomplete. And because the classification
  happens after the server has assembled the response, a header your
  configuration adds to *every* response cannot be told apart from one the
  origin sent for a single URL — so a server that sets, say, a security header
  site-wide will get little or no in-place optimization from this substrate,
  even though that header would in fact have been reproduced.
  These directives also now require a **newer optimizer release** than before
  (`PS_API` 1.8), because the mark is recorded in a field that release is the
  first to define; an older one is refused at startup with a message saying so,
  as it always has been.

- **Apache now records origin responses into the optimizer daemon's cache and
  asks the daemon to optimize them.** With the two daemon directives set, an
  in-place-eligible response is kept in the daemon's shared cache as the
  original — the bytes the origin sent, before anything touched them — together
  with the origin's `Cache-Control` state and validators, and the daemon is
  told it is there.
  **Still not the time to enable them.** Reading back what the daemon produced
  now happens too — see the serving entry above — so a server with these
  directives set does optimize in place. What has not changed is the cost
  below.
  One cost is worth knowing before it is measured rather than after. A request
  the cache cannot answer is recorded, and that includes a request whose URL
  is cached but whose format is not yet built, so on a busy URL **eligible
  requests record again**. Re-recording replaces when one
  process writes a URL, but a server runs many, so superseded copies of a hot
  URL's body can accumulate until the cache's own limit on how many versions
  of one entry it will hold stops them. That costs disk as well as work, it
  does not shrink again by itself, and it is the main reason these directives
  are not ready for a production server.
  The rules a deployment can observe from the outside:
  - A response the origin marked `no-transform` is kept but never offered for
    optimization, and a response marked `no-store` is not kept at all.
  - A response whose `Vary` names anything the daemon's cache cannot tell
    variants apart by — anything outside `Accept-Encoding`, `User-Agent`,
    `Accept` and `Save-Data`, or `Vary: *` — is not stored. Two tests are
    applied and a response has to pass both: this module's own, exactly as it
    is applied on the classic path and honouring `ModPagespeedRespectVary` the
    same way, and then the daemon's, which is the stricter of the two on the
    axes where they differ. The cache is shared, so the stricter rule is the
    one that keeps a client from being handed the wrong representation.
    Nothing about how this module treats `Vary` in its own cache changes.
  - A response to a request that carried `Authorization`, or that Apache
    authenticated, is stored only if the origin marked it `public` — the same
    rule the classic path applies, and it matters more here because the
    daemon's cache is shared across every virtual host on the server.
  - Only `200` responses are recorded. A redirect is not the resource.
  - A response that arrived through an upstream cache carrying `Age` is
    recorded as having been generated when the ORIGIN generated it, not when
    this server stored it. Without that an entry behind a CDN would serve stale
    bytes as fresh for the whole of `Age`.
  - Responses larger than 16 MB are not kept as originals; the response itself
    is unaffected.
  - URLs this module's own rewriting produced are never recorded as originals.
  - Recording is limited to URLs with no query string and no percent-escape.
    The cache key is composed from a canonical form of the URL that this module
    cannot produce, so it records only the URLs that are already in that form
    rather than filing entries where nothing will look for them.
  - A response that arrives already compressed by an upstream is not recorded,
    because what would be stored is not the original.
  A server whose daemon is too old is now told so at startup and switches
  in-place optimization off, rather than starting in a state where nothing
  could ever be recorded.

- **An origin that negotiates on `Accept` is now recorded as doing so.** When a
  recorded response carries `Vary: Accept`, the origin has said that IT picks
  the representation from the request — so the copy that gets kept is whichever
  representation the first requester happened to elicit. The stored entry is now
  marked accordingly, which is what stops the daemon deriving a family of
  variants from that one copy and serving them to clients that asked for
  something else. Without the mark the outcome is wrong bytes with no error
  anywhere, and it cannot be corrected afterwards: on a cache hit the origin's
  `Vary` is gone, so the mark can only be applied when the response is stored.
  Whether an origin varies on `Accept` is answered by the daemon's own
  predicate rather than by a second reading of the header here, so the two
  cannot disagree.
  **This raises the daemon release these directives need.** A daemon that
  predates the marker cannot be used: in-place optimization is switched off for
  that server and one line at startup names the version installed and the
  version required. That is deliberate — without the daemon's predicate there
  is no safe way to answer the question, and answering it wrongly is the silent
  failure above. Install the matching daemon release. Servers with the daemon
  directives unset are unaffected.

- **Apache can now be pointed at the optimizer daemon, with
  `ModPagespeedDaemonSocketPath` and `ModPagespeedDaemonVolumePath`.** These
  name the daemon's notification socket and its shared cache volume. Both are
  unset by default and an existing configuration is unaffected: with neither
  set, in-place optimization behaves exactly as it did before.
  **Do not enable them yet.** The startup, recording and serving halves are all
  in place now — see the two entries above — and the reason to wait is the
  recording cost described there rather than a missing piece. The operational
  rules around these directives are the part worth reading first; see
  `docs/daemon-adapter-deployment.md`.
  Two of those rules matter enough to state here. Keep the daemon's volume on a
  **different** path from `ModPagespeedFileCachePath`, so one cache file's
  health is not a shared-fate dependency of both. And there is deliberately **no
  cache-size setting on the module**: the volume's filename is derived from its
  size, so a module and a daemon that disagreed would quietly use two different
  files and share nothing. The module inherits the size the daemon publishes,
  and there is nothing to keep in sync. If opening the daemon's volume creates a
  second volume file rather than attaching to the daemon's, **the server refuses
  to start** and the message names the file — that is the only condition that
  stops a start, because it is the only one that is otherwise silent. Leftover
  volume files from an earlier cache size are normal, are reported as a warning
  naming them, and never prevent a start.
  If the directives are set and the daemon cannot be used — not installed, not
  running, an older release that does not publish its cache volume's size, or
  not answering — in-place optimization is switched off for that server and
  says so once, at startup, in the error log. It does not fall back to recording
  into the module's own cache, and it never opens or creates the daemon's
  volume. Requests are served normally either way: a missing daemon costs
  optimization, never availability.

- **Options that a request resolves to can now be stated as a value, for the
  optimizer to key its work by.** A request's effective configuration is the
  result of merging the global settings with anything set per virtual host, per
  directory, and per request, and until now that result existed only inside the
  module. It can now also be rendered as a compact, canonical description of
  those options together with a signature over it.
  Nothing about how options are resolved changes: the merge is unchanged, the
  values are unchanged, and every existing directive behaves exactly as before.
  What is new is that the answer can be handed to something else, so that work
  done on behalf of one configuration is never reused for a request that
  resolved to a different one.
  Two properties are worth stating because deployments depend on them. The
  description is *canonical*: setting the same options in a different order, or
  through a different mechanism, produces byte-identical output and therefore
  the same signature. And it is *stable across upgrades*: it contains no
  version number, build identifier, or timestamp, so upgrading does not silently
  change the signature of a configuration that has not changed — which would
  otherwise discard every piece of optimized output associated with it.
  Values belonging to options that are not safe to display — signing keys and
  the like — are represented by a hash of themselves rather than reproduced, so
  a configuration description separates two different secrets without
  containing either.
  Note for anyone building from source: this adds BoringSSL as a build
  dependency of the rewriter library on every platform, Windows included. It is
  unconditional on purpose — the alternative hashing path compiles out under
  some supported build configurations and would produce a constant instead of a
  signature, which would silently merge every configuration into one.

### Fixed

- **A converted image is no longer served with the origin's media type.** When
  a request was answered from the optimizer daemon's cache with a variant in a
  different image format from the one the origin sent, the response carried the
  origin's `Content-Type`: AVIF bytes labelled `image/png`, WebP bytes labelled
  `image/png`. The negotiation itself was right — the format served was one
  the request had advertised — but a client decodes by the declared media
  type, so the response fails in the consumer: a shared cache or CDN stores the
  mislabelling and repeats it to everyone, and any client that trusts the
  declared type rather than sniffing the bytes cannot use the response. The
  media type now describes the bytes actually being sent. A response whose
  format did not change, and any format outside the four this path can
  produce, keeps the origin's own field exactly as before. **Updating is
  recommended for any deployment serving from the daemon's cache with image
  format conversion in play.**

- **A 304 now states the same `Vary` as the 200 it revalidates.** A response
  served from the optimizer daemon's cache and the `304 Not Modified` that
  revalidated it could disagree about which request headers the response varies
  on: the 200 listed `Accept-Encoding` and the 304 listed nothing, or listed
  `Accept` alone. A cache updates its stored headers from the 304, so it was
  left believing the response varies on a narrower set than the one it had
  keyed on — and could then reuse a stored copy for a request whose encoding
  capabilities differ from the one it was stored for. The two responses now
  state the same set. Nothing about a 200 changes.

- **The classic in-place path's `304` states the same `Vary` as its `200`
  too.** The same disagreement existed on the classic in-place serve path,
  from a different emitter: there the 200's `Vary: Accept-Encoding` token is
  stamped by the serving chain's compressor as the optimized resource is
  written out, and the compressor states nothing on a 304 — a bodyless
  response never reaches the line that names the axis. A cache that
  revalidated a stored in-place resource was told it no longer varies on
  encoding, the narrowing direction that can let one client's stored copy be
  reused for a request with different encoding capabilities. The `304` now
  states the encoding axis for the media types the module's own compressor
  predicate selects, and states nothing for the types it does not. Nothing
  about a `200` changes. **Updating is recommended for deployments with a
  shared cache or CDN in front of a server using in-place optimization.**

- **The by-id variant retry can no longer name a sentinel entry.** The serve
  arm's recovery path after a format refusal asks the shared cache for a
  variant by explicit id, derived from the request's capability mask. A mask
  whose viewport field carried the peer's reserved value would have folded
  that id onto the durable original's, serving origin bytes as an optimized
  variant — with the negotiated `Vary: Accept` and the wrong serve class. No
  classifier produces that mask today, which is exactly why the retry refuses
  sentinel ids by name rather than relying on reachability.

- **AVIF responses are no longer served to clients that did not ask for AVIF.**
  Two separate cache paths could hand an AVIF representation to a request that
  never advertised `image/avif`: a cached response an origin had selected by
  content negotiation, and an optimized AVIF resource reused from a warm cache
  for a later, differently-capable client. On both paths the affected client
  received an image it cannot decode — a broken image rather than a slower one.
  Because the representation is chosen once and then cached, one capable
  client's request could decide what later clients got for the cached lifetime
  of that resource, including through a shared cache or CDN. Both paths now
  check the request's own `Accept` header before reusing an AVIF entry, which
  is what the equivalent WebP paths already did (one of them since
  1.15.0+r22); AVIF now
  behaves identically. No other format changes behaviour, and no response gains
  a `Vary` header it did not already have. **Updating is recommended for any
  deployment that serves AVIF.**

## [1.15.0+r22] - 2026-08-08

### Changed

- **Optimized `.pagespeed.` resources now declare `Cache-Control: public,
  immutable`.** The URL of a rewritten resource embeds a hash of its content —
  when the content changes, the URL changes — so the response behind a given
  URL can never change. The one-year `max-age` these resources have always
  carried now comes with an explicit `public` and the standard `immutable`
  directive (RFC 8246): browsers that support it (Firefox and Safari) skip
  revalidating these resources even on a user-triggered reload — the case
  where browsers otherwise revalidate every resource on the page despite a
  valid freshness lifetime — and the explicit `public` makes the responses
  cacheable on CDNs that require it (such as Google Cloud CDN) without extra
  configuration. Other browsers and caches ignore the new directives, so
  behavior there is unchanged. The upgrade is applied only to responses that
  were already publicly cacheable: a resource derived from any `private`,
  `no-cache`, or `no-store` input keeps its restricted caching exactly as
  before, and responses served under a non-matching URL (for example after a
  stale link) keep their existing short, private lifetime.

- **In-place optimization no longer varies its output by request header.** When
  PageSpeed optimizes an image at its original URL (rather than at a rewritten
  `.pagespeed.` URL), it now optimizes that image identically for every client
  and serves the same bytes to all of them. It may still convert between
  formats where the target is universally supported — a photographic PNG still
  becomes a JPEG when `convert_png_to_jpeg` is enabled — but never based on who
  is asking; the request-dependent targets (WebP, AVIF) are no longer chosen in
  place. These responses no longer carry a `Vary: Accept` or `Vary: User-Agent`
  header, and are no longer downgraded to `Cache-Control: private` for Internet
  Explorer, so they are plainly cacheable by browsers, proxies and CDNs with no
  special configuration. Conversion to WebP and AVIF is unchanged on rewritten
  URLs, where the chosen format is part of the URL itself.

### Fixed

- **The JS minifier no longer emits unparseable output for valid JavaScript
  when a comment sits between `let` and its binding.** The tokenizer's `let`
  declaration lookahead skipped whitespace but not comments, so `let` in
  `let /*c*/ row …` (or `let//…` with the binding on the next line) was
  misread as an identifier. On that reading a linebreak after the binding
  looked droppable — but the output re-parses with `let` as a declaration
  keyword, where the linebreak can be required: `let /*c*/ row\n+4;` was
  minified to `let row+4;`, a syntax error that breaks the entire script.
  The lookahead now skips `//` and `/*…*/` comments too, so the declaration
  is recognized and the linebreak is preserved. Minifier output for the
  full differential corpus (including the third-party originals) is
  byte-identical to before — the change only repairs the misread shapes.

- **The JS minifier no longer fuses adjacent operator tokens into a different
  operator when it drops whitespace on unparseable input.** When the minifier
  removes whitespace or comments between two operator characters, the pair
  could re-lex as a single, different operator — `= =` became `==`,
  `& =` became `&=`, `. 0` became the number `.0`, and a dropped comment
  could glue tokens across the gap (`var d = /*c*/ > x` became `var d=>x`).
  Such pairs can only be adjacent in JavaScript that is already unparseable,
  so no valid page changes behavior: minifier output for valid JavaScript is
  byte-identical to before (verified against the full differential corpus,
  including the third-party originals). What changes is that minified output
  for broken input no longer silently turns two operators into one. The
  minifier's decline pass-through (used for constructs it cannot model) also
  no longer fuses the minified prefix with the unmodified remainder at the
  seam when both sides are word characters.

- **Optimized HTML no longer carries an `s-maxage` directive inviting shared
  caches to store it.** Optimized pages are served with
  `Cache-Control: max-age=0, no-cache`, but an `s-maxage` value could survive
  alongside it — inherited from the origin response, or from the short
  shared-cache window PageSpeed itself adds while a resource awaits
  optimization. Because `s-maxage` overrides `max-age` for shared caches, a
  CDN or proxy could briefly hold and re-serve one visitor's optimized page
  to other visitors. The page can embed image URLs whose format was chosen
  for the original requester's browser, so in setups with a shared cache in
  front this could intermittently serve images in a format the receiving
  browser cannot display. Deployments using the downstream-cache integration
  (`DownstreamCachePurgeLocationPrefix` and related directives) are
  unaffected: that feature intentionally preserves the origin's
  `Cache-Control` on optimized HTML, and continues to. The same applies with
  `ModifyCachingHeaders off`, which disables all of PageSpeed's caching-header
  rewriting including this fix. `s-maxage` handling on non-HTML resources is
  unchanged. If you operate a shared cache in front of mod_pagespeed, an
  update is recommended.

- **Safari 16+ and Firefox 132+ now receive WebP on rewritten image URLs.**
  Image rewriting chooses an image's output format from the `Accept` header the
  browser sent with the page request. Safari has never listed image formats in
  that header, and Firefox stopped doing so in version 132, so neither browser
  was offered WebP and both were served the original format instead — a JPEG
  where Chrome received a WebP or an AVIF. Nothing reported an error; the only
  visible symptom was that pages weighed more in those browsers than they
  needed to. Both are now recognised as WebP-capable from the browser
  identification they send: Safari 16 and later, Firefox 132 and later. On one
  representative photograph, an affected browser previously transferred 554 KB
  where Chrome transferred 127 KB; it now receives the WebP at 292 KB. Real
  pages will vary, but the saving applies to every photographic image on the
  page. The floor is Safari 16 deliberately: whether Safari 14 and 15 can
  decode WebP depends on the version of macOS under them, which the browser
  identification cannot reveal, and serving WebP to the one combination that
  cannot decode it would render broken images — Safari 16 is the first version
  free of that ambiguity. There is nothing to configure and no cache to clear.
  Newly eligible browsers begin requesting a format that may not have been
  produced yet, so expect a short warm-up during which they are served the
  original image while the WebP is generated in the background — the same
  behaviour as any cold cache. Existing optimized images stay valid and are not
  regenerated. AVIF is unaffected and continues to be offered only to browsers
  that ask for it by name, so these browsers receive WebP rather than AVIF.

### Upgrade Notes

- **In-place optimization: retired directives and one output change.** The
  `in_place_optimize_for_browser` filter and the `AllowVaryOn` and
  `PrivateNotVaryForIE` directives are retired. They are still accepted so that
  an existing configuration keeps loading — you will see a warning in the error
  log — but they no longer have any effect and should be removed. If you enabled
  `in_place_optimize_for_browser` (directly, or through the
  `OptimizeForBandwidth` rewrite level), images served at their original URLs
  will now be recompressed in place rather than converted to WebP or AVIF, so
  those particular responses get larger. Sites whose HTML PageSpeed rewrites are
  unaffected: the smaller WebP and AVIF variants continue to be served from the
  rewritten URLs the HTML points at. If you had configured a reverse proxy, CDN
  or Varnish instance to handle `Vary: Accept` or `Vary: User-Agent` on
  PageSpeed image responses, that configuration is no longer needed. One
  behavioral note: configurations that used `AllowVaryOn "None"` or
  `AllowVaryOn "Accept"` to keep the `...QualityForSaveData` settings from
  being applied no longer get that suppression — the Save-Data qualities are
  now used on rewritten URLs whenever they are configured; unset them if you
  do not want them. Expect a one-time re-optimization pass after upgrading.

## [1.15.0+r21] - 2026-08-01

### Added

- Module scripts (`<script type="module">`) are hinted again: collected module
  dependencies are emitted as `rel=modulepreload` in the `Link` response
  header. Modules carrying `integrity` or `crossorigin="use-credentials"` are
  left unhinted. Mixed-version deployments sharing a cache degrade cleanly.
- nginx: new server-scope directive `WebBotAuthBotDetection` (default off).
  When enabled, a cryptographically verified Web Bot Auth signature (RFC 9421)
  classifies the request as an automated client regardless of its user-agent
  string. With it off — the default — Web Bot Auth verification remains
  observe-only, exactly as before.

### Removed

- The legacy JavaScript minifier. The tokenizer-based minifier (the default
  since 1.10.33.0) is now the only JavaScript minifier.
  `UseExperimentalJsMinifier` remains accepted on every port, is ignored, and
  logs a deprecation warning; configurations carrying it start normally.
  Sites that had explicitly set it re-optimize their JavaScript once in the
  background after upgrading; sites that ran the legacy minifier also gain
  module minification and source-map support.

### Changed

- The known automated-client list used for optimization decisions has been
  brought up to date (it predated the current generation of AI assistant
  fetchers, HTTP client libraries, and command-line tools), and token matching
  now recognizes parenthesized user-agent comment forms. `curl` and `wget`
  are now classified as automated clients.
- `defer_javascript` (and the filters sharing its gate: `disable_javascript`,
  `defer_iframe`, `fix_reflow`, `support_noscript`) no longer applies to
  automated clients, including search-engine crawlers: they receive the page's
  normal authored script markup instead of deferred markup that only
  PageSpeed's client-side runtime can execute.
- WebP support is now determined from the browser's `Accept` request header
  alone, instead of from hand-maintained lists of browser version strings. A
  browser that advertises WebP is taken to support every flavour of it, as AVIF
  already was; browsers that do not advertise WebP are unaffected. This also
  fixes browsers whose major version number reached three digits (current
  Chrome, Edge and Opera, and Chrome on iOS) being read as incapable of
  animated WebP, and Chrome on iOS losing lossless/alpha WebP. Sites using
  `convert_to_webp_animated`, `convert_to_webp_lossless` or
  `in_place_optimize_for_browser` should expect a one-time re-optimization pass
  after upgrading.
  No purge or manual invalidation of a downstream or CDN cache is required:
  where an image's optimized output changes, it is published under a new
  rewritten URL that the HTML is updated to point at, while previously
  rewritten URLs keep resolving and age out normally.

### Fixed

- JavaScript minification now makes the correct regex-versus-division decision
  after `await` and after the `of` of a `for...of` loop: a regular-expression
  literal in that position keeps its interior spacing instead of being
  rewritten into a different pattern (e.g. `return await /a +b/.test(s)`),
  matching the existing `yield` behavior. Line breaks after these words are
  preserved whenever removing one could change how the script re-parses.
- JavaScript minification can no longer assemble a comment delimiter that was
  not in the input: deleting whitespace no longer welds a division or
  regex-closing slash onto a following `*` (forming `/*` and silently
  commenting out the rest of the script), and the same guard now covers
  retained IE conditional-compilation comments next to a slash. Scripts in
  which `await` or `yield` may really be plain variable names and a safe
  rewrite cannot be guaranteed are now declined — served byte-for-byte
  unchanged — instead of minified wrongly.
- JavaScript minification could corrupt a script in which a line break
  separates a postfix `++`/`--` from a next statement that begins with an
  opening parenthesis, or with a leading-dot number such as `.5`. That line
  break is what keeps the two statements apart — without it the code re-parses
  as a call or member access on the value just incremented, which the browser
  rejects as a syntax error — but the minifier removed it and reported
  success, so the script was served broken with nothing logged. Such line
  breaks are now preserved (including when carried inside a comment). Line
  breaks that a following binary operator genuinely continues are still
  removed, and already-correct minified output is byte-for-byte unchanged.
- A stray `;` after a rule inside an `@media` block no longer makes the whole
  stylesheet fall back to its original bytes: such sheets now minify, combine,
  and participate in `prioritize_critical_css` like any other stylesheet.
  Sheets that still fail to parse are served byte-for-byte unchanged, as
  before.
- JavaScript minification no longer merges a division operator into a retained
  IE conditional-compilation comment (`/*@ ... @*/`). The `/` and the comment's
  opening `/*` could fuse into `//`, turning the rest of the line into a
  comment and silently changing what the script computes. A separating space
  is now kept whenever the two would otherwise join, and the equivalent hazard
  after such a comment is guarded the same way.
- JavaScript minification no longer removes the space between a bare `0`
  literal and a following property access (`0 .toString()`). Removing it made
  the period parse as a decimal point, turning valid code into a script that
  fails to parse. Other numeric literals are unaffected.

## [1.15.0+r20] - 2026-07-23

### Changed

- Pages that set a strict Content-Security-Policy `base-uri` policy blocking all
  `<base>` elements (e.g. `base-uri 'none'`) now retain more optimization. When
  the policy guarantees the browser will ignore a `<base>` tag, the optimizer no
  longer conservatively disables rewriting on that page; other `base-uri`
  policies remain handled conservatively.

### Fixed

- License management in the admin console is now offered based on the server's
  authoritative global-admin determination. Operators who serve the global
  admin console at a custom (renamed) path can now purchase, apply, and activate
  licenses instead of finding those controls unexpectedly hidden.
- Histogram percentile stats (median/90/95/99) for very-small sample counts are
  now omitted instead of shown as a -5000 no-data placeholder in the admin
  console and `/histograms` output.
- **IIS: unified `pagespeed.config` resolution to a single documented source of
  truth.** The IIS module previously resolved its configuration through more
  than one independent code path, so editing one of the installed config files
  could appear to have no effect. Resolution now follows one documented
  precedence chain, shared by config load, change-detection, and the
  engage/serve gate; the module logs which file is in effect and warns when
  more than one config file exists with differing content. Behavior for a
  standard single site is unchanged.

### Upgrade Notes

- **IIS configuration resolution is now unified and documented — no files on
  your system were changed, deleted, moved, or overwritten by this upgrade.**
  IIS installs ship a `pagespeed.config` in two places: a machine-global
  default under `%ProgramData%\We-Amp\PageSpeed\`, and a per-site copy in each
  site's web root. Both are preserved across upgrades (they always have been).
  What changed is that the resolution order is now one documented rule:

  1. `%ProgramData%\We-Amp\PageSpeed\pagespeed.config` — machine-global base default
  2. `%ProgramData%\We-Amp\IISWebSpeed\pagespeed.config` — legacy fallback (upgrade-from-IISpeed installs only)
  3. `<site physical path>\pagespeed.config` — per-site override, **authoritative when present**

  The per-site file in the site's web root takes precedence; the `%ProgramData%`
  locations act as the base layer underneath it. If you previously edited one
  copy and did not see the expected effect, re-check which file you edited — for
  a standard single site, edit the copy in that site's web root. On startup the
  module now logs the file it resolved as effective and warns when a second
  config with different content is present, so any earlier ambiguity about which
  file applies is now visible in the log.

## [1.15.0] - 2026-06-01

### Changed

- **Version line renumbered 1.1 -> 1.15.** mod_pagespeed 1.15 is the
  maintained continuation of the Apache-lineage codebase and the direct successor
  to Google's final mod_pagespeed release (1.14.36.1); the prior "1.1" numbering
  read as older than Google's line on package/version surfaces. This is a
  version-identity change with no functional change from the 1.1.0 line. Package
  names (`mod-pagespeed`, `nginx-module-pagespeed`, `ea-apache24-mod_pagespeed`)
  and the runtime behavior are unchanged; the `X-Mod-Pagespeed` header now reports
  `1.15.0.0`.

## [1.1.0-beta.1] - 2026-02-25

First release under We-Amp stewardship. This is a complete modernization of
the mod_pagespeed codebase, expanding from Apache-only to four deployment
platforms while preserving the full set of 40+ optimization filters.

### Added

#### New Platforms
- **Envoy filter** (experimental): PageSpeed as an Envoy HTTP filter with IPRO
  and HTML rewriting support. Uses `CurlUrlAsyncFetcher` (linked against
  BoringSSL) for independent outbound fetching. Includes standalone binary
  (~212MB) and shared library (~113MB).
- **nginx module** (stable): Dynamic module (`ngx_pagespeed_module.so`) for
  nginx 1.26.x stable and 1.27.x mainline. Full IPRO and HTML rewriting.
- **IIS module** (experimental): Native C++ IIS module (`pagespeed_iis.dll`)
  for Windows Server. Supports IPRO, HTML rewriting, streaming responses with
  chunked transfer encoding, and the full admin UI.

#### Build System
- **Bazel 7.x build system** replacing the legacy GYP/gyp_chromium toolchain.
  WORKSPACE-based dependencies with bzlmod disabled.
- **Docker development environment** with `docker-compose.yml` providing
  dev container, Redis, and Memcached services.
- **Clang + GCC 13 libstdc++** build configuration (`--config=clang-libstdcxx13`)
  for C++20/C++23 support.
- **Sanitizer configs**: `--config=clang-asan` (AddressSanitizer) and
  `--config=clang-tsan` (ThreadSanitizer).
- **Windows cross-compilation** via `--config=windows --config=clang-cl`
  using clang-cl toolchain.
- **GitHub Actions CI/CD** replacing Travis CI, with workflows for unit tests,
  Apache/Nginx/Envoy system tests, and automated release packaging.

#### Core Improvements
- **C++20 standard** (C++23 for Cyclone cache files via `per_file_copt`).
- **Cyclone cache** integration for high-performance disk caching.
- **CurlUrlAsyncFetcher** replacing Serf for HTTP fetching, linked against
  BoringSSL for HTTPS support.
- **APR decoupling**: Core libraries no longer depend on Apache Portable Runtime
  for non-Apache deployments.
- **libcurl linked against BoringSSL** on Linux (same instance used by Envoy,
  no symbol conflicts).

#### Testing
- **Python test framework** (`test/system/pagespeed_test_framework/`) shared
  across all four platforms with `fetch_until` polling, statistics delta
  checking, and WebP negotiation helpers.
- **Comprehensive system test suites**:
  - Apache: 195 pass, 14 skip
  - Nginx: 169 pass, 40 skip
  - Envoy: 189 pass, 20 skip
  - IIS: 350 pass (Python) + 19 pass (C++ unit)
- **pytest markers** for test categorization: `@pytest.mark.ipro`,
  `@pytest.mark.html_rewrite`, `@pytest.mark.slow`, etc.

#### Envoy-Specific
- Admin authentication with token, IP allowlist, and rate limiting.
- Circuit breaker for resource fetching.
- Redis cache backend support.
- Prometheus metrics endpoint at `/stats/prometheus`.
- Health endpoint at `/pagespeed/health`.

#### IIS-Specific
- `web.config` XML configuration parsing.
- Windows shared memory (`WindowsSharedMem`) for cross-process state.
- BCrypt API for cryptographic operations.
- Performance counter integration with Windows `perfmon.exe`.
- IIS Express support for development and testing.

### Changed

- **Version scheme**: Moved from Google's `1.15.0.0` four-part versioning to
  semantic versioning (`1.1.0-beta.1`).
- **Branding**: Updated from Google Inc. to We-Amp.
- **Apache 2.2 support dropped**: Only Apache 2.4+ is supported (single `.so`).
- **Build default paths**: Packaging scripts updated from GYP `out/Release/`
  to Bazel `bazel-bin/pagespeed/` paths.
- **`version.h` generation**: Now includes git short hash as `LASTCHANGE` and
  supports `PRERELEASE` field for pre-release versions.

### Removed

- GYP/gyp_chromium build system.
- Apache 2.2 module (`mod_pagespeed_ap24.so` split).
- Google-hosted update repository integration (cron jobs retained but
  repository config cleared).
- Travis CI configuration (replaced by GitHub Actions).

### Known Issues

#### Envoy (Experimental)
- `combine_css` may timeout due to async worker pool coordination.
- IPRO cache lifetime returns upstream `max-age` minus cache time instead of
  `implicit_cache_ttl_ms`.
- `X-PSA-Blocking-Rewrite` header is not supported (Envoy is non-blocking).
- Version header shows placeholders when built without workspace status.

#### IIS (Experimental)
- IPRO async cache stubs return misses (Redis/disk caches not functional).
- Beacon data silently discarded.
- Requires `allowDoubleEscaping="true"` in IIS for combined resource URLs.

## Previous Releases (Google Era)

For releases prior to We-Amp stewardship, see the
[Google mod_pagespeed release notes](https://www.modpagespeed.com/doc/release_notes).

The last official Google release was **1.14.36.1** (August 2020).
Version 1.15.0.0 was assigned in December 2018 but never released.

[1.1.0-beta.1]: https://github.com/we-amp/mod_pagespeed/releases/tag/v1.1.0-beta.1

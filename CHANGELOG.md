# Changelog

All notable changes to mod_pagespeed are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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

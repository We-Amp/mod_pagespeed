# mod_pagespeed 2.14.0 Release Notes

**Release date:** 2026-12-25

**Status:** Stable

These notes cover the mod_pagespeed module and its optimizer worker (`pagespeed-optimizer`),
which are released together. They describe what you may notice. Every change is
in the [module changelog](https://github.com/We-Amp/mod_pagespeed/blob/module-v2.14.0/CHANGELOG.md)
and the [optimizer changelog](https://github.com/We-Amp/pagespeed-optimizer/blob/optimizer-v2.14.0/CHANGELOG.md).

## Before you upgrade

- **nginx with the optimizer: change one line.** If you followed our installation guide, your nginx configuration contains `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v3/cache;`. The packages do not change it. After the upgrade, change it everywhere it occurs to `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;`. To find the lines: `sudo grep -rn DaemonVolumePath /etc/nginx`. Until you change them, pages are served and rewritten as before, but images, stylesheets and scripts requested at their own address are not optimized. When nginx starts, it then reports "in-place optimization is OFF" and names the new path: in the error log, or in the journal (`sudo journalctl -u nginx`) with the nginx of Debian and Ubuntu. Without a `DaemonVolumePath` line there is nothing to change.
- **Apache:** the packaged `pagespeed_daemon.conf` needs no change. If you keep an edited `pagespeed_daemon.conf`, change `v3` to `v4` in `ModPagespeedDaemonVolumePath` yourself.
- **IIS:** nothing to change in the configuration. If you set a `FileCachePath` for a site yourself, the old cache file stays in that directory, because the module removes old files only from the directories it makes itself. To free the space, stop the site and its application pool, empty the directory that `FileCachePath` names, and start both again. Nothing else should be kept in that directory. The cache starts empty with this release anyway. A cache on a network file system also keeps its old files, on every web server.
- **Upgrade the module and the optimizer together.** With only one of them upgraded, pages are still served and rewritten, but in-place optimization is off. The web server reports why when it starts.
- **Restart the web server after the upgrade, and then `pagespeed-optimizer`.** The second restart frees the disk space of the old cache.
- **The cache starts empty once, and the disk needs room for the old and the new cache.** Together they can take up to twice the configured cache size until the old files are removed. If there is too little room, stop the web server and the optimizer and delete the old cache files first. Results kept in a shared Redis or memcached server are built again too.

The other changes that can need action are under [Upgrading](#upgrading).

## Security

Update recommended for all of the following.

**mod_pagespeed module**

- **A public admin console no longer shows the query values of URLs, or user names and passwords in addresses.** With `PublicAdminAccess on`, anyone who could open the console could see them. A reader who does not come from the server itself now sees `***` in their place. Affected: versions 2.6.0 through 2.13.0 with `PublicAdminAccess on`. A proxy on the same machine must send a header such as `X-Forwarded-For`, or its visitors count as the server itself. Without `PublicAdminAccess on`, the console still shows these values to everyone who can open it, so restrict access to it.
- **A public admin console no longer shows the query values of the optimizer's cached URLs, its log, or cached entries of URLs with a query.** Affected: versions 2.6.0 through 2.13.0 with `PublicAdminAccess on`. Update the module and the optimizer both: an older optimizer still shows them.
- **On a server with a public admin console, the circuit breaker of the HTML cache can only be re-armed from the server itself.** Affected: versions 2.11.0 through 2.13.0 with `PublicAdminAccess on`.

Most were reported by a security scanner; we found the others ourselves. We don't know of any use of these issues against a site. Affected, unless a point says otherwise: 2.13.0 and earlier.

*Data of other visitors*

- **Part of the address that one visitor opened could end up in the page that others received.** This affects the default filters, on some pages with inline CSS.
- **Four filters could make a part of a private page available to others:** `outline_javascript`, `outline_css`, `hint_preload_subresources` and `insert_dns_prefetch`. They are off by default. In 2.10.0 and earlier, they did not have to be on in the configuration.
- **The console's cache lookup shows sizes instead of file content.** For small files it also showed the stored content to anyone who could open the console.

*Content of pages (cross-site scripting)*

- **Scripts that the module adds to a page are written more strictly.** This affects the default filters.
- **Scripts and stylesheets are only put into a page where a browser reads them the same way,** and rewritten files keep their type and charset. This affects the default filters.
- **Scripts and styles in pages that are served as XHTML end where browsers end them.**
- **Invalid rules, strings and addresses in a stylesheet keep the meaning that browsers give them.**
- **An inline style with a nonce is no longer turned into links.** On a site whose Content-Security-Policy uses nonces, a stylesheet could load that the policy would have blocked. This affects the default filters.
- **Small corrections in how pages and responses are written.** One of them, about the charset of a page, concerns Apache only.

*Denial of service*

- **With `MemcachedServers` set, a server process could stop serving until it was restarted.**
- **nginx: a series of requests could slow down the pages of other visitors.**
- **The work and memory for one page, stylesheet, PNG image or compressed file is limited.** This affects the default filters.

*Access and shared results*

- **Envoy: a remote client could make the server send requests to other hosts.**
- **The module follows the server's access rules more strictly.** With `MapProxyDomain`, a visitor could reach files on the mapped server that an access rule or the mapped directory leaves out. A visitor or the mapped server could also influence the answer that other visitors get. `MapOriginDomain` to a directory of the origin keeps to that directory too. An access rule was also not applied in every case to rewritten files on nginx and Apache, and to the module's admin pages on nginx.
- **nginx: the admin pages, statistics and console only answer where the configuration turns the module on.** On a server with several sites, a visitor could open them through a site that has no access rule for them, see the configuration, statistics and log lines of the server, and remove entries from its cache. This is possible when the paths of these pages are set in the `http` block and not every `server` block restricts them. Until you update, put the access rules for these paths in every `server` block, also in the default server. After the update, every `server` block where the module is on still needs its own access rule for these paths.
- **cPanel (EasyApache 4) package: the module's admin, console, statistics and message pages are closed until you open them.** On a server that several people have an account on, one of them could open these pages and see the configuration, statistics and log lines of all sites. With `EnableCachePurge on` they could also empty the cache. Only the package `ea-apache24-mod_pagespeed` is affected. If you ever changed `pagespeed.conf`, the update keeps your file: then also add the six `Disallow` lines under Upgrading. Those work on older versions too.
- **ASP.NET Core package `WeAmp.PageSpeed.Sidecar`: the app sees the visitor's own address and scheme on optimized requests.** In Inverse mode, the default, the app saw an optimized request as coming from the machine itself. A rule by client address could then admit visitors it should refuse, and refuse visitors it should admit. An app that calls `UseForwardedHeaders()` could take the scheme or the host name from what the visitor sent. A stylesheet, script or image that the app serves only to local requests could also reach other visitors. What the app gives only to some addresses also needs `Cache-Control: private` or `no-store`; see Upgrading. Affected: 1.15.0 to 2.13.0 in Inverse mode. Read the point about proxies under Upgrading before you update.
- **Rewritten CSS is no longer shared between host names.** On a server that answers for unknown host names, a visitor could change what others got. No further setting is needed for that. This affects the default filters.
- **nginx: a file from a mapped server keeps all its `Cache-Control` rules.** When a server named in `MapProxyDomain` sent `Cache-Control` in more than one line, only the last line was passed on. A `private` or `no-store` could then be missing for a CDN or another cache in front of the server. The module's own cache followed all lines. Apache and IIS are not affected.
- **Some settings no longer reach further than the site they are written for.** This concerns servers that host sites of several owners, nginx with `UseNativeFetcher` and `FetchProxy` together, and `LoadFromFile` with a directory that several people can upload files to. In `.htaccess`, `CacheFragment`, `DownstreamCachePurgeLocationPrefix`, `ProxySuffix` and `RemoteConfigurationUrl` no longer have an effect.
- **Other local accounts can no longer write to what the module makes in its cache and log folders, unless a folder is shared on purpose.** This only concerns servers on which people or programs have an account of their own next to the web server's.
  - The error log names a folder that the module cannot close, on nginx only with `error_log ... warn;`; see Upgrading.
  - nginx, 2.13.0 and earlier: other local accounts could write to the statistics logs, and in some cases to the cache files and to the folders themselves. nginx in the foreground (`daemon off`, usual in containers) with the usual umask of 022 is not affected. Apache is only affected when it is started with a umask of 000.
  - If you do not update nginx right away, close and clean the folders once. The steps are in the [installation guide](https://modpagespeed.com/docs/installation-module/#nginx-folder-rights).
  - IIS, 2.13.0 and earlier: ordinary local users could create files in the module's folders for the cache, the logs and the server-level configuration. On a normal install they could not change the files that the module had made there. Until you update, use the commands in the [installation guide](https://modpagespeed.com/docs/install-iis/#folder-rights).

*Image library*

- **Animated AVIF: update if `convert_to_avif_animated` is on.** With that filter on, 2.13.0 and earlier may be affected by CVE-2026-56208, a defect in the library that makes AVIF files. The filter is off by default, but `RewriteLevel AllFilters` turns it on too. Until you update, turn it off with `ForbidFilters convert_to_avif_animated`.

**Optimizer worker**

- **With `--api-read-open`, the console no longer shows the query values of URLs to readers without a token.** The variants and content of a URL with a query now need the token. Affected: versions through 2.13.0 with `--api-read-open` set.
- **A stored page is used for another visitor only within the lifetime the site stated for it,** or after the origin confirmed it. With the optimizer's own nginx module, a visitor could receive a page that was made for another visitor. The ASP.NET Core middleware used stored pages and files after their lifetime. Affected: 2.13.0 and earlier.
- **Images over the worker's memory limit are served as they are.** Certain images could make the optimizer worker use much more memory than its limit (denial of service). Affected: 2.1.0 through 2.13.0; for PNG images, 2.13.0 and earlier.
- **GIF images no longer stop the optimizer process.** Certain GIF images could stop the optimizer process (denial of service). The ASP.NET Core package `WeAmp.PageSpeed.AspNetCore` contains the same worker. Affected: 2.13.0 and earlier.
- **Linux and macOS: the optimizer no longer waits at start, and no longer reads another file,** when something else is in the place of its statistics file. Only local accounts in the web server's group could cause this. Affected: 2.13.0 and earlier.

**Credits**

Discovered by Anthropic's OSS Scanner, as vulnerabilities ANT-2026-0JFO0LMS, ANT-2026-0MFA0IJB, ANT-2026-17PV0ULH, ANT-2026-2YSJ23G1, ANT-2026-3COBQTUL, ANT-2026-3KYKC5VZ, ANT-2026-5EK23EL9, ANT-2026-67SRGBBH, ANT-2026-7D51BIDX, ANT-2026-7G8JI50G, ANT-2026-7TJ9IPY0, ANT-2026-8TYK0GXB, ANT-2026-8ZWBWF87, ANT-2026-A6Z6HZ9J, ANT-2026-BJALA11J, ANT-2026-BKZ4EZTE, ANT-2026-BVI8VOPF, ANT-2026-CKNWL6TN, ANT-2026-DBK4ZY9B, ANT-2026-DK4GCLRD, ANT-2026-E8L0LC98, ANT-2026-FV0B6SL8, ANT-2026-H5XVA09V, ANT-2026-HYY3GGPM, ANT-2026-IP0NSICV, ANT-2026-IV12B6MS, ANT-2026-JZZA7IVE, ANT-2026-K0CXG166, ANT-2026-KNEKNWYL, ANT-2026-L6G9X12E, ANT-2026-LSNLBAJT, ANT-2026-N7CJZYQQ, ANT-2026-NCAHD46K, ANT-2026-NEMQLXEF, ANT-2026-OVJUHQ6I, ANT-2026-PNXXWG19, ANT-2026-PP35BJTP, ANT-2026-Q1VEJW0C, ANT-2026-RSMK2ZZA, ANT-2026-SZALX7QE, ANT-2026-TNT44LUO, ANT-2026-W072D7VR, ANT-2026-W9OE5I91, ANT-2026-XJD8D58K, ANT-2026-YCEK8E4Y, ANT-2026-YMRGNBXG, ANT-2026-YVMTP7DM, and ANT-2026-ZGOG3B1J. We thank the scanner team for the reports.

## Highlights

- **Files with an `integrity` hash keep their original bytes.** In-place optimization could replace a stylesheet or script with a minified copy that browsers then refused. The hashes in `<script>` and `<link>` elements, import maps and `Link` response headers are now respected. A file that only a script names with a hash is still optimized; exclude it with `Disallow`.
- **More images are optimized.** This covers the `<source>` elements of a `<picture>`, images whose `<img>` has a `srcset` but no `src`, and `data-srcset` next to `srcset`. Turn the new options `RewritePictureSources` and `RewriteDataSrcset` off to leave them as written.
- **Image preloads are kept and name the optimized image,** so the preload and the image are one download. Next.js App Router pages no longer download a preloaded image twice.
- **nginx: more is optimized and compressed with a normal configuration.** `add_header`, for example for HSTS, no longer switches in-place optimization off. Stylesheets, scripts and SVG images are compressed when the configuration has only `gzip on;`, as on Debian and Ubuntu.
- **Module scripts, web fonts and `crossorigin` files of the site itself are served optimized** when the optimizer runs and the site uses HTTPS.
- **You decide who can purge.** `BlockPurges` refuses purges over the network, and `IgnoreClientDirectives` says which reload requests of a browser have no effect.
- **The admin console is redesigned.** It has clearer savings figures, a page for the HTML cache, and works on a phone. The module's statistics are also available as Prometheus metrics.

## Upgrading

**Check whether one of these applies to you:**

- **You use the Docker images, the Helm chart, the optimizer's own nginx module or the ASP.NET Core package, and your pages state no lifetime.** A standard WordPress site is such a site. A lifetime is `Cache-Control: max-age` above zero, or `Expires`. Pages without one are no longer used from the cache without asking your site.
  - Docker, Helm and the optimizer's nginx module: a page that also has no `ETag` or `Last-Modified` is passed on without HTML optimization. Its images, stylesheets and scripts are still optimized. With an `ETag` or `Last-Modified` the page is still stored and optimized, and your site is asked before every use. ASP.NET Core: the page is still optimized, but the application makes it again for every request; an `ETag` does not change that.
  - To check your site, request one page a few times with `curl -s -o /dev/null -D - https://example.com/ | grep -i x-pagespeed`. If it says `MISS` every time, the page is not stored. The nginx error log then also has a line "HTML pages of ... are passed on without optimization": in our Docker images by default, in your own nginx only with `error_log ... warn;`.
  - To get it back, let the site send a lifetime, for example `Cache-Control: max-age=300`. If you cannot change the site, set the lifetime in seconds yourself: `PAGESPEED_HTML_MAX_AGE=300` (Docker), `nginx.htmlMaxAge: 300` (Helm), `pagespeed_html_max_age 300;` (your own nginx configuration) or `HtmlMaxAgeSeconds` (ASP.NET Core). On nginx, Docker and Helm, the setting counts only for pages that the site sends without a `Cache-Control` header, and browsers and a CDN may keep those pages for this time too.
  - Do not set it when pages differ per visitor (logged in, basket, language or location) and the site does not say so with its own `Cache-Control`. Pages with `Cache-Control: private` or `Set-Cookie` are never stored, and a visitor who sends a cookie always gets the page from your site.
  - The mod_pagespeed module for Apache, nginx and IIS rewrites such pages as before.
- **You use the Docker images, the Helm chart or the ASP.NET Core package.** The optimizer worker no longer adds `width` and `height` to images, or `defer` to scripts, unless you switch that on, because both could break pages. Script deferral only ran with browser analysis on, and does not exist in ASP.NET Core. If your pages counted on the added `width` and `height`, layout shift can go up. Switch them on with `--enable-image-dimensions` and `--enable-script-deferral`, or in ASP.NET Core with `EnableImageDimensions` under `PageSpeed:Html`; first check that a stylesheet rule that sets only a width has `height: auto`, and the other way round. ASP.NET Core: remove `"EnableImageDimensions": true` from an `appsettings.json` that started as a copy of our sample, unless you want the feature. Nothing changes for the Apache, nginx and IIS modules, where `insert_image_dimensions` and `defer_javascript` were already off by default.
- **Your site is behind a CDN or another shared cache.** Purge pages, stylesheets, scripts and images there after the upgrade. It can still hold optimized copies of files with an `integrity` hash, damaged PNG images and stylesheets, pages with a broken address of a compressed file, and results of the issues under Security. Update the module and every optimizer first, on all servers.
- **You edited settings files on Debian or Ubuntu.** `apt` asks which version to keep. Without a terminal the upgrade stops there with exit code 100, and the site keeps running. To keep your files and finish, run `sudo dpkg --force-confdef --force-confold --configure -a`. In scripts, use `apt-get -o Dpkg::Options::=--force-confold upgrade`. From 2.13.0 this concerns `pagespeed_daemon.conf` and `/etc/default/pagespeed-optimizer`; from 2.10.0 also `pagespeed.conf`.
- **nginx has only `gzip on;`, and a proxy in front edits stylesheets or scripts.** These files are now compressed in blocks with `pagespeed on;`, also for proxies. Add `proxy_set_header Accept-Encoding "";` to that proxy, or `pagespeed gzip off;` in the block to keep the earlier behavior.
- **You proxy files with `MapProxyDomain` on nginx or Apache.** If the origin needs more than 5 seconds for a file, or breaks it off, visitors now get an error, or on nginx a download that breaks off. Before, they got only the first part, with status 200. For large or slow files, raise the time in milliseconds in the server or virtual host: `pagespeed FetcherTimeOutMs 60000;` on nginx, `ModPagespeedFetcherTimeOutMs 60000` on Apache. It applies to everything the module fetches for that server. Files over 256 MB always fail this way, whatever the time: use `proxy_pass` or `ProxyPass` for them.
  - The error also comes for an `https` origin that sends neither `Content-Length` nor chunks and closes the connection without ending TLS properly: the module cannot tell whether the file is complete. Let that origin send a `Content-Length`, or use `proxy_pass` or `ProxyPass` for it. Raising `FetcherTimeOutMs` does not help in this case.
- **You wrote a cache size with a unit.** `CACHE_SIZE=2G` or `--cache-size 2G` was read as 2 bytes, and the optimizer ran without a cache. It now creates a cache of 2 GiB: check that there is room.
- **Two web servers share one `FileCachePath`.** Give each its own. If only one is upgraded, the other can start with an empty cache.
- **Sites on one `FileCachePath` have different sizes.** Set `FileCacheSizeKb` once at the top level. The cache now gets the largest value that one of them sets.
- **You use Helm and set the sizes yourself.** Make `cache.sizeLimit` larger than `worker.cacheSize`, or `helm upgrade` stops with an error.
- **You use `cache.flush` with `EnableCachePurge on`.** The file now works there too. Before the upgrade, remove a `cache.flush` with a time in the future, because it empties the cache again when that time comes.
- **Scripts purge through a console with `PublicAdminAccess on`.** Run them on the server itself, or set `BlockPurges none`. Purging a URL and deleting a cache entry are refused from elsewhere.
- **Scripts call the screenshot or waterfall captures.** Remove the calls, and `--allow-private-urls` from your configuration. The captures answered 504 for every page and are removed: the optimizer now answers `410 Gone`, and behind the ASP.NET Core middleware the calls reach your application, normally a 404.
- **Scripts read the console's cache lookups.** For a URL without a record they now answer `no_record_returned`, was `not_in_index`.
- **You fetch Web Bot Auth or RSL-CAP key directories through a proxy or with an `allow_` keyword in `FetchHttps`.** Use a local key file instead. Key directories are now always fetched directly and with a verified certificate.
- **A `WebBotAuthKeyDirectoryUrl` must stay unfetched.** Take it off `WebBotAuthKeyDirectoryAllowlist`. It is now fetched without `WebBotAuthDirectoryHost` too.
- **A proxy filters option headers such as `PageSpeedFilters`.** Make that rule ignore case. The module now accepts them in lower case, as every HTTP/2 request sends them. `RequestOptionOverride` limits them as before.
- **You set `--svg-color-precision`.** Look at your SVG images after the upgrade. The value now applies to every image, so they can look different and change in size.
- **You have an alert on `image_rewrites_dropped_mime_type_unknown`, or graphs of `pcache-cohorts-beacon_cohort_*`.** Lower the threshold, because SVG and ICO images no longer count there. The second group is replaced by four groups named `pcache-cohorts-beacon_*`.

**Good to know:**

- Animations of more than 36 frames are no longer converted to AVIF. They are served as animated WebP where `convert_to_webp_animated` is on and the browser accepts it, and otherwise unchanged.
- nginx with only `gzip on;`: the extra compression costs some CPU per response, in our test about 0.13 ms more for a 28 KB stylesheet, which was sent at a fifth of its size. Compressed answers have no `Content-Length` and no byte ranges.
- Critical CSS and critical images are measured again. Pages get critical CSS back as visitors open them.
- `BlockPurges` in a directory or `.htaccess` file goes before the value of the site, in both directions. Someone who can write a `.htaccess` file can therefore allow purges of single URLs with the purge method for that directory again. Purges of the whole cache stay with the site.
- Helm: the default memory limit of the worker is `2Gi`, was `1Gi`.
- nginx: a server block that sets `WebBotAuth*` options starts with a cold cache once.

**Going back to 2.13.0:** downgrade the module and the optimizer together, and change `v4` back to `v3` where you set the path yourself. Then restart the optimizer and the web server. The cache starts empty, and the `v4` directory stays until you delete it.

**Shared caches:**

- **memcached and Redis start empty too; you do not have to flush them.** The new release does not read what an earlier one stored: its keys all start with `v10/`. Servers on both releases can share one memcached or Redis during the upgrade. The old entries stay until memcached needs the room or, in Redis, until `RedisTTLSec` ends. If you run Redis without `RedisTTLSec` and without an eviction policy such as `allkeys-lru`, the old entries keep taking up memory, and a Redis that reaches its memory limit refuses new entries. Remove them once no server runs the earlier release. If only mod_pagespeed uses this Redis database, delete every key that does not start with `v10/`. If other applications use it too, do not delete by that rule: their keys do not start with `v10/` either. After a rollback, the earlier release finds its old entries again, including any you purged in the meantime: flush memcached or Redis when you roll back.

**What the security fixes change:**

- If your Content-Security-Policy lists scripts of the module by hash, compute the hashes again.
- On a page that may be private, `outline_javascript`, `outline_css`, `hint_preload_subresources` and `insert_dns_prefetch` do nothing. On a site that sends `Vary: Cookie`, that includes every visitor with a cookie. A personal page without such a mark cannot be recognized: send `Cache-Control: private` on those pages before you use these filters.
- A server behind `MapProxyDomain` gets fewer request headers, and no `Referer`. If the mapped server only serves files with a `Referer` of your site, allow this server in another way. Its redirects are not stored.
- Envoy, on a listener without an IP address: set an origin mapping if the site is not served at 127.0.0.1, port 80 or 443.
- Apache: move `ModPagespeedCacheFragment`, `ModPagespeedDownstreamCachePurgeLocationPrefix`, `ModPagespeedProxySuffix` and `ModPagespeedRemoteConfigurationUrl` from `.htaccess` to the server or virtual host configuration. In `.htaccess` they are now ignored; the pages keep working, and the error log names the directive and the file.
- nginx: the statistics, console, admin and messages paths and the purge method answer only where the configuration has the module on for that `server` block or `location`. If you read the messages path or purge on a site where the module is not on, use a site where it is.
- nginx and Apache, cache and log folders: if every account can write to the folder of `FileCachePath` or `LogDir`, the module closes it at a start or reload and replaces the cache files in it. When the server starts as root, the folder first gets the user of the server's workers as its owner, so that they can go on writing there; nginx did that before, Apache is new. Where that is not possible, for example on a network share, or when the folder belongs to another account and also holds other files, the module leaves the folder open and names it in the error log (on nginx only with `error_log ... warn;`). Then give the folder to the user of the server's workers with `chown` and restart the server. If another account has to write there, for example to touch `cache.flush`, give it access through the group: `chgrp` and `chmod 0775`. The module leaves folders with group access or a sticky bit as you set them. It cannot close a folder on a mount with fixed rights, and it only logs a warning when the configured folder is a link, or when a folder above it is open and holds other things too.
- **`MapOriginDomain`: add the host header to each line that needs it.** Each line now keeps its own host header. Before, the last line for a server set it for every domain on that server. If several `MapOriginDomain` lines name the same server and only the last one gives a host header, add that header to each line that needs it.
- nginx: the history of the console's graphs starts empty once, because every account could write to the old statistics logs. Only nginx in the foreground (`daemon off`) with a umask of 022 keeps it. The same goes for the decision log of the rule packs, if you use it; its old files stay in the log folder, under `packs.untrusted-` and a number.
- Two servers that do not start as root, run under different users and share one `FileCachePath` through a group no longer share one cache volume. Give each its own folder.
- IIS: setup renames the old cache and log folders once, to `cache.pre-install-<number>` and `logs.pre-install-<number>`. The cache and the history of the console's graphs start empty. Only administrators can open the renamed folders; delete them when you no longer need them.
- IIS: before you upgrade, check with `dir /q` who owns `pagespeed.config` and `iiswebspeed.config` in `C:\ProgramData\We-Amp\PageSpeed` and `C:\ProgramData\We-Amp\IISWebSpeed`. When the owner is not SYSTEM or an administrator, or the file has a second name (a hard link), the upgrade stops before it changes anything, and the installed version keeps working. The message gives the general steps. To get the name of the file and the exact commands in the Application log, source "We-Amp PageSpeed Installer", start the installer from an administrator Command Prompt.
- IIS: the upgrade also stops when `We-Amp`, `PageSpeed` or `IISWebSpeed` in `C:\ProgramData` is a link to another place. Put the folder with your settings there instead. To keep the cache and the logs on another disk, set `FileCachePath` and `LogDir`.
- IIS: when setup stops because a folder is in use, the old version may already be removed. The sites then run without the module until the installer has run again. Close the program that has the folder open, or restart the server, and run the installer again. When you start the installer from an administrator Command Prompt, the Application log names the folder.
- IIS: an application pool with an account of its own that is not in IIS_IUSRS needs rights on the cache and log folders again, or its sites are not optimized. The commands are in the [installation guide](https://modpagespeed.com/docs/install-iis/#folder-rights).
- cPanel (EasyApache 4): the module's own pages are closed after the update. If you never changed `/etc/apache2/conf.d/pagespeed.conf`, the update does this for you. If you did, your file stays as it is and the new one is next to it as `pagespeed.conf.rpmnew`. Then add a new block at the end of your own file: a line `<IfModule pagespeed_module>`, the six lines named here, and a line `</IfModule>`. Restart Apache afterwards (`/scripts/restartsrv_httpd`). The six lines: `ModPagespeedStatisticsDomains Disallow *`, `ModPagespeedGlobalStatisticsDomains Disallow *`, `ModPagespeedMessagesDomains Disallow *`, `ModPagespeedConsoleDomains Disallow *`, `ModPagespeedAdminDomains Disallow *` and `ModPagespeedGlobalAdminDomains Disallow *`. To empty the cache, run `touch /var/cache/mod_pagespeed/cache.flush` as root. To use a page, first replace `Require local` in the `<Location>` blocks of that file by a rule for your own address, such as `Require ip 192.0.2.10`: with `Require local`, every account on the server can open the page. Then add a line with `Allow` and a host name below the `Disallow` line of that page. The last line that matches counts, so an `Allow` line that you already have must move below it too.
  - These lines do not cover the `PURGE` method, which is off by default. If you turned it on, anyone who can reach the server can empty the cache with it, other accounts on the server included. The simplest way to stop that, from 2.14.0, is `ModPagespeedBlockPurges all` in the server configuration. It refuses every purge over the network, and `cache.flush` keeps working. To keep `PURGE` for yourself, put this in the server configuration instead, with your own address:

    ```apache
    <Location "/">
      <If "%{REQUEST_METHOD} == 'PURGE' && ! -R '192.0.2.10'">
        Require all denied
        Satisfy All
      </If>
    </Location>
    ```

    Do not use an address of the server itself, such as `127.0.0.1`: every account can send requests from there. Use the block as it is: a shorter form does not hold on a server with other accounts.
- **ASP.NET Core package behind a proxy or TLS terminator: list the proxy for `UseForwardedHeaders()` before you upgrade.** The app now accepts `X-Forwarded-For`, `X-Forwarded-Proto` and `X-Forwarded-Host` on optimized requests only from a proxy named in `KnownProxies` or `KnownNetworks` (from .NET 10: `KnownIPNetworks`), as on all other requests. Without it, pages can show a redirect loop with `UseHttpsRedirection()`, links that start with `http://`, or the proxy's address in place of the visitor's. Where the proxy's address is not known in advance, clear both lists and make sure the app can only be reached through the proxy.
- **ASP.NET Core package: send what the app gives only to some client addresses with `Cache-Control: private` or `no-store`.** The optimizer is a shared cache: it keeps a stylesheet, script or image that such a cache may keep, and gives it to every visitor. A file without a `Cache-Control` header is one of those. So a rule by client address in the app needs that header too, also when the app refuses everyone else, and `ExcludePaths` is not enough for files. This is not new in this version. The package's README shows how to add the header to static files. Adding the header does not remove copies that are already stored: if you add it after the upgrade, then also empty the optimizer's cache folder (`Cache.FileCachePath`) while the app is stopped, and a CDN in front of the app. The app sees the optimizer's own requests from the address `224.0.0.0`; do not admit that address to such a file.
- `LoadFromFile`: a file whose address has an escaped character, such as `caf%C3%A9.css`, is now fetched over HTTP from the site's own server. A space (`%20`) is still read from disk.
- Very large or unusual stylesheets and images are served as they are, or only partly optimized.

The [upgrade guide](https://modpagespeed.com/docs/upgrade/) has the commands for each platform.

## mod_pagespeed module

### Added

- `BlockPurges` and `IgnoreClientDirectives`, for the server, a site or a directory. The statistics `purges_blocked` and `client_directives_ignored` count what they do.
- `RewritePictureSources` and `RewriteDataSrcset`, both on by default. At most 256 image addresses per page are optimized in the lists that are new in this release.
- Prometheus metrics: add `?format=prometheus` to a statistics page. The access rules of that page apply.
- Pages whose Content-Security-Policy uses a nonce get the module's image beacon, `add_instrumentation` and speculation rules. This works for a policy set by the application or by nginx `add_header`, not for one from Apache's mod_headers or IIS `customHeaders`.
- Apache: Web Bot Auth signatures are checked with `ModPagespeedWebBotAuth on`, as on nginx. `WebBotAuthKeyDirectoryUrl` takes up to 16 key directories, and `WebBotAuthAcceptUnknownSigners` (off by default) serves requests from unknown signers as those of a known agent.
- The admin console shows savings by host, signed agents by signer, savings over the last 24 hours and 7 days, and why the web server cannot use the optimizer's cache.
- New statistics for the HTML cache, failed fetches, reloads and restarts.

### Changed

- The cache has a new file format, and old cache files are removed when no process has them open. This works on local file systems. On IIS it applies to the directories the module makes itself.
- An optimizer cache that is missing or damaged no longer keeps the web server from starting. In-place optimization stays off until the cache is usable.
- Purging a URL or the whole cache from the admin console also clears the copies kept for in-place optimization. The answer says what the purge did.
- With `PublicAdminAccess on`, the console purges and deletes only for requests from the server itself. Whoever can open the console can also look up whether a URL is in the module's cache: on a site's own console for that site, and on the whole-server console for every site of the server. `PublicAdminAccess` does not change that. To close it, restrict who can reach the admin pages with the web server's own rules or the network.
- The response to a request with `Cache-Control: no-store` is not stored for files either.
- Fewer round trips to memcached and Redis for each HTML page.
- The module's scripts are left out of a page whose Content-Security-Policy would block them.

### Fixed

- **Files that you store compressed are no longer damaged.** Some sites store a stylesheet, script or SVG image already compressed, for example as `site.css.br`, and send it with its own `Content-Encoding`. mod_pagespeed could send the compressed contents without that header, or change them, and browsers could then not read the file. Brotli and zstd files are now left alone, and the web server itself answers every URL that ends in `.br`, `.gz` or `.zst`. In 2.13.0:

  | Server | In pages that link to the file | At the file's own address |
  |---|---|---|
  | nginx | brotli and zstd | not affected |
  | Apache | brotli and zstd | brotli and zstd, if a header rule (`Header set Content-Encoding`) states the encoding. Without the optimizer also `.css.gz` and `.js.gz`, for clients that do not accept gzip |
  | IIS | brotli and zstd | with the optimizer `.css.br` and `.css.zst`; without it `.css.gz` and `.js.gz` |

  If you cannot update yet, add a `Disallow` line for each kind of file you use: `pagespeed Disallow *.css.br*;` on nginx, `ModPagespeedDisallow *.css.br*` on Apache, and `pagespeed Disallow *.css.br*` in `pagespeed.config` on IIS. The `*` at the end makes the line match links with a query string too.
- **Some PNG images with transparency are no longer damaged.** When such an image was optimized, the file could be broken, black and grey pixels could become transparent, or partly transparent grey pixels could become fully transparent.
- **CSS written by Tailwind CSS v4 keeps working when it is minified.** An empty fallback, as in `var(--tw-blur, )`, was lost, and browsers then ignored the whole declaration. Filter, backdrop filter, transform and numeric font utilities could stop working.
- A stylesheet that a page loads with `<link rel="preload" as="style">` and an `onload` attribute, as loadCSS does, is no longer removed from the page.
- When an `@import` is replaced with the imported rules, the `media` of the `<link>` or `<style>` works again. With a media query such as `screen and (min-width: 768px)`, the imported rules never applied. With `media="print" onload="this.media='all'"`, they stayed print-only.
- `inline_javascript` leaves a script with an `onload` attribute as it is. After inlining, that handler never ran.
- An HTML fragment that starts with a part of a table, such as `<tr>`, no longer gets a `<head/>` in front of it. Pages that insert such fragments, as htmx does, lost the rows and cells.
- `Cache-Control: no-transform` on a stylesheet, script or image is honored again with the optimizer. It was not since 2.7.0.
- Sites with PageSpeed `unplugged` are served normally. This did not work on IIS, and in 2.13.0 also not on Apache and nginx with the HTML cache on; on nginx, `pagespeed off` was affected in the same way. Until you update, use `off` instead on IIS and Apache, and `pagespeed standby;` on nginx.
- CSS: combining, flattening and minifying no longer change which rules apply when a stylesheet has a stray `;` or unfinished text.
- `prioritize_critical_css` handles stylesheets that declare no character set. A stylesheet in another character set than the page is no longer inlined with garbled characters.
- Critical CSS and critical images: browser reports are no longer lost on busy pages, and crawlers no longer keep a page from being measured.
- nginx: a reload no longer loses requests that are still open.
- nginx with `daemon off`, as in most containers: a reload or stop signal is no longer lost when it comes while nginx is busy with its start or with another reload.
- nginx: a reload after removing the module no longer crashes the master process. When you remove the module from 2.13.0 or earlier, restart nginx instead of reloading it.
- nginx: files that are already compressed are not compressed twice, `Vary: Accept-Encoding` is not sent twice, your own `gzip_proxied` works below `pagespeed on;`, and a revalidated file is answered with 304.
- Apache: a child process that is stopped during a request, or ends while the HTML cache is in use, no longer crashes, except in rare cases. A Content-Security-Policy from a CGI script or PHP-FPM is honored.
- IIS: a new site uses its disk cache right away, a busy page no longer stays unoptimized until its cache entry expires, and the statistics history no longer starts over when the log is full.
- IIS: the worker process could crash while it was recycled or stopped, or in rare cases when the configuration changed. This is fixed.
- IIS: a download over 16 MiB is passed straight to IIS. Without the optimizer, so is a smaller archive, video or document. Before, such files were read into memory in full first.
- With `EnableCachePurge on` and more than one `FileCachePath`, an edit of the `cache.purge` file of a quiet site takes effect within about five seconds. Before, a busy site could delay it.
- nginx and Apache: with `WebBotAuthPublicCounter` on for several virtual hosts, each virtual host now names the agents from its own list only.
- The sample configurations for Apache and nginx work again. The web server did not start with them.
- Envoy: pages on an HTTPS listener are optimized.
- Enterprise Linux 10 with SELinux enforcing: the optimizer worker starts. With the Apache package of 2.13.0 and earlier it did not (`Failed to bind to /run/pagespeed-optimizer/notify.sock` in its journal), so in-place optimization stayed off; the web server itself kept working. Enterprise Linux 9 is not affected. If you cannot update yet, run this once as root. It survives a reboot:

  ```bash
  dnf install policycoreutils-python-utils
  semanage fcontext -a -t pagespeed_runtime_t '/run/pagespeed-optimizer(/.*)?'
  semanage fcontext -a -f s -t pagespeed_notify_t '/run/pagespeed-optimizer/notify\.sock'
  semanage fcontext -a -f s -t pagespeed_notify_t '/run/pagespeed-optimizer/notify\.sock\.health'
  systemctl reset-failed pagespeed-optimizer
  systemctl restart pagespeed-optimizer httpd
  ```

  These rules do not get in the way of the update, and are no longer needed after it. Remove them then:

  ```bash
  semanage fcontext -d '/run/pagespeed-optimizer(/.*)?'
  semanage fcontext -d -f s '/run/pagespeed-optimizer/notify\.sock'
  semanage fcontext -d -f s '/run/pagespeed-optimizer/notify\.sock\.health'
  ```
- `pagespeed-doctor` no longer advises a command after which the optimizer worker did not start. When the web server user was not in the `pagespeed` group, it told you to give the optimizer's cache directory to that user. It now names the missing group membership. If you followed the old advice, run the new `pagespeed-doctor` as root: it recognizes the wrong owner and prints the command that gives the directory back.
- With the optimizer worker, an optimized CSS, JavaScript or image file could be sent without headers that the application set on it. Headers set in the server's configuration were not affected. Update recommended for sites whose application sets its own headers on such files.
- IIS: after an upgrade that fails and is rolled back, the sites are served without the module until the installer has run again. Before, every site on the server could answer 503 until then. That can still happen when another program has the IIS configuration open during setup; run the installer again.
- **ASP.NET Core package: redirects keep the port of the request.** With the app on a port other than 80 or 443, a redirect such as the one to the login page pointed at the default port.
- **ASP.NET Core package: WebSocket connections work with the documented setup,** also for SignalR and Blazor Server.
- **ASP.NET Core package: the app starts as the main process of a container.** An app that was process 1 of its container, the usual way to run one, stopped at startup because the bundled nginx did not start. `docker run --init` or `Sidecar.UseLaunchShim = false` is no longer needed for this.
- **ASP.NET Core package: the app starts with `Cache.LogDirectory` set.** With a log directory of its own, the app stopped at startup because the bundled nginx looked for a folder that did not exist.

## Optimizer worker, library and images

### Added

- Sizes can have a unit: `--cache-size 2G`, `CACHE_SIZE=512M`, or `"max_html_size": "6M"` in the settings file.
- `--block-purges` makes the management API refuse purges, all of them or only those of the whole cache.
- `--reset-serve-counters` sets the savings counters back to zero.
- The nginx directive `pagespeed_ignore_client_directives` and the ASP.NET Core option `IgnoreClientDirectives`. The older names `pagespeed_force_refresh` and `pagespeed_force_refresh_html` keep working.
- C API 1.20: `ps_cache_attach` opens a cache volume that another process owns, and never creates or changes it.

### Changed

- The default cache directory is now `/var/cache/pagespeed-optimizer/v4`. Old volumes are removed when no process has them open.
- The savings counters survive a restart of the optimizer. They start from zero once with this release.
- On Linux, the optimizer worker now clears the memory it requests before using it.
- AVIF originals are served as they are, also when the server sends them with another image type or without one. Images in other formats are converted to AVIF as before.
- Image dimensions and script deferral are off by default (Docker images, Helm chart; image dimensions also in ASP.NET Core), and more careful when you switch them on. The modules do not change.

### Fixed

- Files stored with brotli or zstd compression are left as they are.
- Some PNG images with transparency are no longer damaged, as in the module.
- Animated GIFs that play for ever keep playing when the optimizer serves them as WebP. Before, the WebP animation played once and then stopped.
- A page whose Content-Security-Policy blocks the optimizer's stylesheet loader keeps its stylesheets as they are. Before, a deferred stylesheet was never applied there.
- The feature switches on the settings page of the web console work again.
- The nginx module no longer holds up requests when the cache file cannot be opened, and keeps its settings when the published settings file is missing or incomplete.
- The default number of worker threads follows a CPU limit set on the systemd service.
- A fixed `--svg-color-precision` now applies to every image.
- The list of cached URLs no longer keeps URLs whose entries are gone.

### Removed

- Screenshot and waterfall captures. Critical CSS, page measurements, coverage and rendered Markdown are unchanged.

## Known issues

- **JPEG photos can come out turned when the module itself optimizes them.** This concerns photos that are stored sideways and carry an EXIF orientation tag, as many phones make them. The optimized image can lose the tag, and the photo then shows turned by a quarter or half turn, or mirrored. This is not new in 2.14.0. There are two workarounds:
  - Exclude those photos with a `Disallow` line, for example `ModPagespeedDisallow */photos/*` on Apache or `pagespeed Disallow */photos/*;` on nginx. They are then served as you stored them, without optimization.
  - Run the optimizer worker and set `ModPagespeedImagePreserveURLs on` on Apache or `pagespeed ImagePreserveURLs on;` on nginx. The worker turns such photos the right way. The addresses of images in your pages then stay as they are, and images are not resized to the size in the HTML.

  Both workarounds were tested on nginx and Apache.
- **Animated GIFs that play for ever stop after one play when the module itself converts them to WebP.** This is not new in 2.14.0. It happens only with `convert_to_webp_animated` on, which is not the default; `RewriteLevel AllFilters` also turns it on. Until it is fixed, turn that filter off, in the same server, site or directory where it was turned on: `ModPagespeedDisableFilters convert_to_webp_animated` on Apache, `pagespeed DisableFilters convert_to_webp_animated;` on nginx, and `pagespeed DisableFilters convert_to_webp_animated` in `pagespeed.config` on IIS.
- **Compressed files with a plain name.** A gzip file named, for example, `site.css` on IIS without the optimizer, and a brotli or zstd file with such a name in a directory that `LoadFromFile` maps, can still be damaged. Give the file a name that shows the compression, such as `site.css.gz`, or add a `Disallow` line for it.
- **Images saved in a wider colour space lose some colour.** This concerns photos and other images in JPEG or PNG that use Display P3, as recent phones save them, or Adobe RGB, as many cameras can save them. The optimized image no longer has the colour profile, so browsers show its colours less saturated. This is not new in 2.14.0. JPEG photos in CMYK, the format for print, that carry a colour profile are affected too: in some browsers their colours are then clearly wrong. There are two workarounds:
  - For JPEG and PNG: exclude those images with a `Disallow` line whose pattern matches your files, for example `ModPagespeedDisallow "*/photos/*"` on Apache or `pagespeed Disallow "*/photos/*";` on nginx. They are then served as you stored them, without optimization. This also works for photos that come out turned.
  - For JPEG only: keep the profile in every JPEG image. For PNG this does not help, only the `Disallow` line does. Use `ModPagespeedDisableFilters strip_image_color_profile,convert_jpeg_to_webp` on Apache or `pagespeed DisableFilters strip_image_color_profile,convert_jpeg_to_webp;` on nginx. If you enabled `convert_jpeg_to_avif`, take that out as well. With the optimizer worker, also add `ModPagespeedInPlaceResourceOptimization off` or `pagespeed InPlaceResourceOptimization off;`. The cost: JPEG images are no longer converted to WebP or AVIF, so most browsers get larger files, and with in-place optimization off, files requested at their original address are not optimized.

  Both workarounds were tested on nginx and Apache, with and without the optimizer worker.

# mod_pagespeed 2.13.0 Release Notes

**Release date:** 2026-12-16

**Status:** Stable

## Security

Update recommended for all of the following.

**mod_pagespeed module**

- **Envoy filter: fixed a memory leak that could exhaust memory under sustained traffic; update recommended.** A long-running Envoy kept growing until it was restarted. Two related memory and stability issues on client disconnects are fixed with it. Other servers are not affected. Affects releases 2.5.0 through 2.12.0.
- **Fixed a caching issue for requests and responses with an unusually large number of headers; update recommended.** This closes a case where a personalised response could be cached and served to other users. Such requests are now treated as carrying cookies and credentials, so their responses are neither stored by in-place optimization nor given a shared-cache lifetime, and responses with an unusually large number of headers are not cached either. The warning about header lines past the limit is logged once per message instead of once per line.
- **IIS: HTTPS fetches now verify the host name even when self-signed certificates are allowed, and the `FetchHttps` setting is honoured; update recommended.** `FetchHttps` keywords on IIS now have the same meaning as on Apache and nginx. See Upgrading.
- **Responses fetched with `UseNativeFetcher on` are now bounded like the default fetcher's; update recommended.** They have the same body size limit and the same total response-header size limit as the default fetcher; a response over either limit fails the fetch.
- **Image rewriting now also bounds the memory a GIF's declared screen size can require; update recommended.**
- **Bundled libraries updated: curl 8.24.0 and libpng 1.6.59.** curl 8.24.0 includes the fixes for the 38 vulnerabilities published with curl 8.23.0 and 8.24.0; libpng 1.6.59 includes the fix for CVE-2026-46675 and an additional memory-safety fix. These vulnerabilities are not known to affect the module as shipped, so this is a hardening update that keeps the bundled versions current. See Upgrading for a certificate requirement that comes with curl 8.24.0.

**pagespeed-optimizer worker, library and images**

- **Image optimization now enforces its decode size budget on every format and code path; update recommended.** This bounds the memory and CPU a malformed or oversized image can make the optimizer use. See Changed and Upgrading for the behaviour changes.
- **A crafted JPEG image could make image optimization use excessive CPU; such images are now served unchanged. Update recommended.**
- **Image optimization now also bounds the memory a GIF's declared screen size can require; update recommended.**
- **Outbound fetches refuse more non-public destinations; update recommended.** This covers a cloud metadata address outside the link-local range, the documentation and other special-purpose ranges, IPv6 addresses outside the global unicast space, and malformed or non-ASCII host names.
- **The bundled JPEG codec is updated to a newer upstream revision and picks up upstream memory-safety fixes, including one in chroma upsampling; update recommended.**
- **Bundled libraries updated: zlib 1.4 and libpng 1.6.59.** zlib 1.4 includes the upstream fixes for CVE-2026-85091, CVE-2026-4738 and several other memory-safety issues; libpng 1.6.59 includes the upstream fix for CVE-2026-46675 and an additional memory-safety fix. These vulnerabilities are not known to affect the optimizer as shipped, so this is a hardening update that keeps the bundled versions current.

## Upgrading

- **Envoy: if your filter configuration has a `circuit_breaker` block, it now takes effect.** The breaker is off when the block is absent; a block without `enabled` turns it on. One breaker covers all origins: after `failure_threshold` consecutive failed fetches of resources to optimize (default 5), from any origin, PageSpeed stops those fetches on every site this Envoy serves, until test fetches succeed `success_threshold` times (default 2) after `timeout_ms` (default 30000). Server errors and failed fetches count as failures; 4xx responses do not. While it is open, resources that need a new fetch are left unoptimized; optimized resource URLs that were already handed out are still served, and HTML and proxied requests are not affected. PageSpeed's admin and health replies carry an `X-PageSpeed-Degraded` header meanwhile, and the breaker logs each change of its state, not each fetch. Remove the block, or set `enabled: false`, to keep the previous behaviour.
- **Flush the cache after upgrading.** Purge the HTML cache and the optimizer's cache once the new version is running. Cached entries from earlier releases are not guaranteed to match the new behaviour (for example, a Markdown copy cut off at the token limit stays in use until its page changes or the cache is purged).
- **Upgrade the nginx module and the worker together.** A worker from 2.6 through 2.12 paired with a newer nginx module logs a warning each time nginx drops a cached entry, and may leave a re-fetched page not optimized until the worker is restarted or upgraded; responses stay correct.
- **HTTPS origins need a certificate with a Subject Alternative Name (Linux).** The bundled curl 8.24.0 no longer falls back to the subject Common Name when it checks the host name. This affects origin and proxy-origin HTTPS fetches by the curl fetcher on Linux for Apache, Envoy and nginx; Windows uses Schannel and is unaffected. The host name is still checked with `allow_self_signed`, so a self-signed or internal certificate without a Subject Alternative Name now fails. Reissue such certificates with a Subject Alternative Name that lists the host name.
- **IIS: `FetchHttps` now reads like on Apache and nginx.** HTTPS resources are fetched only when the value includes `enable` (the default). A value with only certificate keywords, such as `FetchHttps allow_self_signed`, now turns HTTPS fetching off; write `FetchHttps enable,allow_self_signed`. With `allow_self_signed` or `allow_unknown_certificate_authority`, the origin's certificate must still name the host in the fetched URL. For a `localhost` URL the module connects to `127.0.0.1` (and, if that fails, to `::1`), so the certificate must list that address. `allow_certificate_not_yet_valid` is not supported on IIS; it is ignored with a warning in the log.
- **IIS behind a TLS-terminating proxy: set `RespectXForwardedProto on`.** IIS used to apply `X-Forwarded-Proto` whatever `RespectXForwardedProto` said. A site behind a proxy that terminates TLS and sends `X-Forwarded-Proto: https` now needs `pagespeed RespectXForwardedProto on` in its `pagespeed.config` (or the machine-wide one) for the module to keep treating its pages as https. Without it, the module uses the scheme of the connection from the proxy. If the proxy reaches IIS on a port other than the default for that connection (80 for http, 443 for https), that port now stays in the URL the module works with. Either bind the site to the default port for that connection behind the proxy, or map the public address onto the back-end one and fetch the back-end address from the server itself, for example for a site on port 8080: `pagespeed MapRewriteDomain https://www.example.com https://www.example.com:8080` and `pagespeed MapOriginDomain http://localhost:8080 https://www.example.com:8080`. Rewritten resource URLs then name the public address.
- **IIS: a refused cache purge is now answered `403`.** When `PurgeMethod` is set and the access rules refuse a request with that method, the module now answers it with `403` instead of passing it on to the site. If the site's own application uses a request method with the same name, set `PurgeMethod` to a different name.
- **IIS installer after IISpeed:** a server that already installed an affected version keeps the seeded default `pagespeed.config` files; remove them to let the IISpeed files apply again.
- **Agent traffic counting is on by default on every install.** Turn it off with `ModPagespeedAgentClassCounters off` (Apache), `pagespeed AgentClassCounters off;` (nginx), `pagespeed AgentClassCounters off` (IIS configuration file) or `AgentClassCounters: "off"` in a virtual host's `custom_options` (Envoy). Where `DaemonHtmlCache` was already on, the existing counters now count HTML pages and Markdown answers only, so their totals drop.
- **HTML cache grace window.** With an optimizer library that publishes C API 1.18, `DaemonHtmlCache serve-cached-html` with `DaemonHtmlCacheServeScope agents` answers agents a stored page past a shorter origin lifetime, up to `DaemonHtmlCacheMaxAge`. A stored page past its lifetime is also removed when its origin now answers with something the cache would not store, or with a redirect or a 4xx other than 429. Removal on these answers applies only while `DaemonHtmlCacheGrace` is not 0. On IIS the same applies to Markdown copies under `serve-variants` too. Other modes are unchanged. Set `DaemonHtmlCacheGrace 0` to keep the earlier behaviour. With an older library nothing changes.
- **Apache and IIS: the HTML cache now checks the circuit breaker the way nginx does.** A request is not answered from the HTML cache while the breaker record cannot be read without waiting; it goes to the origin instead. After a breaker re-arm, the first request in a server process that finds it waits at most 250 ms for the background check to adopt the re-arm; requests that find it while that check runs do not wait. If the check cannot adopt it (for example, the purge-epoch file cannot be read), the first such request of the next breaker interval waits again, so the wait is at most 250 ms per breaker interval (5 seconds at most) in each process. A request that is not adopted in time goes to the origin.
- **Latency histograms reset** on upgrade (as on every restart), and their bucket bounds change.
- **Optimizer service unit (Linux packages):** the packaged systemd unit now sets `MemoryMax=75%` as a memory backstop for the daemon; raise it with a drop-in if needed (see the comment in the unit). It also sets `OOMPolicy=continue`: when the browser used for browser analysis is killed for running out of memory, only the browser restarts and the service keeps running. The unit status no longer shows such a kill; watch the new `pagespeed_browser_chrome_sigkills_total` metric (`chrome_sigkills` in the browser status) instead.
- **Optimizer images over the decode budget** get no converted formats; a PNG or animated GIF beyond it is served unchanged (see Changed).
- **Image quality-check scores may differ very slightly** from earlier releases, because large images are now compared in tiles.
- **Quick-start (combined) Docker image:** 16 `PAGESPEED_*` variables that were ignored before now take effect (among them `PAGESPEED_AGENT_OPTIMIZE`, `PAGESPEED_WEB_BOT_AUTH`, `PAGESPEED_RSL_CAP_*`, `PAGESPEED_SVG_MODE`). Check their values first, because the optimizer does not start with an invalid value.
- **Docker images and Helm `worker.extraArgs`:** container arguments now reach the worker and come after the environment variables, so for single-value options the argument wins; repeatable options add up, and a switch turned on by an environment variable cannot be turned off by an argument.
- **Helm chart:** `cache.sizeLimit` now defaults to `1536Mi`. If you set `cache.sizeLimit` yourself, nothing changes; if you raise `worker.cacheSize`, keep `cache.sizeLimit` at 1.5 times it or more.
- **rpm-based systems:** `dnf remove pagespeed-optimizer` now keeps `/etc/pagespeed-optimizer/daemon.env` and `/var/cache/pagespeed-optimizer`. To delete them run `sudo rm -rf /etc/pagespeed-optimizer /var/cache/pagespeed-optimizer` after removing the package.
- **Critical CSS:** pages are re-validated once after upgrading, because the fingerprint of their combined CSS changes.
- **Screenshot and waterfall captures** answer 504 for every page in this release, because the optimizer's browser is isolated from the network (see the Fixed entry and the API reference).
- **Documentation:** the upgrade guide and UPGRADING.md now list the operator actions for each release from 2.9 to 2.12, including `pagespeed_vouch_hosts` for regular-expression server names, the HTML cache starting by itself, and qualifying `WebBotAuthVerifiedBots` and `RslCapIssuer` entries.

## mod_pagespeed module

### Added

- **Opt-in high-density sizes for resized images.** The new `ImageResizeTargetDensityPercent` option (100 to 300) sets how large `resize_images` makes an image relative to its displayed size. The default of 100 keeps today's sizes. 200 serves up to twice the displayed width and height, never more than the original, so images stay sharp on high-density screens. The cost: visitors on standard-density screens download about double the image bytes, and some small images become too large to inline. With a setting above 100, the page layout does not change. The `src` of an image whose `srcset` lists widths, or that has a `sizes` attribute, is not resized. With a density `srcset` (`2x`), or with `responsive_images`, the `src` stays at the displayed size. For sharp images on high-density screens, `responsive_images` is the better route: it adds a 1x/2x `srcset`, so each screen downloads only the size it needs.
- **The HTML cache can answer a stored page for a while past its lifetime (`DaemonHtmlCacheGrace`, experimental).** With an optimizer library that publishes C API 1.18, `serve-cached-html` answers a page, or its Markdown copy, inside a grace window past its lifetime, never past `DaemonHtmlCacheMaxAge` and never past the origin's own `stale-while-revalidate`, while one request per page per 30 seconds in each server process goes to the origin to refresh it. Grace applies under `serve-cached-html` only; IIS, which answers Markdown copies only, also applies it under `serve-variants`. Pages whose origin says `must-revalidate`, `proxy-revalidate` or `no-cache`, and requests that send `max-age` or `min-fresh`, get no stale answer. The `Age` header is the page's true age, the other headers are those of a fresh answer, and no `stale-*` directive is added. Default: 3600 seconds under `DaemonHtmlCacheServeScope agents`, 0 under `all`. New counters `daemon_html_served_stale_grace_*`, `daemon_html_grace_refresh`, `daemon_html_grace_vetoed_*` and `daemon_html_removed_stale_*`; Apache sets the note `pagespeed-html-cache` and nginx the variable `$pagespeed_html_cache` for the access log.
- **Path rules for the HTML cache: `DaemonHtmlCachePolicy <pattern> off`.** A rule keeps the pages whose path matches the pattern out of the HTML cache: they are neither looked up nor stored, in every mode, and a page stored for such a path earlier is removed at the next plain request for it. A pattern starts with `/` or is `*`, where `*` matches any run of characters; it is matched against the path without its query string, ignoring ASCII case, and the first matching rule decides. While any rule is set, a path with an encoded byte, a dot segment or an empty segment is neither looked up nor stored. The directive is accepted for the server and virtual hosts only; a virtual host that sets any rule replaces the rules it would inherit, and the server warns at startup when inherited `off` rules are dropped that way. A refused rule line is logged with its reason and keeps that configuration report-only until it is corrected (serving gap `policy_rule_refused`). Apache sets the note `pagespeed-html-cache-rule` and nginx the variable `$pagespeed_html_cache_rule` to the rule that matched; with optimizer C API 1.19 or later the decision log names it too. New counters: `daemon_html_refused_rule_off`, `daemon_html_refused_rule_noncanonical`, `daemon_html_fallthrough_rule_off`, `daemon_html_fallthrough_rule_noncanonical` and `daemon_html_removed_rule_off`. The diagnostics bundle replaces the rules' values. See `docs/html-cache-serve-variants.md`.
- **More keys for HTML cache path rules: `scope=` and `grace=`.** A `DaemonHtmlCachePolicy` rule can now set `scope=agents` or `scope=all`, who is answered with the stored page on the paths it matches, in place of `DaemonHtmlCacheServeScope`, and `grace=N` (0 to 86400 seconds), their grace window, in place of `DaemonHtmlCacheGrace`; join several keys with commas and no spaces (`scope=all,grace=600`). A rule that opens an agents-only virtual host's paths to every visitor does not take that host's explicit grace, and turns `DaemonHtmlCacheAgentDefaultMaxAge` off there. On a path holding `;` or `\` only `off` applies; a rule's other keys are ignored there (new counter `daemon_html_rule_positive_ignored`), so a path that must not be cached needs an `off` rule ending in `*`. On Apache a rule inside `<ModPagespeedIf>` is refused, and on IIS a line that names the directive but is not read as it, such as an indented one, is refused; either keeps the configuration report-only, as any refused rule does. `pagespeed-doctor` checks the rules of each virtual host in its "Module directives" check (D16), and `pagespeed-doctor --html-cache-path <path>` shows which rule decides a path and the scope and grace it gets. See `docs/html-cache-serve-variants.md`.
- **A default lifetime per path for the HTML cache: `default-max-age=`.** A `DaemonHtmlCachePolicy` rule can now set `default-max-age=N` (0 to 86400 seconds), the lifetime for pages on its paths whose origin sent no caching header at all, in place of `DaemonHtmlCacheAgentDefaultMaxAge` there (`/docs/* default-max-age=600`). It applies under the conditions of that setting (a serving mode with `AgentOptimize on`, an optimizer library with C API 1.15 or later, an anonymous request, and no `Cache-Control`, `Expires`, `Set-Cookie` or other caching header from the origin or the server configuration), except that neither the virtual host's scope nor the rule's own `scope=` limits where such a page is stored; `DaemonHtmlCacheMaxAge` caps it. Such pages are answered to agents only, unless the rule itself also says `scope=all`; they get no automatic grace. `default-max-age=0` gives the paths no default lifetime but does not turn caching off (use `off` for that). Changing the value leaves only the pages stored with it unanswered until they are stored again. New counters `daemon_html_would_store_rule_fill` and `daemon_html_grace_vetoed_rule_fill`. `pagespeed-doctor` checks the key and `pagespeed-doctor --html-cache-path` shows the default lifetime a path gets. See `docs/html-cache-serve-variants.md`.
- **The HTML cache names every piece that keeps it from serving agents, with its fix.** Serving agents needs an optimizer library with C API 1.15 or later, the optimizer running with agent optimization on and deriving Markdown copies, `DaemonHtmlCache` set to a serve mode, and `AgentOptimize on`. Before, a configuration that missed one of them ran report-only with a single log line naming only the first problem, and a serve mode without `AgentOptimize on` logged nothing at all. Now the module logs one line per missing piece, `DaemonHtmlCache: agent serving is off: <what>; fix: <fix>`, when the state changes rather than for each request. Each piece also has a statistic, `daemon_html_serve_gap_<code>`, holding the time a virtual host was last seen with it (current while at most 10 minutes old), and the admin console's HTML cache panel lists them under "Serving is off because". The new statistic `daemon_optimizer_api_minor` gives the loaded optimizer library's C API minor version. Report-only with `AgentOptimize on` is logged as information, not a warning. Neither directive turns the other on: set both `AgentOptimize on` and a serve mode. What is stored and served does not change.
- **`pagespeed-doctor` checks the agent-serving chain.** When the configuration sets `AgentOptimize on` or a `DaemonHtmlCache` serve mode, the doctor now reports each link on its own line with a one-line fix: the optimizer library's C API version (D13), the optimizer's agent optimization (D14) and whether it derives Markdown copies of stored pages (D15), the module's directives, `AgentOptimize` and `DaemonHtmlCache` among them ("Module directives", D16), `LogDir` for the decision log (D17), and whether the web server still uses an optimizer library that was replaced (D18, a warning only). The fix lines are the ones the module logs and the admin console shows. A configuration without agent serving gets the same verdict as before.
- **Markdown requests are counted by outcome.** Six new statistics show what happened to each `GET` that prefers Markdown, sends no `If-None-Match` or `If-Modified-Since`, and reaches the Markdown serve path (the serve-variants docs list the requests that are not counted): `daemon_markdown_unconditional_hit` (the Markdown copy was sent), `_miss_no_copy` (the page is stored but has no Markdown copy yet), `_miss_no_page` (no servable stored page), `_miss_stale_page` (the stored page is stale), `_excluded` (the request or configuration rules Markdown out) and `_unmapped`, which should stay at zero. The admin console's HTML cache panel shows them with the share of requests answered in Markdown. Nothing that is served changes.
- **A failed purge-epoch read is counted, and purge-epoch failures are logged again while they last.** The new statistic `daemon_html_epoch_read_failed` counts failed reads of the site's purge-epoch file beside the cache volume; while reads fail, the site's cached pages count as purged. The warning for a failed purge-epoch read or write is now logged at most once a minute per server process for as long as the failures continue, instead of once until the operation succeeds. Reads and writes keep separate limits, so failing writes do not hide a failing read.

### Changed

- **Agent traffic is counted on every install, on by default.** Apache, nginx, IIS and Envoy now count, once per client request, every `200` HTML page response and every Markdown answer from the HTML cache, never a `HEAD`, and only where PageSpeed is on, in `daemon_html_agent_class_c1` (signed agent, nginx with Web Bot Auth only), `daemon_html_agent_class_c3` (a User-Agent naming a known AI agent) or `daemon_html_agent_class_c4` (everything else). Images, stylesheets, errors and redirects are not counted. Counting needs no optimizer and works whatever `DaemonHtmlCache` says, an explicit `DaemonHtmlCache off` included. The console's Overview shows the counts and shares in a new Agent traffic card. Counting copies no response and writes no log. Responses that are not counted are not classified. Measured cost: about 0.55 microseconds per HTML page uncontended, mostly resolving the agent class from the User-Agent, plus one or two shared-memory counter increments per page; under heavy concurrency up to about 4 microseconds per page in a synthetic worst case. Turn it off as described under Upgrading. Where `DaemonHtmlCache` was already on, the counters used to count every request; they now count HTML pages and Markdown answers only, so their totals drop and the shares move toward page traffic.
- **IIS now follows `RespectXForwardedProto` like Apache and nginx.** The `X-Forwarded-Proto` request header sets the scheme of the page URL only when `pagespeed RespectXForwardedProto on` is set, and only for the values `http` and `https` (case-insensitive); any other value is ignored and a warning is logged, as on Apache and nginx. On IIS the header changes only the scheme: the port the request came in on stays in the URL unless it is the default one for the connection (80 for http, 443 for https).
- **IIS: response headers that filters derive from the page content are no longer sent on large pages.** On IIS, the HTML rewriter is held until the response headers have been copied in the send that starts the rewrite, so response headers that filters derive from page content (for example from `<meta http-equiv>` or preload hints) are not sent with that response; previously they appeared intermittently on large pages.
- **Latency histograms keep two significant digits over their full range.** The Core Web Vitals beacon histograms (`Beacon Reported LCP (ms)`, `Beacon Reported INP (ms)`, `Beacon Reported TTFB (ms)`, `Beacon Reported CLS (milli-units)`), the beacon load time histogram, the resource fetch, rewrite and backend first-byte latency histograms, the image rewrite and WebP/AVIF conversion latency histograms and `PropertyStoreLatencyAfterFastFinishCalledMs` used evenly wide buckets that ended at 5,000: every LCP or INP above 5 seconds fell into one overflow bucket, so the 95th and 99th percentiles of a slow site said little. They now use buckets one unit wide below 100 and two significant digits wide above, up to 1,000,000, so a percentile is within a tenth of the values it stands for. A latency that comes out negative because the clock went backwards is now counted in the bottom bucket. The bucket bounds in the histograms JSON (`start`, `limit`) change; the fields do not. Histogram data resets on upgrade, as on every restart.
- **Directives that do nothing now say so.** `DomainShardCount`, `ExperimentSlot`, `FinderPropertiesCacheRefreshTimeMs`, `NonCacheablesForCachePartialHtml` and the `experiment_http2` filter log a deprecation warning, and `StatisticsLogging on` without `LogDir` logs a startup warning. Configurations keep loading unchanged. Several option help texts and one log message were corrected.
- The bundled giflib is updated to 6.1.3. Scanners no longer report CVE-2026-23868, CVE-2026-26740 or CVE-2024-45993 against it; PageSpeed was not affected by them.
- **Vulnerability scanners match more of the published SBOM.** In `pagespeed-1.1-<version>.spdx.json`, the bundled C/C++ components that have an NVD CPE now carry it next to their purl, so CPE-based scanners such as grype match those components; the rest are identified by their source repository and pinned version. The SBOM also lists brotli, which only the source-only Envoy filter build uses. The VEX file (`pagespeed-1.1-<version>.vex.json`) is updated to cover the new matches.
- **The published VEX statements now name the SBOM's package identifiers.** Every package in the SBOM carries a purl, and each VEX product names exactly the purl of the package it is about, so `grype sbom:<sbom> --vex <vex>` on the release assets applies the documented suppressions.

### Fixed

- **Envoy filter: HTML responses with trailers could be sent with an empty body.** An HTML response from the origin that ended with trailers reached the client without its body. It is now rewritten and sent in full, with its trailers after the body.
- **Envoy filter: responses that end with trailers are now optimized in place, and responses to HEAD requests are no longer rewritten.** A cacheable resource whose response ended with trailers was never stored for in-place optimization. An HTML response to a HEAD request is now passed through unchanged.
- **In-place optimization in Envoy no longer stops recording resources after the origin answers some resource URLs with an HTML page.**
- **Envoy filter: fix a rare crash at Envoy shutdown.** PageSpeed's background work now stops in step with Envoy's own shutdown.
- **Envoy filter: the `circuit_breaker` setting for resource fetching now takes effect.** Before this release it was accepted but had no effect.
- **IIS: fixed a rare worker-process crash while a rewritten HTML response was being sent.** Update recommended for IIS.
- **A cached copy is now served only when the freshness check confirms it may be; any other answer goes to the origin.**
- **`AgentOptimize off` for a path now keeps it out of the HTML cache.** With `DaemonHtmlCache serve-variants`, an Apache `<Location>`, `<Directory>` or `.htaccess` (or an nginx `location`) with `AgentOptimize off` previously still got Markdown answers. Such a path now stores nothing and serves no Markdown or cached page, and its HTML has no `Vary: Accept`.
- **An HTML cache breaker re-arm now reports its real outcome.** An automated re-arm (`/pagespeed_admin/html_cache_breaker?rearm=...`) that arrived just after a trip could report success without taking effect, leaving the HTML cache off. It now answers `refused` with the trip to name, or re-arms when it names that trip. If that trip cannot be saved yet, the re-arm answers `failed` (`"success": false`), so a script knows to retry.
- **Admin console: the connections finding names the right cause, the Statistics header stays in view, and Savings lists images over the resolution limit.** The "Optimizer connections" finding now points at the management API clients instead of dropped notifications or a limit to raise. The Statistics page header stays under the top bar while you scroll (wide screens). The Savings page lists images over `ImageResolutionLimitBytes` as their own reason. Chart grid lines are dotted in forced-colours mode and keep their weight when you zoom the browser. The console's version stamp always reads `vX.Y.Z` (or `vX.Y.Z-N-gSHA` between releases); it could show `module-vX.Y.Z`.
- **The console's Rule packs page shows signed packs as verified again.** A rule pack that passed signature verification showed as not verified, with no `key_id` in the admin view's JSON. It now shows "Verified with key ..." with its key id. Verification itself was not affected.
- **Savings figures no longer count HEAD requests on nginx and Apache.** A HEAD answered from the optimizer's cache was recorded as a hit with the full body size, although no body was sent, so monitoring probes and link checkers inflated the delivered-savings totals. Only responses that send the body count now, as on IIS. HEAD requests still count as served requests.
- **`rewrite_domains` moves module preload hints along with module scripts.** With `MapRewriteDomain`, `<script type="module" src>` moved to the mapped host while its `<link rel="modulepreload">` stayed on the original host, so the browser fetched the module twice and the preload was wasted. A `rel="modulepreload"` link now gets the same host as the module script, and stays put when the script does (`integrity=`, an unmapped domain). `rel="preload"` links and plain hyperlinks are unchanged.
- **JavaScript module entry points no longer run twice.** `rewrite_javascript` and `extend_cache` renamed the `src` of `<script type="module">`. Browsers key modules by URL, so when a lazily loaded chunk imported the entry under its original name, the browser fetched and ran it a second time: apps built with Vite, Rollup and similar bundlers mounted twice and split their state. `rewrite_javascript` and `extend_cache` no longer rename external module scripts; inline modules are still minified. A page's own `<link rel=modulepreload>` for such a module is now kept, and the `Link: rel=modulepreload` hint that `hint_preload_subresources` sends now names the original URL.
- **`combine_javascript` no longer drops script attributes that matter.** A combined script was written as a bare `<script>`, so `nomodule` was lost (legacy bundles then ran in modern browsers as well), and `crossorigin`, `nonce` and most `data-*` attributes vanished from the page, breaking widgets and analytics that read their configuration from `document.currentScript.dataset`. A script carrying one of these is now left alone and is not combined with its neighbours. Attributes such as `id`, `class`, `language` and `fetchpriority`, which content management systems put on nearly every script, do not prevent combining.
- **Stylesheets imported into a cascade layer are no longer lost.** With `inline_import_to_link` or `flatten_css_imports` enabled, an `@import url(...) layer;` was turned into a `<link media="layer">` or flattened under a "layer" media query, so its rules never applied. Such imports, and imports with a `supports()` condition, are now left as they are.
- **`inline_css` no longer turns on disabled stylesheets.** A `<link rel="stylesheet" disabled>`, such as a theme or dark-mode sheet a script enables later, was inlined into a `<style>` element, which has no disabled state, so its rules always applied. Such links are now left as they are.
- **Pages with one very large inline script, style, comment or attribute are no longer served cut off.** When a single token in an HTML page (for example an inline script or a `data:` URI) grew past 10 MB, the rest of the page was dropped and closing tags were added after the first 10 MB. The page is now served whole: from that token on it is passed through as is, not optimized. A very large inline script or style is also no longer moved or removed apart from its text: a style is served exactly as it came in, and a script is kept with its text; with `defer_javascript` it is still deferred, so it runs in page order after the scripts before it.
- **End tags are no longer appended after passed-through HTML.** With `MaxHtmlParseBytes` set, a page that the parser passed through unparsed after the limit (one token over 10 MB, or an end tag that browsers read as the end of a `noscript`, `noembed` or `noframes` element) got extra end tags written after its own. Such a page is now served with its exact bytes.
- **Compressed responses that end early are no longer cached as complete.** A gzip or deflate response from the origin that stops before the end of its compressed data, or without its gzip trailer, is no longer cached or optimized as if it were whole; it is passed on without being optimized. A gzip response made of several concatenated members is passed on without being optimized too, instead of being cut to its first member.
- **Responses that cannot be decompressed or recorded are not retried on every request.** When in-place optimization cannot record a response from the origin, for example a gzip or deflate body that is corrupt or ends early, it now remembers that for the failed-fetch retry window (5 minutes by default) instead of trying again, and logging a warning, on every request.
- **Apache and IIS requests no longer wait for the HTML cache's periodic work.** With the HTML cache in a serving mode, the periodic purge poll, statistics and circuit-breaker checks ran on whichever request found them due, so on a slow disk that request could wait seconds for the file lock and flush. They now run on a background thread in each server process, as on nginx.
- **Apache prefork: the module's resource fetches no longer hold server children idle for seconds.** On the prefork MPM a fetch connection kept open for reuse held a whole child process, so a burst of fetches after a restart or cache flush could exhaust a small pool and make later fetches time out, leaving rewrites incomplete. Under prefork the module now closes a fetch connection after one second without use; the only cost is a new connection for a fetch that follows a quiet second. The worker and event MPMs, nginx, Envoy and IIS are unchanged.
- **Apache prefork stops and restarts no longer risk a rare child crash or hang with the HTML cache on.**
- **IIS: a cache purge for a URL that a URL Rewrite inbound rule rewrites now works.** A `PURGE` (the configured `PurgeMethod`) from a local client for such a URL was refused and answered by the site, often with `200`, while the stored copy kept being served. The module now judges whether a request is local on the headers the client sent, so the `X-Original-URL` header that URL Rewrite adds no longer counts as a sign of a reverse proxy. Requests a reverse proxy on the same server relays with a forwarding header are still refused.
- **IIS: a lost optimized copy is written again.** When the optimized copy of a resource was lost from the cache, clients that take the optimized copy without compression were served the original bytes until the stored original expired. IIS now asks the optimizer to write the copy again, as Apache and nginx do.
- **The IIS installer no longer hides an IISpeed configuration.** On a server moving from IISpeed, the installer seeded a default `pagespeed.config` that is read before `iiswebspeed.config`, so the sites silently ran with default settings. The installer now skips the server-level default when an IISpeed server-level file is present (under `%ProgramData%\We-Amp\IISWebSpeed\`, or an `iiswebspeed.config` under `%ProgramData%\We-Amp\PageSpeed\`), and skips the web-root default on such a server or when the default web root holds an `iiswebspeed.config`. See Upgrading.
- **IIS: rewritten HTML that IIS dynamic compression compresses no longer goes out with a repeated `Accept-Encoding` token in `Vary`.** This relies on the `PageSpeedFinalView` module entry, which runs after compression.
- **IIS refuses a `ModPagespeedDaemonHtmlCachePolicy:` line.** On IIS such a line was read as a match line, so the rule it was meant to be was missing without a refusal. It is now refused, like the unprefixed `DaemonHtmlCachePolicy:` form.
- **`pagespeed-doctor` reads rules inside an Apache `<Macro>`.** A `DaemonHtmlCachePolicy` rule inside a `<Macro>` is no longer reported as refused.
- **Every HTML cache fall-through is counted.** In `serve-cached-html`, `daemon_html_fallthrough_<reason>` now also counts the optimizer library's reasons for not answering a lookup of the stored page from the cache, Markdown requests that fall back to the page included (for example `absent`, `stale`, `cookie_request`), and `other` for a reason with no counter of its own.
- **HTML cache decision-log lines are no longer dropped for some paths.** A path holding an encoded byte (`%`) is now logged up to that byte, as a path with parameters already was, instead of its line being dropped and counted in `daemon_html_log_dropped`. A long line, such as one for a long path outside ASCII, is no longer dropped either.
- **nginx fetches remote bot-signature key directories only from worker processes.** With Web Bot Auth or RSL key-directory warming on and a `proxy_cache_path` configured, nginx's cache manager and cache loader processes also fetched the remote key directory on its refresh schedule, though they serve no requests. Only the worker processes start the warmer now, so there are fewer outbound fetches.
- **Sticky option cookies keep values that were sent percent-encoded.** An option set through the query string with an encoded character, such as `PageSpeedFilters=rewrite_css%2Ccombine_css`, applied to that request but was dropped on every later request that carried only the cookie. The cookie now applies the same options as the query string it came from.
- **With `lazyload_images` in native mode** (the default for browsers that support `loading="lazy"`), pages no longer get the no-script fallback block that redirects to `?PageSpeed=noscript`. The block is still added for script-mode lazy loading and for other filters that need script.
- **nginx:** when a `server` block has the module on but no `FileCachePath`, `nginx -t` now reports `FileCachePath must be set`. The "even for standby" wording is used only for `pagespeed standby;`. The configuration is refused in both cases, as before.
- **The `BlockingRewriteKey` help text names the right header,** `X-PSA-Blocking-Rewrite`, the request header the server actually reads. Server behaviour is unchanged.
- **Update the bundled Cyclone cache.** Fixes a rare data race when copying cached entries into memory, and opening a cache volume that does not exist yet without a size no longer leaves an empty file in its place.
- **Third-party licence notices are now included in the Windows installer, the `pagespeed-lint` archives and beside the bare module downloads.** The installer installs `THIRD-PARTY-NOTICES` next to the module (and the optimizer's as `optimizer-THIRD-PARTY-NOTICES.txt` when its package carries them), the `pagespeed-lint` archives include it, and each `libmod_pagespeed-linux-<arch>.so` download is accompanied by `libmod_pagespeed-notices-linux-<arch>.tar.gz` with `LICENSE`, `NOTICE` and `THIRD-PARTY-NOTICES`.

## pagespeed-optimizer worker, library and images

### Added

- A new experimental worker option, `enable_font_preload` (off by default), preloads up to two web fonts that visible text above the fold is set in, as measured by the browser analysis for each viewport.
- C API 1.18 lets a front end serve a stored HTML page, or its Markdown copy, for a short grace window after its lifetime ends while a later request refreshes it (see `DaemonHtmlCacheGrace` above). The window is the smallest of the operator's setting, the origin's `stale-while-revalidate` and one day, never runs past the operator's maximum age, and is off for a request with `max-age`, `min-fresh` or a blocking cookie and for a page marked `must-revalidate`, `proxy-revalidate`, or `s-maxage` without `stale-while-revalidate`. A served stale page is reported with the reason `stale_grace` and its staleness in seconds. Grace is off unless the front end asks for it. A front end or library built before 1.18 serves fresh pages only, as before. The 1.18 structures also carry stale-if-error fields, which are reserved and have no effect in this release.
- C API 1.19 lets an HTML cache decision line name the per-path rule that matched, with the `rule` key, and adds the reasons `rule_off` and `rule_noncanonical`. The key carries only the rule's position and a short identifier, never the rule's path pattern or settings; any other value is refused.
- New statistics: image optimization job duration and estimated decode memory in flight. `GET /v1/stats` has an `image_jobs` block and `/v1/metrics` has the `pagespeed_image_job_duration_seconds` and `pagespeed_image_job_decode_estimate_bytes` histograms and the `pagespeed_image_decode_*` series. Nothing about how images are processed changes.
- Each release package, the SBOM and the VEX file now ship with their own Sigstore bundle (`<file>.sigstore.json`), so one downloaded file can be verified offline with `cosign verify-blob`, without `SHA256SUMS`. RELEASING.md lists the command.

### Changed

- **Image decode budget (see Security).** An image beyond the budget gets no converted formats; a PNG or animated GIF beyond it is served unchanged, while large JPEG photographs still get an optimized original. This now also applies to large PNG images that were recompressed before, and to animated GIFs whose frame count times canvas size exceeds a new animation budget, which were converted to WebP before. The packaged systemd unit also sets `MemoryMax=75%` as a memory backstop for the daemon (see Upgrading).
- **The optimizer service keeps running when its browser is killed for running out of memory;** only the browser restarts. The packaged systemd unit sets `OOMPolicy=continue`, and each such kill of the browser is counted in the new `pagespeed_browser_chrome_sigkills_total` metric (`chrome_sigkills` in the browser status), because the unit status no longer shows it.
- **Quality checks on large images use much less memory;** their scores can differ very slightly from a whole-image comparison.
- **Cached response headers are checked again when they are read back, by the nginx module and the worker alike.** A damaged stored header block is not used: nginx treats the request as a cache miss and stores the response again, and logs at most one such warning a minute per worker process, naming the URL; the worker optimizes the page without inline additions (inline critical CSS, deferred stylesheets, speculation rules, font preloads) until the headers are stored again. Entries written by the store read exactly as before.
- On AlmaLinux, RHEL, Rocky and other rpm-based systems, `dnf remove pagespeed-optimizer` now keeps `/etc/pagespeed-optimizer/daemon.env` (the generated API and PURGE tokens) and the worker cache at `/var/cache/pagespeed-optimizer`, the way `apt-get remove` keeps them on Debian and Ubuntu. A later reinstall uses the same tokens. Earlier releases deleted both on removal; see Upgrading for how to delete them.
- The bundled giflib is updated to 6.1.3. Scanners no longer report CVE-2026-23868, CVE-2026-26740 or CVE-2024-45993 against it; PageSpeed was not affected by them.
- The published SBOM now also lists the nginx modules the container images build from source (ngx_brotli with its bundled brotli, and ngx_http_geoip2_module) and the Rust standard library linked into the daemon, so a vulnerability scan of the SBOM covers them. THIRD-PARTY-NOTICES adds the geoip2 module.

### Fixed

- **Cache-Control:** a header whose quoted parameter value contains a comma, such as `ext="a, max-age=0"`, is read as one directive. Text inside the quotes is no longer taken for directives such as `max-age`, so cached responses keep the lifetime the origin set.
- **Cache-Control `no-cache="Set-Cookie"`** (a common ASP.NET and IIS default): responses are now served from the cache while they are fresh, instead of being revalidated with the origin on every request; a cached copy never carries the cookie, and a response that sets a cookie is still never stored. A `no-cache` that names any other header, or that cannot be read unambiguously, is treated as plain `no-cache`: those responses are revalidated on every request as before, and the Cache-Control this cache sends downstream now carries plain `no-cache` for them. Integrations that call the C API see the same change through `ps_parse_cache_control`, `ps_evaluate_freshness` and the stored HTML facts, and the new flag `PS_CC_ORIGIN_NO_CACHE_VERIFIED`.
- **Stale-if-error on nginx:** when the nginx module served a stale cached copy because the origin answered with an error, the response still carried the error page's `ETag`, `Last-Modified` and `Expires`. It now carries the same `ETag` a cache hit of that copy carries, and no `Last-Modified` or `Expires` from the error page. A client that revalidates with a matching `If-None-Match` while the origin is erroring now gets a `304 Not Modified` instead of the full body.
- **Clients that do not accept compressed responses** get the optimized CSS and JavaScript again after a cached copy expires and is refetched; previously they could keep receiving the copy that was not optimized.
- **Critical CSS:** background images and web fonts that a stylesheet in another directory than the page references with relative URLs now load correctly from the inlined critical CSS, instead of being requested at the wrong address until the full stylesheet arrives. A stylesheet whose URLs cannot be rewritten for certain (`image-set()`, a `url()` spelled with a CSS escape, or a URL such as `https:img.png`) stays render-blocking and is not inlined. Pages are re-validated once after upgrading.
- **CSS minification** no longer rewrites the value of a custom property that directly follows a preserved comment (`/*! ... */`, or a comment containing `@license` or `@preserve`). In `a{/*! note */--x:0.5}`, the value became `.5`; it is now kept as written.
- **Large HTML pages:** a page with one oversized item (over 10 MB, for example a very large inline script, style block, comment or data: URI) is now optimized up to that item, and the item and the rest of the page are passed through as is; before, such a page was not optimized at all, and in earlier releases it could be stored and served cut off after the first 10 MB. This only affects sites that raised `max_html_size` above 10 MB, and integrations calling the HTML C API with pages that large. On such a page no font preload hints are added, and a resource that the rest of the page, left as is, references with an `integrity` attribute is left unchanged, so its integrity check still passes. Such a page also no longer gets a Markdown copy that stops at the oversized item: no copy is stored, and agents are served the page itself. A cut-off copy stored before upgrading stays in use until the page changes; purge the cache after upgrading to replace it sooner.
- **Save-Data:** with learned quality on, a Save-Data image could come out larger than the same image without Save-Data, so it was not stored and Save-Data clients were served the normal image. The Save-Data quality prediction is now held below the normal one, the reduction applied for Save-Data never takes a JPEG below quality 30, and `learned_quality.savedata_held` in `/v1/stats` and `pagespeed_learned_quality_savedata_held_total` count how often the hold lowers a prediction.
- Capture requests (screenshots and waterfalls) now answer 504 when the page cannot be loaded, instead of returning an image of the browser's error page. With the browser isolated from the network, that is currently every page (see Upgrading).
- **Browser analysis:** the optimizer worker could crash when the browser failed to start, or while shutting down. A browser that fails to start is now retried with the same back-off as one that exits right after starting, instead of staying off until the worker restarts.
- `GET /v1/stats` and the stats WebSocket now carry a `browser` block (Chrome status, profiles generated and used, queue depth, errors, crashes and the CSS inlining counters) when browser analysis is on, so the console's browser analysis section shows data. C API: `ps_scan_element` and `ps_scan_stylesheet` are now marked `PS_NODISCARD` like the other fallible functions, so a compiler warns when a caller ignores their result.
- **Worker API:** the status line says "502 Bad Gateway" instead of "502 Unknown", and an idle keep-alive connection is closed quietly after the request timeout instead of receiving an unsolicited "504 Request timeout". A "purge all" that fails to reset the cache no longer empties the cache API's URL list and known-sites list while the old entries keep being served.
- **Worker flags:** `--desktop-width`, `--mobile-width` and `--tablet-width` now accept `0` to turn resizing off for that viewport class, as the config file already did. The `--help` text now gives the correct defaults and descriptions for `--api-socket`, `--agent-optimize-paths`, `--agent-optimize-sitemap-url` and `--web-bot-auth-public-counter`.
- The optimizer now prints a startup warning when an agent-optimize option such as `--agent-optimize-llms-txt` is given without `--agent-optimize`, instead of silently serving no `/llms.txt`.
- **Console configuration panel** now matches the worker: the AVIF quality sliders cover 0-100 with higher meaning better quality, the SVG Mode select offers the values the worker accepts (detect, preview, auto), the SVG Preset select sends the number the worker expects, the viewport widths can be set to 0 (off), the size limits stop at what the worker accepts, the Brotli tooltip states the real default of 6, and the startup-only Browser Analysis settings are shown as read-only.
- **Docker images:** arguments given to the container (`docker run IMAGE --flag`, and the Helm chart's `worker.extraArgs`) now reach the worker; before, they were dropped. `PAGESPEED_HTML_MODE` and `PAGESPEED_WEB_BOT_AUTH_PUBLIC_COUNTER` are added to both images, and the bundled nginx configuration now passes `PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN` to the module. See Upgrading for how arguments and variables combine.
- **Quick-start (combined) Docker image:** 16 `PAGESPEED_*` variables that the worker image honors were ignored, among them `PAGESPEED_AGENT_OPTIMIZE`, `PAGESPEED_AGENT_OPTIMIZE_LLMS_TXT`, `PAGESPEED_WEB_BOT_AUTH` with its key-directory and verified-bots variables, `PAGESPEED_RSL_CAP_*`, `PAGESPEED_NO_ASYNC_CSS`, `PAGESPEED_ASYNC_CSS_MIN_*`, `PAGESPEED_SVG_MODE` and `PAGESPEED_PROACTIVE_IMAGE_VARIANTS`. Both images now apply the same variables with the same meaning (see Upgrading).
- **Helm chart:** the cache volume limit (`cache.sizeLimit`) now defaults to `1536Mi`, 1.5 times the default `worker.cacheSize` of 1 GiB. The old default of `1Gi` matched the cache size exactly and left no room for the worker's socket and temporary files, and Kubernetes evicts a pod whose emptyDir volume grows past its limit.
- **Update the bundled Cyclone cache:** fixes a rare data race when copying cached entries into memory, and opening a cache volume that does not exist yet without a size no longer leaves an empty file in its place.
- The SBOM now records the primary download URL for the bundled giflib (and any other bundled library whose source list spans several lines) instead of the project homepage.
- The Windows zip (`pagespeed-optimizer-<version>-win-x64.zip`) now includes `THIRD-PARTY-NOTICES`, the licence notices of the third-party libraries built into `pagespeed.dll`, next to `LICENSE` and `NOTICE`.

---

# mod_pagespeed 2.12.0 Release Notes

**Release date:** 2026-12-11

**Status:** Stable

**Packages:** the same packages, platforms and channels as 2.11.0. The module packages
for Apache, nginx and IIS, the cPanel package and `pagespeed-optimizer` are 2.12.0, and
the module is paired with `pagespeed-optimizer` 2.12.0. The container images and the
application version of the Helm chart (chart version as published with pagespeed-optimizer 2.12.0) ship with the pagespeed-optimizer
2.12.0 release and are 2.12.0 as well. The prebuilt nginx module archives are built for
nginx 1.30.9.

## Highlights

- **Security: this release fixes security issues in mod_pagespeed and
  pagespeed-optimizer, and updates the bundled nginx to 1.30.9.** See Security below.
  Update recommended.
- **URLs are parsed by a WHATWG-conformant parser by default.** The optimization and HTTP
  caches start empty after the upgrade. See Action required when upgrading.
- **Domain mappings are applied all or nothing.** A refused `MapProxyDomain` no longer
  leaves part of itself behind. See Action required when upgrading.
- **HTML cache (experimental, off by default):** a lifetime for AI agents on pages that
  send no caching header, and no Markdown mode needed on the optimizer worker.
- **Clearer admin console statistics:** savings lead with optimization, per-host consoles
  label whole-server counters, histograms report percentiles within their range.

## Security

- **mod_pagespeed: Web Bot Auth verified-bot labelling and RSL-CAP issuer pinning are
  stricter when more than one key source is configured.** Affected: 2.11.0 and earlier.
  **Update recommended** for sites that act on the verified-bot label (for example
  rate-limit exemptions or allow rules) or that enforce RSL-CAP.
- **mod_pagespeed: fixed issues that could cause shared caches to serve incorrect optimized
  resources.** Affected: 2.11.0 and earlier. **Update recommended**; sites behind a CDN or
  other shared cache should purge cached optimized resources after upgrading.
- **mod_pagespeed: the nginx we bundle is updated to 1.30.9**, which fixes seven security
  issues in nginx (CVE-2026-132779, CVE-2026-137663, CVE-2026-141128, CVE-2026-141132,
  CVE-2026-141133, CVE-2026-141135, CVE-2026-141138). This covers the native nginx +
  optimizer packages and the `nginx-module-pagespeed-nginxorg` packages; the portable
  `ngx_pagespeed` module tarballs are built against nginx 1.30.9. The per-distribution
  `nginx-module-pagespeed` packages use the distribution's own nginx; apply your
  distribution's nginx security updates. **Update recommended.**
- **mod_pagespeed: the bundled libevent is updated to 2.1.13 and the bundled hiredis to
  1.3.1.** Both are upstream security releases. libevent 2.1.13 fixes CVE-2026-63379,
  CVE-2026-63381, CVE-2026-63382, CVE-2026-63383, CVE-2026-63384, CVE-2026-63385,
  CVE-2026-63387 and CVE-2026-63388; hiredis 1.3.1 includes upstream security fixes.
  Affected: 2.11.0 and earlier. **Update recommended.**
- **pagespeed-optimizer: Web Bot Auth verified-bot labelling and RSL-CAP issuer pinning are
  stricter when more than one key source is configured.** Affected: 2.11.0 and earlier.
  **Update recommended** for sites that act on the verified-bot label (for example
  rate-limit exemptions or allow rules) or that enforce RSL-CAP.
- **pagespeed-optimizer: fixed host-handling issues in the nginx module and the worker.**
  Affected: 2.11.0 and earlier. **Update recommended.**
- **pagespeed-optimizer: the nginx bundled in the container images (`pagespeed-nginx` and
  the combined image) is updated to 1.30.9**, which fixes seven security issues in nginx
  (CVE-2026-132779, CVE-2026-137663, CVE-2026-141128, CVE-2026-141132, CVE-2026-141133,
  CVE-2026-141135, CVE-2026-141138). **Update recommended.**

## Action required when upgrading

- **The optimization cache and the HTTP cache start empty.** The new URL parser spells some
  URLs differently, so entries written by earlier versions are no longer read. Every
  resource is fetched and optimized again once, the first time it is needed; expect more
  origin fetches and optimization work for a while. Nothing needs to be done.
- **Check the log for domain configuration warnings.** A `Domain` entry written in Unicode
  that cannot be converted to punycode is now ignored with a warning; an `Allow` or
  `Disallow` pattern with a Unicode host and no punycode form matches only the Unicode
  spelling (write it as `scheme://host` to match both). A few rare URL spellings, such as
  `%2E` or `|` inside a path segment, are handled differently.
- **`MapProxyDomain` with a rewrite domain is applied all or nothing.** Within one
  configuration scope (server-wide, one virtual host or server block, or one `.htaccess`),
  `MapProxyDomain` now refuses a mapping whose origin already has a proxy path, or already
  has a rewrite domain from `MapRewriteDomain`, and logs "conflicting proxies"; the refused
  proxy path is not mapped at all, so requests to it are no longer proxied. A proxy path in
  a virtual host for an origin whose proxy path is configured server-wide is not affected. A
  domain entry with no host (`Domain http://`) is refused. Check the server log for "Cannot
  map" and "conflicting" messages after upgrading. To serve one origin under two paths, keep
  one `MapProxyDomain` and send the second path to the first with the web server's own
  rewrite or alias, or give each proxy path its own origin path where you control the
  origin.
- **Web Bot Auth with both a local key file and a fetched directory: qualify
  `WebBotAuthVerifiedBots` entries.** Write each entry as `keyid@file=name` or
  `keyid@<WebBotAuthDirectoryHost>=name`, or use the key's JWK thumbprint as the key id.
  Any other entry is labelled `signed-agent`, not a verified bot, and a warning is logged
  when the configuration is loaded.
- **RSL-CAP with both `RslCapKeyDirectoryFile` and `RslCapKeyDirectoryUrl`: qualify
  `RslCapIssuer`.** Write it as `issuer@file` or `issuer@<RslCapDirectoryHost>`. An
  unqualified pin accepts no token (`401`), and a warning is logged when the configuration
  is loaded.
- **Install the module and `pagespeed-optimizer` 2.12.0 together.**
- **pagespeed-optimizer nginx module:** server blocks whose names are regular expressions or
  trailing wildcards need their host names listed with `pagespeed_vouch_hosts` to keep
  agent optimization and stylesheet inlining and flattening for those hosts; nginx logs a
  warning at startup for a block whose names are all of that kind.
- **`DaemonHtmlCacheAgentDefaultMaxAge` covers more pages.** A site that already sets it
  now also stores pages that send only an `ETag` or `Last-Modified` and no caching header
  (Express `res.send`, IIS static `.html`). To see which pages this adds first, run the new
  version in `report-only`, or with the setting at 0, and read
  `daemon_html_would_store_validators_only`.
- **The HTML cache can start storing and serving once both this module and
  `pagespeed-optimizer` 2.12.0 are installed**, for a site set to `serve-variants` or
  `serve-cached-html` that stayed in `report-only` only because the worker ran with
  `--agent-optimize` in `--html-mode full`. If you relied on that, set `DaemonHtmlCache
  report-only` explicitly before upgrading.
- **JavaScript savings statistics may need a new baseline.** Inline scripts now count in
  `javascript_inline_total_bytes_saved` / `javascript_inline_total_original_bytes`, so
  `javascript_total_bytes_saved` and `javascript_total_original_bytes` read lower on sites
  with inline scripts.

## Added

- **HTML cache: an agents-only lifetime for pages without caching headers.** New
  `DaemonHtmlCacheAgentDefaultMaxAge` (seconds, default 0, off) and the split counters
  `daemon_html_refused_no_lifetime_absent` and `daemon_html_refused_no_lifetime_no_cache`.
- **The HTML cache logs a failed purge-epoch read or write**, naming the site, the volume,
  the operation and the optimizer library's error.

## Changed

- URLs are parsed with a WHATWG URL Standard parser by default, and internationalized
  domain names are handled in their punycode form.
- The HTML cache reads the optimizer worker's statement that it derives Markdown for pages
  the module stores (C API 1.17), instead of requiring a Markdown `html_mode`.
- `DaemonHtmlCacheAgentDefaultMaxAge` also stores pages that send only validators.
- Latency and size histograms use two-significant-digit buckets.
- Inline scripts count in their own JavaScript savings statistics.
- `StatisticsLoggingMaxFileSizeKb` defaults to 2048 (was 1024).
- Admin console: savings lead with "Saved by optimization"; tables and labels fit common
  widths; a console marked public (`PublicAdminAccess`) introduces itself.

## Fixed

- Domain mappings: a refused mapping leaves nothing behind, and wildcarded sources keep the
  whole path.
- Optimized `.avif` and `.webp` image URLs made under the animated conversion filters are
  rebuilt as they were made, instead of falling back to the original GIF.
- Histogram medians and percentiles stay within the recorded minimum and maximum.
- The statistics log keeps its recent history when it reaches its size limit.
- Web Bot Auth keys published without a `kid` verify, matched by their RFC 7638 JWK
  thumbprint; `WebBotAuthVerifiedBots` accepts thumbprints as key ids.
- Admin console: the "Saved at rewrite time" chart no longer shows a false burst, and
  per-host consoles label whole-server counters.

# mod_pagespeed 2.11.0 Release Notes

**Release date:** 2026-12-05

**Status:** Stable

**Packages:** the same packages, platforms and channels as 2.10.0. The module packages
for Apache, nginx and IIS, the cPanel package and `pagespeed-optimizer` are 2.11.0, and
the module is paired with `pagespeed-optimizer` 2.11.0. The container images and the
application version of the Helm chart (chart 0.3.19) ship with the pagespeed-optimizer
2.11.0 release and are 2.11.0 as well. The WeAmp.PageSpeed NuGet package with these fixes
follows after the server packages. The prebuilt nginx module archives are built for nginx 1.30.7, and their
README now says so.

## Highlights

- **Security: this release fixes a set of security issues in mod_pagespeed and
  pagespeed-optimizer.** See Security below. Update recommended.
- **Much lower disk write load on recent Linux kernels.** After upgrading, stop the web
  server and the pagespeed-optimizer service, then start the optimizer and then the web
  server. A graceful reload is not enough. See Action required when upgrading.
- **Request options from a URL, a request header or a cookie now enable core filters
  only, unless you allow more.** Debug links such as `?PageSpeedFilters=+debug` need a
  setting. See Action required when upgrading.
- **HTML cache (experimental, off by default).** On Apache and nginx the module can keep
  a copy of each HTML page and answer AI agents from the stored page or its Markdown
  copy; IIS serves Markdown copies. Start with `DaemonHtmlCache report-only`.
- **The admin console shows delivered savings**, counted each time an optimized response
  is sent, from the cache as well.
- **The HTML parser reads more pages as browsers do**, including templates, declarative
  shadow DOM, inline SVG and MathML, and `<noscript>`.

## Security

- **mod_pagespeed: fixed cross-site scripting issues in HTML parsing and rewriting.**
  Affected: 2.10.0 and earlier. **Update recommended.**
- **mod_pagespeed: fixed shared-cache issues that could serve a response meant for one
  visitor to other visitors.** Affected: 2.10.0 and earlier. **Update recommended.**
- **mod_pagespeed: fixed access-control issues.** Affected: 2.10.0 and earlier. **Update
  recommended.**
- **mod_pagespeed: request options from a URL, a request header or a cookie now enable
  core filters only, unless the operator allows more.** Affected: 2.10.0 and earlier.
  **Update recommended.**
- **mod_pagespeed: fixed issues that let a request crash a server process or use excessive
  memory or CPU time.** Affected: 2.10.0 and earlier. **Update recommended.**
- **mod_pagespeed: fixed URL-handling issues that could store, serve or authorize a
  resource under the wrong URL or host.** Affected: 2.10.0 and earlier. **Update
  recommended.**
- **mod_pagespeed: fixed an information disclosure issue in PNG optimization.** Affected:
  2.10.0 and earlier. **Update recommended.**
- **pagespeed-optimizer: fixed cross-site scripting issues in HTML rewriting in the
  worker.** Affected: 2.10.0 and earlier. **Update recommended.**
- **pagespeed-optimizer: fixed an information disclosure issue in PNG optimization.**
  Affected: 2.10.0 and earlier. **Update recommended.**
- **pagespeed-optimizer: fixed shared-cache issues in the nginx module that could serve a
  response meant for one request or visitor to another.** Affected: 2.10.0 and earlier.
  **Update recommended.**
- **pagespeed-optimizer: fixed an access-control issue in the nginx module.** Affected:
  2.8.0 to 2.10.0. **Update recommended.**
- The pagespeed-optimizer fixes reach the container images with their 2.11.0 release.
  The WeAmp.PageSpeed NuGet package with these fixes follows after the server packages.

Discovered by Anthropic's OSS Scanner, as vulnerabilities ANT-2026-0BSV75LX, ANT-2026-1XD4C6Z1, ANT-2026-2EPGM69B, ANT-2026-2I0OHOGW, ANT-2026-2PE7TWS9, ANT-2026-3QIHG437, ANT-2026-4TRX91MO, ANT-2026-72MKDU8X, ANT-2026-BDLBOTGK, ANT-2026-BQDBKGBC, ANT-2026-CMGZOLUM, ANT-2026-D3KBRI6P, ANT-2026-DDNMEDDY, ANT-2026-E7H0RROW, ANT-2026-ENSCJ6SY, ANT-2026-EVVR95IL, ANT-2026-FBIMSEPS, ANT-2026-FJU4VV9W, ANT-2026-IFBOMZNK, ANT-2026-IU1TBCM8, ANT-2026-IUQWR1FC, ANT-2026-JHWOIOWR, ANT-2026-K9LWMH2C, ANT-2026-KD2446DW, ANT-2026-LISMB5J7, ANT-2026-MTHMPWVK, ANT-2026-O92QBKJP, ANT-2026-OGSG48WY, ANT-2026-OJ9CMNVH, ANT-2026-RR42K3M2, ANT-2026-TU4SHQ74, ANT-2026-U6QDC7K7, ANT-2026-VO9984CK, ANT-2026-VZV1HJ12, ANT-2026-W711QMY5, ANT-2026-W7M7VA8A, ANT-2026-YNB53YIM, and ANT-2026-ZQHDCVCU. We thank the scanner team for the reports. The scanner also reported ANT-2026-3Z0ZEM0D, which this release fixes as a bug.

## Action required when upgrading

- **No cache action is needed on upgrade.** The module and `pagespeed-optimizer` 2.11.0
  store their caches under new keys, so the caches are rebuilt as pages are requested.
  Expect more origin fetches and optimization work for a while. Before rolling
  `pagespeed-optimizer` back to an earlier release, purge its cache fully; before rolling
  the module back on a server that ran with `FetchWithGzip on`, clear the PageSpeed cache.
- **Install the module and `pagespeed-optimizer` 2.11.0 together, then restart both
  fully.** After upgrading, stop the web server and the pagespeed-optimizer service, then
  start the optimizer and then the web server. A graceful reload is not enough. For the
  lower disk write load to take full effect, clear the operating system's page cache or
  reboot after the restart.
- **Debug links and test setups that enable non-core filters per request need a
  setting.** If you use `?PageSpeedFilters=+debug`, or enable other non-core filters or
  options from a URL, a header or a cookie, either configure a `RequestOptionOverride`
  token and add `PageSpeedRequestOptionOverride=<token>` to those requests (recommended on
  production sites), or set `AllowAllRequestOptions on` where requests should keep full
  control, such as a test server (`ModPagespeedAllowAllRequestOptions on`,
  `pagespeed AllowAllRequestOptions on;`, `pagespeed AllowAllRequestOptions on` in IIS
  `pagespeed.config`, or `custom_options: {AllowAllRequestOptions: "on"}` in an Envoy
  virtual host). Without either, such requests are served with the configured filters.
- **Use standby, not off, where requests should be able to turn the module on.** On
  Apache, Envoy and IIS, as already on nginx, a request's `PageSpeed=on` no longer turns
  the module on where the configuration turns it off. On Apache and IIS an application's
  own `PageSpeed: on` response header no longer does either. Use `ModPagespeed standby`
  (Apache), `custom_options: { EnableRewriting: "standby" }` (Envoy) or
  `pagespeed EnableRewriting standby` (IIS).
- **In-place optimization is stricter.** It no longer optimizes responses that set a
  cookie, and with Apache `UseCanonicalName On` it applies to the `ServerName` only, not
  to a `ServerAlias`. A response the
  server took from another file through a rewrite is no longer recorded in place, so
  static assets that are only reachable through such a rewrite are no longer optimized in
  place: serve them under their own URL. On nginx and Apache, a stylesheet, script or
  image that states no cache lifetime and is requested with a cookie is not optimized in
  place; give such resources a `max-age` or `Expires`. On Envoy, set
  `normalize_path: true` on the HTTP connection manager, as the sample
  `pagespeed-envoy.yaml` now does.
- **Refresh pages that use `defer_javascript` in a downstream cache.** Pages held in a
  CDN or proxy cache must be refreshed after the upgrade; until then their element
  `onload` handlers do not run.
- **Same-host front proxy: use a standard client-address header.** If a front proxy on
  the same host passes the client address to this server, use a standard client-address
  header such as `X-Forwarded-For` or `X-Real-IP` for `RemoteIPHeader` (Apache) or
  `real_ip_header` (nginx).
- **WebP conversion now times out after 5 seconds by default.** If images need longer,
  raise `WebpTimeoutMs`; a negative value turns the timeout off.
- **Some domain mappings are now refused.** `ShardDomain`, `MapProxyDomain` and the
  alternate origin domains of an `ExperimentSpec` refuse a source domain with a wildcard
  (`*` or `?`), and a mapping whose source or target is not a valid URL (for example a
  non-ASCII host name not written in its `xn--` form) is refused too. A refused mapping is
  logged and authorizes nothing. Check the server log for "Cannot map" after upgrading.
- **IIS: the installer adds a second module entry, `PageSpeedFinalView`.** It loads the
  same `pagespeed_iis.dll` and is listed first in `system.webServer/modules`; upgrades and
  uninstalls handle both entries. If you register the module by hand, add it the same
  way:
  `appcmd install module /name:PageSpeedFinalView /image:<path to pagespeed_iis.dll> /add:false`,
  then
  `appcmd set config -section:system.webServer/modules "/+[@start,name='PageSpeedFinalView']" /commit:apphost`.
  With Shared Configuration, upgrade every server that shares it together, or take the
  servers not yet upgraded out of rotation.
- **HTML cache users: upgrade the optimizer first.** The serving modes of the
  experimental HTML cache need an optimizer library with C API 1.15 or later; with an
  older library they run as `report-only`. Behind a TLS-terminating proxy, set
  `RespectXForwardedProto on` only where every request comes through that proxy. If you
  roll the module back past this release, purge each site's HTML cache.
- **Apache: optimized-resource URLs where a local error page answers first.** Where a
  rule answers 403 or 404 for files that are not on disk before mod_pagespeed handles the
  request, and a local `ErrorDocument` covers that status, optimized-resource URLs (names
  containing `.pagespeed.`) under those locations now get the error page. Look for rules
  such as `RewriteCond %{REQUEST_FILENAME} !-f` with `[R=404]` or `[F]` next to a local
  `ErrorDocument`, and exempt those URLs, for example with
  `RewriteCond %{REQUEST_URI} !\.pagespeed\.`.
- **nginx: optimized-resource URLs passed on through an internal redirect.**
  Optimized-resource URLs and `MapProxyDomain` paths that a `return` combined with
  `error_page ... = @name` sends elsewhere now get the server's own response; exempt them,
  for example with a `location ~ "\.pagespeed\."` that does not return. Where such URLs
  fall under a location with `pagespeed off` that passes requests on (with `try_files`,
  or with `error_page` and a bare `=`) to a location where the module is on, use
  `pagespeed standby` instead of `pagespeed off` in the first location, or the pages lose
  their optimized stylesheets, scripts and images.

## Added

- **HTML cache (experimental, off by default).** `DaemonHtmlCache` stays `off` unless you
  set it. `report-only` counts what the cache would store or refuse and writes a decision
  log under `LogDir`, without changing any response; it needs an optimizer library with
  C API 1.12 or later and does nothing without one. With C API 1.15 or later:
  - `serve-variants` stores each HTML page whose headers allow a shared cache to keep it
    and answers a request that prefers `text/markdown` with the Markdown copy the
    optimizer derives from it (Apache, nginx and IIS). Every other request gets the HTML
    page, unchanged.
  - `serve-cached-html` also answers HTML requests from the stored page, through the
    module's rewriter, on Apache and on nginx 1.13.10 and later; by default only for
    known AI agents (`DaemonHtmlCacheServeScope`). IIS serves Markdown copies only. Envoy
    has no HTML cache.
  - Only anonymous requests are stored and answered: requests with credentials, a TLS
    client certificate, cookies outside a built-in list of analytics cookies
    (`DaemonHtmlCacheIgnoreCookies`, `DaemonHtmlCacheIgnoreCookie`), AJAX markers or
    forwarding headers the cache key does not contain go to the origin. Access control
    runs before every answer from the cache.
  - Pages behind a front controller (WordPress, Drupal and Laravel pretty URLs) are
    stored and served on Apache and nginx, bound to the target the server ran.
  - A `POST`, `PUT`, `DELETE` or other unsafe request invalidates the stored page of its
    URL. URL purges and global purges remove or fence stored pages.
  - With C API 1.16, a Markdown copy is sent brotli- or gzip-compressed when the client
    accepts it.
  - The HTML cache stops serving a site by itself, and logs why, when an internal check
    fails; the admin console's HTML cache panel shows the trip and can re-arm it.
  - New settings: `DaemonHtmlCacheServeScope`, `DaemonHtmlCacheMaxAge`,
    `DaemonHtmlCacheCredentialed`, `DaemonHtmlCacheIgnoreCookies` and
    `DaemonHtmlCacheIgnoreCookie`, accepted on every server.
  - The admin console's HTML cache panel and the statistics page describe every new
    counter.
  See `docs/html-cache-serve-variants.md` for the steps, the limits and the counters to
  watch.
- **The admin console shows delivered savings.** The Savings page opens with a Delivered
  savings card: per type (images, CSS, JavaScript) the size of the originals, the size
  sent and how much smaller that was, counted each time an optimized response is sent,
  from the cache as well. Responses the server optimized itself and responses answered
  from the optimizer cache are shown side by side. The earlier figure stays, titled "Saved
  at rewrite time". New statistics: `image_served_original_bytes`,
  `image_served_optimized_bytes` and the same pairs for `css` and `javascript`, and
  `ipro_daemon_served_*_bytes` for responses answered from the optimizer cache. They also
  count resources optimized in place and combined scripts and stylesheets made from
  minified files.
- **Releases carry SLSA build provenance.** Each module release, and each nginx.org
  package release, includes `multiple.intoto.jsonl`, an SLSA build provenance statement
  for its files that `slsa-verifier` checks; SECURITY.md has the command.
- **Source builds can try an alternative, standards-based (WHATWG) URL parser** with the
  Bazel flag `--//pagespeed/kernel/http:url_backend=ada`. It is experimental and meant
  for testing. Default builds and all published packages are unchanged.
- **`AllowAllRequestOptions`** (server, virtual host or directory scope; never settable
  from a request) restores full control of options for requests (see Changed).

## Changed

- **Much lower disk write load on recent Linux kernels.** On filesystems with large
  page-cache folios (xfs, and ext4 on recent kernels), every small update to the shared
  cache volume, such as a hit count, wrote 2 MiB, and a low request rate could saturate a
  small disk. Small updates no longer write 2 MiB each, hit counts no longer trigger a
  sync of the whole volume every second, and cold reads read only the pages they touch.
  See Action required when upgrading.
- **A request may enable core filters only, unless the operator allows more.** Query
  parameters, request headers and cookies may still switch PageSpeed off or on where the
  configuration allows (`PageSpeed=off|on|noscript`), disable any filter
  (`PageSpeedFilters=-combine_css`) and enable filters of the `CoreFilters` set. A request
  to enable any other filter or set any other option is ignored: the parameter is still
  removed and the page is served normally. A request that carries the configured
  `RequestOptionOverride` token may still enable every filter and set every option, and
  option headers sent by the origin in its response are not limited.
- **nginx answers its own URLs only for the request as the client sent it.** Optimized
  resources, `MapProxyDomain` paths and cache purge requests are no longer answered after
  nginx sends a request elsewhere with an internal redirect (`error_page`, `try_files`,
  `index`, a named location); pages reached that way are still optimized. A request's
  `PageSpeed=unplugged` acts as `off`.
- **Apache leaves requests answered with a local error page to Apache.** The visitor gets
  the error page, not an optimized resource, in-place optimized content or proxied
  content. A request that a rewrite or an internal redirect sends to another file or
  server is served as Apache serves it, without in-place optimization.
- **In-place optimization and the HTML cache use only the canonical request path.** Any
  other spelling of a path (a dot segment, a backslash, a fragment) is passed on without
  being optimized or cached. The Apache HTML cache no longer stores pages under escaped or
  non-ASCII paths or paths with runs of slashes.
- **In-place optimization: requests with an unusual `Host` header are now handled
  consistently**, on every server. A request with PageSpeed query parameters is still answered
  from the in-place entry of its plain URL but no longer creates it. In-place
  optimization adds its shared-cache lifetime (`InPlaceSMaxAgeSec`) only to responses a
  shared cache may keep for other visitors, and an optimized resource whose options came
  from request headers or cookies is served `private`.
- **`.pagespeed.` URLs longer than PageSpeed writes are no longer rebuilt.** A requested
  URL whose path is longer than `MaxUrlSize`, or whose last segment is longer than
  `MaxSegmentLength`, gets the usual not-found response. A combined stylesheet or script
  that would be larger than the largest response the cache stores is not built, and the
  page keeps its separate links.
- **Requests the module proxies for `MapProxyDomain` no longer pass on the visitor's
  client-address headers.** `X-Forwarded-Proto`, `X-Forwarded-Host` and `Via` are still
  passed on. A client-address header added to the module's own fetches with
  `CustomFetchHeader` is now honoured by mod_remoteip (Apache) and realip (nginx).
- **Validators the module issues itself never reach the origin.** A request whose
  `If-None-Match` names an entity tag reserved for the module (`psh-` or `psm-`) has
  `If-None-Match` and `If-Modified-Since` removed before any handler or proxy sees them,
  on every server.
- **WebP conversion has a 5 second timeout by default** (`WebpTimeoutMs` 5000), as
  `AvifTimeoutMs` already had. An image whose conversion takes longer is served in its
  own format.
- **A conditional request for an optimized resource whose original cannot be shared
  between visitors** gets a plain 304 with no caching headers.
- **Markup written where a filter removed an element.** When a filter removes or moves an
  element in text that is not well-formed HTML, an empty comment (`<!---->`) can now take
  its place.
- **The in-place recorder no longer holds or reads through HTML responses.** With the
  optimizer service in use, Apache, nginx and IIS decide from the response headers, so
  HTML traffic can no longer crowd out the recording of stylesheets, scripts and images.
- **`DaemonHtmlCache report-only` does nothing without a library that can report**, and
  the directive's help, the guide and the admin console mark the HTML cache as
  experimental.

## Fixed

- **Filters leave `<template>` and declarative shadow DOM content in place.** Stylesheets,
  scripts, images and iframes inside a `<template>` (including
  `<template shadowrootmode>`) are no longer moved, combined, deferred or lazy-loaded,
  and filters no longer pick a `<head>` or `<body>` inside a template for their own tags.
  A stylesheet with a parent-scoped `@scope` rule keeps its place. Scripts in a
  declarative shadow root run while the page is parsed, so with `defer_javascript` they
  now run before the page's deferred scripts.
- **The HTML parser ends elements where browsers do in more cases**: a block-level start
  tag closes an open paragraph, end tags inside `<template>` stay inside it, `</template>`
  and table end tags close from inside SVG or MathML HTML content, self-closing forms such
  as `<template/>` and `<textarea/>` keep their content, end tags with attributes and
  `<![CDATA[` in HTML are read as browsers read them, and XHTML served as XML is parsed as
  XML on every server. Where the parser could build a different structure from browsers,
  it now serves the rest of the page as received. The HTML written out is unchanged
  except where noted in the changelog.
- **Filters leave the content of `<noscript>`, `<noembed>` and `<noframes>` in place**, and
  a `<style>` or comment inside them is left as written.
- **A `<base>` that browsers ignore or may not use no longer sets the page's base URL**:
  inside `<template>`, `<noscript>`, `<noembed>` or `<noframes>`, after `<plaintext>`, or
  after a `<table>`, `<select>` or `<frameset>`. Such pages keep relative URLs as written.
- **A missing end tag at the end of a page is written before content a filter adds after
  it**, so an added script runs instead of being read as part of the open element.
- **`FetchWithGzip on` works for compressed resources.** On ports that use the
  libcurl-based fetcher, a gzip- or deflate-compressed resource was decoded twice; it is
  now decoded once.
- **Apache: module log lines reach the error log and the console again** after a start
  or graceful restart.
- **Wildcard domain entries match on scheme, host and port only.** Userinfo text no longer
  takes part in the match, and a `?` in the source domain of a mapping is always a
  wildcard character.
- **A URL purge matches the URL however its host is spelled** (letter case, default
  port).
- **An in-place optimized resource expires with the file it was made from**, and a
  stylesheet keeps its `@import` when the imported file cannot be flattened under load.
- **The inline preview of an image uses the image conversion limits** (`AvifTimeoutMs`,
  `WebpTimeoutMs`, `ImageMaxAnimatedFrames`) and is never an animated AVIF.
- **IIS no longer falls back to a time-based key for beacon nonces** when the system
  random number generator is unavailable.
- **Lower memory use when checking very large inline styles for `@scope`.**
- **Quieter, more accurate logs.** A fetch cancelled at shutdown is logged at info and
  counted in `curl_fetch_cancel_count`; a `.pagespeed.` request whose original is gone
  (404 or 410) logs one info line; slow file operations log one warning. On Apache, a
  request for an admin handler path that is not configured gets 404, as on nginx and IIS.
- **The prebuilt nginx module archives name the nginx version they are built for.**
- **HTML cache (experimental):** `report-only` counts the same refusals serving would
  apply, and a script's request (an AJAX marker) is never stored or answered with a
  Markdown copy.

## Known issues

- nginx: with the realip module, set `set_real_ip_from` and `real_ip_header` at `http` or
  `server` level; the module takes the client address from the server-level realip
  configuration.

## Documentation

- `docs/html-cache-serve-variants.md` is an operator guide for the experimental HTML
  cache: what `report-only` does and costs, the opt-in steps for the serving modes, what
  is stored and served on each server, purging, limits and counters.
- `docs/operations-monitoring.md` explains the two kinds of savings numbers (saved at
  rewrite time and delivered) and when they reset.

# mod_pagespeed 2.10.0 Release Notes

**Release date:** 2026-11-23

**Status:** Stable

**Packages:** the same packages, platforms and channels as 2.9.2, plus the new
`pagespeed lint` downloads (see Added). The module packages for Apache, nginx and IIS, the
cPanel package and `pagespeed-optimizer` are 2.10.0, and the module is paired with
`pagespeed-optimizer` 2.10.0. The container images, the NuGet packages (including the
ASP.NET Core sidecar packages) and the application version of the Helm chart (chart
0.3.18) ship with the pagespeed-optimizer 2.10.0 release and are 2.10.0
as well.

## Highlights

- **Security: this release fixes four security issues.** See Security
  below. Update recommended.
- **New `pagespeed lint` checks an Apache configuration without starting Apache.**
- **Markdown for AI agents now follows the `Accept` header's q-values.**

## Security

- **pagespeed-optimizer: content not meant to be shared could reach optimized pages served
  to other visitors.** Affected: 2.9.2 and earlier. **Update recommended.**
- **pagespeed-optimizer: in the experimental agent optimization (off by default), content
  not meant to be shared could reach the stored Markdown copy and `/llms.txt`.** Affected:
  2.9.2 and earlier releases that include agent optimization. **Update recommended.**
- **pagespeed-optimizer: in browser analysis (off by default), an analysed page could
  reach network destinations it should not.** Affected: 2.9.2 and earlier releases that
  include browser analysis. **Update recommended.**
- **mod_pagespeed: a cross-site scripting issue in HTML rewriting.** Affected:
  2.9.2 and earlier. **Update recommended.** Reported by Inanna (@inanna-malick).
- The pagespeed-optimizer fixes reach the container images and the NuGet packages with
  their 2.10.0 release.

## Action required when upgrading

- **Check whether your optimized pages still inline, combine or size the assets they
  did.** The optimizer now uses a stylesheet, script or image in an optimized page only
  when your server marks it as shareable: not `Cache-Control: private` or `no-store`, no
  `Vary` on anything but `Accept-Encoding` (so `Vary: Origin` or `Vary: User-Agent` also
  stops these optimizations), and no `Set-Cookie`. Assets sent with
  `Cache-Control: private` are not rare (some frameworks, application servers and hosting
  defaults send it), and neither are cookies set on asset responses, such as
  load-balancer affinity (sticky-session) cookies and session or consent cookies. Such
  assets are no longer inlined, combined or sized, so affected pages can be larger or make
  more requests than before. To keep them optimized, serve shared static assets with a
  shareable `Cache-Control`, without those cookies and without a `Vary` beyond
  `Accept-Encoding`. `/v1/stats` counts the refusals under `subresource_refusals`, and the
  worker log names each origin once with the reason.
- **Agent optimization now fetches only public origins by default.** If a site you
  optimize is served from an internal address, list it with the new worker flag
  `--agent-render-private-origins` (container: `PAGESPEED_AGENT_RENDER_PRIVATE_ORIGINS`).
  The worker logs a warning naming the flag the first time it skips such a site.
- Upgrade the module and `pagespeed-optimizer` together, as usual.

## Added

- **`pagespeed lint` checks an Apache configuration without starting Apache.** It reads
  a configuration file, the `Include` files it pulls in (`--root` sets their base
  directory) and any `.htaccess` files named with `--htaccess`, and reports unknown or
  misspelled directives, invalid values, wrong argument counts, unknown and deprecated
  filter names, retired options, and directives in places Apache or the module rejects,
  each with a rule id, file and line. It uses the module's own option parser and makes no
  network connections. Values are shown only for options known to be safe to print; all
  others appear as `<masked>`. Example: `pagespeed lint --root /etc/apache2 apache2.conf`.
  Output is JSON (schema `pagespeed-lint/1`) with `--json` or when piped. Exit status is
  0 when clean, 1 when findings reach `--fail-on` (default `error`), 2 for a usage or
  read error, 3 for an internal error. Download it from the release assets as
  `pagespeed-lint-<version>-linux-x86_64.tar.gz`, `-linux-aarch64.tar.gz` or the signed
  `-win-x64.zip`.
- Two counters on the optimizer's `/v1/metrics`: `pagespeed_cache_busy_reads_total` and
  `pagespeed_cache_busy_retry_hits_total` (see Changed).

## Changed

- **The Markdown copy for AI agents is chosen by the `Accept` header's q-values.** With
  agent optimization on, a request gets the Markdown copy only when `text/markdown` is
  named with a q-value above 0 and at least the q-value `text/html` gets (directly or
  through `text/*` or `*/*`). A tie selects Markdown, so agents that send
  `Accept: text/markdown, text/html, */*` still get it; `q=0`, a lower q-value, wildcards
  alone and malformed `Accept` headers get HTML. The nginx module also reads every
  `Accept` header line of a request, not only the first. This applies to the nginx
  module and the ASP.NET Core middleware.
- A cache read that finds an entry briefly locked by a concurrent write now retries
  once, after about 1 ms, instead of counting as a miss, so the request is served from
  the cache. If the retry finds it locked again, the read is a miss as before.
- The container images no longer print a terms notice at startup, and `ACCEPT_EULA` is
  no longer needed. The software is licensed under the Apache License 2.0.

## Fixed

- With the optimizer daemon serving in-place resources, a cross-origin CORS request (a
  web font, a `crossorigin` or module script, a `fetch()`) could be answered with a
  stored copy without `Access-Control-Allow-Origin`, so the browser blocked it when the
  origin sends that header only to requests carrying `Origin`. Such requests are now
  answered by the server itself, with its own CORS headers, and their responses are not
  stored as the copy other requests are served from. `InPlaceCorsGuard off` restores the
  old behaviour.
- With the Web Bot Auth counter on, `nginx -t` no longer creates the counter file in the
  cache directory, and nginx started as root gives that file to the worker user, also
  when an earlier root start left a root-owned one behind.
- Apache no longer prints the deprecation warning for
  `ModPagespeedIncreaseSpeedTracking` twice.

## Removed

- The demo configuration and the Optimize for Bandwidth example page no longer enable
  the retired `in_place_optimize_for_browser` filter, which has no effect.

## Documentation

- IIS: the install guide explains how the module works with IIS output-cache profiles:
  a profile without `location="Any"` or `location="Downstream"` makes IIS send
  `Cache-Control: no-cache` or `private`, so the assets it covers are served as they are;
  the guide says how to set the profile so they are optimized.
- The image filters page describes the module's `PngLossyFallbackMaxSizePercent`
  option.

# mod_pagespeed 2.9.2 Release Notes

**Release date:** 2026-11-18

**Status:** Stable

**Packages:** the same packages, platforms and channels as 2.9.0. The module packages
for Apache, nginx and IIS, the cPanel package and `pagespeed-optimizer` are 2.9.2, and
the module is paired with `pagespeed-optimizer` 2.9.2. The container images, the NuGet
packages (including the ASP.NET Core sidecar packages) and the application version of
the Helm chart (chart 0.3.17) ship with the pagespeed-optimizer 2.9.2 release and are
2.9.2 as well. There is no module release 2.9.1.

## Highlights

- **Security: the nginx we bundle is updated to 1.30.7.** See Security below. Update
  recommended.

## Security

- **The nginx we bundle is updated to 1.30.7, nginx's security release of 2026-11-18,
  which fixes nine security issues in nginx: memory-safety issues (among them in HTTP/2,
  HTTP/3, the resolver and the mail proxy), two TLS-verification and access-restriction
  bypasses in the stream module, and a denial-of-service loop (CVE-2026-125283,
  CVE-2026-123007, CVE-2026-123633, CVE-2026-121810, CVE-2026-123634, CVE-2026-113425,
  CVE-2026-120967, CVE-2026-123640, CVE-2026-118899).** This covers the container images
  and the ASP.NET Core sidecar native pair; the portable `ngx_pagespeed` module tarballs
  are built against nginx 1.30.7. **Update recommended.** The per-distribution
  `nginx-module-pagespeed` packages build against the distribution's own nginx, which
  the distribution's security updates cover.

## Action required when upgrading

- None. Upgrade the module and `pagespeed-optimizer` together, as usual. If you build
  nginx yourself to load a portable `ngx_pagespeed` module tarball, use nginx 1.30.7:
  the tarball loads only into the nginx version it was built for.

## Changed

- **The container images and the ASP.NET Core package now include the console and
  workbench fix of `pagespeed-optimizer` 2.9.1:** for nginx sites, the URL Inspector
  shows a URL's optimized variants again.

# mod_pagespeed 2.9.0 Release Notes

**Release date:** 2026-11-17

**Status:** Stable

**Packages:** the same packages, platforms and channels as 2.8.2. The module packages
for Apache, nginx and IIS, the cPanel package and `pagespeed-optimizer` are 2.9.0, and
the module is paired with `pagespeed-optimizer` 2.9.0: the Apache deb and rpm packages
depend on it, and the nginx module packages now recommend it (see Changed). Install the
module and the optimizer of the same version together. The container images, the NuGet
packages (including the ASP.NET Core sidecar packages) and the application version of
the Helm chart (chart 0.3.16) ship with the pagespeed-optimizer 2.9.0 release and are
2.9.0 as well.

## Highlights

- **Security fixes.** This release fixes several security issues; see Security below. Update recommended.
- **`pagespeed-doctor` tells you whether mod_pagespeed works, and if not, why.** The
  Apache and nginx packages now install a read-only check, run as
  `sudo pagespeed-doctor`, with `--json` output for scripts.
- **Combined stylesheets, combined scripts and image sprites no longer answer 404
  when an input is briefly unavailable**, and combined scripts keep running when an
  input is served unoptimized.
- **A PNG photo that the photo check misses can now be served as lossy WebP** (new
  option `PngLossyFallbackMaxSizePercent`, off by default).
- **nginx now accepts deprecated option names with a warning, as Apache does**,
  instead of failing `nginx -t` after an upgrade.
- **nginx and Apache: idle CPU and thread count no longer grow with the number of
  server blocks or virtual hosts that use the optimizer.**
- **Sigstore signature and build provenance for every release**, next to the PGP
  signature.

## Security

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

## Action required when upgrading

- **Install the module and `pagespeed-optimizer` 2.9.0 together.**
- **One recompute after the upgrade.** Each stylesheet, script and image is optimized
  again the first time it is requested, so expect extra CPU use, and some responses
  served as the original, until that completes. Origin files still fresh in the HTTP
  cache are not fetched again.
- **Choose a new RequestOptionOverride token after upgrading** if you set one. On IIS,
  do not send the token in a response header: IIS does not read it from responses, and
  web.config customHeaders send it to every client.
- **MapProxyDomain fetches no longer forward visitor cookies or credentials.** A site
  whose mapped host relies on receiving them needs to change its setup.
- **MapProxyDomain and LoadFromFile.** A resource under a proxied path is now fetched
  from the proxied origin, or through a `LoadFromFile` rule written for that origin,
  even when a `LoadFromFile` rule also covers the proxy path itself; a `LoadFromFile`
  rule for the proxied origin now also takes effect when a rewritten resource is
  rebuilt. If you mirrored proxied files under the document root to avoid origin
  fetches, those files are no longer read, and you will see more origin fetches in
  that setup unless you add a `LoadFromFile` rule for the origin. Rewritten URLs do
  not change.
- **Negative rewrite deadlines now mean "wait up to a bound, then serve the
  original".** If you set `RewriteDeadlinePerFlushMs` or `InPlaceRewriteDeadlineMs`
  below zero, requests for rewritten resources (`.pagespeed.` URLs and in-place
  resources), and the inputs of a combined stylesheet or script request, now wait up to
  `NegativeDeadlineFetchWaitMs` (new; 1000 ms by default, at most `FetcherTimeOutMs`,
  server or virtual-host configuration only) and then serve the original, with
  `Cache-Control: private` and a lifetime of at most 5 minutes. To wait longer, raise
  `NegativeDeadlineFetchWaitMs`. Rewriting of HTML pages still waits as before.
- **Configuration scope.** An ExperimentSpec in the main configuration that sets
  options above directory scope now fails at load; set such options outside the
  ExperimentSpec. An ExperimentSpec that sets an alternate origin domain is refused in
  `.htaccess` files (500 error) and in remote configuration. Apache: `.htaccess` files
  with MapOriginDomain, MapProxyDomain or CustomFetchHeader now give a 500 error; move
  these directives to the server or virtual-host configuration.

## Fixed

_Module (all ports unless named)_

- **Combined stylesheets and scripts no longer answer 404 when an input is briefly
  unavailable.** The combined URL is now served with the inputs that can be fetched,
  with a short private lifetime, and is complete again once the missing input is back.
- **Image sprites no longer answer 404 when an image is briefly unavailable.** The
  sprite URL is answered with a transparent image, with a short private lifetime, and
  the full sprite is served again once the image is back.
- **Combined scripts keep running when an input is served unoptimized.** Before, the
  page's scripts could fail with a `ReferenceError`; the combined file now always uses
  the name the page expects.
- **Cache-extended stylesheets and scripts no longer wait for image optimization to
  finish**, so a page with many images no longer holds back its render-blocking
  stylesheets and scripts on the first visits.
- **In-place optimization no longer serves a script, stylesheet, image or font without
  the CORS headers a cross-origin request needs.** Responses whose
  `Access-Control-Allow-Origin` names one origin, or that carry `Vary: Origin`, are no
  longer optimized or recorded in place; origins that send
  `Access-Control-Allow-Origin: *` keep full optimization. The new `InPlaceCorsGuard`
  option (on by default) turns this off, and the `in_place_cors_declined` statistic
  counts the requests it passed on.
- **Proxied resources no longer answer 404 after cache loss when a `LoadFromFile`
  prefix overlaps a `MapProxyDomain` path**, and a `LoadFromFile` rule written for a
  `MapProxyDomain` origin now also applies when a proxied resource is rebuilt.
- CSS minification no longer rewrites `flex: 1 0px` to `flex: 1 0`; zero units are kept
  inside the `flex` shorthand.
- Stylesheets served in place of an optimized version, when the optimization could not
  be done, now always carry a Content-Encoding and Content-Length that match the body
  sent.
- A failed response-header serialization no longer stores a headerless value that
  could read back as a valid response; the content is fetched again.
- The message that explains why a script was not combined now always stays on one line.
- An idle cache no longer wakes up about 20 times a second.

_nginx and Apache_

- **Idle CPU and thread count no longer grow with the number of server blocks or
  virtual hosts that use the optimizer.** Those that name the same `DaemonSocketPath`
  and `DaemonVolumePath` now share one connection to the optimizer's cache (#627).
- A start or config test as root no longer leaves a cache file the workers cannot use:
  nginx and Apache started as root create the cache files for the worker user (`user`
  in nginx, `User`/`Group` in Apache), also after an earlier start as root. A cache path
  that cannot be used as configured is reported.
- **nginx accepts deprecated option names with a warning, as Apache does, instead of
  refusing to start.** Names such as `pagespeed FileCacheInodeLimit` are ignored with one
  warning each, only where the option itself was valid. Names that were never options
  still fail the configuration test.

_Envoy and IIS_

- **A configured option name that is deprecated is now reported as deprecated**, with
  the same message as nginx, instead of a generic "unknown option" warning.

## Changed

_Module (all ports unless named)_

- **HTML past 64 MiB is served unoptimized.** The first 64 MiB of an uncompressed page
  are optimized and the rest is passed through byte for byte. Compressed pages are still
  cut off where they inflate past 64 MiB.
- **Apache: an HTML response larger than 1 MiB is sent as it is optimized**, about 1 MiB
  at a time, so it is sent chunked rather than with a Content-Length. Responses of up to
  1 MiB are unchanged.
- **More than 64 KiB of whitespace before the root element ends the wait for AMP
  detection**: the document is taken not to be AMP.
- **Caching.** Responses whose caching headers state a lifetime the module cannot read
  now count as already expired; when there are several readable lifetimes, the shortest
  one applies. Assets served with an unrecognised Content-Type are no longer optimized.
- **In-place optimization and proxying of mapped domains** no longer cache the copy of a
  stylesheet, script or image served to a visitor when its response has a `Vary` on
  anything other than `Accept-Encoding`, whether or not `RespectVary` is on, and share a
  response fetched for a visitor whose request carried a cookie only when the origin
  marks it shareable. Such resources get fewer cache hits and may no longer be optimized
  in place; entries stored by earlier versions on these paths are fetched again once.
- **Resources proxied through MapProxyDomain are fetched from the mapped host with gzip
  or no compression.** A visitor whose browser also offers brotli or zstd receives the
  resource gzipped, or uncompressed when gzip is not offered.
- **Script and markup handling.** Scripts that contain non-ASCII bytes are combined only
  when the script and the page are UTF-8; pages served as `application/ce-html+xml` are
  rewritten as XHTML; URLs inside CSS comments are no longer rewritten; and scripts
  inside `<noscript>`, `<noembed>` and `<noframes>` are no longer inlined or minified.
- **A negative rewrite deadline no longer makes a resource request wait for ever.** See
  Action required when upgrading.
- **Work limits set in `.htaccess` files, and in ExperimentSpec arms on all servers, are
  capped at the configured values.** CssParseMaxBytes, DebugOutputMaxBytes,
  MaxHtmlParseBytes and ImageResolutionLimitBytes can be lowered there but not raised.
- **With `UrlSigningKey` set**, a request for an optimized (`.pagespeed.`) URL with an
  invalid or missing signature is now answered with 403 Forbidden.
  `AcceptInvalidSignatures` keeps its current behavior.
- With `resize_rendered_image_dimensions` enabled, an image is resized to its rendered
  size only once several recent beacon results agree on that size; resizing starts
  after a few page views rather than the first one.
- Resources the module fetches itself send the page's origin as the Referer instead of
  the visitor's Referer.
- **Stylesheets that contain a "<" are inlined on HTML pages only when the page's character set is known.** `inline_css`, `prioritize_critical_css` and `rewrite_css` handle such stylesheets (for example `@property` syntax descriptors from Tailwind CSS 4, or range media queries) on HTML pages that declare their charset as UTF-8, windows-125x or ISO-8859-x, in the response headers or in a meta tag near the start of the page, and only when the stylesheet is ASCII or valid UTF-8; other pages, and XHTML, keep such stylesheets as they are. A "<" in a CSS string or comment is written as the CSS escape `\3c `, which means the same; a script that reads such a string from a custom property sees the escape.

_Admin console_

- **A per-host purge is refused when the purge set is full**; a purge from the global
  admin console clears the set.
- **The diagnostics bundle on the Support page redacts more** before you copy or
  download it, including more credential forms, and with the configuration text added
  it keeps only the values of options known to be safe to share.

_Packages_

- **The nginx module package now recommends the matching optimizer.** The deb and rpm
  of `nginx-module-pagespeed` recommend `pagespeed-optimizer` at the same release, so a
  normal `apt install` or `dnf install` pulls the worker in. It stays optional: with
  `--no-install-recommends` or `--setopt=install_weak_deps=False` nginx runs with
  classic in-place optimization.

## Added

- **`pagespeed-doctor`**, a read-only health check installed by the Apache and nginx
  packages (`sudo pagespeed-doctor`). It reports whether the module is loaded (and
  loaded once), whether the config test passes (naming a removed, misspelled or
  misplaced pagespeed option, with the closest valid name), whether the module answers
  and optimizes the test page, whether the cache directory is writable by the web server
  user with no root-owned files, and whether the optimizer worker is reachable. `--json`
  gives the same result for scripts; the exit code is 0 for working, 1 for warnings, 2
  for failures. It changes nothing and talks only to the local server.
- **Lossy WebP for PNG photos the photo check misses (off by default).** Set
  `PngLossyFallbackMaxSizePercent 20` (nginx: `pagespeed PngLossyFallbackMaxSizePercent 20;`)
  to try lossy WebP for an opaque PNG stored as lossless WebP, and serve it when the
  lossy file is at most that percentage of the lossless one and passes a per-tile
  quality check. Text, screenshots, charts and UI stay lossless: the trial runs only for
  large lossless results (`PngLossyFallbackMinBytesPerMegapixel`), and not when the WebP
  quality is below 50, the image has transparency, or PNG-to-JPEG/WebP conversion is
  off. The option has directory scope. The `image_png_lossy_fallback_*` statistics count
  the trials.
- **Sigstore signature and build provenance for every release.** `SHA256SUMS` now also
  has a keyless Sigstore signature (`SHA256SUMS.sigstore.json`), every module file has a
  build provenance attestation, and every module package has an SBOM attestation,
  verifiable with `cosign verify-blob` and `gh attestation verify`. The PGP signature
  and the existing `sha256sum` and `gpg` checks work as before. `SECURITY.md` lists the
  commands.

# mod_pagespeed 2.8.2 Release Notes

**Release date:** 2026-11-13

**Status:** Stable

**Packages:** the module packages for Apache, nginx and IIS and the cPanel package
are 2.8.2, on the same platforms and channels as 2.8.1. `pagespeed-optimizer` stays at
2.8.1: the 2.8.2 Apache and nginx deb and rpm packages depend on it, so upgrading them
keeps or installs optimizer 2.8.1. The container images, the NuGet packages and the
Helm chart are not part of this release and stay at 2.8.1.

## Highlights

- **Critical CSS is now inlined for HTML pages whose stylesheet contains a "<".**
  Stylesheets that use `@property` syntax descriptors such as `"<length>"` (Tailwind
  CSS 4 emits these) or range media queries such as `@media (width < 600px)` were
  never inlined by `prioritize_critical_css` or `inline_css`. XHTML pages keep the
  previous behaviour.
- **The admin console Overview answers first.** It opens with one sentence on whether
  the console is working, then headline tiles for savings, fetch failures and the
  optimizer's state, and, when a finding needs action, a badge on the findings count
  that links to the findings.
- **Inspect a URL in the admin console.** Paste a URL on Overview or URLs to see what
  the module holds for it and the usual reasons it is not optimized. Findings whose
  fix is a setting show that setting for Apache, nginx or IIS, ready to copy.
- **The admin console no longer looks healthy while the server is down**, and a page
  that fails to load says why and offers "Try again".
- **New in the admin console:** a diagnostics bundle to copy or download on the
  Support page, a "Not optimized, by reason" list on Savings, a summary of what
  changed since your last visit, search and compare on Configuration, and Statistics
  grouped by what each counter measures, with a description for every counter.
- **The admin console is easier to use with a keyboard and a screen reader**, and it
  reads better in dark mode and Windows high-contrast mode.

## Action required when upgrading

- None. Upgrade the module packages as usual; `pagespeed-optimizer` 2.8.1 stays
  installed and does not need an upgrade.

## Fixed

_Module (all ports unless named)_

- **Critical CSS is now inlined for HTML pages whose stylesheet contains a "<".**
  On HTML pages, a stylesheet with `@property` syntax descriptors such as
  `"<length>"` (Tailwind CSS 4 emits these) or range media queries such as
  `@media (width < 600px)` was never inlined by `prioritize_critical_css` or
  `inline_css`, and an inline `<style>` with such rules was not minified. A
  stylesheet that could end the inline `<style>` element early is still kept
  external, and the debug message says why. XHTML pages keep the previous
  behaviour. Affected: 2.8.1 and earlier.

_Admin console_

- **The console no longer looks healthy while the server is down.** Overview says
  "Status unknown" with the time of the last answer instead of a green verdict, and
  the optimizer's state is marked "last known". The "updated N s ago" stamp counts up
  on every page and says "refresh overdue" once three refreshes have been missed. With
  auto-refresh off the top bar reads "Paused" instead of "Connected".
- **A page that fails to load explains why**: what could not be read, the likely
  cause, a docs link and a "Try again" button, with the original message under
  "Technical details".
- **Optimizer status and Overview agree.** Without an optimizer configured the page
  shows one explanation with a docs link, and an optimizer that is running but missed
  one refresh is no longer reported as stopped.
- **Savings no longer shows a negative "Not yet attributed" amount.** It shows 0 B
  instead, and says how much larger the rest came out when the difference is more
  than 1% of the original bytes.
- **View controls no longer reload the page.** Changing the Logs source, "Group
  repeats" or the Rule packs log selection keeps the filter text, levels, expanded
  rows, scroll position and focus.
- **Rule packs no longer shows one pack selected while the table shows another**
  after a failed read.
- **Keyboard and screen-reader fixes:** every control shows a complete focus ring,
  also in Windows high-contrast mode; at phone width and high zoom the menu behaves
  like a drawer; filter result counts are announced; tables carry header scope and
  names; small controls meet the 24 px target size; at 320 px wide the pages no
  longer scroll sideways; the layout holds with a wider system font.

## Changed

_Admin console_

- **Overview answers first**, with one status sentence, headline tiles, a findings
  badge that links to the findings, and next steps on a fresh install. A log warning
  that already has its own finding is no longer listed twice.
- **One vocabulary and one look.** Each figure has one name on every page ("Saved by
  rewriting", "Saved by the optimizer's cache", "Served optimized"), the host control
  is called "Host filter", Logs moved to the top of the menu, and tables, cards and
  badges are styled the same everywhere. The About page maps the old page names to
  the new ones.
- **The top bar shows connection and scope** ("Connected" or "Reconnecting…", whole
  server or host), and the auto-refresh control says whether it is on, remembers a
  pause and reports the result of a manual refresh.
- **Savings reads at a glance**, with named shares and a legend, a separate per-host
  card, and a note instead of a dash while the optimizer is still warming up.
- **Statistics are grouped by what they measure** (about twenty named groups, most
  useful first), and every counter has its own description.
- **Charts use their own palette and a second channel**: a second series is dashed,
  the latest value is shown in the card header, and charts follow light, dark and
  forced-colour modes.
- **Keyboard shortcuts can be turned off** from the shortcuts dialog, which lists only
  the pages the open console has; `g p` opens Rule packs.
- **Dark mode separates the page, sidebar, cards and rows** with their own shades, and
  Windows high-contrast mode keeps the current page, selected tab and pressed toggles
  visible.

## Added

_Admin console_

- **Inspect a URL** on Overview or URLs: what the module holds for it, the usual
  reasons it is not optimized with a documentation link each, and, on the whole-server
  console, the optimizer's record. Each URL in Logs has an "inspect" link, and Logs can
  be filtered by URL. URL detail opens with a one-line verdict and a "Back to …" link.
- **Findings come with the setting to paste** for Apache, nginx or IIS, with a copy
  button; the tab follows the web server named in the response's Server header.
- **A diagnostics bundle on the Support page**, to copy or download. By default query
  strings are removed, public client addresses in log lines are masked, and cookie
  and authorization header values, bearer tokens and passwords in addresses are
  replaced. The
  configuration text is included only when you turn it on, with secret-looking values
  replaced. Review the bundle before you share it.
- **"Not optimized, by reason" on Savings**, naming each reason the module counted
  with a fix for each; image work dropped under load is also an Overview finding while
  it keeps happening.
- **"Since your last visit" on Overview**: a restart or reload, a configuration change
  or a version change. The record is kept only in your browser.
- **Search and compare on Configuration**: a filter box with a match count, Copy, and
  lines that differ between the server's configuration and the one in effect for the
  request marked "differs".

# mod_pagespeed 2.8.1 Release Notes

**Release date:** 2026-11-09

**Status:** Stable

**Packages:** the same packages, platforms and channels as 2.8.0. The module packages
for Apache, nginx and IIS, the cPanel package and `pagespeed-optimizer` are 2.8.1;
install the module and the optimizer of the same version together. The container
images, the NuGet packages (including the ASP.NET Core sidecar packages) and the
application version of the Helm chart (chart 0.3.15) are 2.8.1 as well.

## Highlights

- **Pages built with Tailwind CSS v4, and pages whose stylesheet is larger than
  64 KiB, get inlined critical CSS and deferred stylesheets again.** In 2.8.0 both
  kinds of page were served correctly but with ordinary render-blocking stylesheets.
- **After a cache flush through `cache.flush`, every server process serves the
  flushed state.** This fixes the known issue listed for 2.8.0.
- **The ASP.NET Core sidecar starts on Debian 13 and Ubuntu 26.04**, and no longer
  needs a PCRE library on the host.
- **IIS fixes:** pages are no longer served without optimization from IIS's response
  caches, requests with an IPv6 address as the host are optimized, and the
  `pagespeed RemoteConfigurationUrl` line in `pagespeed.config` now takes effect (see
  Action required when upgrading).
- **The admin console's cache detail view finds entries stored per site again.**

## Action required when upgrading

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

## Fixed

_Module (all ports unless named)_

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
  effect. See Action required when upgrading.

_Optimizer worker and its nginx module_

- **Pages built with Tailwind CSS v4 get inlined critical CSS and deferred
  stylesheets again.** In 2.8.0 those pages kept render-blocking stylesheets and no
  inlined critical CSS. Affected: 2.8.0.
- **Pages whose stylesheet is larger than 64 KiB get critical CSS and deferred
  stylesheets again.** In 2.8.0 those pages kept render-blocking stylesheets and no
  inlined critical CSS. Pages were still served correctly. Affected: 2.8.0.
- **The cache detail view of the admin console and `GET /v1/cache/alternates` find
  entries stored per site.** The endpoint takes the `site` listed by
  `GET /v1/cache/urls`. In 2.8.0 every such entry showed as not in the index.
  Affected: 2.8.0.

_ASP.NET Core package_

- **The ASP.NET Core sidecar starts on Debian 13 and Ubuntu 26.04.** The nginx
  bundled with `WeAmp.PageSpeed.Sidecar.NativeAssets.Linux` needed `libpcre.so.3`,
  which those releases no longer ship. The bundled nginx now carries PCRE2 10.49
  statically linked and needs no PCRE library on the host, so the `libpcre3`
  prerequisite is gone. Tested on Debian 11, 12 and 13 and Ubuntu 26.04.

## Changed

- IIS: `UsePerVHostStatistics` and `CreateSharedMemoryMetadataCache` are not
  supported on IIS. Setting either now logs a warning at configuration load that it
  has no effect, instead of being accepted silently. Invalid values are still
  rejected.

## Known issues

- `ps_css_validate` in the C API and `CssProcessor.Validate` in the ASP.NET Core
  package still reject Tailwind CSS v4 stylesheets, as in 2.8.0. The critical CSS fix
  above does not change them.

# mod_pagespeed 2.8.0 Release Notes

**Release date:** 2026-11-05
**Status:** Stable
**Packages:** native nginx module packages for Ubuntu 26.04 (with its stock
nginx). The nginx.org module package `nginx-module-pagespeed-nginxorg`, built for nginx.org's stable nginx (as in the official nginx Docker image), is available for Debian 13, Ubuntu 24.04 and Enterprise Linux 9 (AlmaLinux, Rocky Linux, RHEL), amd64 (x86_64) only, one build per nginx version. Upgrade nginx and the module together: when both are in the repositories, a plain upgrade moves both. If nginx.org publishes a newer nginx first, the upgrade holds nginx back and the module keeps working; to take an nginx security fix before the module build exists, remove the module, upgrade nginx, and reinstall the module when its package is available. In Docker, move the image tag only once the package for that version exists. On Enterprise Linux 9 the package installs a small dnf plugin that holds nginx (and nginx.org's module packages for it) at the version the module is built for until the matching build is available, so a plain `dnf update` takes every other update and `dnf check-update` still lists the pending nginx; to take an nginx security fix first, run `dnf upgrade nginx --allowerasing`, which removes the module package (reinstall it once its build is available). The [nginx install steps](https://modpagespeed.com/docs/installation-module/#native-nginx-module) have the details. The stock packages, including the
new Ubuntu 26.04 one, ship for amd64 and arm64 on Debian 12 and 13 and Ubuntu
22.04, 24.04 and 26.04, and for x86_64 and aarch64 on AlmaLinux, RHEL and
Rocky 9; AlmaLinux, RHEL and Rocky 10 is x86_64 only.

mod_pagespeed 2.8.0 is the current release: the module and the optimizer worker, released together on 2026-11-05 and installed as a matching pair. The packages in the signed apt and yum repositories, the container images, the NuGet packages (including the ASP.NET Core sidecar packages) and the Helm chart's application version all carry the product version.

## Highlights

- **Security fixes across the nginx, Apache and IIS modules, the optimizer
  worker and the ASP.NET Core package. We recommend that all sites update.**
  See Security below.
- **Native nginx module packages for Ubuntu 26.04, and for nginx.org's stable
  nginx on Debian 13, Ubuntu 24.04 and Enterprise Linux 9, including amd64
  Docker images built on the official nginx image pinned to its exact stable
  version (the Debian-based variant; not alpine, not nginx:latest).**
- **Server-rendered React, Next.js, Vue, Nuxt and Svelte pages that
  mod_pagespeed recognizes as hydrated no longer break hydration because of
  its HTML rewrites.** See Fixed.
- **One cold start at the update, separate caches per server block, virtual
  host and IIS site by default, and the server modules and the optimizer
  updated together.** See Upgrade notes.
- **On nginx, mod_pagespeed now processes a page after nginx's SSI,
  sub_filter, charset and addition filters.** See Changed.
- **The admin console now shows how much of the saving on responses served from the optimizer's cache came from compression applied by mod_pagespeed and how much from its optimization; your web server's own compression on other responses is not counted.**

## Security

This release fixes a large number of security issues in the nginx, Apache and IIS modules, the optimizer worker and the ASP.NET Core package. We recommend that all sites update. Several fixes change what is optimized or cached; the Changed and Upgrade notes sections list what operators will notice.

- **Restricted content no longer reaches other clients.** Content that a server serves only to some clients (signed-in users, local addresses, or addresses an access rule admits) could appear in optimized resources, optimized pages, agent variants or cached responses served to other clients. Optimized output is now built only from content the site serves to any client, and access rules and origin caching restrictions are respected before anything is served from a cache. Affected: 2.7.0 and earlier. Update recommended for all sites, in particular those that restrict parts of a site by address, sign-in or access rules.
- **Cached content stays with its site and URL.** A request could cause content cached for one site, URL or importing page to be served for another, or change how other pages reference optimized resources. Cached resources are now kept apart per site and per URL. Affected: 2.7.0 and earlier. Update recommended for all sites, in particular servers that host several sites.
- **Optimizer requests stay on the site's own hosts.** With agent optimization on, a client could make the optimizer fetch from hosts the site does not serve, including internal ones. The optimizer now fetches only from hosts the site serves. Affected: 2.7.0 and earlier. Update recommended for sites with agent optimization on (nginx module and ASP.NET Core package).
- **Optimized pages keep the page's structure.** In some pages, optimization could change how a browser reads the page's markup, so that text could be read as markup. Optimized pages now keep the structure the browser reads in the original. Affected: 2.7.0 and earlier. Update recommended for all sites, in particular sites that publish content from others.
- **Requests can no longer exceed the server's configured limits.** Requests could cause the server to work beyond its configured limits or with filters the configuration forbids. Requests now stay within the configured values. Affected: 2.7.0 and earlier. Update recommended for all sites.
- **Server workers are protected from crafted content.** Crafted content could stop a server worker, make it use memory or CPU far beyond the content's size, or, on nginx, expose worker memory in a response. The work and memory that one page, stylesheet or image can cause are now bounded, with new directives where operators may need to adjust a bound. Affected: 2.7.0 and earlier. Update recommended for all sites.

Discovered by Anthropic's OSS Scanner, as vulnerabilities ANT-2026-0S05PU3F, ANT-2026-14RH9A6G, ANT-2026-1KNB25NP, ANT-2026-1UEL65XQ, ANT-2026-2ENVI6Y8, ANT-2026-2UMXI0CU, ANT-2026-3V8TBV0M, ANT-2026-4DHCDTO1, ANT-2026-63KEF12V, ANT-2026-7WDBOHQE, ANT-2026-8TUUI9SP, ANT-2026-ADRH50SF, ANT-2026-ANJU0AJJ, ANT-2026-AXLAULVI, ANT-2026-CXXZERMM, ANT-2026-E0YS05DA, ANT-2026-F9XA9QZT, ANT-2026-GBL6KS5Z, ANT-2026-GHH8ZRZQ, ANT-2026-GT69ZXBA, ANT-2026-GYB0WEBP, ANT-2026-I04H8ECV, ANT-2026-I99F82VL, ANT-2026-J9104QFK, ANT-2026-JS5S4FY8, ANT-2026-K4FEBWLL, ANT-2026-LUNJX7VG, ANT-2026-MOQVERBF, ANT-2026-N3ZEFVHQ, ANT-2026-NUYS6G5X, ANT-2026-O4L9FD3Y, ANT-2026-O9ZNTSJO, ANT-2026-OF3Q0VK8, ANT-2026-PAJ6XTED, ANT-2026-PQ4KEW95, ANT-2026-Q62IVSHN, ANT-2026-R5383I2X, ANT-2026-RIRYHATG, ANT-2026-SG3VWBO8, ANT-2026-SQJKH8Z4, ANT-2026-UWLNI6WG, ANT-2026-VIQSI8GY, ANT-2026-WOVG5M0P, ANT-2026-WT6VHC24, ANT-2026-XICYWB0G, ANT-2026-XSFSLU2S, ANT-2026-XTE7D2BW, ANT-2026-Y5L4AS94, ANT-2026-ZAY791Q4, and ANT-2026-ZUI2KO6Y. We thank the scanner team for the reports.

The Envoy port is experimental, is not covered by this security update, and must not be exposed to untrusted networks.

## Action required when upgrading

- **One cold start at the update.** This release stores everything under new
  cache keys, so the caches of the nginx, Apache and IIS modules, the
  optimizer worker and the ASP.NET Core package start cold once, at the
  update. Every page, stylesheet, script and image is fetched from the origin
  once more and optimized again on its first request; expect extra CPU and
  origin fetches until the caches refill, and some responses go out without
  optimization until then. Pages with many resources may take a few more
  views to be fully optimized. No purge is needed when updating: entries
  stored by earlier versions are not used. On a cluster, update one node at a
  time. Server blocks and virtual hosts now keep separate optimization caches by default. Sites on one server that should share optimized resources, such as a site and its static or CDN host on separate blocks, need the same explicit `CacheFragment`; share one only between sites you operate together. Nodes that share a cache and
  list their own names or addresses in `server_name`, `ServerName`, `listen`
  or `<VirtualHost>` derive different keyspaces; set the same
  `CacheFragment` for that block on every node to keep sharing. Adding or
  removing a server name or listen address later starts that block cold
  again.
- **Server modules and optimizer.** Update the server modules and the optimizer together: the modules need the optimizer release that ships with them, and in-place optimization stays off with an older one. The server logs why. Update the ASP.NET
  Core package at the same time: while earlier and current versions share
  one cache, neither uses the other's entries, so responses are served from
  the origin or without optimization until every server runs this release.
  Reload nginx, Apache or IIS after updating the optimizer; until the web
  server reloads, its notifications to the optimizer are refused and counted,
  and nothing new is optimized. Serving is not affected.
- **Before a downgrade.** Flush the module cache (touch `cache.flush` in the
  `FileCachePath`, or, with `EnableCachePurge on` or a `CacheFlushFilename`
  set, purge the entire cache from the admin page), and purge the optimizer's
  cache fully through the cache API (`POST /v1/cache/purge` with
  `{"scope": "all", "confirm": "purge-all"}`) or stop the worker and remove
  its cache volume, so that an earlier version does not serve entries stored
  before the update.
- **Downstream caches such as a CDN.** Purge them if your site was affected
  by the issues in the Security section, because responses they stored
  before the update remain until they expire. Purge cached HTML in any CDN
  after upgrading if your site serves pages hydrated by a client-side
  framework (see Fixed).
- **Resources the server restricts to some clients are no longer
  optimized.** Resources in locations that require sign-in or admit only
  some addresses are no longer optimized, and pages no longer inline or
  combine them; expect lower savings where such resources are linked from
  open pages. To have a resource optimized, serve it to any client.
- **`ForbidAllDisabledFilters`.** Where it is on, a filter that is off at a
  given point, including one the rewrite level leaves out, stays off there:
  only the scope that sets `ForbidAllDisabledFilters`, or one above it, can
  enable it. Requests and lower scopes (such as `.htaccess`) can still turn
  filters off.
- **Loading from file.** A `LoadFromFileMatch` replacement written with `.`
  or `..` path segments no longer loads from file; the resource is fetched
  over HTTP instead. Write such replacements as plain paths.
- **nginx: images served for another device class.** `expires` and
  `add_header Cache-Control` no longer give a longer lifetime to an image
  served for another device class. That response goes out with one
  `Cache-Control` line, with each `max-age` and `s-maxage` shortened to 60
  seconds or less. Responses marked `private`, `no-store` or `no-cache`, or
  with an unreadable lifetime, are left as configured, and all other
  responses keep the lifetime they had.

## Fixed

_Module (all ports unless named)_

- **Server-rendered React, Next.js, Vue, Nuxt and Svelte pages that
  mod_pagespeed recognizes as hydrated no longer break hydration because of
  its HTML rewrites.** On pages it
  recognizes as hydrated, mod_pagespeed leaves stylesheet and script URLs,
  inline styles, comments, whitespace and script deferral unchanged and still
  optimizes images, so CSS and script savings may drop on those pages.
  Recognition can miss a page; on such a page, disable the filters listed in the
  [hydrated pages guide](https://modpagespeed.com/docs/hydrated-pages/). A
  server-wide option, `DetectHydratedPages`, turns recognition off. See
  Upgrade notes for cached HTML in a CDN.
- **A fallback image no longer sticks in a shared cache.** While a client's
  own image variant was being written, the variant served in its place
  carried the image's full cache lifetime, so a cache such as nginx
  proxy_cache could keep handing a desktop client a phone-sized image until
  it expired. Such a response now has a lifetime of at most 60 seconds; the
  client's own variant keeps the full lifetime. Responses marked private,
  no-store or no-cache, or with an unreadable lifetime, are left as
  configured.
- **A fragment-only reference in CSS, such as `url(#id)` naming an SVG mask,
  now stays a fragment reference** when a stylesheet is cache-extended,
  combined, inlined, outlined, reduced to its critical rules or rewritten
  without being parsed, and when its references are made absolute, also with
  rewrite domains or shards set. `url()` references inside CSS functions are
  now resolved like other references.
- **Fixed a possible crash under heavy fetch load** when many fetches for one
  host were waiting.
- **Fixed HTTPS fetches that were scheduled and then failed at once** when
  the `FetchHttps` setting held only options such as `allow_self_signed`
  without `enable`; HTTPS is now reported as unsupported in that case, so
  those resources are skipped instead.
- **A cache read or write that runs out of memory no longer fails the
  request.** A read becomes a cache miss and a write a failed write, each
  with a log line.
- **The JavaScript minifier now leaves some scripts in legacy multibyte
  encodings unminified, keeping the original code.**
- **PageSpeed option values wrapped in more than one layer of quotes are now
  read correctly.** A value in a query parameter, cookie or header that ends
  in two or more layers of quotes, such as
  `PageSpeedFilters=''rewrite_css''`, kept a layer of quotes and was not
  applied; it is now fully unwrapped. Values with one layer of quotes behave
  as before.
- **Status 307 and 505 responses now carry their standard reason phrases.**
  Where the module sets the reason phrase from the status code, a 307
  response reported `OK` and a 505 response reported `Internal Server Error`;
  they now read `Temporary Redirect` and `HTTP Version Not Supported`. A
  Content-Type merged from a page's meta tag that names no charset no longer
  ends in a stray `;`.
- **JSON-LD blocks that hold a very small number are no longer left
  unchanged on builds that use libc++, such as macOS builds.** A number that
  underflows to a subnormal value, such as `1e-320`, is now read as on other
  builds.
- **nginx: `ModifyCachingHeaders off` no longer changes the caching headers
  of `.pagespeed.` resources.** Optimized resources are sent with their
  normal caching headers (long-lived when the hash matches, short and private
  for the fallback), as with the setting on; HTML keeps the headers you set.
  The option no longer applies to `.pagespeed.` resources, as on Apache and
  IIS.
- **nginx: a cache purge or flush now applies under every `location`.**
  Under a location with `pagespeed` settings of its own (for example
  `pagespeed standby;` for the server and `pagespeed on;` in `location /`), a
  purge, a whole-cache purge from the admin console or a touched
  `cache.flush` reported success, but the purged content kept being served
  until the cached entries expired on their own.
- **Apache: an optimized HTML page now carries the `Vary` names it depends on
  when the origin flushes the response early.**
- **IIS: a stylesheet, script or image that the module optimizes in place is
  no longer kept in IIS's own response caches** (the HTTP.sys kernel cache
  and the output cache), which could keep serving the original instead of
  the optimized resource. Other files, and paths excluded from optimization
  with `Disallow`, keep IIS's caching.

_Optimizer worker and its nginx module_

- **The JavaScript minifier now leaves some scripts in legacy multibyte
  encodings unminified, keeping the original code.**
- **A visitor whose browser did not ask for reduced data no longer receives
  the reduced-quality Save-Data image when the normal image for that screen
  is not ready yet; it gets a normal image instead.**
- **An origin refresh signal that arrives while the same page is being
  optimized is now applied when that work finishes, instead of being
  dropped.**
- **Print stylesheets no longer change how the page looks on screen when
  critical CSS is on.** Rules from a stylesheet or `<style>` element with
  `media="print"` could be inlined as screen rules, so a print layout that
  hides the header and footer also hid them on screen. The inlined CSS now
  keeps each stylesheet's media. A print stylesheet whose media value or
  content cannot be read safely is left out of the inlined CSS.

_ASP.NET Core package_

- **Plain http sites now get critical CSS from their external
  stylesheets.** `IHtmlProcessor` gains a `Process` overload that takes the
  scheme; the existing signature is unchanged.
- **A separately run optimizer worker now receives notifications from the
  middleware.** With `Worker.SocketPath` set and `AutoStart` off (the
  documented sidecar setup), the middleware dropped every notification, so
  the worker built no optimized variants (images, critical CSS) for the
  site.
- **Print stylesheets no longer change how the page looks on screen when
  critical CSS is on.** See the optimizer worker above.

_Envoy (experimental)_

- **Replies to the administrative pages are now sent from the request's own
  thread**, so an administrative request no longer stops the proxy.
- **Touching `cache.flush` in the cache directory flushes the cache, for
  hosts with `virtual_hosts` options too.** Before, a flush had no effect on
  a running Envoy.

## Changed

_Module (all ports unless named)_

- **Optimized resources are cached per server block or virtual host by
  default.** A server block or virtual host without a `CacheFragment` now
  gets one derived from its server names and listen addresses, and logs it
  at startup. An optimized resource URL produced by one block and requested
  through another is now rebuilt by that block, or answered with 404 if it
  cannot rebuild it. A `CacheFragment` set in the nginx `http` block or for
  the whole Apache server is still shared by every block that inherits it;
  startup warns about it. Sharing between blocks and between nodes is
  covered in Upgrade notes.
- **Resources the server restricts to some clients are no longer
  optimized.** A resource in a location that refuses clients without
  credentials or from other addresses is no longer combined, inlined,
  minified or optimized in place, for any client; clients the location
  admits get it as the server serves it. Building an optimized resource, the
  first time and again after its input expires, makes one extra request to
  the site, which the server answers as for any client. When the site
  answers with an error, a stale stored response is served in its place only
  if the module fetched it itself; otherwise the request fails as the site's
  response did. If the module cannot fetch the site's own resources (for
  example, because its fetch configuration is broken), it no longer
  optimizes them in place.
- **nginx and Apache: the module's own fetches appear as 224.0.0.0.** The
  module's fetches of a site's own resources appear as the address 224.0.0.0
  to access rules and in the access log. Check rules that admit or limit
  clients by address (allow and deny rules, rate limits and firewall
  allowlists in the server configuration): resources under a rule that does
  not admit 224.0.0.0 are not optimized, and a rule that limits clients by
  address limits the module's fetches. There is no supported way to re-admit
  the module's fetches.
- **Scripts and stylesheets need a matching origin type to be optimized.**
  They are now minified, rewritten and combined only when the origin labels
  them with a script or stylesheet Content-Type; resources with a missing,
  unrecognized or different type are left as they are.
- **Stored originals follow the stricter caching headers.** Storing follows
  whichever of the origin's and the server's caching headers is stricter: on
  sites where a server directive sets the caching headers of an origin's
  responses for browsers, the originals kept for in-place optimization are
  stored only when both allow it, and expire with the shorter of the two
  freshness lifetimes; responses still carry the directive's headers.
  Responses whose origin states no caching are unchanged.
- **A conditional request for an optimized resource now gets a 304 that
  carries the same caching headers as the full response**, so browsers that
  cached it earlier learn its long lifetime after one revalidation, and those
  that honour `immutable` (desktop Firefox and Safari) stop revalidating it. Resources
  whose input does not allow long caching, and entries cached before the
  upgrade, still get a plain 304 until they are optimized again.
- **Request-supplied size thresholds can only lower the configured ones.**
  A request that asks for a higher inlining or flattening threshold gets the
  configured value. `CssFlattenMaxBytes` can no longer be set per request;
  set it in the server or directory configuration.
- **Optimized image and stylesheet URLs no longer carry server limits; each
  server applies its own configured values.** Previously emitted URLs that
  carried such a value are served with the server's configured values, and
  any other option such a URL carries is ignored, until the page is
  regenerated.
- **A page or stylesheet now inlines at most 4 MiB of images by default.**
  Images beyond that keep their URL. Set `DocumentImageInlineMaxBytes` to
  change the limit.
- **Stylesheet limits.** Stylesheets with very long media lists relative to
  their size are served unmodified. Stylesheets with more than 100 imports in
  total, or with more imported CSS than the flattening limit allows for, are
  no longer flattened. Preload hints may be omitted for stylesheets with very
  many imports, fonts or image references.
- **Some inline styles are now left as they were.** Inline styles and
  stylesheets selected for inlining that contain `<` (for example range media
  queries) are not minified or inlined. `outline_javascript` and
  `outline_css` leave inline code in place on pages whose
  Content-Security-Policy governs scripts or styles.
- **Input limits.** Compressed HTML that inflates past 64 MiB is cut off:
  nginx, Apache and IIS stop at that point, log a warning and end the
  response normally, as they do for a corrupt compressed page, so a
  downstream cache allowed to store the page can keep the shortened page.
  Uncompressed pages are unaffected. JPEGs over 16384 pixels a side or 100
  megapixels, whatever the configured resolution limit, and JPEGs whose
  structure is far outside what encoders produce, are no longer recompressed
  or converted to WebP; they are served as they are. A cached compressed
  body that inflates past `MaxCacheableContentLength`, or 256 MiB at most,
  stays compressed for a client that does not accept compression, and a
  fetched body that inflates past 256 MiB fails like a corrupt one.
- **Page limits.** A page is recognized as AMP only if its `<html>` element
  comes within about the first 64 KiB; a later one is optimized as an
  ordinary page, which can fail AMP validation. A page with more than 32
  Content-Security-Policy policies no longer has its resources optimized; it
  is still served. A `<base href>` longer than `MaxUrlSize` is not used, and
  relative URLs on that page are left as they are. Pages with very long
  leading whitespace are served without optimization; on elements with very
  many attributes or `srcset` candidates, those parts are left as they are.
- **On very large pages, some resources are now optimized over the next
  views instead of the first.** The optimization of one page shares a fixed
  limit on the input it loads at once and in total and on the rewrites it
  starts; what is left over keeps its original URL on that view, is not
  cached as a failure, and is optimized on a later view, since resources
  already optimized cost nothing. With the debug filter on, such an element
  carries a comment saying so.
- **The `debug` filter shows image debug messages only for images optimized
  while debug was on.** An image optimized while debug was off shows them
  only after its cached result expires or the cache is flushed; the
  per-request inlining note still appears.
- **nginx: mod_pagespeed now processes a page after nginx's SSI, sub_filter,
  charset and addition filters.** This applies to the packaged module and to
  builds from the module's `config` file. Stylesheets, scripts and images
  that SSI includes or sub_filter inserts are now optimized, and the charset
  directive's choice is kept on rewritten HTML. The other side of the change:
  sub_filter no longer sees mod_pagespeed's output, so a sub_filter that
  edited the rewritten page (for example the optimized resource URLs or the
  script mod_pagespeed adds) no longer matches it. Header modules such as
  headers-more now run before mod_pagespeed too, so their caching headers on
  rewritten HTML are replaced exactly like those from `add_header`. `expires`
  and `add_header` no longer override mod_pagespeed's Cache-Control on
  rewritten HTML: a rewritten page carries one Cache-Control line,
  `max-age=0, no-cache`, with no `Expires`, and other Cache-Control values
  from `add_header`, a header module or the origin are replaced, except that
  `no-transform` stays on that line (as do `private` and `no-store`). A
  response marked `Vary: Accept-Encoding` by mod_pagespeed no longer gets a
  second Vary line from `gzip_vary`. `pagespeed InPlaceSMaxAgeSec` now takes
  effect: the first time mod_pagespeed serves a resource it has not
  optimized yet (in-place optimization) and records it itself rather than
  through an optimizer worker, it adds `s-maxage` (10 seconds by default) to
  the Cache-Control so shared caches fetch the optimized version soon. It is
  added when the response states no Cache-Control lifetime, it shortens a
  longer `s-maxage` to 10 and is added next to a `max-age` above 10 seconds
  (a `max-age` or `s-maxage` of 10 seconds or less is left alone), and it is
  never added to a response marked `private`, `no-store`, `no-cache` or
  `no-transform` or to the answer to a request that carried `Authorization`.
  Set `pagespeed InPlaceSMaxAgeSec -1;` at http or server level to turn it
  off. To keep the old caching headers on HTML, set
  `pagespeed ModifyCachingHeaders off;`: rewriting continues and every
  Cache-Control line is kept as it was (at http or server level this also
  turns off the `s-maxage`); `pagespeed off;` in a location also keeps them
  but turns rewriting off there. There is no option to restore the old
  filter position itself.
- **nginx: rewritten HTML keeps `private` and `no-store`.** When
  `add_header`, a header module or the origin states `private` or `no-store`
  on the page's Cache-Control header, it stays on the one Cache-Control line
  mod_pagespeed writes for the rewritten page (for example
  `max-age=0, no-cache, no-store`), also when `MaxHtmlCacheTimeMs` is raised,
  so rewritten pages keep the `private` and `no-store` you set.
  `pagespeed ModifyCachingHeaders off;` keeps every Cache-Control line as it
  was.
- **Apache: rewritten HTML keeps `private` and `no-store`.** mod_pagespeed
  now keeps `private` and `no-store` from any Cache-Control header on the
  HTML it rewrites, so rewritten pages keep the origin's and the server
  configuration's private and no-store.
- **Apache: an HTML page larger than 1 MiB, compressed or not, is flushed
  through the rewriter every 1 MiB.** A page of 1 MiB or less is unaffected.
  On a larger page, edits to the response headers from markup after the
  first 1 MiB are lost, including the `Link` headers that rule packs add, and
  optimizations that span the page, such as combining, work per window.
- **Apache: when an HTML response's headers arrive from the origin ahead of
  its first body byte, they now go out with the first body bytes** rather
  than at once. A page the origin then sends in one piece arrives with a
  `Content-Length` where it was chunked before.
- **The Apache module packages no longer carry debug information**, which
  makes them smaller to download and install. The debug information is
  published next to each release, as
  `libmod_pagespeed-debug-linux-<arch>.tar.gz`, for crash analysis.
- **IIS: PageSpeed responses now follow the site's IIS access rules.** IIS
  access rules (IP and Domain Restrictions, Request Filtering, URL
  Authorization, Windows, Basic or Forms authentication, and URL Rewrite
  rules that end a request) apply to optimized resources, in-place optimized
  responses, the admin, statistics and console pages, beacons and static
  assets as they do to the rest of the site. A site that requires sign-in
  asks for it on these responses too. Admitted requests are served as before.
  A URL Rewrite rule that only changes the URL leaves these responses served
  for the original URL.
- **IIS: the module's own fetches appear as 224.0.0.0.** The module's
  fetches of a site's own resources appear as the address 224.0.0.0 to IP
  and Domain Restrictions and in the IIS request log (c-ip 224.0.0.0). Check
  rules that admit clients by address: resources under a rule that does not
  admit 224.0.0.0 are not optimized. There is no supported way to re-admit
  the module's fetches.
- **IIS: each site has its own cache.** An IIS site without a `CacheFragment`
  now gets its own cache keyspace, named by the site's id and name and shared
  by all of its applications. A site that is renamed, or deleted and created
  again under a new name, also starts cold. A site deleted and created again
  under the same name and id keeps its earlier cache; flush the cache when a
  site is recreated for a different owner.

_Optimizer worker and its nginx module_

- **When the optimizer cannot defer a page's stylesheet, it no longer adds
  an inline copy of the critical CSS, so the HTML is smaller; first paint
  still waits for the full stylesheet, as before.** Pages whose stylesheet
  does not block the first paint keep the inline copy. Inlining with deferral
  is unchanged where a real render has confirmed the page's above-the-fold
  CSS (browser analysis). If you set `--no-async-css`, pages no longer get an
  inline above-the-fold CSS block while stylesheets stay render-blocking;
  first paint still waits for the stylesheet as before, so check your pages
  look right, and note that inlining without deferral is no longer
  available.
- **A page whose critical CSS contains text that a browser could read as
  markup is served without the inline critical CSS**, and its stylesheets
  stay render-blocking. Range media queries are not affected when a space
  follows each `<`.
- **XHTML pages (served as application/xhtml+xml) are served without the
  inline critical CSS block, and their stylesheets stay render-blocking.**
- **Lazy-loaded images now also get `decoding="async"`, unless the page
  already sets a decoding attribute; the LCP candidate image and the first
  iframe are left as they are.**
- **Fetches for agent-ready copies ask the origin for a compressed response,
  using less origin bandwidth; requires a curl build with compression
  support, as standard builds have.**
- **Image variants are now checked against the original image.** Large noisy
  photos are no longer smoothed before encoding; their variants keep the
  original's detail and are larger than before, in some cases much larger,
  though always smaller than the source. Some noisy photos no longer get
  an AVIF variant and are served the JPEG variant instead, and when no
  smaller variant meets the quality bar the original is served. The
  `--denoise-*` options and their config keys are deprecated and ignored,
  and the statistics field `content_analysis.denoised` and the metric
  `pagespeed_images_denoised_total` are deprecated and always 0.
- **CSS minification keeps `/*! ... */` comments** and comments containing
  `@license` or `@preserve`.
- **Cached content is confirmed before other pages use it.**
  Before the optimizer first uses a cached stylesheet, image or page to
  build another page's optimized variant or `/llms.txt`, it makes one request
  for it to confirm that the site serves it to any client, and confirms it
  again every few minutes. Content it cannot confirm is left out, and a
  stylesheet left out stays render-blocking. Pages served under a host name
  the web server has not confirmed for the site can lose more. In the nginx
  module, that includes every page of a catch-all block such as
  `server_name _;`: until the name is confirmed, those pages are optimized
  without other cached files, so they get no critical CSS from external
  stylesheets and no image dimensions, and their stylesheets keep their
  `@import` rules. To confirm a name, list it in the server block's
  `server_name` or in the optimizer's host alias file
  (`pagespeed-hosts.conf`). Stylesheets that mod_pagespeed passes to the
  optimizer keep their `@import` rules. For the ASP.NET Core package, see
  below.
- **nginx module: agent optimization runs only for confirmed host names.**
  The synthesized `/llms.txt` and the markdown variant for agents apply
  only to host names that the server block lists in `server_name` (exact,
  wildcard or regular-expression names) or that the optimizer's host alias
  file names. A listed name with a port other than the one nginx itself
  listens on counts as unlisted, unless the host alias file names that host
  and port; behind a port mapping or a proxy the port visitors use is not
  nginx's listen port, so list that host and port in the alias file to keep
  agent optimization. Under any other name, for example on a catch-all
  `server_name _;` block or when a site is reached by its address,
  `/llms.txt` comes from the origin, agents get the normal page, and while
  agent optimization is on HTML is cached but not optimized. List every name
  a site is reached by in its `server_name` to keep agent optimization for
  it. For a reprocess requested through the API, the optimizer builds no
  markdown variant and no `/llms.txt`, and still optimizes the page itself.
- **nginx module: the optimizer's own agent fetches appear as 224.0.0.0.**
  When they arrive from the server's own host, they appear as the client
  address `224.0.0.0` to `allow` and `deny`, `$remote_addr` and the access
  log. Check rules that admit clients by address: pages under a rule that
  does not admit 224.0.0.0 are not included in the agent outputs.
- **nginx module: responses from the optimizer's cache follow nginx's access
  rules** (`allow` and `deny`, `auth_basic`, `auth_request` and other access
  modules), as other responses do. The async-CSS loader script and the Web
  Bot Auth public counter follow the same rules; in a location that requires
  credentials, exempt their paths for clients that should reach them. As
  before, `limit_req` and `limit_conn` count cache hits.
- **The optimizer keeps the work of each site apart.** A notification can
  name the site it belongs to, and everything the optimizer stores, reads,
  deduplicates or purges for it stays within that site. Notifications
  without a site behave as before. `POST /v1/cache/purge`,
  `/v1/cache/reprocess`, `/v1/cache/content` and `/v1/cache/urls` take an
  optional `site`; a purge without one covers every site the optimizer has
  stored work for, and its response lists the count per site. The optimizer
  remembers those sites in `pagespeed-sites.conf` beside
  `pagespeed-hosts.conf`.

_ASP.NET Core package_

- **A response is cached only when the request was anonymous**: no
  `Authorization` or `Proxy-Authorization` header, no signed-in user, and no
  authorization requirement on the endpoint (endpoints that allow anonymous
  access are cached). Pages and assets requested only by signed-in clients
  are not cached; a page served to a signed-in client is optimized for that
  response.
- **Agent optimization applies only to host names listed in the
  application's `AllowedHosts`.** When `AllowedHosts` is `*` or not set,
  agents get the normal page, and while agent optimization is on HTML is
  cached but not optimized; list the site's host names in `AllowedHosts` to
  keep both. An app whose `AllowedHosts` is `*` (the project template
  default) or not set uses a stylesheet or image the package cached for
  a visitor who was not signed in, so its pages keep critical CSS and image
  dimensions as long as those files are served to visitors who are not
  signed in; a stylesheet or image cached only for signed-in requests is not
  used.
- **ASP.NET Core: the optimizer's agent fetches appear as 224.0.0.0.**
  Middleware and endpoints after `UsePageSpeed()` see the agent fetches (the
  agent optimization render and the synthesized `/llms.txt`) with the client
  address 224.0.0.0, so pages under a rule that does not admit 224.0.0.0 are
  not included in the agent outputs. Middleware that decides by client
  address and runs before `UsePageSpeed()` needs `UsePageSpeedAgentFetchLabel()`
  ahead of it; behind a proxy, call `UseForwardedHeaders()` before both.

## Added

- **The admin console now shows how much of the saving on responses served from the optimizer's cache came from compression applied by mod_pagespeed and how much from its optimization; your web server's own compression on other responses is not counted.** The two parts, plus a share not yet attributed, add up to the total saving. The total now counts HTML that the optimizer makes larger, for example by inlining above-the-fold CSS or adding preload hints; earlier versions counted that as zero, so the total can read lower than before without anything optimizing less. After the update the caches start cold, so the split fills in as pages are re-optimized; until then the console shows the total only.
- **The nginx module is available for Ubuntu 26.04**, for its stock nginx, in
  the same `nginx-module-pagespeed` package as on other Ubuntu releases, and
  the nginx.org module package is now also available for Enterprise Linux 9.
  See Packages above.
- **New directive `CssParseMaxBytes`, default 2097152 (2 MiB).** Every filter
  that parses a stylesheet as a root leaves one larger than this unmodified:
  an external stylesheet, one inlined in the page, and the top-level
  stylesheet of an import flattening alike. It is not parsed, rewritten,
  flattened, combined, summarized for critical CSS or scanned for fonts, and
  its imports are not fetched. The `style` attribute of an image is covered
  too: one longer than this is not read for the image's dimensions, so the
  image is not resized from it. Parsing costs memory many times a
  stylesheet's size, so an operator who sets a larger value, or zero or less
  for no limit, accepts that memory cost in every server worker. It is set in
  the server or directory configuration, not per request.
- **New directive `DocumentImageInlineMaxBytes`, default 4194304 (4 MiB).**
  It bounds the image bytes inlined into one page or one stylesheet, images
  inlined into CSS included. Once the budget is spent, further images keep
  their URL, with no error and no partial inlining. A request may lower it,
  never raise it. WeAmp.PageSpeed.AspNetCore accepts the new CssParseMaxBytes and DocumentImageInlineMaxBytes settings.
- **New directive `DebugOutputMaxBytes`, default 1048576 (1 MiB).** It bounds
  the bytes of debug comments the `debug` filter writes into one document.
  Once the budget is spent, no further debug comments are written and one
  final comment says the output was truncated at the limit. Zero or less
  means no limit. It is set in the server or location configuration and
  cannot be changed by a request.
- **Statistics:** `css_filter_parse_max_bytes_exceeded` counts stylesheets
  and `style` attributes over `CssParseMaxBytes`, and
  `rewrite_budget_input_bytes_hits`, `rewrite_budget_input_loads_hits`,
  `rewrite_budget_contexts_hits` and `rewrite_budget_partition_entries_hits`
  count how often a page's resources are left for a later view.
- **For C API embedders:** the C API (PS_API 1.12) gains site identity:
  `PS_SITE_ID_CHARS`, the `PS_NOTIFY_FLAG_HOST_VOUCHED` and
  `PS_NOTIFY_FLAG_FROM_MODULE` flags, the `site` and `notify_flags` fields of
  `ps_notify_params_t`, and `ps_cache_read_best_site`,
  `ps_cache_read_alternate_site` and `ps_cache_write_original_site`. A caller
  of `ps_notify_worker_ex` built against an earlier header is still served,
  without a site, and the library logs that once per process.
  `ps_html_config_t` gains a `scheme` field: initialize with
  `ps_html_config_init_auto` and set it to the page's scheme; a config from
  `ps_html_config_init` keeps reading under `https`.

# mod_pagespeed 2.7.0 Release Notes

**Release date:** 2026-10-31
**Status:** Stable
**Packages:** `mod-pagespeed` (Apache), `nginx-module-pagespeed`, the IIS
installer and the cPanel package, with the matching `pagespeed-optimizer`;
the container images, the NuGet packages including the ASP.NET Core sidecar
packages (`WeAmp.PageSpeed.Sidecar`,
`WeAmp.PageSpeed.Sidecar.NativeAssets.Linux`) and the Helm chart's
application version carry the same version.

mod_pagespeed 2.7.0 is the current release: the module and the optimizer
worker, released together on 2026-10-31 and installed as a matching pair. The
packages in the signed apt and yum repositories, the container images, the
NuGet packages (including the ASP.NET Core sidecar packages) and the Helm
chart's application version all carry the product version.

## Highlights

- **Security: this release fixes a set of issues in the rewriter, the optimization cache and the nginx port that were found by Anthropic's OSS Scanner, the open-source security scanning program mod_pagespeed is enrolled in. Update recommended.** See Security below.
- **Security: fixes for the IIS module, the admin console, response caching,
  zero-copy serving on nginx and the ASP.NET Core package. Update recommended.** See Security below.
- **Response headers no longer include the product version by default.**
  `X-Mod-Pagespeed` and `X-Page-Speed` now report `on`; a server-wide option
  restores the version. See Upgrade notes.
- **IIS: requests relayed by a reverse proxy on the same server no longer
  count as local for the admin pages.** See Upgrade notes.
- **Redis authentication, and Unix sockets for Redis and memcached.**
- **`local_storage_cache` is retired.** Existing configurations keep loading.
- **Many long-standing issues from the archived upstream trackers are
  resolved in this release**, from CSS custom properties and script
  combining to image dimensions and redirects. The long-standing upstream
  issues page lists them all.
- **Configurations written for the Google-era and Apache incubator modules
  still load.** mod_pagespeed accepts every `ModPagespeed` directive and
  filter name of mod_pagespeed 1.13.35.2 and 1.14.36.1 and the `pagespeed`
  directives of ngx_pagespeed, and keeps the `.pagespeed.` resource URL
  format; the Upgrade notes list the exceptions and the defaults that
  changed.

Affected ranges use package version numbers, as on the 2.6 release notes.
The ASP.NET Core package's 2.0.x versions were NuGet-only releases.

## Security

- IIS: tightened which request paths the module serves as its admin and
  global admin pages. Affected: 1.15.0 to 2.6.0. Update recommended for IIS
  sites.
- IIS: tightened access to the admin, statistics, console and message pages
  and the start-up diagnostic page for sites behind a reverse proxy on the
  same server; `AdminDomains` and `StatisticsDomains` now apply on IIS. The
  new site option `TreatProxiedRequestsAsLocal` restores the previous
  behaviour. Affected: 1.15.0 to 2.6.0. Update recommended for IIS sites that
  run behind a reverse proxy. See Upgrade notes.
- Admin console: hardened cache actions and configuration output on
  consoles reachable beyond localhost. Deleting a single cached URL now
  requires `EnableCachePurge`, as a purge does, and key and credential
  values show as `***` in configuration output. Affected: all releases up to
  2.6.0. Update recommended for any console reachable beyond localhost.
- Admin console: hardened against resource exhaustion; expensive reads are
  bounded and repeated log lines are grouped. Affected: all releases up to
  2.6.0. Update recommended.
- Hardened response caching so that responses to requests other than GET
  and HEAD are never stored in or served from the cache. Affected: all
  releases up to 2.6.0. Update recommended.
- nginx with `CycloneZeroCopyServe`: hardening for slow HTTP/2 clients. A
  stream whose client stops reading is ended after `send_timeout` and its
  resources are released; the new statistic `zerocopy_serve_stall_timeouts`
  counts them. Affected: 1.15.0 to 2.6.0, only where `CycloneZeroCopyServe`
  is on. Update recommended for nginx sites that use `CycloneZeroCopyServe`.
- ASP.NET Core package: responses served from the cache could be missing
  headers the application sets, including security headers. Cached
  responses, `304` responses and revalidated responses now carry them, and
  a response whose headers cannot be kept safely with a cache entry is not
  cached. Affected: all package releases up to 2.6.0. Update recommended.
  See Upgrade notes.

The fixes below address issues found by Anthropic's OSS Scanner (https://red.anthropic.com/oss-scanner), which scans mod_pagespeed as an enrolled open-source project; we thank the program for the reports. Each fix carries its scanner identifier in the changelog, and the identifiers are listed with the bullets below.

- Hardened the handling of optimized resource URLs so that a single crafted
  request can no longer stop a server worker or exhaust its memory.
  Affected: 2.6.0 and earlier. Update recommended for nginx, Apache and IIS
  sites. (ANT-2026-9KEPAA75, ANT-2026-O8N7KFK0, ANT-2026-DGDUO0GS)
- nginx: fixed memory-safety issues when a client closes its connection
  while a response is still being prepared, which could stop a worker.
  Affected: 2.6.0 and earlier. Update recommended for nginx sites. (ANT-2026-FKYTGW3G, ANT-2026-D2CGZAXQ)
- Hardened the optimization cache so that a request for a crafted optimized
  resource URL can no longer change which script, stylesheet or image other
  visitors receive. Affected: 2.6.0 and earlier. Update recommended for
  nginx, Apache and IIS sites. (ANT-2026-7XM52IDN, ANT-2026-S7LKX6K7, ANT-2026-DCJ2Z3D4, ANT-2026-XB6YFWVT)
- nginx: in-place optimization now stores a response only under the URL it
  was fetched for, so a crafted request can no longer place content under
  another URL. Affected: 2.6.0 and earlier. Update recommended for nginx
  sites. (ANT-2026-YDZ31UJD)
- Responses to requests that carry an `Authorization` header no longer get a
  cache lifetime that lets a shared cache, such as a CDN or a caching proxy,
  store them and serve them to other clients. Affected: 2.6.0 and earlier.
  Update recommended for nginx and Apache sites behind a shared cache. (ANT-2026-RC2EIY9O)
- In-place optimization no longer stores a compressed origin response under
  the wrong encoding, which could leave stylesheets and scripts unreadable
  for every visitor. Affected: 2.6.0 and earlier, where the origin compresses
  with brotli or zstd. Update recommended for nginx and Apache sites that
  proxy to an origin. (ANT-2026-DODNRAXY)
- nginx: corrected a regression in a 2.5.0 hardening change that let a
  single oversized request briefly stall a worker. Affected: 2.5.0 to
  2.6.0. Update recommended for nginx sites. (ANT-2026-OVE7NGRH)
- Corrected a regression in a 2.5.0 hardening change that could serve a
  small inline script to a page in a different character set than the one
  it was checked in, so that on sites that mix character sets, page text
  could be read as script. Affected: 2.5.0 to 2.6.0. Update recommended for
  sites with pages in more than one character set. (ANT-2026-O0ZSTJDY)

## Action required when upgrading

- **nginx: servers with fewer workers than half their CPU cores run more
  optimization threads after the upgrade**, including servers on the
  compiled-in default of one worker. To keep the previous one thread per
  pool, set `pagespeed NumRewriteThreads 1;` and
  `pagespeed NumExpensiveRewriteThreads 1;` in the http block. Servers that
  set `worker_cpu_affinity` keep one thread per pool without them. The
  startup line "PageSpeed optimization threads: ..." shows the counts in
  use.
- **IIS: admin pages behind a reverse proxy on the same server.** Requests
  that carry forwarding headers (such as `X-Forwarded-For` or
  `X-ARR-ClientIP`) no longer count as local, for the admin, statistics,
  console and message pages and for the start-up diagnostic page. To keep
  using them through such a proxy, add `pagespeed TreatProxiedRequestsAsLocal
  on` to the site's `pagespeed.config`, or allow a host with
  `pagespeed AdminDomains allow <host>` (`StatisticsDomains`,
  `ConsoleDomains` and `MessagesDomains` for the other pages).
- **The version in response headers.** `X-Mod-Pagespeed` (Apache) and
  `X-Page-Speed` (nginx, IIS) now carry `on` instead of the version;
  detection by the presence of the header is unchanged, and an explicit
  `XHeaderValue` still wins. If a script or monitor reads the version from
  these headers, set the new server-wide option `ExposeVersionInHeaders on`
  as part of the upgrade: Apache `ModPagespeedExposeVersionInHeaders on`;
  nginx `pagespeed ExposeVersionInHeaders on;`; IIS
  `pagespeed ExposeVersionInHeaders on`. The option is accepted only
  server-wide (inside a virtual host or server block it fails the
  configuration test), and earlier releases reject it as unknown, so add it
  with the upgrade, not before. The optimizer's own `X-PageSpeed` header
  carries no version, as before.
- **Upgrade the ASP.NET Core package and the optimizer worker together.**
  With a worker older than 2.6.0, the package fetches optimized variants
  again from the origin instead of serving them from the cache.
- **ASP.NET Core: cache entries are fetched again once.** Entries cached by
  an earlier version are fetched again from the origin after the upgrade,
  and clients revalidate cached responses once because their `ETag`
  changes. No configuration change or cache purge is needed.
- **nginx: pages requested over HTTP/1.1 and TLS are fetched again once.**
  Entries an earlier version cached for those requests were stored under
  `http`; after the upgrade they are looked up under `https`, so they are
  fetched again from the origin and optimized again. No configuration
  change or cache purge is needed.
- **Remove `local_storage_cache` from your configuration** to silence the
  new warning. Pages no longer get the local-storage cookie or the inline
  script, and the `num_local_storage_cache_*` statistics are gone.
- **`AddResourceHeader` replaces the origin's header of the same name**
  instead of sending a second value. Several `AddResourceHeader` directives
  for one name still all apply, so if you need more than one value, add a
  directive for each.
- **Shared caches and image originals.** An image served as its original
  now carries the same image-selection `Vary` header
  (`Accept, Save-Data, User-Agent, Sec-CH-DPR`) as an optimized variant, so
  a shared cache no longer keeps the original after AVIF or WebP variants
  exist.
- **Log matching.** In-place hit and miss lines on nginx and IIS are now
  written at debug level; use the `ipro_*` statistics as the counters.
- **In-place optimization behind an origin that compresses only with
  brotli.** Such an origin's responses are now served unoptimized. To keep
  optimizing them, let the origin answer the server's own fetches with gzip
  or without compression.
- **Upgrading from 1.13.x, 1.14.36.1 or an ngx_pagespeed build.** The
  configuration carries over: the Apache `ModPagespeed...` directives (in
  `pagespeed.conf`, virtual hosts and `.htaccess`), the nginx
  `pagespeed ...` directives in the same `http`, `server`, `location` and
  `if` blocks, the filter names in `EnableFilters`, `DisableFilters` and
  query parameters, and the older option spellings such as
  `ModPagespeedImgInlineMaxBytes`. `.pagespeed.` resource URLs already in
  pages and CDN caches keep resolving; the module rebuilds them from the
  originals on first request. On Debian and Ubuntu,
  `apt-get install mod-pagespeed` replaces `mod-pagespeed-stable` or
  `mod-pagespeed-beta` in the same run and keeps an edited `pagespeed.conf`;
  on Enterprise Linux the move is `dnf swap mod-pagespeed-stable
  mod-pagespeed`. A `LoadModule` line that names `mod_pagespeed_ap24.so`
  still loads the module. The cache does not carry over: the module opens a
  new cache under `FileCachePath`, leaves the old files in place, and fills
  the new one as traffic arrives, so expect more origin fetches for a while.
  Exceptions:
  - Apache 2.2 is no longer supported; Apache 2.4 is.
  - nginx: the `nginx-module-pagespeed` package loads
    `ngx_pagespeed_module.so` itself and is built for the nginx version your
    distribution ships. Remove any `load_module` line for an older build.
  - nginx: `pagespeed FileCacheInodeLimit` and
    `pagespeed FileCacheCleanIntervalMs` are no longer accepted; remove them.
    Apache accepts both with a warning. The disk cache keeps itself within
    `FileCacheSizeKb`.
  - Retired filters and options load with a warning and have no effect:
    `local_storage_cache`, `mobilize`, `insert_ga`, `defer_iframe`,
    `div_structure`, `explicit_close_tags`, `flush_subresources`,
    `make_google_analytics_async`, `split_html`, `in_place_optimize_for_browser`,
    `AllowVaryOn`, `PrivateNotVaryForIE`, `UseExperimentalJsMinifier`,
    `AnalyticsID` and `UseAnalyticsJs`.
  - Images optimized at their original URLs are no longer converted per
    browser. WebP and AVIF variants are still served from the rewritten
    URLs.
  - nginx: `pagespeed` settings in a `location` block also apply inside its
    nested locations and `if` blocks.
  - Purging through the admin page needs a POST. The `PURGE` request method
    still works.
  - The Apache packages install the optimizer worker and point the module
    at it in `pagespeed_daemon.conf`. To keep the module's own in-place
    optimization, comment out the two directives in that file.
  - The defaults that changed in this release are listed above: the version
    in `X-Mod-Pagespeed` and `X-Page-Speed`, and the nginx optimization
    thread count. The migration pages on modpagespeed.com list every
    directive and filter in detail.

## Fixed

_Module (all ports unless named)_

- **`combine_javascript` no longer breaks scripts that declare top-level
  `const`, `let` or `class`.** Such scripts are now left uncombined.
  Reported in https://github.com/apache/incubator-pagespeed-mod/issues/1887.
- **`rewrite_css` keeps CSS custom properties exactly as written.** Names
  such as `--Test` and `--test` stay distinct and their values are no
  longer minified. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1971 and
  https://github.com/apache/incubator-pagespeed-mod/issues/2066.
- **The CSS parser recovers from a stray semicolon after the last rule**
  (`a{b:c};`); such sheets were served without optimization.
- **JavaScript and CSS minification keep licence comments.** Block
  comments that start with `/*!` or contain `@license` or `@preserve` are
  kept, in single-file and combined output. In stylesheets they are kept
  verbatim at the top of the minified file (after any `@charset` rule),
  also when stylesheets are combined or `@import` rules are flattened;
  ordinary comments are still removed. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1800 (see also
  https://github.com/apache/incubator-pagespeed-mod/issues/520).
- **JavaScript minification handles `for (let {a} of xs)` and
  `for (let [a] of xs)` loop headers.** Scripts and ES modules that
  destructure in such a header were reported as having a parse error and
  served unminified.
- **Image handlers and inline scripts no longer throw "pagespeed is not
  defined" when the support script is missing.** The `onload` and
  `onerror` handlers added by the critical-image beacon, lazy-load and
  delay-images filters, and the small inline scripts the lazy-load,
  delay-images, inline-image deduplication and deferred-iframe filters add
  to the page, check that the support script ran first, so a page where
  that script is blocked or stripped by another tool no longer logs a
  `ReferenceError`. An inlined image now needs to be slightly larger before
  it is deduplicated, because the restoring script is a little longer.
  Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1316 and
  https://github.com/apache/incubator-pagespeed-mod/issues/1977.
- **Inline scripts and styles are minified again under a
  Content-Security-Policy that uses nonces or `'unsafe-inline'`.** The
  module backs off only when the policy lists hash sources or does not
  allow inline blocks; the `nonce` attribute is kept as is.
- **Stylesheets and scripts with an `integrity` attribute are left as
  written.** `rewrite_css` minified such a stylesheet, so the browser
  refused it and the page rendered unstyled. They are also no longer moved
  to another host, inlined (which dropped the integrity check the page
  asked for), or turned from a `<style integrity>` block into a separate
  stylesheet link. Reported in
  https://github.com/apache/incubator-pagespeed-ngx/issues/1619.
- **Redirects no longer pick up repeated or unwanted PageSpeed query
  parameters.** They are added back to a same-site `Location` only when the
  target does not already carry them, and before any `#fragment`; a
  redirect that deliberately drops them is left as the origin wrote it. A
  `Location` whose query differs from the request only in parameter order,
  in `a` versus `a=` or in `+` versus `%20` counts as the same, and a
  parameter the `Location` already carries is recognised with either
  prefix (`ModPagespeed` or `PageSpeed`) and whatever the case of the
  option name. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1622
  and https://github.com/apache/incubator-pagespeed-mod/issues/1024.
- **Resource and admin responses carry each header once.** An
  `AddResourceHeader` for a header the origin already sent now replaces it
  instead of sending two values, and, on Apache, `X-Content-Type-Options:
  nosniff` is no longer repeated on admin and optimizer JSON responses or
  on in-place optimized responses. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1760 and
  https://github.com/apache/incubator-pagespeed-mod/issues/1988.
- **In-place optimization no longer floods the message history.**
  Per-request hit and miss lines are written at debug level on nginx and
  IIS. Reported in
  https://github.com/apache/incubator-pagespeed-ngx/issues/1720.
- **AVIF images are no longer optimized twice under two cache keys** when
  AVIF recompression is on and animated AVIF conversion is off.
- **The optimizer cache asks again for resources it served as stored
  originals.** A resource stored while the optimizer worker was stopped no
  longer waits for its stored copy to expire; a later request asks the
  worker again, at most once per URL every ten seconds. The new statistic
  `ipro_daemon_served_original_only` counts serves from an entry with no
  optimized variants. Image originals now carry the image-selection `Vary`
  header; see Upgrade notes.
- **HTML responses that are passed through unparsed because they exceed the
  learned parse-size limit now carry the same `Vary` tokens as rewritten
  pages**, and the response headers are no longer updated by one thread
  while another is still reading them.
- **The error for render-only directives no longer names a retired
  product**; it points at the optimizer worker.
- **nginx: a failed `nginx -s reload` no longer leaks memory or disturbs
  the running configuration.**
- **nginx: the native fetcher connects to IPv6 origins**; IPv4 addresses
  are preferred when a host has both.
- **nginx with `CycloneZeroCopyServe`: large cached responses over
  cleartext HTTP/2 no longer stall after the first 64 KB.**
- **Per-server statistics pages report the disk-cache counters**
  (`cyclone_cache_*` and `file_cache_*`) instead of 0 whenever
  per-virtual-host statistics are on, which is the nginx default. They read
  0 on a healthy server, so dashboards and alerts built on them showed a
  dead cache. The disk cache is shared by every server, so these counters
  show server-wide totals.
- **IIS accepts a UTF-8 byte order mark at the start of
  `pagespeed.config`.** The mark is skipped with a notice; a UTF-16 file is
  refused with a clear warning.
- **Remote configuration that starts with a UTF-8 byte order mark applies
  as if the mark were absent.** Its first directive used to be lost. A
  remote file saved as UTF-16 or UTF-32 is ignored with a warning that
  says so.
- **IIS: A/B experiments apply the visitor's arm to the HTML.** Visitors
  got an experiment cookie, but the page was rewritten without that arm's
  filters, so experiment results on IIS were not meaningful. The cookie is
  still written once. With a remote configuration source the arm is now
  also kept, so it appears in rewritten resource URLs and the experiment
  statistics count the request.
- **IIS applies the machine-wide `MessageBufferSize` and `UseNativeFetcher`
  to every site.** Set in the machine-wide `pagespeed.config`, they were
  picked up only by the first site in a worker process and could be lost
  after a configuration file was edited; the other sites used the built-in
  defaults.
- **Windows: the cache works when the cache directory path contains
  non-ASCII characters.**
- **nginx no longer logs a misleading truncated-response warning when in-place optimization skips a response early (for example for a content coding it does not record).**
- **The in-place recorder now recognises stacked content codings (such as gzip followed by brotli) as encoded content.**

_Admin console_

- **The console states what its numbers measure.** Savings headlines say
  they are measured in transfer bytes and include compression; warning
  counts say how far back the retained log reaches; chart axes, the Graphs
  page's default range and empty shares are fixed, and module and optimizer
  counters are labelled separately; the admin JSON reports the host name
  without a trailing `:0`.
- **The whole-server Rule packs page lists the packs each virtual host
  configures**, with their state, and shows those hosts' decision logs,
  instead of reporting that no rule pack is configured.
- **Layout and accessibility fixes.** The Histograms table scrolls inside
  its frame instead of widening the page, and the Histograms tables and
  the Configuration text are named, keyboard-focusable regions. On
  Statistics, the JavaScript and Memcached counter families are no longer
  listed twice; long counter lists start collapsed apart from the key
  counters, and a search opens the matching families. The Caches page
  prints sizes as MB and each path once, and notes that some counters are
  kept per web-server process, so they can differ from Statistics. Savings
  figures keep their unit on one line, and the Optimizer status version
  reads like the module's ("v2.6.0"). The keyboard shortcut help says
  where Refresh applies.

_Optimizer worker and its nginx module_

- **Early Hints (`103`) are sent over HTTP/2 and HTTP/3** when the nginx
  module is built against nginx 1.29.0 or newer, and for clean URLs without
  a file extension (such as `/about`) when the client asks for HTML.
- **HTTP/3 requests find the cached pages for their site.** They were
  looked up under an empty host name.
- **nginx: HTTP/1.1 requests over TLS are cached under `https`.** They
  were cached under `http`, so they shared entries with plain-HTTP
  requests for the same host and URL and did not share them with HTTP/2
  and HTTP/3 requests. Requests over TLS now use `https` whatever the
  protocol, and plain HTTP uses `http`; `pagespeed_trust_x_forwarded_proto`
  behaves as before. See Upgrade notes.
- **Critical CSS keeps the above-the-fold rules of minified `@supports(...)`
  blocks.**
- **JavaScript minification in the optimizer worker keeps licence
  comments** (`/*! ... */`, `@license`, `@preserve`), as the module's does,
  so the licence notices of bundled libraries survive.
- **The optimizer worker's JavaScript minifier handles `for (let {a} of
  xs)` and `for (let [a] of xs)` loop headers**, so ES modules that use
  them (such as some framework build output) are minified instead of
  served as they were with a parse-error warning.
- **WebP and PNG images with an EXIF orientation are optimized upright.**
  Only JPEG orientation was honoured, so photos taken with the camera turned
  came out sideways; converted and resized variants now display upright,
  and the width and height the optimizer adds match the upright image. A
  PNG with an orientation tag that would be optimized in its own format is
  served as the origin sent it.
- **The EXIF orientation reader for JPEG images tightens its bounds
  handling of malformed metadata.**
- **Images the optimizer leaves as they were carry an `ETag`** when the
  origin sends neither `ETag` nor `Last-Modified`, and answer a matching
  `If-None-Match` with `304 Not Modified`.
- **nginx: the cache volume is deleted and recreated only when it is
  damaged.** When another process, such as the optimizer worker, holds it,
  the module leaves it in place, logs the reason and serves without the
  cache until the next successful open.
- **Windows: a cache reset no longer fails when the web server module or
  the ASP.NET Core package is reading the cache at that moment.**
- **The C library's `ps_last_error_message()` includes the cache's own
  reason** when `ps_cache_open` fails. The C interface is unchanged.
- **Script-coverage analysis covers only scripts the analysis browser
  received**, so a script that could not be loaded no longer gets a
  coverage figure and a deferral recommendation.

_ASP.NET Core package_

- **The `ETag` on a response served from the cache is derived from the
  response body.** Two different bodies of the same length cached in the
  same second could share an `ETag`, so a client could keep stale content.
  Identical content keeps the same `ETag`, so conditional requests still
  get `304 Not Modified`.
- **The worker host logs when the optimizer worker it started exits on its
  own**: an error with the exit code, run time and the last lines of its
  error output for a non-zero exit, a warning for a clean exit.
- **The ASP.NET Core package's `/console/` admin UI reaches the optimizer
  worker from host-network containers**, where it could fail with a bad
  gateway error.

## Changed

- **Response headers report `on` instead of the product version by
  default.** See Upgrade notes.
- **nginx sizes its optimization threads from the machine.** Without
  `NumRewriteThreads` and `NumExpensiveRewriteThreads`, each nginx worker
  ran one thread in each of the two optimization pools, whatever the
  hardware. Each worker now gets half the CPU cores nginx may use
  (container CPU limits and CPU affinity included) divided by
  `worker_processes`, and at least one thread, as Apache already does with
  its child processes. A server with few workers on a many-core machine
  optimizes faster and uses more CPU while its cache warms;
  `worker_processes auto`, servers with as many workers as cores, and
  servers that set `worker_cpu_affinity` keep one thread per pool. The two
  directives still set the counts, and the startup line "PageSpeed
  optimization threads: ..." reports the worker count it divided by. IIS
  keeps its built-in size. See Upgrade notes.
- **`local_storage_cache` is retired; it is accepted and ignored with a
  warning.** It kept inlined CSS and images in the browser's local storage
  and tracked them in a cookie that could grow until the server refused
  requests with "400 request header too large". The filter name is still
  accepted in every configuration syntax, in `EnableFilters` and in query
  parameters. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1528,
  https://github.com/apache/incubator-pagespeed-mod/issues/1275 and
  https://github.com/apache/incubator-pagespeed-mod/issues/1880.
- **`inline_google_font_css` requests `display=swap`** when the loader URL
  sets no `display=`, so text stays visible while the web font loads. An
  explicit `display=` is kept. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1867.
- **`rewrite_images`: inlined images keep their `width` and `height`
  attributes**, so browsers can reserve layout space and avoid layout
  shift. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/2073 and
  https://github.com/apache/incubator-pagespeed-mod/issues/2068.
- **IIS honours `NumRewriteThreads` and `NumExpensiveRewriteThreads`.** They
  set the pool sizes of each site in each worker process, from the
  machine-wide `pagespeed.config` or the site's own file (the site's wins);
  `auto` or unset keeps the built-in size, and the startup log reports the
  sizes in use.
- **The admin console explains views the server has turned off** ("Not
  available on this console. The server administrator has turned this view
  off.") instead of showing an error, and stops asking for that view.
- **The admin console's Caches page labels its cache figures by what they
  measure**: the hits row now reads "Reads served (RAM + disk)", and the
  misses row, which always showed 0, is gone.
- **The optimizer worker warns when the deprecated `quality_cap_margin` is
  set**, in the configuration file or through a configuration update. The
  setting has no effect; use `no_quality_cap` to turn the quality cap off.
- **The nginx distribution packages and the sidecar module are built with
  full RELRO**, like the other packages.
- **The ASP.NET Core NuGet packages carry the repository URL and commit and
  embed Source Link**, so a debugger can step into the middleware source.
- **In-place optimization no longer records origin responses with a content
  coding the server cannot decode**, such as brotli, zstd or several
  codings stacked. Such URLs are served as the origin sends them until the
  origin negotiates gzip or no compression. See Upgrade notes.
- **Responses to authenticated requests, whether by an `Authorization` header or by the web server's own authentication, no longer get the short shared-cache lifetime used for in-place optimization.** The configured in-place lifetime is unchanged for other responses.
- **A request for a combined resource no longer fills the cache entry that
  page rewriting uses**, so the first page view after the cache is emptied
  performs its own combine.
- **Combined-resource URLs beyond the size limits the server itself
  generates are refused.** Pages never produce such URLs.
- **A URL fragment no longer counts when the file type of a rewritten
  resource is inferred from its URL.** This affects edge cases only.
- **nginx: with buffered proxying and a client slower than the origin, pending rewritten output is now flushed on the origin's next data pass or at its end** rather than as soon as the client can read, so output can wait while the origin pauses; completeness is unchanged, and unbuffered proxying and non-proxied HTML are unaffected.

## Added

- **Redis authentication, and Unix sockets for Redis and memcached.** The
  new `RedisPassword` option (with an optional `RedisUser` for Redis ACL
  users) makes the Apache, nginx and IIS modules authenticate after every
  connect and reconnect, so a Redis server that requires a password can be
  used as the external cache. The password is never logged and shows as
  `***` in configuration output. `RedisServer` and `MemcachedServers` also
  accept `unix:/path/to/socket` (not available on Windows).
- **`extend_cache_images` covers SVG images**, including SVG referenced from
  stylesheets: a content-hashed URL and a long cache lifetime, bytes and
  content type unchanged. SVG is still never inlined, resized or
  recompressed. Reported in
  https://github.com/apache/incubator-pagespeed-mod/issues/1221.
- **`ExposeVersionInHeaders`** (server-wide, default off) restores the
  product version in `X-Mod-Pagespeed` and `X-Page-Speed`.
- **IIS: `TreatProxiedRequestsAsLocal`** (site option, default off) restores
  the previous treatment of requests relayed by a reverse proxy on the same
  server.
- **Statistics:** `zerocopy_serve_stall_timeouts` (nginx) and
  `ipro_daemon_served_original_only`.

# mod_pagespeed 2.6.0 Release Notes

**Release date:** 2026-10-28
**Status:** Stable
**Packages:** `mod-pagespeed` (Apache), `nginx-module-pagespeed`, the IIS
installer and the cPanel package, with the matching `pagespeed-optimizer`;
the container images, the NuGet packages including the ASP.NET Core sidecar
packages (`WeAmp.PageSpeed.Sidecar`,
`WeAmp.PageSpeed.Sidecar.NativeAssets.Linux`) and the Helm chart's
application version carry the same version.

## Highlights

- **Security: two fixes for the nginx module and two for the Apache module.
  Update recommended.** See Security below.

- **The module picks up an optimizer service that starts after the web
  server, without a restart.** IIS and Apache check again every 30 seconds
  and turn in-place optimization back on once the optimizer answers. nginx
  checks again at most once every 30 seconds, and only while requests
  arrive. On IIS, an optimizer service the module cannot use is now
  reported in the Windows event log, and a worker process crash that could
  occur while rewriting HTML under load is fixed.

- **More accurate caching headers.** Rewritten HTML names in `Vary` the
  request headers its markup depends on, an optimized response whose
  content identity is unknown no longer carries an `ETag` that could confirm
  a stale copy, and conditional requests to the optimizer cache follow HTTP
  more closely. Sites that let a CDN or shared cache store rewritten HTML
  should read Upgrade notes.

- **nginx: `pagespeed` settings in a `location` now apply inside its nested
  locations and `if` blocks.** If you relied on a nested block escaping the
  enclosing location's settings, see Upgrade notes.

- **Statistics and ETags no longer make an optimizer outage look healthy.**
  Responses answered with the stored original are counted in a new
  `ipro_daemon_served_original` statistic and carry the origin's own ETag;
  `ipro_daemon_served` counts optimized responses only. If you monitor
  `ipro_daemon_served`, see Upgrade notes.

- **The `mobilize` and `insert_ga` filters are now no-ops that log a
  warning.** Existing configurations keep loading. See Deprecations.

- **Building from source: Bazel 8 with bzlmod, and no Java.** The build uses
  Bazel 8.8.1 with every dependency declared in `MODULE.bazel`; the Closure
  Compiler is gone, so Java is no longer needed. The experimental Envoy
  filter builds again, against Envoy 1.40.1. Packages and images need no
  action.

Affected ranges use package version numbers. Module and optimizer host
packages 1.16.0 to 1.19.0 shipped with product versions 2.1.0 to 2.4.0;
2.0.x versions were NuGet-only releases.

## Security

- nginx: fixed a denial-of-service issue in the admin endpoints. Affected:
  1.15.0 to 2.5.2. Update recommended.
- nginx: fixed a request-handling security issue. Affected: 1.5.27 to
  2.5.2. Update recommended.
- Apache: fixed an issue that could expose origin data to browsers in some
  proxy configurations (security fix). Affected: 1.4.26 to 2.5.2. Update
  recommended.
- Apache: fixed a memory-safety issue that could be triggered in some
  configurations (security fix). Affected: 1.3.25 to 2.5.2. Update
  recommended.

## Changed behaviour

- **IIS reports an optimizer service it cannot use in the Windows event
  log.** When a worker process starts with a configured optimizer service it
  cannot use (the service stopped, `DaemonSocketPath` or `DaemonVolumePath`
  missing, a missing or outdated client library, a package fault), it serves
  normally with in-place optimization off and now writes one event-log
  warning per configuration, whatever `UseEventLog` says. For a stopped
  service the entry says the module checks again every 30 seconds (an
  informational entry follows when the service is reattached); for the other
  causes it names both configured paths and says to correct the cause and
  recycle the application pool. Each entry names its own cause, and an unset
  path is shown as `(not set)`. Local requests also carry
  `X-Pagespeed-Init-Status: daemon-unavailable`, and responses carrying it
  are never cached. Apache and nginx already logged this in their error log.

- **nginx: `pagespeed` settings in a `location` block now also apply inside
  its nested locations and its `if` and `limit_except` blocks.** Before, such
  a nested block ran with the server-level settings only, so pages excluded
  with `pagespeed off` on the location, or narrowed with `pagespeed Allow`,
  `pagespeed Disallow`, filter or caching settings, could still be optimized.
  A nested block that sets no `pagespeed` directives of its own now inherits
  the enclosing location's settings, as other nginx modules' directives do.
  See Upgrade notes.

- **Rewritten HTML names the request headers that change it in `Vary`.**
  With image optimization on, the markup chosen for a page can differ by the
  browser's image-format support (`Accept`), its data-saver preference
  (`Save-Data`) and its device (`User-Agent`). Pages rewritten with such
  optimizations now carry `Vary` naming exactly the headers the configured
  filters depend on; the value depends only on your configuration, not on
  the request or on cache state. With the default settings HTML is still
  served as not cacheable by shared caches, so most sites see no change. If
  you let a CDN or shared cache store rewritten HTML, this lets a cache that
  honours Vary keep each variant separate. Update recommended for those
  sites; see Upgrade notes.

- **A client reload no longer bypasses the optimizer's cached copy of a
  resource unless you ask for it.** Before, a request with
  `Cache-Control: no-cache` or `Pragma: no-cache` was sent to the origin
  instead of being served from the optimizer's cache, while
  `Cache-Control: max-age=0` never was. Now all of these are served from the
  cache by default. The new option `DaemonServeHonorRequestFreshness` (per
  server or site, default off) turns the bypass back on for all three forms,
  in any letter case. Apache: `ModPagespeedDaemonServeHonorRequestFreshness
  on`; nginx: `pagespeed DaemonServeHonorRequestFreshness on;`; IIS:
  `pagespeed DaemonServeHonorRequestFreshness on`. Apache, nginx and IIS
  with the optimizer.

- **New option `PublicAdminAccess` for an intentionally public admin
  console.** Process scope, default off. When on, the module logs one
  informational line instead of the "intended for loopback" warning for
  admin handlers, and the console's Overview shows "This console is public
  by configuration" instead of "Admin console reachable from the network".
  Access control is unchanged. Apache: `ModPagespeedPublicAdminAccess on`;
  nginx: `pagespeed PublicAdminAccess on;` in the main context.

- **Statistics for responses served from the optimizer's stored original.**
  With the optimizer service stopped, recorded URLs were answered with the
  stored original while `ipro_daemon_served` kept climbing and the response
  carried the `W/"ps-` ETag that marks optimized output. `ipro_daemon_served`
  now counts optimized variants only; the new `ipro_daemon_served_original`
  counts responses answered with the stored original, and those carry the
  origin's own weak ETag. An origin that sent no ETag, or a malformed one,
  now yields a response with no ETag. Apache, nginx and IIS.

- **`prioritize_critical_images` sends `Vary: Save-Data` consistently.**
  With Save-Data image qualities in effect, HTML handled by this filter now
  carries `Vary: Save-Data` whenever the filter and critical-image reporting
  are enabled. Before, the header appeared only once browsers had reported
  critical images, so right after a cache purge a shared cache could key the
  page inconsistently.

- **Messages say "optimizer" instead of "daemon".** Module log and error
  messages (split cache volume, volume open, socket reachability, in-place
  serve lines, admin proxy errors) and the admin console's headings, alerts
  and help text now say "the optimizer" or "the optimizer worker".
  Directives (`DaemonSocketPath`, `DaemonVolumePath`, ...), statistics, the
  `/v1/daemon/*` endpoints and their error codes are unchanged. If you match
  log lines by text, check your patterns.

- **Package descriptions name the product mod_pagespeed.** `apt show` and
  `dnf info` describe `mod-pagespeed` and `nginx-module-pagespeed` as the
  mod_pagespeed web page optimization module for Apache httpd and for nginx.

- **The admin console no longer lists `inserted_ga_snippets`.** Only
  `insert_ga` could increase it, and that filter is now a no-op.

- **Building from source.**
  - The Bazel build uses Bazel 8.8.1 and is bzlmod only: every dependency is
    declared in `MODULE.bazel` with a committed `MODULE.bazel.lock`. The
    `WORKSPACE` files and `scripts/use-envoy-workspace.sh` are removed.
  - The Closure Compiler is no longer a build dependency; the client scripts
    are built with a pinned esbuild, so Java is not needed. The shipped
    scripts behave the same and keep their public names; the
    deferred-JavaScript script grew by about 8 KB uncompressed and 1 KB
    gzipped (from about 12 KB to about 20 KB uncompressed, and from about
    4.2 KB to about 5.2 KB gzipped).
  - The Envoy filter builds again, against Envoy 1.40.1:
    `bazel build --config=envoy-filter //pagespeed/envoy:envoy_pagespeed
    //pagespeed/envoy:pagespeed_filter.so`. It remains experimental and
    ships in no package.
  - `pagespeed_libraries.conf` now lives at
    `install/common/pagespeed_libraries.conf` in the source tree (the old
    `net/instaweb/genfiles/` tree is removed). The installed file and its
    location are unchanged; update any script or link that fetched it from
    the repository.
  - The Debian and RPM package build scripts now stop with an error when
    `pagespeed_libraries.conf` is missing, instead of producing a package
    without it.

## Fixed

- **IIS and Apache pick up an optimizer service that starts or restarts
  after the web server, without a restart.** A worker process that started
  while the service was not running kept in-place optimization off until
  the application pool was recycled or the server restarted. The module now
  checks again every 30 seconds and turns in-place optimization back on once
  the service answers, with one info line. A split cache volume and other
  configuration or package faults are still final until a restart. Affected:
  1.16.0 to 2.5.2.

- **nginx picks up an optimizer that starts after nginx, without a
  reload.** A worker process that started while the optimizer was not
  running kept in-place optimization off until nginx was reloaded or
  restarted. While requests arrive, each nginx worker process now checks
  for the optimizer again at most once every 30 seconds, off the request
  path, and turns in-place optimization back on once the optimizer answers,
  with one info line in the error log. A split cache volume and other
  configuration or package faults remain final until a restart. Affected:
  1.17.0 to 2.5.2.

- **A web server process can no longer attach to a cache file that another
  process is discarding.** When the module and the optimizer disagree on the
  cache layout (for example during an upgrade), a second process starting at
  the same moment could attach to the file being discarded and run without
  in-place optimization until it restarted. Opens of the optimizer's cache
  are now coordinated between the web server's processes. On Windows a small
  hidden lock file (`.pagespeed-module-open.lock`) appears in the
  optimizer's cache directory; it is expected and can be left in place.
  Affected: 1.16.0 to 2.5.2.

- **A changed optimized resource is no longer answered `304 Not Modified`
  when its origin sends neither `ETag` nor `Last-Modified`.** Its validator
  was derived from the response length alone, so a new version of the same
  optimized length could be confirmed as unchanged and the browser kept the
  old script, stylesheet, image or page. Such a response now carries no
  `ETag` when its content identity is unknown. Apache, nginx and IIS with the
  optimizer. Update recommended; no configuration change and no cache purge
  required. See Upgrade notes. Affected: 1.16.0 to 2.5.2.

- **Conditional requests to resources served from the optimizer cache
  follow HTTP more closely.** If a request carries both `If-None-Match` and
  `If-Modified-Since`, only the entity tag is used, as HTTP requires; before,
  a resource that had changed but kept an older modification date could be
  answered `304 Not Modified` and the client kept the outdated copy. Entity
  tags that contain a comma are recognized, so such a resource is
  revalidated with a `304` instead of being sent in full, and
  `If-None-Match: *` is answered with `304 Not Modified`. A stored original
  that is re-recorded while it is being served now goes out with the
  headers of the copy actually sent. Apache, nginx and IIS with the
  optimizer. Update recommended. Affected: 1.16.0 to 2.5.2.

- **Optimizer cache entries are now kept apart per site.** The optimizer
  cache key now includes the site's port. See Upgrade notes. Affected: 1.16.0
  to 2.5.2.

- **A failed read of a stored original no longer lets an optimized variant
  through without the origin's headers** (for example
  `Access-Control-Allow-Origin` or `Vary: Accept`); such a request now goes
  to the origin, like a cache miss. Apache, nginx and IIS with the
  optimizer. Affected: 1.16.0 to 2.5.2.

- **Resources whose origin states its lifetime only with `Expires` are
  served with that lifetime**, not the optimizer's type default (300 seconds
  for CSS and JavaScript, 3600 seconds for images). An `Expires` already in
  the past is treated as not freshly cacheable. Apache, nginx and IIS with
  the optimizer. Affected: 1.16.0 to 2.5.2.

- **Lower request latency on Apache and IIS with the optimizer.** Requests
  no longer wait on one another to reach the optimizer cache. While the
  cache is being opened, for example right after a full cache purge, other
  requests are answered by the origin instead of waiting. Affected: 1.16.0
  to 2.5.2.

- **Apache: caching headers on rewritten HTML and static resources.**
  `Cache-Control` and `Expires` set by php-fpm, CGI or `Header always set`
  are now handled like any other origin header: rewritten HTML no longer
  carries the origin's `Cache-Control` (with a `max-age` or `s-maxage` a
  shared cache could honour) next to the module's `max-age=0, no-cache`, and
  in-place `s-maxage` on a static resource is merged into a single
  `Cache-Control` header instead of a second one. mod_php setups never
  had this problem. Affected: 0.9.13 to 2.5.2.

- **Apache with the optimizer: stylesheets and scripts compressed by
  mod_deflate or mod_brotli are now recorded and optimized.** Before, such
  responses were refused as content-encoded, so browser traffic never fed
  the optimizer. The compressor still compresses the response on the way
  out. Affected: 1.16.0 to 2.5.2.

- **Apache: smaller correctness fixes.**
  - The module's own 404 responses (unknown `.pagespeed.` resources, missing
    static assets) now use the site's `ErrorDocument` instead of Apache's
    built-in error page. The `resource_404_count` and `slurp_404_count`
    statistics are still counted. Affected: 0.9.1 to 2.5.2.
  - A proxy request that fails `ModPagespeedProxyAuth` is now rejected with
    403. Affected: 1.10.33 to 2.5.2.
  - `<Files>` and `<FilesMatch>` sections now apply to `.pagespeed.` URLs.
    Affected: 1.1.23 to 2.5.2.
  - Memory use on long-lived connections no longer grows over time.
    Affected: 0.10.22 to 2.5.2.
  - A deprecated filter enabled in `.htaccess` logs its warning once instead
    of on every request. Affected: 1.15.0 (from revision r20) to
    2.5.2.

- **IIS: a worker process crash or corrupted response that could occur
  while rewriting HTML under load is fixed.** Affected: 1.15.0 to 2.5.2.
  Update recommended.

- **IIS: rewritten HTML keeps the origin's `no-store` and `no-transform`, and
  `ModifyCachingHeaders off` is honoured for HTML**, as on Apache and nginx.
  Before, pages marked never-store could land in browser disk and
  back/forward caches, and HTML that did not go through the classic in-place
  lookup lost `Expires` and `Last-Modified` despite
  `ModifyCachingHeaders off`. Affected: 1.15.0 to 2.5.2.

- **IIS: the entity tag travels under its standard `ETag` name.** It was
  sent as `E-Tag`, so clients did not get a usable validator, and rewritten
  HTML kept the origin's `ETag` for a body it no longer describes. A `HEAD`
  request for a resource not in the in-place cache is no longer counted and
  logged as a failed recording. Affected: 1.15.0 to 2.5.2.

- **IIS: the module can reach an optimizer worker that runs under another
  account**, for example with the module in an application pool identity
  and the worker under a service account. Before, every request that needed
  the optimizer reported `X-Pagespeed-Init-Status: daemon-unavailable`.
  Affected: 1.17.0 to 2.5.2.

- **IIS: no worker process failure when a site whose module startup failed
  is recycled or its configuration is fixed** (for example after a missing
  or unwritable `FileCachePath`); such failures counted towards rapid-fail
  protection. Editing `pagespeed.config` while the site is serving traffic
  no longer risks a stalled or failed worker process: the previous
  configuration is retired in the background once its last request has
  finished. Affected: 1.15.0 to 2.5.2.

- **Windows: a full cache purge takes effect while IIS or an ASP.NET Core
  application is serving.** Before, a full purge (`POST /v1/cache/purge`
  with `"scope": "all"`) could report success without removing anything
  while the web server had the cache open. The module and the
  `WeAmp.PageSpeed` package (the ASP.NET Core middleware) now open the cache
  volume so that a full purge can replace it while open, as on Linux; the
  web server picks up the empty cache within about a second. If an
  application with an older module or an older `WeAmp.PageSpeed` package
  still holds the volume, the purge reports that the cache volume could not
  be removed instead of success; the cache keeps serving and its generation
  is not advanced. A failed full purge also no longer risks stopping the
  optimizer. Other platforms are unchanged. Affected: 1.17.0 to 2.5.2.

- **IIS: requests no longer stall for one second when another module raises
  a custom notification.** Affected: 1.15.0 to 2.5.2.

- **IIS: native memory no longer grows with every response recorded for
  in-place optimization.** Affected: 1.15.0 to 2.5.2.

- **nginx: in-place optimization without the optimizer service no longer
  slows other clients.** Newly seen resources are stored from a
  background thread, so recording a cache miss no longer adds latency for
  other clients on the same worker. Under heavy load a recording may be
  skipped (counted in `ipro_classic_record_dropped`); the resource is
  recorded on a later request. Affected: 1.7.30 to 2.5.2.

- **nginx: a remote configuration refresh no longer pauses the worker when
  the native fetcher is in use.** With `RemoteConfigurationUrl` and
  `UseNativeFetcher on` and the default file cache, requests during a
  refresh use the local configuration and later requests the refreshed
  copy. With an external cache (memcached or redis) the module still waits
  up to `RemoteConfigurationTimeoutMs` and warns about the combination at
  startup; with the default fetcher a refresh can still delay requests by up
  to the timeout. Affected: 1.10.33 to 2.5.2.

- **nginx: `nginx -t` no longer creates the file cache's volume files.** A
  configuration test only validates the configuration, so it no longer takes
  a minute on a slow disk. Normal startup still creates and checks the
  volumes. Affected: 1.15.0 to 2.5.2.

- **nginx: admin and request-path fixes.** A request whose scripted option
  value (`ProcessScriptVariables on`) is invalid is served without
  optimization instead of having its connection closed, and the
  message-history endpoint answers its refusals with 405 or 429 instead of
  200. Affected: 1.9.32 to 2.5.2.

- **nginx: reload and shutdown fixes.** Reloading with
  `master_process off` no longer crashes (the reload is refused with an
  error and pagespeed stays off until nginx is restarted), a worker exiting
  with work outstanding no longer crashes, and the Web Bot Auth key file is
  rechecked at most every 5 seconds instead of on every signed request.
  Affected: 1.5.27 to 2.5.2.

- **`resize_rendered_image_dimensions` uses the largest size of an image that
  appears more than once on a page, as documented.** Before, the first
  appearance's size was used, so a larger appearance could get a smaller
  image that the browser scaled up. Affected: 1.9.32 to 2.5.2.

## Action required when upgrading

- **nginx: check nested `location`, `if` and `limit_except` blocks.** A
  nested block that sets no `pagespeed` directives now inherits the
  enclosing location's settings. If you relied on a nested block escaping
  them (for example to keep optimization on below a location with
  `pagespeed off`), set the directives in the nested block itself.

- **CDN or shared cache in front of rewritten HTML: expect fewer HTML hits
  on caches that key on the full `User-Agent`.** Rewritten HTML now carries
  `Vary: Accept, Save-Data, User-Agent` (with the default `CoreFilters`), or
  the subset your filters depend on. To keep HTML hit rates high, use
  `ImagePreserveURLs on` with the optimizer worker installed so images are
  selected at their own URLs, or normalize these headers at the cache as
  described in the deployment guide. Sites whose HTML is not stored by a
  shared cache, the default, see no change.

- **Client reloads and the optimizer cache.** A browser reload
  (`Cache-Control: no-cache`, `max-age=0` or `Pragma: no-cache`) is now
  answered from the optimizer's cache. Set
  `DaemonServeHonorRequestFreshness on` if you want those requests to go to
  the origin.

- **ETags after the upgrade.** Clients may download some optimized
  resources once more, because their validators change; resources whose
  origin sends no validator are revalidated with a full response until the
  optimizer has processed them again. No configuration change and no cache
  purge are needed.

- **One host name on several ports: purge the optimizer cache once.** If you
  serve one host name on several ports (for example `http://example.com/`
  and `http://example.com:8080/`), purge the optimizer cache once after
  upgrading, because existing entries may already be mixed between the
  sites.

- **nginx and an optimizer that starts after nginx.** No reload is needed
  any more: each nginx worker process checks again at most once every 30
  seconds while requests arrive and turns in-place optimization back on by
  itself, logging one info line. A split cache volume or other
  configuration fault still needs a restart.

- **Apache: `ErrorDocument 404` now applies to the module's own 404s.** If a
  site has an `ErrorDocument 404`, requests for unknown `.pagespeed.`
  resources and missing static assets now receive that page.

- **Windows: a lock file in the cache directory.** A small hidden
  `.pagespeed-module-open.lock` file appears in the optimizer's cache
  directory; leave it in place.

- **Monitoring `ipro_daemon_served`.** After the upgrade this statistic
  counts optimized responses only. Add `ipro_daemon_served_original` to
  dashboards or alerts that used it as a health signal; a rising
  `ipro_daemon_served_original` with a flat `ipro_daemon_served` means the
  optimizer is not producing variants.

- **Remove `mobilize`, `insert_ga`, `LogMobilizationSamples`, `AnalyticsID`
  and `UseAnalyticsJs` from your configuration** to silence the new
  warnings, and the `ga=` component from experiment specs. If you relied on
  `insert_ga` for analytics, add your own analytics snippet.

- **Log matching.** Module messages now say "optimizer" where they said
  "daemon"; update log filters or alerts that match the old text.

- **Shared caches and Save-Data.** Pages handled by
  `prioritize_critical_images` with Save-Data qualities now always carry
  `Vary: Save-Data`, so a shared cache keeps a copy per Save-Data value.

- **Building from source:** install Bazel 8.8.1 (or use bazelisk with the
  repository's `.bazelversion`); scripts that called
  `scripts/use-envoy-workspace.sh` or relied on `WORKSPACE` need updating.
  Java is no longer required. If you fetch `pagespeed_libraries.conf` from
  the repository, use `install/common/pagespeed_libraries.conf`.

## Deprecations

- **`mobilize` is a no-op.** It had no rewriting behaviour of its own. It can
  still be named and now logs a warning that it has no effect;
  `LogMobilizationSamples` is accepted and ignored with a warning. Enabling
  `mobilize` no longer adds a `head` element to pages without one, and no
  longer makes the server look up a per-origin property cache page per
  request.
- **`insert_ga` is a no-op.** It injected a Universal Analytics tracker, and
  Universal Analytics was discontinued in July 2023. It can still be named
  and now logs a warning; `AnalyticsID`, `UseAnalyticsJs` and the `ga=`
  component of an experiment spec are accepted and ignored with a warning.

---

## pagespeed-optimizer

The optimizer worker, the container images and the `WeAmp.PageSpeed` NuGet
package.

### Added

- **Software bill of materials, VEX and signed checksums.** Releases of the
  host packages include an SPDX 2.3 software bill of materials
  (`pagespeed-optimizer-<version>.spdx.json`) and an OpenVEX file
  (`pagespeed-optimizer-<version>.vex.json`) listing known vulnerabilities
  in bundled components that do not affect these packages, with the reason
  for each; both are listed in `SHA256SUMS`. Each package has a build
  provenance attestation and an SBOM attestation in the public Sigstore
  transparency log, and `SHA256SUMS` has a Sigstore signature
  (`SHA256SUMS.sigstore.json`) next to the existing PGP signature. The
  existing `gpg` and `sha256sum` check works as before; RELEASING.md lists
  the `gh attestation verify` and `cosign verify-blob` commands.

### Changed

- **More browsers get WebP and AVIF.** When a WebP or AVIF image comes out
  larger than the optimized image in the original format, the optimizer now
  tries up to two smaller WebP encodes, or one AVIF encode, at the same
  visual quality target before falling back to the original format; a
  browser is not sent a larger image than the original-format one. This
  applies
  when an image is optimized afresh, not to an image whose original-format
  copy is already cached, until that copy expires or is purged. `/v1/stats`
  and the Prometheus metrics report `image_size_refused` and
  `image_budget_rescued`.

- **The worker's log lines and `--version` output, and the nginx module's
  load notice, name the product mod_pagespeed.** The version number and
  build commit are unchanged.

### Fixed

- **ETags on optimized responses.** An optimized script, stylesheet, image
  or page whose origin sends neither `ETag` nor `Last-Modified` could be
  answered `304 Not Modified` after it changed, when the new optimized
  version had the same size. Optimized responses now carry a validator
  derived from the source content, and none when no content identity is
  available, so a stale copy is no longer confirmed as unchanged. Pages,
  stylesheets and scripts the optimizer leaves unchanged carry an `ETag`
  again and answer a matching `If-None-Match` with `304 Not Modified`. With
  the nginx module, a
  response revalidated with the origin now carries the same `ETag` as a
  cache hit for the same bytes, so the browser gets a `304` instead of a
  full response. Update recommended; see Upgrade notes. Affected: 2.0.0 to
  2.5.2.

- **nginx: a compressed optimized response served right after a 304
  revalidation keeps its `Content-Encoding`.** Before, a gzip or Brotli
  response marked `X-PageSpeed: REVALIDATED` could be sent without the
  header, so clients received compressed bytes labelled as plain content.

- **Proactive image variants: desktop and tablet browsers get the optimized
  image again.** With the nginx module and
  `PAGESPEED_PROACTIVE_IMAGE_VARIANTS=true` or `--proactive-image-variants`,
  since 2.5.1 desktop browsers could be served the original image in its
  original format for images up to 768 pixels wide, and tablet browsers
  that accept only JPEG for images up to 480 pixels wide. An affected image
  is rebuilt the next time a desktop browser requests it; no purge is
  needed. Affected: 2.5.1 to 2.5.2, only with proactive image variants
  enabled (off by default).

- **When an origin starts sending `Vary: Accept` for a URL, the optimized
  copies stored before the change are dropped at the next origin refresh**
  instead of being served until a purge. Affected: 2.1.0 to 2.5.2.

- **The default worker thread count follows the container's CPU limit.** It
  is now the smallest of the CPUs the worker may run on and the container's
  CPU limit (`docker run --cpus`, a Kubernetes CPU limit), between 2 and
  128; an explicit `--num-threads` still wins. Affected: 2.0.0 to 2.5.2.

- **Recovery of a cache volume that failed to open removes the damaged
  volume files.** Before, it removed nothing, and the site ran without
  optimization on every restart until the file was removed by hand. For a
  permission, symlink or I/O error, or a volume another running process
  still holds, nothing is deleted: the reason is logged and the worker
  starts in degraded mode.

- **Windows: a full cache purge replaces the cache volume while a 2.6.0 web
  server module or `WeAmp.PageSpeed` package has it open.** See "Windows: a
  full cache purge takes effect while IIS or an ASP.NET Core application is
  serving" under mod_pagespeed, Fixed. Affected: 2.0.0 to 2.5.2.

- **Windows: the client library and the ASP.NET Core middleware can notify
  an optimizer worker that runs under another account**, for example an IIS
  application pool identity with the worker under a service account. Before,
  the connection failed with access denied. Affected: 2.2.0 to 2.5.2.

- **Configuration updates through `PATCH /v1/config` no longer pause the
  worker while the settings are saved to disk.** The update still returns
  once the change is saved; if saving fails, for example because the disk is
  full, the response carries a warning and the change stays in force until
  the next restart. Affected: 2.0.0 to 2.5.2.

- **A crashed browser renderer during a screenshot or waterfall capture is
  reported as 502 Bad Gateway** (`BAD_GATEWAY`) with a message naming the
  crashed target; 504 is kept for captures that really time out.

- **Smaller fixes.**
  - With gzip (or brotli) compression turned off, the optimizer no longer
    recompresses and rewrites the stored copy of an image type it cannot
    optimize after a restart.
  - Request headers the nginx module adds for conditional revalidation are
    handled like every other request header. Affected: 2.0.0 to 2.5.2.
  - The `--help` text says `--agent-optimize-llms-txt` requires
    `--agent-optimize`.
  - C API: `ps_notify_worker` reports an invalid-argument error for a
    notification it cannot serialize, including a scheme other than `http`
    or `https`, instead of success; the nginx module does not use this entry
    point.

### Upgrade notes

- **ETags change once.** Clients may download some optimized resources once
  more after the upgrade; resources without any validator are revalidated
  with a full response until the optimizer has processed them again. No
  purge is needed.
- **Worker threads in containers with a CPU limit.** The default thread
  count may now be lower; set `--num-threads` to keep the previous size.
- **Windows full purge.** The 2.6.0 web server modules and `WeAmp.PageSpeed`
  package let a full purge replace the cache volume while the application
  that uses them has it open. If a full purge reports that the cache volume
  could not be removed, an application with an older module or an older
  `WeAmp.PageSpeed` package holds it: update that application, then purge
  again.

---

## ASP.NET Core sidecar (`WeAmp.PageSpeed.Sidecar`, `WeAmp.PageSpeed.Sidecar.NativeAssets.Linux`)

The sidecar NuGet packages are published with this release.

- **The sidecar packages now carry the product version.**
- **Changed: user-visible strings name the product mod_pagespeed.** The
  NuGet description, the options validator's error for use off Linux and the
  build warning for an unsupported runtime identifier say mod_pagespeed
  instead of "ModPageSpeed 2.0".
- **Fixed: optimized requests keep the client's scheme behind a TLS
  terminator (Inverse mode).** An inbound `X-Forwarded-Proto` is passed
  through on a plain-HTTP connection and the request's own scheme is used
  when it is absent; on HTTPS the real scheme always wins. This ends the
  redirect loop with `UseHttpsRedirection()` and `http` absolute URLs
  (canonical links, OAuth redirect URIs, `Location` headers) on optimized
  requests. Affected: 1.15.0 to 1.17.0.
- **Fixed: `ExcludePaths` means one thing.** Every entry is a path prefix
  (`/api/`) or a glob (`/admin/*`, `*.json`; `*` matches any sequence, `?`
  any single character), and the middleware and the generated nginx
  configuration exclude exactly the same paths. Before, `*.json` produced an
  invalid nginx configuration, `/admin/*` also excluded unrelated paths such
  as `/docs/administration`, and the documented `^/api/` never matched in
  the middleware. Affected: 1.15.0 to 1.17.0.
- **Fixed: a stuck `nginx -t` validation is killed and reported** with the
  elapsed time and the output captured so far, instead of a bare
  cancellation error and a leftover process. New option
  `PageSpeed:Sidecar:ConfigValidationTimeoutMs` (default 60 seconds, was a
  fixed 15 seconds); non-positive values are rejected at startup. The
  validation also no longer creates cache volume files, so it finishes
  faster on a slow disk. Affected: 1.15.0 to 1.17.0.
- **Fixed: a restart that misses its startup deadline is stopped and
  retried, and shutdown stops a restarting sidecar.** Before, such a restart
  could leave the sidecar in "restarting" for the life of the app: requests
  bypassed optimization, health checks reported degraded and shutdown
  skipped the graceful stop. Each retry counts toward the restart-attempt
  limit, so a host whose restarts are always slow ends in the failed state
  instead of a silent bypass. Affected: 1.15.0 to 1.17.0.
- **Fixed: housekeeping.** Invalid timing options fail at startup, a failed
  sidecar stops repeating its error, health probes are more reliable, and
  the per-start socket temp directory is removed on shutdown. Affected: 1.15.0
  to 1.17.0.

### Sidecar upgrade notes

- **Action required: check your `ExcludePaths` entries before upgrading.**
  Regular-expression entries such as `^/api/`, which the option was
  documented to accept, now fail at startup with a message naming the
  accepted syntax. Rewrite them as prefixes or globs. A regular expression
  built only from allowed characters is read as a glob, so `/api/.*` must
  become `/api/`; a startup warning flags entries containing `.*` or `.+`.
- **Check the timing options.** `PageSpeed:Sidecar:HealthCheckIntervalMs`,
  `HealthCheckTimeoutMs` and `ShutdownTimeoutMs` must be positive and at
  most ten minutes, or the app fails at startup.
- **Slow hosts: raise `StartupTimeoutMs`** if sidecar restarts regularly
  miss their startup deadline; such restarts now end in the failed state
  instead of bypassing optimization silently.
- **`nginx -t` validation timeout** is configurable through
  `PageSpeed:Sidecar:ConfigValidationTimeoutMs` (default 60 seconds); the new
  default only changes behaviour on hosts too loaded to finish validation.

---

# mod_pagespeed 2.5.2 Release Notes

**Release date:** 2026-10-22
**Status:** Stable
**Packages:** `mod-pagespeed` (Apache), `nginx-module-pagespeed`, the IIS
installer and the cPanel package, all 2.5.2, with `pagespeed-optimizer`
2.5.2; the container images, the NuGet packages and the Helm chart's
application version (chart 0.3.11) are 2.5.2 as well. No ASP.NET Core
sidecar package (`WeAmp.PageSpeed.Sidecar`,
`WeAmp.PageSpeed.Sidecar.NativeAssets.Linux`) is published with this
release; 1.17.0 remains the latest.

Corrected after release (2026-10-22): the sidecar NuGet packages and the
scope of the nginx 1.30.6 update.

## Highlights

- **Security: the nginx we bundle is updated to 1.30.6, which fixes two
  memory-safety issues in nginx (CVE-2026-15176, CVE-2026-93479).** This
  covers the container images and the sidecar native pair; the portable
  `ngx_pagespeed` module tarballs are built against nginx 1.30.6. **Update
  recommended.** The per-distribution `nginx-module-pagespeed` packages
  build against the distribution's own nginx, which the distribution's
  security updates cover.

- **Security: `pagespeed-optimizer` 2.5.2 updates its bundled libpng to
  1.6.58, which fixes memory-safety issues in PNG decoding, one of them
  reachable on arm64 when an origin PNG with a palette is optimized
  (CVE-2026-33636, CVE-2026-33416, CVE-2026-34757).** The packages pair with
  it. **Update recommended.**

- **Behind a shared cache or CDN, images chosen by the optimizer daemon now
  carry the full `Vary` list.** An image served at its original URL is chosen
  by the device class and Save-Data as well as by `Accept`; the response now
  names `Vary: Accept, Save-Data, User-Agent, Sec-CH-DPR` on Apache, nginx
  and IIS, so a shared cache no longer hands one device's image to another.
  A cache that ignores `Vary` by default (Cloudflare, Amazon CloudFront) still
  needs to be configured to key on the device class, `Accept` and
  `Save-Data`, or to skip these images; the changelog links the guidance.
  **Update recommended for sites behind a shared cache or CDN.**

- **nginx packages install the admin-page restriction as a config file,**
  `/etc/nginx/snippets/pagespeed_admin_localhost.conf`. Include it in each
  `server {}` block that serves the admin pages.

- **The ASP.NET Core sidecar packages will be versioned with mod_pagespeed.**
  2.5.2 releases the native pair they will carry, tested with live nginx
  tests, as module release assets. The sidecar NuGet packages follow in a
  later release; until then 1.17.0 remains the latest sidecar package.

- **IIS: a rebuilt installer of the same version now upgrades the installed
  one** instead of installing beside it, keeping `pagespeed.config` and the
  optimizer service's settings.

- Also: a timed-out read from the optimizer worker is reported as a timeout
  rather than a dropped connection; the sidecar's supported hosts are
  documented (Debian 11 and 12, Ubuntu 20.04 to 24.04); and the shipped
  `pagespeed.conf` comment on in-place optimization and `Vary` is corrected.

## Action required when upgrading

- Changed (nginx admin pages): the new snippet is not included anywhere on
  its own. Add `include /etc/nginx/snippets/pagespeed_admin_localhost.conf;`
  where you want the restriction, and remove the `include` lines before
  purging or removing the package.

- Purge the cache once after upgrading the module and `pagespeed-optimizer`
  together: in the console use purge everything, or send
  `POST /v1/cache/purge` with `{"scope": "all"}` to the management API. Image
  variants stored by 2.5.0 are otherwise served until they are refreshed, and
  the optimizer rebuilds them as images are requested again. The cache format
  is the one 2.5.0 introduced, so nothing else is cleared and no other
  configuration changes. Behind a shared cache or CDN, also purge the images
  it holds once, since copies cached before the upgrade still carry
  `Vary: Accept` alone.

---

# mod_pagespeed 2.5.0 Release Notes

**Release date:** 2026-10-19
**Status:** Stable
**Packages:** `mod-pagespeed` (Apache), `nginx-module-pagespeed`, the IIS
installer and the cPanel package, all 2.5.0, with `pagespeed-optimizer`
2.5.0; the container images, the NuGet packages and the Helm chart's
application version are 2.5.0 as well.

## Highlights

- **mod_pagespeed 2.5.0 is a security update for the module and the
  optimizer worker, released together and installed as a matching pair.
  Update recommended.** It fixes several classes of security defects:
  crafted images, scripts, stylesheets or cache contents could make a worker
  process exit, consume unbounded memory or read memory out of bounds;
  certain GIF images could expose process memory in optimized output;
  damaged or stale disk-cache contents could be served; the nginx module
  could cache a truncated origin response as complete; some origin
  responses could be cached longer than the origin allowed, including
  private ones; a server log could contain information that lets someone
  with log access construct valid signed resource URLs; and the IIS module
  could abort or crash on certain requests, configuration values or large
  responses. Memory-safety defects under concurrent load, in Windows shared
  memory and in the ASP.NET Core sidecar are fixed as well. Affected: the
  module in releases up to and including 1.19.0 (product 2.4.0); the
  crafted-image and JavaScript-parsing items also affect the optimizer worker
  and the `WeAmp.PageSpeed.NativeAssets.*` packages up to and including 2.4.0,
  and each changelog entry says which products it covers.

- **One version number from this release on.** The packages go from 1.19.0
  to 2.5.0 and the product from 2.4.0 to 2.5.0, so the version apt, dnf,
  the container registry and NuGet show is the product version.
  2.5.0 relabels the version. The packages, the `X-Mod-Pagespeed` and
  `X-Page-Speed` header value and the module and optimizer tags move from
  1.19.0 to 2.5.0 in one step; until now a 2.N release carried package
  version 1.(N+15). If you pin packages to `1.*` (apt pins or preferences,
  dnf versionlock, Helm image tags, NuGet version ranges) or match the
  header on `1.`, update the pin or the pattern before you upgrade. The
  on-disk cache format changed generation, so the cache starts cold once
  after the upgrade. The ABI and the configuration are unchanged: your
  configuration carries over as it is.

- **The disk cache starts empty once after the upgrade.** The cache library
  moves to a new on-disk format. On the first start after the upgrade each
  process opens a new cache file, so expect a one-time rise in origin
  fetches and optimization work, and prefer an off-peak window. The previous
  cache file stays on disk until you delete it; during a rolling restart the
  old and new versions use separate files, so disk use temporarily doubles
  and the hit rate stays low until every process runs the new version.
  Rolling back finds the previous file intact.

- **Moving from Google's archived mod_pagespeed package now works in one
  step:** `apt-get install mod-pagespeed` on Debian and Ubuntu, `dnf swap
  mod-pagespeed-stable mod-pagespeed` on Enterprise Linux. A kept Google
  configuration that loads `mod_pagespeed_ap24.so` keeps working.

- **nginx (container images and Helm chart):** responses that carry static
  policy and resource headers (HTTP Strict Transport Security, the frame and
  XSS protection headers, the reporting policy headers, `Link`, static CORS
  headers, `Content-Language`, `Content-Disposition`, `Alt-Svc`, `Allow`,
  `X-Powered-By`, `X-Robots-Tag`) are now cached and replayed on cache hits.
  A `Link` header that carries a nonce is never cached.

- **ASP.NET Core (`WeAmp.PageSpeed.AspNetCore`):** the web console and the
  worker API proxy are reachable without authentication unless you configure
  otherwise. Set `PageSpeed:Console:Enabled` to `false` in production, or
  put your own authentication in front of the console and the `/v1/` paths
  it proxies; the production guidance in the documentation has the details.

- Also: `s-maxage` is honoured for shared-cache freshness (it can only
  shorten the lifetime set by `max-age` or `Expires`, and `s-maxage=0` keeps
  a response out of the cache); the EL8 and EL10 Apache packages now require
  the matching optimizer package and ship the worker configuration and
  SELinux policy; disk-cache writes skipped under momentary contention no
  longer count as cache failures; and many smaller fixes listed in the
  changelogs.

## Action required when upgrading

- Changed (all servers): the optimizer worker's cache directory moves from
  `/var/cache/pagespeed-optimizer/v2` to `/var/cache/pagespeed-optimizer/v3`
  and the packaged configuration follows. If you set
  `ModPagespeedDaemonVolumePath` (Apache) or `pagespeed DaemonVolumePath`
  (nginx) yourself, change `v2` to `v3` before you restart. A module and
  worker that disagree refuse to attach and say so in the log, and in-place
  optimization stays off until they agree. Upgrade the module and the worker
  together, as the packages require.

- Changed (version pins): see "One version number" above. Nothing else in
  the configuration changes.

- Changed (ASP.NET Core sidecar, `WeAmp.PageSpeed.Sidecar`): the sidecar
  information endpoint requires authorization by default; an app without
  authentication passes `requireAuthorization: false` to `MapPageSpeedInfo`.
  With `UseForwardedHeaders()` before `UsePageSpeed()`, raw-origin requests
  are rejected with 421; call `UsePageSpeed()` first (the fixes are in this
  source release; an updated `WeAmp.PageSpeed.Sidecar` package follows
  separately, as 2.5.1 on the product version, with the bundled nginx
  1.30.6).

---

# mod_pagespeed 2.4.0 Release Notes

**Release date:** 2026-10-14
**Status:** Stable
**Packages:** module `mod-pagespeed` 1.19.0-r1 + `pagespeed-optimizer` 1.19.0 (the source tree is versioned 2.4.0; the signed packages carry the 1.19.0 pairing).

## Highlights

- **mod_pagespeed 2.4.0 (packages 1.19.0) lets a server run several rule
  packs and is a security and reliability update for the module and the
  optimizer worker, released together and installed as a matching pair.** In
  the signed apt and yum repositories both parts carry the package version
  1.19.0; 2.4.0 is the version of the container images and the NuGet
  packages and the application version of the Helm chart (chart 0.3.8). In
  the nginx module in the container images and Helm chart, cache hits now
  carry the origin's security and CORS headers, including
  `Content-Security-Policy`. That module also stops stale serves of
  responses the origin marked `must-revalidate`, `proxy-revalidate` or
  `s-maxage`, and serves the full stored response, not a bare `304`, to a
  client that sent no conditional request after the origin confirms a stale
  copy. The ASP.NET Core middleware now builds its ETag from the origin's
  content. If you use rule packs, run the nginx module from the container
  images or Helm chart, or use the ASP.NET Core middleware, read "Before you
  upgrade". **Update recommended.**

- **Security: security headers missing on cached responses, nginx.**
  Responses served from the nginx module's cache could lack the origin's
  security and CORS headers, such as `Content-Security-Policy`,
  `X-Content-Type-Options` and `X-Frame-Options`. Affected: the nginx module
  in the container images and Helm chart in releases up to and including
  2.3.0. Fixed in 2.4.0. Update recommended. Responses cached before the
  upgrade regain the headers as they expire; purge the cache after upgrading
  to restore them at once (see "Before you upgrade").

- **Rule packs (module).** Added: several packs per server. Repeat
  `RulePackFile` (Apache: `ModPagespeedRulePackFile`) to load more than one
  pack; Apache, nginx and IIS take the same repeated line. A scope takes at
  most eight files, and a ninth is a configuration error. Two lines that
  name the same path count once. A virtual host that sets `RulePackFile`
  uses its own list and ignores the server-wide one; one that sets none
  inherits the server-wide list.

- Added: packs run in configuration order, and the first pack wins. When a
  pack's rule applies to a page, that pack claims the kind of element (and,
  for a canonical rule with `link_header: match`, the `Link` header). A
  later pack's rule of the same kind changes nothing and is logged with
  action `none`, reason `claimed` and a `claimed_by` field naming the first
  pack. This holds in report mode too: a first pack in report mode keeps a
  later pack in enforce mode off that kind. When two packs carry rules of
  one kind in different modes, the server logs one `rule pack overlap`
  warning per process that names the owning pack. Each pack reads the page
  as the origin sent it and does not see what an earlier pack inserted.

- Added: every pack on a server needs its own id. A file whose pack id is
  already used by an earlier file is refused and logged once per process and
  file version; the earlier pack keeps working.

- Added: a pack id can be any 1 to 64 lowercase letters, digits or `-`, not
  only `edge-seo`.

- Added: each pack writes its own decision log under
  `<LogDir>/packs/<pack-id>/`, and a `claimed` line goes to the log of the
  pack that was kept off the page.

- Added: two new statistics, `rule_pack_decisions_claimed` (a rule kept off
  a page by an earlier pack) and `rule_pack_refused_duplicate_id` (a file
  refused for a duplicate pack id).

- Added: packs signed with the We-Amp publisher key (key id `we-amp`) verify
  without a `RulePackTrustKey` line. `RulePackTrustKey` lines add your own
  keys beside the built-in one, and a key you list with the id `we-amp`
  replaces it. `RulePackRequireSigned` is unchanged.

- Added: the Rule packs admin page (`/pagespeed_admin/rule_packs`) lists
  every `RulePackFile` of the host in load order, with each pack's id,
  version, publisher, SHA-256, load state, last error, warnings and licence
  fields, and the overlap warnings. `?pack=<id>` picks the pack whose
  decision log is shown. The page also shows `RulePackRequireSigned`.

- Added: `/pagespeed_admin/rule_packs?json=1` returns the same status as one
  JSON document for scripts and monitoring: the configuration, every pack,
  the overlap warnings, the `rule_pack_*` statistics and the selected
  decision-log lines. It carries a `schema` number (`1`) that changes only
  when a key is removed or changes meaning.

- Added: the admin console has a Rule packs view. It shows the
  configuration, every pack in load order with its state, the overlap
  warnings, the counters and the newest decisions, with filters by pack,
  action, reason and rule. It replaces the console's link to the
  server-rendered page, which stays available.

- **HTML rewriting (module).** Fixed: with `hint_preload_subresources`
  enabled, an author-written `<link rel=modulepreload>` hint is now removed
  when it names a module script that has been rewritten (its URL changed),
  so browsers no longer fetch the original module in addition to the
  rewritten one. Hints for imported modules, whose URLs are never rewritten,
  are kept.

- **nginx (container images and Helm chart).** These items apply to the
  nginx module in the container images and Helm chart; the native nginx
  package (the 1.x module) is not affected by them.

- Fixed: responses served from the nginx cache now carry the
  `Content-Security-Policy`, `Access-Control-Allow-Origin`,
  `X-Content-Type-Options`, `Referrer-Policy`, `Cross-Origin-*`,
  `Permissions-Policy` and `Vary` headers the origin sent with them. This
  holds for fresh cache hits, for stale copies served while a refresh is in
  flight or while the origin returns an error, and for copies revalidated
  with the origin. Previously these headers were missing on cache hits. When
  the stored header lines of a cached URL cannot be read, the request is
  fetched from the origin and the lines are stored again.

- Fixed: nginx no longer serves a stale cached response whose origin sent
  `must-revalidate`, `proxy-revalidate` or `s-maxage` while a refresh is in
  flight or when the origin returns an error; those requests go to the
  origin instead (RFC 9111 section 5.2.2). Sites that relied on stale serves
  of such responses see a few more origin fetches around expiry.

- Fixed: when the origin confirms that a stale cached response is still
  current (a `304` to the module's own revalidation request), a client that
  sent no conditional request now gets a normal `200` with the full body, as
  RFC 9111 section 4.3.4 requires. Previously such a client could receive a
  bodyless `304 Not Modified` it had not asked for. A client whose own
  `If-None-Match` matches the response's ETag still receives a `304`.

- Fixed: a stale response served because the origin returned a 5xx error now
  carries the status line `HTTP/1.1 200 OK`. It used to carry the origin's
  error status line together with the cached body.

- Added: six counters on `/v1/metrics` show the effect of the header
  handling: `pagespeed_headers_sidecar_fall_through_total` (responses not
  cached because of such a header),
  `pagespeed_headers_sidecar_never_optimized_total` (nonce-bearing
  policies), `pagespeed_headers_sidecar_stored_total` (header blocks stored
  with a cached copy), `pagespeed_headers_sidecar_write_failed_total`,
  `pagespeed_headers_sidecar_replayed_total` (cache hits that sent stored
  header lines) and `pagespeed_headers_sidecar_missing_total` (requests
  fetched from the origin because the stored lines could not be read).

- **Optimizer worker.** Fixed: when the optimizer worker improves HTML
  served through the nginx module in the container images and Helm chart, it
  now also honours a `Content-Security-Policy` the origin sent as a response
  header, not only one in a `<meta>` tag. An inline element is added only
  when every policy present allows it. Pages recorded without stored header
  lines behave as before.

## Action required when upgrading

- Breaking (rule packs): every `RulePackFile` line of a scope is now loaded,
  in order. Earlier releases used only the last one. In 1.18.0 every pack
  had the id `edge-seo`, so on a host whose lines name two different files
  the first file now runs and the second, the one earlier releases used, is
  refused as a duplicate id. Remove any stray extra `RulePackFile` line
  before you upgrade. A configuration with one `RulePackFile` line needs no
  change: the pack, its id, the decision log path and line format, the
  counters and the admin page's `?raw=1` output are as they were.

- Changed (nginx, container images and Helm chart): the nginx module no
  longer caches a response whose headers a cache hit could not reproduce. A
  response that carries a header outside the set a cached copy can carry
  (for example `X-Powered-By`, `X-Frame-Options` or a custom `X-` header) is
  now passed through from the origin on every request instead of being
  cached without that header. Responses whose `Content-Security-Policy`
  contains a per-response nonce are never cached. Responses that carry only
  `Content-Security-Policy`, `Access-Control-Allow-Origin`,
  `X-Content-Type-Options`, `Referrer-Policy`, `Cross-Origin-*`,
  `Permissions-Policy` and `Vary` beside the usual caching headers are
  cached as before. An origin `Age` or `Accept-Ranges` header does not stop
  a response from being cached. To keep caching a response that carries
  another header, remove it with `proxy_hide_header`, or set it on the nginx
  server with `add_header`, which nginx applies to cache hits as well. A
  notice in the error log names the server and the header.

- Changed (nginx, container images and Helm chart): upgrade the nginx module
  and the optimizer worker together. The serve statistics file changes
  format and is recreated once on upgrade, so the serve counters start from
  zero. An upgraded module does not open the statistics file of an optimizer
  that has not been upgraded yet, and records no serve statistics until the
  optimizer is upgraded too; caching and serving are unaffected. An older
  module keeps writing to the replaced file until nginx is reloaded.

- Changed (nginx, container images and Helm chart): responses cached by an
  earlier release regain the origin's headers as each cached URL next
  expires. Responses the origin marks `no-cache` keep being revalidated and
  regain the headers when their content changes. At that point the module
  fetches the URL from the origin in full once instead of revalidating it,
  so expect one full origin fetch per cached URL in the first cache lifetime
  after upgrading. A re-recorded URL gets a new validator, so clients
  receive the full response once instead of a `304`. To restore the headers
  on every cached URL at once, purge the cache after upgrading. If you added
  any of these headers with `add_header` to work around them missing on
  cache hits, remove that workaround, or clients receive them twice.

- Changed (ASP.NET Core middleware): entries that gain a content identity
  get a new ETag once, so clients fetch them in full once after the upgrade.
  Entries cached before the upgrade keep their old tag until they are
  written again.

## Packaging and platform notes

- **Apache.** Changed: with rule packs on Apache, a `HEAD` response carries
  the origin's `Link` header, not the one the pack writes for `GET`, because
  the pack edits the header while it reads the HTML body. A crawler that
  probes with `HEAD` can see a different canonical than a browser does.
  Check canonicals with `GET`.

- **Envoy.** Note: an Envoy virtual host still takes one `RulePackFile`. Put
  the rules for that host in one pack file.

- **Linux packages.** Fixed: the optimizer worker's deb and rpm packages no
  longer repeat the cache notices on every configure once they no longer
  apply. The notice about the old `v1` cache path now appears only while a
  loaded web-server configuration file still names that path, and the notice
  about a cold-started cache only while the worker has not yet written a
  `v2` cache or the configuration still names a path from before 2.1. Each
  notice is one line, so apt and dnf no longer cut it off, and it names the
  directive to check: `pagespeed DaemonVolumePath` on nginx,
  `ModPagespeedDaemonVolumePath` on Apache.

- **ASP.NET Core middleware.** Fixed: the ETag the ASP.NET Core middleware
  sends on a cache hit now includes the origin's content identity: its
  stored content hash, or else the origin's own `ETag` and `Last-Modified`.
  Before, two different responses cached in the same second with the same
  length could share an ETag, so a client holding the older copy could get a
  `304 Not Modified` for content that had changed. Entries with neither
  signal keep the previous tag. See "Before you upgrade" for the one-time
  ETag change.

- Fixed: a request that carries both `If-None-Match` and `If-Modified-Since`
  is now judged on `If-None-Match` alone, as RFC 9110 section 13.1.3
  requires. Before, a client whose `If-None-Match` did not match could still
  get a `304` through `If-Modified-Since`.

- Known issue: the ASP.NET Core middleware still omits some of the origin's
  response headers on cache hits; a fix is tracked.

---

# mod_pagespeed 2.3.0 Release Notes

**Release date:** 2026-10-12
**Status:** Stable
**Packages:** module `mod-pagespeed` 1.18.0-r1 + `pagespeed-optimizer` 1.18.0 (the source tree is versioned 2.3.0; the signed packages carry the 1.18.0 pairing).

## Highlights

- **mod_pagespeed 1.18.0 adds rule packs and is a security and reliability
  update, released together with the optimizer and installed as a matching
  pair.** The native packages of both parts are versioned 1.18.0; the
  product as a whole is 2.3.0. Rule packs let the module add or correct the
  canonical link, title, meta description, hreflang cluster and JSON-LD of
  your pages from a JSON file, in report mode first. The release stops some
  animated images from tying up a server worker, updates Envoy for the Envoy
  filter, and fixes stale copies of changed CSS, JavaScript and image files
  in the optimizer. On Apache, nginx and IIS the optimizer no longer serves
  HTML; see *Action required when upgrading*. **Update recommended.**

- **Security: resource exhaustion, image optimization.** Some animated
  images could tie up a server worker. Animated image conversion now stops at
  a configurable frame limit. Affected: releases up to and including 1.17.0
  with image conversion enabled. **Update recommended.** Animations above the
  limit are no longer converted; see *Action required when upgrading*.

- **Security: Envoy filter dependency.** The Envoy filter builds against
  Envoy 1.37.6, which fixes the Envoy security advisories published on
  2026-08-26. Affected: the Envoy filter in releases up to and including
  1.17.0, built against Envoy 1.37.5 or older. **Update recommended.**

- **Rule packs (new, off by default).** The `rule_packs` filter applies one
  JSON pack per server or virtual host on Apache, nginx and IIS. A pack can
  add a missing canonical link, title, meta description, hreflang cluster or
  JSON-LD block, remove duplicates, and keep the canonical `Link` response
  header in line with the page. It starts in report mode, which changes
  nothing and writes a decision log; a rule changes pages only when the
  server, the site and the rule all say enforce. Packs can be signed with
  Ed25519 and checked against keys you trust (`RulePackRequireSigned`, off by
  default). A read-only Rule packs admin page shows the loaded pack, the
  statistics and the newest decision-log lines. A free edge-SEO pack
  template ships with the optimizer source (`packs/edge-seo/pack.example.json`);
  it is unsigned and lists placeholder values to replace. See the rule packs
  guide.

- **With the optimizer: a changed CSS, JavaScript or image file is served in
  its new version right away.** Before, the previous version could be sent
  until the old copy's cache lifetime ran out, for CSS and JavaScript to
  every client, and for the WebP and AVIF copies of images (and the gzip and
  brotli copies with `DaemonServeStoredEncodings on`) to the clients that
  receive them. Resetting the optimizer's cache after each deploy is no
  longer needed.

- **Apache: HEAD requests and empty-body HTML responses keep the origin's
  response headers** (`Link`, `Set-Cookie` and others).

- **Fixes on all servers.** The built-in fetcher uses the origin's final
  response instead of a `100 Continue` or `103 Early Hints` interim
  response, and its failure log lines now carry libcurl's explanation and a
  proxy's answer to `CONNECT`. Fetch, rewrite and shutdown deadlines no
  longer change when the system clock is adjusted. JavaScript with a comment
  between a generator `*` and a method named `await` or `yield` is now
  minified. On Windows, AVIF conversion (and WebP conversion with a WebP
  time limit) is no longer abandoned as timed out right away.

- **Debian and Ubuntu: upgrades keep a module or conf you disabled
  disabled.** `a2dismod` and `a2disconf` choices survive upgrades and
  `dpkg-reconfigure`.

## Action required when upgrading

- **Breaking: the optimizer no longer serves HTML on Apache, nginx and IIS.**
  Every HTML response is rewritten by the module's filter chain; CSS,
  JavaScript and images are served by the optimizer as before. HTML no longer
  gets the optimizer's own HTML improvements (such as critical CSS and LCP
  hints); it keeps the module's own HTML rewriting. On a host with the
  optimizer enabled, `ipro_daemon_fallthrough` now rises on HTML requests;
  adjust any alert on that statistic.

- **Breaking: animated images with more than 200 frames are no longer
  converted.** The new `ImageMaxAnimatedFrames` (default 200; 0 or a negative
  value disables the limit) can be set in the server, virtual-host or
  directory configuration, but not through query parameters or request
  headers. Raise it if you rely on converting longer animations.

- **Debian and Ubuntu: if you removed the package with 1.17.0 or earlier and
  reinstall it, run `a2enmod pagespeed` once.** Newer removals are
  re-enabled automatically. The package does not restart Apache: run
  `systemctl restart apache2` after the first install.

## Packaging and platform notes

- **Versions.** The native packages of the module and the optimizer are
  versioned 1.18.0; the product as a whole is 2.3.0. Install the module and
  the optimizer as the matching pair the packages already require.

- **Release assets.** Each release now also carries its software bill of
  materials (`pagespeed-1.1-<version>.spdx.json`, SPDX) and its
  vulnerability exploitability statements (`pagespeed-1.1-<version>.vex.json`,
  OpenVEX), signed like the packages. `SHA256SUMS` lists each file once under
  its download name, so `sha256sum -c SHA256SUMS` works on the downloaded
  files as they are. The nginx module tarball and the legacy IIS zip now
  carry `LICENSE`, `NOTICE` and `THIRD-PARTY-NOTICES`, as the deb and rpm
  packages already do.

- **Linux.** The optimizer's Debian package no longer aborts configuration
  when `systemctl daemon-reload` fails during install or upgrade; the RPM
  scriptlet is guarded the same way.

- **Windows and IIS.** Rule packs are configured at the top level of the
  site's `pagespeed.config`, not inside a `host:` match block; keep the pack
  outside the web root, readable by the application pool identity.

- **Envoy.** The Envoy filter builds against Envoy 1.37.6.
  `RulePackTrustKey` is not available on Envoy.

- **NuGet sidecar.** The sidecar's build recipe moves the bundled nginx to
  1.30.5 (CVE-2026-90439 in the HTTP/3 module; the bundled nginx is not built
  with HTTP/3 and was not affected). Correction: no sidecar package was
  published with this release; `WeAmp.PageSpeed.Sidecar` 1.17.0 bundles
  nginx 1.30.4; the next package, 2.5.1, bundles nginx 1.30.6, which carries
  the 1.30.5 fix.

---

# mod_pagespeed 2.2.0 Release Notes

**Release date:** 2026-10-06
**Status:** Stable
**Packages:** module `mod-pagespeed` 1.17.0-r1 + `pagespeed-optimizer` 1.17.0 (the source tree is versioned 2.2.0; the signed packages carry the 1.17.0 pairing).

## Highlights

- **mod_pagespeed 1.17.0 is a security and reliability update, released
  together with the optimizer daemon and installed as a matching pair.** The
  native packages of both parts are versioned 1.17.0; the product as a whole
  is 2.2.0. It fixes security issues in the nginx and Apache modules, the HTML
  rewriter, the admin console and the optimizer's management API, and it
  updates the bundled curl. It stops a server process that dies or starts at
  the wrong moment from hanging others or itself, and it stops optimized
  copies from being lost from a shared cache. The nginx module can now use
  the optimizer daemon, and `prioritize_critical_css` loads stylesheets so
  that content is not shown without its styles. **Update recommended.**

- **Security: denial of service — nginx module.** A request without
  authentication could make an nginx worker process exit, disrupting
  service. Affected: the nginx module, all releases up to and including
  1.16.0. **Update recommended.**

- **Security: denial of service — Apache module.** A request could make an
  Apache child process exit, disrupting service. Affected: all releases up to
  and including 1.16.0. **Update recommended.**

- **Security: denial of service — HTML rewriter.** Some pages served through
  the rewriter could make the server worker process handling them exit,
  losing the requests it was serving. Affected: releases 1.15.0+r20 through
  1.16.0. **Update recommended.**

- **Security: access restrictions — nginx admin pages.** This release
  addresses an access-restriction bypass affecting the admin, statistics,
  console and message pages in the nginx module, and updates the
  access-restriction example in the packaged snippet and the documentation.
  Affected: the nginx module, all releases up to and including 1.16.0, where
  access to these pages is restricted in the nginx configuration. **Update
  recommended**, and after updating replace your access rules for these pages
  with the updated example in every `server` block; see *Action required when
  upgrading*.

- **Security: information disclosure between sites — per-host admin
  console.** On a server that hosts several sites and uses the optimizer, a
  per-host admin console could show optimizer cache information that belongs
  to other sites on the same server. A per-host console now receives only its
  own site's data; the complete view stays on the whole-server console. This
  matters where per-host consoles are given to different people. On IIS and
  Envoy a per-host console shows none of this data for now. Affected: module
  1.16.0 with the optimizer in use. **Update recommended.**

- **Security: cache integrity — nginx in-place optimization.** A request
  could affect what in-place optimization stores and serves to other
  visitors. Affected: the nginx module, all releases up to and including
  1.16.0, with in-place optimization enabled (the default). **Update
  recommended.**

- **Security: information disclosure — nginx in-place optimization.** In some
  nginx configurations, in-place optimization could make content available
  that the configuration does not expose directly. Affected: the nginx
  module, all releases up to and including 1.16.0, with in-place optimization
  enabled (the default). **Update recommended**, and flush the PageSpeed cache
  once after updating; see *Action required when upgrading*.

- **Security: request forgery — admin console.** Actions in the admin console
  can no longer be triggered from other sites, and admin responses are
  hardened against use from other sites. Before, a per-host admin page could
  also act on other sites on the same server. Affected: all releases up to
  and including 1.16.0 where the admin console is reachable beyond loopback.
  **Update recommended.** Scripted purges and some monitoring probes need a
  change; see *Action required when upgrading*.

- **Security: denial of service — optimizer management API.** A request to
  the management API could stop the optimizer. Affected: optimizer worker
  2.0.0 through 2.1.0, and the optimizer packages through 1.16.0, with the
  management API enabled. **Update recommended.**

- **Security: information disclosure — optimizer management API with
  `--api-read-open`.** With `--api-read-open`, more data could be read
  without the API token than intended. Affected: optimizer worker 2.0.0
  through 2.1.0, and the optimizer packages through 1.16.0, started with
  `--api-read-open`. **Update recommended.** A read-only client that relied
  on `--api-read-open` for anything beyond the documented read endpoints now
  needs the API token; the unix socket and `--api-no-auth` are unchanged.

- **Security: the bundled HTTPS fetch library is updated to curl 8.22.0.**
  This addresses nine curl vulnerabilities published on 2026-09-02
  (CVE-2026-19931, CVE-2026-18924, CVE-2026-82209, CVE-2026-80229,
  CVE-2026-80230, CVE-2026-80231, CVE-2026-80255, CVE-2026-82208 and
  CVE-2026-13608), every one of which curl's own vulnerability database
  records as fixed in 8.22.0. Affected: module releases 1.1.0-beta.2 through
  1.16.0. No exploitation is known. **Update recommended.**

- **Apache and nginx: a worker process could hang right after it started and
  keep its slot.** A worker process created at an unlucky moment could start
  with one of the file cache's internal locks already taken, and it stopped
  at its first cache lookup that needed that lock. On Apache that could be
  during the worker's own start-up, and it then never served a request. It
  was most visible after `apache2ctl graceful`, which log rotation runs: the
  stuck worker stayed behind, and later graceful restarts did not remove it.
  The bundled cache library now finishes its background work before a worker
  process is created. Nothing needs configuring. Affected: the Apache and
  nginx modules in 1.15.0 and 1.16.0; IIS and Envoy are not affected.
  **Update recommended.**

- **A server process that dies at the wrong moment no longer hangs the rest
  of the server.** When an Apache or nginx process was killed or crashed
  while it held one of the module's shared-memory locks, every other process
  that needed that lock waited for good and the sites hung until the server
  was restarted. The next process now takes the lock over and logs a warning;
  a part of the shared metadata cache that was being changed at that moment
  is set aside and acts as empty until the next restart. Separately, a
  process that died while it read a value from the shared-memory cache left
  that entry blocked, and the next write of the same entry waited forever. A
  write now gives up after one second, logs a warning and drops the write;
  that entry is still served from the file cache or the external cache.

- **An optimized copy could be lost from a cache shared by the web server and
  the optimizer.** When the web server recorded a URL's original at the same
  moment the optimizer wrote the optimized copy of that URL, the optimized
  copy could be dropped without any error, and the URL was then served in its
  original form. The cache library now notices that another process changed
  the entry between a write's two steps and redoes the write. A process still
  on the older library can drop a copy the same way, so the protection is
  complete only when the module and the optimizer are both updated.

- **HTTPS fetches that failed in common configurations now work.** With
  `ModPagespeedSslCertDirectory` set and no `ModPagespeedSslCertFile`, as in
  the configuration the Debian and Ubuntu packages install, every HTTPS fetch
  failed with curl error 77; the fetcher now uses the directory on its own.
  With `ModPagespeedFetchProxy`, or a proxy from the environment, every HTTPS
  fetch through the proxy ended with status 0; it now works. And a resource
  the module fetches from its own server by IP address, with the site's name
  in the `Host` header, failed certificate verification (curl error 60); the
  fetcher now checks the certificate against the site's name and still
  connects to that address. Fetches to a host name are unchanged.

- **nginx: the module can use the optimizer daemon for in-place
  optimization, as the Apache module does.** With `pagespeed
  DaemonSocketPath` and `pagespeed DaemonVolumePath` both set in a `server`
  block, the module records each eligible resource into the optimizer's
  cache, the optimizer builds optimized variants of it, and the module serves
  the variant that fits each client from that cache. Install the optimizer
  package of the same release. With both directives unset, in-place
  optimization works as before. See `docs/install-nginx.md`.

- **nginx: the module's filters run at their intended place in nginx's
  filter chain.** In earlier releases the dynamically loaded module ran ahead
  of all of nginx's own output filters instead of immediately before
  compression. An `expires` or `add_header Cache-Control` directive no longer
  overrides the caching headers of rewritten HTML or of `.pagespeed.`
  resources; responses the module serves carry one `Vary: Accept-Encoding`
  line and no doubled `add_header` values; content brought in by SSI
  includes, `sub_filter` and `addition` is optimized with the rest of the
  page; and responses that in-place optimization is still working on carry
  `s-maxage` (`InPlaceSMaxAgeSec`, default 10). Responses the module
  generates carry the headers of the origin response they were made from,
  including what your `add_header` directives put on it, exactly once; use
  `pagespeed AddResourceHeader` for a header that must be on every optimized
  resource read with `LoadFromFile`.

- **`prioritize_critical_css` no longer shows part of a page without its
  styles while the full stylesheet is still loading.** The rules for
  everything in the page are inlined, not only the rules for the first
  screen, so the inline block is larger. Each full stylesheet is fetched from
  the place its `<link>` had in the page, so the order in which a page's
  rules apply is the page's own. Only browser reports that describe the page
  as it is now are used. Inline `<style>` blocks are left in place, and the
  `<noscript class="psa_add_styles">` blocks are gone; a page script that
  looked for them finds the deferred stylesheets as
  `link[data-pagespeed-deferred-css]`. `CriticalCssAboveTheFoldOnly` (default
  off) restores first-screen-only inlining. For pages whose markup differs
  from visitor to visitor under one URL the filter is best left off.

- **Apache: reports from phones and tablets are now used.** On Apache every
  page view was treated as a desktop one when the data browsers report for
  `prioritize_critical_css` and the critical-image filters was looked up, so
  phones and tablets were served data computed from desktop browsers. nginx,
  IIS and Envoy were not affected.

- **With the optimizer in use, a stylesheet or script whose optimized copy
  had gone missing is optimized again.** On Apache and nginx the module
  notices when it serves the stored original of such a URL and asks the
  optimizer for it again, about once per URL every 10 seconds per server
  process. Images are not covered, and on IIS the module does not ask yet.
  New counters: `ipro_daemon_heal_notified` and
  `ipro_daemon_heal_notify_failed`.

- **After a purge of the optimizer's whole cache, the web server no longer
  keeps using the deleted cache file.** The module notices within a second
  that the optimizer replaced its cache and opens the new one; in the
  ordinary case no restart is needed. Every full purge keeps one more cache
  file's worth of disk space in use until the worker processes are recycled,
  and a worker process follows four full purges this way; sites that purge
  the whole cache routinely should reload the web server along with it. On
  IIS a full purge still needs an application-pool recycle.

- **Under heavy write traffic, two processes' cache writes can no longer
  overlap.** A process now waits for a live holder of a cross-process cache
  lock; a write or removal that has waited 250 ms in total gives up, and a
  removal that gave up is no longer counted in `cyclone_cache_deletes`. After
  the disk cache wraps around, entries from the previous pass stay readable
  until their bytes are actually overwritten, so hit rates no longer dip just
  after a wrap.

- **In-place serving can send the optimizer's stored gzip and brotli copies
  (off by default).** With `ModPagespeedDaemonServeStoredEncodings on`
  (nginx: `pagespeed DaemonServeStoredEncodings on;`), a stylesheet, script
  or SVG image the optimizer has stored compressed is sent to a client that
  lists `br` or `gzip` in `Accept-Encoding` as that stored copy, instead of
  being compressed again on the way out.

- **A server start or configuration test can no longer hang on the
  optimizer's socket.** The start-up check now gives up after two seconds,
  once per start, and the server starts with in-place optimization through
  the optimizer off, as it already does when the optimizer is not running.
  When the web server starts with in-place optimization off because it cannot
  use the optimizer's cache, the reason now also appears in the admin
  console's message history.

- **Apache with the optimizer: stylesheets and scripts served from the
  optimizer's variants no longer notify the optimizer again on every
  request.** Responses were correct; the cost was one needless notification
  per request and an `ipro_daemon_fallback_notified` counter that climbed
  with traffic.

- **IIS: the installer also installs the optimizer daemon, as the Windows
  service `WeAmpPageSpeedOptimizer`, disabled, under its own virtual
  account.** Turned on and pointed at with the `DaemonSocketPath` and
  `DaemonVolumePath` directives, it takes over in-place optimization. An
  upgrade or repair with the Windows installer keeps an optimizer you turned
  on running and keeps the cache size you chose (`OPTIMIZERCACHESIZE`, 1 GiB
  by default). Installs that do not turn it on behave as before.

- **IIS fixes.** `UseEventLog on` writes the module's warnings and errors to
  the Windows event log again, under the `PageSpeed` source; the installer
  does not register the event source yet, so Event Viewer prefaces each entry
  with a note that it cannot find the description. The user-mode cache
  time-to-live for optimized resources is now applied. The installer's
  permission grants on the cache and logs directories now take effect;
  installing or repairing this release applies them.

- **Fixes on all servers.** Option response headers such as `PageSpeed: off`
  no longer reach the client on Apache and nginx. A resource fetch that times
  out, cannot connect or is answered with a 5xx is remembered for ten
  seconds, not five minutes. Remote configuration is applied only from a
  successful response, and a failed refetch keeps the last good copy for up
  to one day past its expiry (`ServeStaleIfFetchError off` turns that off).
  CSS parser diagnostics for modern syntax the parser does not interpret now
  appear at debug level only.

- **The admin console opens on an Overview page and gains Savings, URLs and
  Logs pages.** The Overview says whether the module is working and what it
  has saved, whether the optimizer is running, and lists findings, worst
  first, each with what is wrong and how to fix it. The Savings page shows
  module rewrite savings and optimizer cache-serve savings; the whole-server
  console lists them per site and has a Host selector. The console can be
  used with a keyboard and a screen reader, refreshes more gently, and says
  when it cannot reach the server. Tools that read the `histograms` endpoint
  now get an array of objects instead of an HTML table wrapped in JSON.

- Thanks to [@trcyberoptic](https://github.com/trcyberoptic), who contributed
  the HTTPS fetch, shared-memory and source-build fixes in this release.

## Action required when upgrading

- **The disk cache starts empty once.** The cache library moves to a new
  on-disk format. The module's own disk cache (`ModPagespeedFileCachePath`)
  opens a new file beside the old one. The optimizer daemon's default cache
  directory is now `/var/cache/pagespeed-optimizer/v2` (1.16.0 used `…/v1`),
  and the packaged `pagespeed_daemon.conf` points
  `ModPagespeedDaemonVolumePath` at `/var/cache/pagespeed-optimizer/v2/cache`.
  If you set the cache path yourself, change `v1` to `v2`. After the upgrade
  the cache refills as traffic arrives, so expect a lower hit rate for a
  while. The old files are left on disk, so a rollback to 1.16.0 starts with
  a warm cache (on nginx, only until you run the one-time flush below); delete
  them once you will not roll back. The optimizer packages print a notice when
  they find the `v1` directory.

- **Upgrade the module and the optimizer daemon together, and start the
  optimizer first.** A module and an optimizer on different cache formats do
  not share a cache. The Apache module refuses to attach to the optimizer's
  cache and says so. The nginx module, when it uses the optimizer, starts
  with in-place optimization through the optimizer off and the reason in the
  error log; right after an update that changes the cache format, a fresh
  start of nginx in that window can fail instead, again with the reason in
  the error log. Starting the optimizer and then restarting the web server
  clears both. The fix for lost optimized copies also needs both on this
  release. On Linux, upgrading or reinstalling the `pagespeed-optimizer`
  package (deb or rpm) turns the optimizer service back on and restarts it
  even if you had turned it off, as 1.16.0 already did.

- **nginx: replace the access rules for the admin, statistics, console and
  message pages.** After updating, replace your access rules for these pages
  with the updated example, in every `server` block that serves them. The
  update does not change rules that are already in your configuration.

- **nginx: flush the PageSpeed cache once after updating** (touch
  `cache.flush` in the `FileCachePath` directory, or purge `*` when
  `EnableCachePurge` is on), so that entries recorded by earlier releases are
  dropped. The flush also empties the cache that a rollback to 1.16.0 would
  reuse, so a rollback after the flush starts with the module's own cache
  empty (the optimizer's cache is not affected); on Apache, where no flush is
  needed, a rollback starts with a warm cache.

- **Apache and nginx: a server that is hanging when you upgrade, or that has
  a worker process left stuck after a graceful restart, needs a full stop and
  start.** The fixes for hangs take effect in fresh server processes; a
  reload or graceful restart leaves processes that are already stuck waiting.

- **Purging through `pagespeed_admin/cache?purge=` with a GET no longer
  works; it answers 405.** Send a POST with the
  `X-Requested-With: XMLHttpRequest` header, and purge the whole cache
  (`purge=*`) from the global admin page (`pagespeed_global_admin`). Purge
  another host's URLs through that host's admin page or the whole-server
  admin page. Scripts that use the `PURGE` request method (`PurgeMethod`) are
  unaffected. A monitoring probe that appends a cache-busting query string to
  the console's `v1/daemon/health` must drop it: the console's optimizer
  status pages answer a request with a query string with a 400.

- **An HTTPS origin that the module fetches by IP address must present a
  certificate for the site's name.** This applies to resources on the
  server's own origin that no domain directive names, and to an origin that
  `MapOriginDomain` maps to an IP address. A certificate that names only the
  IP address no longer passes.

- **Sites that use `prioritize_critical_css` are optimized again after the
  update.** Reports collected by earlier releases are not reused, so each
  page keeps ordinary blocking stylesheets until its visitors' browsers have
  reported, normally within a few page views. On an existing Apache site,
  phones and tablets get ordinary stylesheets and ordinary image handling
  until the first report from a browser of that class arrives.

- **The optimizer's serve statistics restart at zero once.** The serve
  statistics, including the serve savings the admin console shows, restart
  when an updated optimizer first starts, because the shared statistics file
  has a new layout. A module built against the previous layout stops
  recording into it until it is updated too.

- **A replaced system-call allow-list needs `mincore(2)`.** The optimizer's
  systemd unit now admits the `mincore(2)` system call, which the cache
  library uses before it issues a readahead hint. A host that replaced the
  unit's system-call allow-list with its own must add it, or the optimizer is
  stopped with `SIGSYS`.

- **Apache: remove a stray cache file left by a refused 1.16.0 start.** If a
  start with 1.16.0 refused with "created a SECOND volume file (…)", stop the
  optimizer, remove the file that message named, then start the optimizer
  and then the server. A start refused this way no longer leaves such a file
  behind.

## Packaging and platform notes

- **Versions.** The native packages of the module and the optimizer are
  versioned 1.17.0; the product as a whole is 2.2.0. Install the module and
  the optimizer daemon as the matching pair the packages already require.

- **Linux.** The packaged `pagespeed_daemon.conf` points
  `ModPagespeedDaemonVolumePath` at `/var/cache/pagespeed-optimizer/v2/cache`.
  The nginx packages set neither `pagespeed DaemonSocketPath` nor
  `pagespeed DaemonVolumePath`, so nothing changes for nginx until you set
  both. The nginx filter-chain fix applies to the dynamically loaded module,
  which is what the packages ship; a build that links the module into nginx
  statically keeps its previous position.

- **Windows and IIS.** The IIS installer also installs the optimizer daemon,
  disabled. The Windows optimizer (`factory_worker.exe`) starts on a Windows
  Server that has no Visual C++ runtime installed; it used to fail at once
  with a missing-DLL error (exit code 0xC0000135) unless the Visual C++
  2015-2022 redistributable was present. `DaemonServeStoredEncodings` is not
  available on IIS in this release, the module does not yet ask the optimizer
  to restore a missing optimized copy on IIS, and on IIS every optimizer
  serve is counted under "other" in the per-site savings for now.

- **Envoy.** `prioritize_critical_css` depends on browser reports and
  therefore does nothing on Envoy.

- **Source builds.** Building from the source tarball of a final release
  works again.

---

# mod_pagespeed 2.1.0 Release Notes

**Release date:** 2026-09-17
**Status:** Stable
**Packages:** module `mod-pagespeed` 1.16.0-r1 + `pagespeed-optimizer` 1.16.0 (the source tree is versioned 2.1.0; the signed packages carry the 1.16.0 pairing).

## Highlights

- **The Enterprise Linux rpm now ships the optimizer daemon's SELinux
  policy.** On a host running SELinux in enforcing mode, installing the rpm
  loads a policy module that lets the daemon, and the web server it serves,
  run under the system policy without denials; previously that confinement
  had to be built by hand. Hosts without SELinux are unaffected.

- **The third-party attribution is corrected and now ships in the Linux
  module packages.** The attribution notices (`NOTICE`) now carry every
  statement the bundled components require, and the Apache and nginx module
  deb and rpm packages — including the cPanel EasyApache 4 build — now
  install a `THIRD-PARTY-NOTICES` file next to `LICENSE` and `NOTICE`,
  generated from the software bill of materials and listing every bundled
  third-party component with its license, version and upstream location.

- **The admin console shows the product's own description of itself.** The
  console's product facts — what the product is called and what it does — are
  now drawn from the same source the optimizer and the website use, so the
  console no longer carries its own drifting copy.

- **A browser-analysis probe that never answered could be recorded as a
  final verdict.** The optimizer probes the headless browser's sandbox once
  per process to decide how to run it; a probe that never replied was banked
  as a timeout verdict for the life of the process. The probe is now retried
  instead, so a slow first answer does not settle the question wrongly.

- **The `AgentOptimize` help text no longer claims a license gate that does
  not exist.** The feature is gated by its operator flag alone, which is what
  the rest of the feature already said; the built-in help text now agrees.

- **Plan for this before you upgrade: the disk cache starts empty, and the
  optimizer daemon must be started first.** This release moves to a new
  on-disk cache format. The new binaries open a new cache file instead of
  converting the old one, so every deployment begins with a cold cache that
  refills as traffic arrives: expect a temporary drop in cache hit rate and a
  matching rise in origin fetches and optimization work until it is warm, and
  prefer a quiet hour if your origin is sensitive to that. Nothing is lost
  that cannot be rebuilt and no configuration change is needed.

  **Check free space before you upgrade.** The previous cache file is left on
  disk and the new one grows to the full configured cache size as it fills, so
  the cache directory must have room for both: free space of at least the
  configured cache size on top of what the current cache occupies. **If the
  directory is sized for exactly one cache file, delete the old file before
  starting the new binary, not after** — on Linux the new file is sparse, so
  too little space does not fail the start, it fails hours later as the cache
  warms; on Windows the space is taken immediately. Nothing checks this for
  you. The directory holds files named `<cache name>-<format number>-<hash>`;
  remove the one with the **lower** format number, with the server or daemon
  stopped. Downgrading is safe and warm while that file is still there — an
  earlier binary reopens its own previous cache file untouched — so on a
  directory with room for both, keep it until you are confident you will not
  roll back. Where the Apache module serves from the optimizer
  daemon's cache volume, **upgrade and start the daemon before restarting
  Apache**: the daemon owns that volume, and an Apache started before the
  daemon has created its new-format volume refuses to start and says so,
  rather than quietly running a cache of its own. At boot there is nothing to
  do for Apache, and nothing to do for nginx from a packaged 2.1 optimizer
  onward — but a host still carrying a 2.0-era optimizer package orders only
  Apache, so an nginx deployment that upgrades this module first is raced at
  every boot; and a web server under any other unit name needs an ordering
  drop-in of its own. A running daemon holds the old cache file open, so
  deleting it does not return the space until the daemon restarts.

- **The cache now refuses a single object larger than 64 MiB (67,108,864
  bytes).** The cache library enforces a per-object ceiling it previously
  declared but never applied, and this release has no directive to raise or
  disable it. Most deployments cannot reach it:
  `ModPagespeedMaxCacheableContentLength` defaults to 16777216 (16 MiB) and
  excludes larger responses well before the new ceiling — you are exposed only
  if you raised it above 67108864 or set it to `-1`. An affected response is
  never cached, so it is fetched from the origin on every request permanently,
  while everything else caches normally; that asymmetry is how it is told
  apart from a full cache, which fails every write. Each refusal counts in
  `cyclone_cache_failures` and the sampled log warning now names the size
  limit instead of reporting "cache may be full". If you were relying on
  caching larger objects, set `ModPagespeedMaxCacheableContentLength` to
  67108864 or less so those responses are excluded before they reach the
  cache.

- **A URL whose optimized variants were re-recorded many times could
  permanently stop accepting new ones, and no longer does.** The stored chain
  for such a URL used to grow on every refresh, until it reached its limit and
  every further write to that URL was refused. The URL then froze: reads kept
  succeeding, so nothing looked wrong, but the browser was served an
  increasingly stale version that was never replaced. Superseded copies are
  now unlinked as the replacement is written, so the chain no longer grows
  with refreshes. A URL that had already frozen is recovered too: the
  optimizer clears its cache entry at the next revalidation and optimizes it
  again from the fresh origin response, instead of serving the stale copy
  forever.

- **A cache purge, and the automatic recovery that runs when the cache cannot
  be opened, no longer delete a cache file left by a previous release's
  on-disk format.** Both used to clear every cache file belonging to the
  cache whatever format it was written in, so either one silently removed the
  file an operator was keeping in order to roll back. Files written in another
  format are now left alone — they are not this build's data to remove — which
  also means they stay on disk until you delete them yourself.

- **After content was re-optimized, replaced or purged, the in-memory cache
  tier could keep serving the superseded copy** until it happened to be
  evicted. The stale in-memory entry is now dropped when the content behind it
  is re-recorded or removed, so a refresh takes effect immediately instead of
  after an unpredictable delay.

- **mod_pagespeed 2.1 (module 1.16 + optimizer 2.1) is licensed under the
  Apache License 2.0.** Every
  feature is available to everyone. The license text (`LICENSE`) and the
  attribution notices (`NOTICE`) ship in every package: the Apache module deb
  and rpm (including the cPanel EasyApache 4 build), the nginx module deb and
  rpm, the IIS installer and the NuGet package. Ships in module 1.16.0-rc.14
  and the 2.1 optimizer.

- **The system-call filter is enforced by default.** The optimizer daemon,
  and the headless browser when browser analysis is enabled, now run under an
  enforcing system-call filter out of the box; a call outside the filter is
  refused and logged instead of only logged. The shipped drop-in that enables
  enforcement can be removed to return to log-only mode. Hardens the daemon
  against local exploitation. **Update recommended.**

- **The optimizer sends no telemetry and opens no outbound connection of its
  own accord.** The only traffic that leaves the host is what the operator
  configures: origin fetches and, when enabled, browser-analysis targets.

- **The module packages now install the daemon configuration.** Upgrading the
  Apache or nginx module deb/rpm from 1.15 to 1.16 needs no manual daemon
  setup; the module finds the optimizer through the configuration the package
  installs.

- **The optimizer packages ship `THIRD-PARTY-NOTICES`** alongside `LICENSE`
  and `NOTICE`, listing every bundled third-party component with its license,
  version and upstream location.

- **The optimizer service starts ahead of Apache and nginx and counts as
  started once its socket exists**, so a web server coming up at boot finds
  the daemon ready rather than retrying. Ordering only: neither service
  requires the other, so each still starts without the other. nginx ordering
  is new in 2.1 — a host still running a 2.0-era optimizer package orders
  Apache alone. A web server under any other unit name is not ordered against
  the daemon and needs an ordering drop-in.


- **The optimizer daemon now runs as an unprivileged user, and its cache and
  sockets are scoped to a single group.** The daemon that performs in-place
  optimization runs as a dedicated system user created by the optimizer
  package, without elevated capabilities. Its cache volume, sockets and shared
  configuration are readable and writable only by that user and by members of
  one dedicated group, and the serving module reaches them as a group member.
  This addresses local privilege escalation and local tampering with cached
  content. Affects installations running the 1.16 release candidates that
  precede this one; fixed in 1.16.0-rc.8. **Update recommended.**

- **Daemon credentials are read from a configuration file instead of being
  passed as process arguments.** The file is readable only by the daemon. This
  addresses local credential disclosure. Affects installations running the
  1.16 release candidates that precede this one; fixed in 1.16.0-rc.8.
  **Update recommended.**

- **Headless browser analysis now runs sandboxed.** When browser-based
  analysis is enabled, the daemon starts the headless browser with its sandbox
  on. On hosts where the kernel does not permit an unprivileged sandbox,
  browser analysis is refused with a clear reason in the daemon's health output
  and the daemon keeps serving; it never falls back to an unsandboxed browser.
  `--browser-sandbox=off` remains available as an explicit opt-out. Affects
  installations running earlier 1.16 release candidates with browser analysis
  enabled; fixed in 1.16.0-rc.8. **Update recommended.**

- **The management API is local-only and authenticated by default.** The
  daemon now refuses to start with a remote-reachable management API that has
  no token, and a tokenless API is never reachable off the host. The
  recommended local transport is a group-scoped unix socket (`--api-socket`),
  on which membership in the daemon's group is the credential and no token
  needs to be distributed; the packages generate API and purge tokens at
  install time for the TCP path. Cache purge over the API is no longer
  possible without authentication. Affects installations running earlier 1.16
  release candidates that enabled the management API; fixed in 1.16.0-rc.8.
  **Update recommended.**

- **In-place optimization no longer switches itself off when the serving
  module attaches to the optimizer daemon's cache volume as a group member.**
  With the 1.16.0-rc.7 package pair the optimizer refused the module's attach
  with `Input/output error` whenever the module reached the cache volume as a
  member of the daemon's group rather than as the daemon's own user — which is
  how the packages set the pair up — so the module logged that nothing would
  be recorded for in-place optimization and served every request unoptimized
  while both processes otherwise reported healthy. The optimizer now accepts a
  cache volume that already carries the intended permissions. Affects
  installations running the 1.16.0-rc.7 package pair; fixed in 1.16.0-rc.8.
  **Update recommended.**

- **The module packages now install the daemon configuration.** The deb and
  rpm packages ship an Apache configuration file, `pagespeed_daemon.conf`,
  that points the module at the optimizer daemon installed alongside it (its
  notification socket and its cache volume, at the optimizer package's
  defaults), so an upgrade from 1.15 reaches the daemon without editing any
  configuration. The package manager treats it as a configuration file, so
  edits to it survive later upgrades. Existing hand-written
  `ModPagespeedDaemonSocketPath` / `ModPagespeedDaemonVolumePath` directives
  keep working. See *Packaging and platform notes* for the paths.

- **Bundled apr-util updated to 1.6.5.** Picks up the upstream fixes for
  CVE-2026-32327 (CVSS 9.1), CVE-2026-34191 (CVSS 9.1), CVE-2025-49506
  (CVSS 7.5), CVE-2026-34501 (CVSS 7.5) and CVE-2026-34502 (CVSS 7.5),
  published 2026-08-06; affected upstream versions are apr-util 1.6.3 and
  earlier. The affected apr-util components are not built into or called by
  any mod_pagespeed release, so no earlier release is believed to be exposed;
  the bundle is updated so it carries no known-vulnerable version.
  **Update recommended.**

- **The JavaScript minifier no longer drops a required line break after a
  `let` declaration whose binding is preceded by an HTML-style comment.**
  1.15.0+r22 fixed this for `//` and `/*…*/` comments; the same misreading
  remained for the HTML comment forms — `<!--`, which opens a comment
  anywhere, and `-->`, which opens one at the start of a line. `let <!--c`
  with the binding `row` on the next line and `+4;` on the one after was
  minified to `let` followed by `row+4;`, a syntax error that breaks the
  entire script. The declaration is now recognized through both HTML forms
  and the line break is preserved. These comment forms are rare in modern
  JavaScript, and output for all other valid JavaScript is unchanged.
  Affects all earlier releases; fixed in 1.16.0-rc.8. **Update recommended.**

- **The optimizer daemon's JavaScript minifier now carries the same `let`
  and object-spread fixes as the module.** In-place optimization is
  performed by the optimizer daemon with its own copy of the minifier, and
  the 1.16.0-rc.8 daemon still had the earlier misreadings: a `let`
  declaration whose binding follows an HTML-style comment could lose a
  required line break, and a script that spreads the result of a call inside an object
  literal (`{...f(), k: v}`) was not minified at all. Both are fixed in the
  daemon; scripts served through in-place optimization are now minified
  exactly as the module minifies them. Affects the 1.16 release candidates
  that precede this one; fixed in 1.16.0-rc.9. **Update recommended.**

- **The container image can start the headless browser again.** In
  1.16.0-rc.9, with browser analysis enabled, every browser launch in the
  container image failed immediately and was retried every few seconds, so
  browser-driven optimizations never ran and the host collected a core dump
  per attempt. The optimizer now gives the browser an environment that
  matches the unprivileged user it runs as, a browser that keeps failing at
  launch is retried with an increasing delay (up to five minutes) and a
  single log line naming the condition, and `/v1/health` reports the failure
  count and current retry delay under `browser`. A latent fault in the
  browser-exit path that could stop the optimizer itself after a browser
  exit is closed as well. Affects 1.16.0-rc.9 only; fixed in 1.16.0-rc.10.
  **Update recommended if browser analysis is enabled.**

- **The optimizer daemon's service unit now ships a hardened profile, with
  system-call filtering in log-only mode.** The kernel and host surfaces the
  daemon never needs are closed off — kernel tunables, modules and logs,
  control groups, the system clock, the hostname, other users' processes,
  SUID/SGID bits, realtime scheduling and personality changes — its sockets
  are limited to the four address families it uses, and core dumps are
  disabled because a dump would contain cache contents and credentials.
  System-call filtering records every call outside systemd's standard
  system-service set and lets it proceed, so an operator can read a full
  traffic cycle's worth of evidence from the audit log before turning on
  enforcement; enforcement is an opt-in drop-in the package installs as an
  example, with a companion drop-in for deployments that run browser
  analysis. **No system call is killed by default.** The rest of the
  hardening ships enabled and is a behaviour change: if you depend on one of
  the closed surfaces — a core dump for crash triage is the realistic case —
  restore it with a drop-in of your own. Containers, which have no systemd,
  get a Chrome-compatible seccomp profile instead. Applies from
  1.16.0-rc.10. **Update recommended.**

- **The companion enforcing syscall profile for browser analysis is now
  complete.** The example drop-in that re-admits the extra syscalls headless
  Chrome's sandbox needs (`20-browser-analysis.conf`), for deployments that
  opt into the enforcing syscall profile, was incomplete: with the
  1.16.0-rc.10 copy installed, enabling enforcement killed the browser at
  launch and browser analysis backed off to unavailable. The drop-in has been
  measured against a running browser under the packaged service unit and
  completed. The default service unit and the enforcing profile itself are
  unchanged, and syscall filtering remains log-only unless you opt in. Host
  installs: the optimizer package now suggests a browser package, and the
  packaged defaults file and the browser-analysis documentation say which one
  to install and how to point the daemon at it. Affects only installations on
  1.16.0-rc.10 that installed the opt-in enforcing drop-in together with
  browser analysis on a host install; fixed in 1.16.0-rc.11. **Update
  recommended** if that applies.

- **Browser analysis now recovers a stale browser profile lock by itself.**
  With browser analysis enabled and a persistent profile directory, the
  headless browser could not start after the optimizer's container was
  recreated (an image upgrade, a `docker compose up` that changed the
  service, a host reboot) or after a host's name changed: the profile kept a
  lock from the previous browser, every launch exited immediately, and
  browser analysis stayed down until the lock was removed by hand. The
  optimizer now removes a lock that belongs to another host or to a process
  that is no longer running before each launch (and logs the previous owner;
  a profile directory must not be shared between optimizer instances), names
  a locked profile in the launch-failure log line instead of only the exit
  status, and clears the failure count and retry delay reported under
  `browser` in `/v1/health` once a launch has stayed up for a minute. Affects
  installations running earlier 1.16 release candidates with browser analysis
  enabled and a persistent profile directory; fixed in 1.16.0-rc.11.
  **Update recommended** if browser analysis is enabled.

- **The daemon cache console panel now shows live serve statistics when the
  module serves in place.** In the topology where the optimizer daemon only
  writes optimized variants and the serving module answers requests from the
  shared cache, the daemon never responds to a request itself, so its
  serve-savings counters — original versus optimized bytes and hit counts,
  per content type — stayed at zero forever. The module now records each
  optimized in-place serve through the daemon's published client interface,
  so those counters reflect real traffic and the console panel has live data
  in this topology. Only serves of worker-produced optimized variants with a
  recorded origin size are counted, matching the gate the daemon's own front
  ends apply. The daemon's statistics API additionally exposes the
  serve-class partition (`serve_classes`: `optimized`, `original_cold`,
  `original_pending`, `original_declined`, `original_skew`, plus the
  `notify_suppressed` and unrecognized-drop counters) whenever serve
  statistics are available. Recording serves requires the 1.16.0-rc.12
  module; the per-class breakdown appears with the 1.16.0-rc.12 daemon.
  Under an nginx 2.0 or ASP.NET front end these counters remain all-zero,
  which means "not instrumented", not "nothing happened".

- **`systemctl reload pagespeed-optimizer` no longer restarts the daemon.**
  The unit declared no `ExecReload=`, so systemd fell back to sending SIGHUP
  to the main process, and the daemon — which installs no SIGHUP handler —
  died on it; with `Restart=on-failure` it came straight back, so every
  "reload" was an unannounced restart that dropped in-flight optimizations
  and reopened the cache volume. Reload has no honest semantics for this
  daemon — its settings are fixed at startup, and the hot-reloadable subset
  lives behind `PATCH /v1/config` — so the daemon now ignores SIGHUP and the
  unit declares an `ExecReload=` that fails loudly and points at
  `systemctl restart pagespeed-optimizer`. Affects host installs on earlier
  1.16 release candidates; fixed in 1.16.0-rc.12. **Update recommended** for
  host installs.

- **A package upgrade no longer leaves `/etc/default/pagespeed-optimizer`
  world-readable.** The file is one of the two `EnvironmentFile`s the
  optimizer unit reads, and the design gate for those files is 0640
  root:pagespeed (the other, `/etc/pagespeed-optimizer/daemon.env`, carries
  the generated API and purge tokens and was already enforced). The gap was
  the upgrade path: dpkg and rpm replace an operator-unedited `/etc/default`
  file with the payload's mode and ownership, and nothing re-asserted the
  gate afterwards — fresh installs were fine, upgrades were not. The packages
  now ship the file at 0640, the maintainer scripts re-pin the mode on every
  install and upgrade (an edited file keeps its contents; only the mode is
  re-pinned), and a tmpfiles.d rule re-scopes the group to `pagespeed` on
  every install, upgrade and boot. Affects host installs upgraded from
  earlier 1.16 release candidates; fixed in 1.16.0-rc.12. **Update
  recommended** for host installs.

- **The management API serves the web console's static bundle without the API
  token, as documented.** `GET` and `HEAD` requests to `/console` and paths
  under it no longer require the token; the bundle carries no operational
  data, and every `/v1/*` data endpoint — and every non-GET/HEAD request —
  still requires the token when one is configured. In the same release,
  `GET /v1/health` and `/v1/stats` now report the connection figures of the
  management API listener itself in `connections` — the cap it actually
  enforces (32 by default) and its live active count — rather than the
  notification listener's separate limit. Affects installations on earlier
  1.16 release candidates that opened the console against a token-configured
  API; fixed in 1.16.0-rc.12.

- **The optimizer no longer re-optimizes unchanged content on every freshness
  cycle.** When an origin response carries no validators and its cache
  lifetime expired, the daemon re-fetched the origin and — because it compared
  the fresh fetch against the wrong cache slot, which holds a worker-produced
  variant rather than the pristine origin — concluded the origin had changed,
  every time. Each cycle purged the optimized variants and rebuilt them from
  scratch (~10 s of re-encoding per resource), and in the module-serves
  topology, where the serving module deliberately never serves stale, requests
  landing mid-rebuild fell back to the original bytes — so on sparsely
  trafficked sites optimized serves were rare to nonexistent. The daemon now
  compares the re-fetched origin against the pristine origin reference by
  content hash: an unchanged origin gets its variants' freshness restamped in
  place (no purge, no re-encode), and a genuinely changed origin still purges
  and rebuilds exactly as before. The freshness decision tolerates origins
  behind CDNs that backdate responses with an `Age` header. Text resources
  (CSS/JS, and HTML without agent optimization) carry no content hash and
  keep the per-cycle purge for now. Affects all 1.16 release candidates;
  fixed in 1.16.0-rc.13. **Update recommended** — deployments without
  far-future origin cache headers benefit the most.

- **The admin console's graphs page can plot per-interval change instead of
  cumulative totals.** A "Show per-interval deltas" checkbox next to the
  refresh controls switches every graph from the raw cumulative counter to how
  much that counter moved during each sample interval, so the curves read as
  traffic rather than as ever-climbing totals. Restarting the server resets the
  statistics counters; in this view such a reset is drawn as a gap rather than
  as a drop to zero or a negative spike. The cumulative view remains the
  default, and the choice is remembered in the browser.

- **The admin console's statistics page now explains what the counters
  mean.** Hovering a counter name shows a plain-language description of what
  it counts, when it moves, and what a non-zero value suggests; an optional
  "Description column" checkbox shows the same text inline, and the choice is
  remembered in the browser. The search box matches the descriptions as well as
  the names, so searching for "in-place" or "certificate" finds the relevant
  counters without knowing the naming scheme. Clicking "Value" now sorts
  biggest-first on the first click, so the counters that are actually moving
  come to the top instead of the hundreds that sit at zero; "Name" still sorts
  A to Z first.

- **The JavaScript minifier no longer gives up on scripts that spread the
  result of a function call into an object literal.** `{...f(), key: value}`
  is a common shape in bundler output, and the minifier stopped at the
  property separator that follows it: minification failed and the script was
  served exactly as received. A script that fails to minify also does not
  count as optimized, so it could not be renamed onto the rewrite domain
  either — cache extension was the only filter that could move it. The
  spread's argument is now read as an expression rather than as the start of
  a shorthand method, so these scripts minify normally. Spread in every other
  position — `{...a, b: 1}`, array literals, call arguments, rest parameters
  and destructuring — was never affected, and output for all other valid
  JavaScript is unchanged. Affects all earlier releases; fixed in
  1.16.0-rc.9. **Update recommended.**

## Action required when upgrading

- **On SELinux-enforcing EL9-family hosts, enable
  `httpd_can_network_connect`.** The stock Red Hat family policy denies the
  web server outbound network connections by default, and the module fetches
  subresources over HTTP — including from the server itself over loopback —
  so on RHEL, AlmaLinux and Rocky hosts running SELinux in Enforcing mode
  the fetcher is blocked and resources are served unoptimized. Set the
  boolean persistently: `sudo setsebool -P httpd_can_network_connect 1`.
  This is the same setting other Apache modules that fetch over HTTP
  require; it permits the web server to open outbound TCP connections, both
  loopback and external. The restriction predates this release — it applies
  to earlier versions on the same hosts — and it does not affect Debian and
  Ubuntu, which use AppArmor rather than SELinux.

- **The daemon's default cache and socket paths have changed.** The cache
  directory is now `/var/cache/pagespeed-optimizer/v1/` and the notify socket
  is now `/run/pagespeed-optimizer/notify.sock`. Earlier 1.16 release
  candidates placed both under `/var/lib/pagespeed-optimizer/`. **A server
  that sets `ModPagespeedDaemonVolumePath` and `ModPagespeedDaemonSocketPath`
  explicitly must repoint both** at the new locations. A module still pointing
  at the previous locations logs the reason at startup and runs with in-place
  optimization off. A server upgrading from 1.15, or installing fresh, sets
  nothing: the module packages now install both directives at the new
  locations (see *Packaging and platform notes*).

- **Restart the web server after upgrading.** The module packages add the web
  server's user to the daemon's group in their post-install step, and group
  membership only takes effect in a fresh web-server process.

- **The daemon's cache starts cold.** Nothing is migrated out of the previous
  cache directory and nothing is deleted from it, so the first requests after
  the upgrade re-warm in-place optimization. The previous directory can be
  removed by hand once the new cache has warmed and the server is serving
  optimized responses again.

- **Container images now bind the management API to loopback.** Deployments
  that reached the API from outside the container must set
  `PAGESPEED_API_ALLOW_REMOTE=true` together with a token. Tokens generated at
  container start are printed once to the container log; if you ship container
  logs off-host, set the tokens yourself instead.

- **Container images now run the daemon as a fixed unprivileged user
  (uid/gid 918, `pagespeed`) and share the cache directory by group.** A
  peer container that mounts the same cache volume must be a member of
  group 918 to attach — the bundled nginx image already is; any other peer
  needs `group_add: ["918"]` (or an equivalent supplementary group). On first start the
  daemon adopts an existing cache directory only if it was created by an
  earlier daemon image; anything it cannot safely own makes it stop with
  exit status 78 and a message naming the entry, so the operator can decide
  rather than the daemon guessing. Set `PAGESPEED_ADOPT_VOLUME=off` to
  refuse adoption entirely; the container then stops with exit status 78
  and names what to clean up by hand.

## Packaging and platform notes

- **The Red Hat family module rpm now ships and installs the SELinux policy
  for the optimizer daemon.** On a stock enforcing host the distribution
  policy gives the web server no access to the daemon's cache volume and
  notify socket, so in-place optimization could never turn on there. The rpm
  carries the compiled `pagespeed-optimizer` policy module and installs it
  in its post-install step: the daemon runs confined as its own
  `pagespeed_t` domain, its cache directory and runtime sockets get their
  own types (the file contexts are registered in the policy store, so they
  survive a relabel), and the web server domains get exactly the access the
  module needs — the cache volume, and the notify socket only, not the
  daemon's management sockets. Installation happens only when SELinux is
  enabled on the host — Permissive counts as enabled — and a failure there
  does not fail the package install: the module logs its degraded state at
  startup instead. Removing the module rpm removes the policy again. The deb
  packages are unchanged: Debian and Ubuntu confine with AppArmor, not
  SELinux. Module packages built without the optimizer dependency do not
  carry the policy.
- **The module packages install `pagespeed_daemon.conf`, the configuration
  that points the module at the optimizer daemon.** Debian/Ubuntu:
  `/etc/apache2/conf-available/pagespeed_daemon.conf`, enabled by the package
  with `a2enconf pagespeed_daemon` and disabled again when the package is
  removed; a dpkg conffile. Red Hat family:
  `/etc/httpd/conf.d/pagespeed_daemon.conf`, marked `%config(noreplace)`.
  The file sets `ModPagespeedDaemonSocketPath` and
  `ModPagespeedDaemonVolumePath` to the optimizer package's defaults
  (`/run/pagespeed-optimizer/notify.sock` and
  `/var/cache/pagespeed-optimizer/v1/cache`) inside
  `<IfModule pagespeed_module>`. Its name deliberately sorts after
  `pagespeed.conf`: on the Red Hat family `conf.d/*.conf` is read in name
  order and `pagespeed.conf` is the file that loads the module, so a drop-in
  sorting before it would be read while the module is not yet loaded and be
  skipped without a message. A server that already carries the two directives
  in a file of its own (for example a hand-written `pagespeed-daemon.conf`
  from an earlier candidate's instructions) keeps working: both files are
  read, and where they set the same directive the one read later — the
  packaged file, whose name sorts after — is the effective value, so
  identical values change nothing. Remove the hand-written file once the
  packaged one is in place, so there is one place to edit. A file created by
  hand earlier at the packaged file's own path is treated as a locally
  modified configuration file: on Debian/Ubuntu dpkg asks what to do with it,
  which stops an unattended upgrade at that question, so remove such a copy
  before upgrading (or install with `--force-confold` to keep it); on the Red
  Hat family the packaged copy is written beside it as
  `pagespeed_daemon.conf.rpmnew`. If the daemon is
  not running when the web server starts, in-place optimization is off for
  that web-server process and one startup line names the cause; start the
  daemon and restart the web server. To use the module's own in-place path
  instead, comment out both directives in the packaged file; the package
  manager keeps that edit across upgrades. The file is included only in
  module packages that depend on the `pagespeed-optimizer` package; a module
  package built without that dependency does not carry it.
- **The module packages join the web-server user to the `pagespeed` group in
  postinst.** With the optimizer daemon's privilege drop, the daemon's
  cache volume, notify socket and shared configuration are group-scoped
  (`0660`/`0640`, `pagespeed:pagespeed`), and the module reaches them as a
  group member. The deb packages add `www-data`, the rpm packages add `apache`
  and/or `nginx` — guarded, idempotent, and a no-op where the optimizer
  package (which creates the group) is not installed. Restart the web server
  after upgrading so the membership takes effect. Alongside this, the module
  now logs *permission denied* distinctly from *absent* when it cannot reach
  the daemon's artifacts (the permission line names the likely missing group
  membership and its one-command fix), and it checks the daemon's published
  `cache_dir_generation` against the generation it is built for: a mismatch is
  a loud handshake failure with in-place optimization off — never a silent
  attach to a layout that shares nothing — while a pre-privilege-drop daemon
  publishing no generation is tolerated as the legacy layout with one startup
  line.
- **When the serving module cannot attach to the optimizer daemon's cache
  volume, it now reports the daemon's reason and retries instead of giving up
  for the life of the worker.** Previously the log line named only the error
  class — most often *Input/output error* — and the attach was tried exactly
  once per worker process. A worker that started while the daemon was still
  coming up, or during a daemon restart, therefore left in-place optimization
  off for its entire lifetime, with nothing further in the log and requests
  still being served normally, so the only outward sign was that nothing was
  being optimized. The message now carries the reason the optimizer reports
  alongside the class, and the attach is retried on a widening backoff for
  about six minutes before giving up with a single line that says so. An
  optimizer package too old to report a reason is unaffected and logs as it
  did before.
- **Debian 11 (bullseye) packages are discontinued as of 1.16.** The bullseye
  apt suite stays available and keeps serving the final 1.15 packages
  (1.15.0+r22), so existing Debian 11 systems continue to work — they just no
  longer receive new releases. The 1.16 serving components require glibc 2.34
  or newer, which Debian 11 does not provide. To follow new releases, upgrade
  the OS to Debian 12 (bookworm) or newer; the packages for those suites are
  unchanged in name and configuration.

---

# mod_pagespeed 1.15.0+r22 Release Notes

**Release date:** 2026-08-08
**Status:** Stable

## Highlights

- **In-place optimization now serves one variant to every client, and its
  responses no longer carry a `Vary` header.** When PageSpeed optimizes an
  image at its original URL (rather than at a rewritten `.pagespeed.` URL), it
  now optimizes that image identically for every client and serves the same
  bytes to all of them. It no longer picks WebP, AVIF, a mobile quality or a
  Save-Data quality from the request, so its responses carry no `Vary: Accept`
  and no `Vary: User-Agent`, and are no longer downgraded to
  `Cache-Control: private` for Internet Explorer. They are cacheable by
  browsers, proxies and CDNs with no special configuration, and one cache
  entry now serves every client instead of one per browser capability.
  Conversion to a universally supported format still happens in place — a
  photographic PNG still becomes a JPEG when `convert_png_to_jpeg` is enabled
  — but never based on who is asking. WebP and AVIF are still selected on
  rewritten URLs, where the chosen format is part of the URL, so no `Vary`
  header is required. Image inlining into CSS is
  likewise suppressed on the in-place path: whether a browser supports `data:`
  URIs is a per-request property, so CSS optimized in place now always renders
  as the no-inlining variant, byte-identical for every client.

  This is an intermediate step, not the end state: it brings in-place
  optimization in line with the request-independent model ModPageSpeed 2.0
  uses, and future releases will continue modernizing in-place optimization
  by converging on that architecture.

  **What changes for you:** the `in_place_optimize_for_browser` filter and the
  `AllowVaryOn` and `PrivateNotVaryForIE` directives are retired. They are
  still accepted so that an existing configuration keeps loading — you will
  see a warning in the error log — but they no longer have any effect and
  should be removed. If you enabled `in_place_optimize_for_browser` (directly,
  or through the `OptimizeForBandwidth` rewrite level), images served at their
  original URLs will now be recompressed in place rather than converted to
  WebP or AVIF, so those particular responses get larger. Sites whose HTML
  PageSpeed rewrites are unaffected: the smaller WebP and AVIF variants
  continue to be served from the rewritten URLs the HTML points at. If you had
  configured a reverse proxy, CDN or Varnish instance to handle `Vary: Accept`
  or `Vary: User-Agent` on PageSpeed image responses, that configuration is no
  longer needed. One behavioral note: configurations that used
  `AllowVaryOn "None"` or `AllowVaryOn "Accept"` to keep the
  `...QualityForSaveData` settings from being applied no longer get that
  suppression — the Save-Data qualities are now used on rewritten URLs
  whenever they are configured; unset them if you do not want them. Expect a
  one-time re-optimization pass after upgrading.

- **Safari 16+ and Firefox 132+ now receive WebP on rewritten image URLs.**
  Image rewriting chooses an image's output format from the `Accept` header
  the browser sent with the page request. When that header does not list
  image formats, the browser was served the original format instead — a JPEG
  where Chrome received a WebP or an AVIF. Nothing reported an error; the
  only visible symptom was that pages weighed more in those browsers than
  they needed to. Safari 16 and later and Firefox 132 and later are now
  recognised as WebP-capable from the browser identification they send and
  receive the WebP variant, so photographic images that PageSpeed rewrites
  transfer substantially fewer bytes in those browsers.

  **What changes for you:** there is nothing to configure and no cache to
  clear. Newly eligible browsers begin requesting a format that may not have
  been produced yet, so expect a short warm-up during which they are served
  the original image while the WebP is generated in the background — the same
  behaviour as any cold cache. Existing optimized images stay valid and are
  not regenerated. AVIF is unaffected and continues to be offered only to
  browsers that ask for it by name, so these browsers receive WebP rather
  than AVIF.

- **Optimized `.pagespeed.` resources now declare
  `Cache-Control: public, immutable`.** The URL of a rewritten resource
  embeds a hash of its content — when the content changes, the URL changes —
  so the response behind a given URL can never change. The one-year `max-age`
  these resources have always carried now comes with an explicit `public` and
  the standard `immutable` directive (RFC 8246): browsers that support it
  (Firefox and Safari) skip revalidating these resources even on a
  user-triggered reload — the case where browsers otherwise revalidate every
  resource on the page despite a valid freshness lifetime — and the explicit
  `public` makes the responses cacheable on CDNs that require the token (such
  as Google Cloud CDN) without extra configuration. Other browsers and caches
  ignore the new directives, so behavior there is unchanged. The upgrade is
  applied only to responses that were already publicly cacheable: a resource
  derived from any `private`, `no-cache`, or `no-store` input keeps its
  restricted caching exactly as before, and responses served under a
  non-matching URL (for example after a stale link) keep their existing
  short, private lifetime. Responses served at the original URL by in-place
  optimization are also unchanged: they keep exactly the caching lifetime the
  origin gave them.

- **Optimized HTML no longer carries an `s-maxage` directive inviting shared
  caches to store it.** An `s-maxage` directive could survive on optimized
  HTML, allowing a shared cache to store and re-serve an optimized page that
  was intended for a single visitor. It is now stripped. Deployments using
  the downstream-cache integration (`DownstreamCachePurgeLocationPrefix` and
  related directives) are unaffected: that feature intentionally preserves
  the origin's `Cache-Control` on optimized HTML, and continues to. The same
  applies with `ModifyCachingHeaders off`, which disables all of PageSpeed's
  caching-header rewriting including this fix. `s-maxage` handling on
  non-HTML resources is unchanged.

  **What changes for you:** if you operate a shared cache in front of
  mod_pagespeed, an update is recommended.

- **The JavaScript minifier no longer emits unparseable output for valid
  JavaScript when a comment sits between `let` and its binding.** The
  tokenizer's `let` declaration lookahead skipped whitespace but not
  comments, so `let` in `let /*c*/ row …` (or `let//…` with the binding on
  the next line) was misread as an identifier. On that reading a linebreak
  after the binding looked droppable — but the output re-parses with `let` as
  a declaration keyword, where the linebreak can be required:
  `let /*c*/ row` followed by `+4;` on the next line was minified to
  `let row+4;`, a syntax error that breaks the entire script. The lookahead
  now skips `//` and `/*…*/` comments too, so the declaration is recognized
  and the linebreak is preserved. Output for valid JavaScript is unchanged;
  the fix only repairs the misread shapes. If any of your JavaScript hit
  this, an update is recommended.

---

# mod_pagespeed 1.15.0+r21 Release Notes

**Release date:** 2026-08-01
**Status:** Stable

## Highlights

- **Apache: optimization thread counts are now sized from the machine.** The
  two worker pools that do optimization work — `NumRewriteThreads` for HTML,
  CSS and JavaScript, `NumExpensiveRewriteThreads` for image transcoding — were
  meant to be sized from the server's threading model, but the MPM was asked
  about it before httpd had processed its configuration. On a distribution
  package, where the MPM is a loadable module, it answered with zeroes, the MPM
  read as non-threaded, and the server ran one thread in each pool whatever its
  hardware or configuration. On an httpd built from source with the MPM linked
  in, the same question was answered differently on the second configuration
  pass, and the server ran **four threads in each pool per child process** —
  never a chosen number, and never visible, because the line reporting it was
  emitted below the level the log was open at.

  Both directives now default to `auto`. On Apache each pool is then sized at
  half the CPUs the process is actually permitted to use, divided by the
  child-process ceiling httpd reports — `MaxRequestWorkers / ThreadsPerChild`
  on worker and event, `MaxRequestWorkers` on prefork, capped by `ServerLimit`
  in each case — and never drops below one thread. The number comes from httpd
  itself, so a configuration httpd resolves differently to the arithmetic above
  is the one that counts.

  **What changes for you:** on Apache, the counts now depend on your cores and
  your configured child-process ceiling, not on your hardware alone. Because
  that ceiling is high by default — stock `event` allows 16 child processes —
  most Apache servers resolve to one thread per pool.

  If you run a **distribution package**, that is what you were already running
  and nothing changes. **If you built httpd from source**, this is a reduction:
  four threads per pool per child becomes one per pool for a default
  configuration, because four per child across sixteen children was more
  optimization threads than such a machine has cores. If you want the old
  concurrency back, set `NumRewriteThreads` and `NumExpensiveRewriteThreads`
  explicitly — but size them against your whole server rather than one child.
  A server configured with few children on a many-core machine gets more than
  before, which is the case a fixed default could never serve. Expect somewhat
  higher CPU use while a cold cache warms where the counts went up.
  `NumRewriteThreads` and `NumExpensiveRewriteThreads` remain the opt-out and
  still override the computed value entirely; `auto` (or `0`) asks for the
  automatic sizing explicitly.

  **On nginx, Envoy and IIS the thread counts do not change.** Those ports do
  not yet report how many worker processes share the machine, and rather than
  guess a divisor and risk oversubscribing the host, the policy takes its
  minimum: one thread per pool. On nginx and Envoy that is exactly what they
  ran before. IIS is unchanged for a different reason — the IIS module sizes
  its own optimization pools and this release does not touch that code, so IIS
  keeps the counts it has always used. The directive validation and the startup
  log line below do apply to every port.

  **Before upgrading, check for a negative `NumRewriteThreads` or
  `NumExpensiveRewriteThreads`.** A negative value used to be accepted and then
  crash the server process at startup; it is now rejected when the
  configuration is read, with a message naming the directive. On Apache an
  invalid directive value is a fatal configuration error, so a negative value
  left in place will stop httpd from starting after the upgrade. Change it to
  `auto` first. An implausibly large positive value is clamped rather than
  rejected, with a warning naming both the requested and the resolved count.

  Two related fixes come with it. The CPU budget now comes from what the
  process may actually use — the CPU affinity mask, and the CPU quota on the
  process's own cgroup and its ancestors, which covers a container, a
  Kubernetes pod and a systemd unit with `CPUQuota=` alike — instead of the
  host's core count. And the resolved counts, along with the CPU budget and
  child count they were derived from, are written to the error log at startup;
  previously the line was emitted below Apache's default `LogLevel` and never
  reached the log at all. (The same line is emitted on the other ports, but
  nginx's compiled-in default `error_log` level is `error`, so on nginx it
  still takes `error_log ... warn` to see it.)

- The source tarball no longer contains the `html/` documentation archive.
  Those 82 files are the mod_pagespeed 1.0 documentation, published as the
  `/1.0/` archive on modpagespeed.com; shipping them inside a 1.15 source
  tree placed documentation for a different release next to code it does not
  describe. Nothing else changes: the archive is still published at `/1.0/`,
  and current documentation is at modpagespeed.com — 2.0 under `/docs/`,
  1.15 under `/1.1/docs/`.

- The AVIF still-image encode budget is now configurable on Apache as
  `ModPagespeedAvifTimeoutMs` (server configuration; also accepted inside a
  `<VirtualHost>`). In r20 this setting was only reachable on nginx; on Apache
  it stayed at its 5000 ms default with no way to change it. The tunable
  itself is unchanged: as in r20, a larger budget admits more images to AVIF
  and never selects a lower-quality encoder speed than configured. It only
  becomes settable on Apache now.

- Data-only `<script>` blocks (JSON-LD, plain JSON data, import maps,
  speculation rules, and templates) no longer emit a spurious "Unrecognized
  script" info message. These blocks are deliberate, non-executable markup, so
  the diagnostic was noise; genuinely unrecognized script types still log.

- IPRO recorder statistics are now accurate. `ipro_recorder_failed` counts
  genuine recording failures only (a write/inflate error or a truncated
  response). Previously it also absorbed expected outcomes — non-rewritable
  content types, error (4xx/5xx) and not-modified (304/206) responses, empty
  responses, and load- or size-limited recordings — which each now have their
  own counter (`ipro_recorder_dropped_content_type`, `ipro_recorder_error_status`,
  `ipro_recorder_skipped_transient`, `ipro_recorder_empty`, alongside the
  existing `ipro_recorder_not_cacheable`, `ipro_recorder_dropped_due_to_load`,
  and `ipro_recorder_dropped_due_to_size`). Each recorder outcome is also
  logged for diagnosis.

- A stray `;` after a rule inside an `@media` block — a common hand-authoring
  artifact, as in `@media screen { .a { color: red }; }` — no longer fails the
  stylesheet. Such sheets previously passed through whole: unminified,
  excluded from CSS combining, and skipped by `prioritize_critical_css`. They
  are now handled like any other stylesheet. Sheets that still fail to parse
  are served byte-for-byte unchanged, as before.

- `hint_preload_subresources` again hints `<script type="module">`
  subresources, now using `rel=modulepreload` in the `Link` response header it
  emits (this filter adds no markup to the page). Module scripts stopped being
  hinted in r20: the older `rel=preload; as=script` hint does not match how a
  browser fetches a module, so it could cost an extra fetch rather than save
  one. `rel=modulepreload` matches the module fetch, so the hint is usable.
  Modules carrying `integrity` or `crossorigin="use-credentials"` are left
  unhinted, because a hint for those cannot be matched reliably. Browsers that
  do not act on the hint are unaffected. Servers running mixed versions
  against a shared cache degrade cleanly: older versions skip the new cache
  entries rather than misread them.

- WebP support is now determined from the browser's `Accept` request header
  alone. Which flavours of WebP a browser could handle — lossy, lossless,
  transparent, animated — used to be decided from hand-maintained lists of
  browser version strings. Those lists had to be updated as browsers shipped
  and had gone stale: browsers whose major version number reached three digits
  (current Chrome, Edge and Opera, and Chrome on iOS) were read as incapable of
  animated WebP, and Chrome on iOS also lost lossless and alpha WebP. A browser
  that advertises WebP is now taken to support all of it, matching how AVIF has
  always been handled, so that class of staleness cannot return. Browsers that
  do not advertise WebP are unaffected. Beyond the browsers named above, the
  main beneficiary is Safari, which advertises WebP on image requests but was
  never on the old lists: with `in_place_optimize_for_browser`, Safari can now
  receive transparent and lossless WebP where those filters are enabled and it
  previously received PNG. What a given visitor gets still depends on the
  request headers, and some CDN and proxy configurations hold responses to
  lossy WebP.
  **Upgrade note: the first start after upgrading to r21 re-optimizes some
  images once**, because which WebP features a browser supports forms part of
  the image optimization cache key, and this release changes that
  determination. On a default configuration the browsers named above are the
  ones affected — a minority of visitors, or most current-browser traffic if
  you enable `convert_to_webp_animated`. Sites running
  `in_place_optimize_for_browser` additionally see it for the share of their
  traffic that the old lists never covered. Pages keep being served normally
  and re-optimization proceeds in the background, as with any cold cache; while
  the pass completes, affected images are served in their original form, so
  expect a brief rise in page weight. No purge or manual invalidation of any
  downstream proxy or CDN is required: where an image's optimized output
  changes, it is published under a new rewritten URL and the HTML is updated
  to point at it, while previously rewritten URLs keep resolving and age out
  normally.

- The legacy JavaScript minifier has been removed. The tokenizer-based
  minifier — the default since 1.10.33.0, and the only one that understands
  modern JavaScript — is now the only JavaScript minifier.
  `UseExperimentalJsMinifier` is deprecated and ignored: configurations that
  still set it start normally and log a warning naming the directive, which
  can simply be deleted. Default configurations are unaffected — they were
  already using this minifier. **Upgrade note: sites that set
  `UseExperimentalJsMinifier` explicitly re-optimize their JavaScript once
  after upgrading**; with `on` the output and the rewritten URLs are
  identical and only that one background pass is new, while with `off` the
  minified output itself changes. Pages keep being served normally and
  re-optimization proceeds in the background, as with any cold cache; while
  the pass completes, affected scripts are served in their original form, so
  expect a brief rise in page weight. No purge or manual invalidation of any
  downstream proxy or CDN is required: where a script's optimized output
  changes, it is published under a new rewritten URL and the HTML is updated
  to point at it, while previously rewritten URLs keep resolving and age out
  normally. Two things also begin working on sites that were running `off`:
  `<script type="module">` is now minified, and `include_js_source_maps` now
  produces source maps. If you generated your own `ModPagespeedLibrary`
  signatures for `canonicalize_javascript_libraries` against the legacy
  JavaScript minifier, regenerate them; until then those libraries are
  minified normally instead of canonicalized.

- Automated clients are recognised far more reliably, so the measurement data
  that drives optimization is collected from real browsers only. The list of
  known non-rendering clients had not been updated since 2013 and missed the
  entire current generation: AI assistant fetchers that retrieve a page on a
  person's behalf, agent infrastructure, and the HTTP client libraries and
  command-line tools written since. Traditional crawlers were already
  recognised. These clients no longer run the instrumentation, critical-image
  and critical-CSS beacons, so the data those beacons collect — which
  `prioritize_critical_css`, `inline_preview_images` and image prioritization
  optimize from — reflects what actual visitors render rather than what a
  non-rendering client reported. Matching is exact and case-sensitive against
  the client identifier, so ordinary browsers are unaffected. Applies to all
  supported servers. Note that `curl` and `wget` are now classified as
  automated clients: a page fetched with either for a spot check will not
  contain the beacon scripts, and lazy-loaded images will be served eagerly.

- **nginx:** a Web Bot Auth signature can now inform that decision, behind the
  new `WebBotAuthBotDetection` directive (server configuration, default off).
  With it on, a request carrying a cryptographically valid Web Bot Auth
  signature (RFC 9421) is treated as an automated client whatever identifier it
  presents — so an agent that identifies honestly is classified correctly even
  when it sends a browser's user-agent string, which no identifier list can
  detect. Only a signature that verifies counts; an absent or failed signature
  changes nothing. Requires `WebBotAuth`, the existing directive that turns
  signature verification on. Off by default, so Web Bot Auth stays observe-only
  for every existing deployment: with the new directive off, a verification
  result still only labels the request — it populates the `$x_verified_bot`
  nginx variable, which you can log or pass to your own configuration, and the
  opt-in verified-request statistics — exactly as in r20.

- `defer_javascript` no longer sends deferred markup to automated clients.
  When `defer_javascript` (or `disable_javascript`) is enabled, `<script>`
  elements are rewritten into a form only PageSpeed's client-side runtime can
  execute. A client that does not run that runtime received a page whose
  scripts never ran and whose external JavaScript was never even requested —
  script-dead markup it had no way to act on. Automated clients are now served
  the page's normal, unmodified script markup instead. This covers the filters
  that share the same gate: `defer_javascript`, `disable_javascript`,
  `defer_iframe`, `fix_reflow`, and the `support_noscript` fallback they share,
  so such a client gets clean markup rather than clean markup plus a stray
  `<noscript>` redirect banner. Browsers are unaffected, and `defer_javascript`
  remains off by default.

  This deliberately includes search-engine crawlers, which previously received
  the deferred form. They now receive the page exactly as it is authored —
  normal markup, not a degraded version of it, and without the serialized
  script execution the deferral runtime imposes. `lazyload_images` has behaved
  this way for automated clients for years. No configuration change is
  required. As with the client recognition above, an automated client that
  presents a browser's exact user-agent string is still served the deferred
  form unless a verified Web Bot Auth signature identifies it.

- **JavaScript minification: generators that yield object literals are
  minified again.** A file containing `yield {…}` — or a same-line
  `await {…}` or `for (x of {…})` — was served in its original, unminified
  form: the minifier could not rule out that the braces opened a block
  rather than the operand, and declined the whole file. On a single line
  the braces can only be the operand, so such files are now fully minified.
  The genuinely ambiguous form — a line break between the keyword and the
  brace, where the two readings differ — is still declined and served
  unmodified, as before.

- **JavaScript minification: a class with a bare field directly before a
  generator method is no longer broken by minification.** The line break
  after a bare field — `x` on its own line, followed by `*gen() {…}` — is
  what ends the field declaration; the minifier removed it, fusing the field
  and the generator method into one invalid declaration, so the minified
  script failed to parse where the original ran. The line break is now
  preserved. Static (`static x`), computed-name (`[expr]`), and private
  (`#x`) bare fields were affected the same way and are covered by the same
  fix.

- **JavaScript minification: an object literal whose generator method is
  followed by further members is minified again.** A file containing
  `{ *gen() {…}, b: 2 }` — a generator method (named anything, including
  `await` or `yield`) with a comma and another member after it — was served
  in its original, unminified form: the minifier mis-modeled the separator
  after the completed method body and declined the whole file. Such files
  are now fully minified.

- **JavaScript minification: a line break before an arrow's `=>` is now
  preserved.** JavaScript forbids a line break between an arrow head and
  its `=>`, so `a = x` followed by `=> y` on the next line is already a
  syntax error. The minifier dropped that line break and emitted `a=x=>y` —
  turning broken input into valid but different code, masking the authoring
  error. The line break is now kept, so invalid input is served as it was
  written.

- **JavaScript minification: a division operator no longer merges into a
  retained IE conditional-compilation comment.** When minification removed
  the space between a division `/` and a retained `/*@ ... @*/` comment, the
  `/` and the comment's opening `/*` fused into `//` — a line comment that
  swallowed the rest of the line and silently changed what the script
  computes, with both forms valid so nothing failed loudly. A separating
  space is now kept whenever the two would otherwise join, and the
  equivalent hazard after such a comment is guarded the same way.

- **JavaScript minification: the space between a bare `0` and a following
  property access is now kept.** `0 .toString()` minified to
  `0.toString()`, where the period is absorbed as the literal's decimal
  point, turning valid code into a script that fails to parse. The space is
  now preserved after a bare `0`; other numeric literals are unaffected.

- **JavaScript minification: the line break after a postfix `++`/`--` is no
  longer removed when it is load-bearing.** A line break separating a
  completed postfix `++`/`--` expression from a next statement that begins
  with an opening parenthesis, or with a leading-dot number such as `.5`,
  is what keeps the two statements apart: without it the code re-parses as
  a call or member access on the value just incremented, which the browser
  rejects as a syntax error — but the minifier removed it and reported
  success, so the script was served broken with nothing logged. Such line
  breaks are now preserved (including when carried inside a comment). Line
  breaks that a following binary operator genuinely continues are still
  removed, and already-correct minified output is byte-for-byte unchanged.

- **HTML parsing: the text of merged character runs is no longer held
  until end of parse.** When the parser coalesces adjacent character
  tokens into one — a routine step before the rewrite filters run — the
  token it merged away kept its copy of the text alive for the rest of the
  parse, so a text-heavy page held more peak memory than it needed to. The
  merged-away token now releases its text the moment it is retired. What
  is served is unchanged.

- The HTML parser is hardened against malformed markup, cross-porting the
  robustness fixes ModPageSpeed 2.0 accumulated for the same code. Certain
  malformed HTML could crash the worker process or trip undefined behaviour
  while a page was being parsed for rewriting. Such markup is now handled
  safely and the page is served. **Update recommended.**

  Two pieces of modern markup are now recognised where they were previously
  unknown. A page whose doctype is `<!DOCTYPE html SYSTEM
  "about:legacy-compat">` — the long form the HTML standard reserves for
  generators that cannot emit the short `<!DOCTYPE html>`, such as XSLT
  output — was classified as having an unknown doctype; it is now treated as
  HTML5 (XHTML5 for XML content types), like any other HTML5 page. And the
  `crossorigin`, `integrity` and `template` attributes and elements are now
  known keywords rather than unrecognised names, which is groundwork only:
  parsing and rewriting of pages that use them is unchanged in this release.

- **CSS: selectors with functional pseudo-classes are no longer mangled.**
  CSS minification could not represent the parenthesized arguments of
  `:where()`, `:is()`, `:not()`, `:has()`, `:nth-child()` and friends —
  common in Tailwind v4 and modern CSS resets — so it reported a selector
  error and silently dropped the argument text: `.prose :where(h2)` minified
  to `.prose :where`, a selector no browser matches. The parser now captures
  the balanced argument text verbatim and re-emits it on serialization, so
  these selectors round-trip intact. As a side effect, rulesets that were
  previously passed through byte-for-byte as opaque regions are now fully
  parsed, so their declarations are minified and their URLs rewritten like
  any other ruleset.
- **CSS: declarations with a spaced `+` addition operator are no longer
  dropped.** CSS minification silently discarded any declaration whose value
  contained a spaced `+` — `calc(1px + 2px)` or a custom property such as
  `--x: 1px + 2px` — because the CSS parser treated a `+` not directly
  attached to a number as a number-parsing error (e.g.
  `h1 { width: calc(1px + 2px); }` became `h1 {}`). The parser now lexes
  such a `+` as an operator value, so these declarations parse and
  round-trip; a `+` directly attached to a number still parses as a signed
  number. The CSS parser's regression coverage for modern constructs was
  expanded alongside this fix (ported from the 2.0 test suite): `calc()`
  with `var()` operands, calc-operand custom properties, and unicode-range
  lexing shapes.

---

# mod_pagespeed 1.15.0+r20 Release Notes

**Release date:** 2026-07-23
**Status:** Stable

## Overview

Security and correctness release for the 1.15 line, hardening output escaping,
input validation, and rewrite correctness across the HTML rewriter filters.
**Update recommended.**

The largest addition is **AVIF image support**, bringing the image path to
parity with the WebP support it has shipped for years: opt-in AVIF encoding on
Apache, nginx, and IIS, served only to browsers that advertise the format.

The release also ships a filter modernization batch: new opt-in filters for
critical images and speculation rules, revived Google Fonts CSS inlining,
Core Web Vitals reporting from the instrumentation beacon, and support for
modern JavaScript and CSS constructs that previously passed through
unoptimized.

**Provenance.** Most of the issues addressed here are long-standing defects
that originate in the upstream mod_pagespeed codebase (originally developed by
Google as open source) on which the 1.15 line is built; each was verified
against the published upstream source. A few are gaps in functionality added
more recently (Content-Security-Policy handling and stylesheet charset
fidelity). All are now fixed.

### Security

- The nginx bundled with the NuGet sidecar package and its container image is
  updated to 1.30.4, picking up the July 2026 upstream nginx security fixes —
  including CVE-2026-42533, a request-processing memory-safety defect that the
  upstream nginx advisory reports as exploited in the wild. Update recommended for sidecar deployments. If you
  build the nginx module against your own nginx, build against 1.30.4 or
  later.
- Fixed a cross-site scripting issue where crafted CSS could break out of an
  inlined `<style>` element when CSS optimization was enabled.
- Fixed a cross-site scripting issue in local-storage cache inlining where a
  crafted image attribute could inject script on repeat page views.
- Fixed a cross-site scripting issue where a crafted image `id` could inject
  script during inline-image deduplication.
- Fixed a cross-site scripting issue where a crafted image URL could be
  reflected unescaped into inline image-preview JavaScript.
- Hardened image optimization against crafted image dimensions that could
  bypass the resolution limit and trigger excessive memory use
  (denial-of-service).
- Fixed a CSS dependency-parsing defect that could misread stylesheet contents
  (out-of-bounds read / dropped `@import` rules).
- Fixed a crash on the image-spriting path that could be triggered by a
  malformed image file declaring invalid dimensions (denial-of-service). Such
  inputs are now rejected and the page is served with the original images;
  sprite sets mixing an unusable image with valid ones now sprite the valid
  subset. A related defensive guard covers the inline image-preview path,
  which is not reachable from end-user input.
- Hardened the JavaScript minifier against crafted scripts that could drive
  unbounded memory growth during parsing, exhausting server memory
  (denial-of-service). Parsing depth is now bounded; a script that exceeds the
  bound is passed through byte-for-byte unminified, which is the minifier's
  existing behavior for any input it declines to process. Ordinary
  JavaScript — including large bundles and heavily nested framework output —
  is unaffected. **Affects all 1.15 releases up to and including r19; update
  recommended for any deployment that optimizes JavaScript it does not
  control.**
- Hardened the HTML parser against crafted documents that could drive memory
  use to the size of the input regardless of configuration
  (denial-of-service). A hard ceiling now applies to how much a single HTML
  token may accumulate, independent of the configurable parse-size limit,
  whose semantics are unchanged. Documents that trip the ceiling fall back to
  being passed through rather than rewritten. **Affects all 1.15 releases up
  to and including r19; update recommended for any deployment that rewrites
  HTML it does not control.**
- Fixed a content-integrity defect where an out-of-range numeric HTML
  character reference decoded to an arbitrary, unrelated character instead of
  being rejected. Out-of-range references are now reported as a decoding
  error and the original escaped text is kept verbatim. References within the
  valid Unicode range are unaffected.
- Defense-in-depth output-escaping consistency across several rewriter filters
  (these paths are not reachable from end-user input; no action required).
- Defense-in-depth division-by-zero guard in the responsive-image sizing
  path (this path is not reachable from end-user input; no action required).
- Defense-in-depth bounds guard on a JavaScript string- and
  regular-expression-scanning path (no out-of-range access was reachable; the
  affected inputs already ended in the existing graceful error).
- Defense-in-depth null guard on an HTML tag-close path (not reachable on this
  release; the guard protects the invariant against future drift).
- Fixed a startup race in HTML keyword-table initialization where concurrent
  first-time initialization could construct the shared table twice and publish
  it without synchronization. Initialization is now thread-safe.

### Features

- **AVIF image support.** Images can now be optimized to AVIF, alongside the
  existing WebP path, on Apache, nginx, and IIS. Four new filters, all
  **opt-in**, cover the same ground WebP does:
  - `convert_jpeg_to_avif` — convert JPEG sources to AVIF.
  - `convert_to_avif_lossless` — prefer lossless AVIF where it wins
    (also the path for images with alpha).
  - `convert_to_avif_animated` — convert animated images to animated AVIF.
  - `recompress_avif` — re-encode images that are already AVIF.

  Behavior worth knowing before you enable them:
  - **AVIF is not part of `rewrite_images` or any rewrite level, by design.**
    AV1 encoding costs substantially more CPU than WebP, so folding it into
    `rewrite_images` would be a silent cost increase for every existing
    deployment on upgrade. Enable the filters you want explicitly.
  - AVIF is served only to browsers that advertise it (`Accept: image/avif`).
    There is no user-agent allowlist: the request header alone decides.
    Clients that do not advertise AVIF keep getting the WebP or original-format
    result exactly as before.
  - The encoder picks the **smaller** of the AVIF, WebP, and original outputs
    per image, so enabling AVIF cannot make an image larger; if AVIF encoding
    fails or times out, the rewrite falls back through WebP to the original
    format rather than failing the image.
  - EXIF, ICC color profiles, and XMP are carried across AVIF re-encoding
    under the existing metadata-retention options. Images carrying a C2PA
    content-provenance manifest are **skipped, never stripped** — such images
    are served as authored.
  - Because AV1 encoding is slow relative to WebP, every still-image encode is
    admitted against a time budget (`AvifTimeoutMs`, default 5000 ms) before it
    starts, and the encoder speed is derived from that budget and the image's
    pixel count: a larger budget admits more images and never selects a
    lower-quality speed than configured. Images that cannot fit the budget even
    at the fastest speed are left to the WebP/original path. An absolute
    100-megapixel ceiling applies regardless of budget.
  - **Known limitation, animated AVIF:** that budget-derived speed selection
    applies to **still images only**. An animated sequence always encodes at
    the configured encoder speed, so animated AVIF encodes cost considerably
    more per image than stills and do not get faster when `AvifTimeoutMs` is
    lowered — a long animated encode is bounded by the abort applied between
    frames rather than by the budget. Account for this before enabling
    `convert_to_avif_animated` over a large animated-image inventory. A future
    release is expected to extend budget-derived speed selection to animated
    sequences.
  - The module now links the AV1 encoder and decoder, so the installed module
    is **appreciably larger** than in r19. Plan package and disk footprint
    accordingly.
  - A full family of `image_avif_*` statistics (rewrites, per-source-format
    timeouts, budget overruns, and success/failure timings) is registered
    automatically, so encode failures and timeouts are visible on the
    statistics page.
- New opt-in filter `prioritize_critical_images`: sets `fetchpriority="high"`
  on the first two images the critical-images beacon has reported above the
  fold, so the browser front-loads the fetches that determine Largest
  Contentful Paint. The filter is a strict no-op without beacon data (a wrong
  guess would prioritize a below-the-fold image at the LCP image's expense),
  an author-supplied `fetchpriority` always wins, and it backs off on
  `Save-Data` requests, AMP documents, and disallowed URLs. It rewrites
  attributes only and injects no scripts; enabling it also turns on
  critical-images beaconing. It is not part of any rewrite level's filter set
  — enable it explicitly.
- New opt-in filter `insert_speculation_rules`: injects a same-origin prefetch
  ruleset (`<script type="speculationrules">`) so supporting browsers prefetch
  a link as the user starts interacting with it; other browsers ignore the
  tag. The filter backs off when the page already carries its own ruleset,
  when a Content-Security-Policy forbids inline scripts, on non-200,
  cookie-setting, or `no-store` responses, and on AMP documents. It is not
  part of any rewrite level's filter set — enable it explicitly.
- Google Fonts CSS inlining is revived: the default size cap
  (`GoogleFontCssInlineMaxBytes`) rises from 3 KiB to 48 KiB. Real Font
  Service responses run ~6–15 KiB, so the old cap rejected essentially every
  one and the filter never fired. A scheme-qualified
  `<link rel="preconnect" href="…://fonts.gstatic.com" crossorigin>` hint is
  now emitted ahead of the first recognized font stylesheet, whether the
  loader CSS ends up inlined or not, unless the author already warms that host
  with a usable `crossorigin` preconnect. **Upgrade note:** "not inlined"
  verdicts cached under the old cap keep applying until they expire (up to a
  day), so inlining ramps up as the cache re-warms.
- `hint_preload_subresources` now emits font preload hints (`rel=preload;
  as=font; crossorigin`, up to four per page) harvested from `@font-face`
  rules in the page's collected CSS. Fonts are discovered two hops late (HTML,
  then CSS, then the font file), so a hint saves the longest fetch chain.
  Harvesting is deliberately conservative: woff2 sources only, only faces
  gated to media needed to render, and only faces whose `unicode-range` covers
  printable ASCII. Fonts referenced only from `@import`ed stylesheets are
  collected once `flatten_css_imports` is enabled. Fleets running mixed
  versions against a shared cache degrade cleanly: older binaries skip the new
  cache entries.
- The instrumentation beacon now reports Core Web Vitals — LCP, CLS, and INP —
  plus navigation timing, collected with `PerformanceObserver` and sent in a
  single `sendBeacon` POST when the page is hidden. This replaces the legacy
  on-load image GET and the `beforeunload` beacon; the `beforeunload` handler
  disabled the browser's back/forward cache, so instrumented pages are
  eligible for it again, and a visit restored from it is measured and
  beaconed as its own page view. Four new histograms (LCP, CLS, INP, TTFB)
  appear on the admin console automatically, and beacons sent by pages cached
  before the upgrade are still accepted. `ReportUnloadTime` is deprecated to a
  no-op.
- The tokenizer-based JavaScript minifier (`UseExperimentalJsMinifier`) now
  handles modern syntax — `??`, `??=`, `?.`, optional catch binding,
  destructuring declarations, `super`, dynamic `import()`/`import.meta`, and
  module statement forms — where it previously rejected most ES2015+ input and
  silently passed modern bundles through unminified. Input it still cannot
  model keeps its original bytes, as before.
- `<script type="module">` is now a first-class script kind; previously every
  JavaScript filter skipped module scripts. `rewrite_javascript` minifies them
  (tokenizer-based minifier only), preserving import specifiers and the
  resource directory so relative imports keep resolving. Combining treats a
  module as a barrier — scripts on either side still combine among themselves
  — and inlining, outlining, and disabling leave modules alone, since those
  rewrites would change import resolution or execution timing. Modules are
  never relocated to another host by rewriting or cache extension (their
  fetches are CORS-mode) and are never substituted by library
  canonicalization.
- CSS inside `@supports`, `@layer`, and `@container` blocks, and media queries
  using level-4 range syntax such as `(width >= 768px)`, previously failed to
  parse — so everything inside them passed through unminified and unoptimized,
  which for framework bundles that wrap the whole stylesheet in `@layer` meant
  the entire file. These constructs now parse: such stylesheets minify, images
  referenced inside the blocks are rewritten, inlined, and cache-extended like
  any others, and `prioritize_critical_css` collects and inlines critical
  selectors inside them while preserving `@layer` cascade order. Sheets that
  still fail to parse are served byte-for-byte unchanged, as before.
- `insert_dns_prefetch` now emits `<link rel="preconnect">` for the first two
  domains of its stable-domain list (dns-prefetch for the rest): preconnect
  warms the whole connection (DNS + TCP + TLS) where dns-prefetch only
  resolves the name. Preconnect hints are scheme-qualified and keep
  non-default ports, and the filter no longer emits hints an author already
  provides. The legacy IE9-only `rel=prefetch` variant is removed. **Rollout
  note for mixed-version fleets sharing a cache:** until the affected
  property-cache entries expire, an older binary reading entries written by
  this version can emit malformed preconnect hrefs of the form
  `//https://host`, which browsers ignore.
- `prioritize_critical_images` and native-mode `lazyload_images` now handle
  images that use `srcset` without a `src` attribute: the beacon reports the
  candidate the browser actually displays, beacon-critical candidates get
  `fetchpriority="high"`, and the rest are lazy-loaded under the same
  first-image LCP protection as `src` images, honoring author
  `loading`/`fetchpriority`/`decoding` attributes.

### Correctness

- Fixed a Google Analytics snippet-detection bug where analytics markup could
  be misidentified across requests, leading to missing analytics on some pages.
- Under a strict Content-Security-Policy that permits inline styles but not
  inline scripts, critical-CSS prioritization could render pages with the
  non-critical styles missing; such pages are now left unchanged.
  **Update recommended for sites served with a Content-Security-Policy.**
- Fixed a text-integrity issue where an external stylesheet with no declared
  character set and non-ASCII content could be inlined with garbled bytes;
  such stylesheets are now left unchanged.
- Fixed an input-handling defect where images with extreme author-specified
  dimensions could produce an invalid responsive-image candidate.
- CSS minification could incorrectly strip units from zero terms inside the
  math functions `calc()`, `-webkit-calc`, `min()`, `max()`, and `clamp()` —
  after any nested function such as `var()` (e.g. `calc(var(--x) - 0px)`
  became `calc(var(--x) - 0)`), and throughout `min()`/`max()`/`clamp()`/
  `-webkit-calc` themselves — producing invalid CSS that browsers drop.
  Math-function context is now recognized for all of these functions and
  preserved across nesting.
- `combine_javascript` now requires the Content-Security-Policy to permit
  inline scripts before combining, not just `unsafe-eval`. The filter replaces
  script tags with small inline bootstrap scripts; under policies such as
  `unsafe-eval` without `unsafe-inline` (or `strict-dynamic`/nonce-based
  policies) the combined scripts loaded but never executed. Affected pages now
  keep their original, working script tags.
  **Update recommended for sites served with a Content-Security-Policy.**
- Fixed a `Vary` header merge defect in in-place optimization: when a response
  already carried one `Vary` token (such as `Accept`), another needed token
  (such as `User-Agent` or `Save-Data`) was not added, so a downstream cache
  could serve the wrong variant of a resource. Tokens are now merged
  individually; existing tokens are never removed or duplicated.
- Fixed a class of defects in the tokenizer-based JavaScript minifier
  (`UseExperimentalJsMinifier`) that fused valid statements into a syntax
  error: a line opening with `(` or a regular-expression literal following an
  `import`/`export` declaration, a plain `let`/`var` declaration, or a
  block-bodied arrow function could be joined onto the previous line when the
  source relied on automatic semicolon insertion. These declaration boundaries
  are now modeled; input the minifier cannot model is still passed through
  byte-for-byte.
- Both JavaScript minifiers now treat a block comment containing a line break
  as a line break, as the language specification requires. Previously such a
  comment was collapsed to a plain space, so a statement boundary that relied
  on it disappeared: code of the shape `return/*<newline>*/x` was minified to
  `return x`, silently changing what the script returned, and comparable
  inputs were fused into outright syntax errors. Conditional-compilation
  comments are still retained verbatim.
- Pages that combine a `<base>` element with a Content-Security-Policy
  `base-uri` directive are no longer excluded from optimization outright.
  Where the policy provably neutralizes every `<base>` element (`base-uri
  'none'` or an empty source list), the browser ignores the tag, so it cannot
  affect relative-URL resolution and rewriting now proceeds. Any `base-uri`
  value that could still match a `<base>` — `'self'`, host or scheme lists,
  `*` — backs off exactly as before, as do pages with no such directive.
  Strict policies of this shape previously paid a rewriting penalty for being
  strict.
- IIS: fixed a use-after-free in the server's internal fetcher when a request
  completed synchronously, which could crash the worker process. Deletion of
  the completed fetch is now deferred until the originating call has fully
  returned.
- Admin console: license management controls are no longer hidden when the
  global admin console is served at a renamed path. The console now trusts the
  authoritative flag the server already returns instead of inferring the answer
  from the URL. Server-side enforcement was never affected — control
  visibility was the only thing wrong.
- Scripts carrying Subresource Integrity (`integrity=`) are now left untouched
  by JavaScript rewriting and minification (`rewrite_javascript`), by
  combining (an integrity-bearing script acts as a barrier; scripts on either
  side still combine among themselves), by outlining of inline scripts, and —
  stylesheets included — by cache extension when it would relocate the
  resource to another host (domain sharding or mapping). Previously such a
  rewrite changed or moved the bytes so the hash no longer matched, and the
  browser blocked a resource that was valid as authored.
- `inline_javascript` no longer inlines external scripts carrying `async` or
  `defer`: those attributes are ignored on inline scripts, so inlining
  silently turned a deferred script into a parser-blocking one that ran
  mid-parse, out of order. Scripts carrying only one of the `for`/`event`
  attribute pair — which per HTML5 never execute — are likewise left alone by
  inlining and combining, where previously the rewrite made them run.
- HTML responses whose bytes depend on the `Save-Data` request header now
  carry `Vary: Save-Data`, so a downstream cache cannot serve the data-saver
  variant to a full-data client or vice versa. Existing `Vary` tokens are
  preserved.
- CSS minification now recognizes the math functions `calc()`, `min()`,
  `max()`, and `clamp()` case-insensitively, as the specification requires;
  uppercase or mixed-case forms (e.g. `CALC(100% - 0px)`) previously had
  units incorrectly stripped from zero terms, producing invalid CSS that
  browsers drop.
- Stylesheets containing an `@import` rule that uses syntax the CSS parser
  does not understand — such as cascade layers
  (`@import url(x) layer(base);`) or other unrecognized import syntax — are
  no longer import-flattened, a
  transformation that could drop or reorder rules. Other optimizations
  (minification, image rewriting) still apply to such stylesheets.
- A stylesheet whose only encoding declaration is a leading `@charset` rule
  could lose that declaration when import-flattening was enabled but no
  imports were inlined (including results served from the flatten cache),
  leaving the browser to guess the encoding of non-ASCII content. The
  declaration is now preserved in that case; stylesheets that do have imports
  inlined keep the standards-required behavior of dropping it. Note that an
  already-minified stylesheet with no imports that carries `@charset` now
  serializes byte-identically, so under the default configuration its rewrite
  is dropped as a no-op — including any in-CSS image rewrites it previously
  kept alive.
- CSS scanning now recognizes `URL()` and `@IMPORT` case-insensitively, as
  the specification requires. Uppercase references were previously invisible
  to URL rebasing when stylesheets were combined, inlined, or outlined, and
  to URL rewriting inside style attributes, which could leave stale or
  unexpectedly relative URLs in place.
- Fixed a `local_storage_cache` defect where unavailable or failing browser
  storage (for example in some private-browsing modes) made an inlined
  resource disappear from the page entirely — and could break every inlined
  resource on the page — instead of falling back to the network. Inlining
  now degrades gracefully. The cookie that records which resources a browser
  already holds in local storage is now scoped to the whole site (`path=/`)
  instead of the current page's directory, so the server recognizes them
  site-wide.
- Removed an obsolete Firefox workaround from `defer_javascript` that ran
  deferred inline scripts through a `data:` URL (for a Firefox bug fixed in
  2013). Content-Security-Policy rules that permit inline scripts do not
  permit `data:` script URLs, so under such policies every deferred inline
  script was blocked on Firefox and the page broke.
- `cache_partial_html` no longer triggers the no-script redirect machinery
  for clients without JavaScript: like `defer_iframe`, the filter name is
  still accepted for configuration compatibility but has no rewriting
  effect, so it must not mark pages as requiring script execution.
- `elide_attributes` now also elides values matching current-HTML defaults
  in HTML5 documents — `loading=eager`, `decoding=auto`, and
  `fetchpriority=auto` on images, `media=all` on stylesheet links, and
  `fetchpriority=auto` on links and scripts — and strips values from the
  modern boolean attributes `open` (dialog), `disabled` (fieldset),
  `allowfullscreen` (iframe), and `playsinline` (video). Entries for
  long-dead markup (`command`, `keygen`, `seamless`, and similar) were
  removed and no longer alter such elements.
- `remove_quotes` now also strips quotes from attribute values containing
  `/`, so most URL-valued attributes (such as `href="/foo/bar"`) are emitted
  unquoted. Values ending in `/` are kept unambiguous by the output writer's
  existing guard.
- The canonical link inserted by the no-script redirect handling is now built
  as a real element. Output is unchanged under the default configuration;
  attribute-level filters such as `remove_quotes` now apply to it
  consistently, as they do to all other elements.
- Fixed a diagnostic message in low-resolution image resizing that printed
  the target width twice instead of width×height.

### Statistics

- `show_ads_snippets_not_converted` now reflects recognized-but-unconverted
  AdSense snippets (it previously always reported 0).
- `num_js_inlined` no longer over-counts scripts that are intentionally left
  external in XHTML documents.
- Fixed a rare corruption of the image byte-savings counter that could occur
  under a non-default configuration where an optimized image ended up larger
  than its input.
- The reported page-load time (the Beacon Reported Load Time histogram and the
  `total_page_load_ms` average) is now measured from navigation start, so it
  additionally includes DNS, connection setup, and time to first byte. The
  histogram steps up once at rollout; this is a measurement change, not a site
  regression.
- Telemetry for scripts skipped by administrator configuration no longer
  records them as author opt-outs (`has_pagespeed_no_defer`), matching the
  module-script and CSP-backoff paths.
- `flatten_imports_unparseable_import` counts stylesheets for which
  import-flattening was declined because an `@import` rule uses syntax the
  CSS parser does not understand (such as cascade layers or other
  unrecognized import syntax).
- The `image_ongoing_rewrites` gauge no longer leaks a count on a failure
  path that could not be triggered in practice (defensive fix).
- Histogram percentiles (median, 90th, 95th, 99th) are no longer reported as a
  `-5000` no-data placeholder when a histogram has too few samples to estimate
  them. The cells are now rendered empty instead — for the raw `/histograms`
  output as well as the admin console, which previously hid the placeholder for
  itself only. Anything scraping `/histograms` should expect an empty value
  rather than `-5000`.
- Latency and duration statistics (HTTP cache lookup and insert, cache hit and
  insert, fetch, and backend first-byte latency) are now measured against a
  monotonic clock. A backward step of the system wall clock — from a time
  sync, a hypervisor, or a misbehaving time daemon — previously produced
  negative recorded durations. Absolute timestamps used for HTTP `Date`
  headers and for cache freshness are deliberately still taken from the wall
  clock and are unaffected.
- New `image_avif_*` statistics cover AVIF rewrites, per-source-format encode
  timeouts, budget overruns, and success/failure timings.

### Configuration

- New AVIF options, mirroring their WebP counterparts: `AvifRecompressionQuality`
  (default 60), `AvifRecompressionQualityForSmallScreens` (50),
  `AvifAnimatedRecompressionQuality` (50), `AvifQualityForSaveData` (45), and
  `AvifTimeoutMs` (5000). They take effect only when one of the AVIF filters is
  enabled; see the AVIF entry under Features.
  - Note on `AvifTimeoutMs` in r20: on nginx it is settable in the `http`
    block (`pagespeed AvifTimeoutMs 3000;`), but it is not exposed as an
    Apache `ModPagespeed*` directive in r20, so on Apache it stays at its
    default. This is corrected in r21, where `ModPagespeedAvifTimeoutMs`
    becomes available in the server configuration.
- **IIS: `pagespeed.config` now has a single, documented resolution order.**
  The module previously probed the configuration locations independently from
  several code paths, so when the installed copies diverged, editing one of
  them could appear to have no effect at all. All paths now use one resolver,
  with this precedence (lowest first; the last file that defines a setting
  wins):
  1. `%ProgramData%\We-Amp\PageSpeed\pagespeed.config` — machine-global base.
  2. `%ProgramData%\We-Amp\IISWebSpeed\pagespeed.config` — legacy fallback,
     for upgrades from IISpeed.
  3. `<site physical path>\pagespeed.config` — per-site override,
     authoritative when present.

  Within each location `pagespeed.config` is still preferred over the legacy
  `iiswebspeed.config`. **For a standard single-site installation, behavior is
  unchanged** — this matches what request handling already did. On startup the
  module now logs which configuration is in effect and warns when several
  configuration files exist with differing contents, which is the diagnostic
  for the "my edit did nothing" case.
- New option `AsyncMetadataL2Writes` (default **off**). When enabled, writes to
  the disk-backed second tier of the metadata cache are deferred to a
  background worker instead of running on the rewrite-completion path, so slow
  disk write latency no longer amplifies into serving-throughput loss and
  tail-latency spikes during a cache-populating miss storm. Reads stay
  synchronous. With the option off, behavior is identical to previous
  releases. Enabling it is safe by construction — served content is
  content-hash-addressed, so a deferred write can at worst cost a
  re-optimization, never wrong or stale bytes — but it is default-off this
  release while it accrues production soak.
- The Universal Analytics filters are deprecated — the service stopped
  processing hits in July 2023, so the trackers these filters inject or
  rewrite reported to a discontinued service. Enabling `insert_ga` or setting
  `AnalyticsID` logs a deprecation warning at configuration load (disabling
  stays silent), and `make_google_analytics_async` is now a no-op whose name
  still parses, so existing configurations keep loading. Experiments no longer
  auto-enable `insert_ga`: the A/B framework keeps variant assignment (the
  `PageSpeedExperiment` cookie) and the experiment id in the instrumentation
  beacon, reporting is bring-your-own-analytics, and an experiment spec can
  still opt in explicitly with `enable=insert_ga`.
- `defer_iframe` is deprecated: the filter name was accepted but had no effect
  on its own (iframe deferral is built into `defer_javascript` and
  `disable_javascript`). The name still parses for compatibility, logs a
  deprecation warning at configuration load, and no longer triggers the
  no-script redirect machinery. Configurations using `defer_iframe` can simply
  remove it.
- The legacy JavaScript minifier is deprecated: it remains available this
  release via `UseExperimentalJsMinifier off`, but explicitly selecting it
  logs a deprecation warning at configuration load, and it will be removed in
  a future release. The tokenizer-based minifier (the default since
  1.10.33.0) now minifies modern JavaScript it previously passed through
  unoptimized, backed by a stress corpus of real-world, bundled, and
  synthetic JavaScript: full coverage, with zero parse, semantic, or
  idempotence failures.
- The experimental gRPC "central controller" was removed, along with its
  dedicated controller process and the gRPC build dependency. The
  `ExperimentalCentralControllerPort`, `ExperimentalPopularityContestMaxInFlight`,
  and `ExperimentalPopularityContestMaxQueueSize` options are deprecated: they
  still parse for compatibility but are ignored, and log a deprecation warning
  when set. There is no behavior change for configurations that did not set
  these options — the default work-bound expensive-operation throttling and
  named-lock rewrite scheduling are unchanged. The controller's
  experimental-only statistics counters (`num_rewrites_requested`,
  `num_rewrites_succeeded`, `num_rewrites_failed`, the popularity-contest and
  queued-controller gauges, and `controller_reconnect_time`) are no longer
  registered; they read as zero under default configurations, so dashboards
  scraping them will see them go missing rather than zero.
- Domain sharding (`ShardDomain`) is deprecated: it is an HTTP/1-era
  workaround that hurts performance with HTTP/2 and HTTP/3, which multiplex
  over a single connection. The directive still works for compatibility but
  logs a deprecation warning, deduplicated to at most once per process per
  shard declaration. Configurations using `ShardDomain` can simply remove
  the directive.
- The long-inert filters `div_structure`, `explicit_close_tags`,
  `mobilize_precompute`, `split_html`, `split_html_helper`, and
  `flush_subresources` are deprecated: the names still parse for
  compatibility and log a deprecation warning at configuration load but have
  no effect. (`flush_subresources` also no longer adds head-section domains
  to the `insert_dns_prefetch` hint list.) Configurations using them can
  simply remove them.
- `ForbidFilters` now also gates previously-rewritten URLs carrying the
  shared cache-extension (`.pagespeed.ce.`) and image (`.pagespeed.ic.`)
  markers: such URLs are no longer served once every filter that can produce
  them is forbidden. Previously, forbidding those filters stopped new
  rewrites but could not stop already-rewritten URLs from being served.

## Platform Support

| Platform | Module | Status |
|----------|--------|--------|
| **Apache 2.4+** | `mod_pagespeed.so` | Stable |
| **Nginx 1.26+** | `ngx_pagespeed_module.so` | Stable |
| **IIS 10+** | `pagespeed_iis.dll` | Stable |

---

# mod_pagespeed 1.15.0+r19 Release Notes

**Release date:** 2026-07-17
**Status:** Stable

## Overview

Cache upgrade-safety release, plus zero-copy serving corrections. Update
recommended.

## Highlights

### Caching: version-safe cache files

- The cache now lives in a file fingerprinted by the bundled cache library's
  on-disk format version — not the mod_pagespeed release version. Format
  changes are anticipated to be infrequent, so most future upgrades will keep
  the cache warm. When the format does change (as it does in this release),
  old and new worker processes never open the same file, which removes a class
  of cache-corruption risk during upgrades, when both could briefly overlap on
  one cache file.
- **Upgrade note: the first start after upgrading to r19 begins with a cold
  cache.** Pages keep being served normally and re-optimization proceeds in the
  background, as with any cold cache.
- The previous version's cache file is left on disk untouched, so **rolling
  back to the previous package is warm** — it finds its cache exactly as it
  left it. Once you are confident you will not roll back, you can delete the
  older files in the cache directory to reclaim disk. Nothing is deleted
  automatically. (Cache files are sparse; apparent size overstates actual disk
  use.)
- Fixed: when a cache-directory hash bucket filled up entirely with
  current-version entries, new writes to that bucket were silently dropped (the
  entry was simply never cached, so affected resources were re-optimized on
  every request). Writes now land by evicting an existing entry, and a new
  `bucket_full_evictions` statistic makes the condition observable. The effect
  was most likely during upgrade-day write storms into a cold cache.

### Zero-copy serving (opt-in, now available on all three platforms)

- Cached resources can be served directly from the memory-mapped cache without
  copying the payload — available on nginx, Apache, and IIS.
- A correction to the r18 notes: they described zero-copy serving as on by
  default on nginx, but common configurations silently made every request
  ineligible, so it rarely engaged. That defect is fixed — and with r19 the
  feature is uniformly **opt-in on every platform** while it accrues production
  soak. On-by-default is planned for a future revision.
- To enable it:
  - nginx: `pagespeed CycloneZeroCopy on;`
  - Apache: `ModPagespeedCycloneZeroCopy on` and
    `ModPagespeedCycloneZeroCopyServe on`
  - IIS: `pagespeed CycloneZeroCopy on` and `pagespeed CycloneZeroCopyServe on`
- A new `zerocopy_serve_ineligible` statistic counts requests that fell back to
  copied serving, and a one-time log message explains the first fallback (on
  Apache this message needs `LogLevel info`; the statistic is always on).

### Performance and reliability

- The bundled cache library gains a lock-free read path — cache hits no longer
  take a lock — and no longer syncs to disk on every cache write (durability is
  periodic, and the power-loss window stays bounded), plus a hardening batch
  covering crash recovery and startup edge cases. Under write-heavy load,
  removing the per-write disk sync measured an order of magnitude higher
  sustained throughput in internal testing.
- Memory-mapped cache reads are verified before being promoted into the
  in-memory tier, hardening the serving path against torn or damaged entries.
- IIS: fixed a defect where optimization of a site's own sub-resources (CSS,
  JavaScript, images) could fail to converge on machines whose name resolution
  prefers the IPv6 loopback — pages then kept serving their original resources
  for minutes at a time. The server's internal fetches now pin the loopback
  address family explicitly and fall back to the other family automatically.
- Windows/IIS: cache-invalidation updates (purge requests) after the first one
  were silently discarded — the on-disk purge state never advanced, so later
  purges did not take effect across restarts or between worker processes.
  Atomic file replacement on Windows now works as intended and purges apply
  reliably.
- Windows/IIS: a cross-process guard now prevents one worker process from
  resetting a shared cache file while another process still has it mapped,
  closing a corruption window in multi-worker setups; two new statistics
  (`resets_gate_verified`, `resets_under_degraded_gate`) make gate health
  observable.
- IIS: fixed a race in the server's internal fetcher where a sub-resource fetch
  could be spuriously canceled just after its response had arrived. Because a
  failed internal fetch is remembered for several minutes, a single spurious
  abort could stall re-optimization of the affected resource well beyond the
  moment of failure, surfacing as intermittent optimization stalls.
- Fixed on all three platforms: behind a TLS-terminating proxy (when the
  `X-Forwarded-Proto` header is honored), the server's internal fetches for a
  page's own sub-resources combined the page's `https` scheme with the
  plain-HTTP listener port — a connection that could never succeed — so the
  affected CSS, JavaScript, and images were repeatedly re-fetched and never
  optimized. Internal fetches now use the protocol the listener actually
  speaks.
- Cache write-failure warnings are now rate-limited, so a persistent storage
  condition cannot flood the error log.
- The legacy JavaScript minifier (used when `UseExperimentalJsMinifier` is off)
  now minifies files containing ES2015 template literals; r18 passed such files
  through unmodified, r19 optimizes them.

### Experimental

- The native fetcher (`UseNativeFetcher`, nginx) remains off by default. Native
  HTTPS support has been introduced, so the fetcher can now retrieve `https://`
  resources directly. Enabling it requires a `resolver` directive in the nginx
  configuration.

## Platform Support

| Platform | Module | Status |
|----------|--------|--------|
| **Apache 2.4+** | `mod_pagespeed.so` | Stable |
| **Nginx 1.26+** | `ngx_pagespeed_module.so` | Stable |
| **IIS 10+** | `pagespeed_iis.dll` | Stable |

---

# mod_pagespeed 1.15.0+r18 Release Notes

**Release date:** 2026-07-11
**Status:** Stable

## Overview

Performance, caching, and correctness release for the 1.15 line, with security
hardening across input validation and output escaping. Update recommended.

## Highlights

### Performance

- Cached resources are now served with far less copying. Cache hits are
  served from the memory-mapped cache by reference (`CycloneZeroCopyServe`) —
  on by default on nginx, and an experimental opt-in on Apache and IIS — and
  an experimental fully zero-copy serve mode (`CycloneZeroCopy`, off by
  default) is available. Apache additionally streams optimized resource
  responses instead of double-buffering them, and nginx serves cached
  responses on HTTP/2 and HTTP/3 through a bounded copy ring.
- The default file cache size is raised to 1 GB.

### Caching

- Metadata and page-property cache entries are now stored in a dedicated
  small-object volume on file caches of ~256 MB or larger, keeping them warm
  across restarts independent of payload traffic. **Upgrade note: the first
  restart after upgrading rebuilds the payload cache once** on caches at or
  above that size (re-optimization proceeds normally from a cold payload
  cache; metadata is unaffected). Set `FileCacheSmallTierPercent 0` to
  disable.
- The cache's RAM tier is now sized independently of
  `LRUCacheKbPerProcess` via the new `CycloneRamCacheKb` directive
  (default 0: disabled — memory-mapped cache hits are already served from
  page cache).
- New cache observability counters on the admin console's caches page.

### Correctness and configuration

Configuration validation is stricter in this release; previously-accepted
invalid configurations may now fail to load, which is intentional:

- An invalid filter name in `?PageSpeedFilters=` now consistently rejects the
  whole query (rejection was previously position-dependent).
- Out-of-range values for bounded options now fail configuration load instead
  of being silently accepted: image qualities (-1..100), progressive JPEG
  scans (-1..10), `RewriteRandomDropPercentage` (0..100),
  `HttpCacheCompressionLevel` (-1..9).
- The `AddResourceHeader` limit of 20 headers is enforced exactly.
- Directive and option-scope matching is now case-consistent across all
  server ports, so scope enforcement can no longer be sidestepped by casing.
- The legacy JavaScript minifier (used when `UseExperimentalJsMinifier` is
  off) now passes files containing template literals through unmodified
  instead of corrupting them.

### Critical CSS and Content-Security-Policy

- `prioritize_critical_css` and other script-injecting filters now honor a
  restrictive Content-Security-Policy when `HonorCsp` is enabled, backing off
  instead of injecting scripts the policy would block, and the CSP policy
  engine received a set of correctness fixes.
- Inlined critical CSS preserves stylesheet charset fidelity and link
  attributes, and handles `@import`/`@keyframes` rules correctly.
- The critical-CSS beacon is viewport-aware, and beacon truncation is now
  observable in statistics instead of silently starving extraction.
- `lazyload_images` gains a native mode that emits `loading="lazy"` on
  below-the-fold images instead of injecting the JavaScript loader.

### IIS

- Fixed a defect in the IIS loopback fetcher where a sub-resource fetch that
  completed asynchronously could be treated as an empty response, suppressing
  optimization of the parent page for five minutes at a time — pages were
  intermittently served in their original form. Update recommended for IIS
  deployments.
- Configuration parsing is hardened: a malformed configuration line can no
  longer crash the module at startup, unknown options are reported instead of
  silently ignored, and option scoping is now enforced on IIS as on the other
  ports.

### Security hardening

This release hardens input validation and output escaping across the
rewriter, beacon handling, and configuration parsing. The bundled HTTPS
fetch library is updated to curl 8.21.0, which addresses a batch of
recently published curl vulnerabilities. No exploitation is known; update
recommended.

### Reliability

- The bundled Cyclone cache library is updated: deterministic teardown,
  key-verified directory election (a rare collision can no longer associate a
  cache entry with the wrong key), periodic directory sync for a tighter
  power-loss window (including on Windows), a fix for a startup race where
  multiple server processes opening the cache concurrently could corrupt or
  spuriously fail cache initialization (recovery after a crash during cache
  creation is now automatic), and roughly 4 MB less memory per cache stripe.
- A worker-pool sequence could be recycled while work was still queued;
  scheduler alarms are now driven from the event loop on nginx; the
  experimental native fetcher (`UseNativeFetcher`) gains native TLS support.
- Admin console reliability and usability pass.

## Platform Support

| Platform | Module | Status |
|----------|--------|--------|
| **Apache 2.4+** | `mod_pagespeed.so` | Stable |
| **Nginx 1.26+** | `ngx_pagespeed_module.so` | Stable |
| **IIS 10+** | `pagespeed_iis.dll` | Stable |

---

# mod_pagespeed 1.15.0 Release Notes

**Release date:** 2026-06-01
**Status:** Stable

## Overview

mod_pagespeed 1.15.0 renumbers the maintained Apache-lineage line from 1.1 to
1.15. 1.15 is the direct successor to Google's final mod_pagespeed
release (1.14.36.1) and reads as the newest maintained build on the package and
version surfaces (dnf/yum/apt, WHM EasyApache 4) where the prior "1.1" numbering
looked older than Google's line.

This is a version-identity change: there is **no functional change** from the
1.1.0 line. Package names (`mod-pagespeed`, `nginx-module-pagespeed`,
`ea-apache24-mod_pagespeed`) and repository channels are unchanged, so existing
install commands keep working. The `X-Mod-Pagespeed` response header now reports
`1.15.0.0`. For the full change history see [CHANGELOG.md](CHANGELOG.md).

---

_Historical release notes for earlier releases follow._

# mod_pagespeed 1.1.0-beta.1 Release Notes

**Release date:** 2026-02-25
**Status:** Pre-release (beta)

## Overview

This is the first release of mod_pagespeed under We-Amp stewardship. The
codebase has been extensively modernized: new build system (Bazel 7.x),
modern C++ (C++20/23), and three new deployment platforms alongside the
original Apache module.

## Platform Support

| Platform | Module | Status | Tested |
|----------|--------|--------|--------|
| **Apache 2.4+** | `mod_pagespeed.so` | Stable | 195 pass, 14 skip |
| **Nginx 1.26/1.27** | `ngx_pagespeed_module.so` | Stable | 169 pass, 40 skip |
| **Envoy** | `pagespeed_filter.so` / `envoy_pagespeed` | Experimental | 189 pass, 20 skip |
| **IIS 10+** | `pagespeed_iis.dll` | Experimental | 350 pass (Python), 19 pass (C++) |

## Quick Start

### Apache

```bash
# Ubuntu/Debian
sudo dpkg -i mod-pagespeed-beta_1.1.0-beta.1_amd64.deb
sudo a2enmod pagespeed
sudo systemctl restart apache2

# RHEL/Rocky
sudo rpm -i mod-pagespeed-beta-1.1.0-beta.1.x86_64.rpm
sudo systemctl restart httpd
```

### Nginx

```bash
tar xzf ngx_pagespeed-1.1.0-beta.1-linux-x86_64.tar.gz
sudo cp ngx_pagespeed-1.1.0-beta.1/ngx_pagespeed_module.so /usr/lib/nginx/modules/
# Add to nginx.conf: load_module modules/ngx_pagespeed_module.so;
sudo nginx -t && sudo systemctl restart nginx
```

### Envoy

```bash
tar xzf envoy-pagespeed-1.1.0-beta.1-linux-x86_64.tar.gz
cd envoy-pagespeed-1.1.0-beta.1
sudo mkdir -p /var/cache/pagespeed
./envoy_pagespeed -c pagespeed-envoy.yaml.sample
```

### IIS

Requires: Visual C++ Redistributable 2022

```powershell
Expand-Archive pagespeed-iis-1.1.0-beta.1-win-x64.zip C:\inetpub\pagespeed
Stop-Service W3SVC
New-WebGlobalModule -Name PageSpeedModule -Image 'C:\inetpub\pagespeed\pagespeed_iis.dll'
Start-Service W3SVC
```

### Build from Source

```bash
docker compose up -d
docker compose exec dev bash
bazel build --config=clang-libstdcxx13 //:libmod_pagespeed.so
```

See [docs/install-apache.md](docs/install-apache.md), [docs/install-nginx.md](docs/install-nginx.md),
[docs/install-envoy.md](docs/install-envoy.md), or [docs/install-iis.md](docs/install-iis.md) for
detailed instructions.

## What's New

- **Bazel build system** replacing GYP/gyp_chromium
- **C++20/C++23** with Clang + GCC 13 libstdc++
- **Cyclone cache** for high-performance disk caching
- **CurlUrlAsyncFetcher** replacing Serf (linked against BoringSSL)
- **Envoy filter** with IPRO, HTML rewriting, Redis cache, Prometheus metrics
- **Nginx dynamic module** for 1.26.x and 1.27.x
- **IIS native module** with full HTML rewriting and IPRO
- **Python test framework** shared across all platforms
- **GitHub Actions CI/CD** with automated release packaging
- **Docker development environment**

See [CHANGELOG.md](CHANGELOG.md) for full details.

## Known Limitations

### Envoy (Experimental)

- `combine_css` may timeout due to async worker pool coordination
- IPRO cache lifetime differs from Apache behavior
- `X-PSA-Blocking-Rewrite` header not supported (Envoy is non-blocking)
- See [docs/envoy-limitations.md](docs/envoy-limitations.md)

### IIS (Experimental)

- IPRO async cache returns misses (Redis/disk caches not functional for IPRO)
- Beacon data silently discarded
- Requires `allowDoubleEscaping="true"` in IIS configuration
- See [docs/iis-limitations.md](docs/iis-limitations.md)

### Nginx

- Lazyload images filter times out on some configurations
- Inline preview images filter times out
- See [docs/test-catalog.md](docs/test-catalog.md) for per-platform skip details

## Reporting Issues

Please report issues at: https://github.com/we-amp/mod_pagespeed/issues

Include:
- Platform (Apache/Nginx/Envoy/IIS) and version
- Operating system and version
- Configuration snippet (relevant PageSpeed directives)
- Steps to reproduce

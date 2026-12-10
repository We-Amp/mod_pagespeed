# Operations & Monitoring

The operations and monitoring guide now lives in the canonical product
documentation on modpagespeed.com:

- [Admin console](https://modpagespeed.com/docs/admin-console/) — statistics, cache inspection, message history, and configuration
- [Security](https://modpagespeed.com/docs/security/) — restricting admin endpoint access
- [Caching](https://modpagespeed.com/docs/cache-modes/) — cache configuration and purging

## Savings statistics

The statistics page (`/pagespeed_admin/statistics`, and the Statistics and
Savings pages of the admin console) reports byte savings for images, CSS and
JavaScript in two kinds of numbers. They answer different questions and are
never added together.

### Saved at rewrite time

| Variable | Counts |
|---|---|
| `image_rewrite_total_bytes_saved`, `image_rewrite_total_original_bytes` | images |
| `css_filter_total_bytes_saved`, `css_filter_total_original_bytes` | stylesheets |
| `javascript_total_bytes_saved`, `javascript_total_original_bytes` | script files |

These grow once per resource, at the moment it is optimized. Serving the
optimized resource afterwards, a thousand times or from the cache after a
restart, adds nothing. On a site with a warm cache they therefore stand still
for hours, and after a restart with the cache kept they stay at zero until
something is optimized anew. That is expected: they measure optimization work,
not what visitors received.

Inline scripts have their own pair, `javascript_inline_total_bytes_saved` and
`javascript_inline_total_original_bytes`. An inline `<script>` is part of its
page and is minified each time the page is parsed and rewritten, so this pair
grows with every page view and is not a once-per-resource figure. It is kept
out of the three pairs above for that reason.

### Delivered

These grow each time an optimized response is sent, from the cache as well.
Each type has a pair: the size of the originals behind the responses sent, and
the size sent. The saving is the first minus the second; the share saved is
that difference divided by the first.

Responses the server optimized itself:

| Variable | Counts |
|---|---|
| `image_served_original_bytes`, `image_served_optimized_bytes` | optimized images |
| `css_served_original_bytes`, `css_served_optimized_bytes` | optimized stylesheets |
| `javascript_served_original_bytes`, `javascript_served_optimized_bytes` | minified scripts |

Both sizes are before compression (`gzip`, `br`), whatever went over the wire.
This covers rewritten URLs (`.pagespeed.`) and resources optimized in place
under their own URL.

Responses answered from the optimizer cache:

| Variable | Counts |
|---|---|
| `ipro_daemon_served_image_original_bytes`, `ipro_daemon_served_image_optimized_bytes` | optimized images |
| `ipro_daemon_served_css_original_bytes`, `ipro_daemon_served_css_optimized_bytes` | optimized stylesheets |
| `ipro_daemon_served_js_original_bytes`, `ipro_daemon_served_js_optimized_bytes` | optimized scripts |

A request is answered either by the server's own rewriting or from the
optimizer cache, never both, so no response is in both families. They are kept
apart because they do not always measure the same thing:

- A response sent uncompressed is measured against the uncompressed original,
  like the first family.
- With `DaemonServeStoredEncodings` on, a response can be sent as a stored
  compressed copy. It is then measured against the original in that same
  compression, so both sizes are sizes after compression, and the original's
  compressed size is an estimate. Compression alone never shows up as a saving
  of the optimization.
- A stored compressed copy whose cache entry does not record the original's
  size in that compression is not counted.

Envoy does not answer from the optimizer cache, so the second family stays at
zero there.

### What is counted and what is not

Counted: a `GET` answered with status 200 and the whole optimized body.

Not counted, in either family:

- `HEAD` and other methods; responses that are not a 200, such as a 304 to a
  conditional request (a conditional request answered with a 200 and the whole
  body is counted);
- requests with a `Range` header;
- the module's own fetches, when it loads a resource from its own server to
  optimize it;
- responses that fall back to the unoptimized resource, because the optimized
  version was not ready in time or the resource could not be made smaller;
- combined stylesheets and scripts made from files that were not optimized
  first: combining saves requests, not bytes. A combination does count when it
  is smaller than the files it started from, which is the case when its parts
  were minified first, and for combined scripts whenever JavaScript
  minification is on, because the combiner then minifies the scripts itself;
- inlined resources and resources whose URL was only rewritten for longer
  caching: these save requests or revalidations, not bytes. The existing
  counters `image_inline`, `num_css_inlined`, `num_js_inlined`,
  `css_file_count_reduction` and `js_file_count_reduction` show them.

An optimized response that is larger than its original is counted as it is. It
lowers the saving, and a type can show a negative saving.

The numbers are what this server sent. A response answered by a browser cache,
a CDN or another cache in front of the server never reaches these counters, so
they are a lower bound on what visitors saved.

### Restarts

Every statistics variable starts again from zero when the web server restarts
or reloads. Totals are not kept across a restart. The delivered counters leave
zero with the first optimized responses sent, also when everything comes from
the cache; the rewrite-time counters only when something is optimized anew.

To keep a history across restarts, turn on statistics logging. It needs two
settings: `StatisticsLogging on`, and `LogDir` set to a directory the server
can write to; without a `LogDir` nothing is logged. The log is off by default
and takes a sample every `StatisticsLoggingIntervalMs` (default 600000, ten
minutes).

The log holds a limited history. Each log file, one for the whole server and
one per virtual host, is capped at `StatisticsLoggingMaxFileSizeKb` (default
2048). When a file passes the cap, its oldest samples are dropped and the most
recent half of the cap stays, so a file that has filled up once always holds
between half the cap and the full cap of the latest samples. A sample takes
roughly 5 KB, which with the defaults is about 200 to 400 samples, or 33 to 67
hours: always more than a day. To keep a longer history, raise the cap: the
span grows in proportion, and so does the time it takes to read the log for
the console's graphs. Shortening the interval shortens the span the same way.

While old samples are dropped, the server writes the part it keeps to a file
named after the log with `.trim` added, in the same directory, and then puts it
in place of the log. A `.trim` file that stays behind after a crash is harmless
and is overwritten the next time. If the log cannot be read or replaced at that
moment, or another sample is being written to it just then, it is left as it
is and the next sample tries again, so the file can be over the cap for a
while; a log that keeps failing starts over when it reaches twice the cap.

### In the admin console

The Savings page opens with **Delivered savings**: per type the original size,
the size sent, the saving and how much smaller that was, with the two families
side by side as "Optimized by this server" and "Answered from the optimizer
cache". The console never adds the two.

- Right after a restart the card says that nothing was sent yet. It does not
  show 0%. For the first 15 minutes it shows sizes without percentages, marked
  "warming up". One line under the two families states since when the card
  counts (the last restart or reload of the web server).
- On a server without an optimizer the second family says that it stays empty.
- A type that was sent larger than its originals shows a negative saving and
  reads "larger".
- With statistics logging on, the card also shows the same figures over the
  history the log holds, restarts included, and states the span that history
  covers. With logging off it names the two settings that turn it on.
- The rewrite-time numbers are in their own card, **Saved at rewrite time**.
- The chart at the bottom of the page draws three lines, each in bytes per
  second: "Saved at rewrite time", "Saved by the optimizer's cache" and "Saved
  in delivery by this server". The last one goes below zero while responses go
  out larger than their originals.
- **Optimizer cache serves** shows the optimizer's own statistics for the
  responses answered from its cache. They are measured in bytes sent and
  include compression, so they differ from the `ipro_daemon_served_*_bytes`
  variables above and restart with the optimizer, not with the web server.

On the Overview page the first tile, **Saved in delivery by this server**, and
the status sentence at the top state what the server's own rewriting saved in
delivery, once an optimized response was sent; before that the tile says that
none was sent yet. They cover the first family only: responses answered from
the optimizer cache are not in that figure. The rewrite-time numbers per type
are in the Module card on the same page.

### After upgrading

The version that introduces the delivered counters starts with the module's
cache empty: entries written by earlier versions are not used. This applies to
whichever cache the module uses, the file cache as well as memcached or Redis.
The optimizer's cache is not affected. Every resource is fetched and optimized
again once, the first time it is needed, so expect more origin fetches and more
optimization work for a while after the upgrade, and unoptimized responses
until then. Nothing needs to be done. The old entries are no longer read and
are evicted as the cache fills; to get the space back at once, clear the
module's cache (for the file cache: empty its directory while the server is
stopped). Servers of the old and the new version that share a cache do not read
each other's entries.

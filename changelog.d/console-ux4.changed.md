- Admin: the purge set is now read as `cache?purge_set`, and the console uses that name. The older
  `cache?new_set` still works. If a proxy in front of the console allows admin reads by query, allow
  the new name.
- Statistics log: eleven more counters are logged: `num_resource_fetch_failures`, and counters for
  stored originals by type, requests from AI agents and HTML cache lookups. Their graphs now keep
  their history across a web server restart. The renamed `pcache-cohorts-beacon_*` statistics add twelve
  more. A log sample grows by about 20% (about 900 bytes); at the default interval and size limit the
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

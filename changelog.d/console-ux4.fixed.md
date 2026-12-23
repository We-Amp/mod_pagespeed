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

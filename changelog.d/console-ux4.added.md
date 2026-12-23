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
  per-host statistics (`UsePerVhostStatistics`); elsewhere, and on nginx, Envoy and IIS, the answer is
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

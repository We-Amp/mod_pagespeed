# Operations and monitoring

The guide is on modpagespeed.com: [Monitoring](https://modpagespeed.com/docs/monitoring/) and
[Admin console](https://modpagespeed.com/docs/admin-console/#access-control).
This file keeps the rules for changing the Prometheus metrics.

A public console (`PublicAdminAccess on`) hides query values. To see them, open
the console from the server itself, for example through an SSH tunnel, or turn
`PublicAdminAccess` off.

## Prometheus metrics

Every page that answers with the statistics as JSON also answers with
Prometheus metrics (text format 0.0.4) when asked for `?format=prometheus`:
`StatisticsPath`, `GlobalStatisticsPath` and the `statistics` page below
`AdminPath` and `GlobalAdminPath`. The access rules are those of the page. The
answer is 404 when there is nothing to show, so that a scrape fails instead of
reading zeros: on a site's page while its statistics are off, on the whole
server's page when no site has them on.

The metrics are a fixed table in `pagespeed/system/prometheus_metrics.cc`, not
a dump of the statistics. Rules for changing it:

- Names, types, labels and bucket bounds are documented for users. Adding is
  fine, renaming or removing breaks dashboards;
  `test/pagespeed/system/testdata/prometheus_metrics.golden` holds the list.
- Every name starts with `pagespeed_module_`, because the optimizer exports
  `pagespeed_*` and both can end up in one Prometheus. Counters end in
  `_total`; times are in seconds, sizes in bytes.
- Only statistics that never go down are exported as counters, and only those
  that mean the same on every server and with any number of sites and worker
  processes.
- Every server registers every statistic. A row names the servers whose code
  can count it, and is left out on the others: a 0 that can never move reads
  as "nothing happened".
- Refused purges are exported (`purges_refused_total`, the statistic
  `purges_blocked`). `client_directives_ignored` is left out on purpose: it
  adds up different kinds of requests, and Envoy counts only one of them.
- `tools/ci/check_prometheus_metrics.sh` runs `promtool check metrics` over the
  golden, or over saved answers.
- No URL, path or other value taken from a request becomes a label. Host names
  come from the configuration and are limited to 32; the hosts after that are
  added up under `host="(other)"`. Which hosts are named follows the order of
  the configuration, never traffic: a series that changes hands goes down, and
  reads as a restart.
- A bucket bound must be an edge of the statistic's own buckets, or the count
  below it is wrong. The statistic's buckets exclude their upper edge, so a
  value exactly on a bound counts in the next bucket.
- The bytes of answers from the optimizer's cache are in the optimizer's own
  totals and are therefore not exported here.

The counters start at zero with every start or reload of the web server, and
`pagespeed_module_start_time_seconds` moves with them; `rate()` and
`increase()` handle that.

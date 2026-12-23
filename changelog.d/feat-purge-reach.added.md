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

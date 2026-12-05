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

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

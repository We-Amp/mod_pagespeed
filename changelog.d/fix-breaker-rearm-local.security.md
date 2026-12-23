- On a server whose admin pages are public by configuration
  (PublicAdminAccess on), HTML cache breaker re-arm requests are refused unless
  they come from the server itself. This covers the console's Re-arm control and
  scripted re-arm requests. Affected: versions 2.11.0 through 2.13.0 with
  `PublicAdminAccess on`. Update recommended for those servers.

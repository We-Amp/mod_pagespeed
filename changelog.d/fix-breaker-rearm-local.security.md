- On a server whose admin pages are public by configuration
  (PublicAdminAccess on), HTML cache breaker re-arm requests are refused unless
  they come from the server itself. This covers the console's Re-arm control and
  scripted re-arm requests. Update recommended for servers that run with
  `PublicAdminAccess on`.

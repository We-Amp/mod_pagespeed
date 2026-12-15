- **IIS: `FetchHttps` now reads like on Apache and nginx.** HTTPS resources are
  fetched only when the value includes `enable` (the default). A value with
  only certificate keywords, such as `FetchHttps allow_self_signed`, now turns
  HTTPS fetching off; write `FetchHttps enable,allow_self_signed`. With
  `allow_self_signed` or `allow_unknown_certificate_authority`, the origin's
  certificate must still name the host in the fetched URL. For a `localhost`
  URL the module connects to `127.0.0.1` (and, if that fails, to `::1`), so
  the certificate must list that address.
  `allow_certificate_not_yet_valid` is not supported on IIS; it is ignored
  with a warning in the log.

- **ASP.NET Core package: the app sees the visitor's own address and scheme on
  optimized requests.** In Inverse mode, the default, the app saw an optimized
  request as coming from the machine itself. A rule that decides by client
  address could then admit visitors it should refuse and refuse visitors it
  should admit, and an app that calls `UseForwardedHeaders()` could take the
  scheme or the host name of such a request from what the visitor sent. A
  stylesheet, script or image that the app serves only to local requests could
  also reach other visitors. The app now sees an optimized request exactly as
  one that is not optimized: the same client address, scheme, `Host` and
  `X-Forwarded-*` headers. It sees the optimizer's own requests for the files it
  rewrites from the address `224.0.0.0`, never as local requests. What the app
  gives only to some addresses also needs `Cache-Control: private` or
  `no-store`; see the upgrade notes. Affected: `WeAmp.PageSpeed.Sidecar` 1.15.0
  to 2.13.0 in Inverse mode. Update recommended.

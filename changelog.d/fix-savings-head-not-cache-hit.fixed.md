- **Savings figures no longer count HEAD requests on nginx and Apache.** A
  HEAD answered from the optimizer's cache was recorded as a hit with the full
  body size, although no body was sent, so monitoring probes and link checkers
  inflated the delivered-savings totals. Only responses that send the body
  count now, as on IIS. HEAD requests still count as served requests.

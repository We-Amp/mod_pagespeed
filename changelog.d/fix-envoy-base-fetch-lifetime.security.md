- **Envoy filter: fixed a per-request memory leak that could exhaust memory
  under sustained traffic; update recommended.** Every request through the
  Envoy filter, including requests with PageSpeed turned off, could leave
  memory behind that was never freed, so a long-running Envoy kept growing
  until it was restarted. The filter now releases that memory when the
  request ends. Two related issues are fixed with it: memory held by an HTML
  rewrite when the client disconnects before the response is complete, and
  a rare stability issue when a client disconnects mid-response. Other
  servers are not affected. Affects releases 2.5.0 through 2.12.0.

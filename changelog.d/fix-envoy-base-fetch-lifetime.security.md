- **Envoy filter: fixed a per-request memory leak that could exhaust memory
  under sustained traffic; update recommended.** Every request through the
  Envoy filter, including requests with PageSpeed turned off, could leave
  memory behind that was never freed, so a long-running Envoy kept growing
  until it was restarted. The filter now releases that memory when the
  request ends. Two related lifetime issues are fixed with it: an HTML
  rewrite is now finished and released when its stream ends before the
  response did, and request completions no longer touch the filter after it
  is gone. Other servers are not affected.

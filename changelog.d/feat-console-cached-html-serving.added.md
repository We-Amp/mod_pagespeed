- The admin console's HTML cache panel (experimental) now covers `DaemonHtmlCache
  serve-cached-html`. It shows the mode (the console no longer reads it as an
  unknown value), the scope, the longest a stored page is served, the
  credentialed option, the ignore-list switch and the cookie names added to it;
  the stored pages served by class of request, the agent HTML request count and
  the share served from the stored page; the shadow sample with its size, the
  share scope `all` would serve and the pages whose origin body then differed; the
  new fall-through and refusal reasons; unsafe-method invalidations; and the
  counters that must stay at zero as warnings. With an optimizer library below
  C API 1.15 it says that nothing is stored or served. Every new counter is
  described on the statistics page. No page body, cookie value, client address
  or user agent is shown.

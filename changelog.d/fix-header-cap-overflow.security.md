- **Requests with an unusually large number of headers are no longer eligible
  for caching.** This closes a case where a personalised response could be
  cached and served to other users. Such a request is now treated as carrying
  cookies and credentials: its response is neither stored by in-place
  optimization nor given a shared-cache lifetime. A response with an unusually
  large number of headers is not cached either, and the warning about header
  lines past the limit is logged once per message instead of once per line.
  Update recommended.

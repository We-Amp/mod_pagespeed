- **A fetch cancelled at shutdown is no longer logged as a failure.** When a
  server process exits while a background fetch is still queued or in flight,
  the log now says "Fetch cancelled: fetcher shutting down: <url>" at info,
  instead of a "Fetch failed (Operation was aborted by an application
  callback)" warning. These cancellations are now counted in
  `curl_fetch_cancel_count`.

- **IIS: a Markdown answer is no longer recorded as a failed request.** With the experimental HTML cache in
  `serve-variants`, IIS recorded every Markdown answer as status 500, sub-status 61: in the site's log, in failed
  request tracing and in the ASP.NET "Requests Failed" counter. The client got the right answer; only the records
  were wrong. They now show the answer's own status, 200 or 304.
  - A worker process serves Markdown from its first request on. It no longer waits until it has seen the
    `PageSpeedFinalView` module entry run for one of the site's responses: that entry now marks each request when it
    begins, and only a marked request gets a Markdown answer. A site without the entry still gets HTML.
  - A site whose custom error pages use `existingResponse="Replace"` gets its Markdown answers.
  - When an answer cannot be completed (another module wrote into the response, or a compressor encoded it), the
    client gets a plain 500, the log shows 500, and every later request gets the page's HTML until the application
    pool recycles (logged once), as before. Never a Markdown answer with the site's own headers on it.

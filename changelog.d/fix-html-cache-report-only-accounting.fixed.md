- **The HTML cache (experimental): `report-only` now counts the same refusals
  serving would apply.** A page
  that repeats the value of a listed analytics cookie (such as `_ga`) was
  counted in `daemon_html_would_store`, in `report-only` and, although it was
  never stored, while serving too; in every mode it now counts in
  `daemon_html_refused` and `daemon_html_refused_cookie_echo` instead, also
  when the value comes late in a large page. A request the request policy
  refuses at the store, for example for a forwarding header such as
  `X-Forwarded-Host`, for its path or, while serving, for its credentials, now
  also counts once in `daemon_html_evaluated` and `daemon_html_refused`, as
  every other refusal does; a lookup's refusal still counts only in its
  reason's counter. The would-store numbers of `report-only` now match what
  serving keeps. The check of a page for listed cookie values now costs time
  in proportion to the page, whatever values a request sends; a request whose
  listed cookie values are more than 4 KiB long together (with their
  percent-decoded forms) is now treated as carrying a cookie outside the
  ignore list, as one with more than 32 such values already was.

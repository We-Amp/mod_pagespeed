- Admin console, Overview and visitor view: a saving over little data is no longer the headline. In the
  first 30 minutes after a start or reload, and while the saving covers under 1 MB of originals or is
  under 1%, the tiles show the last 24 hours from the statistics log, where the log has a better
  figure. Without one, a saving close to zero reads "Too early for figures" in those 30 minutes. After
  that, while it covers under 1 MB of originals, it reads "Not enough traffic yet" or, when the module
  processed at least 100 pages and saved under 1%, "Little left to save". Where something you can act
  on holds savings back, such as a domain that is not authorized, the tile names that instead.
- Admin console, Savings and URL detail: SVG and ICO files, which the module never changes, no longer
  ask for action under "Image format unknown". Each reason links to the log entries that name the
  files, where the log has them.
- Admin console: charts and notes say "restart or reload" where they said "restart", because a
  configuration reload also starts the counters again on most web servers. Overview, Savings and
  Histograms say which of the two it was, for example "since the web server reloaded 2 h ago".
- Admin console: the savings tables have one column order: original, sent, saved, smaller by.
- Admin console: "Inspect a URL" accepts an address without a scheme, such as
  `www.example.com/page`, and looks it up as https.

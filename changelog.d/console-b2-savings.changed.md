- **The console's savings headline leads with what optimization saved.**
  Where the optimizer splits its savings, the Overview tile, the Overview
  summary sentence and the Savings page lead with "Saved by optimization",
  and "Saved by mod_pagespeed compression" is its own labelled figure,
  never added into the headline; the combined figure is a footnote. A
  per-site console now also shows what the optimizer's cache saved for that
  site, labelled as including compression. The rewrite-time note no longer
  says every figure is counted once per resource: inline scripts are
  minified, and counted, on every page view the module rewrites. The Savings page shows requests
  waiting to be optimized apart from requests that have nothing stored (typically
  pages), labels the optimizer's by-type table with its own counters, and
  hides a "Not yet attributed" remainder under 1 KB. The HTML cache report
  lists the refusal reasons that are also counted at each cache lookup
  apart, so no reason can exceed the "Refused" total it sits under. The URLs
  column "Variants" is now "Stored entries", which is what it counts.

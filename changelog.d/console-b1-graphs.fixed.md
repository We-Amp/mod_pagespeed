- **The console's "Saved at rewrite time" chart no longer shows a false burst
  of savings.** The chart's history now asks the statistics log for every
  savings family by name, and a figure the log lacks at a sample is a gap
  instead of a zero. A counter the log does not record is drawn from the
  live figures only, and logged samples fill breaks in the live line (a
  hidden tab, a return visit). Graphs opens on the narrowest range that
  holds the whole logged history, up to 24 hours, and a note says how much
  history the log holds, or since when the range has samples. The Savings
  chart draws the logged history at once. The "Served optimized" chart's
  "Last interval" figure reads "No requests" only when neither counter
  moved, and a dash after a reset or a missing sample.

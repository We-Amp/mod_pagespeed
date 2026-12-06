- **The caches start empty after upgrading to this version.** The new URL
  parser spells some URLs differently, so the optimization cache and the HTTP
  cache entries written by earlier versions are no longer used. Every resource
  is fetched and optimized again once, the first time it is needed; expect
  more origin fetches and optimization work for a while after the upgrade.
  Nothing needs to be done.

- Web Bot Auth key directories are refreshed by one serving process at a
  time per cache path, instead of by every worker, when shared-memory
  locking is on. The other processes read the keys it cached.
- A key-directory refresh interval above 43050 seconds (about 12 hours) is
  lowered to 43050 seconds, with one line logged at startup, so cached keys
  always outlast the time another process needs to take over refreshing.

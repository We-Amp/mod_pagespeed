- Web Bot Auth key directories are refreshed by one serving process at a
  time per cache path, instead of by every worker, when shared-memory
  locking is on. The other processes read the keys it cached.

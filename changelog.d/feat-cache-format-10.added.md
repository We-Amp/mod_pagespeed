- The cache page of the admin console shows the number of entries and of full
  buckets for the main cache file and the small-object file separately, how
  many bytes of old cache files were removed, and how often a cache file was
  opened without a file lock.
- When `DaemonVolumePath` still names a directory that the optimizer has left
  after an upgrade, the log and the admin console say so and name the path to
  set. The web server starts, with in-place optimization off.

- nginx and Apache, cache and log folders: if every account can write to the
  folder of `FileCachePath` or `LogDir`, the module closes it at a start or
  reload and replaces the cache files in it. When the server starts as root, the
  folder first gets the user of the server's workers as its owner, so that they
  can go on writing there; nginx did that before, Apache is new. Where that is
  not possible, for example on a network share, or when the folder belongs to
  another account and also holds other files, the module leaves the folder open
  and names it in the error log (on nginx only with `error_log ... warn;`). Then
  give the folder to the user of the server's workers with `chown` and restart
  the server. If another account has to write there, for example to touch
  `cache.flush`, give it access through the group: `chgrp` and `chmod 0775`. The
  module leaves folders with group access or a sticky bit as you set them. It
  cannot close a folder on a mount with fixed rights, and it only logs a warning
  when the configured folder is a link, or when a folder above it is open and
  holds other things too.
- nginx: the history of the console's graphs starts empty once, because every
  account could write to the old statistics logs. Only nginx in the foreground
  (`daemon off`) with a umask of 022 keeps it. The same goes for the decision
  log of the rule packs, if you use it; its old files stay in the log folder,
  under `packs.untrusted-` and a number.
- Two servers that do not start as root, run under different users and share one
  `FileCachePath` through a group no longer share one cache volume. Give each
  its own folder.

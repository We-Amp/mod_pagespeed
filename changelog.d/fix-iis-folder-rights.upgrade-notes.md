- IIS: setup renames the old cache and log folders once, to
  `cache.pre-install-<number>` and `logs.pre-install-<number>`. The cache and
  the history of the console's graphs start empty. Only administrators can open
  the renamed folders; delete them when you no longer need them.
- IIS: before you upgrade, check who owns `pagespeed.config` and
  `iiswebspeed.config` in `C:\ProgramData\We-Amp\PageSpeed` and
  `C:\ProgramData\We-Amp\IISWebSpeed`, with `dir /q`. When the owner is not
  SYSTEM or an administrator, or the file has a second name (a hard link), the
  upgrade stops before it changes anything, and the installed version keeps
  working. The message gives the general steps. To get the name of the file and
  the exact commands in the Application log, source "We-Amp PageSpeed
  Installer", start the installer from an administrator Command Prompt.
- IIS: the upgrade also stops when `We-Amp`, `PageSpeed` or `IISWebSpeed` in
  `C:\ProgramData` is a link to another place. Put the folder with your settings
  there instead. To keep the cache and the logs on another disk, set
  `FileCachePath` and `LogDir`.
- IIS: when setup stops because a folder is in use, the old version may already
  be removed. The sites then run without the module until the installer has run
  again. Close the program that has the folder open, or restart the server, and
  run the installer again. When you start the installer from an administrator
  Command Prompt, the Application log names the folder.
- IIS: an application pool with an account of its own that is not in IIS_IUSRS
  needs rights on the cache and log folders again, or its sites are not
  optimized. The commands are in the
  [installation guide](https://modpagespeed.com/docs/install-iis/#folder-rights).

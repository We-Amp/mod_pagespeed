- **Other local accounts can no longer write to what the module makes in its
  cache and log folders, unless a folder is shared on purpose.** This only
  concerns servers on which people or programs have an account of their own next
  to the web server's. On nginx, other local accounts could write to the
  statistics logs, and in some cases to the cache files and to the folders
  themselves. nginx in the foreground (`daemon off`, usual in containers) with
  the usual umask of 022 is not affected. Apache is only affected when it is
  started with a umask of 000. The error log names a folder that the module
  cannot close, on nginx only with `error_log ... warn;`; the upgrade notes say
  what to do then. Affected: 2.13.0 and earlier. Update recommended. If you
  cannot update yet, the steps for nginx are in the
  [installation guide](https://modpagespeed.com/docs/installation-module/#nginx-folder-rights).

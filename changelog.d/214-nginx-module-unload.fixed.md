- **nginx: a reload after removing the module no longer crashes the master
  process.** If the configuration had no `gzip` directive while the module was
  loaded, and `load_module` was then taken out with a reload, the next reload
  with a line such as `gzip_types` could end nginx's master process. When you
  remove the module from 2.13.0 or an earlier version, restart nginx instead of
  reloading it.

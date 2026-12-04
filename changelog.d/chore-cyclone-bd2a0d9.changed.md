- **Much lower disk write load on recent Linux kernels.** The shared cache
  volume was mapped with a huge-page hint, so on filesystems with large
  page-cache folios (xfs, and ext4 on recent kernels) every small cache
  update, such as a hit count, dirtied and wrote 2 MiB, and a low request rate
  could saturate a small disk. The hint is gone, and hit counts are no longer
  followed by an fsync of the whole volume every second. Cold reads now read
  only the pages they touch instead of the 2 MiB around them.

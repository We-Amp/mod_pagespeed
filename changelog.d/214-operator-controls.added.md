- `BlockPurges` decides which purges over the network are refused: `none`, `all`,
  or a list of `method` (one URL with the purge method), `console` (everything
  on the admin pages), `api` (the optimizer's API) and `whole` (emptying the
  whole cache). It can be set for the server, for a site and for a directory,
  and the nearest level wins in both directions. A directory never decides about
  a whole purge, and a whole purge that reaches other sites needs their consent
  too. The server-wide console purges or deletes one URL only where its own value
  and that of the site the URL belongs to allow it. For a host that no site
  names, also not with a wildcard, the server-wide value and the site that answers
  decide. A refused purge is answered with 403.
- Purges of many single URLs no longer empty a cache that `BlockPurges` protects.
  The record of purged URLs has a fixed size, and making room in it can empty the
  whole cache. Where a purge of the whole cache is not allowed, a purge that finds
  the record full fails instead: the purge method answers 503, and the console
  shows the reason. Touching `cache.flush` on the server makes room.
- `IgnoreClientDirectives` decides which requests of a client have no effect:
  `none`, `all`, or a list of `reload-html`, `reload-files` and `no-transform`.
  The default is `reload-files`, as before. It can be set for the server, a site,
  a directory, a `location` or a match block.
- `DisableRewriteOnNoTransform off` now also applies to the files the optimizer
  handles: a stylesheet, script or image whose origin sends `no-transform` is
  optimized like any other. It counts for files stored from then on; purge a file
  to apply it at once. The answer then carries no `no-transform`.
- The statistics count refused purges (`purges_blocked`) and requests that would
  have had another answer without `IgnoreClientDirectives`
  (`client_directives_ignored`). The log names the setting that refused a purge,
  at most once a minute per site and kind, and at the start it lists the values of
  both settings in use and those that have no effect.
- The admin console's Cache page says when `BlockPurges` or a public console
  stands in the way of a purge, and names what works on the server instead: a
  command to run there, or `cache.flush`. A console with `PublicAdminAccess on`
  no longer shows purge buttons, also with `BlockPurges none`: that setting only
  makes the server accept the requests.
- The admin console's Configuration page lists which of the settings that relax
  or tighten the safe defaults differ from their default, such as `HonorCsp`
  and `BlockPurges`.

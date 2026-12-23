- **A public console no longer shows the query values of the optimizer's cached
  URLs.** With `PublicAdminAccess on`, anyone who could open the console could
  see them, and could read the optimizer's log and the cached entries of such
  URLs. A reader who does not come from the server itself now sees `***` for the
  values, and gets neither the log nor an entry whose URL has a query. Affected:
  versions 2.6.0 through 2.13.0 with `PublicAdminAccess on`. Update recommended:
  update the module and the optimizer both, because an older optimizer still
  shows all of this.

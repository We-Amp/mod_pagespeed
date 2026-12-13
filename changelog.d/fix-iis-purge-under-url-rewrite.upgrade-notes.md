- **IIS: a refused cache purge is now answered `403`.** When `PurgeMethod` is
  set and the access rules refuse a request with that method, the module now
  answers it with `403` instead of passing it on to the site. If the site's own
  application uses a request method with the same name, set `PurgeMethod` to a
  different name.

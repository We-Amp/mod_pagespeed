- **In-place optimization: requests with an unusual `Host` header are now
  handled consistently.** With Apache `UseCanonicalName On`, in-place
  optimization applies to the `ServerName` only, not to a `ServerAlias`. A
  request with PageSpeed query parameters is still answered from the in-place
  entry of the URL without them, but no longer creates that entry: such a
  resource is optimized once its plain URL has been requested.

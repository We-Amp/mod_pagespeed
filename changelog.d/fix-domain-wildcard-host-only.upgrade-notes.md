- **Some domain mappings are now refused.** `ShardDomain`, `MapProxyDomain`
  and the alternate origin domains of an `ExperimentSpec` refuse a source
  domain with a wildcard (`*` or `?`) in it; before, a `?` in such a source
  domain was accepted and authorized the wildcard without mapping it. A
  domain mapping whose source or target domain is not a valid URL, for
  example a host name with non-ASCII characters (write it in its `xn--`
  form) or a port above 65535, is refused as well. A refused mapping is
  logged as an error and authorizes nothing; the other domains of the same
  directive are still mapped. Check the server log for "Cannot map"
  messages after upgrading.

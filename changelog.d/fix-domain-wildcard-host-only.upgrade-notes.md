- **Some domain mappings are now refused.** `ShardDomain`, `MapProxyDomain`
  and the alternate origin domains of an `ExperimentSpec` refuse a source
  domain with a wildcard (`*` or `?`) in it. This changes behaviour for a
  `?` source domain whose text before the `?` names the target's own origin,
  such as `ShardDomain a a?b.com`: before, it was accepted and authorized
  without being mapped; other wildcarded source domains were already
  refused. A domain mapping whose source or target domain is not a valid
  URL, for example a host name with non-ASCII characters (write it in its
  `xn--` form) or a port above 65535, is refused as well. A refused mapping
  is logged and authorizes nothing; the other domains of the same directive
  are still mapped. Check the server log for "Cannot map" messages after
  upgrading.
- **A source domain that is not mapped is no longer authorized.** A source
  domain whose mapping fails on a shard or proxy conflict is no longer
  authorized; it is logged with a "conflicting" message rather than "Cannot
  map". A mapping that accepts none of its source domains no longer
  authorizes its target domain.

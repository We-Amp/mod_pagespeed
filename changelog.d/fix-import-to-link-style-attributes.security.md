- **An inline style with a nonce is no longer turned into links.** On a site
  whose Content-Security-Policy uses nonces, a stylesheet could load that the
  policy would have blocked. The default filters are affected. Affected: 2.13.0
  and earlier. Update recommended.

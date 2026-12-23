- **Pages whose Content-Security-Policy uses a nonce get the module's beacons
  and speculation rules.** The scripts of the critical images beacon,
  `add_instrumentation` and `insert_speculation_rules` carry the nonce of the
  response, so image filters learn which images are above the fold on these
  pages too. (Envoy never sends the images beacon.) Before, all three left such
  pages alone. This works when the policy is set by the application or by nginx
  `add_header`, also with `'strict-dynamic'`. The policy must allow requests to
  the site itself (`connect-src 'self'`). A policy from Apache's mod_headers or
  IIS `customHeaders` is not visible to the module. The other filters that add
  scripts still leave these pages alone.

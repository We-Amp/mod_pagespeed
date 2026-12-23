- The critical images beacon is left out of a page whose Content-Security-Policy
  does not allow requests to the beacon URL (`connect-src`, or `default-src`
  when there is none). The browser blocked them, and the page was measured again
  and again without a result.
- `client_domain_rewrite` and the experimental image information script are left
  out of a page whose Content-Security-Policy forbids inline scripts. The browser
  blocked them there.

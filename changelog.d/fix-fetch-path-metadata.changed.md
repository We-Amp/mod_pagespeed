- A conditional request for an optimized resource whose original response
  cannot be shared between visitors now gets a plain 304 with no caching
  headers, as an original sent with no-store already did.

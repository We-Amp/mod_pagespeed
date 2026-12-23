- On Apache 2.4.48 and older with the event MPM, old child processes could stay
  for up to 30 seconds after a graceful restart, waiting for idle connections
  the module had opened to its own server. The module now closes idle fetch
  connections after one second on every MPM and Apache version, as it already
  did on prefork. This applies to all of its fetches, also those from mapped
  origins.

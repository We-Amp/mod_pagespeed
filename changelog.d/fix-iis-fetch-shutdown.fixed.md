- On IIS, the worker process could crash at an application pool recycle or a
  configuration change while the module was still fetching a resource from the
  site. Fetches still open at that moment are now ended cleanly first, so a
  recycle or a configuration change no longer waits for slow fetches to finish.

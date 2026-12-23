- Apache with the prefork MPM could log a crash of a child process
  ("exit signal Segmentation fault" or "Aborted") when it was stopped with
  `httpd -k stop` or restarted with `httpd -k restart` while handling a
  request. A child could also hang then until Apache killed it. A child that
  is stopped during a request now ends without cleaning up the module's
  memory, so the module's cleanup no longer makes it crash. In rare cases a
  child can still hang until Apache kills it, or crash, when the stop comes
  while it is allocating memory. An idle child could also crash, when a
  background thread received Apache's signal. Those threads no longer receive
  it. A child that was stopped while it was starting could crash too. It now
  finishes starting first.

- **nginx: a reload or stop shortly after a start is no longer ignored.** With
  the module loaded and `daemon off`, as in most containers, a reload or stop
  signal could be ignored until the next signal. It happened when the signal
  came while nginx was still busy with its start or with a reload.

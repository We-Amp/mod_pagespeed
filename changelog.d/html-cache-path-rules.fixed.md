- **HTML cache decision-log lines are no longer dropped for some paths.** A
  path holding an encoded byte (`%`) is now logged up to that byte, as a path
  with parameters already was, instead of its line being dropped and counted
  in `daemon_html_log_dropped`. A long line, such as one for a long path
  outside ASCII, is no longer dropped either.

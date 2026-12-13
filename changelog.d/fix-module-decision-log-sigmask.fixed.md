- **Apache prefork stops and restarts no longer risk a rare child crash or
  hang with the HTML cache on.** The thread that writes the HTML cache
  decision log could take the server's stop signal and run the child's exit
  while a request was still running. It now blocks signals, like every other
  thread the module starts.

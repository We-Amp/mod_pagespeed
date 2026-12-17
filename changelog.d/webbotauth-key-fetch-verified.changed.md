- Key-directory fetches always verify the server certificate and host name,
  whatever the server's other fetch settings say. If a server's fetch settings
  would weaken this, key-directory fetches are turned off for that server and
  one line is logged at startup; a local key file still works.

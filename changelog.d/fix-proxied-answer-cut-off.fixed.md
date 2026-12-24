- **nginx and Apache: a file proxied with `MapProxyDomain` is no longer passed on
  cut short.** A file that the origin sends too slowly, or breaks off, was passed
  on cut short with status 200. The visitor now gets an error: Apache answers with
  status 502; nginx does the same as long as nothing was sent, and otherwise ends
  the connection, as it does for its own proxying. For large or slow files, raise
  `FetcherTimeOutMs` (5000 by default: 5 seconds for the whole file) in the server
  or virtual host.
- nginx and Apache: with `WebBotAuthPublicCounter` on for more than one virtual
  host, each virtual host now gets a counter document with its own list of agents.
  Before, one could get the names configured for another.

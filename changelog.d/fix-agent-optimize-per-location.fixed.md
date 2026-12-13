- **`AgentOptimize off` for a path now keeps it out of the HTML cache.** With
  `DaemonHtmlCache serve-variants`, an Apache `<Location>`, `<Directory>` or
  `.htaccess` (or an nginx `location`) with `AgentOptimize off` previously
  still got Markdown answers. Such a path now stores nothing and serves no
  Markdown or cached page, and its HTML has no `Vary: Accept`.

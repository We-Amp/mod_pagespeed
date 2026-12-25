- **nginx: the admin pages, statistics and console only answer where the
  configuration turns the module on.** On a server with several sites, a visitor
  could open them through a site that has no access rule for them, see the
  configuration, statistics and log lines of the server, and remove entries from
  its cache. This is possible when the paths of these pages are set in the
  `http` block and not every `server` block restricts them. Affected: 2.13.0 and
  earlier. Update recommended. Until you update, put the access rules for these
  paths in every `server` block, also in the default server. After the update,
  every `server` block where the module is on still needs its own access rule for
  these paths. Apache and IIS are not affected.

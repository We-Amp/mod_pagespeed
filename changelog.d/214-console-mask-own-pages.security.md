- **A public console no longer shows the query values of URLs, or user names and
  passwords in addresses.** With `PublicAdminAccess on`, anyone who could open
  the console could see them. Query values were in the message history, the
  purged URLs, the rule pack decisions and the configuration; user names and
  passwords in the message history and the configuration. A reader who does not
  come from the server itself now sees `?id=***` and `***@`. Affected: versions
  2.6.0 through 2.13.0 with `PublicAdminAccess on`. Update recommended.
  A proxy on the same machine must send a header such as `X-Forwarded-For`, or
  its visitors still see them (`docs/operations-monitoring.md`). Without `PublicAdminAccess on`, the console
  still shows these values to everyone who can open it, so restrict access to it.

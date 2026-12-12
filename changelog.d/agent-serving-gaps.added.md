- **The HTML cache names every piece that keeps it from serving agents, with
  its fix.** Serving agents needs an optimizer library with C API 1.15 or
  later, the optimizer running with agent optimization on and deriving
  Markdown copies, `DaemonHtmlCache` set to a serve mode, and `AgentOptimize
  on`. Before, a configuration that missed one of them ran report-only with a
  single log line naming only the first problem, and a serve mode without
  `AgentOptimize on` logged nothing at all. Now the module logs one line per
  missing piece, `DaemonHtmlCache: agent serving is off: <what>; fix: <fix>`,
  when the state changes rather than for each request. Each piece also has a
  statistic, `daemon_html_serve_gap_<code>`, holding the time a virtual host
  was last seen with it (current while at most 10 minutes old), and the
  admin console's HTML cache panel lists them under "Serving is off
  because". The new statistic
  `daemon_optimizer_api_minor` gives the loaded optimizer library's C API
  minor version. Report-only with `AgentOptimize on` is logged as information,
  not a warning. Neither directive turns the other on: set both
  `AgentOptimize on` and a serve mode. What is stored and served does not
  change.

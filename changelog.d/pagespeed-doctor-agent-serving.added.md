- **`pagespeed-doctor` checks the agent-serving chain.** When the configuration
  sets `AgentOptimize on` or a `DaemonHtmlCache` serve mode, the doctor now
  reports each link on its own line with a one-line fix: the optimizer
  library's C API version (D13), the optimizer's agent optimization (D14) and
  whether it derives Markdown copies of stored pages (D15), the module's
  directives, `AgentOptimize` and `DaemonHtmlCache` among them ("Module
  directives", D16), `LogDir` for the decision log (D17), and whether the
  web server still uses an optimizer library that was replaced (D18, a
  warning only). The fix lines are the ones
  the module logs and the admin console shows. A configuration without agent
  serving gets the same verdict as before.

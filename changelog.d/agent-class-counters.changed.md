- **Agent traffic is counted on every install, on by default.** Apache,
  nginx, IIS and Envoy now count, once per client request, every `200` HTML
  page response and every Markdown answer from the HTML cache, never a
  `HEAD`, and only where PageSpeed is on, in `daemon_html_agent_class_c1`
  (signed agent, nginx with Web Bot Auth only), `daemon_html_agent_class_c3`
  (a User-Agent naming a known AI agent) or
  `daemon_html_agent_class_c4` (everything else). Images, stylesheets,
  errors and redirects are not counted. Counting needs no optimizer and
  works whatever `DaemonHtmlCache` says, an explicit `DaemonHtmlCache off`
  included. The console's Overview shows the counts and shares in a new
  Agent traffic card. Counting copies no response and writes no log.
  Responses that are not counted are not classified. Measured cost: about
  0.55 microseconds per HTML page uncontended, mostly resolving the agent
  class from the User-Agent, plus one or two
  shared-memory counter increments per page. Under heavy concurrency the
  shared counters can raise that to about 4 microseconds per page in a
  synthetic worst case (8 threads doing nothing but counting). Turn it off
  with `ModPagespeedAgentClassCounters off` on Apache,
  `pagespeed AgentClassCounters off;` on nginx,
  `pagespeed AgentClassCounters off` in the IIS configuration file, and
  `AgentClassCounters: "off"` in a virtual host's `custom_options` in the
  Envoy filter configuration. Where `DaemonHtmlCache` was already on, the
  counters used to count every request; they now count HTML pages and
  Markdown answers only, so their totals drop and the shares move toward
  page traffic.

- New histograms of the time to serve an HTML page from the HTML cache and on a miss, split by AI
  agents and other visitors: `daemon_html_latency_served_agent_us`,
  `daemon_html_latency_served_browser_us`, `daemon_html_latency_miss_agent_us` and
  `daemon_html_latency_miss_browser_us`. `daemon_html_latency_markdown_served_us` holds the time for
  Markdown answers. They are recorded on
  Apache, nginx and IIS, not on Envoy.

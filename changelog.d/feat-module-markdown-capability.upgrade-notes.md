- **The HTML cache can start storing and serving after upgrading both this
  module and the optimizer.** A site set to `DaemonHtmlCache serve-variants` or
  `serve-cached-html` that stayed in `report-only` only because the optimizer
  worker ran with `--agent-optimize` in `--html-mode full` starts storing pages
  and serving from the HTML cache (the Markdown copies, and with
  `serve-cached-html` the stored pages too) once this module and an optimizer
  that publishes C API 1.17 are both installed, with no configuration change.
  If you relied on that to keep the HTML cache from storing or serving, set
  `DaemonHtmlCache report-only` explicitly before upgrading.

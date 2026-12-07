- **The HTML cache no longer needs the optimizer worker in a Markdown mode.**
  With an optimizer that publishes C API 1.17, `DaemonHtmlCache serve-variants`
  and `serve-cached-html` now read the worker's own statement that it derives
  the Markdown copies of pages the module stores, which it does with
  `--agent-optimize` on in every `--html-mode` but `off`, `full` included.
  Before, the module stayed in `report-only` and logged that the worker's
  `html_mode` is not a Markdown mode unless the whole worker was switched to
  `markdown-static` or `markdown-rendered`, which also stopped HTML
  optimization on the optimizer's own nginx front. With an older optimizer
  worker or library the module keeps that earlier rule.

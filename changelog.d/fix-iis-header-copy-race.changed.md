- **IIS: response headers derived from page content are not sent.** On IIS,
  the HTML rewriter is held until the response headers have been copied in
  the send that starts the rewrite, so response headers that filters derive
  from page content (for example from `<meta http-equiv>` or preload hints)
  are not sent with that response; previously they appeared intermittently on
  large pages.

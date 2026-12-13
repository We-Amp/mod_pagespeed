- **IIS: response headers derived from page content are not added.** On IIS,
  response headers derived from page content (for example from
  `<meta http-equiv>` or preload hints) are not added; previously they
  appeared intermittently on large pages.

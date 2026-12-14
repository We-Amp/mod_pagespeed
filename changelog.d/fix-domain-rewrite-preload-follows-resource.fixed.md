- **`rewrite_domains` moves preload hints along with their resources.** With
  `MapRewriteDomain`, `<script type="module" src>` moved to the mapped host
  while its `<link rel="modulepreload">` stayed on the original host, so the
  browser fetched the module twice and the preload was wasted. A
  `rel="modulepreload"` hint and a `rel="preload"` hint with `as="script"`,
  `as="style"` or `as="image"` now get the same host as the resource they
  preload, including staying put when the resource does (`integrity=`, an
  unmapped domain). Plain hyperlinks are unchanged.

- **`rewrite_domains` moves module preload hints along with module scripts.**
  With `MapRewriteDomain`, `<script type="module" src>` moved to the mapped
  host while its `<link rel="modulepreload">` stayed on the original host, so
  the browser fetched the module twice and the preload was wasted. A
  `rel="modulepreload"` link now gets the same host as the module script,
  and stays put when the script does (`integrity=`, an unmapped domain).
  `rel="preload"` links and plain hyperlinks are unchanged.

- **nginx: files you store compressed are not compressed a second time.** Without
  a `gzip` directive in the configuration the module turns gzip on, and a
  stylesheet, script or other file whose compression is stated with `add_header
  Content-Encoding gzip;` was then compressed twice, so browsers could not read
  it.

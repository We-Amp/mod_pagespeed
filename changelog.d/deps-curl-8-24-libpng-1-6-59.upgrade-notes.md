- **HTTPS origins need a certificate with a Subject Alternative Name (Linux).**
  The bundled curl 8.24.0 no longer falls back to the subject Common Name when
  it checks the host name. This affects origin and proxy-origin HTTPS fetches
  by the curl fetcher on Linux for Apache, Envoy and nginx; Windows uses
  Schannel and is unaffected. The host name is still checked with
  `allow_self_signed`, so a self-signed or internal certificate without a
  Subject Alternative Name now fails. Reissue such certificates with a Subject
  Alternative Name that lists the host name.

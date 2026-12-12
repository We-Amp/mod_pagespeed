- **On Linux, HTTPS resource fetches made through the bundled curl library no
  longer accept a certificate that names the host only in its subject Common
  Name.** curl 8.24.0 drops the Common Name fallback, so the origin's
  certificate must list the host name in its Subject Alternative Name
  extension, as certificates from public certificate authorities already do.
  A self-signed or internal certificate without one now fails verification;
  reissue it with a Subject Alternative Name.

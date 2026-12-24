- **A script or stylesheet is only inlined where that cannot change its
  meaning.** A file is no longer inlined, imported or used for critical CSS when
  it is not served with the content type of a script or stylesheet, or where a
  browser could read it differently inside the page. In rare setups, text from a
  visitor in such a file could run as a script (cross-site scripting). The
  default filters are affected. Affected: 2.13.0 and earlier. Update
  recommended.

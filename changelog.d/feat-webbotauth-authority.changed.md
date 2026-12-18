- Web Bot Auth (nginx): the signed `@authority` now keeps a non-default port
  and a trailing dot, as RFC 9421 requires. Signatures that include them now
  verify; signatures that leave them out no longer do. Requests on the
  default ports 80 and 443 are unaffected.

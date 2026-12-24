- `inline_javascript` leaves a script with an `onload` attribute as it is.
  Browsers call that handler only for a script loaded from a URL, so after
  inlining it never ran.

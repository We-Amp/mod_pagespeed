- **Invalid rules in a stylesheet stay invalid.** A rule that browsers ignore
  could become a different, valid rule when the stylesheet was rewritten.
  `@charset` rules that browsers ignore are now left out. Affected: 2.13.0 and
  earlier. Update recommended.

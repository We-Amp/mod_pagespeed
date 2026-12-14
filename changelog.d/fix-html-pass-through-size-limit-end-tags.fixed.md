- **End tags are no longer appended after passed-through HTML.** With
  `MaxHtmlParseBytes` set, a page that the parser passed through unparsed
  after the limit (one token over 10 MB, or an end tag that browsers read as
  the end of a `noscript`, `noembed` or `noframes` element) got extra end
  tags written after its own. Such a page is now served with its exact bytes.

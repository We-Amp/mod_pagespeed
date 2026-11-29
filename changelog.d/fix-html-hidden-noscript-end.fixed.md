- **The parser now serves the rest of a page as received where it would
  read a `<noscript>`, `<noembed>` or `<noframes>` differently from
  browsers.** Browsers that run scripts end a `<noscript>` (and every
  browser ends a `<noembed>` or `<noframes>`) at the first matching end tag
  in its raw text. Where that end tag is not one the parser reads as such,
  or where the parser would end the element at a different end tag, the
  parser serves the rest of the page as received, from the markup that
  holds that end tag on, and treats the page's base URL as not known, as
  for a `<base>` inside a `<noscript>`. The same now holds for the rest of
  a page past the parse size limit or the nesting limit, unless the page's
  `<base>` comes before that point.
- **A `<style>` or an HTML comment inside a `<noscript>`, `<noembed>` or
  `<noframes>` is now left as written.** `rewrite_css` no longer minifies
  such a `<style>`, `outline_css` no longer moves it to an external file,
  and `remove_comments` no longer removes such a comment, as for scripts
  there. Images and links inside these elements are optimized as before.

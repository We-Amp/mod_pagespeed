- **A `<base>` inside `<template>`, `<noscript>`, `<noembed>` or `<noframes>`,
  or after a `<plaintext>`, no longer sets the page's base URL.** Browsers
  ignore a `<base>` in a template's content, and a browser that runs scripts
  reads the content of `<noscript>`, `<noembed>` and `<noframes>` as text, as it
  does everything after a `<plaintext>` start tag. Relative URLs after such a
  `<base>` are now resolved against the page URL, as browsers do. Because a
  browser that runs no scripts may still use a `<base>` inside one of the last
  three (or after a `<plaintext>` inside a `<noscript>`), such a page is now
  handled as having a base URL that cannot be checked: relative URLs are left as
  written, URLs are not trimmed, and URLs in CSS in the page, and in CSS inlined
  into it, are written absolute.
- **`<template/>`, `<title/>`, `<script/>`, `<style/>`, `<textarea/>`,
  `<xmp/>`, `<iframe/>`, `<noscript/>`, `<noembed/>` and `<noframes/>` keep
  their content.** Browsers ignore the slash on these start tags, so the
  element stays open up to its end tag. The parser closed it at once and
  treated what followed as markup of the page; it now keeps it open, as
  browsers do. The slash is written back, so the HTML written out is
  unchanged, except that a space before `/>` is dropped and one is added
  after a last attribute that has no value or no quotes (`<template a/>` is
  written `<template a />`). In XHTML served as XML, and in SVG and MathML,
  the slash still closes the element. Other elements, such as `<div/>`, are
  unchanged.
- **A cell or row end tag in a template's content now closes the cell or row
  from inside SVG or MathML content.** Browsers create a `<td>`, `<th>` or
  `<tr>` directly in a template's content (or in rows and sections there) and
  close it on its end tag, as in a table. The parser kept that end tag as text,
  so what followed stayed SVG or MathML content and a later `</template>`
  could end the outer template. Under another element in a template, where
  browsers drop the cell, nothing changes.
- **End tags with attributes, and tag names with characters such as `&` or
  `.`, are read as browsers read them.** Browsers ignore attributes after an
  end tag's name (`</p class="x">` ends the paragraph), and a tag name runs to
  whitespace, `/` or `>` (a NUL byte is part of it). The parser read such an
  end tag, or a start tag such as `<a&`, as text and parsed what followed it
  as markup. The HTML written out is unchanged.
- **XHTML pages served as XML are parsed as XML on nginx, Envoy and other
  servers that rewrite through the proxy path.** Before, only Apache passed
  the response's content type to the parser, so elsewhere an XHTML page was
  parsed by HTML rules, where `<script src="a.js"/>` would take the rest of
  the page as script text.
- **`<![CDATA[` in HTML content is read as browsers read it.** Outside SVG and
  MathML content, and outside XML documents, browsers do not honor a CDATA
  section: `<![CDATA[` starts a comment-like run that ends at the first `>`,
  and what follows is markup. The parser read up to `]]>`; it now does as
  browsers do. CDATA in SVG, MathML and XML is unchanged, and the HTML written
  out is unchanged.

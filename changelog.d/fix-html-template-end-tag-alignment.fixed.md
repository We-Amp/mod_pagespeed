- **Table end tags now close the cell, row or table from inside SVG or
  MathML HTML content.** When an HTML element was left open inside SVG
  `<foreignObject>` or a MathML text integration point within a table cell,
  `</td>`, `</th>`, `</tr>`, `</tbody>`, `</thead>`, `</tfoot>`, `</caption>`
  and `</table>` did not close the cell, so the rest of the page was parsed
  as SVG or MathML content and a following `<template>` was not treated as a
  template. Browsers close the cell there; the parser now does too. The HTML
  written out is unchanged, apart from the spelling of the end tags that
  close: they are written from the start tag's name, as for every other end
  tag.
- **`</noscript>`, `</noembed>` and `</noframes>` now close their element
  from inside a `<template>`, SVG or MathML.** Browsers parse the content of
  these elements as text up to the end tag. When a `<template>` or an SVG
  `<foreignObject>` was left open inside one, the end tag did not close it,
  and the rest of the page was parsed as part of it. Browsers close the
  element there; the parser now does too. Inside these elements, and inside
  `<plaintext>`, a table end tag or `</template>` is now kept as text, as
  browsers treat it. The HTML written out is unchanged.

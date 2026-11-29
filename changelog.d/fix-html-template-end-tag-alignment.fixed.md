- **Table end tags now close the cell, row or table from inside SVG or
  MathML HTML content.** When an HTML element was left open inside SVG
  `<foreignObject>` or a MathML text integration point within a table cell,
  `</td>`, `</th>`, `</tr>`, `</tbody>`, `</thead>`, `</tfoot>`, `</caption>`
  and `</table>` did not close the cell, so the rest of the page was parsed
  as SVG or MathML content and a following `<template>` was not treated as a
  template. Browsers close the cell there; the parser now does too. The HTML
  written out is unchanged.

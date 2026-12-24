- An HTML fragment that starts with a part of a table, such as `<tr>` or `<td>`,
  no longer gets a `<head/>` in front of it. Pages that insert such a fragment
  through a `<template>` element, as htmx does, lost its rows and cells.

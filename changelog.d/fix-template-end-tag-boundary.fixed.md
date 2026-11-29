- **An end tag inside a `<template>` no longer closes elements outside it.**
  A stray end tag in template content, such as a `</div>` with no open `<div>`
  inside the template, used to end the template and the outer element early
  in the parsed page, which filters then saw. Such a tag now stays inside the
  template, as browsers treat it. The HTML written out is unchanged.

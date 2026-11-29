- **An end tag omitted at end of input is written when content is added after it.**
  When a page ended inside an open element such as `<template>`, `<textarea>`,
  `<title>`, `<noscript>` or `<math>`, a script that a filter added at the end
  of `<body>` was written after it with no end tag in between, so browsers
  read the script as part of that element instead of running it. The missing end
  tags are now written before the added content. Pages that get nothing added
  after such an element are written out unchanged.

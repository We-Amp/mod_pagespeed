- **JavaScript: a line break after an `async function` value is kept.** When a
  script set a variable or a class field to an `async function` and ended that
  line without a semicolon, the minifier removed the line break. The next
  statement then followed on the same line, and the browser refused the whole
  script. The line break now stays.

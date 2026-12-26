- **Scripts that read their own address keep it.** A script that finds the folder of its other files with
  `document.currentScript.src`, or with `getAttribute("src")` on it, no longer worked after `inline_javascript` or
  `combine_javascript`: inside the page or in a combined file that address is empty or a different one, so the next
  file was requested from the wrong place. Such scripts now stay as they are, like scripts that search the page for
  their own tag. `AvoidRenamingIntrospectiveJavascript off` rewrites them again.
- **JavaScript: a regular expression after an `async function` declaration keeps its spaces.** The minifier read
  the slash after the declaration as a division, so two spaces inside the expression became one and it matched
  something else. It now treats the declaration as a whole statement, as it does for one without `async`.

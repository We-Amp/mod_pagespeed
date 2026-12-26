- **Scripts that read their own address keep it.** A script that finds the folder of its other files with
  `document.currentScript.src`, or with `getAttribute("src")` on it, no longer worked after `inline_javascript` or
  `combine_javascript`: inside the page or in a combined file that address is empty or a different one, so the next
  file was requested from the wrong place. Such scripts now stay as they are, like scripts that search the page for
  their own tag. `AvoidRenamingIntrospectiveJavascript off` rewrites them again.

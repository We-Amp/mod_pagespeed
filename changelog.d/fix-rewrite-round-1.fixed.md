- **Scripts that use their own address keep it.** A script that finds the folder of its other files with
  `document.currentScript.src`, or loads them with a relative `import()`, no longer worked after `inline_javascript`
  or `combine_javascript`: inside the page or in a combined file that address is empty or a different one, so the next
  file was requested from the wrong place. A script with `import()`
  or `document.currentScript` is no longer inlined or combined, except for a few direct uses that are known
  to keep working, such as `document.currentScript.dataset`. It is still minified and cache-extended.
  `AvoidRenamingIntrospectiveJavascript off` inlines and combines such scripts again.
- **JavaScript: a regular expression after an `async function` declaration keeps its spaces.** The minifier read
  the slash after the declaration as a division, so two spaces inside the expression became one and it matched
  something else. It now treats the declaration as a whole statement, as it does for one without `async`. A copy that
  an earlier version minified wrongly can stay in the cache after the upgrade until it expires or is purged.
- **Shards declared for the whole server get the right `Host` header.** This needed `ShardDomain` in the server
  configuration, and a virtual host that maps the sharded domain to its origin without a host header and rewrites
  another domain, mapped to the same origin with a host header, to it. Files on the shards were then fetched with the
  header of that other domain. They now get the header of the domain they are shards of.
- **Animated PNGs stay animated.** An animated PNG was converted, resized or put in a sprite as if it were a still
  image, so visitors saw one picture, sometimes one that is not part of the animation. Such files are now served as
  they are. A still copy made by an earlier version can stay in the cache after the upgrade: purge the cache if the
  site has animated PNGs.
- **An animated GIF with very short frames that look the same no longer plays too fast as WebP.** Such frames, of
  10 ms or less, now take as long in the WebP file as browsers show them in the GIF. A WebP file that is already in
  the cache changes when it is made again.

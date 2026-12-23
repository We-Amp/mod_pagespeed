- **nginx: a file served in place unchanged answers a browser's revalidation
  with 304.** A stylesheet or script that was already minified was sent again
  in full when the browser asked for it with the `ETag` it had received.

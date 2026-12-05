- **An in-place optimized resource expires with the file it was made from.**
  After the origin replaces a stylesheet or script, the new file is optimized
  in its place once the old one has expired.
- **A stylesheet keeps its `@import` when the imported file cannot be
  flattened under load.** The file is flattened by a later request.

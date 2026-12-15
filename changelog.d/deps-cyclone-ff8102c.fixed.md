- **Update the bundled Cyclone cache.** Fixes a rare data race when copying
  cached entries into memory, and opening a cache volume that does not exist
  yet without a size no longer leaves an empty file in its place.

- **JPEG photos with an EXIF orientation can come out turned or mirrored.** Many
  phones store photos this way. The optimized image can lose the orientation
  without its pixels being turned. This is not new in this release. Two
  workarounds, tested on nginx and Apache: exclude those photos with a
  `Disallow` line, or run the optimizer worker and set
  `ImagePreserveURLs on`. With the second, the addresses of images in your pages
  stay as they are, and images are not resized to the size in the HTML.

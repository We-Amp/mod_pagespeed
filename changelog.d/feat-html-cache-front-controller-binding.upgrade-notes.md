- **Apache and IIS bind every stored page to its target.** On Apache, a
  deploy that changes the document root or the handler stores every page
  once more, and servers that share a cache volume with different document
  roots or handlers replace each other's pages.

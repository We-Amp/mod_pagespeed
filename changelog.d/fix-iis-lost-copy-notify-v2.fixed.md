- **IIS: a lost optimized copy is written again.** When the optimized copy of
  a resource was lost from the cache, clients that take the optimized copy
  without compression were served the original bytes until the stored
  original expired. IIS now asks the optimizer to write the copy again, as
  Apache and nginx do.

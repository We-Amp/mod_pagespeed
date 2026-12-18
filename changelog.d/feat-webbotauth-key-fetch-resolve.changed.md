- A key-directory fetch now tries each address its host name resolves to, in
  order, until one returns a verified response, all within the fetch's time
  limit. The name lookup counts toward that limit too, so a slow name server
  no longer holds up a worker that is shutting down.

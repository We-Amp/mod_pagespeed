- **Apache and IIS: the HTML cache now checks the circuit breaker the way
  nginx does.** A request is not answered from the HTML cache while the
  breaker record cannot be read without waiting; it goes to the origin
  instead. After a breaker re-arm, the first request in each server process
  adopts the re-arm before it is decided, as before, and is the one request
  that may wait for the record and the purge-epoch file.

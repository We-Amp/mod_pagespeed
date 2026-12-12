- **Apache and IIS: the HTML cache now checks the circuit breaker the way
  nginx does.** A request is not answered from the HTML cache while the
  breaker record cannot be read without waiting; it goes to the origin
  instead. After a breaker re-arm, the first request in each server process
  that finds it adopts the re-arm before it is decided, and requests that
  arrive meanwhile wait for that check. The check can wait for the breaker
  record and the purge-epoch file; while the purge-epoch file cannot be
  read, it repeats at most every 5 seconds.

- **Apache and IIS: the HTML cache now checks the circuit breaker the way
  nginx does.** A request is not answered from the HTML cache while the
  breaker record cannot be read without waiting; it goes to the origin
  instead. After a breaker re-arm, the first request in each server process
  that finds it waits at most 250 ms for the background check to adopt the
  re-arm; other requests do not wait. A request that is not adopted in time
  goes to the origin.

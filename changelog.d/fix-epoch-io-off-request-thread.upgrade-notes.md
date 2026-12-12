- **Apache and IIS: the HTML cache now checks the circuit breaker the way
  nginx does.** A request is not answered from the HTML cache while the
  breaker record cannot be read without waiting, or holds a newer generation
  than the one the server process has adopted; it goes to the origin
  instead. After a breaker re-arm, cached answers resume at the next breaker
  check (within 5 seconds) rather than on the request that ran the check.

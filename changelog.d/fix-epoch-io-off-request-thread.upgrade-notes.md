- **Apache and IIS: the HTML cache now checks the circuit breaker the way
  nginx does.** A request is not answered from the HTML cache while the
  breaker record cannot be read without waiting; it goes to the origin
  instead. After a breaker re-arm, the first request in a server process
  that finds it waits at most 250 ms for the background check to adopt the
  re-arm; requests that find it while that check runs do not wait. If the
  check cannot adopt it (for example, the purge-epoch file cannot be read),
  the first such request of the next breaker interval waits again, so the
  wait is at most 250 ms per breaker interval (5 seconds at most) in each
  process. A request that is not adopted in time goes to the origin.

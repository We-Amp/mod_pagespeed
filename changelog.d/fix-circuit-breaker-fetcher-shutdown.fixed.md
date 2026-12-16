- **Envoy filter: background fetches now stop at shutdown when the circuit
  breaker is enabled.** With the fetch circuit breaker configured, the
  background fetch thread could keep running after the rest of the server
  had shut down. It now stops at shutdown.

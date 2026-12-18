- Web Bot Auth: a signed request no longer reads the metadata cache once
  per configured key directory to find its key. Each serving process keeps
  an index of the fetched directories' cached keys, rebuilt every few
  seconds, so a lookup costs the same with one directory or sixteen, and
  for a key id no directory has. A key a directory publishes is used within
  seconds of the refresh that cached it, by every process.
- Web Bot Auth counter document: when all 32 claimed-host places are
  taken, a new host takes the place with the lowest count and counts on
  from it, instead of starting again at 1 and moving the old count to
  `unknown_signer_other_hosts`. A host that sends more than 1 in 32 of these
  requests keeps its place; a count can include requests of hosts that held
  the place before. `unknown_signer_other_hosts` now holds only requests
  without a host the table can hold and the rare request that arrives while
  a place is being written.

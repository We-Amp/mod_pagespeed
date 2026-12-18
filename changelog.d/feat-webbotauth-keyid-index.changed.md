- Web Bot Auth: a signed request no longer reads the metadata cache once
  per configured key directory to find its key. Each serving process keeps
  an index of the fetched directories' cached keys, rebuilt every few
  seconds, so a lookup costs the same with one directory or sixteen, and
  for a key id no directory has. A key a directory publishes is used within
  seconds of the refresh that cached it, by every process; a directory that
  publishes an empty key set stops answering at the next rebuild.
- Web Bot Auth counter document: `unknown_signer_other_hosts` holds
  requests without a host the table can hold, and requests that arrive
  while another request is writing the place they would take; with many new
  hosts at once across worker processes, that can be a noticeable share.

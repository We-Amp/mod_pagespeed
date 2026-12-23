- Admin console on a per-host console: images skipped under load are now counted on Savings and URL
  detail. Before, they were missing there.
- Admin console on a per-host console: where the server keeps no statistics per host, the module's
  figures on Overview, Savings and URL detail are labelled "whole server", which they are. They were
  labelled "this host".
- Admin console: the console no longer stays blank in a browser whose language setting is one that
  JavaScript does not accept. It then shows numbers in the English form.
- Admin console on a per-host console: warnings that are certainly about another host, such as its
  statistics log, are left out of this host's count of recent warnings.

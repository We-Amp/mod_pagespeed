- **cPanel (EasyApache 4): the module's own pages are closed after the update.**
  If you never changed `/etc/apache2/conf.d/pagespeed.conf`, the update does this
  for you. If you did, your file stays as it is and the new one is next to it as
  `pagespeed.conf.rpmnew`. Then add a new block at the end of your own file: a
  line `<IfModule pagespeed_module>`, the six lines below, and a line
  `</IfModule>`. Restart Apache afterwards (`/scripts/restartsrv_httpd`).
  - `ModPagespeedStatisticsDomains Disallow *`
  - `ModPagespeedGlobalStatisticsDomains Disallow *`
  - `ModPagespeedMessagesDomains Disallow *`
  - `ModPagespeedConsoleDomains Disallow *`
  - `ModPagespeedAdminDomains Disallow *`
  - `ModPagespeedGlobalAdminDomains Disallow *`
  - To empty the cache you do not need these pages: run
    `touch /var/cache/mod_pagespeed/cache.flush` as root.
  - These lines do not cover the `PURGE` method, which is off by default. If you
    turned it on, anyone who can reach the server can empty the cache with it,
    other accounts on the server included. The simplest way to stop that,
    from 2.14.0, is `ModPagespeedBlockPurges all` in the server configuration. It
    refuses every purge over the network, and `cache.flush` keeps working. To keep `PURGE` for
    yourself, put this in the server configuration instead, with your own address:
    ```apache
    <Location "/">
      <If "%{REQUEST_METHOD} == 'PURGE' && ! -R '192.0.2.10'">
        Require all denied
        Satisfy All
      </If>
    </Location>
    ```
    Do not use an address of the server itself, such as `127.0.0.1`: every
    account can send requests from there. Use the block as it is: a shorter
    form does not hold on a server with other accounts.
  - To use a page, first replace `Require local` in the `<Location>` blocks of
    that file by a rule for your own address, such as `Require ip 192.0.2.10`.
    With `Require local`, every account on the server can open the page. Then add
    a line with `Allow` and a host name below the `Disallow` line of that page.
    The last line that matches counts, so an `Allow` line that you already have
    must move below the `Disallow` line too.

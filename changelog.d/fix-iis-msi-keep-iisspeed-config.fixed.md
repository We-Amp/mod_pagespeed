- **The IIS installer no longer hides an IISpeed configuration.** On a server
  moving from IISpeed, the installer seeded a default `pagespeed.config` at the
  server level and in the default web root, and because `pagespeed.config` is
  read before `iiswebspeed.config` the sites silently ran with default settings.
  The installer now skips the server-level default when an IISpeed server-level
  file is present (under `%ProgramData%\We-Amp\IISWebSpeed\`, or an
  `iiswebspeed.config` under `%ProgramData%\We-Amp\PageSpeed\`), and skips the
  web-root default on such a server or when the default web root holds an
  `iiswebspeed.config`. A server that already installed an affected version
  keeps the seeded files: remove them to let the IISpeed files apply again.

- IIS: the installation guide now says that a site needs its own
  `pagespeed.config` to be optimized. The machine-wide file only supplies
  defaults, and a new installation creates a site file in the default web root
  only. Sites that still use an `iiswebspeed.config` keep working with it.

- The sample configurations for nginx, in the installation guide and in the
  packages, no longer load the module a second time. The deb and rpm packages
  load it already, and nginx refused to start with the extra line.

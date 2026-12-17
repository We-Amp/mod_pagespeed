- **A module built from a git checkout shows the build stamp `source` in the
  admin console.** The console bundle committed in the source tree now carries
  the fixed stamp `source` instead of a `git describe` version such as
  `v2.12.0-73-g3ed44f2ed`, and it is refreshed at each release. Release
  packages and the release source tarball are unchanged: their console shows
  the release version. To stamp your own build with `git describe`, rebuild
  the console with `CONSOLE_VERSION_STAMP=describe
  pagespeed/system/console/build.sh` before building the module.

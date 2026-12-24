- **ASP.NET Core package: the app starts as the main process of a container.**
  An app that was process 1 of its container, the usual way to run one, stopped
  at startup because the bundled nginx did not start. `docker run --init` or
  `Sidecar.UseLaunchShim = false` is no longer needed for this.

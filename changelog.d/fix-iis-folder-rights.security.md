- **IIS: ordinary local users no longer have more rights than they need in the
  module's data folders.** They could create files in the folders for the cache,
  the logs and the server-level configuration under `C:\ProgramData\We-Amp`.
  On a normal install they could not change the files that the module had made
  there. This only concerns servers on which people or programs have an account
  of their own that is not an administrator. Affected: the IIS installer, 2.13.0
  and earlier. Update recommended. If you cannot update yet, use the commands in the
  [installation guide](https://modpagespeed.com/docs/install-iis/#folder-rights).

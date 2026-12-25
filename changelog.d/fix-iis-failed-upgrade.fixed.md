- **IIS: after an upgrade that fails and is rolled back, the sites are served
  without the module until the installer has run again.** Before, every site on
  the server could answer 503 until then. That can still happen when another
  program has the IIS configuration open during setup; run the installer again.

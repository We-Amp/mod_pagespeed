- **IIS: missing directories are created on the drive the path names.** For a
  path with forward slashes, such as `D:/logs/site`, the module created
  missing directories on the drive the server process runs from, so writing
  the file failed.

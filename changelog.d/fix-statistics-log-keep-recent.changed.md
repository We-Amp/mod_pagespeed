- **The default of `StatisticsLoggingMaxFileSizeKb` is now 2048** (was 1024).
  With the default sampling interval of ten minutes, a statistics log that has
  filled up once then always holds more than a day of history, about 33 to 67
  hours. Each log file, one for the whole server and one per virtual host, can
  take up to 1 MB more disk space. A configuration that sets the option keeps
  its own value.

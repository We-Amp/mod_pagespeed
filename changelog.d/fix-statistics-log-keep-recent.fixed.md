- **The statistics log keeps its recent history when it reaches its size
  limit.** With statistics logging on, a log file that passed
  `StatisticsLoggingMaxFileSizeKb` was deleted and started again from nothing,
  so the admin console's graphs and its savings history lost everything
  recorded so far, at a moment that depended on how full the file happened to
  be. The oldest samples are now dropped instead and the most recent half of
  the limit stays, so a log that has filled up once always covers between half
  the limit and the full limit of the latest samples.

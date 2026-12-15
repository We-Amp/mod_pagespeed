- **Directives that do nothing now say so.** `DomainShardCount`,
  `ExperimentSlot`, `FinderPropertiesCacheRefreshTimeMs`,
  `NonCacheablesForCachePartialHtml` and the `experiment_http2` filter log a
  deprecation warning, and `StatisticsLogging on` without `LogDir` logs a
  startup warning. Configurations keep loading unchanged. Several option
  help texts and one log message were corrected.

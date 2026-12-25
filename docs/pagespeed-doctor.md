# pagespeed-doctor

This guide is on modpagespeed.com:

- [pagespeed-doctor](https://modpagespeed.com/docs/pagespeed-doctor/): what it checks and how to read it

## Result codes

The values of `code` in the `--json` output:

| Check | Codes |
|-------|-------|
| D02 | `module_not_loaded`, `module_loaded_twice`, `module_file_missing`, `module_version_mismatch` |
| D03 | `directive_removed`, `directive_typo`, `directive_unknown`, `directive_scope`, `directive_arguments`, `directive_value_invalid`, `config_test_failed`, `directive_deprecated`; when skipped: `configtest_not_isolated` |
| D04 | `server_not_reachable`, `header_missing`, `module_off`, `module_standby`, `module_not_enabled`, `not_html`, `output_filter_missing`; when skipped: `curl_missing` |
| D05 | `nothing_to_optimize`, `not_optimized_yet`, `cache_control_not_rewritable`, `domain_not_authorized`, `resource_fetch_failures` |
| D11 | `cache_dir_missing`, `cache_dir_not_writable`, `root_owned_cache_files`, `optimizer_dir_wrong_owner`, `optimizer_dir_needs_group`, `optimizer_dir_denied`, `integrity_list_wrong_owner`, `cache_disk_full`, `configtest_unshielded`, `cache_path_relative` |
| D12 | `worker_not_running`, `worker_unreachable`, `user_not_in_group`, `worker_socket_denied`, `worker_health_missing`, `worker_degraded`, `worker_unhealthy`, `worker_health_unknown` |
| D13 | `library_missing`, `library_below_1_15`, `library_unknown` |
| D14 | `worker_config_missing`, `worker_agent_optimize_off` |
| D15 | `worker_html_mode` |
| D16 | `module_agent_optimize_off`, `policy_rule_refused`, `policy_rule_unreachable`, `policy_inherited_off_dropped`, `policy_rules_no_effect`, `policy_grace_no_effect`, `policy_grace_needs_1_18`, `policy_fill_capped`, `policy_fill_needs_1_15`, `policy_fill_to_all`, `policy_scope_widens` |
| D17 | `logdir_unset`, `logdir_not_writable` |
| D18 | `restart_order` |
| D13 to D18, skipped | `agent_serving_not_configured`, `serve_mode_off`, `worker_config_missing`, `proc_unavailable` |

## Packaging

The script lives in the module repo at `install/common/pagespeed-doctor`.
Each package installs it at `/usr/share/<package>/pagespeed-doctor` and
registers `/usr/sbin/pagespeed-doctor` with `update-alternatives`, so a host
with both the Apache and the nginx package has one command and no file
conflict. Its option tables are generated from the module source by
`test/doctor/doctor_tables.py`; `test/doctor/run-container-test.sh` runs it
against the public nginx package with a working and several broken
configurations.

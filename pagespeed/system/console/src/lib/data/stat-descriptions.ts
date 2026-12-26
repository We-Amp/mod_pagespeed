// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Operator-facing explanations of the statistics counters.
 *
 * The statistics registry carries counter *names* only -- there is no place in
 * the dump to hang a description on -- so this table is curated here in the
 * console. It has three layers, consulted in order:
 *
 *   1. `STAT_DESCRIPTIONS` -- an exact entry for a specific counter.
 *   2. `STAT_FAMILY_DESCRIPTIONS` -- a prefix entry describing a whole family,
 *      so a counter added to a known family still gets a useful explanation
 *      before anyone edits this file. The longest matching prefix wins.
 *   3. `NEUTRAL_STAT_DESCRIPTION` -- an honest "not described yet".
 *
 * The accompanying test asserts that every counter in the captured server
 * dumps has an exact description, so the table cannot silently rot as
 * counters are added. The family layer covers counters added later.
 *
 * Style rules for the text, enforced by the test:
 *   - Prose an operator can act on: what is counted, when it moves, and where
 *     useful what a non-zero value suggests. Not code paths.
 *   - No underscores. The search box matches descriptions as well as names, so
 *     a counter name quoted in the prose would make a name search match
 *     unrelated rows.
 */

/** The description of a counter this release never records a value for. */
export const NOT_RECORDED_DESCRIPTION = "Not recorded in this release. Always 0.";

/** The same, for the property cache's delete counters, with the reason kept. */
const NOT_RECORDED_NO_DELETE = "Not recorded in this release. Always 0: the property cache has no delete operation.";

/** The counters this release never records a value for: they always read 0. */
export const NOT_RECORDED_COUNTERS: ReadonlySet<string> = new Set([
  "html-worker-queue-depth",
  "rewrite-worker-queue-depth",
  "low-priority-worked-queue-depth",
  "statistics_404_count",
  "curl_fetch_last_check_timestamp_ms",
  "rule_pack_pages_skipped_error",
  "image_rewrites_squashing_for_mobile_screen",
  "critical_css_no_beacon_due_to_missing_data",
  "critical_css_skipped_due_to_charset",
  "pcache-cohorts-dom_deletes",
  "pcache-cohorts-beacon_asked_css_deletes",
  "pcache-cohorts-beacon_asked_images_deletes",
  "pcache-cohorts-beacon_css_deletes",
  "pcache-cohorts-beacon_images_deletes",
  "pcache-cohorts-dependencies_cohort_deletes",
]);

/** Shown when neither an exact nor a family entry matches. */
export const NEUTRAL_STAT_DESCRIPTION =
  "No description available yet for this counter.";

/** Where a counter's description came from. */
export type StatDescriptionSource = "exact" | "family" | "none";

/**
 * Exact, per-counter descriptions.
 *
 * Every entry here was written from the registration and increment sites in
 * the server source. A counter whose meaning could not be established from
 * the source is deliberately left out, so it falls through to its family
 * description rather than being described inaccurately.
 */
export const STAT_DESCRIPTIONS: Readonly<Record<string, string>> = {
  // ---------------------------------------------------------------------
  // In-place optimization (ipro)
  // ---------------------------------------------------------------------
  ipro_served:
    "In-place requests answered under the original URL. It counts the response, not the improvement: an unoptimized original served in place, and a not-modified response, are both counted here too.",
  ipro_not_in_cache:
    "In-place requests that found nothing cached for the URL, so the origin response is fetched and recorded for next time. Steady growth means cold or churning content.",
  ipro_not_rewritable:
    "In-place requests the server could not optimize, either because the URL is already known to be unoptimizable or because the lookup failed; the origin bytes are served unchanged.",

  daemon_html_evaluated:
    "HTML responses the HTML cache judged, including requests the request policy refused at the store. Not seen: on Apache, headers set by output filters that run after the report; on nginx built from its config file, expires and header directives.",
  daemon_html_would_store:
    "HTML responses the policy would store if storing were on. Inside the evaluated count.",
  daemon_html_would_store_no_notify:
    "Would-store responses that forbid transformation, so the optimizer would not be told about them. Inside the would-store count.",
  daemon_html_would_store_agent_default:
    "Pages judged storable (not entries written) only through the agents-only default lifetime (DaemonHtmlCacheAgentDefaultMaxAge): neither the origin nor the server configuration sent a caching header. Inside the would-store count.",
  daemon_html_would_store_rule_fill:
    "Pages judged storable (not entries written) only through a DaemonHtmlCachePolicy rule's default-max-age: no caching header was sent. Answered to agents only unless the rule itself says scope=all. Inside the would-store count.",
  daemon_html_would_store_validators_only:
    "Pages judged storable with no lifetime, kept only for their ETag or Last-Modified with no caching header, so never answered from. The agents-only default lifetime stores these for agents instead. Inside the would-store count.",
  daemon_html_would_store_bytes:
    "Total body bytes of the responses the policy would store.",
  daemon_html_refused:
    "HTML responses the policy would not store. The refused-by-reason counts made at the store add up to this; some reasons are also counted at each lookup.",
  daemon_html_refused_other:
    "Refusals for a reason this module has no counter for: an optimizer library newer than the module.",
  daemon_html_refused_method:
    "Refusals: the request method was not GET.",
  daemon_html_refused_status:
    "Refusals: the status was not 200.",
  daemon_html_refused_incomplete:
    "Refusals: a partial or incomplete body, or one too short to scan for personalisation.",
  daemon_html_refused_auth_request:
    "Refusals: the request carried credentials (Authorization or Proxy-Authorization, or a signed-in user). No response header overrides this.",
  daemon_html_refused_cookie_request:
    "Refusals: the request carried a cookie outside the ignore list (C API 1.15: before the response, under anonymous-only) and the page was not shareable. Counted at the store and at each lookup the cache makes.",
  daemon_html_refused_auth:
    "Refused before any read (C API 1.15): the request carried Authorization, Proxy-Authorization or a signed-in user. Counted at the store and at each lookup the cache makes (Markdown requests; with serve-cached-html, HTML ones too).",
  daemon_html_refused_path:
    "Refused (C API 1.15): the request path has a form the cache does not key, such as a parameter, an encoded slash or a dot segment.",
  daemon_html_refused_rule_off:
    "Stores refused because a DaemonHtmlCachePolicy off rule covers the path. Counted in every mode, report-only included.",
  daemon_html_refused_rule_noncanonical:
    "Stores refused because, with DaemonHtmlCachePolicy rules configured, the path is not in canonical form (an encoded byte, a dot segment or an empty segment), so no rule could be trusted to match it.",
  daemon_html_refused_cookie_echo:
    "Refusals (C API 1.15): the page repeats the value of an ignore-listed cookie. Counted in every mode, report-only included.",
  daemon_html_refused_set_cookie:
    "Refusals: the response sets a cookie.",
  daemon_html_refused_private:
    "Refusals: Cache-Control private.",
  daemon_html_refused_no_store:
    "Refusals: Cache-Control no-store, on the response or the request.",
  daemon_html_refused_no_lifetime:
    "Refusals: no freshness lifetime (or always revalidate) and no ETag or Last-Modified to revalidate with.",
  daemon_html_refused_no_lifetime_absent:
    "Part of the no-lifetime refusals: neither the origin nor the server configuration sent a caching header (Cache-Control or a targeted one, Edge-Control, Expires, Pragma, Surrogate-Control, X-Accel-Expires). Pages the agents-only default lifetime could store.",
  daemon_html_refused_no_lifetime_no_cache:
    "Part of the no-lifetime refusals: the origin or the server configuration sent a caching header that gives no usable lifetime, such as no-cache, max-age=0 or an Expires in the past.",
  daemon_html_refused_vary:
    "Refusals: Vary names more than Accept-Encoding. The decision log names the token.",
  daemon_html_refused_headers:
    "Refusals: a response header could not be reproduced on a cache hit. The decision log names it.",
  daemon_html_refused_nonce_csp:
    "Refusals: the Content-Security-Policy carries a nonce, which a stored copy cannot reuse.",
  daemon_html_refused_nonce_link:
    "Refusals: a Link header carries a nonce, which a stored copy cannot reuse.",
  daemon_html_refused_content_type:
    "Refusals: Content-Type is not text/html, or is sent twice.",
  daemon_html_refused_encoding:
    "Refusals: the origin sent the body compressed.",
  daemon_html_refused_size:
    "Refusals: the body is over the size cap.",
  daemon_html_refused_url:
    "Refusals: the address has a query, a percent sign, a fragment or a path parameter, or is an optimized URL; the HTML cache stores pages by their plain path.",
  daemon_html_refused_personalisation_signal:
    "Refusals: the body shows it was rendered for one visitor (a CSRF token, or a login, checkout or cart form).",
  daemon_html_unavailable:
    "HTML responses under a serving mode that nothing could classify: no optimizer configured, an optimizer library older than the policy, or a server without the HTML cache (Envoy). Report-only counts nothing here: without such a library it does nothing.",
  daemon_html_classify_failed:
    "HTML responses the optimizer library rejected as a malformed call. Expected to stay at zero.",
  daemon_html_log_dropped:
    "Decision lines not written: the per-second limit, the daily cap, or a file that could not be written. The counters still count these responses.",

  daemon_optimizer_api_minor:
    "The minor version of the optimizer library's API the module loaded for the HTML cache; 0 when no library is loaded. A gauge, not a count.",
  daemon_html_stored:
    "HTML responses stored for Markdown serving: entries written and kept. A store removed again because of a purge is counted as a store refused after a purge instead.",
  daemon_html_refused_budget:
    "Store refusals: the buffer budget for HTML bodies, one per web server process and shared by its sites, was exhausted.",
  daemon_html_refused_url_disagree:
    "Store refusals: the server and the module disagree about the request's URL. Shown as a warning.",
  daemon_html_refused_request_header:
    "Refused for a request header: a script's request, or (C API 1.15) a header the cache key does not contain. Counted at the store and again at each lookup the cache makes; the store's count is part of the evaluated and refused responses.",
  daemon_html_sidecar_write_failed:
    "Stores abandoned because the saved response headers could not be written; nothing is stored in that case.",
  daemon_html_sidecar_unpaired_stale:
    "Stored copies whose saved headers no longer pair with them, found stale. Expected to stay at zero; shown as a warning.",
  daemon_html_purge_race_refused:
    "Stores removed again because a purge covered them while they were being written. Counted as removed too, unless the copy was already gone.",
  daemon_html_removed:
    "Removal calls that succeeded: purges, lost purge races and refusal removals together.",
  daemon_html_removed_on_refusal:
    "Stored copies removed because the origin now answers with a response the policy refuses. Counted as removed too, unless the copy was already gone.",
  daemon_html_removed_rule_off:
    "Stored copies removed because a DaemonHtmlCachePolicy off rule now covers their path, at the first plain request for each. Counted as removed too.",
  daemon_html_rule_positive_ignored:
    "Responses whose path a DaemonHtmlCachePolicy rule with default-max-age=, grace= or scope= matched, but which hold a semicolon or a backslash, so the host's values applied instead. An off rule still applies to such paths.",
  daemon_html_restore_skipped:
    "Stores skipped because the entry already held the same body with the same freshness.",
  daemon_html_epoch_read_failed:
    "The site's purge record could not be read; the site's stored copies are treated as purged until it can. Expected to stay at zero; shown as a warning.",
  daemon_html_epoch_write_failed:
    "A purge could not be recorded on disk; the site's stored copies are then treated as purged. Expected to stay at zero; shown as a warning.",
  daemon_html_purge_remove_failed:
    "A purged stored copy could not be removed. Expected to stay at zero; shown as a warning.",
  daemon_html_breaker_tripped_hit_path:
    "Circuit breaker trips to serve-variants (the path that answers with stored pages misbehaved), each server process counting the trips it made. Expected to stay at zero; re-arm from the HTML cache panel.",
  daemon_html_breaker_tripped_content:
    "Circuit breaker trips to report-only (a stored page could have been answered to another client), each server process counting the trips it made. Expected to stay at zero; re-arm from the HTML cache panel.",
  daemon_html_breaker_rearmed: "Circuit breaker re-arms made from this server.",
  daemon_html_breaker_rearm_refused:
    "Re-arms refused because the record held a newer trip than the one named.",
  daemon_html_breaker_file_unreadable:
    "Times the circuit breaker's record could not be read, so the site ran report-only. Expected to stay at zero; shown as a warning.",
  daemon_html_trip_write_failed:
    "Circuit breaker trips that could not be written to their record; retried at every breaker tick. Expected to stay at zero; shown as a warning.",
  daemon_html_served_stale_grace_html:
    "Stored pages answered past their lifetime, inside the DaemonHtmlCacheGrace window, while a later request refreshes them. Part of the stored pages served.",
  daemon_html_served_stale_grace_markdown:
    "Markdown copies answered past their page's lifetime, inside the DaemonHtmlCacheGrace window. Part of the Markdown copies served.",
  daemon_html_grace_refresh:
    "Requests sent to the origin to store a page again that the grace window would have answered stale: at most one per page per 30 seconds in each server process.",
  daemon_html_removed_stale_refused:
    "Stored pages past their lifetime removed because the origin's new answer could not be stored (private, no-store, Set-Cookie and similar).",
  daemon_html_removed_stale_status:
    "Stored pages past their lifetime removed because the origin now answers with another final status (a redirect or a 4xx other than 429).",
  daemon_html_grace_vetoed_no_stale:
    "Lookups of a page past its lifetime that got no grace window because the origin said must-revalidate or proxy-revalidate. A no-cache page on the HTML path falls through as needing validation instead.",
  daemon_html_grace_vetoed_s_maxage:
    "Lookups of a page past its lifetime that got no grace window because the origin sent s-maxage without stale-while-revalidate.",
  daemon_html_grace_vetoed_client:
    "Lookups of a page past its lifetime that got no grace window because the request sent max-age or min-fresh.",
  daemon_html_grace_vetoed_cookie:
    "Lookups of a page past its lifetime that got no grace window because the request carried a cookie that keeps it from the cache.",
  daemon_html_grace_vetoed_agent_default:
    "Lookups of a page past its lifetime that got no grace window because the page was stored under DaemonHtmlCacheAgentDefaultMaxAge, which gets no automatic grace.",
  daemon_html_grace_vetoed_rule_fill:
    "Lookups of a page past its lifetime that got no grace window because the page was stored under a DaemonHtmlCachePolicy rule's default-max-age, which gets no automatic grace.",
  daemon_html_grace_vetoed_unparsed:
    "Lookups of a page past its lifetime that got no grace window because its stored header block predates C API 1.15 (no policy stamp); it gets grace once stored again.",
  daemon_html_serve_unavailable:
    "HTML responses seen in serve-variants mode while serving is not allowed: the optimizer library is below 1.15, not in a markdown mode, or its agent-optimize is off. It reports only meanwhile. Counts since start.",
  daemon_html_notify_sent:
    "Notifications sent to the optimizer about a stored HTML response, including a repeat request for a Markdown copy that was missing or out of date.",
  daemon_html_notify_limited:
    "Notifications to the optimizer held back by the per-URL rate limit.",
  daemon_html_serve_cached_html_unavailable:
    "HTML responses and Markdown requests seen while the optimizer library is below C API 1.15: serve-cached-html runs report-only on every server, so nothing is stored or served. Counts since start; a warning.",
  daemon_html_agent_class_c1:
    "HTML page responses (a 200 of an HTML type) and Markdown answers to a signed or verified agent (class 1; nginx and Apache with WebBotAuth on). Counted once per request on every server unless AgentClassCounters is off; no optimizer needed.",
  daemon_html_agent_class_c3:
    "HTML page responses (a 200 of an HTML type) and Markdown answers whose User-Agent names a known AI agent, or, with WebBotAuthAcceptUnknownSigners on, signed by an unknown signer (class 3). Counted once per request unless AgentClassCounters is off.",
  daemon_html_agent_class_c4:
    "HTML page responses (a 200 of an HTML type) and Markdown answers to everything else: browsers, search engine crawlers and unknown clients (class 4). Counted once per request on every server unless AgentClassCounters is off; no optimizer needed.",
  daemon_html_lookup_served_agent:
    "HTML cache lookups for signed and known AI agents answered with a stored page. Counts only the requests the agent class counters count, so it stays at zero with AgentClassCounters off.",
  daemon_html_lookup_miss_agent:
    "HTML cache lookups for signed and known AI agents that found no stored page to serve. Counts only the requests the agent class counters count, so it stays at zero with AgentClassCounters off.",
  daemon_html_lookup_served_browser:
    "HTML cache lookups for other visitors (browsers, crawlers and unknown clients) answered with a stored page. Counts only the requests the agent class counters count, so it stays at zero with AgentClassCounters off.",
  daemon_html_lookup_miss_browser:
    "HTML cache lookups for other visitors (browsers, crawlers, unknown clients) that found no stored page to serve. Counts only the requests the agent class counters count: zero with AgentClassCounters off.",
  daemon_html_agent_class_c1_not_ready:
    "HTML page responses counted as unsigned because the signature check had no verdict yet. Part of the class 3 or class 4 count.",
  daemon_html_agent_class_signature_failed:
    "HTML page responses whose request carried a signature that did not verify. Part of the class 3 or class 4 count.",
  daemon_html_served_html:
    "Stored pages answered to a request, after the page's own rewriting (serve-cached-html). The four counts by class add up to this.",
  daemon_html_served_html_c1:
    "Stored pages answered to a signed or verified agent.",
  daemon_html_served_html_c3:
    "Stored pages answered to a request whose User-Agent names a known AI agent.",
  daemon_html_served_html_markdown_preference:
    "Stored pages answered to a request that prefers Markdown but for which no Markdown copy could be sent.",
  daemon_html_served_html_unclassed:
    "Stored pages answered to a request that is none of the above, which happens with the scope set to all.",
  daemon_html_agent_html_requests:
    "GET and HEAD requests from a signed or known AI agent, not preferring Markdown, that passed the URL and request checks in serve-cached-html mode, served or not. Images, styles and scripts count too (the type is known only once read). The hit-share denominator.",
  daemon_html_shadow_sampled:
    "One in 16 of the requests the scope kept from the cache, whose stored page was looked up, to learn what scope all would have served.",
  daemon_html_would_serve_html:
    "Sampled requests that scope all would have answered from the stored page. Inside the sample count.",
  daemon_html_would_serve_body_differs:
    "Sampled would-serve pages for which the origin then answered with another body while the sampled page would still have been fresh. Expected near zero; read it before widening the scope. Shown as a warning.",
  daemon_html_fresh_body_changed:
    "A page stored again within its lifetime with another body. Information only: it points at pages that vary in ways the policy did not see.",
  daemon_html_hit_recorded:
    "A recording started for a request the stored page answered. Expected to stay at zero; shown as a warning.",
  daemon_html_hit_forbidden_header:
    "A stored header block held a line a hit never carries, and the hit was refused. Expected to stay at zero; shown as a warning.",
  daemon_html_unexpected_validate:
    "A validation was asked for although the request ruled it out. Expected to stay at zero; shown as a warning.",
  daemon_html_invalidated_unsafe:
    "Unsafe requests (POST, PUT, DELETE and similar) answered with a 2xx or 3xx status that fenced the page they name, and any page in Location or Content-Location, and asked for its removal.",
  daemon_html_invalidate_failed:
    "Removals after an unsafe request that failed. Shown as a warning.",
  daemon_html_internal_refused:
    "Lookups and stores refused for a request whose target cannot be bound, for example one another module answered first, and stores whose URL another module changed after it was read. The cause is in the decision log.",
  daemon_html_internal_stored:
    "Pages stored for a request an internal rewrite answered (a front controller, a fallback resource, a rewritten URL), bound to the target the server ran.",
  daemon_html_internal_served_html:
    "Stored pages answered for a request an internal rewrite answered, to a request the server sent to the same target.",
  daemon_markdown_internal_served:
    "Markdown copies answered for a request an internal rewrite answered, to a request the server sent to the same target.",
  daemon_html_restored_stamp_mismatch:
    "Stores that replaced a page recorded for another target or under other settings. A page whose rewrite rule alternates targets is stored again on each switch.",
  daemon_html_fallthrough_legacy_entry:
    "Requests that fell through because the stored page was written before C API 1.15 and carries no credential record. It is stored again on its next miss.",
  daemon_html_fallthrough_policy_mismatch:
    "Requests that fell through because the stored page was written under other cookie settings than the ones in force now.",
  daemon_html_fallthrough_credentialed:
    "Requests that fell through because the stored page's record forbids answering this request under the credentialed option.",
  daemon_html_fallthrough_scope:
    "Requests that fell through to the origin page because the scope does not admit them (for example, not an agent, with scope agents).",
  daemon_html_fallthrough_capped:
    "Requests that fell through because the stored page is older than the longest time pages are served (DaemonHtmlCacheMaxAge).",
  daemon_html_fallthrough_conditional:
    "Requests that fell through to the origin page because they are conditional (If-None-Match or If-Modified-Since).",
  daemon_html_fallthrough_no_rewriter_filter:
    "Requests whose stored page could have been answered but went to the origin, because the module's HTML rewriter is not in the request's filter chain under its own name (Apache).",
  daemon_html_fallthrough_path:
    "Requests that fell through to the origin page because of the request path's form, or the stored page's.",
  daemon_html_fallthrough_serve_queue_full:
    "Requests whose stored page was not read because the server had no room to queue the read off its event thread (nginx); the request went to the origin.",
  daemon_html_fallthrough_rule_off:
    "Requests not looked up because a DaemonHtmlCachePolicy off rule covers the path (Markdown and HTML requests).",
  daemon_html_fallthrough_rule_noncanonical:
    "Requests not looked up because, with DaemonHtmlCachePolicy rules configured, the path is not in canonical form.",
  daemon_html_fallthrough_busy:
    "Requests that went to the origin because another process held the stored page, or its saved response headers, for longer than a read waits. The page may be stored; the next request normally finds it.",
  daemon_html_fallthrough_mode:
    "Expected to stay at zero: in serve-cached-html, the optimizer library did not read a lookup of the stored page (an HTML request, or a Markdown request falling back to it) as one although the module did.",
  daemon_html_fallthrough_auth_request:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the request carried credentials.",
  daemon_html_fallthrough_cookie_request:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the request carried a cookie and the stored page was not marked shareable (under the explicit-public credential policy).",
  daemon_html_fallthrough_client_no_cache:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the client asked for no cached answer.",
  daemon_html_fallthrough_needs_validation:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the stored page must be checked with the origin first.",
  daemon_html_fallthrough_stale:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the stored page is past its lifetime and no grace window applies.",
  daemon_html_fallthrough_headers_not_reproducible:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the saved response headers could not be reproduced.",
  daemon_html_fallthrough_sidecar_missing:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the saved response headers are missing.",
  daemon_html_fallthrough_purged:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the stored page was purged.",
  daemon_html_fallthrough_absent:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because nothing is stored for the URL (a miss).",
  daemon_html_fallthrough_method:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the request method is not served (not GET or HEAD).",
  daemon_html_fallthrough_range:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the request has a Range or If-Range header.",
  daemon_html_fallthrough_cors:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the request is a cross-origin (Origin) request.",
  daemon_html_fallthrough_no_transform:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the request forbids transformation (no-transform).",
  daemon_html_fallthrough_skew:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin because the stored page's time lies more than 5 seconds after the request's (a clock step).",
  daemon_html_fallthrough_other:
    "Lookups of the stored page in serve-cached-html (HTML requests, and Markdown requests that fall back to it) that went to the origin for a reason the optimizer library gave and this module has no counter for. Expected to stay at zero.",
  daemon_html_would_fallthrough_fresh:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason fresh, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_mode:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason mode, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_auth_request:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason auth request, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_cookie_request:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason cookie request, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_client_no_cache:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason client no cache, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_needs_validation:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason needs validation, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_stale:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason stale, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_headers_not_reproducible:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason headers not reproducible, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_sidecar_missing:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason sidecar missing, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_purged:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason purged, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_absent:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason absent, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_binding_stale:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason binding stale, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_parent_stale:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason parent stale, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_method:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason method, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_range:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason range, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_cors:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason cors, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_no_transform:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason no transform, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_withheld:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason withheld, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_skew:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason skew, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_scope:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason scope, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_capped:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason capped, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_conditional:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason conditional, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_credentialed:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason credentialed, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_legacy_entry:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason legacy entry, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_policy_mismatch:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason policy mismatch, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_request_header:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason request header, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_path:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason path, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_no_acceptable_encoding:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason no acceptable encoding, had the scope admitted them. Nothing was served because of it.",
  daemon_html_would_fallthrough_other:
    "Shadow sample: sampled requests that would have fallen through to the origin page for the reason other, had the scope admitted them. Nothing was served because of it.",
  daemon_markdown_served:
    "Requests answered with a Markdown copy of the page (200).",
  daemon_markdown_not_modified:
    "Requests answered 304 because the client already holds the current Markdown copy.",
  daemon_markdown_served_without_preference:
    "The optimizer library said to serve Markdown to a request that did not ask for it; nothing was sent and the request fell through. Must stay at zero.",
  daemon_markdown_transport_conflict:
    "A Markdown answer still carried a Content-Encoding or Content-Range header (a compression or range filter ignored the module's no-compress mark). Must stay at zero. On Apache a stage that applies the compressed copy's own coding a second time is not detected.",
  daemon_markdown_served_br:
    "Markdown answers (200) sent as the brotli copy the optimizer stored, for a request that accepts br. Needs an optimizer library with C API 1.16.",
  daemon_markdown_served_gzip:
    "Markdown answers (200) sent as the gzip copy the optimizer stored, for a request that accepts gzip. Needs an optimizer library with C API 1.16.",
  daemon_markdown_served_identity:
    "Markdown answers (200) sent uncompressed: the request accepts no compression, or prefers none, or no compressed copy was ready. Needs an optimizer library with C API 1.16.",
  daemon_markdown_encoded_copy_missing:
    "Markdown requests that preferred a compressed copy the optimizer has not stored (yet, or any more); the uncompressed copy or the next coding was used instead.",
  daemon_markdown_encoded_copy_unbound:
    "Markdown requests that preferred a compressed copy made from an earlier version of the Markdown copy; it is never sent, and the uncompressed copy or the next coding was used instead.",
  daemon_markdown_compress_demand_sent:
    "Requests to the optimizer to write the compressed copies of a page's Markdown copy, sent at most once per page per server process after a compressed copy was missing or out of date.",
  daemon_markdown_coded_fallback:
    "Markdown answers sent uncompressed although a compressed copy was ready, because a body filter of the server (for example nginx's sub or SSI filter for Markdown) would have rewritten the compressed bytes.",
  daemon_markdown_fallthrough_no_acceptable_encoding:
    "Markdown requests that fell through to the origin page because they accept no coding the Markdown copy is stored in (for example identity;q=0 with no compressed copy ready).",
  daemon_markdown_fallthrough_fresh:
    "Expected to stay at zero. Fresh is the reason the optimizer gives when it has a copy to serve; this counter exists so every reason has one. A count means the library said fresh without serving the Markdown copy.",
  daemon_markdown_fallthrough_mode:
    "Expected to stay at zero: the optimizer did not read the request as asking for Markdown although the module did. Requests not served because of the mode or because serving is not active are not counted here (see the serving-unavailable counter).",
  daemon_markdown_fallthrough_auth_request:
    "Markdown requests that fell through to the origin page because the request carried credentials.",
  daemon_markdown_fallthrough_cookie_request:
    "Markdown requests that fell through because the request carried a cookie and the stored page was not marked shareable.",
  daemon_markdown_fallthrough_client_no_cache:
    "Markdown requests that fell through to the origin page because the client asked for no cached answer.",
  daemon_markdown_fallthrough_needs_validation:
    "Expected to stay at zero for Markdown requests; a page that needs revalidation counts as parent stale.",
  daemon_markdown_fallthrough_stale:
    "Expected to stay at zero for Markdown requests; a page that is not fresh counts as parent stale.",
  daemon_markdown_fallthrough_headers_not_reproducible:
    "Markdown requests that fell through to the origin page because the saved response headers could not be reproduced.",
  daemon_markdown_fallthrough_sidecar_missing:
    "Markdown requests that fell through to the origin page because the saved response headers are missing.",
  daemon_markdown_fallthrough_purged:
    "Markdown requests that fell through to the origin page because the stored copy was purged.",
  daemon_markdown_fallthrough_absent:
    "Markdown requests that fell through because nothing is stored for the URL, or the page is stored but no Markdown copy has been made from it yet (or the copy could not be read).",
  daemon_markdown_fallthrough_busy:
    "Markdown requests that fell through because another process held the stored page or its Markdown copy for longer than a read waits. The copy may be stored; the next request normally gets it.",
  daemon_markdown_fallthrough_binding_stale:
    "Markdown requests that fell through because the Markdown copy was made from an earlier version of the page.",
  daemon_markdown_fallthrough_parent_stale:
    "Markdown requests that fell through because the page the copy was made from is no longer fresh, or is older than the copy's own lifetime.",
  daemon_markdown_fallthrough_method:
    "Markdown requests that fell through to the origin page because the request method is not served (not GET or HEAD).",
  daemon_markdown_fallthrough_range:
    "Markdown requests that fell through to the origin page because the request has a Range or If-Range header.",
  daemon_markdown_fallthrough_cors:
    "Markdown requests that fell through to the origin page because the request is a cross-origin (Origin) request.",
  daemon_markdown_fallthrough_no_transform:
    "Markdown requests that fell through because the stored response, or the request, forbids transformation (no-transform).",
  daemon_markdown_fallthrough_withheld:
    "Markdown requests that fell through to the origin page because the optimizer has withheld a Markdown copy for this page.",
  daemon_markdown_fallthrough_skew:
    "Markdown requests that fell through because the stored page's time lies more than 5 seconds after the request's (a clock step).",
  daemon_markdown_fallthrough_sidecar_unpaired:
    "Markdown requests that fell through to the origin page because the saved headers do not pair with the stored copy.",
  daemon_markdown_fallthrough_url_disagree:
    "Markdown requests that fell through to the origin page because the server and the module disagree about the URL.",
  daemon_markdown_fallthrough_request_header:
    "Markdown requests that fell through to the origin page because the request came from a script (X-Requested-With: XMLHttpRequest, X-MicrosoftAjax or X-Prototype-Version).",
  daemon_markdown_fallthrough_path:
    "Markdown requests that fell through to the origin page because of the request path's form (C API 1.15).",
  daemon_html_upgrade_restores:
    "Pages stored before C API 1.15 that were stored again on their next miss.",
  daemon_html_served_credentialed_refused:
    "Answers (Markdown or a stored page) the credential policy forbids, refused at the last step. Expected to stay at zero; shown as a warning.",
  daemon_markdown_fallthrough_other:
    "Markdown requests that fell through because the optimizer library could not classify the request, the answer could not be sent, or for a reason this module has no counter for.",
  daemon_markdown_unconditional_hit:
    "Unconditional Markdown requests (GET, preferring Markdown, with no If-None-Match or If-Modified-Since) answered with the Markdown copy. Repeats count each time.",
  daemon_markdown_unconditional_miss_no_copy:
    "Unconditional Markdown requests for a fresh, servable stored page that had no Markdown copy yet; they got the HTML page.",
  daemon_markdown_unconditional_miss_no_page:
    "Unconditional Markdown requests with no servable stored page: none stored, purged, unpaired headers, or recorded for a request with credentials.",
  daemon_markdown_unconditional_miss_stale_page:
    "Unconditional Markdown requests whose stored page was past its lifetime. A page that must always be validated, or a request that sent Cache-Control, counts as excluded instead.",
  daemon_markdown_unconditional_excluded:
    "Unconditional Markdown requests that the request itself (cookies, credentials, Cache-Control, range, origin) or the configuration ruled out of a Markdown answer.",
  daemon_markdown_unconditional_unmapped:
    "Unconditional Markdown requests that ended with a reason this module has no bucket for. Must stay at zero; the first of each reason is logged.",

  ipro_daemon_served:
    "In-place requests answered with an optimized variant from the optimizer's cache, including not-modified revalidations. This is the hit count for optimizer output.",
  ipro_daemon_served_original:
    "In-place requests answered with the stored original's own bytes: the volume held no optimized variant yet, which is every response while the optimizer is down or still working on the URL. The response carries the origin's own weak ETag, not the optimizer's.",
  ipro_daemon_fallthrough:
    "In-place requests the optimizer declined (nothing cached, or only a stale variant) or could not be asked because this process had no usable handle on its cache volume; the ordinary path serves them.",
  ipro_daemon_fallthrough_purged:
    "In-place requests whose optimized copy is older than a purge; the ordinary path serves them until the optimizer makes a new one. Also rises after a restart, until the last purge time is read, and after a few hundred URL purges, as older files refresh once.",
  ipro_daemon_purge_epoch_read_failed:
    "Failed reads of the time of a site's last purge from the optimizer's cache. While the reads fail, the site's optimized files are not served from the optimizer's cache, and the ordinary path serves them. Normally zero.",
  ipro_daemon_served_css:
    "In-place CSS requests served from the optimizer's cache since the web server started or reloaded.",
  ipro_daemon_served_js:
    "In-place JavaScript requests served from the optimizer's cache since the web server started or reloaded.",
  ipro_daemon_served_image:
    "In-place image requests served from the optimizer's cache since the web server started or reloaded.",
  ipro_daemon_served_image_original_bytes:
    "Bytes of the originals behind the optimized images served from the optimizer's cache, per response sent. For a stored compressed copy: the original's approximate size in that compression. HEAD and range requests and 304 responses are not counted.",
  ipro_daemon_served_image_optimized_bytes:
    "Bytes of the optimized images served from the optimizer's cache, as sent, per response sent. Subtract it from the original bytes for the saving in delivery, which can be negative. Counted apart from what the module optimized itself.",
  ipro_daemon_served_css_original_bytes:
    "Bytes of the originals behind the optimized stylesheets served from the optimizer's cache, per response sent. For a stored compressed copy: the original's approximate size in that compression. HEAD and range requests and 304 responses are not counted.",
  ipro_daemon_served_css_optimized_bytes:
    "Bytes of the optimized stylesheets served from the optimizer's cache, as sent, per response sent. Subtract it from the original bytes for the saving in delivery, which can be negative. Counted apart from what the module optimized itself.",
  ipro_daemon_served_js_original_bytes:
    "Bytes of the originals behind the optimized scripts served from the optimizer's cache, per response sent. For a stored compressed copy: the original's approximate size in that compression. HEAD and range requests and 304 responses are not counted.",
  ipro_daemon_served_js_optimized_bytes:
    "Bytes of the optimized scripts served from the optimizer's cache, as sent, per response sent. Subtract it from the original bytes for the saving in delivery, which can be negative. Counted apart from what the module optimized itself.",
  ipro_daemon_served_other:
    "In-place requests of other optimizable types served from the optimizer's cache since the web server started or reloaded.",
  ipro_daemon_fallthrough_css:
    "CSS requests the optimizer's cache declined; counted per class once the origin response names the type, so a decline whose type is never learned stays only in the total.",
  ipro_daemon_fallthrough_js:
    "JavaScript requests the optimizer's cache declined; counted per class once the origin response names the type, so a decline whose type is never learned stays only in the total.",
  ipro_daemon_fallthrough_image:
    "Image requests the optimizer's cache declined; counted per class once the origin response names the type, so a decline whose type is never learned stays only in the total.",
  server_start_ms:
    "When the web server's main process started, as a Unix timestamp in milliseconds. A configuration reload does not change it; 0 means not known.",
  server_reload_generation:
    "Configuration reloads since the web server started: 0 after a start, one more per reload.",
  process_start_ms:
    "When the module's shared statistics started counting, in milliseconds since the epoch: the window every module-side number on the console covers.",
  optimizer_volume_attached_ms:
    "The last time a web server process reported the optimizer's cache open; renewed about once a minute while requests come in.",
  optimizer_volume_failed_ms:
    "The last time a web server process reported that it could not use the optimizer's cache; 0 when none has. Over once it is 3 minutes older than the last report of an open cache.",
  optimizer_volume_failing_since_ms:
    "Since when a web server process has not been able to use the optimizer's cache; 0 when none is known to.",
  optimizer_volume_reason:
    "Why the optimizer's cache could not be used, as a code with the last failed report; the Overview's finding says it in words.",
  optimizer_volume_gave_up_ms:
    "The last time a web server process reported that it no longer tries to open the optimizer's cache until it is restarted; 0 when none has.",
  daemon_html_latency_since_ms:
    "When the HTML cache serving latency histograms started counting, in milliseconds since the epoch; they start over with the module's statistics.",
  ipro_daemon_refresh_notified:
    "Refresh signals sent to the optimizer after it offered a variant that was past its freshness lifetime, asking it to discard and rebuild that variant set.",
  ipro_daemon_refresh_notify_failed:
    "Refresh signals that could not be delivered to the optimizer. Sustained growth points at a broken notification socket, leaving stale variants unhealed.",
  ipro_daemon_served_original_only:
    "Stored-original responses with no optimized copy of any kind cached (stylesheets and scripts once per URL per time window, images on every response). Climbing while the optimizer is healthy means it makes no copies for those URLs.",
  ipro_daemon_heal_notified:
    "Requests to the optimizer to remake a missing optimized copy, sent after serving the stored original. Counts asks, not repairs.",
  ipro_daemon_heal_notify_failed:
    "Those requests that could not be sent. Climbing means the optimizer is not receiving them.",
  daemon_serve_declined_no_site:
    "In-place requests the optimizer path declined because their site has no cache identity. Normally zero.",
  daemon_record_declined_no_site:
    "Origin responses not recorded for the optimizer because their site has no cache identity. Normally zero.",
  ipro_daemon_fallback_notified:
    "Notifications sent after serving a near-match variant, asking the optimizer to build the exact variant this client asked for (viewport, pixel density, data saving, image format).",
  ipro_daemon_fallback_notify_failed:
    "Variant-request notifications that failed to send. Non-zero while near-match serves continue means variant sets will not converge; check the optimizer's notification socket.",

  ipro_recorder_resources:
    "In-place recordings started, that is origin responses the server began capturing for future optimization. Each finished recording also lands in exactly one outcome counter, so the outcomes trail this one by whatever is still in progress.",
  ipro_recorder_inserted_into_cache:
    "Recordings that completed and stored the resource, so later requests for that URL can be optimized in place.",
  ipro_recorder_not_cacheable:
    "Recordings abandoned because the response's caching headers forbid storing it. Expected for private responses; a large share means little content is eligible for in-place optimization.",
  ipro_recorder_failed:
    "Recordings that ended without a complete, storable response: a truncated response, or a write or decompression error. A visitor who navigates away mid-download also lands here, so a slow trickle is normal.",
  ipro_recorder_dropped_due_to_load:
    "Recordings abandoned at once because the configured limit on concurrent recordings was already reached. Sustained growth suggests raising that limit.",
  ipro_recorder_dropped_due_to_size:
    "Recordings abandoned because the response was larger than the configured maximum recordable size. The URL is remembered as not cacheable for a while.",
  ipro_recorder_dropped_content_type:
    "Recordings abandoned because the response was not an image, stylesheet or script. Normal for HTML, PDFs, fonts and plain text passing through.",
  ipro_recorder_empty:
    "Recordings abandoned because the origin returned a valid but zero-byte success response. The skip is remembered so the empty resource is not retried constantly.",
  ipro_recorder_error_status:
    "Recordings abandoned because the origin returned a client or server error for the resource. Non-zero points at broken or missing assets referenced by your pages.",
  ipro_recorder_skipped_transient:
    "Recordings skipped because the origin returned a status that may soon become a success, such as not-modified or partial content. Nothing is remembered, so the next request retries.",

  in_place_oversized_opt_stream:
    "In-place responses that grew past what can be cached while being transferred, forcing the server to stop buffering and stream the original bytes to the client instead.",
  in_place_uncacheable_rewrites:
    "In-place optimizations allowed on a response that was not cacheable, or had already expired. It requires two options together: optimizing uncacheable resources, and waiting in place for the optimized result.",

  // ---------------------------------------------------------------------
  // Zero-copy serving
  // ---------------------------------------------------------------------
  zerocopy_serve_aliased:
    "Cached optimized responses sent straight out of the shared memory region instead of being copied first, counted once per response. Which requests qualify differs by server, so compare it with the other counters in this family rather than with total traffic.",
  zerocopy_serve_copied_out:
    "Responses that copied the body rather than sending it in place. Structural on nginx (compression, HTTP/2 or 3, ranges, subrequests) and on IIS (always the last block of an aliased response), so a near-total count is normal on both. Degradation only on Apache.",
  zerocopy_serve_renew_fail_reset:
    "Serves reset because the shared region was overwritten while the response was still being sent, so no correct body could be delivered. Any sustained rate warrants cache tuning.",
  zerocopy_serve_ineligible:
    "On Apache, responses not sent in place at all: any output filter outside a short allowlist -- TLS and HTTP/2 are outside it, so an HTTPS site always lands here -- plus buffered fetches, non-200 responses, subrequests, header-only and range requests.",
  zerocopy_serve_aborted:
    "On IIS, responses abandoned for reasons other than an overwritten region, namely memory allocation or submission failures. Non-zero indicates resource pressure in the serving path. Always zero on other servers.",
  zerocopy_serve_ring_refills:
    "On nginx, body windows handed to the client while streaming a large cached response over HTTP/2 or HTTP/3, counted once per window rather than once per response. Normal activity. Always zero on other servers, and on a site with no HTTP/2 or HTTP/3 traffic.",
  zerocopy_serve_stall_timeouts:
    "On nginx, HTTP/2 streams ended because the client stopped reading a large cached response for longer than the send timeout. A few are normal; a steady rate means clients abandon transfers or the timeout is too short. Always zero on other servers.",

  // ---------------------------------------------------------------------
  // Serving stale content, and error responses
  // ---------------------------------------------------------------------
  num_fallback_responses_served:
    "Times a stale cached copy was served because the origin fetch returned an error, keeping the site up on stale content. Non-zero means the origin is failing for those resources.",
  num_fallback_responses_served_while_revalidate:
    "Times a stale cached response was served immediately while a fresh copy was fetched in the background. Expected traffic when serving stale while revalidating is on.",
  slurp_404_count:
    "Requests in record-and-replay proxy mode that could not be satisfied and were answered with a not-found. Only meaningful on test or capture setups.",
  resource_404_count:
    "Not-found responses returned for optimized resource URLs. A steadily rising value suggests stale optimized URLs in upstream caches, or a configuration mismatch between servers.",

  // ---------------------------------------------------------------------
  // Reuse of optimization results, and the optimization workers
  // ---------------------------------------------------------------------
  rewrite_cached_output_hits:
    "Optimizations that finished before the page's buffered output had to be sent, so their result could be applied to that page. A deadline outcome, not a cache outcome.",
  rewrite_cached_output_misses:
    "Lookups for a stored optimization decision that found nothing usable, so the work had to be redone. Sustained high values mean a cold, undersized or churning cache. Not comparable with the hits counter, which measures a deadline instead.",
  rewrite_cached_output_missed_deadline:
    "Optimizations still unfinished when the page's buffered output had to be sent, so the original content went out and the result was kept for next time. Individual requests can ask to wait for every optimization instead, and those never land here.",
  num_rewrites_executed:
    "Optimization jobs actually started in the background. A rough measure of optimization work performed rather than reused from cache.",
  num_rewrites_dropped:
    "Optimization jobs cancelled before running because the server was shedding load or shutting down. Persistent growth means workers are saturated and pages go out unoptimized.",
  num_rewrites_abandoned_for_lock_contention:
    "Optimizations dropped immediately, without waiting, because the exclusive lock for that resource could not be taken, or because the server was shutting down. The lock case means another worker is already doing that same work.",
  rewrite_budget_contexts_hits:
    "Rewrites left undone: the page had started as many rewrites as one page may. The per-page limits are fixed.",
  rewrite_budget_input_bytes_hits:
    "Rewrites stopped: the page's rewrites had loaded as many input bytes as one page may.",
  rewrite_budget_input_loads_hits:
    "Rewrites that waited (not dropped): the page had as many input loads in progress as one page may.",
  rewrite_budget_partition_entries_hits:
    "Rewrites left undone: the page's rewrites had used up the result entries one page may hold.",
  total_rewrite_count:
    "HTML documents fully processed by the module, counted once per document when parsing finishes. Effectively the volume of pages the module rewrites.",
  num_flushes:
    "Points reached while parsing HTML where buffered output had to be sent onward. Frequent ones shrink the window available for optimizing, so they can reduce coverage.",
  num_conditional_refreshes:
    "Revalidations where the origin answered not-modified and the stored copy was reused. High values are good: content is confirmed fresh without downloading it again.",
  num_proactively_freshen_user_facing_request:
    "Background refreshes started because a served cached resource was close to expiring. Non-zero means proactive freshening is active and hiding refetch latency from visitors.",
  num_resource_fetch_successes:
    "Fetches of original resources from the origin or upstream that returned content usable for optimization.",
  num_resource_fetch_failures:
    "Fetches of original resources that failed or returned unusable content. A rising value means resources cannot be retrieved, and so cannot be optimized.",
  num_resource_fetches_original_gone:
    "Fetches made to answer a request for an optimized (.pagespeed.) URL whose original the origin no longer has (404 or 410), usually a crawler or an old copy of a page. Nothing needs doing.",
  resource_fetch_construct_successes:
    "Requests for an optimized resource URL that were successfully rebuilt on demand. Cheap resources are always rebuilt rather than looked up, so this counts more than just cache misses.",
  resource_fetch_construct_failures:
    "Requests for an optimized resource URL that could not be rebuilt, including jobs that could not be queued. Sustained values mean broken or expired optimized URLs are erroring.",
  resource_fetches_cached:
    "Requests for an optimized resource answered straight from cache with no reconstruction work. The desired outcome for optimized asset traffic.",
  resource_url_domain_acceptances:
    "Referenced URLs the server was permitted to optimize under its domain authorization rules.",
  resource_url_domain_rejections:
    "Referenced URLs left untouched because their domain is not authorized for optimization. High values usually mean missing authorization entries for a CDN or third-party host.",
  num_cache_control_rewritable_resources:
    "Fetched resources whose caching headers and content made them safe to optimize.",
  num_cache_control_not_rewritable_resources:
    "Resources judged unsafe to optimize for any reason: not cacheable, expired, marked no-transform, empty, but also a failed fetch, a client or server error, or a fetch shed under load. One resource can be counted once per filter.",
  not_cacheable:
    "Resources that cache extension refused because their response headers are not proxy-cacheable. High values mean origin caching headers are blocking longer asset lifetimes.",
  cache_extensions:
    "Resource references rewritten to a long-lived cacheable URL, counted when the change is applied to the page.",
  domain_rewrites:
    "URLs in the page rewritten to a different domain by domain mapping or sharding rules.",
  url_trims:
    "URLs in the page shortened by removing the part that is redundant with the page's own address.",
  url_trim_saved_bytes:
    "Total bytes of HTML saved by shortening those URLs. A direct measure of the payload reduction that URL trimming delivers.",
  converted_meta_tags:
    "HTML meta tags whose equivalent was copied into the real response headers, letting caches and clients act on them without parsing the page.",
  csp_blocked_rewrites:
    "Times a content security policy blocked loading a resource, using an optimized URL, or inlining an image as a data URI. Other refusals under the same policy are silent, so 0 does not mean the policy blocks nothing.",
  num_css_inlined:
    "Stylesheet references replaced by their content directly in the page, removing a separate request.",
  num_js_inlined:
    "Script references replaced by their content directly in the page, counted only when the script really was inlined.",
  page_load_count:
    "Page load reports received from the browser instrumentation beacon. The denominator for the reported average load time.",
  total_page_load_ms:
    "Sum of the load times, in milliseconds, from those beacon reports. Divide by the page load count for the average; the two are not updated as one atomic step.",
  statistics_404_count: NOT_RECORDED_DESCRIPTION,

  // ---------------------------------------------------------------------
  // The HTTP cache
  // ---------------------------------------------------------------------
  cache_hits:
    "HTTP cache lookups that returned a usable, still-fresh response. Rising with traffic is healthy; a low share against misses means most requests do origin work.",
  cache_misses:
    "HTTP cache lookups that did not yield a usable response, whether absent, expired or rejected by validity checks. Persistently high means poor reuse and more origin fetches.",
  cache_backend_hits:
    "Lookups where the cache backend actually returned stored bytes, before freshness was judged. Compare with the hit count to see how much stored content is being discarded as stale.",
  cache_backend_misses:
    "Lookups where the cache backend had nothing stored at all. High values point to an undersized, cold or failing cache backend.",
  cache_fallbacks:
    "Misses where a stale copy was nevertheless available and could be used as a fallback. Non-zero means content is expiring faster than it is being refreshed.",
  cache_expirations:
    "Misses caused specifically by the stored entry having passed its expiry. A high share of all misses suggests short cache lifetimes on your origin responses.",
  cache_inserts:
    "Responses written into the HTTP cache after passing cacheability checks. Near zero alongside heavy traffic means responses are being judged uncacheable.",
  cache_deletes:
    "Explicit removals of entries from the HTTP cache. A purge does not delete entries, so this normally stays at zero.",
  cache_time_us:
    "Total microseconds spent in HTTP cache operations. Dominated by lookups -- it is added to once per cache level per lookup, and again on each write -- so a rising total tracks cache latency, not write volume.",
  cache_flush_count:
    "Cache purges observed and applied. Not one per purge: a purge is counted once per configured site and once per worker process that applies it, so a single purge can move this by a large step.",
  purges_blocked:
    "Purges over the network that were refused: by BlockPurges, or because a public console purges only for the server itself. The error log says which.",
  client_directives_ignored:
    "Requests that asked for a fresh copy or an unchanged response and got the usual answer, because IgnoreClientDirectives says so. Counted only where honouring the request would have given another answer.",
  cache_flush_timestamp_ms:
    "When the most recently applied cache purge took effect, in milliseconds since 1970. A value, not a rate. Set only when the cache is cleared by touching the cache.flush file; purges from this console do not change it.",

  cache_batcher_coalesced_gets:
    "Lookups merged into a request already in progress for the same key instead of hitting the cache again. High values mean the batcher is effectively suppressing duplicate work.",
  cache_batcher_queued_gets:
    "Lookups held in a queue because the parallel-lookup limit was already reached. Steady growth means the external cache is not keeping up with request concurrency.",
  cache_batcher_dropped_gets:
    "Lookups abandoned and answered as not-found because the limits on requests in progress and on queued requests were both full. Any non-zero value means capacity limits are costing you hits under load.",

  compressed_cache_original_size:
    "Total bytes offered for storage before compression. The ratio to the compressed size is your effective compression rate.",
  compressed_cache_compressed_size:
    "Total bytes actually stored after compression. Compare against the original size to judge how much space compression is saving.",
  compressed_cache_corrupt_payloads:
    "Stored values that could not be decompressed and were treated as misses. Any non-zero value indicates corruption or truncation in the cache backend.",

  file_cache_hits:
    "Lookups in the main cache volume that found the key, whether the value came from its memory tier or from storage. Servers configured with several cache locations all report into this one counter.",
  file_cache_misses:
    "Main-volume lookups that did not find the key. A high share means the cache is cold, too small, or evicting aggressively.",
  file_cache_inserts:
    "Writes handed to the main cache volume. Counted as the write is submitted, so a write the cache then rejects is still counted here.",
  file_cache_deletes:
    "Deletions handed to the main cache volume, counted as the deletion is submitted whether or not the key was there.",
  file_cache_small_hits:
    "Hits in the small-object tier, a separate area for metadata and property entries so large-payload churn cannot evict them. The tier is on by default; when it cannot be carved out these lookups fall back to the main volume.",
  file_cache_small_misses:
    "Small-object tier lookups that found nothing.",
  file_cache_small_inserts: "Entries written into the small-object tier.",
  file_cache_small_deletes: "Entries explicitly removed from the small-object tier.",

  shm_cache_hits:
    "Shared-memory metadata cache lookups that found the key. A high hit share means worker processes are sharing optimization metadata well.",
  shm_cache_misses:
    "Shared-memory metadata cache lookups that found nothing. Persistently high suggests the shared segment is too small for your working set.",
  shm_cache_inserts:
    "Writes handed to the shared-memory cache, counted as submitted rather than as completed.",
  shm_cache_deletes:
    "Deletions handed to the shared-memory cache, counted as submitted whether or not the key was there.",

  cyclone_cache_hits:
    "Lookups the disk cache engine satisfied, from either its memory tier or disk. Equals the sum of the memory-tier and disk hit counters.",
  cyclone_cache_misses:
    "Lookups the disk cache engine actually performed and could not satisfy. Lookups made while the cache is shut down or was never started return empty without being counted here.",
  cyclone_cache_ram_hits:
    "Hits served from the engine's in-memory tier without touching disk. A high share of all hits means your hot set fits in memory.",
  cyclone_cache_disk_hits:
    "Hits that required reading the cache file. A high share against memory-tier hits suggests enlarging the memory tier.",
  cyclone_cache_inserts:
    "Values successfully written to the disk cache. Compare with the failure count to see whether writes are landing.",
  cyclone_cache_deletes:
    "Keys removed from the disk cache. Deleting a key that was not there still counts as a success.",
  cyclone_cache_failures:
    "Writes the disk cache engine rejected, including every write attempted while it is shut down or was never started. Any sustained non-zero value means an unwritable, unhealthy or absent cache. Writes skipped under momentary contention are not counted.",
  cyclone_cache_bytes_read:
    "Total bytes returned by successful disk cache reads. Use it with the hit count to see average entry size and read volume.",
  cyclone_cache_bytes_written:
    "Total bytes accepted by successful disk cache writes. Rapid growth against a fixed cache size implies heavy eviction churn.",

  memcached_async_hits:
    "Hits on the asynchronous memcached view used by the request path.",
  memcached_async_misses:
    "Asynchronous memcached lookups that found nothing. A high share means poor reuse or an undersized memcached pool.",
  memcached_async_inserts:
    "Writes submitted to memcached through the asynchronous view.",
  memcached_async_deletes:
    "Deletions submitted to memcached through the asynchronous view.",
  memcached_blocking_hits:
    "Hits on the blocking memcached view, used where a synchronous answer is required. Usually far lower volume than the asynchronous view.",
  memcached_blocking_misses:
    "Blocking-view memcached lookups that found nothing.",
  memcached_blocking_inserts:
    "Writes submitted to memcached through the blocking view.",
  memcached_blocking_deletes:
    "Deletions submitted to memcached through the blocking view.",

  redis_async_hits: "Hits on the asynchronous Redis view used by the request path.",
  redis_async_misses:
    "Asynchronous Redis lookups that found nothing. A high share means poor reuse, eviction pressure, or a short configured entry lifetime.",
  redis_async_inserts: "Writes submitted to Redis through the asynchronous view.",
  redis_async_deletes: "Deletions submitted to Redis through the asynchronous view.",
  redis_blocking_hits:
    "Hits on the blocking Redis view, used where a synchronous answer is required.",
  redis_blocking_misses: "Blocking-view Redis lookups that found nothing.",
  redis_blocking_inserts: "Writes submitted to Redis through the blocking view.",
  redis_blocking_deletes: "Deletions submitted to Redis through the blocking view.",

  "pcache-cohorts-dom_hits":
    "Property-cache hits for the page-structure group. Higher is better: filters can reuse what earlier requests learned about the page.",
  "pcache-cohorts-dom_misses":
    "Page-structure lookups that found nothing, so that knowledge must be relearned. Expected on first views; persistently high means entries are being evicted.",
  "pcache-cohorts-dom_inserts":
    "Writes of page-structure properties back to the property cache.",
  "pcache-cohorts-dom_deletes": NOT_RECORDED_NO_DELETE,
  "pcache-cohorts-beacon_asked_css_hits":
    "Property-cache hits for what visitors' browsers were asked to measure about the style rules at the top of a page.",
  "pcache-cohorts-beacon_asked_css_misses":
    "Lookups for a page whose style rules no browser was asked to measure yet, or whose entry was evicted.",
  "pcache-cohorts-beacon_asked_css_inserts":
    "Page requests that asked a browser to measure style rules, so it tracks instrumented traffic, not beacons that came back.",
  "pcache-cohorts-beacon_asked_css_deletes": NOT_RECORDED_NO_DELETE,
  "pcache-cohorts-beacon_asked_images_hits":
    "Property-cache hits for what visitors' browsers were asked to measure about the images at the top of a page.",
  "pcache-cohorts-beacon_asked_images_misses":
    "Lookups for a page whose images no browser was asked to measure yet, or whose entry was evicted.",
  "pcache-cohorts-beacon_asked_images_inserts":
    "Page requests that asked a browser to measure images, so it tracks instrumented traffic, not beacons that came back.",
  "pcache-cohorts-beacon_asked_images_deletes": NOT_RECORDED_NO_DELETE,
  "pcache-cohorts-beacon_css_hits":
    "Property-cache hits for what in-page beacons reported about the style rules at the top of a page.",
  "pcache-cohorts-beacon_css_misses":
    "Lookups for a page without beacon reports on its style rules, so optimizations that need them cannot apply yet. High values mean beacons are not coming back, or entries are evicted.",
  "pcache-cohorts-beacon_css_inserts":
    "Beacon reports on style rules that were accepted and stored.",
  "pcache-cohorts-beacon_css_deletes": NOT_RECORDED_NO_DELETE,
  "pcache-cohorts-beacon_images_hits":
    "Property-cache hits for what in-page beacons reported about the images at the top of a page.",
  "pcache-cohorts-beacon_images_misses":
    "Lookups for a page without beacon reports on its images, so optimizations that need them cannot apply yet. High values mean beacons are not coming back, or entries are evicted.",
  "pcache-cohorts-beacon_images_inserts":
    "Beacon reports on images that were accepted and stored.",
  "pcache-cohorts-beacon_images_deletes": NOT_RECORDED_NO_DELETE,
  "pcache-cohorts-dependencies_cohort_hits":
    "Property-cache hits for the dependency group, which records the resource dependencies discovered for a page. The group is only looked up when an enabled filter asks for it, so a stock configuration leaves this at zero.",
  "pcache-cohorts-dependencies_cohort_misses":
    "Dependency-group lookups that found nothing. Unless an enabled filter needs dependency data the group is skipped entirely rather than looked up and missed, so a stock configuration leaves this at zero.",
  "pcache-cohorts-dependencies_cohort_inserts":
    "Writes of dependency information into the property cache, made only when an enabled filter asked for the dependency group. Zero in a stock configuration.",
  "pcache-cohorts-dependencies_cohort_deletes": NOT_RECORDED_NO_DELETE,

  memcache_timeouts:
    "Memcached operations that failed because the server did not answer in time. Any sustained non-zero value points to an overloaded server or too tight a timeout.",
  memcache_error_burst_size:
    "Errors counted in the current short error window. Reaching the threshold makes the server treat memcached as unhealthy and stop using it until the window clears.",
  memcache_last_error_checkpoint_ms:
    "When the current error-counting window started, in milliseconds since 1970. A marker, not a rate; a recent value means errors are ongoing.",

  redis_cluster_redirections:
    "Times a cluster node redirected an operation to a different node, forcing a retry. Steady growth means a stale slot map and avoidable extra round trips.",
  redis_cluster_slots_fetches:
    "Times the cluster slot-to-server map was fetched again. Frequent refetches indicate an unstable or resharding cluster.",

  purge_cancellations:
    "Pending purges abandoned because the shared purge lock could not be acquired in time. Non-zero means some purges silently did not take effect and need retrying.",
  purge_contentions:
    "Times writing or verifying the purge file failed, usually from lock contention or a permissions problem. Sustained non-zero values mean purges are unreliable.",
  purge_file_parse_failures:
    "Lines in the purge file that could not be parsed. Non-zero indicates a corrupt or hand-edited purge file.",
  purge_file_stats:
    "Times the purge file was read from disk. Grows steadily from routine polling; a sharp rise means frequent purge activity across worker processes.",
  purge_file_write_failures:
    "Purges that failed because the purge file could not be written or verified. Non-zero usually means a filesystem permissions or space problem.",
  purge_file_writes:
    "Times the purge file was rewritten, once per batch of applied purges.",
  purge_index:
    "A shared revision number bumped whenever the purge set changes, telling other worker processes to re-read the purge file. Not a count of purges.",

  downstream_cache_purge_attempts:
    "Purges the server decided to send to a caching layer in front of it, because it now has a better optimized version of a page. Zero means the feature is off or never triggers.",
  successful_downstream_cache_purges:
    "Purges to that downstream cache that were answered with success. A large gap below the attempt count means your proxy or CDN is rejecting them.",

  stdio_fs_outstanding_ops:
    "Filesystem operations in progress right now. This can fall as well as rise; a value stuck high means input and output are blocked or stalled.",
  stdio_fs_slow_ops:
    "Filesystem operations that took longer than the configured slow threshold; each also logs an error. Non-zero points to a slow or contended disk.",
  stdio_fs_total_ops:
    "Filesystem operations performed since startup, counted only while latency tracking is configured. A flat zero means tracking is off, not that there was no activity.",

  // ---------------------------------------------------------------------
  // Fetching from origins, queues and worker pools
  // ---------------------------------------------------------------------
  curl_fetch_request_count:
    "Outgoing fetches that ran to completion, counted once per finished fetch whether it succeeded or failed.",
  curl_fetch_bytes_count:
    "Total response body bytes received by completed outgoing fetches. Use it with the request count to gauge average origin response size and upstream bandwidth.",
  curl_fetch_time_duration_ms:
    "Total milliseconds spent on completed outgoing fetches. Divide by the request count for average origin latency; it grows faster than requests when origins slow down.",
  curl_fetch_cancel_count:
    "Outgoing fetches cancelled before they finished, most often fetches still queued or in progress when a server process shuts down. Counted as neither a success nor a failure; a steady rise tracks process recycling, not origin trouble.",
  curl_fetch_active_count:
    "Outgoing fetches in progress right now. A persistently high value means fetches are piling up against a slow or unresponsive origin.",
  curl_fetch_timeout_count:
    "Outgoing fetches that hit the configured fetch timeout. A rising value points at an origin that is too slow or unreachable, or a timeout set too tight.",
  curl_fetch_failure_count:
    "Outgoing fetches that ended in a transport-level failure, such as a connection error, a timeout, or a secure request refused because secure fetching is off.",
  curl_fetch_cert_errors:
    "Fetches that failed on a certificate problem: untrusted, expired or unverifiable. Non-zero means an origin's certificate or your trust store needs attention.",
  curl_fetch_ultimate_success:
    "Fetches that completed and returned a usable final status. This is the usable-response count, as opposed to merely completed fetches.",
  curl_fetch_ultimate_failure:
    "Fetches with no usable outcome: a transport failure, a timeout, or a completed fetch whose status was an error. Client cancellations are excluded.",
  curl_fetch_last_check_timestamp_ms: NOT_RECORDED_DESCRIPTION,

  http_fetches:
    "Fetches that finished, counted for this site alone. Per-site counting is on by default on nginx and IIS and off by default on Apache; where it is off, this stays at zero.",
  http_bytes_fetched:
    "Total response body bytes received on the wire by those fetches, counted before any decompression. A compressed origin response is counted at its compressed size, not its expanded size.",
  http_approx_header_bytes_fetched:
    "Estimated total size of the response headers on those fetches. Useful next to the body byte count to spot origins returning unusually heavy headers.",

  total_fetch_count:
    "Completed requests for optimized resource URLs, whether the fetch succeeded or failed. This tracks how much of your traffic is optimized-asset serving.",
  "dropped-fetch-count":
    "Background fetches shed because the per-host or global fetch queue was already full. Sustained growth means background optimization is being throttled by a slow origin.",
  "queued-fetch-count":
    "Background fetches deferred into a per-host queue because that host already had its maximum outstanding requests. Growth means rate limiting is actively kicking in.",
  "current-fetch-queue-size":
    "Background fetches sitting in the deferred queues across all hosts right now. Staying near the configured maximum means fetches are about to start being dropped.",
  "current-expensive-operations":
    "Costly optimization operations running concurrently right now. It is capped at a configured bound; sitting at the cap means new optimizations are being turned away.",

  url_input_resource_hit:
    "Times a resource needed as input to an optimization was found in the HTTP cache, so no origin fetch was required. Higher is better.",
  url_input_resource_miss:
    "Times an input resource was not cached and had to be fetched from the origin and stored. A high ratio against hits suggests short cache lifetimes or too small a cache.",
  url_input_resource_recent_fetch_failure:
    "Times an input resource was skipped because a recent fetch failure for that URL was still remembered. Persistent growth points at a broken or unreachable resource URL.",
  url_input_resource_recent_uncacheable_failure:
    "Times an input resource was skipped because it was recently found to be uncacheable, and the configuration does not allow optimizing uncacheable resources.",
  url_input_resource_recent_uncacheable_miss:
    "Times a remembered uncacheable or load-shed result was deliberately ignored and the resource fetched anyway, because the request was user-facing or the option allows it.",

  font_service_input_resource_hit:
    "Cache hits for a stylesheet fetched from the hosted font service, avoiding a fetch. Tracked separately because those responses vary by browser.",
  font_service_input_resource_miss:
    "Font service stylesheets that were not cached and had to be fetched.",
  font_service_input_resource_recent_fetch_failure:
    "Times a font service resource was skipped because a recent fetch failure for it was still remembered. Growth suggests the font service is unreachable.",
  font_service_input_resource_recent_uncacheable_failure:
    "Times a font service resource was skipped because it was recently found uncacheable and uncacheable resources are not being optimized.",
  font_service_input_resource_recent_uncacheable_miss:
    "Times a remembered uncacheable or load-shed font service result was ignored and the resource fetched again, typically because the request was user-facing.",

  // The worker queue depths: three of NOT_RECORDED_COUNTERS.
  "html-worker-queue-depth": NOT_RECORDED_DESCRIPTION,
  "rewrite-worker-queue-depth": NOT_RECORDED_DESCRIPTION,
  "low-priority-worked-queue-depth": NOT_RECORDED_DESCRIPTION,

  "named-lock-rewrite-scheduler-granted":
    "Times an optimization obtained the exclusive lock for its cache key and was allowed to proceed. Effectively the number of optimizations started under the scheduler.",
  "named-lock-rewrite-scheduler-denied":
    "Times an optimization could not get its lock because another worker held it, so that attempt was abandoned. High values mean duplicate work is being suppressed, usually healthy.",
  "named-lock-rewrite-scheduler-locks-held":
    "Optimization locks held right now. It should track your concurrency and fall back toward zero when idle; a stuck non-zero value hints at stalled optimizations.",
  "named-lock-rewrite-scheduler-released-not-held":
    "Times a finishing optimization tried to release a lock it no longer owned, normally because the lock had been stolen after running past the steal deadline. Small numbers are benign.",
  "named-lock-rewrite-scheduler-stolen":
    "Times an optimization lock was taken from a holder that kept it past the steal timeout. Steady growth suggests optimizations outlast the steal window, causing redundant work.",

  num_deadline_alarm_invocations:
    "Times an optimized-resource fetch missed its deadline and was detached, so the original content was served while optimization continued in the background.",
  child_start_count:
    "Serving processes started since the counters started. Apache starts more of them when traffic rises.",
  child_shutdown_count:
    "Times a worker process shut the optimization module down in an orderly way. Restarts and reloads move it, and so does routine worker recycling; a crashing worker never gets to increment it.",
  beacon_overflow_count:
    "Browser measurement reports that arrived flagged as truncated because the payload exceeded its size budget. A high value means some measurement data is being lost.",
  timestamp_:
    "When the most recent statistics snapshot was written to the console log, in milliseconds since 1970. Present only when statistics logging to a file is on.",
  _purge_flush_timestamp_ms:
    "The time of the cache.flush file that last emptied the cache, in milliseconds since 1970. A value, not a rate. The web server's processes use it to tell each other.",
  _purge_poll_timestamp_ms:
    "When the purge file was last polled, in milliseconds since 1970. Internal bookkeeping used to pace polling, not a health signal.",

  web_bot_auth_key_directory_fetch_disabled:
    "1 while Web Bot Auth key-directory fetches are off for at least one server because its FetchHttps setting relaxes certificate or host-name checks; 0 otherwise. A local key file still works.",
  web_bot_auth_verified_signed_requests:
    "On nginx and Apache, requests whose signature verified against a published key: either a confirmed bot or a signed agent. Needs both the classification option and its separate counting option turned on, and both default to off.",
  web_bot_auth_unknown_signer:
    "On nginx and Apache, requests with well-formed, fresh signature material whose key names no key in any configured key source. They are treated as unsigned whatever WebBotAuthAcceptUnknownSigners says; counted only with the separate counting option on.",
  web_bot_auth_other_signature_requests:
    "On nginx and Apache, requests that carried signature material from a different signing scheme rather than the bot one. They are treated as unsigned; the counter keeps them visible instead of silently ignored.",

  "proxy-all-mode-all-requests":
    "Requests handled while the server acts as a full proxy for another origin. The denominator for the other counters in this family.",
  "proxy-all-mode-pagespeed-requests":
    "Proxied requests recognised as optimized-resource URLs and served straight from the optimization pipeline rather than passed through to the origin.",
  "proxy-all-mode-publisher-rejected-requests":
    "Proxied requests refused by configuration because the URL or its headers matched a decline rule. The client gets a short blocked-by-the-administrator page.",
  "proxy-all-mode-without-domain-config-requests":
    "Proxied requests for which no domain-specific configuration was found, so defaults were used. Large numbers usually mean a domain is missing from your proxy configuration.",
  "proxy-all-mode-without-domain-config-resource-requests":
    "The subset of those requests that were for optimized resources rather than pages. Useful for telling whether missing domain configuration is affecting assets specifically.",

  // ---------------------------------------------------------------------
  // Rule packs
  // ---------------------------------------------------------------------
  rule_pack_loads:
    "New versions of a rule pack file read and put in use.",
  rule_pack_load_errors:
    "New versions of a rule pack file that could not be read or parsed; the version loaded earlier, if any, stays in use, and with none the pack is off. The log names the error.",
  rule_pack_loads_signed:
    "Rule pack versions whose signature verified, once per process per version.",
  rule_pack_refused_unsigned:
    "Packs refused with signing required: no signature file.",
  rule_pack_refused_signature_unreadable:
    "Packs refused with signing required: the signature file is unreadable or malformed.",
  rule_pack_refused_publisher_mismatch:
    "Packs refused with signing required: signed by a key other than the pack's publisher.",
  rule_pack_refused_unknown_key:
    "Packs refused with signing required: the signing key is not trusted.",
  rule_pack_refused_bad_signature:
    "Packs refused with signing required: the signature does not match, so the file changed after signing.",
  rule_pack_refused_duplicate_id:
    "Pack files refused because a file loaded earlier on the host has a pack with the same id.",
  rule_pack_pages_evaluated:
    "Pages a rule pack evaluated (host listed, a rule matches the path), once per pack per page.",
  rule_pack_pages_modified:
    "Pages a rule pack changed, in the HTML or the response headers.",
  rule_pack_pages_would_modify:
    "Pages a rule in report mode would have changed; the decision log says how.",
  rule_pack_pages_skipped_host_not_listed:
    "Pages skipped: the pack lists no site for the host.",
  rule_pack_pages_skipped_no_head:
    "Pages skipped: no head for the head rules.",
  rule_pack_pages_skipped_malformed_head:
    "Pages skipped: where the head ends could not be known, such as an element in it never closed.",
  rule_pack_pages_skipped_not_rewritable:
    "Pages skipped: what a change touches had already been sent on.",
  rule_pack_pages_skipped_size_limit:
    "Pages skipped: the changes would add more bytes than one page may.",
  rule_pack_pages_skipped_error: NOT_RECORDED_DESCRIPTION,
  rule_pack_decisions_applied:
    "Rule decisions carried out: an element or header added, changed or removed.",
  rule_pack_decisions_would_apply:
    "Rule decisions that would have changed the page, in report mode.",
  rule_pack_decisions_claimed:
    "Rules that acted on nothing because an earlier pack on the host holds the same target.",
  rule_pack_late_removed:
    "Elements of an already decided kind found later in the page and removed or corrected.",
  rule_pack_late_unremovable:
    "Such late elements that had already been sent on, so stayed.",
  rule_pack_headers_set:
    "Link response headers a rule set or replaced.",
  rule_pack_headers_flushed:
    "Header changes not made because the headers had already been sent.",
  rule_pack_decision_log_lines:
    "Lines written to the rule pack decision log, each decision once per process.",
  rule_pack_decision_log_dropped:
    "Decision lines not written: the daily cap, or an unwritable log file.",

  // ---------------------------------------------------------------------
  // Image optimization
  // ---------------------------------------------------------------------
  image_rewrites:
    "Images successfully re-encoded and written as an optimized derivative. Each one is a source image that got smaller; rising with traffic is normal and healthy.",
  image_rewrite_uses:
    "Times an optimized image URL was substituted into a page or stylesheet. It counts deliveries, not optimizations, so it grows much faster than the rewrite count on cached content.",
  image_inline:
    "Times an image was small enough to be embedded directly into the page or stylesheet, removing a request. Counted once per element rewritten.",
  image_webp_rewrites:
    "Optimized images whose output format was WebP. Near zero means clients are not being offered WebP, or the sources are unsuitable.",
  image_avif_rewrites:
    "Optimized images whose output format was AVIF. AVIF is the most compact but the most expensive to encode, so weigh this against the AVIF timeout and overrun counters.",
  image_ongoing_rewrites:
    "Image optimizations running right now. It goes up and down; a value pinned at the configured concurrency limit means image work is saturated.",
  image_file_count_reduction:
    "Image requests eliminated by combining several background images into one sprite. Higher is better.",
  image_rewrite_total_bytes_saved:
    "Cumulative bytes removed from images that were successfully optimized, counting only rewrites that actually shrank. Pair it with the original-bytes counter for an average saving.",
  image_rewrite_total_original_bytes:
    "Cumulative original size of all successfully optimized images. Divide the bytes saved by this for the overall image compression ratio.",
  image_served_original_bytes:
    "Uncompressed bytes of the original images behind the optimized images sent to clients, counted each time one is sent, from the cache as well. HEAD and range requests and 304 responses are not counted.",
  image_served_optimized_bytes:
    "Uncompressed bytes of the optimized images sent to clients, counted each time one is sent. Subtract it from the original bytes for the saving in delivery, which can be negative.",
  image_rewrite_latency_total_ms:
    "Total milliseconds spent inside image optimization, successful and failed alike. Divide by the number of attempts for the average cost per image.",
  image_norewrites_high_resolution:
    "Images left untouched because their pixel dimensions exceeded the configured resolution limit, or could not be read as a positive width and height at all. The second case points at corrupt image headers.",
  image_resized_using_rendered_dimensions:
    "Images resized to the dimensions a real browser actually rendered, as reported by the measurement beacon, rather than to the dimensions in the markup. Requires beaconing.",
  image_rewrites_squashing_for_mobile_screen: NOT_RECORDED_DESCRIPTION,
  image_rewrites_dropped_decode_failure:
    "Image optimizations abandoned because the optimized URL could not be decoded. Steady growth suggests malformed or tampered optimized URLs.",
  image_rewrites_dropped_due_to_load:
    "Image optimizations cancelled before starting because the server was too busy. Sustained non-zero means image work is being shed under load; consider more capacity.",
  image_rewrites_dropped_intentionally:
    "Image optimizations that ran and deliberately produced no output, for any of the specific reasons below. Work shed because the server was too busy is counted separately and is not included here.",
  image_rewrites_dropped_mime_type_unknown:
    "Images skipped because the real format could not be identified from the file's leading bytes. Points at corrupt files, or non-images served under image URLs. SVG and ICO files count here too on a module that does not count them apart.",
  image_rewrites_dropped_unsupported_format:
    "SVG and ICO files, which the module recognizes and sends as they are. Nothing needs doing.",
  image_rewrites_dropped_nosaving_noresize:
    "Recompressed images discarded because the new version was no smaller. Common and harmless on an already optimized image library.",
  image_rewrites_dropped_nosaving_resize:
    "Resized images discarded because the resized version still saved no space. Harmless; the original is served unchanged.",
  image_rewrites_dropped_server_write_fail:
    "Optimized image content that could not be written to the cache or filesystem. Non-zero warrants checking disk space, permissions and cache health.",
  image_webp_alpha_timeouts:
    "WebP encodes of images with transparency abandoned on the conversion timeout, producing nothing. Persistent values mean the WebP time budget is too tight.",
  image_webp_opaque_timeouts:
    "WebP encodes of fully opaque images that timed out and produced no WebP. Another format is used instead, which for most sources is still an optimized image rather than the untouched original.",
  image_webp_conversion_gif_timeouts:
    "Conversions from GIF to WebP abandoned on the timeout with no WebP produced. By default the image still ships optimized, as a PNG, rather than falling all the way back to the original GIF.",
  image_webp_conversion_gif_animated_timeouts:
    "Conversions from animated GIF to WebP abandoned on the timeout. Animated conversions are the most expensive, so this is the first to move under a tight budget.",
  image_webp_conversion_jpeg_timeouts:
    "Conversions from JPEG to WebP abandoned on the timeout with no output produced.",
  image_webp_conversion_png_timeouts:
    "Conversions from PNG to WebP abandoned on the timeout with no output produced.",
  image_avif_conversion_avif_timeouts:
    "Re-encodes of images that were already AVIF, abandoned because the estimated cost did not fit the AVIF budget, so no new AVIF was produced.",
  image_avif_conversion_avif_overruns:
    "Re-encodes of already-AVIF images that did produce output but ran past the AVIF budget. The result was kept; the cost estimate is running low for this traffic.",
  image_avif_conversion_gif_animated_timeouts:
    "Conversions from GIF to AVIF that produced nothing against the AVIF time budget: refused before starting because the estimated cost did not fit, or abandoned partway once it ran over.",
  image_avif_conversion_gif_animated_overruns:
    "GIF-to-AVIF encodes that were kept but ran past the AVIF budget. Only still GIFs can land here: an animated encode is interrupted instead, and counted as a timeout.",
  image_avif_conversion_jpeg_timeouts:
    "Conversions from JPEG to AVIF that produced no output because the AVIF budget was exceeded or the cost estimate did not fit.",
  image_avif_conversion_jpeg_overruns:
    "Conversions from JPEG to AVIF whose result was kept but which exceeded the AVIF budget. Non-zero means AVIF is costing more latency than configured.",
  image_avif_conversion_png_timeouts:
    "Conversions from PNG to AVIF that produced no output because the AVIF budget was exceeded or the cost estimate did not fit.",
  image_avif_conversion_png_overruns:
    "Conversions from PNG to AVIF whose result was kept but which exceeded the AVIF budget.",

  // ---------------------------------------------------------------------
  // Stylesheet optimization
  // ---------------------------------------------------------------------
  css_filter_uses:
    "Times an optimized stylesheet was actually used on a page, external or inline. It counts deliveries rather than optimizations, so it grows with traffic once the cache is warm.",
  css_filter_blocks_rewritten:
    "Stylesheets successfully parsed and rewritten, each now shipping in optimized form. Usually smaller, but not always: an already optimized stylesheet can be rewritten without shrinking.",
  css_filter_parse_failures:
    "Stylesheets the parser could not read cleanly. Non-zero means those files fall back to a limited URL-only rewrite; the log names the offending files.",
  css_filter_parse_max_bytes_exceeded:
    "Stylesheets and style attributes over the CSS parse limit (CssParseMaxBytes, 2 MiB by default), left unoptimized. The log names each URL once.",
  css_filter_rewrites_dropped:
    "Stylesheets discarded because the optimized version was no smaller than the original. Common on already minified stylesheets, and harmless.",
  css_filter_fallback_rewrites:
    "Unparseable stylesheets that were still improved by rewriting the URLs inside them. A safety net that keeps some benefit when full optimization is impossible.",
  css_filter_fallback_failures:
    "Unparseable stylesheets where even the URL-only fallback failed, so the file is passed through untouched.",
  css_filter_total_bytes_saved:
    "Net bytes removed from rewritten stylesheets. A rewrite that grew a stylesheet subtracts from it, so unlike most counters this one can go down as well as up.",
  css_filter_total_original_bytes:
    "Cumulative original size of all successfully optimized stylesheets, the denominator for the stylesheet saving ratio.",
  css_served_original_bytes:
    "Uncompressed bytes of the original stylesheets behind the optimized stylesheets sent to clients, counted each time one is sent, from the cache as well. HEAD and range requests and 304 responses are not counted.",
  css_served_optimized_bytes:
    "Uncompressed bytes of the optimized stylesheets sent to clients, counted each time one is sent. Subtract it from the original bytes for the saving in delivery, which can be negative.",
  css_file_count_reduction:
    "Stylesheet requests eliminated by combining several files into one. Directly reflects requests saved per page view.",
  css_combine_opportunities:
    "Stylesheet requests that could in principle be merged away, counted from the markup as the number of stylesheet links per page minus one. Compare with the reduction to see how much is realised.",
  css_elements_moved:
    "Style and stylesheet elements relocated into the head, or above scripts, so they stop blocking rendering later in the document.",
  css_imports_to_links:
    "Inline style blocks whose leading imports were converted into ordinary stylesheet links, so the other stylesheet filters can then optimize them.",
  flatten_imports_charset_mismatch:
    "Stylesheets not merged into their parent because their character encoding disagreed with the page's. Safe, but no flattening benefit.",
  flatten_imports_complex_queries:
    "Import flattening refused because a media query was more complex than a plain media type. Only simple media types can be merged safely.",
  flatten_imports_invalid_url:
    "Import flattening skipped because an import pointed at a URL that could not be resolved. Non-zero usually indicates broken references in the stylesheets.",
  flatten_imports_limit_exceeded:
    "Flattened stylesheets discarded because the merged result reached the configured size limit. Raise that limit to flatten large stylesheet trees.",
  flatten_imports_minify_failed:
    "Imports not merged for either of two reasons: the imported stylesheet could not be parsed, or the merged result could not be written back out in minified form. The original imports are left in place.",
  flatten_imports_recursion:
    "Imports refused because a stylesheet imports itself, directly or through a cycle. Non-zero points at a genuine loop in the site's stylesheets.",
  flatten_imports_unparseable_import:
    "Stylesheets rejected for flattening because an import survived parsing as an unrecognised block. Counted once per stylesheet.",

  // ---------------------------------------------------------------------
  // Script optimization
  // ---------------------------------------------------------------------
  javascript_blocks_minified:
    "Scripts the minifier processed successfully. This includes minifications that saved nothing; the reducing-minifications counter tracks only those that actually shrank.",
  javascript_minify_uses:
    "Times an optimized script was swapped into a page, inline or external. It counts deliveries rather than minifications, so it grows with traffic.",
  javascript_did_not_shrink:
    "Scripts left as they were because minification produced nothing usable -- either nothing smaller, or a failure to parse the script at all. Common and harmless on already minified libraries.",
  javascript_failed_to_write:
    "Minified scripts that could not be written to the cache. Non-zero warrants checking disk space, permissions and cache health.",
  javascript_libraries_identified:
    "Scripts recognised as known public libraries, so they can be redirected to a canonical copy instead of being optimized locally.",
  javascript_minification_disabled:
    "Scripts skipped because external script rewriting is off in the active configuration. Non-zero is a configuration signal, not an error.",
  javascript_minification_failures:
    "Scripts the minifier could not process, usually because of a syntax error. The original code is preserved; the log names the files.",
  javascript_reducing_minifications:
    "Minifications that genuinely made a script smaller and will be used. The subset of minified blocks that produced real savings.",
  javascript_total_bytes_saved:
    "Cumulative bytes removed from script files that actually shrank, counted once per file when it is minified. Inline scripts are counted separately. Pair it with the original-bytes counter for the overall script file compression ratio.",
  javascript_total_original_bytes:
    "Cumulative original size of the script files that were successfully shrunk, the denominator for the script file saving ratio. Inline scripts are counted separately.",
  javascript_inline_total_bytes_saved:
    "Cumulative bytes removed from inline scripts that actually shrank. An inline script is minified each time its page is parsed and rewritten, so this grows with every page view and is not a once-per-resource figure.",
  javascript_inline_total_original_bytes:
    "Cumulative original size of the inline scripts that were successfully shrunk, counted each time their page is parsed and rewritten. The denominator for the inline script saving ratio.",
  javascript_served_original_bytes:
    "Uncompressed bytes of the original scripts behind the optimized scripts sent to clients, counted each time one is sent, from the cache as well. HEAD and range requests and 304 responses are not counted.",
  javascript_served_optimized_bytes:
    "Uncompressed bytes of the optimized scripts sent to clients, counted each time one is sent. Subtract it from the original bytes for the saving in delivery, which can be negative.",
  js_file_count_reduction:
    "Script requests eliminated by combining several script files into one. Directly reflects requests saved per page view.",

  // ---------------------------------------------------------------------
  // Deferred loading and above-the-fold optimization
  // ---------------------------------------------------------------------
  lazyload_images_applied:
    "Images deferred using the script-based loader, with the real source moved aside and restored when the image nears the viewport.",
  lazyload_images_native_applied:
    "Images deferred using the browser's own lazy-loading attribute, with no injected script. Preferred over the script-based path where available.",
  lazyload_images_skipped_critical:
    "Images deliberately not deferred because they are known to be visible on first paint. Those get eager, high-priority loading instead.",
  lazyload_images_skipped_csp:
    "Pages where script-based deferred loading was suppressed because the content security policy forbids inline script. Counted at most once per page.",
  critical_css_beacon_filter_script_added_count:
    "Pages that received the measurement script reporting which style rules are used at the top of the page. Each page is re-measured only once per interval, so this stays well below the page view count.",
  critical_css_no_beacon_due_to_missing_data: NOT_RECORDED_DESCRIPTION,
  critical_css_skipped_due_to_charset: NOT_RECORDED_DESCRIPTION,
  critical_images_beacon_filter_script_added_count:
    "Pages that received the measurement script reporting which images are visible at the top of the page. Each page is re-measured only once per interval, so this stays well below the page view count.",
  critical_images_valid_count:
    "Times a usable, unexpired record of top-of-page images was found for a page. A healthy share of all lookups means the measurement data is working.",
  critical_images_expired_count:
    "Times the stored top-of-page image data existed but was too old to use. Persistently high means the data expires faster than visitors refresh it.",
  critical_images_not_found_count:
    "Times no usable top-of-page image data existed, so image prioritisation could not be applied. Normal for pages that have not been measured yet.",
  critical_selectors_valid_count:
    "Times usable, unexpired data about which style rules are needed at the top of the page was found, allowing the rest of the stylesheet to be deferred.",
  critical_selectors_expired_count:
    "Times the stored top-of-page style-rule data was too old to use. Persistently high means the data expires faster than visitors refresh it.",
  critical_selectors_not_found_count:
    "Times no top-of-page style-rule data existed for a page. Normal for pages that the measurement script has not yet covered.",
  num_css_used_for_critical_css_computation:
    "Stylesheets on a page that were successfully summarised and could contribute to working out which rules are needed at the top of the page.",
  num_css_not_used_for_critical_css_computation:
    "Stylesheets that could not be summarised, for example because the fetch failed or another filter removed them. A high share means that calculation works from an incomplete picture.",
  prioritize_critical_images_applied:
    "Images marked as high fetch priority because they are known to appear at the top of the page. Non-zero means the measurement data is being put to use.",

  // ---------------------------------------------------------------------
  // Injected scripts, ads, and client-side storage
  // ---------------------------------------------------------------------
  instrumentation_filter_script_added_count:
    "Pages that received the timing script which reports real page load measurements back to the server. It should closely track instrumented page views.",
  show_ads_api_replaced_for_async:
    "Legacy ad interface calls replaced with the modern asynchronous equivalent, so the ad no longer blocks parsing.",
  show_ads_snippets_converted:
    "Legacy ad configuration snippets successfully rewritten into the modern asynchronous ad tag.",
  show_ads_snippets_not_converted:
    "Legacy ad snippets recognised but left untouched because they could not be converted safely. Non-zero means some ads still use the blocking form.",
  num_local_storage_cache_candidates_added:
    "Inlined resources marked as eligible to be kept in the browser's local storage for a later visit.",
  num_local_storage_cache_candidates_found:
    "Elements in the markup already marked as local-storage candidates, which are then checked against the visitor's stored copies.",
  num_local_storage_cache_candidates_removed:
    "Resources whose local-storage markers were stripped because they ended up not being inlined, and so cannot be stored.",
  num_local_storage_cache_stored_css:
    "Stylesheets replaced by a small script that restores them from the visitor's local storage instead of sending the styles again.",
  num_local_storage_cache_stored_images:
    "Inlined images replaced by a small script that restores them from the visitor's local storage instead of sending the image data again.",
  num_local_storage_cache_stored_total:
    "Resources served from the visitor's local storage rather than sent again: the sum of the stored stylesheets and images.",
  num_dedup_inlined_images_candidates_found:
    "Inlined images large enough to be worth de-duplicating that were examined on the page.",
  num_dedup_inlined_images_candidates_replaced:
    "Repeat copies of an already inlined image replaced by a short script referring to the first copy. Non-zero means real bytes saved on pages that reuse images.",
};

/**
 * Family descriptions, keyed by counter-name prefix. The longest matching
 * prefix wins, so a nested family can refine a broader one.
 */
export const STAT_FAMILY_DESCRIPTIONS: ReadonlyArray<readonly [string, string]> =
  [
  ["daemon_html_refused_", "HTML responses the policy would not store, for the reason this counter names."],
  [
    "daemon_html_serve_gap_",
    "When a host was last seen with the gap this counter names in serving agents from the HTML cache (Unix seconds); 0 means never. The gap is current while that time is at most 10 minutes old; the HTML cache page names the fix.",
  ],
    ["daemon_markdown_fallthrough_", "Markdown requests that fell through to the origin page, for the reason this counter names."],
    [
      "ipro_",
      "In-place optimization: requests for a stylesheet, script or image that are optimized and sent under their original URL instead of a rewritten one. This family tracks whether such a request was answered from the optimized cache, missed it, or could not be optimized at all.",
    ],
    [
      "ipro_daemon_",
      "In-place optimization on servers where the optimized cache is owned by the optimizer rather than by the serving module. These counters split eligible requests into served and declined, and count the notifications sent to make the optimizer rebuild or add a variant.",
    ],
    [
      "ipro_recorder_",
      "The recorder that captures an origin response the first time an in-place URL misses the cache. Each finished recording is counted in exactly one outcome, so the outcomes trail the recordings started by whatever is in progress. Where the optimizer owns the cache it records separately and moves none of these.",
    ],
    [
      "zerocopy_serve_",
      "Serving cached optimized bodies straight out of shared memory without copying them. Three counters exist on one server each and are always zero on the others: the window counter on nginx, the ineligible counter on Apache, the aborted counter on IIS. Read the rest per server rather than as one ratio.",
    ],
    [
      "in_place_",
      "In-place optimization of resources served under their original URL, covering cases where the response was too large to cache mid-transfer or was optimized despite not being cacheable.",
    ],

    [
      "cache_",
      "The HTTP cache: the store of cacheable responses, both fetched originals and optimized resources, layered over whichever cache backend you configured. Hits and misses are counted after freshness and validity checks.",
    ],
    [
      "cache_batcher_",
      "A batching layer in front of an external cache that bounds parallel lookups by merging duplicate keys and queueing the rest. It shows how much lookup traffic was merged, deferred or discarded under load.",
    ],
    [
      "compressed_cache_",
      "A compression layer that deflates values before storing them and inflates them on read. It reports bytes in against bytes out, and payloads that failed to inflate.",
    ],
    [
      "file_cache_",
      "The main cache volume, measured where the server hands work to it. That is the whole cache engine including its memory tier -- and, if the cache engine could not start, a purely in-memory cache instead, in which case nothing here is on disk at all. Writes and deletions are counted as submitted, not as completed.",
    ],
    [
      "shm_cache_",
      "The shared-memory cache: a fixed-size segment shared by all worker processes. Its traffic always mixes optimization metadata with a second user -- the property cache in a stock setup, or the file-metadata cache once an external cache is configured -- so it is never metadata alone.",
    ],
    [
      "cyclone_cache_",
      "The disk cache engine itself, with its own scan-resistant eviction, memory-mapped reads and optional memory tier. It reports its own hits, misses, inserts, deletes, tier split, read and write volume, and write failures.",
    ],
    [
      "memcached_",
      "The memcached backend, wrapped twice: an asynchronous view used by the request path and a blocking view used where a synchronous answer is required. Both report hits, misses, inserts and deletes for the same server pool.",
    ],
    [
      "memcache_",
      "The health of the memcached connection rather than its cache traffic: operation timeouts and the sliding error window that decides whether memcached is still considered usable.",
    ],
    [
      "redis_",
      "The Redis backend, wrapped twice as an asynchronous view for the request path and a blocking view for synchronous work, plus the cluster bookkeeping used when talking to a Redis cluster.",
    ],
    [
      "pcache-cohorts-",
      "The property cache, which stores per-URL knowledge learned from earlier requests. A cohort is one named group of properties read and written together, so you can see which group is paying off.",
    ],
    [
      "purge_",
      "The cache purge subsystem, which coordinates purges across worker processes through a shared purge file and a lock. It counts file reads, writes, failures, contention and abandoned purges.",
    ],
    [
      "downstream_cache_",
      "Purges the server sends to a caching layer in front of it, such as a proxy or CDN, so that a stale under-optimized page is replaced by the better version on the next request.",
    ],
    [
      "stdio_fs_",
      "Filesystem activity performed through the server's file layer, counted only while latency tracking is configured. It shows operations in progress, operations in total, and those over the slow threshold.",
    ],

    [
      "curl_fetch_",
      "The built-in HTTP client that fetches pages and resources from your origins. Together these show fetch volume, bytes, latency, and how the fetches ended: success, timeout, transport failure or certificate error.",
    ],
    [
      "web_bot_auth_",
      "On nginx and Apache only: verification of signed automated clients, split into signatures that verified against a published key and signature material belonging to some other scheme. Counting needs its own option on top of the classification option, and both default to off, so zero usually just means they are off.",
    ],
    [
      "http_",
      "Per-site fetch counters: completed fetches, on-the-wire body bytes counted before any decompression, and estimated header bytes. Per-site counting is on by default on nginx and IIS and off by default on Apache, where these stay at zero.",
    ],
    [
      "url_input_resource_",
      "The cache outcome when an ordinary resource is needed as input to an optimization: hits and misses, plus three outcomes for a URL recently learned to be broken or uncacheable. Read them as a cache-effectiveness ratio.",
    ],
    [
      "font_service_input_resource_",
      "The same outcomes as the general input-resource family, but only for stylesheets fetched from the hosted font service, which is tracked separately because its responses vary by browser.",
    ],
    [
      "named-lock-",
      "The lock that stops several workers optimizing the same resource at once: locks granted, denied, currently held, stolen after a timeout, and released after being stolen. Heavy denial is normal deduplication; heavy stealing is not.",
    ],
    [
      "proxy-all-mode-",
      "Requests handled while the server proxies an entire external origin. They break proxied traffic down into optimized-resource requests, requests declined by configuration, and requests with no matching domain configuration.",
    ],

    [
      "image_",
      "Image optimization: recompression, format conversion, resizing, inlining and spriting. These counters cover successful rewrites, bytes saved, work in progress, and every reason a rewrite was abandoned.",
    ],
    [
      "image_rewrites_dropped_",
      "Reasons an image optimization ended without producing an optimized file. Most are benign, such as nothing to save or an unrecognised format; write failures and load shedding are the ones worth alerting on.",
    ],
    [
      "image_webp_",
      "WebP encoding outcomes, broken down by source format and by whether the source had transparency. The timeout counters are conversions that produced nothing because the time budget was hit.",
    ],
    [
      "image_avif_",
      "AVIF encoding outcomes by source format. A timeout means no AVIF was produced, so raising the budget would regain the optimization; an overrun means AVIF was produced and served but cost more time than budgeted.",
    ],
    [
      "css_",
      "Stylesheet handling as a whole: optimizing, combining, relocating to the head, and turning inline imports into links. Together they show how much stylesheet weight and how many stylesheet requests are being removed.",
    ],
    [
      "css_filter_",
      "The module's core stylesheet rewriter: parsing, minifying and rewriting the URLs inside stylesheets. It covers successes, bytes saved, parse failures, and the reduced fallback used when a stylesheet cannot be parsed.",
    ],
    [
      "flatten_imports_",
      "Reasons stylesheet imports could not be merged into their parent file. All are safe refusals that leave the styles working; a consistently high one identifies a fixable pattern in the site's stylesheets.",
    ],
    [
      "javascript_",
      "Script minification and library identification: scripts minified, bytes saved, scripts delivered in optimized form, and each reason minification was skipped or failed.",
    ],
    [
      "js_",
      "Script combining, which merges several script files into one to cut the request count. Distinct from the minification counters, which use the longer prefix.",
    ],
    [
      "lazyload_images_",
      "Deferred image loading, through either the browser's native attribute or an injected script. It also records images deliberately not deferred because they are at the top of the page or blocked by a content security policy.",
    ],
    [
      "critical_",
      "Optimization of what the browser needs to paint the top of the page: injecting a measurement script, storing what it reports, and using that to prioritise the visible images and style rules. It needs real browser traffic before it does anything.",
    ],
    [
      "critical_css_",
      "Measuring and using which style rules are needed to paint the top of the page, so the rest can be deferred. It depends on a measurement script running in real browsers.",
    ],
    [
      "critical_images_",
      "Availability of measured data about which images appear at the top of the page. The valid, expired and not-found split shows how healthy that measurement pipeline is.",
    ],
    [
      "critical_selectors_",
      "Availability of measured data about which style rules are needed at the top of the page, split into usable, too old, and never recorded. Stored data that fails to decode is counted in none of the three, so they need not add up to the lookups made.",
    ],
    [
      "show_ads_",
      "Conversion of legacy synchronous ad snippets into the modern asynchronous ad tag, so that ads stop blocking page parsing.",
    ],
    [
      "num_local_storage_cache_",
      "Keeping small inlined images and stylesheets in the visitor's browser storage, so a repeat page view can restore them instead of downloading them again.",
    ],
    [
      "num_dedup_inlined_images_",
      "Replacing repeated copies of the same inlined image on a page with a short reference to the first copy, removing duplicated data from the page.",
    ],
  ];

/** The description for a counter, always non-empty. */
export function describeStat(name: string): string {
  const exact = exactDescription(name);
  if (exact) return exact;

  const family = familyDescription(name);
  if (family) return family;

  return NEUTRAL_STAT_DESCRIPTION;
}

/** Which layer of the table answered for this counter. */
export function statDescriptionSource(name: string): StatDescriptionSource {
  if (exactDescription(name)) return "exact";
  if (familyDescription(name)) return "family";
  return "none";
}

/**
 * The exact entry for a counter, if the table really has one.
 *
 * Counter names come from the server, so they are arbitrary strings -- and a
 * plain object inherits `toString`, `constructor` and friends from its
 * prototype. Indexing without this guard would answer a stat literally named
 * "toString" with a function, which then renders as source code in the
 * tooltip. Only own properties count.
 */
function exactDescription(name: string): string | null {
  if (!Object.hasOwn(STAT_DESCRIPTIONS, name)) return null;
  return STAT_DESCRIPTIONS[name];
}

/** The longest family prefix that matches, if any. */
function familyDescription(name: string): string | null {
  let best: string | null = null;
  let bestLength = -1;
  for (const [prefix, text] of STAT_FAMILY_DESCRIPTIONS) {
    if (prefix.length > bestLength && name.startsWith(prefix)) {
      best = text;
      bestLength = prefix.length;
    }
  }
  return best;
}

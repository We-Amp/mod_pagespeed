// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The unconditional Markdown request counters: one row per serve reason
// name, the optimizer library's (ps_html_serve_reason_name) and the HTML
// cache engine's own, each naming the bucket a request that ended with that
// reason is counted in.
//
// An unconditional Markdown request is a GET that prefers Markdown and
// carries neither If-None-Match nor If-Modified-Since.  The engine counts it
// once, in exactly one of daemon_markdown_unconditional_<bucket>, wherever it
// counts the request under daemon_markdown_served or
// daemon_markdown_fallthrough_<reason>.  A reason with no row here is
// counted in daemon_markdown_unconditional_unmapped, never dropped.
//
// Adding a serve reason means adding a row: daemon_markdown_reasons_test
// fails on a reason the library, the registered statistics or the engine's
// source name without one.

#ifndef PAGESPEED_SYSTEM_DAEMON_MARKDOWN_REASONS_H_
#define PAGESPEED_SYSTEM_DAEMON_MARKDOWN_REASONS_H_

#include <cstddef>
#include <cstring>

namespace net_instaweb {

enum class DaemonMarkdownBucket {
  kHit,            // the Markdown copy was sent (200)
  kMissNoCopy,     // a fresh, servable page is stored; no copy is bound
  kMissNoPage,     // no stored page the copy could be served for
  kMissStalePage,  // the stored page is past its lifetime
  kExcluded,       // the request or the configuration rules the copy out
  kUnmapped,       // a reason with no row (never a row's own bucket)
};

// How a row picks its bucket.  Two reasons depend on what was read.
enum class DaemonMarkdownRule {
  kHit,
  kMissNoCopy,
  kMissNoPage,
  kMissStalePage,
  kExcluded,
  // `absent`: miss_no_copy when the page is stored, else miss_no_page.
  kAbsent,
  // `parent_stale`: excluded when the stored page must always be validated
  // (no-cache, or a lifetime of 0) or the request sent Cache-Control (its
  // max-age or min-fresh ruled a fresh page out); else miss_stale_page.
  kParentStale,
};

struct DaemonMarkdownReasonRow {
  const char* name;
  DaemonMarkdownRule rule;
  bool engine_own;  // a name the engine assigns, not the library
};

// The facts a bucket may depend on.  All false when nothing was read.
struct DaemonMarkdownBucketFacts {
  // A stored page is present (the original was read and its facts say so).
  bool page_present = false;
  // The stored page must always be validated, or has a lifetime of 0.
  bool page_always_validates = false;
  // The request carried a Cache-Control line.
  bool request_cache_control = false;
};

inline constexpr DaemonMarkdownReasonRow kDaemonMarkdownReasons[] = {
    // The library's, in its order (C API 1.13 to 1.17).
    {"fresh", DaemonMarkdownRule::kHit, false},
    {"mode", DaemonMarkdownRule::kExcluded, false},
    {"auth_request", DaemonMarkdownRule::kExcluded, false},
    {"cookie_request", DaemonMarkdownRule::kExcluded, false},
    {"client_no_cache", DaemonMarkdownRule::kExcluded, false},
    // needs_validation and stale are reasons of an HTML lookup: a Markdown
    // lookup reports either as parent_stale.  Kept so the table is total.
    {"needs_validation", DaemonMarkdownRule::kExcluded, false},
    {"stale", DaemonMarkdownRule::kMissStalePage, false},
    {"headers_not_reproducible", DaemonMarkdownRule::kExcluded, false},
    {"sidecar_missing", DaemonMarkdownRule::kMissNoPage, false},
    {"purged", DaemonMarkdownRule::kMissNoPage, false},
    {"absent", DaemonMarkdownRule::kAbsent, false},
    {"binding_stale", DaemonMarkdownRule::kMissNoCopy, false},
    {"parent_stale", DaemonMarkdownRule::kParentStale, false},
    {"method", DaemonMarkdownRule::kExcluded, false},
    {"range", DaemonMarkdownRule::kExcluded, false},
    {"cors", DaemonMarkdownRule::kExcluded, false},
    {"no_transform", DaemonMarkdownRule::kExcluded, false},
    {"withheld", DaemonMarkdownRule::kExcluded, false},
    {"skew", DaemonMarkdownRule::kExcluded, false},
    {"scope", DaemonMarkdownRule::kExcluded, false},
    {"capped", DaemonMarkdownRule::kExcluded, false},
    {"conditional", DaemonMarkdownRule::kExcluded, false},
    // A stored entry no anonymous request recorded: an anonymous recording
    // makes the page servable.
    {"credentialed", DaemonMarkdownRule::kMissNoPage, false},
    {"legacy_entry", DaemonMarkdownRule::kMissNoPage, false},
    {"policy_mismatch", DaemonMarkdownRule::kMissNoPage, false},
    {"request_header", DaemonMarkdownRule::kExcluded, false},
    {"path", DaemonMarkdownRule::kExcluded, false},
    {"no_acceptable_encoding", DaemonMarkdownRule::kExcluded, false},
    // Names a later library may add, inert until it does: a copy served
    // within a grace period after the page went stale, and a stale page
    // answered for an origin error.
    {"stale_grace", DaemonMarkdownRule::kHit, false},
    {"stale_if_error", DaemonMarkdownRule::kExcluded, false},
    // The engine's own.
    {"sidecar_unpaired", DaemonMarkdownRule::kMissNoPage, true},
    {"url_disagree", DaemonMarkdownRule::kExcluded, true},
    {"internal", DaemonMarkdownRule::kExcluded, true},
    {"serve_queue_full", DaemonMarkdownRule::kExcluded, true},
    {"size", DaemonMarkdownRule::kExcluded, true},
    {"grace_refresh", DaemonMarkdownRule::kExcluded, true},
    // A path a DaemonHtmlCachePolicy off rule keeps out of the HTML cache,
    // and, with rules configured, a path not in canonical form: never read.
    {"rule_off", DaemonMarkdownRule::kExcluded, true},
    {"rule_noncanonical", DaemonMarkdownRule::kExcluded, true},
    // A counter's name only: the request keeps the library's reason, and is
    // counted in that reason's bucket.
    {"busy", DaemonMarkdownRule::kAbsent, true},
    {"other", DaemonMarkdownRule::kExcluded, true},
    {"unknown", DaemonMarkdownRule::kExcluded, true},
};

inline constexpr size_t kDaemonMarkdownReasonCount =
    sizeof(kDaemonMarkdownReasons) / sizeof(kDaemonMarkdownReasons[0]);

// The statistic for each bucket, indexed by DaemonMarkdownBucket.
inline constexpr const char* kDaemonMarkdownUnconditionalCounters[] = {
    "daemon_markdown_unconditional_hit",
    "daemon_markdown_unconditional_miss_no_copy",
    "daemon_markdown_unconditional_miss_no_page",
    "daemon_markdown_unconditional_miss_stale_page",
    "daemon_markdown_unconditional_excluded",
    "daemon_markdown_unconditional_unmapped",
};

inline constexpr size_t kDaemonMarkdownBucketCount =
    sizeof(kDaemonMarkdownUnconditionalCounters) /
    sizeof(kDaemonMarkdownUnconditionalCounters[0]);

// The row for `name`, or nullptr.
inline const DaemonMarkdownReasonRow* DaemonMarkdownReasonFor(
    const char* name) {
  if (name == nullptr) return nullptr;
  for (const DaemonMarkdownReasonRow& row : kDaemonMarkdownReasons) {
    if (std::strcmp(row.name, name) == 0) return &row;
  }
  return nullptr;
}

// The bucket a request that ended with `name` is counted in; kUnmapped for
// a name with no row.
inline DaemonMarkdownBucket DaemonMarkdownBucketFor(
    const char* name, const DaemonMarkdownBucketFacts& facts) {
  const DaemonMarkdownReasonRow* row = DaemonMarkdownReasonFor(name);
  if (row == nullptr) return DaemonMarkdownBucket::kUnmapped;
  switch (row->rule) {
    case DaemonMarkdownRule::kHit:
      return DaemonMarkdownBucket::kHit;
    case DaemonMarkdownRule::kMissNoCopy:
      return DaemonMarkdownBucket::kMissNoCopy;
    case DaemonMarkdownRule::kMissNoPage:
      return DaemonMarkdownBucket::kMissNoPage;
    case DaemonMarkdownRule::kMissStalePage:
      return DaemonMarkdownBucket::kMissStalePage;
    case DaemonMarkdownRule::kExcluded:
      return DaemonMarkdownBucket::kExcluded;
    case DaemonMarkdownRule::kAbsent:
      return facts.page_present ? DaemonMarkdownBucket::kMissNoCopy
                                : DaemonMarkdownBucket::kMissNoPage;
    case DaemonMarkdownRule::kParentStale:
      return facts.page_always_validates || facts.request_cache_control
                 ? DaemonMarkdownBucket::kExcluded
                 : DaemonMarkdownBucket::kMissStalePage;
  }
  return DaemonMarkdownBucket::kUnmapped;
}

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_MARKDOWN_REASONS_H_

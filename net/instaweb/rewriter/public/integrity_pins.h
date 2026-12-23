// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

// Serving files that a page names with a subresource integrity hash as the
// origin sent them. IntegrityPageScanner reads the names off a page while it
// is parsed, before the page is sent. IntegrityPins keeps them (see
// integrity_pin_table.h) and tells the code that serves a file.

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_INTEGRITY_PINS_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_INTEGRITY_PINS_H_

#include <atomic>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/util/integrity_pin_table.h"

namespace net_instaweb {

class GoogleUrl;
class HtmlCharactersNode;
class HtmlElement;
class HtmlNode;
class MessageHandler;
class RewriteDriver;
class Statistics;
class Timer;
class Variable;

// All tables of a process, and the statistics that describe them.
class IntegrityPinTables {
 public:
  IntegrityPinTables() = default;

  // Only before the first call of UpdateGauges.
  void Add(const IntegrityPinTable* table) { tables_.push_back(table); }

  // Counts the tables again when the last count of this process is a minute
  // old. `statistics` are the server's, not those of a virtual host.
  void UpdateGauges(int64 now_ms, Statistics* statistics);

 private:
  std::vector<const IntegrityPinTable*> tables_;
  std::atomic<int64> last_update_ms_{0};

  IntegrityPinTables(const IntegrityPinTables&) = delete;
  IntegrityPinTables& operator=(const IntegrityPinTables&) = delete;
};

// The pins of one server (virtual host).
class IntegrityPins {
 public:
  // Pins that found a place in the table.
  static const char kPinsAdded[];
  // Pins for which there was no room.
  static const char kPinsNoRoom[];
  // Pins that were refused because the server is past its budget.
  static const char kPinsOverBudget[];
  // Requests answered with the original: because a page names the file with a
  // hash, because the table had no room for more names, because everything of
  // the server is pinned, because the server is past its budget, and because
  // the page that asks is of another origin while such a page may name a file
  // that was refused.
  static const char kServedPinned[];
  static const char kServedFullBucket[];
  static const char kServedWildcard[];
  static const char kServedOverBudget[];
  static const char kServedOtherOrigin[];
  // Gauges: full buckets of all tables, servers with everything pinned,
  // servers with a budget of their own today, and marks for servers past it.
  static const char kFullBuckets[];
  static const char kWildcards[];
  static const char kBudgets[];
  static const char kOverBudget[];

  static void InitStats(Statistics* statistics);

  // `server` names the virtual host, the same way in every process and after
  // a reload or restart. `log_name` is what the operator knows it by.
  // `tables` may be null. Owns none of the pointers.
  IntegrityPins(StringPiece server, StringPiece log_name,
                IntegrityPinTable* table, IntegrityPinTables* tables,
                Timer* timer, Statistics* statistics,
                Statistics* global_statistics, MessageHandler* handler);

  // Pins `url`, named by a page of this server. With `any_server` it is
  // pinned for every server that answers for the URL's host too. True when
  // it was not pinned yet.
  bool Pin(const GoogleUrl& url, bool any_server);

  // Pins all CSS and JavaScript of this server for
  // IntegrityPinTable::kWildcardDays.
  void PinEverything();

  // Whether the request for `url`, as the client sent it, must be answered
  // with the origin's own bytes. `origin` and `sec_fetch_site` are its
  // headers of these names, or empty.
  // Sets `*vary_on_origin` when another Origin can give another answer.
  bool MustServeOriginal(const GoogleUrl& url, StringPiece origin,
                         StringPiece sec_fetch_site, bool* vary_on_origin);

  // When the table was made. A page stored before that may name files that
  // the table does not hold.
  int64 created_ms() const { return table_->created_ms(); }

  // The part of `url` that identifies a file on its server, equal for all
  // spellings that a browser or this module treat as one URL.
  static GoogleString Name(const GoogleUrl& url);

 private:
  const GoogleString log_name_;
  const GoogleString server_owner_;
  IntegrityPinTable* const table_;
  IntegrityPinTables* const tables_;
  Timer* const timer_;
  Statistics* const global_statistics_;
  MessageHandler* const handler_;
  Variable* const pins_added_;
  Variable* const pins_no_room_;
  Variable* const served_pinned_;
  Variable* const served_full_bucket_;
  Variable* const served_wildcard_;
  Variable* const pins_over_budget_;
  Variable* const served_over_budget_;
  Variable* const served_other_origin_;

  void NoteFullBucket(int64 now_ms);
  void NoteWildcard(int64 now_ms);
  void NoteRefused(const GoogleUrl& url, bool other_host, bool shared_budget,
                   int64 now_ms);

  IntegrityPins(const IntegrityPins&) = delete;
  IntegrityPins& operator=(const IntegrityPins&) = delete;
};

// Finds the names in one page after another. Called by ScanFilter, so it runs
// on every page that is parsed, before any filter changes an element.
class IntegrityPageScanner {
 public:
  // More new names than this on one page pin everything instead.
  static constexpr int kMaxNewPinsPerPage = 1000;
  static constexpr size_t kMaxImportMapBytes = 1 << 20;

  explicit IntegrityPageScanner(RewriteDriver* driver) : driver_(driver) {}

  void StartDocument();
  void StartElement(HtmlElement* element);
  void Characters(const HtmlCharactersNode& characters);
  void EndElement(HtmlElement* element);

  // The URLs that browsers may read in `value`, as UTF-8. More than one when
  // that depends on a character encoding that is not known for sure. False
  // when there may be others. `html` says whether character references are
  // decoded, as in an attribute.
  static bool ReadUrl(StringPiece value, bool html, StringPiece charset,
                      std::vector<GoogleString>* urls);

 private:
  void ScanLinkHeader(StringPiece value);
  void ScanImportMap(HtmlNode* node);
  void NoteBase(StringPiece escaped_href);
  void PinValue(StringPiece value, bool html, HtmlNode* node);
  void PinEverything(HtmlNode* node);

  RewriteDriver* const driver_;
  IntegrityPins* pins_ = nullptr;
  // The base URLs that some <base> of the page asks for.
  std::vector<GoogleString> bases_;
  int new_pins_ = 0;
  bool everything_ = false;
  bool in_import_map_ = false;
  GoogleString import_map_;

  IntegrityPageScanner(const IntegrityPageScanner&) = delete;
  IntegrityPageScanner& operator=(const IntegrityPageScanner&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_INTEGRITY_PINS_H_

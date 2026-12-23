// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

// The table of URLs that pages name with a subresource integrity hash.
//
// A browser refuses a file whose bytes do not match the integrity= hash of
// the element that names it, so such a file must be served as the origin sent
// it. The page is parsed by one server process and the file may be requested
// from another one at once, so the table is shared memory: a pin set in one
// process is seen by all of them.
//
// The memory is a file next to the file cache, so it also survives a restart.
// When that file cannot be used the table is anonymous memory shared by the
// processes forked after it was made.
//
// The table holds hashes of (owner, name) pairs, never the names. Two names
// with one hash only mean that a file is served unoptimized for no reason.
// For the same reason a part of the table that has no room left answers
// "pinned": running out of room costs optimization and never breaks a page.
//
// The servers of one cache directory share the table, so each has a budget of
// places for one day. A place is charged at its first use of the day, also
// when the name is known: a server that comes back to old names holds them as
// much as one that adds new names. A server past its budget stores nothing
// more, and all of its files count as pinned for as long as its last refused
// name would have been kept.

#ifndef PAGESPEED_KERNEL_UTIL_INTEGRITY_PIN_TABLE_H_
#define PAGESPEED_KERNEL_UTIL_INTEGRITY_PIN_TABLE_H_

#include <cstddef>
#include <memory>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class MessageHandler;

class IntegrityPinTable {
 public:
  // The format version is part of the name: another version uses its own file.
  static const char kFileName[];

  static constexpr int kSlotsPerBucket = 8;
  static constexpr int kBuckets = 8192;
  static constexpr int kMaxWildcards = 128;
  // How long PinEverything() lasts after its last call.
  static constexpr int kWildcardDays = 30;
  // Places that one server can use in a day. A place is kept on the day of its
  // last use and the day after, so a server holds at most twice this number:
  // one in eight of all places, which fills practically no bucket.
  static constexpr int kMaxPlacesPerDay = 4096;
  // Servers with a budget of their own, and servers that can be past it at the
  // same time (half as many when a name that each was refused may be an image,
  // which takes a second place). All further servers of a day share one more
  // budget.
  static constexpr int kMaxServers = 1024;

  enum class PinResult {
    kKnown,  // It was there already; its day is now today.
    kAdded,
    kNoRoom,  // Its bucket is full of recent pins. Lookup() says so.
    // Not stored: `server` is past its budget, or past the one that it shares
    // with other servers. IsOverBudget() says so.
    kOverBudget,
    kOverSharedBudget,
  };
  enum class Answer {
    kNotPinned,
    kPinned,
    kFullBucket,  // Not known: the pin may have found no room.
  };
  // Who a message is about: one caller a day gets something else than kNone.
  enum class LogClaim {
    kNone,
    kServer,
    kAllServers,  // There was no place left to note this server alone.
  };
  struct Usage {
    int pins = 0;
    int full_buckets = 0;
    int wildcards = 0;
    int budgets = 0;  // Servers with a budget of their own today.
    int over_budget = 0;
  };

  // The table in `directory`, made when it is not there. Never fails: when
  // the file cannot be used the reason is logged once, as a warning, and the
  // table is anonymous memory. To be called before the server forks.
  static std::unique_ptr<IntegrityPinTable> Open(const GoogleString& directory,
                                                 int64 now_ms,
                                                 MessageHandler* handler);
  // A table that no other process can open.
  static std::unique_ptr<IntegrityPinTable> CreateAnonymous(int64 now_ms);

  ~IntegrityPinTable();

  // When this table was made. Nothing is known of pages seen before.
  int64 created_ms() const;
  // Whether the table is a file.
  bool is_persistent() const { return persistent_; }

  // All of these may run in any thread of any process at once. None waits.
  // `server` is the owner whose page has the name; its budget is charged.
  // What the result says holds for all processes when this returns.
  PinResult Pin(StringPiece owner, StringPiece name, StringPiece server,
                int64 now_ms);
  Answer Lookup(StringPiece owner, StringPiece name, int64 now_ms) const;
  // True only while the table holds nothing at all: no process has pinned or
  // refused a name or marked an owner since it was made. All other questions
  // have the answer "no" then. Never true again once Pin(), PinEverything() or
  // NoteRefusedImage() returned in any process.
  bool IsUnused() const;
  // Pins every name of `owner`, for kWildcardDays.
  void PinEverything(StringPiece owner, int64 now_ms);
  bool IsEverythingPinned(StringPiece owner, int64 now_ms) const;
  // Whether a name of a page of `server` may have been refused lately. Any
  // file of this server may be the one, but an image only with `images`.
  bool IsOverBudget(StringPiece server, bool images, int64 now_ms) const;
  // Says that the last refused name of `server` may be an image.
  void NoteRefusedImage(StringPiece server, int64 now_ms);
  // Whether a name was refused lately that belongs to another owner than the
  // server whose page has it.
  bool WasForeignNameRefused(int64 now_ms) const;

  // Counts by reading the whole table (half a megabyte).
  Usage GetUsage(int64 now_ms) const;

  // True for one caller a day among all processes.
  bool ClaimFullBucketLog(int64 now_ms);
  // Likewise, for each owner with everything pinned.
  LogClaim ClaimWildcardLog(StringPiece owner, int64 now_ms);
  // Likewise, for each server past its budget.
  LogClaim ClaimOverBudgetLog(StringPiece server, int64 now_ms);
  // One caller a day, whatever the server.
  bool ClaimForeignNameLog(int64 now_ms);

 private:
  struct Layout;
  friend class IntegrityPinTableTest;

  IntegrityPinTable(Layout* layout, bool persistent)
      : layout_(layout), persistent_(persistent) {}

  static void Initialize(int64 now_ms, Layout* layout);
  void RestoreSigns();
  uint64 Hash(StringPiece owner, StringPiece name) const;
  uint64 OwnerTag(StringPiece owner) const;
  uint64 ImagesTag(StringPiece server) const;
  // Takes one place from today's budget: kAdded, or the reason to refuse.
  PinResult Charge(uint64 server_tag, int64 today);

  Layout* const layout_;  // Mapped memory.
  const bool persistent_;

  IntegrityPinTable(const IntegrityPinTable&) = delete;
  IntegrityPinTable& operator=(const IntegrityPinTable&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_UTIL_INTEGRITY_PIN_TABLE_H_

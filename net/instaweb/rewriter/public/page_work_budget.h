/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_PAGE_WORK_BUDGET_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_PAGE_WORK_BUDGET_H_

#include <deque>
#include <memory>
#include <mutex>

#include "pagespeed/kernel/base/basictypes.h"

namespace net_instaweb {

class Function;

// The rewrite work one HTML document or one fetch (of a .pagespeed. URL, or in
// place) may cause. All rewrites of a document share it, top-level and nested;
// so do the rewrites nested in the one that answers a fetch, while that one
// itself has the limits of a fetch instead (see RewriteContext::FetchInputs()).
// A RewriteDriver owns one. The limits are fixed: no option, request or
// configuration file changes them. Safe to call from any thread.
class PageWorkBudget {
 public:
  struct Limits {
    // Bytes of input the rewrites of one document may load. Once this much
    // is loaded no further input load starts.
    int64 input_bytes = 128 * 1024 * 1024;
    // Input loads one document may have in progress at once. A rewrite that
    // needs another waits for one to finish.
    int input_loads_in_flight = 4;
    // Rewrites one document may start, top-level and nested, including those
    // nested in the rebuild of an input (see ShareContextsOf()).
    int64 contexts = 32768;
    // Partition entries the rewrites of one document may copy or report.
    int64 partition_entries = 256 * 1024;
    // Bytes of inlined content (stylesheets, scripts, images) the rewrites of
    // one document may copy for repeated references to one resource. A
    // reference past it is left as written.
    int64 repeated_inline_bytes = 16 * 1024 * 1024;
    // Source expressions of the document's Content-Security-Policy its URLs
    // may be matched against, each URL checked counting all of them. A URL
    // checked past it is treated as one the policy does not permit, and is
    // left as written.
    int64 csp_source_matches = 4 * 1024 * 1024;
    // Candidates of <picture> sources, of data-srcset next to a srcset or
    // without a src, and of the srcset of an <img> without a src, that one
    // document may optimize. An attribute that does not fit is left as
    // written; a smaller one after it may still fit.
    int64 srcset_candidates = 256;
    // Image URLs one document may record for its image preloads. A preload of
    // an image after that is treated as one whose image is not known.
    int64 image_hint_urls = 1024;
  };

  PageWorkBudget();
  ~PageWorkBudget();

  const Limits& limits() const { return limits_; }
  void set_limits_for_testing(const Limits& limits);

  // Starts the counts of a new document. Input loads in progress and
  // rewrites waiting for one are left alone: they finish on their own.
  void Reset();

  // Takes one rewrite from the budget and returns true, or returns false
  // when the document has started as many as it may.
  bool TakeContext();

  // True if TakeContext() would succeed now; takes nothing.
  bool HasContextLeft() const;

  // Counts the rewrites of this budget together with those of other, against
  // the limit of other, until the next Reset(). For the driver that rebuilds
  // an input of one of other's rewrites. The remaining limits stay separate:
  // the rewrite that waits for the rebuild holds one of other's input loads.
  void ShareContextsOf(const PageWorkBudget& other);

  // Remembers, until the next Reset(), that a rewrite was left undone because
  // of one of the limits, so that whoever asked for it does not cache what it
  // got instead.
  void NoteLimitReached();
  bool limit_reached() const;

  // Takes num_entries partition entries and returns true, or returns false
  // and spends the rest of the budget when they do not fit, so that later
  // callers stop early.
  bool TakePartitionEntries(int64 num_entries);

  // Takes num_bytes of repeated inline content and returns true, or returns
  // false and spends the rest of that budget when they do not fit.
  bool TakeRepeatedInlineBytes(int64 num_bytes);

  // Takes the num_sources source expressions one URL is about to be matched
  // against and returns true, or returns false and spends the rest of that
  // budget when they do not fit.
  bool TakeCspSourceMatches(int64 num_sources);

  // Takes num_candidates srcset candidates and returns true, or returns false
  // and takes nothing when they do not fit.
  bool TakeSrcsetCandidates(int64 num_candidates);

  // True once the inputs loaded for the document reach the byte budget.
  bool InputBytesSpent() const;

  // Counts one more input load in progress and returns true, or returns
  // false if as many as allowed are in progress already.
  bool TryStartInputLoad();

  // Keeps resume to be run when an input load finishes. If one may start
  // already, returns resume for the caller to run now instead.
  Function* WaitForInputLoad(Function* resume);

  // Ends an input load that left num_bytes loaded. Returns a waiting resume
  // function the caller must run (on its rewrite sequence), or nullptr.
  Function* InputLoadDone(int64 num_bytes);

  // Returns a waiting resume function to run when another input load may
  // start, or nullptr. Called by a resumed rewrite that took no load, so
  // that its turn passes on.
  Function* NextWaitingIfRoom();

  // For tests.
  int64 input_bytes_loaded() const;
  int max_input_loads_in_flight() const;
  int64 contexts_taken() const;
  int64 contexts_refused() const;
  int64 partition_entries_taken() const;
  int64 repeated_inline_bytes_taken() const;
  int64 csp_source_matches_taken() const;

 private:
  // The number of rewrites started, and the most there may be.
  struct ContextCount {
    explicit ContextCount(int64 max) : limit(max) {}
    bool Take();
    bool HasRoom();

    std::mutex mutex;
    int64 limit;
    int64 taken = 0;
  };

  std::shared_ptr<ContextCount> context_count() const;
  Function* PopWaitingIfRoomLocked();

  mutable std::mutex mutex_;
  Limits limits_;
  int64 input_bytes_loaded_ = 0;
  int input_loads_in_flight_ = 0;
  int max_input_loads_in_flight_ = 0;
  std::shared_ptr<ContextCount> context_count_;  // Never null.
  int64 contexts_refused_ = 0;
  bool limit_reached_ = false;
  int64 partition_entries_taken_ = 0;
  int64 repeated_inline_bytes_taken_ = 0;
  int64 csp_source_matches_taken_ = 0;
  int64 srcset_candidates_taken_ = 0;
  std::deque<Function*> waiting_;

  PageWorkBudget(const PageWorkBudget&) = delete;
  PageWorkBudget& operator=(const PageWorkBudget&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_PAGE_WORK_BUDGET_H_

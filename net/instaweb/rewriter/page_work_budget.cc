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

#include "net/instaweb/rewriter/public/page_work_budget.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>

#include "base/logging.h"
#include "pagespeed/kernel/base/function.h"

namespace net_instaweb {

PageWorkBudget::PageWorkBudget()
    : context_count_(std::make_shared<ContextCount>(limits_.contexts)) {}

PageWorkBudget::~PageWorkBudget() {
  DCHECK(waiting_.empty());
  DCHECK_EQ(0, input_loads_in_flight_);
}

bool PageWorkBudget::ContextCount::Take() {
  std::lock_guard<std::mutex> lock(mutex);
  if (taken >= limit) {
    return false;
  }
  ++taken;
  return true;
}

bool PageWorkBudget::ContextCount::HasRoom() {
  std::lock_guard<std::mutex> lock(mutex);
  return taken < limit;
}

std::shared_ptr<PageWorkBudget::ContextCount> PageWorkBudget::context_count()
    const {
  std::lock_guard<std::mutex> lock(mutex_);
  return context_count_;
}

void PageWorkBudget::ShareContextsOf(const PageWorkBudget& other) {
  std::shared_ptr<ContextCount> count = other.context_count();
  std::lock_guard<std::mutex> lock(mutex_);
  context_count_ = std::move(count);
}

void PageWorkBudget::set_limits_for_testing(const Limits& limits) {
  std::lock_guard<std::mutex> lock(mutex_);
  limits_ = limits;
  std::lock_guard<std::mutex> count_lock(context_count_->mutex);
  context_count_->limit = limits.contexts;
}

void PageWorkBudget::Reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  input_bytes_loaded_ = 0;
  max_input_loads_in_flight_ = input_loads_in_flight_;
  // Not cleared: another budget may still share the old count.
  context_count_ = std::make_shared<ContextCount>(limits_.contexts);
  contexts_refused_ = 0;
  limit_reached_ = false;
  partition_entries_taken_ = 0;
  repeated_inline_bytes_taken_ = 0;
  csp_source_matches_taken_ = 0;
  srcset_candidates_taken_ = 0;
}

bool PageWorkBudget::TakeContext() {
  if (context_count()->Take()) {
    return true;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  ++contexts_refused_;
  return false;
}

bool PageWorkBudget::HasContextLeft() const {
  return context_count()->HasRoom();
}

void PageWorkBudget::NoteLimitReached() {
  std::lock_guard<std::mutex> lock(mutex_);
  limit_reached_ = true;
}

bool PageWorkBudget::limit_reached() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return limit_reached_;
}

bool PageWorkBudget::TakePartitionEntries(int64 num_entries) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (num_entries < 0 ||
      num_entries > limits_.partition_entries - partition_entries_taken_) {
    partition_entries_taken_ =
        std::max(partition_entries_taken_, limits_.partition_entries);
    return false;
  }
  partition_entries_taken_ += num_entries;
  return true;
}

bool PageWorkBudget::TakeRepeatedInlineBytes(int64 num_bytes) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (num_bytes < 0 || num_bytes > limits_.repeated_inline_bytes -
                                       repeated_inline_bytes_taken_) {
    repeated_inline_bytes_taken_ =
        std::max(repeated_inline_bytes_taken_, limits_.repeated_inline_bytes);
    return false;
  }
  repeated_inline_bytes_taken_ += num_bytes;
  return true;
}

bool PageWorkBudget::TakeCspSourceMatches(int64 num_sources) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (num_sources < 0 ||
      num_sources > limits_.csp_source_matches - csp_source_matches_taken_) {
    csp_source_matches_taken_ =
        std::max(csp_source_matches_taken_, limits_.csp_source_matches);
    return false;
  }
  csp_source_matches_taken_ += num_sources;
  return true;
}

bool PageWorkBudget::TakeSrcsetCandidates(int64 num_candidates) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (num_candidates < 0 ||
      num_candidates > limits_.srcset_candidates - srcset_candidates_taken_) {
    return false;
  }
  srcset_candidates_taken_ += num_candidates;
  return true;
}

bool PageWorkBudget::InputBytesSpent() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return input_bytes_loaded_ >= limits_.input_bytes;
}

bool PageWorkBudget::TryStartInputLoad() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (input_loads_in_flight_ >= limits_.input_loads_in_flight) {
    return false;
  }
  ++input_loads_in_flight_;
  max_input_loads_in_flight_ =
      std::max(max_input_loads_in_flight_, input_loads_in_flight_);
  return true;
}

Function* PageWorkBudget::WaitForInputLoad(Function* resume) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (input_loads_in_flight_ < limits_.input_loads_in_flight) {
    // A load ended since the caller looked; it need not wait.
    return resume;
  }
  waiting_.push_back(resume);
  return nullptr;
}

Function* PageWorkBudget::InputLoadDone(int64 num_bytes) {
  std::lock_guard<std::mutex> lock(mutex_);
  DCHECK_LT(0, input_loads_in_flight_);
  --input_loads_in_flight_;
  if (num_bytes > 0) {
    input_bytes_loaded_ += num_bytes;
  }
  return PopWaitingIfRoomLocked();
}

Function* PageWorkBudget::NextWaitingIfRoom() {
  std::lock_guard<std::mutex> lock(mutex_);
  return PopWaitingIfRoomLocked();
}

Function* PageWorkBudget::PopWaitingIfRoomLocked() {
  if (waiting_.empty() ||
      input_loads_in_flight_ >= limits_.input_loads_in_flight) {
    return nullptr;
  }
  Function* resume = waiting_.front();
  waiting_.pop_front();
  return resume;
}

int64 PageWorkBudget::input_bytes_loaded() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return input_bytes_loaded_;
}

int PageWorkBudget::max_input_loads_in_flight() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return max_input_loads_in_flight_;
}

int64 PageWorkBudget::contexts_taken() const {
  std::shared_ptr<ContextCount> count = context_count();
  std::lock_guard<std::mutex> lock(count->mutex);
  return count->taken;
}

int64 PageWorkBudget::contexts_refused() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return contexts_refused_;
}

int64 PageWorkBudget::partition_entries_taken() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return partition_entries_taken_;
}

int64 PageWorkBudget::repeated_inline_bytes_taken() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return repeated_inline_bytes_taken_;
}

int64 PageWorkBudget::csp_source_matches_taken() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return csp_source_matches_taken_;
}

}  // namespace net_instaweb

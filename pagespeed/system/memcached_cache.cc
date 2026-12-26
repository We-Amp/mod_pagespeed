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

#include "pagespeed/system/memcached_cache.h"

#include <libmemcached-1.0/memcached.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "base/logging.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/cache_interface.h"
#include "pagespeed/kernel/cache/key_value_codec.h"

namespace net_instaweb {

namespace {

const char kMemCacheTimeouts[] = "memcache_timeouts";
const char kLastErrorCheckpointMs[] = "memcache_last_error_checkpoint_ms";
const char kErrorBurstSize[] = "memcache_error_burst_size";
const int kTimeoutUnset = -1;

// libmemcached counts in milliseconds. Rounds up, because 0 would mean that no
// answer is ever in time.
int TimeoutMs(int timeout_us) { return (timeout_us + 999) / 1000; }

}  // namespace

MemcachedCache::MemcachedCache(const ExternalClusterSpec& cluster,
                               int thread_limit, Hasher* hasher,
                               Statistics* statistics, Timer* timer,
                               MessageHandler* handler)
    : cluster_spec_(cluster),
      valid_server_spec_(!cluster.empty()),
      timeout_us_(kTimeoutUnset),
      memc_(nullptr),
      hasher_(hasher),
      timer_(timer),
      timeouts_(statistics->GetVariable(kMemCacheTimeouts)),
      last_error_checkpoint_ms_(
          statistics->GetUpDownCounter(kLastErrorCheckpointMs)),
      error_burst_size_(statistics->GetUpDownCounter(kErrorBurstSize)),
      message_handler_(handler),
      last_error_(statistics->GetVariable(kMemCacheTimeouts)) {}

MemcachedCache::~MemcachedCache() {
  if (memc_ != nullptr) {
    memcached_free(memc_);
    memc_ = nullptr;
  }
}

void MemcachedCache::InitStats(Statistics* statistics) {
  statistics->AddVariable(kMemCacheTimeouts);
  statistics->AddUpDownCounter(kLastErrorCheckpointMs);
  statistics->AddUpDownCounter(kErrorBurstSize);
}

bool MemcachedCache::Connect() {
  std::lock_guard<std::timed_mutex> lock(mutex_);
  if (memc_ != nullptr) {
    memcached_free(memc_);
    memc_ = nullptr;
  }

  memc_ = memcached_create(nullptr);
  if (memc_ == nullptr) {
    message_handler_->Message(kError,
                              "MemcachedCache: Failed to create client");
    return false;
  }

  // Configure behaviors.
  memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_BINARY_PROTOCOL, 1);
  memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_NO_BLOCK, 0);
  memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_TCP_NODELAY, 1);

  if (timeout_us_ != kTimeoutUnset) {
    // libmemcached uses milliseconds for timeouts.
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_SND_TIMEOUT,
                           TimeoutMs(timeout_us_));
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_RCV_TIMEOUT,
                           TimeoutMs(timeout_us_));
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_CONNECT_TIMEOUT,
                           TimeoutMs(timeout_us_));
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_POLL_TIMEOUT,
                           TimeoutMs(timeout_us_));
  }

  bool success = true;
  for (const ExternalServerSpec& spec : cluster_spec_.servers) {
    memcached_return_t rc =
        spec.is_unix_socket()
            ? memcached_server_add_unix_socket(memc_, spec.host.c_str())
            : memcached_server_add(memc_, spec.host.c_str(),
                                   static_cast<in_port_t>(spec.port));
    if (rc != MEMCACHED_SUCCESS) {
      message_handler_->Message(
          kError, "MemcachedCache: Failed to add server %s: %s",
          spec.ToString().c_str(), memcached_strerror(memc_, rc));
      success = false;
    }
  }
  return success;
}

void MemcachedCache::DecodeValueMatchingKeyAndCallCallback(
    const GoogleString& key, SharedString key_and_value,
    const char* calling_method, Callback* callback) {
  GoogleString actual_key;
  SharedString tmp_value;
  if (key_value_codec::Decode(&key_and_value, &actual_key, &tmp_value)) {
    callback->set_value(tmp_value);
    if (key == actual_key) {
      ValidateAndReportResult(actual_key, CacheInterface::kAvailable, callback);
    } else {
      message_handler_->Message(
          kError, "MemcachedCache::%s key collision %s != %s", calling_method,
          key.c_str(), actual_key.c_str());
      ValidateAndReportResult(key, CacheInterface::kNotFound, callback);
    }
  } else {
    message_handler_->Message(kError,
                              "MemcachedCache::%s decoding error on key %s",
                              calling_method, key.c_str());
    ValidateAndReportResult(key, CacheInterface::kNotFound, callback);
  }
}

void MemcachedCache::Get(const GoogleString& key, Callback* callback) {
  SharedString key_and_value;
  if (Fetch(key, &key_and_value)) {
    DecodeValueMatchingKeyAndCallCallback(key, key_and_value, "Get", callback);
  } else {
    ValidateAndReportResult(key, CacheInterface::kNotFound, callback);
  }
}

bool MemcachedCache::Fetch(const GoogleString& key,
                           SharedString* key_and_value) {
  std::unique_lock<std::timed_mutex> lock = LockInTime();
  if (!lock.owns_lock() || !IsHealthy()) {
    return false;
  }

  GoogleString hashed_key = hasher_->Hash(key);
  size_t value_length = 0;
  uint32_t flags = 0;
  memcached_return_t rc;
  char* value = memcached_get(memc_, hashed_key.data(), hashed_key.size(),
                              &value_length, &flags, &rc);
  const bool found = rc == MEMCACHED_SUCCESS && value != nullptr;
  if (found) {
    key_and_value->Assign(value, value_length);
  } else if (rc != MEMCACHED_NOTFOUND) {
    RecordError();
    message_handler_->Message(kError, "MemcachedCache::Get error: %s on key %s",
                              memcached_strerror(memc_, rc), key.c_str());
    if (rc == MEMCACHED_TIMEOUT) {
      timeouts_->Add(1);
    }
  }
  free(value);
  return found;
}

void MemcachedCache::MultiGet(MultiGetRequest* request) {
  std::unique_ptr<MultiGetRequest> owned_request(request);
  bool go_on = true;
  for (size_t i = 0; i < request->size(); i += kMaxKeysPerRoundTrip) {
    const KeyCallback* group = request->data() + i;
    const size_t size = std::min(request->size() - i, kMaxKeysPerRoundTrip);
    // After an error, each of the other groups could take as long as this one
    // and count as one more error, which soon marks all servers as unhealthy.
    std::vector<SharedString> values(size);
    std::vector<bool> found(size, false);
    go_on = go_on && MultiFetch(group, size, &values, &found);
    for (size_t j = 0; j < size; ++j) {
      if (found[j]) {
        DecodeValueMatchingKeyAndCallCallback(group[j].key, values[j],
                                              "MultiGet", group[j].callback);
      } else {
        ValidateAndReportResult(group[j].key, CacheInterface::kNotFound,
                                group[j].callback);
      }
    }
  }
}

bool MemcachedCache::MultiFetch(const KeyCallback* group, size_t size,
                                std::vector<SharedString>* values,
                                std::vector<bool>* found) {
  std::unique_lock<std::timed_mutex> lock = LockInTime();
  if (!lock.owns_lock() || !IsHealthy()) {
    return false;
  }

  const int n = static_cast<int>(size);
  std::vector<GoogleString> hashed_keys(n);
  std::vector<const char*> keys(n);
  std::vector<size_t> key_lengths(n);

  for (int i = 0; i < n; ++i) {
    hashed_keys[i] = hasher_->Hash(group[i].key);
    keys[i] = hashed_keys[i].data();
    key_lengths[i] = hashed_keys[i].size();
  }

  // Only the time that the servers take, not that of the callbacks.
  int64 waited_ms = -timer_->NowMonotonicMs();
  memcached_return_t rc =
      memcached_mget(memc_, keys.data(), key_lengths.data(), n);
  waited_ms += timer_->NowMonotonicMs();

  if (rc != MEMCACHED_SUCCESS) {
    RecordError();
    message_handler_->Message(
        kError, "MemcachedCache::MultiGet mget error: %s on %d keys",
        memcached_strerror(memc_, rc), n);
    if (rc == MEMCACHED_TIMEOUT) {
      timeouts_->Add(1);
    }
    return false;
  }

  // Build a map from hashed_key -> pending indexes for result matching.
  // A batch can carry the same key more than once, and the server may
  // answer a repeated key with a single result, so the first result for
  // a key must satisfy every pending request of that key.
  std::map<GoogleString, std::vector<int>> key_index_map;
  for (int i = 0; i < n; ++i) {
    key_index_map[hashed_keys[i]].push_back(i);
  }

  // Fetch results one by one.
  memcached_result_st result_obj;
  memcached_result_create(memc_, &result_obj);
  bool error_recorded = false;
  size_t num_found = 0;

  while (true) {
    waited_ms -= timer_->NowMonotonicMs();
    memcached_result_st* result =
        memcached_fetch_result(memc_, &result_obj, &rc);
    waited_ms += timer_->NowMonotonicMs();
    if (result == nullptr) {
      break;
    }
    if (rc == MEMCACHED_SUCCESS) {
      GoogleString result_key(memcached_result_key_value(result),
                              memcached_result_key_length(result));
      auto it = key_index_map.find(result_key);
      if (it != key_index_map.end() && !it->second.empty()) {
        SharedString value;
        value.Assign(memcached_result_value(result),
                     memcached_result_length(result));
        // Use the one result for every pending request of this key, then clear
        // the list: further results for the same key (servers that repeat
        // them) must not replace it.
        for (int idx : it->second) {
          ++num_found;
          (*found)[idx] = true;
          (*values)[idx] = value;
        }
        it->second.clear();
      }
    } else if (rc != MEMCACHED_END) {
      if (!error_recorded) {
        error_recorded = true;
        RecordError();
      }
      if (rc == MEMCACHED_TIMEOUT) {
        timeouts_->Add(1);
      }
    }
  }
  memcached_result_free(&result_obj);

  // A server that does not answer ends the loop above without a result. If none
  // of several servers answers, rc is the same as for missing keys, and only
  // the time tells.
  const bool timed_out =
      timeout_us_ != kTimeoutUnset && waited_ms >= TimeoutMs(timeout_us_);
  if (!error_recorded) {
    const bool failed = rc != MEMCACHED_SUCCESS && rc != MEMCACHED_END &&
                        rc != MEMCACHED_NOTFOUND;
    if (failed || (timed_out && num_found < size)) {
      error_recorded = true;
      RecordError();
      message_handler_->Message(
          kError, "MemcachedCache::MultiGet error: %s on %d keys",
          failed ? memcached_strerror(memc_, rc) : "no answer in time", n);
      if (timed_out || rc == MEMCACHED_TIMEOUT) {
        timeouts_->Add(1);
      }
    }
  }

  return !error_recorded && !timed_out;
}

void MemcachedCache::PutHelper(const GoogleString& key,
                               const SharedString& key_and_value) {
  GoogleString hashed_key = hasher_->Hash(key);
  memcached_return_t rc =
      memcached_set(memc_, hashed_key.data(), hashed_key.size(),
                    key_and_value.data(), key_and_value.size(), 0, 0);
  if (rc != MEMCACHED_SUCCESS) {
    RecordError();
    int value_size =
        key_value_codec::GetValueSizeFromKeyAndKeyValue(key, key_and_value);
    message_handler_->Message(
        kError, "MemcachedCache::Put error: %s on key %s, value-size %d",
        memcached_strerror(memc_, rc), key.c_str(), value_size);
    if (rc == MEMCACHED_TIMEOUT) {
      timeouts_->Add(1);
    }
  }
}

void MemcachedCache::PutWithKeyInValue(const GoogleString& key,
                                       const SharedString& key_and_value) {
  std::unique_lock<std::timed_mutex> lock = LockInTime();
  if (!lock.owns_lock() || !IsHealthy()) {
    return;
  }
  PutHelper(key, key_and_value);
}

void MemcachedCache::Put(const GoogleString& key, const SharedString& value) {
  std::unique_lock<std::timed_mutex> lock = LockInTime();
  if (!lock.owns_lock() || !IsHealthy()) {
    return;
  }
  SharedString key_and_value;
  if (key_value_codec::Encode(key, value, &key_and_value)) {
    PutHelper(key, key_and_value);
  } else {
    message_handler_->Message(
        kError,
        "MemcachedCache::Put error: key size %d too large, first "
        "100 bytes of key is: %s",
        static_cast<int>(key.size()), key.substr(0, 100).c_str());
  }
}

void MemcachedCache::Delete(const GoogleString& key) {
  std::lock_guard<std::timed_mutex> lock(mutex_);
  if (!IsHealthy()) {
    return;
  }
  GoogleString hashed_key = hasher_->Hash(key);
  memcached_return_t rc =
      memcached_delete(memc_, hashed_key.data(), hashed_key.size(), 0);
  if (rc != MEMCACHED_SUCCESS && rc != MEMCACHED_NOTFOUND) {
    RecordError();
    message_handler_->Message(kError,
                              "MemcachedCache::Delete error: %s on key %s",
                              memcached_strerror(memc_, rc), key.c_str());
    if (rc == MEMCACHED_TIMEOUT) {
      timeouts_->Add(1);
    }
  }
}

bool MemcachedCache::GetStatus(GoogleString* buffer) {
  std::lock_guard<std::timed_mutex> lock(mutex_);
  if (memc_ == nullptr) {
    return false;
  }
  memcached_stat_st* stats = memcached_stat(memc_, nullptr, nullptr);
  if (stats == nullptr) {
    return false;
  }
  uint32_t server_count = memcached_server_count(memc_);
  for (uint32_t i = 0; i < server_count; ++i) {
    const memcached_instance_st* instance =
        memcached_server_instance_by_position(memc_, i);
    StrAppend(buffer, "memcached server ", memcached_server_name(instance), ":",
              IntegerToString(memcached_server_port(instance)));
    StrAppend(buffer, " version ", stats[i].version);
    StrAppend(buffer, " pid ", IntegerToString(stats[i].pid), " up ",
              IntegerToString(stats[i].uptime), " seconds\n");
    StrAppend(buffer,
              "bytes:                 ", Integer64ToString(stats[i].bytes),
              "\n");
    StrAppend(buffer,
              "bytes_read:            ", Integer64ToString(stats[i].bytes_read),
              "\n");
    StrAppend(buffer, "bytes_written:         ",
              Integer64ToString(stats[i].bytes_written), "\n");
    StrAppend(buffer,
              "cmd_get:               ", Integer64ToString(stats[i].cmd_get),
              "\n");
    StrAppend(buffer,
              "cmd_set:               ", Integer64ToString(stats[i].cmd_set),
              "\n");
    StrAppend(buffer, "curr_connections:      ",
              IntegerToString(stats[i].curr_connections), "\n");
    StrAppend(buffer,
              "curr_items:            ", IntegerToString(stats[i].curr_items),
              "\n");
    StrAppend(buffer,
              "evictions:             ", Integer64ToString(stats[i].evictions),
              "\n");
    StrAppend(buffer,
              "get_hits:              ", Integer64ToString(stats[i].get_hits),
              "\n");
    StrAppend(buffer,
              "get_misses:            ", Integer64ToString(stats[i].get_misses),
              "\n");
    StrAppend(buffer, "limit_maxbytes:        ",
              Integer64ToString(stats[i].limit_maxbytes), "\n");
    StrAppend(buffer,
              "threads:               ", IntegerToString(stats[i].threads),
              "\n");
    StrAppend(buffer, "total_connections:     ",
              IntegerToString(stats[i].total_connections), "\n");
    StrAppend(buffer,
              "total_items:           ", IntegerToString(stats[i].total_items),
              "\n\n");
  }
  memcached_stat_free(memc_, stats);
  return true;
}

std::unique_lock<std::timed_mutex> MemcachedCache::LockInTime() {
  std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
  if (timeout_us_ == kTimeoutUnset) {
    lock.lock();
  } else if (!lock.try_lock_for(
                 std::chrono::milliseconds(TimeoutMs(timeout_us_)))) {
    timeouts_->Add(1);
  }
  return lock;
}

void MemcachedCache::RecordError() {
  int64 time_ms = timer_->NowMs();
  int64 last_error_checkpoint_ms = last_error_checkpoint_ms_->Get();
  int64 delta_ms = time_ms - last_error_checkpoint_ms;

  if (delta_ms > kHealthCheckpointIntervalMs) {
    last_error_checkpoint_ms_->Set(time_ms);
    error_burst_size_->Set(1);
  } else {
    error_burst_size_->Add(1);
  }
}

bool MemcachedCache::IsHealthy() const {
  if (shutdown_.value()) {
    return false;
  }
  int64 time_ms = timer_->NowMs();
  int64 last_error_checkpoint_ms = last_error_checkpoint_ms_->Get();
  int64 delta_ms = time_ms - last_error_checkpoint_ms;
  int64 error_burst_size = error_burst_size_->Get();

  if (delta_ms > kHealthCheckpointIntervalMs) {
    if (error_burst_size >= kMaxErrorBurst) {
      message_handler_->Message(
          kInfo, "MemcachedCache::IsHealthy: Attempting to recover");
    }
    error_burst_size_->Set(0);
    return true;
  }
  return error_burst_size < kMaxErrorBurst;
}

void MemcachedCache::ShutDown() { shutdown_.set_value(true); }

void MemcachedCache::set_timeout_us(int timeout_us) {
  timeout_us_ = timeout_us;
  if (memc_ != nullptr && timeout_us != kTimeoutUnset) {
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_SND_TIMEOUT,
                           TimeoutMs(timeout_us));
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_RCV_TIMEOUT,
                           TimeoutMs(timeout_us));
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_CONNECT_TIMEOUT,
                           TimeoutMs(timeout_us));
    memcached_behavior_set(memc_, MEMCACHED_BEHAVIOR_POLL_TIMEOUT,
                           TimeoutMs(timeout_us));
  }
}

}  // namespace net_instaweb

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

//
// The bookkeeping half of NgxGZipSetter: which configuration slots the
// module's automatic gzip setup wrote, so an explicit gzip directive can
// roll them back, and how much of the automatic setup still applies.
//
// The slots live in the configuration pool of one configuration cycle.
// The setter itself is process-global and outlives cycles (every reload
// parses a fresh configuration), so the record is reset at the start of
// each cycle: a slot from an earlier cycle is never written again.
//
// Deliberately nginx-free so it can be unit tested standalone
// (test/pagespeed/nginx). The slot types match nginx's ngx_flag_t
// (intptr_t) and ngx_uint_t (uintptr_t).

#ifndef NGX_GZIP_ROLLBACK_H_
#define NGX_GZIP_ROLLBACK_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace net_instaweb {

// How much of the automatic gzip setup a configuration cycle uses.
enum class NgxGZipSetupMode {
  // Nothing: the configuration carries an explicit gzip_types, gzip_vary,
  // gzip_proxied or gzip_http_version, or nginx has no gzip module.
  kOff,
  // The type list alone: the configuration says where gzip is on or off,
  // with the gzip directive, and nothing else about compression.
  kTypesOnly,
  // All of it: the configuration has no gzip directive.
  kAutomatic,
};

class NgxGZipRollbackLog {
 public:
  NgxGZipRollbackLog() : mode_(NgxGZipSetupMode::kOff) {}

  // Starts a configuration cycle: forgets every slot recorded in earlier
  // cycles and arms the automatic setup when `gzip_available`.
  void BeginCycle(bool gzip_available);

  // Whether the whole automatic setup applies.
  bool enabled() const { return mode_ == NgxGZipSetupMode::kAutomatic; }
  NgxGZipSetupMode mode() const { return mode_; }

  void RecordFlag(intptr_t* slot) { flags_.push_back(slot); }
  // `unset` is what nginx has in the slot before a directive sets it:
  // NGX_CONF_UNSET_UINT for an enum, 0 for a bitmask.  The reset callback gets
  // it with the slot.
  void RecordUint(uintptr_t* slot, uintptr_t unset) {
    uints_.push_back({slot, unset});
  }
  void RecordTypes(void* slot) { types_.push_back(slot); }

  // Whether the type list was already added to this slot in this cycle.
  bool HasTypes(const void* slot) const;

  // For an explicit gzip directive: hands every recorded slot except the
  // type lists to the matching callback and forgets it, and keeps to the
  // type lists for the rest of the cycle.
  void KeepTypesOnly(
      const std::function<void(intptr_t*)>& reset_flag,
      const std::function<void(uintptr_t*, uintptr_t)>& reset_uint);

  // Hands every slot recorded in this cycle to the matching callback,
  // forgets them, and turns the whole setup off for the rest of the cycle.
  void RollBack(const std::function<void(intptr_t*)>& reset_flag,
                const std::function<void(uintptr_t*, uintptr_t)>& reset_uint,
                const std::function<void(void*)>& reset_types);

  size_t recorded() const {
    return flags_.size() + uints_.size() + types_.size();
  }

 private:
  std::vector<intptr_t*> flags_;
  struct Uint {
    uintptr_t* slot;
    uintptr_t unset;
  };
  std::vector<Uint> uints_;
  std::vector<void*> types_;
  NgxGZipSetupMode mode_;
};

}  // namespace net_instaweb

#endif  // NGX_GZIP_ROLLBACK_H_

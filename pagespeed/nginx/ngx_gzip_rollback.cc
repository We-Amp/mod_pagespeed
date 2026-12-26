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

#include "pagespeed/nginx/ngx_gzip_rollback.h"

#include <algorithm>

namespace net_instaweb {

void NgxGZipRollbackLog::BeginCycle(bool gzip_available) {
  // Slots recorded earlier point into a configuration that is being
  // replaced (and is freed once the new one is in place).
  flags_.clear();
  uints_.clear();
  types_.clear();
  mode_ =
      gzip_available ? NgxGZipSetupMode::kAutomatic : NgxGZipSetupMode::kOff;
}

bool NgxGZipRollbackLog::HasTypes(const void* slot) const {
  return std::find(types_.begin(), types_.end(), slot) != types_.end();
}

void NgxGZipRollbackLog::KeepTypesOnly(
    const std::function<void(intptr_t*)>& reset_flag,
    const std::function<void(uintptr_t*, uintptr_t)>& reset_uint) {
  for (intptr_t* slot : flags_) {
    reset_flag(slot);
  }
  for (const Uint& uint : uints_) {
    reset_uint(uint.slot, uint.unset);
  }
  flags_.clear();
  uints_.clear();
  mode_ = NgxGZipSetupMode::kTypesOnly;
}

void NgxGZipRollbackLog::RollBack(
    const std::function<void(intptr_t*)>& reset_flag,
    const std::function<void(uintptr_t*, uintptr_t)>& reset_uint,
    const std::function<void(void*)>& reset_types) {
  KeepTypesOnly(reset_flag, reset_uint);
  for (void* slot : types_) {
    reset_types(slot);
  }
  types_.clear();
  mode_ = NgxGZipSetupMode::kOff;
}

}  // namespace net_instaweb

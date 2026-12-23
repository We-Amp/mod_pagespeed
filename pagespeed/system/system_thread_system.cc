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

#include "pagespeed/system/system_thread_system.h"

#ifndef _WIN32

#include "base/logging.h"

namespace net_instaweb {

SystemThreadSystem::SystemThreadSystem() : may_start_threads_(false) {}
SystemThreadSystem::~SystemThreadSystem() {}

void SystemThreadSystem::PermitThreadStarting() {
  DCHECK(!may_start_threads_);
  may_start_threads_ = true;
}

void SystemThreadSystem::BeforeThreadRunHook() {
  // If this fails you can get a backtrace from gdb by setting a breakpoint on
  // "pthread_create".
  DCHECK(may_start_threads_);
}

}  // namespace net_instaweb

#endif  // !_WIN32

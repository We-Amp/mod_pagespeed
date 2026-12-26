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

#ifndef PAGESPEED_KERNEL_BASE_SCOPED_SIGNAL_BLOCK_H_
#define PAGESPEED_KERNEL_BASE_SCOPED_SIGNAL_BLOCK_H_

#ifndef _WIN32
#include <pthread.h>

#include <csignal>
#include <initializer_list>
#endif

namespace net_instaweb {

// Blocks the signals of the process on the calling thread while it lives, then
// restores the mask.  A signal that arrives meanwhile is delivered to another
// thread, or to this one afterwards.  Nothing on Windows.
//
// Put it around every call that starts a thread inside a web server, also a
// call into a library that does: a new thread inherits the mask of the thread
// that starts it, and keeps it.  The signals belong to the server.  Under
// Apache's prefork MPM the handler of SIGTERM ends the process, and on a
// background thread it would do so while the main thread goes on.
//
// The signals that a crash raises on its own thread stay as they are, so that
// the server's handler still reports the crash.
class ScopedSignalBlock {
 public:
  ScopedSignalBlock() {
#ifndef _WIN32
    sigset_t block;
    sigfillset(&block);
    for (int number : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) {
      sigdelset(&block, number);
    }
    pthread_sigmask(SIG_BLOCK, &block, &previous_);
#endif
  }
  ~ScopedSignalBlock() {
#ifndef _WIN32
    pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
#endif
  }
  ScopedSignalBlock(const ScopedSignalBlock&) = delete;
  ScopedSignalBlock& operator=(const ScopedSignalBlock&) = delete;

 private:
#ifndef _WIN32
  sigset_t previous_;
#endif
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_BASE_SCOPED_SIGNAL_BLOCK_H_

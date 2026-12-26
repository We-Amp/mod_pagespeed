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

#include "pagespeed/kernel/thread/pthread_thread_system.h"

#include <pthread.h>

#include <csignal>

#include "pagespeed/kernel/base/thread.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/thread/thread_system_test_base.h"

namespace net_instaweb {

namespace {

INSTANTIATE_TYPED_TEST_SUITE_P(PthreadThread, ThreadSystemTestTemplate,
                               PthreadThreadSystem);

// Notes the signals a new thread blocks in the first thing it runs.
class MaskNotingThreadSystem : public PthreadThreadSystem {
 public:
  sigset_t mask;

 protected:
  void BeforeThreadRunHook() override {
    pthread_sigmask(SIG_BLOCK, nullptr, &mask);
  }
};

class IdleThread : public ThreadSystem::Thread {
 public:
  explicit IdleThread(ThreadSystem* threads)
      : Thread(threads, "idle", ThreadSystem::kJoinable) {}
  void Run() override {}
};

TEST(PthreadThreadSignalTest, AThreadBlocksTheServersSignalsFromTheStart) {
  sigset_t none;
  sigemptyset(&none);
  sigset_t saved;
  ASSERT_EQ(0, pthread_sigmask(SIG_SETMASK, &none, &saved));
  MaskNotingThreadSystem threads;
  sigemptyset(&threads.mask);
  IdleThread thread(&threads);
  const bool started = thread.Start();
  sigset_t after;
  pthread_sigmask(SIG_SETMASK, &saved, &after);
  ASSERT_TRUE(started);
  thread.Join();
  for (int number : {SIGTERM, SIGHUP, SIGINT, SIGUSR1, SIGWINCH}) {
    EXPECT_EQ(1, sigismember(&threads.mask, number)) << number;
    EXPECT_EQ(0, sigismember(&after, number)) << number;
  }
  EXPECT_EQ(0, sigismember(&threads.mask, SIGSEGV));
}

}  // namespace

}  // namespace net_instaweb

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

#include "pagespeed/kernel/base/scoped_signal_block.h"

#ifndef _WIN32

#include <pthread.h>

#include <csignal>
#include <stdexcept>
#include <thread>

#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

const int kServerSignals[] = {SIGTERM, SIGHUP, SIGINT, SIGUSR1, SIGWINCH};
const int kCrashSignals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

volatile sig_atomic_t handled = 0;
void Handle(int) { handled = handled + 1; }

sigset_t Mask() {
  sigset_t mask;
  pthread_sigmask(SIG_BLOCK, nullptr, &mask);
  return mask;
}

// Runs with only SIGUSR2 blocked.
class ScopedSignalBlockTest : public testing::Test {
 protected:
  void SetUp() override {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR2);
    ASSERT_EQ(0, pthread_sigmask(SIG_SETMASK, &mask, &saved_));
  }
  void TearDown() override { pthread_sigmask(SIG_SETMASK, &saved_, nullptr); }

  void ExpectAsBefore() {
    const sigset_t mask = Mask();
    for (int number : kServerSignals) {
      EXPECT_EQ(0, sigismember(&mask, number)) << number;
    }
    EXPECT_EQ(1, sigismember(&mask, SIGUSR2));
  }

  sigset_t saved_;
};

TEST_F(ScopedSignalBlockTest, AThreadStartedInTheScopeTakesOnlyCrashSignals) {
  sigset_t mask;
  std::thread thread;
  {
    ScopedSignalBlock no_signals;
    thread = std::thread([&mask] { mask = Mask(); });
  }
  thread.join();
  for (int number : kServerSignals) {
    EXPECT_EQ(1, sigismember(&mask, number)) << number;
  }
  for (int number : kCrashSignals) {
    EXPECT_EQ(0, sigismember(&mask, number)) << number;
  }
  ExpectAsBefore();
}

TEST_F(ScopedSignalBlockTest, RestoresTheMaskOnEveryWayOut) {
  [] {
    ScopedSignalBlock no_signals;
    return;
  }();
  ExpectAsBefore();
  try {
    ScopedSignalBlock no_signals;
    throw std::runtime_error("no thread");
  } catch (const std::exception&) {
    ExpectAsBefore();
  }
  {
    ScopedSignalBlock outer;
    {
      ScopedSignalBlock inner;
    }
    const sigset_t mask = Mask();
    EXPECT_EQ(1, sigismember(&mask, SIGTERM));
  }
  ExpectAsBefore();
}

TEST_F(ScopedSignalBlockTest, ASignalInTheScopeIsHandledAfterIt) {
  struct sigaction action = {};
  action.sa_handler = Handle;
  struct sigaction before;
  ASSERT_EQ(0, sigaction(SIGTERM, &action, &before));
  handled = 0;
  {
    ScopedSignalBlock no_signals;
    raise(SIGTERM);
    EXPECT_EQ(0, handled);
  }
  EXPECT_EQ(1, handled);
  sigaction(SIGTERM, &before, nullptr);
}

}  // namespace
}  // namespace net_instaweb

#endif  // _WIN32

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

// Optimization thread-count resolution, at the factory level.
//
// optimization_thread_policy_test.cc pins the arithmetic.  This file pins how
// the factory feeds that arithmetic and how it reconciles the result with the
// operator's configuration:
//
//   * the process-concurrency divisor defaults to "unknown", and a port that
//     leaves it there gets one thread per pool -- never a larger guess;
//   * an explicitly configured count wins over the computed one in *both*
//     orderings of "detect" and "read the configuration" (ThreadCountsKnown-
//     AtInit() true, as on nginx/IIS/Envoy, and false, as on Apache, where the
//     MPM cannot be queried until post-config);
//   * `auto` and its alias `0` mean "apply the policy", also in both
//     orderings;
//   * a negative count is rejected at parse time, naming the directive.
//
// The deployment shapes below are the consequences table driven through the
// factory rather than the formula, so a change to either layer fails here.

#include "pagespeed/system/system_rewrite_driver_factory.h"

#include <algorithm>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "net/instaweb/rewriter/public/process_context.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/abstract_shared_mem.h"
#include "pagespeed/kernel/base/circular_buffer.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/split_statistics.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/cyclone_cache.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/optimization_thread_policy.h"
#include "pagespeed/system/system_cache_path.h"
#include "pagespeed/system/system_caches.h"
#include "pagespeed/system/system_rewrite_options.h"
#include "pagespeed/system/system_server_context.h"
#include "pagespeed/system/system_thread_system.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"

namespace net_instaweb {
namespace {

// Windows has no default shared memory: a port brings its own, and the IIS
// port brings this one.
AbstractSharedMem* NewSharedMem(ThreadSystem* thread_system) {
#ifdef _WIN32
  return new InProcessSharedMem(thread_system);
#else
  return nullptr;  // The default of SystemRewriteDriverFactory.
#endif
}

// A SystemRewriteDriverFactory with just enough implemented to construct, so
// thread-count resolution can be exercised without a real server.  The
// deployment shape -- process concurrency, threading model, and whether the
// answers are available at Init() -- are test knobs.
class ThreadCountTestFactory : public SystemRewriteDriverFactory {
 public:
  ThreadCountTestFactory(const ProcessContext& process_context,
                         SystemThreadSystem* thread_system)
      : SystemRewriteDriverFactory(process_context, thread_system,
                                   NewSharedMem(thread_system),
                                   "localhost", 80),
        threaded_(false),
        known_at_init_(true),
        concurrent_processes_(kUnknownProcessConcurrency),
        override_divisor_(false) {}

  // Test knobs.
  void set_threaded(bool x) { threaded_ = x; }
  void set_known_at_init(bool x) { known_at_init_ = x; }
  void set_concurrent_processes(int x) {
    concurrent_processes_ = x;
    override_divisor_ = true;
  }

  bool IsServerThreaded() override { return threaded_; }
  bool ThreadCountsKnownAtInit() override { return known_at_init_; }
  int ConcurrentProcessCount() override {
    // Without set_concurrent_processes() this falls through to the base
    // class, which is what a port that has not implemented the divisor gets.
    return override_divisor_
               ? concurrent_processes_
               : SystemRewriteDriverFactory::ConcurrentProcessCount();
  }

  using SystemRewriteDriverFactory::thread_counts_finalized;

  // Unused, but pure virtual.
  UrlAsyncFetcher* DefaultAsyncUrlFetcher() override { return nullptr; }
  UrlAsyncFetcher* AllocateFetcher(SystemRewriteOptions* config) override {
    return nullptr;
  }
  MessageHandler* DefaultHtmlParseMessageHandler() override {
    return new GoogleMessageHandler;
  }
  MessageHandler* DefaultMessageHandler() override {
    return new GoogleMessageHandler;
  }
  ServerContext* NewDecodingServerContext() override { return nullptr; }
  void NonStaticInitStats(Statistics* statistics) override {
    InitStats(statistics);
  }

 private:
  bool threaded_;
  bool known_at_init_;
  int concurrent_processes_;
  bool override_divisor_;
};

class SystemThreadCountTest : public testing::Test {
 protected:
  void SetUp() override {
    RewriteOptions::Initialize();
    process_context_ = std::make_unique<ProcessContext>();
    // The factory takes ownership of the thread system.
    factory_ = std::make_unique<ThreadCountTestFactory>(*process_context_,
                                                        new SystemThreadSystem);
  }

  void TearDown() override {
    if (inited_) {
      // SystemCaches, created by Init(), DCHECKs that it was shut down.
      factory_->ShutDown();
    }
    factory_.reset();
    process_context_.reset();
    RewriteOptions::Terminate();
  }

  void Init() {
    factory_->Init();
    // RewriteDriverFactory::ShutDown() reads timer_ directly rather than
    // through the lazy timer() accessor, so a factory that never touched the
    // timer crashes on shutdown.  Real servers always have by then; force it
    // here so TearDown() is safe.
    factory_->timer();
    inited_ = true;
  }

  // Applies a process-scope directive the way a config file would.
  void SetDirective(const char* name, const char* value) {
    GoogleString msg;
    NullMessageHandler handler;
    EXPECT_EQ(RewriteOptions::kOptionOk,
              factory_->ParseAndSetOption1(name, value,
                                           true /* process_scope */, &msg,
                                           &handler))
        << name << " " << value << ": " << msg;
  }

  // Applies a directive that is expected to be rejected, returning the
  // operator-facing message.
  GoogleString SetInvalidDirective(const char* name, const char* value) {
    GoogleString msg;
    NullMessageHandler handler;
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
              factory_->ParseAndSetOption1(name, value,
                                           true /* process_scope */, &msg,
                                           &handler))
        << name << " " << value << " was accepted";
    return msg;
  }

  // The shapes below are stated in effective cores, which the factory reads
  // from the machine.  Rather than pretend to control that, compute what the
  // policy says for the real host and compare the factory against it; the
  // per-shape numbers themselves are pinned in
  // optimization_thread_policy_test.cc.
  OptimizationThreadCounts Expected(int concurrent_processes) {
    return ComputeOptimizationThreadCounts(
        factory_->cpu_budget().effective_cores, concurrent_processes);
  }

  std::unique_ptr<ProcessContext> process_context_;
  std::unique_ptr<ThreadCountTestFactory> factory_;
  bool inited_ = false;
};

// ---------------------------------------------------------------------------
// The divisor defaults to "unknown", and unknown means one thread per pool.
// ---------------------------------------------------------------------------

// The default the base class ships.  Every port that has not implemented the
// divisor yet lands here, and lands on 1 + 1 -- deliberately, because
// oversubscribing a machine silently is the failure mode the policy exists to
// end.
TEST_F(SystemThreadCountTest, UnknownDivisorResolvesToOneOfEach) {
  Init();

  EXPECT_TRUE(factory_->thread_counts_finalized());
  EXPECT_EQ(kUnknownProcessConcurrency, factory_->concurrent_process_count());
  EXPECT_EQ(1, factory_->num_rewrite_threads());
  EXPECT_EQ(1, factory_->num_expensive_rewrite_threads());
}

// A threaded server with an unknown divisor is still 1 + 1: under this policy
// the threading model is not an input to the count, only to the log line.
TEST_F(SystemThreadCountTest, ThreadingModelDoesNotChangeTheCount) {
  factory_->set_threaded(true);
  Init();

  EXPECT_EQ(1, factory_->num_rewrite_threads());
  EXPECT_EQ(1, factory_->num_expensive_rewrite_threads());
}

// The CPU budget is read from the machine, never fabricated, and never zero.
TEST_F(SystemThreadCountTest, CpuBudgetIsPopulatedAtFinalization) {
  factory_->set_concurrent_processes(1);
  Init();

  EXPECT_GE(factory_->cpu_budget().effective_cores, 1);
  EXPECT_EQ(1, factory_->concurrent_process_count());
}

// ---------------------------------------------------------------------------
// The deployment shapes, driven through the factory.
// ---------------------------------------------------------------------------

TEST_F(SystemThreadCountTest, SingleProcessGetsTheWholeShare) {
  factory_->set_concurrent_processes(1);
  Init();

  OptimizationThreadCounts expected = Expected(1);
  EXPECT_EQ(expected.rewrite, factory_->num_rewrite_threads());
  EXPECT_EQ(expected.expensive, factory_->num_expensive_rewrite_threads());
  // The expensive pool is never larger than the rewrite pool: heavy image
  // compute must not starve the rest.
  EXPECT_LE(factory_->num_expensive_rewrite_threads(),
            factory_->num_rewrite_threads());
}

// Heavily forked servers: the per-process floor is what they get, on any
// machine this test could run on.
TEST_F(SystemThreadCountTest, HeavilyForkedServerFallsToTheFloor) {
  factory_->set_concurrent_processes(1024);
  Init();

  EXPECT_EQ(1, factory_->num_rewrite_threads());
  EXPECT_EQ(1, factory_->num_expensive_rewrite_threads());
}

// Doubling the process count can only lower the per-process budget.  This is
// the property that bounds the aggregate, expressed without depending on the
// test machine's core count.
TEST_F(SystemThreadCountTest, MoreProcessesNeverMeansMoreThreadsEach) {
  factory_->set_concurrent_processes(1);
  Init();
  const int one_process = factory_->num_rewrite_threads();

  EXPECT_LE(Expected(2).rewrite, one_process);
  EXPECT_LE(Expected(8).rewrite, Expected(2).rewrite);
}

// ---------------------------------------------------------------------------
// ThreadCountsKnownAtInit() == true: IIS and Envoy.  Resolution runs
// from Init(), before the configuration is read, so a directive arrives after
// the counts were already resolved.
// ---------------------------------------------------------------------------

TEST_F(SystemThreadCountTest, ExplicitCountsWinWhenSetAfterResolution) {
  factory_->set_concurrent_processes(1);
  Init();
  SetDirective("NumRewriteThreads", "7");
  SetDirective("NumExpensiveRewriteThreads", "3");

  EXPECT_EQ(7, factory_->num_rewrite_threads());
  EXPECT_EQ(3, factory_->num_expensive_rewrite_threads());
}

// `0` is documented as auto-detect; before this change, set after
// resolution it stuck as a literal 0 and produced a pool that accepts work and
// never runs it.  It must resolve to the policy's answer in this ordering too.
TEST_F(SystemThreadCountTest, ZeroMeansAutoWhenSetAfterResolution) {
  factory_->set_concurrent_processes(1);
  Init();
  OptimizationThreadCounts expected = Expected(1);
  SetDirective("NumRewriteThreads", "0");
  SetDirective("NumExpensiveRewriteThreads", "0");

  EXPECT_EQ(expected.rewrite, factory_->num_rewrite_threads());
  EXPECT_EQ(expected.expensive, factory_->num_expensive_rewrite_threads());
}

TEST_F(SystemThreadCountTest, AutoLiteralMeansAutoWhenSetAfterResolution) {
  factory_->set_concurrent_processes(1);
  Init();
  OptimizationThreadCounts expected = Expected(1);
  SetDirective("NumRewriteThreads", "auto");
  SetDirective("NumExpensiveRewriteThreads", "AUTO");

  EXPECT_EQ(expected.rewrite, factory_->num_rewrite_threads());
  EXPECT_EQ(expected.expensive, factory_->num_expensive_rewrite_threads());
}

// Setting a count and then putting it back to auto returns the computed
// value, rather than leaving the explicit one latched.
TEST_F(SystemThreadCountTest, ExplicitThenAutoReturnsToThePolicy) {
  factory_->set_concurrent_processes(1);
  Init();
  OptimizationThreadCounts expected = Expected(1);
  SetDirective("NumRewriteThreads", "9");
  EXPECT_EQ(9, factory_->num_rewrite_threads());
  SetDirective("NumRewriteThreads", "auto");

  EXPECT_EQ(expected.rewrite, factory_->num_rewrite_threads());
}

// ---------------------------------------------------------------------------
// ThreadCountsKnownAtInit() == false: Apache and nginx.  Init() leaves the
// counts unresolved, the configuration is read, and FinalizeThreadCounts() runs
// from post-config (Apache) or ps_init_module (nginx) -- so a directive
// arrives *before* resolution.
// ---------------------------------------------------------------------------

TEST_F(SystemThreadCountTest, DeferredInitLeavesCountsUnresolved) {
  factory_->set_known_at_init(false);
  factory_->set_concurrent_processes(2);
  Init();

  EXPECT_FALSE(factory_->thread_counts_finalized());

  factory_->FinalizeThreadCounts();
  EXPECT_TRUE(factory_->thread_counts_finalized());
  OptimizationThreadCounts expected = Expected(2);
  EXPECT_EQ(expected.rewrite, factory_->num_rewrite_threads());
  EXPECT_EQ(expected.expensive, factory_->num_expensive_rewrite_threads());
}

TEST_F(SystemThreadCountTest, ExplicitCountsWinWhenSetBeforeResolution) {
  factory_->set_known_at_init(false);
  factory_->set_concurrent_processes(1);
  Init();
  SetDirective("NumRewriteThreads", "7");
  SetDirective("NumExpensiveRewriteThreads", "3");
  factory_->FinalizeThreadCounts();

  EXPECT_EQ(7, factory_->num_rewrite_threads());
  EXPECT_EQ(3, factory_->num_expensive_rewrite_threads());
}

// One directive set, the other left to the policy.
TEST_F(SystemThreadCountTest, PartiallyExplicitCountsMixWithThePolicy) {
  factory_->set_known_at_init(false);
  factory_->set_concurrent_processes(1);
  Init();
  SetDirective("NumRewriteThreads", "6");
  factory_->FinalizeThreadCounts();

  OptimizationThreadCounts expected = Expected(1);
  EXPECT_EQ(6, factory_->num_rewrite_threads());
  EXPECT_EQ(expected.expensive, factory_->num_expensive_rewrite_threads());
}

TEST_F(SystemThreadCountTest, ZeroMeansAutoWhenSetBeforeResolution) {
  factory_->set_known_at_init(false);
  factory_->set_concurrent_processes(1);
  Init();
  SetDirective("NumRewriteThreads", "0");
  SetDirective("NumExpensiveRewriteThreads", "auto");
  factory_->FinalizeThreadCounts();

  OptimizationThreadCounts expected = Expected(1);
  EXPECT_EQ(expected.rewrite, factory_->num_rewrite_threads());
  EXPECT_EQ(expected.expensive, factory_->num_expensive_rewrite_threads());
}

// ---------------------------------------------------------------------------
// Negative counts are rejected at parse time.
// ---------------------------------------------------------------------------

// A negative count used to convert to size_t as SIZE_MAX on its way to the
// worker pool -- unbounded thread creation, ending in a CHECK failure at child
// init in the rate controller.  It must not reach the pool at all, and the
// message must name the directive so the operator can find the line.
TEST_F(SystemThreadCountTest, NegativeRewriteThreadsIsRejected) {
  Init();
  GoogleString msg = SetInvalidDirective("NumRewriteThreads", "-1");
  EXPECT_TRUE(msg.find("NumRewriteThreads") != GoogleString::npos) << msg;

  // The rejected value never lands.
  EXPECT_EQ(1, factory_->num_rewrite_threads());
}

TEST_F(SystemThreadCountTest, NegativeExpensiveRewriteThreadsIsRejected) {
  Init();
  GoogleString msg =
      SetInvalidDirective("NumExpensiveRewriteThreads", "-1000000");
  EXPECT_TRUE(msg.find("NumExpensiveRewriteThreads") != GoogleString::npos)
      << msg;

  EXPECT_EQ(1, factory_->num_expensive_rewrite_threads());
}

TEST_F(SystemThreadCountTest, NonNumericThreadCountIsRejected) {
  Init();
  GoogleString msg = SetInvalidDirective("NumRewriteThreads", "many");
  EXPECT_TRUE(msg.find("NumRewriteThreads") != GoogleString::npos) << msg;
}

// ---------------------------------------------------------------------------
// An explicit count is an override, but not an unbounded one.
// ---------------------------------------------------------------------------

// A mistyped count -- an extra digit, a value meant for a byte size -- used to
// reach QueuedWorkerPool verbatim, which is precisely the silent
// oversubscription the policy exists to end.  It is clamped, and the operator
// is told, rather than rejected: an override that is merely too large is still
// an override.
TEST_F(SystemThreadCountTest, AbsurdlyLargeThreadCountIsClamped) {
  Init();
  SetDirective("NumRewriteThreads", "2000000000");
  EXPECT_EQ(kMaxOptimizationThreadsPerPool, factory_->num_rewrite_threads());

  SetDirective("NumExpensiveRewriteThreads", "2000000000");
  EXPECT_EQ(kMaxOptimizationThreadsPerPool,
            factory_->num_expensive_rewrite_threads());
}

TEST_F(SystemThreadCountTest, LargeButPlausibleThreadCountIsKept) {
  Init();
  SetDirective("NumRewriteThreads", "64");
  EXPECT_EQ(64, factory_->num_rewrite_threads());
}

// kAutoThreadCount must be usable as a value, not only as a compile-time
// literal: passing it to EXPECT_EQ (or to std::max) is an ODR use, which a
// `static const int` with no out-of-class definition fails to link.
TEST_F(SystemThreadCountTest, AutoThreadCountConstantIsLinkable) {
  Init();  // The fixture's teardown assumes a factory that was initialized.
  EXPECT_EQ(0, SystemRewriteDriverFactory::kAutoThreadCount);
  EXPECT_EQ(SystemRewriteDriverFactory::kAutoThreadCount,
            std::max(SystemRewriteDriverFactory::kAutoThreadCount, 0));
}

// MessageBufferSize is handed straight to the shared-memory circular buffer,
// so a negative value or one past CircularBuffer::kMaxCapacity must be
// rejected at parse time as a visible configuration error, not silently
// carried into a segment that can never be initialized.
TEST_F(SystemThreadCountTest, MessageBufferSizeOutOfRangeIsRejected) {
  Init();
  GoogleString msg = SetInvalidDirective("MessageBufferSize", "-1");
  EXPECT_TRUE(msg.find("MessageBufferSize") != GoogleString::npos) << msg;
  EXPECT_EQ(0, factory_->message_buffer_size());

  msg = SetInvalidDirective("MessageBufferSize",
                            StrCat(CircularBuffer::kMaxCapacity + 1).c_str());
  EXPECT_TRUE(msg.find("MessageBufferSize") != GoogleString::npos) << msg;
  EXPECT_EQ(0, factory_->message_buffer_size());
}

TEST_F(SystemThreadCountTest, MessageBufferSizeInRangeIsAccepted) {
  Init();
  SetDirective("MessageBufferSize", "0");  // Disables the message buffer.
  EXPECT_EQ(0, factory_->message_buffer_size());

  SetDirective("MessageBufferSize",
               StrCat(CircularBuffer::kMaxCapacity).c_str());
  EXPECT_EQ(CircularBuffer::kMaxCapacity, factory_->message_buffer_size());

  SetDirective("MessageBufferSize", "10000");
  EXPECT_EQ(10000, factory_->message_buffer_size());
}

// With per-virtual-host statistics the statistics page reads a split view.
// The disk cache is shared by every virtual host and increments the global
// object only, so the split view has to read those counters from there.
TEST(SystemCachesSharedStats, DiskCacheCountersVisibleInPerHostView) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats global(threads.get());
  SimpleStats* local = new SimpleStats(threads.get());  // owned by split
  SystemCaches::InitStats(&global);
  SystemCaches::InitStats(local);
  SplitStatistics split(threads.get(), local, &global);
  SystemCaches::MarkSharedStats(&split);
  SystemCaches::InitStats(&split);

  const GoogleString file_hits = StrCat(SystemCachePath::kFileCache, "_hits");
  const GoogleString small_hits =
      StrCat(SystemCachePath::kFileCacheSmall, "_hits");
  global.GetVariable(CycloneCache::kHits)->Add(7);
  global.GetVariable(CycloneCache::kBytesRead)->Add(4096);
  global.GetVariable(file_hits)->Add(5);
  global.GetVariable(small_hits)->Add(2);

  EXPECT_EQ(7, split.GetVariable(CycloneCache::kHits)->Get());
  EXPECT_EQ(4096, split.GetVariable(CycloneCache::kBytesRead)->Get());
  EXPECT_EQ(5, split.GetVariable(file_hits)->Get());
  EXPECT_EQ(2, split.GetVariable(small_hits)->Get());
}

// ---------------------------------------------------------------------------
// The WebBotAuth* notice: on a port whose factory does not act on the
// options, PostConfig logs one notice per configuration load when any server
// sets one of them, and none otherwise.
// ---------------------------------------------------------------------------

class WebBotAuthNoticeFactory : public ThreadCountTestFactory {
 public:
  WebBotAuthNoticeFactory(const ProcessContext& process_context,
                          SystemThreadSystem* thread_system)
      : ThreadCountTestFactory(process_context, thread_system) {
    // NewRewriteOptions() is overridden: rebuild the defaults with it.
    InitializeDefaultOptions();
  }

  using SystemRewriteDriverFactory::ServerContextsInCreationOrder;
  void AddServerContext(SystemServerContext* server_context) {
    uninitialized_server_contexts_.insert(server_context);
  }
  void ClearServerContexts() { uninitialized_server_contexts_.clear(); }

  void set_supports_web_bot_auth(bool x) { supports_web_bot_auth_ = x; }
  bool SupportsWebBotAuth() const override { return supports_web_bot_auth_; }

  // SystemServerContext needs SystemRewriteOptions as its global options.
  RewriteOptions* NewRewriteOptions() override {
    return new SystemRewriteOptions(thread_system());
  }

  MessageHandler* DefaultMessageHandler() override {
    recorder_ = new MockMessageHandler(thread_system()->NewMutex());
    recorder_->set_quiet();
    return recorder_;
  }

  // As a port does with every context it makes.
  void AddUninitialized(SystemServerContext* context) {
    uninitialized_server_contexts_.insert(context);
  }

  // Everything logged so far.
  GoogleString Log() {
    GoogleString text;
    StringWriter writer(&text);
    recorder_->Dump(&writer);
    return text;
  }

  // The warnings logged so far.
  int Warnings() {
    message_handler();  // Creates recorder_ on first use.
    return recorder_->MessagesOfType(kWarning);
  }

 private:
  bool supports_web_bot_auth_ = false;
  MockMessageHandler* recorder_ = nullptr;  // Owned by the factory.
};

class SystemWebBotAuthNoticeTest : public testing::Test {
 protected:
  void SetUp() override {
    SystemRewriteOptions::Initialize();
    process_context_ = std::make_unique<ProcessContext>();
    factory_ = std::make_unique<WebBotAuthNoticeFactory>(
        *process_context_, new SystemThreadSystem);
    for (const char* host : {"a.example.com", "b.example.com"}) {
      contexts_.push_back(
          std::make_unique<SystemServerContext>(factory_.get(), host, 80));
      SystemRewriteOptions* options =
          contexts_.back()->global_system_rewrite_options();
      // Nothing else in PostConfig: no cache path check, no shared-memory
      // statistics.
      options->set_enabled(RewriteOptions::kEnabledOff);
      options->set_statistics_enabled(false);
    }
  }

  void TearDown() override {
    contexts_.clear();
    factory_.reset();
    process_context_.reset();
    SystemRewriteOptions::Terminate();
  }

  void Set(int index, const char* name, const char* value) {
    GoogleString msg;
    NullMessageHandler handler;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              contexts_[index]
                  ->global_system_rewrite_options()
                  ->ParseAndSetOptionFromName1(name, value, &msg, &handler))
        << name << ": " << msg;
  }

  // One configuration load.
  void PostConfig() {
    std::vector<SystemServerContext*> contexts;
    for (const auto& context : contexts_) {
      contexts.push_back(context.get());
    }
    GoogleString error_message;
    int error_index = -1;
    Statistics* global_statistics = nullptr;
    factory_->PostConfig(contexts, &error_message, &error_index,
                         &global_statistics);
    ASSERT_EQ(-1, error_index) << error_message;
  }

  std::unique_ptr<ProcessContext> process_context_;
  std::unique_ptr<WebBotAuthNoticeFactory> factory_;
  std::vector<std::unique_ptr<SystemServerContext>> contexts_;
};

class SystemFlushFileNoticeTest : public SystemWebBotAuthNoticeTest {
 protected:
  void SetUp() override {
    SystemWebBotAuthNoticeTest::SetUp();
    for (int i : {0, 1}) {
      Set(i, "FileCachePath", "/cache");
      Set(i, "EnableCachePurge", "on");
    }
  }
};

TEST_F(SystemFlushFileNoticeTest, AFlushFileOfItsOwnIsNoNews) {
  Set(0, "BlockPurges", "all");
  PostConfig();
  EXPECT_EQ(0, factory_->Warnings());
}

// The name that is already in use for the purge record: an existing
// configuration starts, with one line.
TEST_F(SystemFlushFileNoticeTest, ANameInUseIsSaidOnce) {
  Set(0, "CacheFlushFilename", "cache.flush");
  Set(1, "CacheFlushFilename", "/cache//cache.flush");
  Set(1, "BlockPurges", "none");
  PostConfig();
  EXPECT_EQ(1, factory_->Warnings());
}

// Blocked purges do not keep the server from starting either, and stay
// blocked: the one line says what is left to empty the cache with.
TEST_F(SystemFlushFileNoticeTest, ANameInUseAndBlockedPurgesStart) {
  const char kSomePurges[] = "only a purge that BlockPurges allows";
  const char kNoPurge[] = "neither this file nor a purge empties the cache";
  for (const auto& [value, rest] :
       std::vector<std::pair<const char*, const char*>>{
           {"method", kSomePurges},
           {"console", kSomePurges},
           {"api", kSomePurges},
           {"whole", kNoPurge},
           {"method,console", kNoPurge},
           {"all", kNoPurge}}) {
    SCOPED_TRACE(value);
    Set(0, "CacheFlushFilename", "cache.flush");
    Set(1, "CacheFlushFilename", "cache.flush");
    Set(1, "BlockPurges", value);
    const int before = factory_->Warnings();
    const size_t logged = before == 0 ? 0 : factory_->Log().size();
    PostConfig();
    EXPECT_EQ(before + 1, factory_->Warnings());
    EXPECT_THAT(
        factory_->Log().substr(logged),
        ::testing::AllOf(
            ::testing::HasSubstr("Touching /cache/cache.flush does not"),
            ::testing::HasSubstr("remove the CacheFlushFilename line, reload"),
            ::testing::HasSubstr("then touch the file"),
            ::testing::HasSubstr(rest)));
    EXPECT_NE(0, contexts_[1]
                     ->global_system_rewrite_options()
                     ->block_purges()
                     .mask);
  }
}

// The record of another site in the same directory counts as well.
TEST_F(SystemFlushFileNoticeTest, AnotherSitesRecordIsNoFlushFile) {
  Set(1, "CacheFlushFilename", "cache.flush");
  Set(0, "BlockPurges", "whole");
  PostConfig();
  EXPECT_EQ(1, factory_->Warnings());
}

TEST_F(SystemFlushFileNoticeTest, WithoutPurgingTheNameIsTheFlushFile) {
  for (int i : {0, 1}) {
    Set(i, "EnableCachePurge", "off");
    Set(i, "CacheFlushFilename", "cache.flush");
    Set(i, "BlockPurges", "all");
  }
  PostConfig();
  EXPECT_EQ(0, factory_->Warnings());
}

TEST_F(SystemWebBotAuthNoticeTest, NoOptionSetLogsNothing) {
  PostConfig();
  EXPECT_EQ(0, factory_->Warnings());
}

// Two servers set options: still one notice for the load, and one more for
// the next load.
TEST_F(SystemWebBotAuthNoticeTest, OncePerConfigurationLoad) {
  Set(0, "WebBotAuth", "on");
  Set(1, "WebBotAuthKeyDirectoryFile", "/etc/pagespeed/keys.json");
  PostConfig();
  EXPECT_EQ(1, factory_->Warnings());
  PostConfig();
  EXPECT_EQ(2, factory_->Warnings());
}

// Any of the options, set to any value (here its default), counts as set.
TEST_F(SystemWebBotAuthNoticeTest, AnyOptionSetToAnyValue) {
  Set(1, "WebBotAuthTelemetry", "off");
  PostConfig();
  EXPECT_EQ(1, factory_->Warnings());
}

// A port that acts on the options (nginx) logs no notice.
TEST_F(SystemWebBotAuthNoticeTest, NoNoticeWhereTheOptionsAreSupported) {
  factory_->set_supports_web_bot_auth(true);
  Set(0, "WebBotAuth", "on");
  PostConfig();
  EXPECT_EQ(0, factory_->Warnings());
}

// The factory registers its servers with the caches in the order they were
// created, not in the order of their addresses.
TEST_F(SystemWebBotAuthNoticeTest, ServerContextsAreInCreationOrder) {
  struct Storage {
    alignas(SystemServerContext) unsigned char slots[2][sizeof(
        SystemServerContext)];
  };
  auto storage = std::make_unique<Storage>();
  // The one created first has the higher address.
  SystemServerContext* first = new (storage->slots[1])
      SystemServerContext(factory_.get(), "first.example.com", 80);
  SystemServerContext* second = new (storage->slots[0])
      SystemServerContext(factory_.get(), "second.example.com", 80);
  factory_->AddServerContext(first);
  factory_->AddServerContext(second);
  EXPECT_EQ((std::vector<SystemServerContext*>{first, second}),
            factory_->ServerContextsInCreationOrder());
  factory_->ClearServerContexts();
  second->~SystemServerContext();
  first->~SystemServerContext();
}

// ---------------------------------------------------------------------------
// The shared statistics PostConfig() creates, with statistics per host.
// ---------------------------------------------------------------------------

class SystemSharedStatisticsTest : public SystemWebBotAuthNoticeTest {
 protected:
  void SetUp() override {
    SystemWebBotAuthNoticeTest::SetUp();
    log_dir_ = StrCat(
        GTestTempDir(), "/shared_statistics_",
        testing::UnitTest::GetInstance()->current_test_info()->name());
    factory_->file_system()->MakeDir(log_dir_.c_str(), &null_handler_);
    for (const auto& context : contexts_) {
      SystemRewriteOptions* options = context->global_system_rewrite_options();
      options->set_statistics_enabled(true);
      options->set_statistics_logging_enabled(true);
      options->set_log_dir(log_dir_);
    }
    factory_->Init();
  }

  void TearDown() override {
    factory_->ShutDown();
    SystemWebBotAuthNoticeTest::TearDown();
  }

  // One configuration load; returns the statistics of the whole server.
  Statistics* Load() {
    std::vector<SystemServerContext*> contexts;
    for (const auto& context : contexts_) {
      contexts.push_back(context.get());
    }
    GoogleString error_message;
    int error_index = -1;
    Statistics* global_statistics = nullptr;
    factory_->PostConfig(contexts, &error_message, &error_index,
                         &global_statistics);
    EXPECT_EQ(-1, error_index) << error_message;
    return global_statistics;
  }

  NullMessageHandler null_handler_;
  GoogleString log_dir_;
};

// The console draws a host's graphs from its log, next to the host's
// statistics page: both must show the same value of the shared disk cache.
TEST_F(SystemSharedStatisticsTest, TheLogOfAHostHasTheValuesOfItsPage) {
  const GoogleString log_file =
      SystemRewriteDriverFactory::StatisticsLogFileName(
          log_dir_, contexts_[0]->hostname_identifier());
  factory_->file_system()->RemoveFile(log_file.c_str(), &null_handler_);
  Statistics* whole_server = Load();
  ASSERT_NE(nullptr, whole_server);
  Statistics* host = contexts_[0]->per_host_statistics();
  ASSERT_NE(nullptr, host);

  const GoogleString file_hits = StrCat(SystemCachePath::kFileCache, "_hits");
  whole_server->GetVariable(file_hits)->Add(5);
  whole_server->GetVariable("num_flushes")->Add(3);
  host->GetVariable("num_flushes")->Add(1);
  host->UpdateConsoleLogIfRequired();

  GoogleString log;
  ASSERT_TRUE(factory_->file_system()->ReadFile(log_file.c_str(), &log,
                                                &null_handler_));
  EXPECT_NE(GoogleString::npos, log.find(StrCat(file_hits, ": 5\n"))) << log;
  EXPECT_NE(GoogleString::npos, log.find("num_flushes: 1\n")) << log;
}

// Without a word from the port the server started with these statistics.
TEST_F(SystemSharedStatisticsTest, ServerStartDefaultsToTheStatisticsStart) {
  Statistics* whole_server = Load();
  const int64 start_ms = whole_server->LookupValue("process_start_ms");
  EXPECT_LT(0, start_ms);
  EXPECT_EQ(start_ms, whole_server->LookupValue("server_start_ms"));
  EXPECT_EQ(0, whole_server->LookupValue("server_reload_generation"));
  EXPECT_EQ(0, whole_server->LookupValue("child_start_count"));
}

// A reload starts the statistics over; the start of the server stays, in the
// statistics of the whole server and of each host.
TEST_F(SystemSharedStatisticsTest, AReloadKeepsTheServerStart) {
  factory_->set_server_lifetime(1234, 2);
  Statistics* whole_server = Load();
  for (Statistics* statistics :
       {whole_server, contexts_[0]->per_host_statistics(),
        contexts_[1]->per_host_statistics()}) {
    EXPECT_EQ(1234, statistics->LookupValue("server_start_ms"));
    EXPECT_EQ(2, statistics->LookupValue("server_reload_generation"));
    EXPECT_LT(1234, statistics->LookupValue("process_start_ms"));
  }
}

TEST_F(SystemSharedStatisticsTest, AProcessThatServesNothingIsNotCounted) {
  Statistics* whole_server = Load();
  factory_->RootInit();
  factory_->set_is_serving_process(false);
  factory_->ChildInit();
  EXPECT_EQ(0, whole_server->LookupValue("child_start_count"));
}

TEST_F(SystemSharedStatisticsTest, UnpluggedHostsAreKnownAfterTheFork) {
  contexts_[1]->global_options()->set_enabled(
      RewriteOptions::kEnabledUnplugged);
  Load();
  factory_->RootInit();
  factory_->AddUninitialized(contexts_[1].get());
  factory_->ChildInit();
  ASSERT_EQ(1u, factory_->unplugged_server_contexts().size());
  EXPECT_EQ(contexts_[1].get(), factory_->unplugged_server_contexts()[0]);
}

TEST_F(SystemSharedStatisticsTest, AServingProcessIsCounted) {
  Statistics* whole_server = Load();
  factory_->RootInit();
  factory_->ChildInit();
  EXPECT_EQ(1, whole_server->LookupValue("child_start_count"));
  // The page of a host shows the same number, not a zero of its own.
  EXPECT_EQ(1, contexts_[0]->per_host_statistics()->LookupValue(
                   "child_start_count"));
}

// A colon is not part of a file name on Windows (iis_statistics_log_test.cc);
// elsewhere the name is the one administrators know.
TEST(StatisticsLogFileNameTest, NamesTheServer) {
  EXPECT_EQ("/logs/stats_log_global",
            SystemRewriteDriverFactory::StatisticsLogFileName("/logs",
                                                              "global"));
#ifdef _WIN32
  const char kSite[] = "/logs/stats_log_www.example.com_80";
#else
  const char kSite[] = "/logs/stats_log_www.example.com:80";
#endif
  EXPECT_EQ(kSite, SystemRewriteDriverFactory::StatisticsLogFileName(
                       "/logs", "www.example.com:80"));
}

}  // namespace
}  // namespace net_instaweb

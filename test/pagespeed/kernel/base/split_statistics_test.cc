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

#include <memory>

#include "pagespeed/kernel/base/split_statistics.h"

#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

namespace {

const char kVarA[] = "a";
const char kUpDownA[] = "aA";
const char kVarB[] = "b";
const char kVarGlobal[] = "global";
const char kHist[] = "histogram";
const char kTimedVar[] = "tv";

class SplitStatisticsTest : public testing::Test {
 public:
  SplitStatisticsTest()
      : threads_(Platform::CreateThreadSystem()),
        timer_(threads_->NewMutex(), MockTimer::kApr_5_2010_ms),
        fs_(threads_.get(), &timer_),
        global_(MakeInMemory(&global_store_)),
        local_a_(MakeInMemory(&local_a_store_)),
        split_a_(new SplitStatistics(threads_.get(), local_a_, global_.get())),
        local_b_(MakeInMemory(&local_b_store_)),
        split_b_(new SplitStatistics(threads_.get(), local_b_, global_.get())) {
    // Initialize in the documented order -- global & locals before their
    // splits. Also call Init() on the shared mem ones after that.
    InitStats(global_.get());
    global_->Init(true, &message_handler_);
    InitStats(local_a_);
    local_a_->Init(true, &message_handler_);
    InitStats(split_a_.get());
    InitStats(local_b_);
    local_b_->Init(true, &message_handler_);
    InitStats(split_b_.get());
  }

  ~SplitStatisticsTest() override {
    local_b_->GlobalCleanup(&message_handler_);
    split_b_.reset(nullptr);
    delete local_b_store_;

    local_a_->GlobalCleanup(&message_handler_);
    split_a_.reset(nullptr);
    delete local_a_store_;

    global_->GlobalCleanup(&message_handler_);
    global_.reset(nullptr);
    delete global_store_;
  }

 protected:
  void InitStats(Statistics* s) {
    s->AddVariable(kVarA);
    s->AddUpDownCounter(kUpDownA);
    s->AddVariable(kVarB);
    s->AddGlobalUpDownCounter(kVarGlobal);

    Histogram* h = s->AddHistogram(kHist);
    h->SetMinValue(1);
    h->SetMaxValue(101);
    h->SetSuggestedNumBuckets(100);

    s->AddTimedVariable(kTimedVar, "some group");
  }

  SharedMemStatistics* MakeInMemory(InProcessSharedMem** mem_runtime_out) {
    *mem_runtime_out = new InProcessSharedMem(threads_.get());
    return new SharedMemStatistics(3000, 100000,
                                   "",     // statistics logging file (ignored)
                                   false,  // no statistics logging.
                                   "in_mem", *mem_runtime_out,
                                   &message_handler_, &fs_, &timer_);
  }

  // SharedMemStatistics with console logging to `logfile` on the in-memory
  // file system. The caller GlobalCleanup()s and deletes the stats, then
  // deletes the store.
  SharedMemStatistics* MakeLoggedStats(InProcessSharedMem** store_out,
                                       const GoogleString& logfile) {
    *store_out = new InProcessSharedMem(threads_.get());
    SharedMemStatistics* stats = new SharedMemStatistics(
        3000, 100000, logfile, true, "in_mem", *store_out,
        &message_handler_, &fs_, &timer_);
    InitStats(stats);
    stats->Init(true, &message_handler_);
    return stats;
  }

  void CleanupLoggedStats(SharedMemStatistics* stats,
                          InProcessSharedMem* store) {
    stats->GlobalCleanup(&message_handler_);
    delete stats;
    delete store;
  }

  GoogleMessageHandler message_handler_;
  std::unique_ptr<ThreadSystem> threads_;
  MockTimer timer_;
  MemFileSystem fs_;

  std::unique_ptr<SharedMemStatistics> global_;
  InProcessSharedMem* global_store_;
  SharedMemStatistics* local_a_;  // owned by split_a_
  InProcessSharedMem* local_a_store_;
  std::unique_ptr<SplitStatistics> split_a_;
  SharedMemStatistics* local_b_;  // owned by split_b_
  InProcessSharedMem* local_b_store_;
  std::unique_ptr<SplitStatistics> split_b_;
};

TEST_F(SplitStatisticsTest, BasicOperation) {
  Variable* aa = split_a_->GetVariable(kVarA);
  Variable* ab = split_a_->GetVariable(kVarB);
  Variable* ba = split_b_->GetVariable(kVarA);
  Variable* bb = split_b_->GetVariable(kVarB);
  ASSERT_TRUE(aa != nullptr);
  ASSERT_TRUE(ab != nullptr);
  ASSERT_TRUE(ba != nullptr);
  ASSERT_TRUE(bb != nullptr);

  aa->Add(1);
  ab->Add(2);
  ba->Add(10);
  bb->Add(15);

  // Locals, as well as splits themselves get just what was done to them.
  EXPECT_EQ(1, local_a_->GetVariable(kVarA)->Get());
  EXPECT_EQ(1, split_a_->GetVariable(kVarA)->Get());

  EXPECT_EQ(2, local_a_->GetVariable(kVarB)->Get());
  EXPECT_EQ(2, split_a_->GetVariable(kVarB)->Get());

  EXPECT_EQ(10, local_b_->GetVariable(kVarA)->Get());
  EXPECT_EQ(10, split_b_->GetVariable(kVarA)->Get());

  EXPECT_EQ(15, local_b_->GetVariable(kVarB)->Get());
  EXPECT_EQ(15, split_b_->GetVariable(kVarB)->Get());

  // Global has aggregates
  EXPECT_EQ(11, global_->GetVariable(kVarA)->Get());
  EXPECT_EQ(17, global_->GetVariable(kVarB)->Get());
}

TEST_F(SplitStatisticsTest, TestGlobal) {
  // kVarGlobal was added via AddGlobalUpDownCounter not AddVariable,
  // so split's return global counts on Get().
  UpDownCounter* split_a_global = split_a_->GetUpDownCounter(kVarGlobal);
  UpDownCounter* split_b_global = split_b_->GetUpDownCounter(kVarGlobal);
  UpDownCounter* local_a_global = local_a_->GetUpDownCounter(kVarGlobal);
  UpDownCounter* local_b_global = local_b_->GetUpDownCounter(kVarGlobal);
  UpDownCounter* global_global = global_->GetUpDownCounter(kVarGlobal);

  split_a_global->Add(5);
  split_b_global->Add(3);
  EXPECT_EQ(8, split_a_global->Get());
  EXPECT_EQ(5, local_a_global->Get());
  EXPECT_EQ(8, split_b_global->Get());
  EXPECT_EQ(3, local_b_global->Get());
  EXPECT_EQ(8, global_global->Get());
}

TEST_F(SplitStatisticsTest, GetName) {
  EXPECT_STREQ("a", split_a_->GetVariable(kVarA)->GetName());
  EXPECT_STREQ("b", split_a_->GetVariable(kVarB)->GetName());
  EXPECT_STREQ("a", split_b_->GetVariable(kVarA)->GetName());
  EXPECT_STREQ("b", split_b_->GetVariable(kVarB)->GetName());
}

TEST_F(SplitStatisticsTest, Set) {
  split_b_->GetVariable(kVarA)->Add(41);
  split_a_->GetVariable(kVarA)->Add(42);
  EXPECT_EQ(42, split_a_->GetVariable(kVarA)->Get());
  EXPECT_EQ(42, local_a_->GetVariable(kVarA)->Get());
  EXPECT_EQ(83, global_->GetVariable(kVarA)->Get());
  EXPECT_EQ(41, split_b_->GetVariable(kVarA)->Get());
  EXPECT_EQ(41, local_b_->GetVariable(kVarA)->Get());
}

TEST_F(SplitStatisticsTest, TestSetReturningPrevious) {
  UpDownCounter* var = global_->GetUpDownCounter(kUpDownA);
  EXPECT_EQ(0, var->SetReturningPreviousValue(5));
  EXPECT_EQ(5, var->SetReturningPreviousValue(-3));
  EXPECT_EQ(-3, var->SetReturningPreviousValue(10));
  EXPECT_EQ(10, var->Get());
}

TEST_F(SplitStatisticsTest, HistoOps) {
  Histogram* global_h = global_->GetHistogram(kHist);
  ASSERT_TRUE(global_h != nullptr);
  Histogram* local_a_h = local_a_->GetHistogram(kHist);
  ASSERT_TRUE(local_a_h != nullptr);
  Histogram* local_b_h = local_b_->GetHistogram(kHist);
  ASSERT_TRUE(local_b_h != nullptr);
  Histogram* split_a_h = split_a_->GetHistogram(kHist);
  ASSERT_TRUE(split_a_h != nullptr);
  Histogram* split_b_h = split_b_->GetHistogram(kHist);
  ASSERT_TRUE(split_b_h != nullptr);

  // test that NumBuckets() forwards properly.
  ASSERT_EQ(local_a_h->NumBuckets(), split_a_h->NumBuckets());
  ASSERT_EQ(local_b_h->NumBuckets(), split_b_h->NumBuckets());
  // We also expect all of them to be configured the same,
  // due to our test setup.
  ASSERT_EQ(global_h->NumBuckets(), local_a_h->NumBuckets());
  ASSERT_EQ(global_h->NumBuckets(), local_b_h->NumBuckets());

  split_a_h->Add(1);
  split_a_h->Add(2);
  EXPECT_EQ(1, split_a_h->Minimum());
  EXPECT_EQ(1, local_a_h->Minimum());
  EXPECT_EQ(2, split_a_h->Maximum());
  EXPECT_EQ(2, local_a_h->Maximum());
  EXPECT_DOUBLE_EQ(1.5, split_a_h->Average());
  EXPECT_DOUBLE_EQ(1.5, local_a_h->Average());
  EXPECT_DOUBLE_EQ(2, split_a_h->Percentile(50));
  EXPECT_DOUBLE_EQ(2, local_a_h->Percentile(50));

  EXPECT_EQ(2, local_a_h->Count());
  EXPECT_EQ(2, split_a_h->Count());
  EXPECT_FALSE(local_a_h->Empty());
  EXPECT_FALSE(split_a_h->Empty());

  split_b_h->Add(3);
  split_b_h->Add(4);
  EXPECT_EQ(3, split_b_h->Minimum());
  EXPECT_EQ(3, local_b_h->Minimum());
  EXPECT_EQ(4, split_b_h->Maximum());
  EXPECT_EQ(4, local_b_h->Maximum());
  EXPECT_DOUBLE_EQ(3.5, split_b_h->Average());
  EXPECT_DOUBLE_EQ(3.5, local_b_h->Average());
  EXPECT_DOUBLE_EQ(4, split_b_h->Percentile(50));
  EXPECT_DOUBLE_EQ(4, local_b_h->Percentile(50));
  EXPECT_EQ(2, local_b_h->Count());
  EXPECT_EQ(2, split_b_h->Count());
  EXPECT_FALSE(local_b_h->Empty());
  EXPECT_FALSE(split_b_h->Empty());

  EXPECT_EQ(1, global_h->Minimum());
  EXPECT_EQ(4, global_h->Maximum());
  EXPECT_DOUBLE_EQ(2.5, global_h->Average());
  EXPECT_DOUBLE_EQ(3, global_h->Percentile(50));
  EXPECT_EQ(4, global_h->Count());
  EXPECT_FALSE(global_h->Empty());

  for (int bucket = 0; bucket < global_h->NumBuckets(); ++bucket) {
    EXPECT_DOUBLE_EQ(local_a_h->BucketStart(bucket),
                     split_a_h->BucketStart(bucket));
    EXPECT_DOUBLE_EQ(local_b_h->BucketLimit(bucket),
                     split_b_h->BucketLimit(bucket));
  }

  split_a_h->Clear();
  EXPECT_EQ(0, local_a_h->Count());
  EXPECT_EQ(0, split_a_h->Count());
  EXPECT_TRUE(local_a_h->Empty());
  EXPECT_TRUE(split_a_h->Empty());

  // Global is untouched by Clear, to permit independent clearing of
  // each vhost. 'b' is also unaffected, of course.
  EXPECT_EQ(2, local_b_h->Count());
  EXPECT_EQ(2, split_b_h->Count());
  EXPECT_EQ(4, global_h->Count());

  GoogleString local_render;
  GoogleString split_render;
  StringWriter write_local(&local_render);
  StringWriter write_split(&split_render);

  local_b_->RenderHistograms(&write_local, &message_handler_);
  split_b_->RenderHistograms(&write_split, &message_handler_);
  EXPECT_EQ(local_render, split_render);
}

TEST_F(SplitStatisticsTest, HistogramSnapshotIsTheReadSide) {
  split_a_->GetHistogram(kHist)->Add(1);
  split_a_->GetHistogram(kHist)->Add(2);
  split_b_->GetHistogram(kHist)->Add(4);

  HistogramSnapshot split;
  split_a_->GetHistogram(kHist)->GetSnapshot(&split);
  EXPECT_EQ(2, split.count);
  EXPECT_EQ(3, split.sum);
  HistogramSnapshot local;
  local_a_->GetHistogram(kHist)->GetSnapshot(&local);
  EXPECT_EQ(local.buckets, split.buckets);
  HistogramSnapshot global;
  global_->GetHistogram(kHist)->GetSnapshot(&global);
  EXPECT_EQ(3, global.count);
  EXPECT_EQ(7, global.sum);
}

TEST_F(SplitStatisticsTest, TimedVars) {
  TimedVariable* global_tv = global_->GetTimedVariable(kTimedVar);
  ASSERT_TRUE(global_tv != nullptr);
  TimedVariable* local_a_tv = local_a_->GetTimedVariable(kTimedVar);
  ASSERT_TRUE(local_a_tv != nullptr);
  TimedVariable* local_b_tv = local_b_->GetTimedVariable(kTimedVar);
  ASSERT_TRUE(local_b_tv != nullptr);
  TimedVariable* split_a_tv = split_a_->GetTimedVariable(kTimedVar);
  ASSERT_TRUE(split_a_tv != nullptr);
  TimedVariable* split_b_tv = split_b_->GetTimedVariable(kTimedVar);
  ASSERT_TRUE(split_b_tv != nullptr);

  split_a_tv->IncBy(4);
  split_a_tv->IncBy(3);

  split_b_tv->IncBy(15);
  split_b_tv->IncBy(17);

  EXPECT_EQ(7, split_a_tv->Get(TimedVariable::START));
  EXPECT_EQ(7, local_a_tv->Get(TimedVariable::START));

  EXPECT_EQ(32, split_b_tv->Get(TimedVariable::START));
  EXPECT_EQ(32, local_b_tv->Get(TimedVariable::START));

  EXPECT_EQ(39, global_tv->Get(TimedVariable::START));

  split_a_tv->Clear();
  EXPECT_EQ(0, split_a_tv->Get(TimedVariable::START));
  EXPECT_EQ(0, local_a_tv->Get(TimedVariable::START));

  EXPECT_EQ(32, split_b_tv->Get(TimedVariable::START));
  EXPECT_EQ(32, local_b_tv->Get(TimedVariable::START));

  EXPECT_EQ(39, global_tv->Get(TimedVariable::START));
}

TEST_F(SplitStatisticsTest, ConsoleLogTickReachesLocalAndGlobalLoggers) {
  InProcessSharedMem* global_store;
  SharedMemStatistics* global = MakeLoggedStats(&global_store, "global.log");
  InProcessSharedMem* local_store;
  SharedMemStatistics* local = MakeLoggedStats(&local_store, "local.log");
  // SplitStatistics takes ownership of local, not global. The split itself
  // needs no variables: the tick reaches the loggers, which dump the
  // registered variables of their own statistics.
  std::unique_ptr<SplitStatistics> split(
      new SplitStatistics(threads_.get(), local, global));

  timer_.AdvanceMs(2 * 3000);  // past the 3000 ms logging interval
  split->UpdateConsoleLogIfRequired();

  EXPECT_TRUE(fs_.Exists("local.log", &message_handler_).is_true());
  EXPECT_TRUE(fs_.Exists("global.log", &message_handler_).is_true());

  local->GlobalCleanup(&message_handler_);
  split.reset(nullptr);
  delete local_store;
  CleanupLoggedStats(global, global_store);
}

TEST_F(SplitStatisticsTest, ConsoleLogTickToleratesNullGlobalLogger) {
  // The global side has logging off (the fixture's own global_), local logs.
  InProcessSharedMem* local_store;
  SharedMemStatistics* local = MakeLoggedStats(&local_store, "local.log");
  std::unique_ptr<SplitStatistics> split(
      new SplitStatistics(threads_.get(), local, global_.get()));

  timer_.AdvanceMs(2 * 3000);
  split->UpdateConsoleLogIfRequired();

  EXPECT_TRUE(fs_.Exists("local.log", &message_handler_).is_true());

  local->GlobalCleanup(&message_handler_);
  split.reset(nullptr);
  delete local_store;
}

TEST_F(SplitStatisticsTest, ConsoleLogTickToleratesNullLocalLogger) {
  // The local side has logging off, global logs.
  InProcessSharedMem* global_store;
  SharedMemStatistics* global = MakeLoggedStats(&global_store, "global.log");
  InProcessSharedMem* local_store;
  SharedMemStatistics* local = MakeInMemory(&local_store);  // no logging
  InitStats(local);
  local->Init(true, &message_handler_);
  std::unique_ptr<SplitStatistics> split(
      new SplitStatistics(threads_.get(), local, global));

  timer_.AdvanceMs(2 * 3000);
  split->UpdateConsoleLogIfRequired();

  EXPECT_TRUE(fs_.Exists("global.log", &message_handler_).is_true());

  local->GlobalCleanup(&message_handler_);
  split.reset(nullptr);
  delete local_store;
  CleanupLoggedStats(global, global_store);
}

TEST_F(SplitStatisticsTest, ConsoleLogTickWithoutSplitTicksOnlyTheOwnLogger) {
  // The non-split path: a logging SharedMemStatistics ticks its own logger.
  InProcessSharedMem* store;
  SharedMemStatistics* alone = MakeLoggedStats(&store, "alone.log");
  timer_.AdvanceMs(2 * 3000);
  alone->UpdateConsoleLogIfRequired();
  EXPECT_TRUE(fs_.Exists("alone.log", &message_handler_).is_true());
  CleanupLoggedStats(alone, store);

  // And a split whose BOTH sides have no logger (the fixture's own
  // split_a_) tolerates the tick.
  split_a_->UpdateConsoleLogIfRequired();
  SUCCEED();
}

// A counter whose name matches a global-read prefix describes a resource shared
// by every split: only the global object is written, and each split's view
// must report that value. Other counters keep their per-split reading.
TEST(SplitStatisticsGlobalRead, PrefixedVariablesReadTheGlobalObject) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats global(threads.get());
  SimpleStats* local = new SimpleStats(threads.get());  // owned by split
  for (Statistics* s :
       {static_cast<Statistics*>(&global), static_cast<Statistics*>(local)}) {
    s->AddVariable("shared_hits");
    s->AddVariable("own_hits");
  }
  SplitStatistics split(threads.get(), local, &global);
  split.AddGlobalReadVariablePrefix("shared_");
  split.AddVariable("shared_hits");
  split.AddVariable("own_hits");

  // The shared resource increments the global object directly.
  global.GetVariable("shared_hits")->Add(3);
  EXPECT_EQ(3, split.GetVariable("shared_hits")->Get());

  // Ordinary counters written through the split stay split.
  split.GetVariable("own_hits")->Add(2);
  EXPECT_EQ(2, split.GetVariable("own_hits")->Get());
  EXPECT_EQ(2, global.GetVariable("own_hits")->Get());
  global.GetVariable("own_hits")->Add(5);
  EXPECT_EQ(2, split.GetVariable("own_hits")->Get());
}

// The same for histograms, and the view says which of its names these are.
TEST(SplitStatisticsGlobalRead, NamesReadFromTheGlobalObject) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats global(threads.get());
  SimpleStats* local = new SimpleStats(threads.get());  // owned by split
  SplitStatistics split(threads.get(), local, &global);
  split.AddGlobalReadVariablePrefix("shared_");
  for (Statistics* s :
       {static_cast<Statistics*>(&global), static_cast<Statistics*>(local),
        static_cast<Statistics*>(&split)}) {
    s->AddVariable("own_hits");
    s->AddVariable("shared_hits");
    s->AddUpDownCounter("own_level");
    s->AddGlobalUpDownCounter("global_level");
    s->AddHistogram("own_us");
    s->AddHistogram("shared_us");
  }

  global.GetHistogram("shared_us")->Add(7);
  global.GetHistogram("own_us")->Add(7);
  EXPECT_EQ(1, split.GetHistogram("shared_us")->Count());
  EXPECT_EQ(0, split.GetHistogram("own_us")->Count());

  EXPECT_TRUE(split.ReadsWholeServer("shared_hits"));
  EXPECT_TRUE(split.ReadsWholeServer("shared_us"));
  EXPECT_TRUE(split.ReadsWholeServer("global_level"));
  EXPECT_FALSE(split.ReadsWholeServer("own_hits"));
  EXPECT_FALSE(split.ReadsWholeServer("own_us"));
  EXPECT_FALSE(split.ReadsWholeServer("own_level"));
  EXPECT_FALSE(global.ReadsWholeServer("shared_hits"));

  GoogleMessageHandler handler;
  GoogleString json;
  StringWriter writer(&json);
  split.DumpJson("vhost", "h", 1, &writer, &handler);
  EXPECT_NE(GoogleString::npos,
            json.find("\"gauges\": [\"own_level\",\"global_level\"], "
                      "\"server_wide\": [\"shared_hits\",\"global_level\"], "
                      "\"scope\": \"vhost\""))
      << json;
  json.clear();
  global.DumpJson("global", "h", 1, &writer, &handler);
  EXPECT_EQ(GoogleString::npos, json.find("server_wide")) << json;
}

}  // namespace

}  // namespace net_instaweb

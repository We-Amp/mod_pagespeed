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

#include "test/pagespeed/kernel/sharedmem/shared_mem_statistics_test_base.h"

#include <memory>

#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/statistics_template.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/util/platform.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/sharedmem/shared_mem_test_base.h"

namespace net_instaweb {

namespace {

const char kPrefix[] = "/prefix/";
const char kVar1[] = "v1";
const char kVar2[] = "num_flushes";
const char kHist1[] = "H1";
const char kHist2[] = "Html Time us Histogram";

// We cannot init the logger unless all stats are initialized.
const char kStatsLogFile[] = "";

}  // namespace

const int64 SharedMemStatisticsTestBase::kLogIntervalMs = 3 * Timer::kSecondMs;
// Set this small for TestLogfileTrimming.
const int64 SharedMemStatisticsTestBase::kMaxLogfileSizeKb = 10;

SharedMemStatisticsTestBase::SharedMemStatisticsTestBase(
    SharedMemTestEnv* test_env)
    : thread_system_(Platform::CreateThreadSystem()),
      handler_(thread_system_->NewMutex()),
      test_env_(test_env),
      shmem_runtime_(test_env->CreateSharedMemRuntime()) {}

SharedMemStatisticsTestBase::SharedMemStatisticsTestBase()
    : thread_system_(Platform::CreateThreadSystem()),
      handler_(thread_system_->NewMutex()) {}

void SharedMemStatisticsTestBase::SetUp() {
  timer_ = std::make_unique<MockTimer>(thread_system_->NewMutex(),
                                       MockTimer::kApr_5_2010_ms);
  file_system_ =
      std::make_unique<MemFileSystem>(thread_system_.get(), timer_.get());
  stats_ = std::make_unique<SharedMemStatistics>(
      kLogIntervalMs, kMaxLogfileSizeKb, kStatsLogFile, false /* no logging */,
      kPrefix, shmem_runtime_.get(), &handler_, file_system_.get(),
      timer_.get());
}

void SharedMemStatisticsTestBase::TearDown() {
  stats_->GlobalCleanup(&handler_);
  EXPECT_EQ(0, handler_.SeriousMessages());
}

bool SharedMemStatisticsTestBase::CreateChild(TestMethod method) {
  Function* callback =
      new MemberFunction0<SharedMemStatisticsTestBase>(method, this);
  return test_env_->CreateChild(callback);
}

bool SharedMemStatisticsTestBase::AddVars(SharedMemStatistics* stats) {
  UpDownCounter* v1 = stats->AddUpDownCounter(kVar1);
  UpDownCounter* v2 = stats->AddUpDownCounter(kVar2);
  return ((v1 != nullptr) && (v2 != nullptr));
}

bool SharedMemStatisticsTestBase::AddHistograms(SharedMemStatistics* stats) {
  Histogram* hist1 = stats->AddHistogram(kHist1);
  Histogram* hist2 = stats->AddHistogram(kHist2);
  return ((hist1 != nullptr) && (hist2 != nullptr));
}

SharedMemStatistics* SharedMemStatisticsTestBase::ChildInit() {
  std::unique_ptr<SharedMemStatistics> stats =
      std::make_unique<SharedMemStatistics>(
          kLogIntervalMs, kMaxLogfileSizeKb, kStatsLogFile,
          false /* no logging */, kPrefix, shmem_runtime_.get(), &handler_,
          file_system_.get(), timer_.get());
  if (!AddVars(stats.get()) || !AddHistograms(stats.get())) {
    test_env_->ChildFailed();
    return nullptr;
  }

  stats->Init(false, &handler_);
  return stats.release();
}

void SharedMemStatisticsTestBase::ParentInit() {
  EXPECT_TRUE(AddVars(stats_.get()));
  EXPECT_TRUE(AddHistograms(stats_.get()));
  stats_->Init(true, &handler_);
}

void SharedMemStatisticsTestBase::TestCreate() {
  // Basic initialization/reading/cleanup test
  ParentInit();

  UpDownCounter* v1 = stats_->GetUpDownCounter(kVar1);
  UpDownCounter* v2 = stats_->GetUpDownCounter(kVar2);
  EXPECT_EQ(0, v1->Get());
  EXPECT_EQ(0, v2->Get());
  Histogram* hist1 = stats_->GetHistogram(kHist1);
  Histogram* hist2 = stats_->GetHistogram(kHist2);
  EXPECT_EQ(0, hist1->Maximum());
  EXPECT_EQ(0, hist2->Maximum());

  ASSERT_TRUE(CreateChild(&SharedMemStatisticsTestBase::TestCreateChild));
  test_env_->WaitForChildren();
}

void SharedMemStatisticsTestBase::TestCreateChild() {
  std::unique_ptr<SharedMemStatistics> stats(ChildInit());

  UpDownCounter* v1 = stats->GetUpDownCounter(kVar1);
  Histogram* hist1 = stats->GetHistogram(kHist1);
  stats->Init(false, &handler_);
  UpDownCounter* v2 = stats->GetUpDownCounter(kVar2);
  Histogram* hist2 = stats->GetHistogram(kHist2);
  // We create one var & hist before SHM attach, one after for test coverage.

  if (v1->Get() != 0 || hist1->Count() != 0) {
    test_env_->ChildFailed();
  }

  if (v2->Get() != 0 || hist2->Count() != 0) {
    test_env_->ChildFailed();
  }
}

void SharedMemStatisticsTestBase::TestSet() {
  // -> Set works as well, propagates right
  ParentInit();

  UpDownCounter* v1 = stats_->GetUpDownCounter(kVar1);
  UpDownCounter* v2 = stats_->GetUpDownCounter(kVar2);
  EXPECT_EQ(0, v1->Get());
  EXPECT_EQ(0, v2->Get());
  v1->Set(3);
  v2->Set(17);
  EXPECT_EQ(3, v1->Get());
  EXPECT_EQ(17, v2->Get());

  ASSERT_TRUE(CreateChild(&SharedMemStatisticsTestBase::TestSetChild));
  test_env_->WaitForChildren();
  EXPECT_EQ(3 * 3, v1->Get());
  EXPECT_EQ(17 * 17, v2->Get());
}

void SharedMemStatisticsTestBase::TestSetChild() {
  std::unique_ptr<SharedMemStatistics> stats(ChildInit());

  UpDownCounter* v1 = stats->GetUpDownCounter(kVar1);
  stats->Init(false, &handler_);
  UpDownCounter* v2 = stats->GetUpDownCounter(kVar2);

  v1->Set(v1->Get() * v1->Get());
  v2->Set(v2->Get() * v2->Get());
}

void SharedMemStatisticsTestBase::TestClear() {
  // We can clear things from the kid
  ParentInit();

  UpDownCounter* v1 = stats_->GetUpDownCounter(kVar1);
  UpDownCounter* v2 = stats_->GetUpDownCounter(kVar2);
  EXPECT_EQ(0, v1->Get());
  EXPECT_EQ(0, v2->Get());
  v1->Set(3);
  v2->Set(17);
  EXPECT_EQ(3, v1->Get());
  EXPECT_EQ(17, v2->Get());

  Histogram* hist1 = stats_->GetHistogram(kHist1);
  Histogram* hist2 = stats_->GetHistogram(kHist2);
  EXPECT_EQ(0, hist1->Count());
  EXPECT_EQ(0, hist2->Count());
  hist1->Add(1);
  hist2->Add(2);
  hist2->Add(4);
  EXPECT_EQ(1, hist1->Count());
  EXPECT_EQ(2, hist2->Count());
  EXPECT_EQ(1, hist1->Maximum());
  EXPECT_EQ(2, hist2->Minimum());

  ASSERT_TRUE(CreateChild(&SharedMemStatisticsTestBase::TestClearChild));
  test_env_->WaitForChildren();
  EXPECT_EQ(0, v1->Get());
  EXPECT_EQ(0, v2->Get());
  EXPECT_EQ(0, hist1->Count());
  EXPECT_EQ(0, hist2->Count());
  EXPECT_EQ(0, hist1->Maximum());
  EXPECT_EQ(0, hist2->Minimum());
}

void SharedMemStatisticsTestBase::TestClearChild() {
  std::unique_ptr<SharedMemStatistics> stats(ChildInit());
  // Double check the child process gets the data in Histogram before clears it.
  Histogram* hist1 = stats->GetHistogram(kHist1);
  Histogram* hist2 = stats->GetHistogram(kHist2);
  EXPECT_EQ(1, hist1->Count());
  EXPECT_EQ(2, hist2->Count());
  EXPECT_EQ(1, hist1->Maximum());
  EXPECT_EQ(2, hist2->Minimum());

  stats->Init(false, &handler_);
  stats->Clear();
}

void SharedMemStatisticsTestBase::TestAdd() {
  ParentInit();

  UpDownCounter* v1 = stats_->GetUpDownCounter(kVar1);
  UpDownCounter* v2 = stats_->GetUpDownCounter(kVar2);
  Histogram* hist1 = stats_->GetHistogram(kHist1);
  Histogram* hist2 = stats_->GetHistogram(kHist2);
  EXPECT_EQ(0, v1->Get());
  EXPECT_EQ(0, v2->Get());
  EXPECT_EQ(0, hist1->Count());
  EXPECT_EQ(0, hist2->Count());
  v1->Set(3);
  v2->Set(17);
  EXPECT_EQ(3, v1->Get());
  EXPECT_EQ(17, v2->Get());

  // We will add 10x 1 to v1, and 10x 2 to v2.
  // Add 10x (1,2) to hist1, and 10x (3,4) to hist2.
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(CreateChild(&SharedMemStatisticsTestBase::TestAddChild));
  }
  test_env_->WaitForChildren();
  EXPECT_EQ(3 + 10 * 1, v1->Get());
  EXPECT_EQ(17 + 10 * 2, v2->Get());
  EXPECT_EQ(20, hist1->Count());
  EXPECT_EQ(1, hist1->Minimum());
  EXPECT_EQ(2, hist1->Maximum());
  EXPECT_EQ(20, hist2->Count());
  EXPECT_EQ(3, hist2->Minimum());
  EXPECT_EQ(4, hist2->Maximum());
}

void SharedMemStatisticsTestBase::TestSetReturningPrevious() {
  ParentInit();

  UpDownCounter* v1 = stats_->GetUpDownCounter(kVar1);
  EXPECT_EQ(0, v1->Get());
  EXPECT_EQ(0, v1->SetReturningPreviousValue(5));
  EXPECT_EQ(5, v1->SetReturningPreviousValue(-3));
  EXPECT_EQ(-3, v1->SetReturningPreviousValue(10));
  EXPECT_EQ(10, v1->Get());
}

void SharedMemStatisticsTestBase::TestAddChild() {
  std::unique_ptr<SharedMemStatistics> stats(ChildInit());
  stats->Init(false, &handler_);
  UpDownCounter* v1 = stats->GetUpDownCounter(kVar1);
  UpDownCounter* v2 = stats->GetUpDownCounter(kVar2);
  Histogram* hist1 = stats->GetHistogram(kHist1);
  Histogram* hist2 = stats->GetHistogram(kHist2);
  v1->Add(1);
  v2->Add(2);
  hist1->Add(1);
  hist1->Add(2);
  hist2->Add(3);
  hist2->Add(4);
}

// This function tests the Histogram options with multi-processes.
void SharedMemStatisticsTestBase::TestHistogram() {
  ParentInit();
  Histogram* hist1 = stats_->GetHistogram(kHist1);
  hist1->SetMaxValue(200);

  // Test Avg, Min, Max, Median, Percentile, STD, Count.
  // Add 0 to 14 to hist1.
  for (int i = 0; i <= 14; ++i) {
    hist1->Add(i);
  }
  EXPECT_EQ(15, hist1->Count());
  EXPECT_EQ(0, hist1->Minimum());
  EXPECT_EQ(14, hist1->Maximum());
  EXPECT_EQ(7, hist1->Average());
  EXPECT_NEAR(4.32049, hist1->StandardDeviation(), 0.1);
  // Note Median() invokes Percentile(50), so it's estimated.
  EXPECT_NEAR(7, hist1->Median(), 1);
  // The return of Percentile() is an estimated value. It's more accurate when
  // the histogram has more numbers.
  EXPECT_NEAR(3, hist1->Percentile(20), 1);

  // Test EnableNegativeBuckets();
  hist1->EnableNegativeBuckets();
  hist1->SetMaxValue(100);
  // Child process adds 1, 2 to the histogram.
  ASSERT_TRUE(CreateChild(&SharedMemStatisticsTestBase::TestAddChild));
  test_env_->WaitForChildren();
  EXPECT_EQ(2, hist1->Count());
  EXPECT_EQ(1, hist1->Minimum());
  EXPECT_EQ(2, hist1->Maximum());
  hist1->Add(-50);
  EXPECT_EQ(-50, hist1->Minimum());

  // Test overflow.
  // The value range of histogram is [min_value, max_value) or
  // (-max_value, max_value) if enabled negative buckets.
  // First test when histogram does not have negative buckets.
  hist1->Clear();
  hist1->SetMaxValue(100);
  hist1->Add(1);
  hist1->Add(5);
  EXPECT_EQ(0, hist1->BucketCount(hist1->NumBuckets() - 1));
  hist1->Add(100);
  // 10 is the max_value, so 100 should be added to the histogram, but into the
  // last bucket.
  EXPECT_EQ(1, hist1->BucketCount(hist1->NumBuckets() - 1));
  EXPECT_EQ(3, hist1->Count());
  EXPECT_EQ(1, hist1->Minimum());
  EXPECT_EQ(100, hist1->Maximum());

  // Test when negative buckets are enabled.
  // -101 and 101 are just outside limits, so they should have been stuck into
  // the extreme buckets.
  hist1->Clear();
  hist1->SetMaxValue(100);
  hist1->EnableNegativeBuckets();
  EXPECT_EQ(0, hist1->BucketCount(0));
  hist1->Add(-101);
  EXPECT_EQ(1, hist1->BucketCount(0));
  hist1->Add(-5);
  hist1->Add(0);
  hist1->Add(5);
  EXPECT_EQ(0, hist1->BucketCount(hist1->NumBuckets() - 1));
  hist1->Add(101);
  EXPECT_EQ(1, hist1->BucketCount(hist1->NumBuckets() - 1));

  EXPECT_EQ(5, hist1->Count());
  EXPECT_EQ(-101, hist1->Minimum());
  EXPECT_EQ(101, hist1->Maximum());
}

bool SharedMemStatisticsTestBase::Contains(const StringPiece& html,
                                           const StringPiece& pattern) {
  return (html.find(pattern) != GoogleString::npos);
}

// This function tests the Histogram graph is written to html.
void SharedMemStatisticsTestBase::TestHistogramRender() {
  // Test header.
  // A basic sanity test showing that even there's no data in histograms,
  // the script, histogram title, histogram table header are written to html.
  // The message written to html should look like:
  //   <td>H1 (click to view)</td> ...
  //   Raw Histogram Data ...
  //   <script> ... </script>
  // ParentInit() adds two histograms: H1 and Html Time us Histogram.
  ParentInit();
  GoogleString html;
  StringWriter writer(&html);
  stats_->RenderHistograms(&writer, &handler_);
  EXPECT_TRUE(Contains(html, "No histogram data yet.  Refresh once there is"))
      << "zero state message";
  EXPECT_FALSE(Contains(html, "setHistogram"));

  // Test basic graph.
  Histogram* h1 = stats_->GetHistogram(kHist1);
  // Default max_buckets is 500, with max_value = 2500, bucket width is 5.
  h1->SetMaxValue(2500);
  h1->Add(1);
  h1->Add(2);
  h1->Add(10);
  h1->Add(20);
  h1->Add(100);
  h1->Add(200);
  h1->Add(1000);
  h1->Add(2000);
  // The table of histogram graph should look like:
  // [0,5) 2 25.0% 25.0% ||||||
  // [10,15) 1 12.5% 37.5% |||
  // ...
  // Check if the above number appears.
  GoogleString html_graph;
  StringWriter writer_graph(&html_graph);
  stats_->RenderHistograms(&writer_graph, &handler_);
  EXPECT_FALSE(Contains(html_graph, "inf"));
  EXPECT_TRUE(Contains(html_graph, "5)</td>"));
  EXPECT_TRUE(Contains(html_graph, "25.0%"));
  EXPECT_TRUE(Contains(html_graph, "15)</td>"));
  EXPECT_TRUE(Contains(html_graph, "12.5%"));
  EXPECT_TRUE(Contains(html_graph, "37.5%"));
  EXPECT_TRUE(Contains(html_graph, "setHistogram"));

  // Now add something out-of-range, that should also add a negative infinity
  // bucket
  h1->Add(-10);
  html_graph.clear();
  stats_->RenderHistograms(&writer_graph, &handler_);
  EXPECT_TRUE(Contains(html_graph, "-&infin;,</td>"));
}

// A histogram with only a handful of samples cannot produce a meaningful
// percentile estimate; the estimate collapses onto a near-minimum bucket bound
// (around -5000 on a negative-bucket latency histogram). Those percentile
// cells must be omitted from the rendered table so no consumer -- the admin
// console or the raw /histograms output -- ever sees that no-data value.
void SharedMemStatisticsTestBase::TestHistogramPercentileSmallSample() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  // Negative buckets + the default upper bound reproduce the -5000-style bound.
  h1->EnableNegativeBuckets();
  h1->Add(30);
  EXPECT_EQ(1, h1->Count());

  GoogleString html;
  StringWriter writer(&html);
  stats_->RenderHistograms(&writer, &handler_);
  // The summary row uses bare <td> cells; a negative value there could only be
  // a percentile no-data placeholder (count/avg/min/max are all positive here).
  // The bucket detail table uses <td style=...> cells, so it is not matched.
  EXPECT_FALSE(Contains(html, "<td>-")) << "negative no-data stat leaked";
  // The median/90/95/99 cells are rendered empty below the threshold.
  EXPECT_TRUE(Contains(html, "<td></td>"))
      << "percentile cells should be empty below the sample threshold";

  // Once enough samples accumulate, real percentile values are emitted again.
  h1->Add(40);
  h1->Add(50);
  h1->Add(60);
  h1->Add(70);
  EXPECT_EQ(5, h1->Count());
  html.clear();
  stats_->RenderHistograms(&writer, &handler_);
  EXPECT_FALSE(Contains(html, "<td></td>"))
      << "percentiles should be emitted at or above the sample threshold";
  EXPECT_FALSE(Contains(html, "<td>-"));
}

void SharedMemStatisticsTestBase::TestHistogramNoExtraClear() {
  // Make sure we don't lose histogram data when a child process
  // redundantly applies the same settings.
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  h1->EnableNegativeBuckets();
  h1->SetMaxValue(100.0);
  h1->Add(42);
  EXPECT_EQ(1, h1->Count());
  ASSERT_TRUE(CreateChild(
      &SharedMemStatisticsTestBase::TestHistogramNoExtraClearChild));
  test_env_->WaitForChildren();
  EXPECT_EQ(1, h1->Count());
}

void SharedMemStatisticsTestBase::TestHistogramNoExtraClearChild() {
  std::unique_ptr<SharedMemStatistics> stats(ChildInit());
  Histogram* h1 = stats->GetHistogram(kHist1);
  // This would previously lose the data.
  h1->EnableNegativeBuckets();
  h1->SetMaxValue(100.0);
}

void SharedMemStatisticsTestBase::TestHistogramExtremeBuckets() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  h1->SetMaxValue(100.0);
  h1->Add(0);
  // The median will be approximated, but it really ought to be
  // in the [0, End of first bucket] range.
  EXPECT_LE(0.0, h1->Median());
  EXPECT_LE(h1->Median(), h1->BucketLimit(0));
}

// Values that all fall in one wide bucket: the percentile estimates must stay
// between the smallest and the largest recorded value, and must not be read off
// the bucket bounds.
void SharedMemStatisticsTestBase::TestHistogramPercentileWithinRange() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  h1->SetMaxValue(5 * 1000 * 1000);  // 500 buckets, each 10000 wide.
  for (int i = 0; i < 100; ++i) {
    h1->Add(116 + (i % 69));  // 116 .. 184
  }
  EXPECT_EQ(116, h1->Minimum());
  EXPECT_EQ(184, h1->Maximum());
  double previous = h1->Minimum();
  for (double perc : {0.0, 1.0, 10.0, 50.0, 90.0, 95.0, 99.0, 100.0}) {
    const double estimate = h1->Percentile(perc);
    EXPECT_LE(h1->Minimum(), estimate) << "percentile " << perc;
    EXPECT_GE(h1->Maximum(), estimate) << "percentile " << perc;
    EXPECT_LE(previous, estimate) << "percentile " << perc;
    previous = estimate;
  }
  EXPECT_NEAR(150, h1->Median(), 5);
  EXPECT_EQ(h1->Maximum(), h1->Percentile(100));

  // A single repeated value has only one possible estimate.
  h1->Clear();
  for (int i = 0; i < 10; ++i) {
    h1->Add(607);
  }
  EXPECT_EQ(607, h1->Median());
  EXPECT_EQ(607, h1->Percentile(99));
}

// When the values below the percentile exactly fill the buckets so far, the
// estimate comes from the next bucket that holds values, not from the empty
// bucket that follows.
void SharedMemStatisticsTestBase::TestHistogramPercentileSkipsEmptyBuckets() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  // Default range: 500 buckets, each 10 wide.
  h1->Add(1);
  h1->Add(1);
  h1->Add(1000);
  h1->Add(1000);
  h1->Add(1000);
  EXPECT_EQ(1000, h1->Median());
  EXPECT_EQ(1000, h1->Percentile(99));
  EXPECT_EQ(1, h1->Percentile(0));
}

// Values outside the configured range land in the two catcher buckets, which
// have an infinite bound. Estimates from them must still be finite and inside
// the recorded range.
void SharedMemStatisticsTestBase::TestHistogramPercentileCatcherBuckets() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  h1->SetMaxValue(100);
  for (int v = 150; v <= 250; v += 10) {
    h1->Add(v);  // All at or above the upper bound.
  }
  for (double perc : {0.0, 50.0, 99.0, 100.0}) {
    const double estimate = h1->Percentile(perc);
    EXPECT_LE(150, estimate) << "percentile " << perc;
    EXPECT_GE(250, estimate) << "percentile " << perc;
  }
  EXPECT_NEAR(200, h1->Median(), 10);

  Histogram* h2 = stats_->GetHistogram(kHist2);
  h2->SetMaxValue(1000);
  h2->SetMinValue(100);
  for (int v = 10; v <= 50; v += 10) {
    h2->Add(v);  // All below the lower bound.
  }
  for (double perc : {0.0, 50.0, 99.0, 100.0}) {
    const double estimate = h2->Percentile(perc);
    EXPECT_LE(10, estimate) << "percentile " << perc;
    EXPECT_GE(50, estimate) << "percentile " << perc;
  }
  EXPECT_NEAR(30, h2->Median(), 10);
}

// Checks, in steps of half a percent, that every percentile estimate lies
// between the smallest and largest value recorded and that the estimates do
// not decrease as the percentile grows.
static void ExpectPercentilesOrderedAndInRange(Histogram* h) {
  const double minimum = h->Minimum();
  const double maximum = h->Maximum();
  double previous = minimum;
  for (int step = 0; step <= 200; ++step) {
    const double perc = step / 2.0;
    const double estimate = h->Percentile(perc);
    EXPECT_LE(minimum, estimate) << "percentile " << perc;
    EXPECT_GE(maximum, estimate) << "percentile " << perc;
    EXPECT_LE(previous, estimate) << "percentile " << perc;
    previous = estimate;
  }
  EXPECT_EQ(maximum, h->Percentile(100));
}

// The bound of a bucket is computed from the range and the bucket width, and
// rounding can put it a step above the configured maximum: -5 + 500 * (5.7 /
// 500) is 0.7000000000000002. An estimate must not pick that up.
void SharedMemStatisticsTestBase::TestHistogramPercentileRoundedBucketBound() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  h1->SetMinValue(-5);
  h1->SetMaxValue(0.7);
  for (int i = 0; i < 5; ++i) {
    h1->Add(0.7);
  }
  EXPECT_EQ(0.7, h1->Maximum());
  EXPECT_EQ(0.7, h1->Median());
  EXPECT_EQ(0.7, h1->Percentile(99));
  ExpectPercentilesOrderedAndInRange(h1);
}

// A bucket that holds the largest value recorded but not the smallest: its
// values are spread from the bucket's lower bound up to that largest value.
void SharedMemStatisticsTestBase::
    TestHistogramPercentileLargestValueInBucket() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  // Default range: 500 buckets, each 10 wide.
  h1->Add(1);
  h1->Add(1003);
  h1->Add(1005);
  h1->Add(1007);
  EXPECT_EQ(1, h1->Percentile(0));
  EXPECT_LE(1000, h1->Median());
  EXPECT_NEAR(1005, h1->Median(), 1);
  EXPECT_EQ(1007, h1->Percentile(99));
  ExpectPercentilesOrderedAndInRange(h1);
}

// Values on both sides of zero, each in a bucket of its own.
void SharedMemStatisticsTestBase::TestHistogramPercentileNegativeBuckets() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  h1->EnableNegativeBuckets();
  h1->SetMaxValue(100);  // 500 buckets from -100 to 100, each 0.4 wide.
  for (double value : {-50.0, -20.0, -10.0, 0.0, 10.0, 20.0, 50.0}) {
    h1->Add(value);
  }
  EXPECT_EQ(-50, h1->Minimum());
  EXPECT_EQ(50, h1->Maximum());
  EXPECT_EQ(-50, h1->Percentile(0));
  EXPECT_NEAR(-20, h1->Percentile(20), 0.5);
  EXPECT_NEAR(0, h1->Median(), 0.5);
  EXPECT_NEAR(20, h1->Percentile(80), 0.5);
  EXPECT_EQ(50, h1->Percentile(99));
  ExpectPercentilesOrderedAndInRange(h1);
}

// Many buckets with different counts, gaps between them, and values in the
// catcher bucket above the range.
void SharedMemStatisticsTestBase::
    TestHistogramPercentileOrderedAcrossBuckets() {
  ParentInit();
  Histogram* h1 = stats_->GetHistogram(kHist1);
  // Default range: 500 buckets, each 10 wide, up to 5000.
  for (int i = 0; i < 500; ++i) {
    h1->Add(3 + (i * i) % 4000);
  }
  for (int i = 0; i < 20; ++i) {
    h1->Add(7000 + 13 * i);
  }
  EXPECT_EQ(520, h1->Count());
  ExpectPercentilesOrderedAndInRange(h1);
  // The 99th percentile is one of the values above the range.
  EXPECT_LE(5000, h1->Percentile(99));
}

void SharedMemStatisticsTestBase::TestTimedVariableEmulation() {
  // Simple test of timed variable emulation. Not using ParentInit
  // here since we want to add some custom things.
  UpDownCounter* a = stats_->AddUpDownCounter("A");
  TimedVariable* b = stats_->AddTimedVariable("B", "some group");
  stats_->Init(true, &handler_);

  b->IncBy(42);
  EXPECT_EQ(0, a->Get());
  EXPECT_EQ(42, b->Get(TimedVariable::START));
}

}  // namespace net_instaweb

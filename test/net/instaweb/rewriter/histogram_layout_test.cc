// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The rewriter's latency and beacon histograms use two-significant-digit
// buckets (Histogram::SetTwoDigitBuckets). These tests register them the way
// a server does, on shared-memory statistics, and check that the layout
// reaches the shared memory and covers the values the histograms receive:
// beacon LCP and INP far above 5 seconds, sub-millisecond-scale image
// rewrites, and the full range of CLS values a beacon may report.

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/image_rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/opt/http/property_store.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

namespace {

// Two-digit layout up to 10^6: 100 one-unit buckets, then 90 per decade for
// the four decades 10^2..10^6, plus the two catcher buckets.
const int kTwoDigitBucketsUpTo1e6 = 100 + 90 * 4 + 2;

const char* const kConvertedHistograms[] = {
    "Beacon Reported Load Time (ms)",
    "Beacon Reported LCP (ms)",
    "Beacon Reported CLS (milli-units)",
    "Beacon Reported INP (ms)",
    "Beacon Reported TTFB (ms)",
    "Pagespeed Resource Latency Histogram",
    "Rewrite Latency Histogram",
    "Backend Fetch First Byte Latency Histogram",
    "PropertyStoreLatencyAfterFastFinishCalledMs",
};

class HistogramLayoutTest : public testing::Test {
 protected:
  HistogramLayoutTest()
      : threads_(Platform::CreateThreadSystem()),
        timer_(threads_->NewMutex(), MockTimer::kApr_5_2010_ms),
        fs_(threads_.get(), &timer_),
        shm_(new InProcessSharedMem(threads_.get())),
        stats_(new SharedMemStatistics(
            3000 /* log dump interval */, 100000 /* max log size kb */,
            "/stats.log", false /* no log */, "in_mem", shm_.get(), &handler_,
            &fs_, &timer_)) {
    RewriteStats::InitStats(stats_.get());
    ImageRewriteFilter::InitStats(stats_.get());
    PropertyStoreGetCallback::InitStats(stats_.get());
    EXPECT_TRUE(stats_->Init(true, &handler_));
    rewrite_stats_ = std::make_unique<RewriteStats>(
        false /* has_waveforms */, stats_.get(), threads_.get(), &timer_);
  }

  ~HistogramLayoutTest() override {
    rewrite_stats_.reset();
    stats_->GlobalCleanup(&handler_);
  }

  // The index of the bucket that holds `value`.
  static int BucketOf(Histogram* h, double value) {
    for (int i = 0; i < h->NumBuckets(); ++i) {
      if (h->BucketStart(i) <= value && value < h->BucketLimit(i)) {
        return i;
      }
    }
    return -1;
  }

  // Checks that `value` sits in an in-range bucket (not a catcher) that is
  // at most a tenth of its lower bound wide, or one unit wide.
  static void ExpectNarrowBucket(Histogram* h, double value) {
    const int i = BucketOf(h, value);
    ASSERT_GT(i, 0) << value;
    ASSERT_LT(i, h->NumBuckets() - 1) << value << " is in the top catcher";
    const double width = h->BucketLimit(i) - h->BucketStart(i);
    EXPECT_LE(width, std::max(1.0, 0.1 * h->BucketStart(i))) << value;
  }

  std::unique_ptr<ThreadSystem> threads_;
  MockTimer timer_;
  MemFileSystem fs_;
  GoogleMessageHandler handler_;
  std::unique_ptr<InProcessSharedMem> shm_;
  std::unique_ptr<SharedMemStatistics> stats_;
  std::unique_ptr<RewriteStats> rewrite_stats_;
};

TEST_F(HistogramLayoutTest, ConvertedHistogramsUseTwoDigitBuckets) {
  std::vector<GoogleString> names(std::begin(kConvertedHistograms),
                                  std::end(kConvertedHistograms));
  for (const char* image_name :
       {ImageRewriteFilter::kImageRewriteLatencyOkMs,
        ImageRewriteFilter::kImageRewriteLatencyFailedMs,
        ImageRewriteFilter::kImageWebpFromGifSuccessMs,
        ImageRewriteFilter::kImageWebpFromPngSuccessMs,
        ImageRewriteFilter::kImageWebpFromJpegSuccessMs,
        ImageRewriteFilter::kImageWebpFromGifAnimatedSuccessMs,
        ImageRewriteFilter::kImageWebpFromGifFailureMs,
        ImageRewriteFilter::kImageWebpFromPngFailureMs,
        ImageRewriteFilter::kImageWebpFromJpegFailureMs,
        ImageRewriteFilter::kImageWebpFromGifAnimatedFailureMs,
        ImageRewriteFilter::kImageWebpWithAlphaSuccessMs,
        ImageRewriteFilter::kImageWebpWithAlphaFailureMs,
        ImageRewriteFilter::kImageWebpOpaqueSuccessMs,
        ImageRewriteFilter::kImageWebpOpaqueFailureMs,
        ImageRewriteFilter::kImageAvifFromPngSuccessMs,
        ImageRewriteFilter::kImageAvifFromJpegSuccessMs,
        ImageRewriteFilter::kImageAvifFromGifAnimatedSuccessMs,
        ImageRewriteFilter::kImageAvifFromAvifSuccessMs,
        ImageRewriteFilter::kImageAvifFromPngFailureMs,
        ImageRewriteFilter::kImageAvifFromJpegFailureMs,
        ImageRewriteFilter::kImageAvifFromGifAnimatedFailureMs,
        ImageRewriteFilter::kImageAvifFromAvifFailureMs}) {
    names.push_back(image_name);
  }
  EXPECT_EQ(31u, names.size());
  for (const GoogleString& name : names) {
    SCOPED_TRACE(name);
    Histogram* h = stats_->FindHistogram(name);
    ASSERT_NE(nullptr, h);
    ASSERT_EQ(kTwoDigitBucketsUpTo1e6, h->NumBuckets());
    // Bucket 0 catches values below 0, bucket 1 is [0, 1).
    EXPECT_EQ(0, h->BucketStart(1));
    EXPECT_EQ(1, h->BucketLimit(1));
    EXPECT_EQ(100, h->BucketStart(101));
    EXPECT_EQ(110, h->BucketLimit(101));
    // The last in-range bucket ends at 10^6.
    EXPECT_EQ(1e6, h->BucketLimit(h->NumBuckets() - 2));
    EXPECT_TRUE(std::isinf(h->BucketLimit(h->NumBuckets() - 1)));
  }
}

TEST_F(HistogramLayoutTest, BeaconLcpAndInpAboveFiveSeconds) {
  // Values the even layout put into one catcher bucket above 5000 ms, up to
  // the largest a beacon may report (10 minutes).
  const double kSlowValues[] = {4999,  5000,  5001,   7500,  12000,
                                45000, 99999, 250000, 600000};
  for (Histogram* h : {rewrite_stats_->beacon_lcp_ms_histogram(),
                       rewrite_stats_->beacon_inp_ms_histogram(),
                       rewrite_stats_->beacon_ttfb_ms_histogram(),
                       rewrite_stats_->beacon_timings_ms_histogram()}) {
    for (double v : kSlowValues) {
      ExpectNarrowBucket(h, v);
      h->Add(v);
    }
    // Nothing accepted lands in the top catcher.
    EXPECT_EQ(0, h->BucketCount(h->NumBuckets() - 1));
    EXPECT_EQ(7500, h->BucketStart(BucketOf(h, 7500)));
    EXPECT_EQ(7600, h->BucketLimit(BucketOf(h, 7500)));
    EXPECT_EQ(600000, h->BucketStart(BucketOf(h, 600000)));
    EXPECT_EQ(610000, h->BucketLimit(BucketOf(h, 600000)));
  }
}

TEST_F(HistogramLayoutTest, BeaconLcpPercentilesAboveFiveSeconds) {
  // A slow site: LCP spread from 2 to 20 seconds. The p90 and p99 used to be
  // interpolated between 5000 and the maximum; now they are within the
  // bucket's tenth of the true value.
  Histogram* lcp = rewrite_stats_->beacon_lcp_ms_histogram();
  for (int i = 0; i < 1000; ++i) {
    lcp->Add(2000 + 18 * i);  // 2000 .. 19982
  }
  EXPECT_NEAR(11000, lcp->Percentile(50), 1100);
  EXPECT_NEAR(18200, lcp->Percentile(90), 1820);
  EXPECT_NEAR(19820, lcp->Percentile(99), 1982);
  EXPECT_LE(lcp->Percentile(99), lcp->Maximum());
}

TEST_F(HistogramLayoutTest, BeaconClsMilliCoversAcceptedRange) {
  Histogram* cls = rewrite_stats_->beacon_cls_milli_histogram();
  // Below a CLS of 0.1 every milli-unit has its own bucket; 0.1 and 0.25
  // (the Core Web Vitals thresholds) are bucket edges.
  EXPECT_EQ(1, cls->BucketLimit(BucketOf(cls, 37)) -
                   cls->BucketStart(BucketOf(cls, 37)));
  EXPECT_EQ(100, cls->BucketStart(BucketOf(cls, 100)));
  EXPECT_EQ(250, cls->BucketStart(BucketOf(cls, 250)));
  // Up to the largest accepted value (a CLS of 100), nothing reaches the
  // top catcher.
  for (double v : {0.0, 5.0, 99.0, 100.0, 249.0, 250.0, 5000.0, 100000.0}) {
    ExpectNarrowBucket(cls, v);
    cls->Add(v);
  }
  EXPECT_EQ(0, cls->BucketCount(cls->NumBuckets() - 1));
}

TEST_F(HistogramLayoutTest, NegativeLatencyGoesToBottomCatcher) {
  // A clock going backwards can produce a negative latency. The two-digit
  // layout has no negative buckets: such a value is counted in the bottom
  // catcher and still sets the minimum.
  Histogram* h = rewrite_stats_->fetch_latency_histogram();
  h->Add(-3);
  h->Add(7);
  EXPECT_EQ(1, h->BucketCount(0));
  EXPECT_EQ(-3, h->Minimum());
  EXPECT_EQ(2, h->Count());
}

TEST_F(HistogramLayoutTest, ImageLatencySmallAndLarge) {
  Histogram* h = stats_->FindHistogram(
      ImageRewriteFilter::kImageAvifFromGifAnimatedSuccessMs);
  ASSERT_NE(nullptr, h);
  // 3 ms used to share a 10 ms bucket with everything up to 9 ms; a 90 s
  // animated conversion used to land in the catcher above 5 s.
  for (double v : {3.0, 42.0, 180.0, 6200.0, 90000.0}) {
    ExpectNarrowBucket(h, v);
  }
}

}  // namespace

}  // namespace net_instaweb

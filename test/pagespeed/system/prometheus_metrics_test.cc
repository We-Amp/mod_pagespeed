// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/prometheus_metrics.h"

#include <cmath>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/system_rewrite_driver_factory.h"
#include "pagespeed/system/system_server_context.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

// Opens up the registration that every server's factory does.
class FactoryStats : public SystemRewriteDriverFactory {
 public:
  using SystemRewriteDriverFactory::InitStats;
};

class PrometheusMetricsTest : public testing::Test {
 protected:
  PrometheusMetricsTest()
      : threads_(Platform::CreateThreadSystem()),
        timer_(threads_->NewMutex(), MockTimer::kApr_5_2010_ms),
        fs_(threads_.get(), &timer_),
        shm_(new InProcessSharedMem(threads_.get())),
        stats_(new SharedMemStatistics(3000, 100000, "/stats.log",
                                       false /* no log */, "in_mem", shm_.get(),
                                       &handler_, &fs_, &timer_)) {
    // What every server registers.
    FactoryStats::InitStats(stats_.get());
    SystemServerContext::InitStats(stats_.get());
    EXPECT_TRUE(stats_->Init(true, &handler_));
  }

  ~PrometheusMetricsTest() override { stats_->GlobalCleanup(&handler_); }

  GoogleString Text(Statistics* stats, StringPiece server = "nginx") {
    PrometheusMetricsInput input;
    input.statistics = stats;
    input.version = "1.2.3";
    input.server = server;
    return PrometheusMetricsText(input);
  }
  GoogleString Text() { return Text(stats_.get()); }

  // The value of the sample `series`, or -1.
  static double Value(const GoogleString& text, const GoogleString& series) {
    const size_t at = StrCat("\n", text).find(StrCat("\n", series, " "));
    if (at == GoogleString::npos) return -1;
    double value = -1;
    EXPECT_TRUE(StringToDouble(
        text.substr(at + series.size() + 1,
                    text.find('\n', at) - at - series.size() - 1),
        &value));
    return value;
  }

  std::unique_ptr<ThreadSystem> threads_;
  MockTimer timer_;
  MemFileSystem fs_;
  GoogleMessageHandler handler_;
  std::unique_ptr<InProcessSharedMem> shm_;
  std::unique_ptr<SharedMemStatistics> stats_;
};

TEST_F(PrometheusMetricsTest, EveryStatisticOfTheTableIsRegistered) {
  StringVector scalars;
  StringVector histograms;
  PrometheusStatisticNames(&scalars, &histograms);
  std::set<GoogleString> seen;
  for (const GoogleString& name : scalars) {
    EXPECT_TRUE(stats_->FindVariable(name) != nullptr) << name;
    EXPECT_TRUE(seen.insert(name).second) << name << " is read twice";
  }
  for (const GoogleString& name : histograms) {
    ASSERT_TRUE(stats_->FindHistogram(name) != nullptr) << name;
    EXPECT_TRUE(seen.insert(name).second) << name << " is read twice";
  }
}

// The names, types, labels and buckets are documented and stay as they are:
// a line may be added to the golden, never changed or removed.
TEST_F(PrometheusMetricsTest, TheListOfMetricsIsStable) {
  stats_->GetUpDownCounter("process_start_ms")->Set(1759200000250);
  const GoogleString text = Text();
  std::ifstream in(StrCat(GTestSrcDir(),
                          "/test/pagespeed/system/testdata/"
                          "prometheus_metrics.golden"),
                   std::ios::binary);
  const std::string golden((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
  EXPECT_EQ(golden, text);
}

TEST_F(PrometheusMetricsTest, EachFamilyIsOneBlockWithOneHeader) {
  const GoogleString text = Text();
  StringPieceVector lines;
  SplitStringPieceToVector(text, "\n", &lines, true /* omit empty */);
  std::set<GoogleString> families;
  std::set<GoogleString> series;
  GoogleString family;
  for (size_t i = 0; i < lines.size(); ++i) {
    StringPiece line = lines[i];
    if (line.starts_with("# HELP ")) {
      line.remove_prefix(7);
      family = GoogleString(line.substr(0, line.find(' ')));
      EXPECT_TRUE(families.insert(family).second) << family;
      ASSERT_LT(i + 1, lines.size());
      EXPECT_TRUE(lines[i + 1].starts_with(StrCat("# TYPE ", family, " ")));
      ++i;
      continue;
    }
    EXPECT_TRUE(line.starts_with(family)) << line;
    EXPECT_TRUE(
        series.insert(GoogleString(line.substr(0, line.rfind(' ')))).second)
        << line << " appears twice";
  }
  EXPECT_LT(20u, families.size());
}

TEST_F(PrometheusMetricsTest, CountersCarryTheirStatistic) {
  stats_->GetVariable("ipro_daemon_served")->Add(7);
  stats_->GetTimedVariable("num_rewrites_dropped")->IncBy(3);
  const GoogleString text = Text();
  EXPECT_EQ(
      7, Value(text,
               "pagespeed_module_optimizer_requests_total{result=\"optimized\"}"));
  EXPECT_EQ(
      3, Value(text, "pagespeed_module_rewrites_total{result=\"dropped\"}"));
  EXPECT_EQ(
      0, Value(text, "pagespeed_module_rewrites_total{result=\"executed\"}"));
}

TEST_F(PrometheusMetricsTest, HistogramsAreCumulativeInSeconds) {
  Histogram* lcp = stats_->GetHistogram("Beacon Reported LCP (ms)");
  for (int ms : {90, 2499, 2500, 3999, 700000}) lcp->Add(ms);
  const GoogleString text = Text();
  const GoogleString name = "pagespeed_module_beacon_lcp_seconds";
  EXPECT_EQ(1, Value(text, StrCat(name, "_bucket{le=\"0.1\"}")));
  EXPECT_EQ(1, Value(text, StrCat(name, "_bucket{le=\"1.8\"}")));
  // 2499 is in [2400, 2500); 2500 itself counts in the next bucket.
  EXPECT_EQ(2, Value(text, StrCat(name, "_bucket{le=\"2.5\"}")));
  EXPECT_EQ(4, Value(text, StrCat(name, "_bucket{le=\"4\"}")));
  EXPECT_EQ(4, Value(text, StrCat(name, "_bucket{le=\"60\"}")));
  EXPECT_EQ(5, Value(text, StrCat(name, "_bucket{le=\"+Inf\"}")));
  EXPECT_EQ(5, Value(text, StrCat(name, "_count")));
  EXPECT_THAT(text, HasSubstr(StrCat(name, "_sum 709.088\n")));
}

TEST_F(PrometheusMetricsTest, EveryBoundIsAnEdgeOfTheStatisticsBuckets) {
  // One value just below each bound: were a bound not an edge, its bucket
  // would leave the value out.
  StringVector scalars;
  StringVector histograms;
  PrometheusStatisticNames(&scalars, &histograms);
  std::map<GoogleString, int> decimals;
  for (const GoogleString& name : histograms) {
    decimals[name] = name.ends_with("_us") ? 1000000 : 1000;
  }
  const GoogleString text = Text();
  StringPieceVector lines;
  SplitStringPieceToVector(text, "\n", &lines, true);
  std::set<double> ms_bounds;
  std::set<double> us_bounds;
  for (StringPiece line : lines) {
    const size_t at = line.find("le=\"");
    if (at == StringPiece::npos || line.find("+Inf") != StringPiece::npos) {
      continue;
    }
    StringPiece bound = line.substr(at + 4);
    bound = bound.substr(0, bound.find('"'));
    double seconds = 0;
    ASSERT_TRUE(StringToDouble(GoogleString(bound), &seconds));
    if (line.find("html_response_duration") != StringPiece::npos) {
      us_bounds.insert(std::round(seconds * 1e6));
    } else {
      ms_bounds.insert(std::round(seconds * 1e3));
    }
  }
  for (const auto& [name, scale] : decimals) {
    Histogram* histogram = stats_->GetHistogram(name);
    std::set<double> edges;
    for (int i = 0; i < histogram->NumBuckets(); ++i) {
      edges.insert(histogram->BucketLimit(i));
    }
    for (double bound : scale == 1000000 ? us_bounds : ms_bounds) {
      EXPECT_EQ(1u, edges.count(bound)) << name << " " << bound;
    }
  }
}

TEST_F(PrometheusMetricsTest, AStatisticThatIsNotThereIsLeftOut) {
  SimpleStats few(threads_.get());
  few.AddVariable("cache_hits")->Add(4);
  const GoogleString text = Text(&few);
  EXPECT_EQ(
      4, Value(text,
               "pagespeed_module_http_cache_lookups_total{result=\"hit\"}"));
  EXPECT_THAT(text, Not(HasSubstr("result=\"miss\"")));
  EXPECT_THAT(text, Not(HasSubstr("start_time")));
  EXPECT_THAT(text, Not(HasSubstr("histogram")));
}

// The series of the answer without the common prefix; of a histogram only its
// count.
std::set<GoogleString> SeriesNames(const GoogleString& text) {
  const StringPiece kPrefix("pagespeed_module_");
  std::set<GoogleString> names;
  StringPieceVector lines;
  SplitStringPieceToVector(text, "\n", &lines, true);
  for (StringPiece line : lines) {
    if (!line.starts_with(kPrefix) || line.find("_info{") != StringPiece::npos ||
        line.find("_bucket{") != StringPiece::npos ||
        line.find("_sum") != StringPiece::npos) {
      continue;
    }
    line = line.substr(kPrefix.size(), line.rfind(' ') - kPrefix.size());
    names.insert(GoogleString(line));
  }
  return names;
}

// What a server never counts is absent, not 0, as the documentation says.
// When a server learns to count one of these, take it off its list here and
// add the server to the row.
TEST_F(PrometheusMetricsTest, AServerLeavesOutWhatItNeverCounts) {
  const std::set<GoogleString> all = SeriesNames(Text(stats_.get(), ""));
  auto missing = [&](StringPiece server) {
    const std::set<GoogleString> has = SeriesNames(Text(stats_.get(), server));
    std::set<GoogleString> out;
    for (const GoogleString& name : all) {
      if (has.count(name) == 0) out.insert(name);
    }
    return out;
  };
  EXPECT_THAT(missing("nginx"), ::testing::IsEmpty());
  EXPECT_THAT(missing("apache"), ::testing::IsEmpty());

  const std::set<GoogleString> iis = {
      "backend_first_byte_seconds_count",
      "html_cache_served_total{format=\"html\"}",
      "html_response_duration_seconds_count{outcome=\"served\","
      "client=\"any_agent\"}",
      "html_response_duration_seconds_count{outcome=\"served\","
      "client=\"other\"}",
      "html_responses_total{client=\"signed_agent\"}",
      "inplace_requests_total{result=\"not_rewritable\"}",
  };
  EXPECT_EQ(iis, missing("iis"));

  // Envoy: no in-place results, no optimizer, no HTML cache, no beacons.
  std::set<GoogleString> envoy = {"html_responses_total{client=\"signed_agent\"}"};
  for (const GoogleString& name : all) {
    for (StringPiece family :
         {"backend_first_byte_", "beacon_", "html_cache_",
          "html_response_duration_", "inplace_requests_",
          "optimizer_requests_", "optimizer_notifications_"}) {
      if (StringPiece(name).starts_with(family)) envoy.insert(name);
    }
  }
  EXPECT_EQ(envoy, missing("envoy"));
}

TEST(PrometheusLabelValueTest, Escapes) {
  EXPECT_EQ("www.example.com", PrometheusLabelValue("www.example.com"));
  EXPECT_EQ("a\\\\b\\\"c\\nd", PrometheusLabelValue("a\\b\"c\nd"));
  EXPECT_EQ("ab", PrometheusLabelValue("a\r\t\x7f\x01"
                                       "b"));
  EXPECT_EQ(GoogleString(128, 'x'),
            PrometheusLabelValue(GoogleString(300, 'x')));
  // The cut falls inside a two-byte character, which goes as a whole.
  EXPECT_EQ(GoogleString(127, 'x'),
            PrometheusLabelValue(StrCat(GoogleString(127, 'x'), "\xc3\xa9")));
}

}  // namespace
}  // namespace net_instaweb

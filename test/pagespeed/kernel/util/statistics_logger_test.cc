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

#include "pagespeed/kernel/util/statistics_logger.h"

#include <chrono>
#include <cstdlib>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/statistics_template.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

namespace {

const int64 kLoggingIntervalMs = 3 * Timer::kSecondMs;
const int64 kMaxLogfileSizeKb = 10;
const char kStatsLogFile[] = "mod_pagespeed_stats.log";
const char kTimestampVarName[] = "timestamp_";
const char kUnloggedVariable[] = "unlogged_variable_";

}  // namespace

class StatisticsLoggerTest : public ::testing::Test {
 protected:
  using VarMap = StatisticsLogger::VarMap;
  using VariableInfo = StatisticsLogger::VariableInfo;

  StatisticsLoggerTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(thread_system_->NewMutex(), MockTimer::kApr_5_2010_ms),
        handler_(thread_system_->NewMutex()),
        file_system_(thread_system_.get(), &timer_),
        stats_(thread_system_.get()),
        // Note: These unit tests don't need access to timestamp variable or
        // statistics. There are integration tests in
        // SharedMemStatisticsTestBase which test those interactions.
        logger_(kLoggingIntervalMs, kMaxLogfileSizeKb, kStatsLogFile,
                stats_.AddVariable(kTimestampVarName)->impl(), &handler_,
                &stats_, &file_system_, &timer_) {
    logger_.InitStatsForTest();
    // Another non-logged statistics.
    stats_.AddVariable(kUnloggedVariable);
  }

  ~StatisticsLoggerTest() override {}

  static void SetUpTestSuite() { HtmlKeywords::Init(); }

  void DumpConsoleVarsToWriter(int64 current_time_ms, Writer* writer) {
    logger_.DumpConsoleVarsToWriter(current_time_ms, writer);
  }

  static GoogleString CreateVariableDataResponse(bool has_unused_variable,
                                                 bool first) {
    GoogleString var_data;
    if (first) {
      var_data =
          "num_flushes: 300\n"
          "cache_hits: 400\n"
          "cache_misses: 500\n"
          "slurp_404_count: 600\n";
    } else {
      var_data =
          "num_flushes: 310\n"
          "cache_hits: 410\n"
          "cache_misses: 510\n"
          "slurp_404_count: 610\n";
    }
    if (has_unused_variable) {
      var_data += "random_unused_var: 700\n";
    }
    return var_data;
  }

  void CreateFakeLogfile(std::set<GoogleString>* var_titles, int64* start_time,
                         int64* end_time, int64* granularity_ms) {
    // Populate variable data.
    var_titles->insert("num_flushes");
    var_titles->insert("slurp_404_count");
    var_titles->insert("cache_hits");
    var_titles->insert("cache_misses");

    *start_time = MockTimer::kApr_5_2010_ms;
    *granularity_ms = kLoggingIntervalMs;
    *end_time = *start_time + 4 * (*granularity_ms);

    GoogleString var_data = CreateVariableDataResponse(false, true);

    GoogleString log;
    for (int64 time = *start_time; time < *end_time; time += *granularity_ms) {
      StrAppend(&log, "timestamp: ", Integer64ToString(time), "\n", var_data);
    }
    file_system_.WriteFile(kStatsLogFile, log, &handler_);
  }

  // Methods defined here to get around private access restrictions.
  void ParseDataFromReader(const std::set<GoogleString>& var_titles,
                           StatisticsLogfileReader* reader,
                           std::vector<int64>* list_of_timestamps,
                           VarMap* parsed_var_data) {
    logger_.ParseDataFromReader(var_titles, reader, list_of_timestamps,
                                parsed_var_data);
  }
  void ParseDataForGraphs(StatisticsLogfileReader* reader,
                          std::vector<int64>* list_of_timestamps,
                          VarMap* parsed_var_data) {
    logger_.ParseDataForGraphs(reader, list_of_timestamps, parsed_var_data);
  }
  void CheckTruncatedTail(const GoogleString& input, int64 base);

  void ParseVarDataIntoMap(
      StringPiece logfile_var_data,
      std::map<StringPiece, StringPiece>* parsed_var_data) {
    logger_.ParseVarDataIntoMap(logfile_var_data, parsed_var_data);
  }
  void PrintJSON(const std::vector<int64>& list_of_timestamps,
                 const VarMap& parsed_var_data, Writer* writer,
                 MessageHandler* message_handler) {
    logger_.PrintJSON(list_of_timestamps, parsed_var_data, writer,
                      message_handler);
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  MockMessageHandler handler_;
  MemFileSystem file_system_;
  SimpleStats stats_;
  StatisticsLogger logger_;
};

TEST_F(StatisticsLoggerTest, TestParseDataFromReader) {
  std::set<GoogleString> var_titles;
  int64 start_time;

  int64 end_time;

  int64 granularity_ms;
  CreateFakeLogfile(&var_titles, &start_time, &end_time, &granularity_ms);

  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(kStatsLogFile, &handler_);
  GoogleString output;
  StatisticsLogfileReader reader(log_file, start_time, end_time, granularity_ms,
                                 &handler_);
  std::vector<int64> list_of_timestamps;
  VarMap parsed_var_data;
  ParseDataFromReader(var_titles, &reader, &list_of_timestamps,
                      &parsed_var_data);
  // Test that the entire logfile was parsed correctly.
  EXPECT_EQ(4, parsed_var_data.size());
  EXPECT_EQ(4, list_of_timestamps.size());

  file_system_.Close(log_file, &handler_);
}

TEST_F(StatisticsLoggerTest, TestParseDataForGraphs) {
  std::set<GoogleString> var_titles;
  int64 start_time;

  int64 end_time;

  int64 granularity_ms;
  CreateFakeLogfile(&var_titles, &start_time, &end_time, &granularity_ms);
  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(kStatsLogFile, &handler_);
  StatisticsLogfileReader reader(log_file, start_time, end_time, granularity_ms,
                                 &handler_);
  std::vector<int64> list_of_timestamps;
  VarMap parsed_var_data;
  ParseDataForGraphs(&reader, &list_of_timestamps, &parsed_var_data);
  // Though the fake log file only contains 4 variables, the method should
  // still return all the variables needed by the graphs page with null as
  // place holders.
  //
  // THE NUMBER IS THE SIZE OF THE GRAPHS PAGE'S VARIABLE LIST, and it moves
  // whenever a counter is added to it (statistics_logger.cc, kGraphsVars --
  // NOT kOtherLoggedVars, which is the neighbouring list this comment first
  // named by mistake). It is written out rather than derived because that list
  // is file-local to the implementation; when it changes, this is the line
  // that says so, which is the intent -- a counter reaching the graphs page is
  // a user-visible surface change and should not slip in silently. Last moved
  // when the six variables for the sizes of optimized responses answered
  // from the optimizer's cache were added (three pairs of
  // ipro_daemon_served_*_bytes).
  EXPECT_EQ(112, parsed_var_data.size());
  EXPECT_EQ(4, list_of_timestamps.size());
  file_system_.Close(log_file, &handler_);
}

TEST_F(StatisticsLoggerTest, MissingVariableSerializesAsNullNotZero) {
  std::set<GoogleString> var_titles;
  int64 start_time;
  int64 end_time;
  int64 granularity_ms;
  CreateFakeLogfile(&var_titles, &start_time, &end_time, &granularity_ms);
  var_titles.insert(kUnloggedVariable);  // appears in no log segment.

  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(kStatsLogFile, &handler_);
  ASSERT_TRUE(log_file != nullptr);
  StatisticsLogfileReader reader(log_file, start_time, end_time, granularity_ms,
                                 &handler_);
  std::vector<int64> list_of_timestamps;
  VarMap parsed_var_data;
  ParseDataFromReader(var_titles, &reader, &list_of_timestamps,
                      &parsed_var_data);
  file_system_.Close(log_file, &handler_);

  ASSERT_EQ(4, list_of_timestamps.size());
  const VariableInfo& unlogged = parsed_var_data[kUnloggedVariable];
  ASSERT_EQ(4, unlogged.size());
  for (const auto& i : unlogged) {
    EXPECT_EQ("null", i);
  }
  const VariableInfo& flushes = parsed_var_data["num_flushes"];
  ASSERT_EQ(4, flushes.size());
  EXPECT_EQ("300", flushes[0]);
}

TEST_F(StatisticsLoggerTest, GraphsParseEmitsNullForMissingCounters) {
  std::set<GoogleString> var_titles;
  int64 start_time;
  int64 end_time;
  int64 granularity_ms;
  CreateFakeLogfile(&var_titles, &start_time, &end_time, &granularity_ms);
  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(kStatsLogFile, &handler_);
  ASSERT_TRUE(log_file != nullptr);
  StatisticsLogfileReader reader(log_file, start_time, end_time, granularity_ms,
                                 &handler_);
  std::vector<int64> list_of_timestamps;
  VarMap parsed_var_data;
  ParseDataForGraphs(&reader, &list_of_timestamps, &parsed_var_data);
  file_system_.Close(log_file, &handler_);

  ASSERT_EQ(4, list_of_timestamps.size());
  // cache_hits is a graphs variable (kGraphsVars) logged in every segment;
  // cache_expirations is a graphs variable that never appears in the fake
  // logfile. (num_flushes, though logged, is not in kGraphsVars, so
  // ParseDataForGraphs never touches it.)
  const VariableInfo& hits = parsed_var_data["cache_hits"];
  ASSERT_EQ(4, hits.size());
  EXPECT_EQ("400", hits[0]);
  const VariableInfo& expirations = parsed_var_data["cache_expirations"];
  ASSERT_EQ(4, expirations.size());
  for (const auto& expiration : expirations) {
    EXPECT_EQ("null", expiration);
  }
}

// Creates fake logfile data and tests that ReadNextDataBlock accurately
// extracts data from logfile-formatted text.
TEST_F(StatisticsLoggerTest, TestNextDataBlock) {
  // Note: We no longer write or read histograms, but we must still be able
  // to parse around them in old logfiles, so add for coverage.
  GoogleString histogram_data =
      "histogram#Html Time us Histogram"
      "#0.000000#5.000000#2.000000"
      "#10.000000#15.000000#1.000000"
      "#20.000000#25.000000#1.000000"
      "#100.000000#105.000000#1.000000"
      "#200.000000#205.000000#1.000000"
      "#1000.000000#1005.000000#1.000000"
      "#2000.000000#2005.000000#1.000000\n";
  int64 initial_timestamp = MockTimer::kApr_5_2010_ms;
  int64 start_time = initial_timestamp - Timer::kDayMs;
  int64 end_time = initial_timestamp + Timer::kDayMs;
  int64 granularity_ms = 5;
  GoogleString input;
  // Add two working cases.
  // Test without histogram.
  GoogleString first_var_data = "num_flushes: 300\n";
  StrAppend(&input, "timestamp: ", Integer64ToString(initial_timestamp), "\n",
            first_var_data);
  // Test with histogram.
  GoogleString second_var_data = StrCat("num_flushes: 305\n", histogram_data);
  StrAppend(&input, "timestamp: ", Integer64ToString(initial_timestamp + 20),
            "\n", second_var_data);

  // Add case that purposefully fails granularity requirements (The difference
  // between this timestamp and the previous one is only 2ms, whereas the
  // desired granularity is 5ms).
  const GoogleString third_var_data =
      StrCat("num_flushes: 310\n", histogram_data);
  StrAppend(&input, "timestamp: ", Integer64ToString(initial_timestamp + 22),
            "\n", third_var_data);

  // Add case that purposefully fails start_time requirements.
  StrAppend(&input,
            "timestamp: ", Integer64ToString(start_time - Timer::kDayMs), "\n",
            third_var_data);
  // Add case that purposefully fails end_time requirements.
  StrAppend(&input, "timestamp: ", Integer64ToString(end_time + Timer::kDayMs),
            "\n", third_var_data);
  // Add working case to make sure data output continues despite previous
  // requirements failing.
  StrAppend(&input, "timestamp: ", Integer64ToString(initial_timestamp + 50),
            "\n", third_var_data);
  StringPiece input_piece(input);
  GoogleString file_name;

  bool success = file_system_.WriteTempFile("/prefix/", input_piece, &file_name,
                                            &handler_);
  EXPECT_TRUE(success);

  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(file_name.c_str(), &handler_);
  GoogleString output;
  StatisticsLogfileReader reader(log_file, start_time, end_time, granularity_ms,
                                 &handler_);
  int64 timestamp = -1;
  // Test that the first data block is read correctly.
  success = reader.ReadNextDataBlock(&timestamp, &output);
  EXPECT_TRUE(success);
  EXPECT_EQ(first_var_data, output);
  EXPECT_EQ(initial_timestamp, timestamp);

  // Test that the second data block is read correctly.
  success = reader.ReadNextDataBlock(&timestamp, &output);
  EXPECT_TRUE(success);
  EXPECT_EQ(second_var_data, output);
  EXPECT_EQ(initial_timestamp + 20, timestamp);

  // Test that granularity, start_time, and end_time filters are working.
  success = reader.ReadNextDataBlock(&timestamp, &output);
  EXPECT_TRUE(success);
  EXPECT_EQ(third_var_data, output);
  EXPECT_EQ(initial_timestamp + 50, timestamp);

  file_system_.Close(log_file, &handler_);
}

// Regression test: when every logged timestamp lies outside the query
// window (typical right after an Apache restart, or when the operator
// queries a future window), ReadNextDataBlock used to walk past the last
// "timestamp: " marker, observe next_timestamp_pos == npos, assign
// offset = npos, and on the next loop iteration throw std::out_of_range
// from StringPiece::substr(npos). Uncaught, the throw terminated the
// Apache worker with SIGABRT. Verified in production on
// demo-httpd-1.1.modpagespeed.com on 2026-05-11.
TEST_F(StatisticsLoggerTest, ReadNextDataBlockAllOutOfRange) {
  const int64 base = MockTimer::kApr_5_2010_ms;
  GoogleString input;
  for (int i = 0; i < 3; ++i) {
    StrAppend(&input, "timestamp: ", Integer64ToString(base + i * 10), "\n",
              "num_flushes: ", Integer64ToString(i), "\n");
  }
  GoogleString file_name;
  ASSERT_TRUE(
      file_system_.WriteTempFile("/prefix/", input, &file_name, &handler_));
  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(file_name.c_str(), &handler_);
  ASSERT_TRUE(log_file != nullptr);

  // Query a window that starts long after every recorded timestamp.
  const int64 start_time = base + 1000 * Timer::kDayMs;
  const int64 end_time = start_time + Timer::kDayMs;
  const int64 granularity_ms = 5;
  StatisticsLogfileReader reader(log_file, start_time, end_time, granularity_ms,
                                 &handler_);

  // Draining the reader must return false cleanly, not throw.
  int64 timestamp = -1;
  GoogleString output;
  EXPECT_NO_THROW({
    bool success = reader.ReadNextDataBlock(&timestamp, &output);
    EXPECT_FALSE(success);
  });

  file_system_.Close(log_file, &handler_);
}

// Higher-level regression test that mirrors the production crash path:
// AdminSite::ConsoleJsonHandler -> StatisticsLogger::DumpJSON with a
// time range that lies entirely past the end of the statistics log.
TEST_F(StatisticsLoggerTest, DumpJsonRangeAfterAllEntriesDoesNotThrow) {
  GoogleString log;
  const int64 base = MockTimer::kApr_5_2010_ms;
  for (int i = 0; i < 3; ++i) {
    StrAppend(&log, "timestamp: ", Integer64ToString(base + i * 10), "\n",
              "num_flushes: ", Integer64ToString(i), "\n");
  }
  ASSERT_TRUE(file_system_.WriteFile(kStatsLogFile, log, &handler_));

  std::set<GoogleString> var_titles;
  var_titles.insert("num_flushes");
  const int64 start_time = base + 1000 * Timer::kDayMs;
  const int64 end_time = start_time + Timer::kDayMs;

  GoogleString json_dump;
  StringWriter writer(&json_dump);
  EXPECT_NO_THROW(logger_.DumpJSON(true /* show_graphs */, var_titles,
                                   start_time, end_time, kLoggingIntervalMs,
                                   &writer, &handler_));
  // Output should still be parseable JSON.
  Json::Value parsed;
  Json::CharReaderBuilder reader_builder;
  std::string errs;
  std::stringstream ss(json_dump);
  EXPECT_TRUE(Json::parseFromStream(reader_builder, ss, &parsed, &errs))
      << json_dump;
}

// Records skipped by the time filter after the first one must not cause the
// reader to jump over a short valid record that follows them.
TEST_F(StatisticsLoggerTest, ReadNextDataBlockSkippedRecordsKeepShortValid) {
  const int64 base = MockTimer::kApr_5_2010_ms;
  GoogleString input;
  StrAppend(&input, "timestamp: 1\nx: 1\n");
  StrAppend(&input, "timestamp: 2\nx: 2\n");
  StrAppend(&input, "timestamp: ", Integer64ToString(base), "\nx: 3\n");
  StrAppend(&input, "timestamp: ", Integer64ToString(base + 10), "\nx: 4\n");
  GoogleString file_name;
  ASSERT_TRUE(
      file_system_.WriteTempFile("/prefix/", input, &file_name, &handler_));
  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(file_name.c_str(), &handler_);
  ASSERT_TRUE(log_file != nullptr);

  StatisticsLogfileReader reader(log_file, base, base + Timer::kDayMs,
                                 0 /* granularity_ms */, &handler_);
  int64 timestamp = -1;
  GoogleString output;
  ASSERT_TRUE(reader.ReadNextDataBlock(&timestamp, &output));
  EXPECT_EQ(base, timestamp);
  EXPECT_EQ("x: 3\n", output);
  ASSERT_TRUE(reader.ReadNextDataBlock(&timestamp, &output));
  EXPECT_EQ(base + 10, timestamp);
  EXPECT_EQ("x: 4\n", output);
  EXPECT_FALSE(reader.ReadNextDataBlock(&timestamp, &output));

  file_system_.Close(log_file, &handler_);
}

// A log whose last line is "timestamp: <digits>" with no trailing newline (a
// writer that stopped mid-dump) must not make the reader spin. The partial
// record has no data block, so it is dropped; complete records before it are
// still returned.
TEST_F(StatisticsLoggerTest, ReadNextDataBlockTruncatedTimestampDropsPartial) {
  const int64 base = MockTimer::kApr_5_2010_ms;
  const GoogleString complete =
      StrCat("timestamp: ", Integer64ToString(base), "\nnum_flushes: 1\n");
  // A partial record that passes the filters, and one that falls before the
  // start time (which makes the reader skip it rather than return it).
  CheckTruncatedTail(
      StrCat(complete, "timestamp: ", Integer64ToString(base + 100)), base);
  CheckTruncatedTail(StrCat(complete, "timestamp: 5"), base);
}

void StatisticsLoggerTest::CheckTruncatedTail(const GoogleString& input,
                                              int64 base) {
  GoogleString file_name;
  ASSERT_TRUE(
      file_system_.WriteTempFile("/prefix/", input, &file_name, &handler_));
  FileSystem::InputFile* log_file =
      file_system_.OpenInputFile(file_name.c_str(), &handler_);
  ASSERT_TRUE(log_file != nullptr);

  StatisticsLogfileReader reader(log_file, base, base + Timer::kDayMs,
                                 0 /* granularity_ms */, &handler_);
  // Run the reads on a helper thread so a non-terminating reader fails the
  // test instead of hanging it.
  auto done = std::async(std::launch::async, [&reader]() {
    int count = 0;
    int64 timestamp = -1;
    GoogleString output;
    while (count < 10 && reader.ReadNextDataBlock(&timestamp, &output)) {
      ++count;
    }
    return count;
  });
  if (done.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
    ADD_FAILURE() << "ReadNextDataBlock did not terminate";
    fflush(stdout);
    std::_Exit(1);
  }
  EXPECT_EQ(1, done.get());

  file_system_.Close(log_file, &handler_);
}

// A corrupted line without the ": " separator, or ending exactly at the
// separator, is skipped without disturbing the other lines.
TEST_F(StatisticsLoggerTest, ParseVarDataSkipsMalformedLines) {
  std::map<StringPiece, StringPiece> parsed_var_data;
  GoogleString var_data =
      "num_flushes: 3\n"
      "no_separator_here\n"
      "ends_at_colon:\n"
      "ends_at_colon_space: \n"
      "cache_hits: 7\n"
      "truncated_tail:";
  EXPECT_NO_THROW(ParseVarDataIntoMap(var_data, &parsed_var_data));
  ASSERT_NE(parsed_var_data.end(), parsed_var_data.find("num_flushes"));
  EXPECT_EQ("3", parsed_var_data["num_flushes"]);
  ASSERT_NE(parsed_var_data.end(), parsed_var_data.find("cache_hits"));
  EXPECT_EQ("7", parsed_var_data["cache_hits"]);
  ASSERT_NE(parsed_var_data.end(), parsed_var_data.find("ends_at_colon_space"));
  EXPECT_EQ("", parsed_var_data["ends_at_colon_space"]);
  EXPECT_EQ(parsed_var_data.end(), parsed_var_data.find("no_separator_here"));
  EXPECT_EQ(parsed_var_data.end(), parsed_var_data.find("ends_at_colon"));
  EXPECT_EQ(parsed_var_data.end(), parsed_var_data.find("truncated_tail"));
}

// Creates fake logfile data and tests that the data containing the variable
// timeseries information is accurately parsed.
TEST_F(StatisticsLoggerTest, TestParseVarData) {
  std::map<StringPiece, StringPiece> parsed_var_data;
  GoogleString var_data = CreateVariableDataResponse(true, true);

  ParseVarDataIntoMap(var_data, &parsed_var_data);

  // All 5 variables get set in parsed_var_data.
  EXPECT_EQ(5, parsed_var_data.size());
  EXPECT_NE(parsed_var_data.end(), parsed_var_data.find("num_flushes"));
  EXPECT_NE(parsed_var_data.end(), parsed_var_data.find("cache_hits"));
  EXPECT_NE(parsed_var_data.end(), parsed_var_data.find("cache_misses"));
  EXPECT_NE(parsed_var_data.end(), parsed_var_data.find("slurp_404_count"));
  // Including random_unused_var, which we won't care about.
  EXPECT_NE(parsed_var_data.end(), parsed_var_data.find("random_unused_var"));

  // Variables not in the log do not get added.
  EXPECT_EQ(parsed_var_data.end(), parsed_var_data.find("not_a_variable"));

  // Test that map correctly adds data on initial run.
  EXPECT_EQ("300", parsed_var_data["num_flushes"]);

  // Test that map is updated correctly when new data is added.
  GoogleString var_data_2 = CreateVariableDataResponse(true, false);
  parsed_var_data.clear();
  ParseVarDataIntoMap(var_data_2, &parsed_var_data);
  EXPECT_EQ("310", parsed_var_data["num_flushes"]);
}

// Using fake logfile, make sure JSON output is not malformed.
TEST_F(StatisticsLoggerTest, NoMalformedJson) {
  std::set<GoogleString> var_titles;
  int64 start_time;

  int64 end_time;

  int64 granularity_ms;
  CreateFakeLogfile(&var_titles, &start_time, &end_time, &granularity_ms);

  GoogleString json_dump;
  StringWriter writer(&json_dump);
  logger_.DumpJSON(false, var_titles, start_time, end_time, granularity_ms,
                   &writer, &handler_);

  GoogleString json_dump_graphs;
  StringWriter writer_graphs(&json_dump_graphs);
  logger_.DumpJSON(true, var_titles, start_time, end_time, granularity_ms,
                   &writer_graphs, &handler_);

  Json::Value complete_json;
  Json::CharReaderBuilder reader;
  std::string errs;
  std::stringstream ss_dump(json_dump);
  EXPECT_TRUE(Json::parseFromStream(reader, ss_dump, &complete_json, &errs))
      << json_dump;
  std::stringstream ss_dump_graphs(json_dump_graphs);
  EXPECT_TRUE(
      Json::parseFromStream(reader, ss_dump_graphs, &complete_json, &errs))
      << json_dump_graphs;
}

TEST_F(StatisticsLoggerTest, Escaping) {
  // Make sure we do proper escaping of variable names. Not
  // escaping them from HTML can cause an XSS when IE6
  // missniffs, while escaping for JSON is just pedantic
  std::set<GoogleString> var_titles;
  var_titles.insert("<bo_o>\\");
  int64 start_time;

  int64 end_time;

  int64 granularity_ms;
  CreateFakeLogfile(&var_titles, &start_time, &end_time, &granularity_ms);

  GoogleString json_dump;
  StringWriter writer(&json_dump);
  logger_.DumpJSON(false, var_titles, start_time, end_time, granularity_ms,
                   &writer, &handler_);
  EXPECT_NE(GoogleString::npos, json_dump.find("&lt;bo_o&gt;\\\\"))
      << json_dump;
}

// Make sure we return sensible results when there is data missing from log.
// This is not just to deal with data corruption, but any time the set of
// logged variables changes.
TEST_F(StatisticsLoggerTest, ConsistentNumberArgs) {
  // foo and bar only recorded at certain timestamps.
  file_system_.WriteFile(kStatsLogFile,
                         "timestamp: 1000\n"
                         "cache_hits: 5\n"
                         "timestamp: 2000\n"
                         "foo: 2\n"
                         "bar: 20\n"
                         "timestamp: 3000\n"
                         "bar: 30\n"
                         "cache_hits: 1\n"
                         "timestamp: 4000\n"
                         "foo: 4\n",
                         &handler_);

  GoogleString json_dump;
  StringWriter writer(&json_dump);

  std::set<GoogleString> var_titles;
  var_titles.insert("foo");
  var_titles.insert("bar");
  logger_.DumpJSON(false, var_titles, 1000, 4000, 1000, &writer, &handler_);

  // The notable check here is that all the arrays are the same length.
  // Timestamps 1000 and 4000 have no "bar" reading, and 1000 and 3000 have
  // no "foo" reading; those slots serialize as null, not an invented 0.
  EXPECT_EQ(
      "{\"timestamps\": [1000, 2000, 3000, 4000],\"variables\": {"
      "\"bar\": [null, 20, 30, null],"
      "\"foo\": [null, 2, null, 4]}}",
      json_dump);

  GoogleString json_dump_graphs;
  StringWriter writer_graphs(&json_dump_graphs);
  logger_.DumpJSON(true, var_titles, 1000, 4000, 1000, &writer_graphs,
                   &handler_);
  EXPECT_THAT(json_dump_graphs,
              ::testing::HasSubstr("\"timestamps\": [1000, 2000, 3000, 4000]"));
  EXPECT_THAT(json_dump_graphs,
              ::testing::HasSubstr("\"cache_hits\": [5, null, 1, null]"));
}

TEST_F(StatisticsLoggerTest, FromStats) {
  stats_.GetVariable(kUnloggedVariable)->Add(2300);
  stats_.GetVariable("num_flushes")->Add(300);

  GoogleString logger_output;
  StringWriter logger_writer(&logger_output);
  DumpConsoleVarsToWriter(MockTimer::kApr_5_2010_ms, &logger_writer);

  std::vector<StringPiece> lines;
  SplitStringPieceToVector(logger_output, "\n", &lines, true);
  ASSERT_LE(2, lines.size());
  EXPECT_EQ("timestamp: 1270493486000", lines[0]);
  for (size_t i = 1; i < lines.size(); ++i) {
    std::vector<StringPiece> parts;
    SplitStringPieceToVector(lines[i], ":", &parts, false);
    ASSERT_EQ(2, parts.size()) << lines[i];

    StringPiece name = parts[0];
    int64 value;
    TrimWhitespace(&parts[1]);
    ASSERT_TRUE(StringToInt64(parts[1], &value)) << parts[1];

    EXPECT_EQ(value, stats_.GetVariable(name)->Get());
  }
}

// The inline script savings are written to the log, so a reader of the log
// gets values for them and not gaps.
TEST_F(StatisticsLoggerTest, InlineScriptSavingsAreLogged) {
  stats_.GetVariable("javascript_inline_total_bytes_saved")->Add(1234);
  stats_.GetVariable("javascript_inline_total_original_bytes")->Add(5678);
  GoogleString logged;
  StringWriter writer(&logged);
  DumpConsoleVarsToWriter(MockTimer::kApr_5_2010_ms, &writer);
  EXPECT_THAT(logged, ::testing::HasSubstr(
                          "javascript_inline_total_bytes_saved: 1234"));
  EXPECT_THAT(logged, ::testing::HasSubstr(
                          "javascript_inline_total_original_bytes: 5678"));
}

TEST_F(StatisticsLoggerTest, LogfileTrimming) {
  const int64 kMaxLogfileSizeBytes = kMaxLogfileSizeKb * 1024;

  // Logfile does not exist.
  EXPECT_EQ(0, file_system_.num_output_file_opens());
  EXPECT_TRUE(file_system_.Exists(kStatsLogFile, &handler_).is_false());

  // Data is written to logfile.
  timer_.AdvanceMs(2 * kLoggingIntervalMs);
  logger_.UpdateAndDumpIfRequired();
  // Test that we actually wrote out to logfile.
  EXPECT_EQ(1, file_system_.num_output_file_opens());
  int64 log_size_bytes;
  EXPECT_TRUE(file_system_.Size(kStatsLogFile, &log_size_bytes, &handler_));
  // Note: This could fail if one dump becomes larger than
  // kMaxLogfileSizeBytes or when we move to rotated logs.
  EXPECT_LT(0, log_size_bytes);
  EXPECT_GE(kMaxLogfileSizeBytes, log_size_bytes);

  int64 logs_to_overflow = kMaxLogfileSizeBytes / log_size_bytes + 1;
  for (int i = 0; i < logs_to_overflow * 10; ++i) {
    timer_.AdvanceMs(2 * kLoggingIntervalMs);
    logger_.UpdateAndDumpIfRequired();
    // Test that we actually wrote out to logfile.
    EXPECT_EQ(i + 2, file_system_.num_output_file_opens());
    // Test that the logfile never gets too big.
    if (file_system_.Exists(kStatsLogFile, &handler_).is_true()) {
      int64 size_bytes;
      EXPECT_TRUE(file_system_.Size(kStatsLogFile, &size_bytes, &handler_));
      EXPECT_GE(kMaxLogfileSizeBytes, size_bytes);
    }
  }
}

}  // namespace net_instaweb

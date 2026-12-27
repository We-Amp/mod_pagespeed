// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/file_key_directory_cache.h"

#include <cstdarg>
#include <memory>

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

// 43 'A's are base64url for 32 zero bytes: a structurally valid Ed25519 key.
const char kKeyA[] =
    "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"a\","
    "\"x\":\"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\"}]}";
const char kKeyB[] =
    "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"b\","
    "\"x\":\"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\"}]}";
const char kPath[] = "/etc/keys.json";

// The in-memory file system with two things a real one does: a reported
// size that is the file's allocation rather than its length (set_size_extra),
// and an open that fails and says so (set_fail_opens).
class TestFileSystem : public MemFileSystem {
 public:
  TestFileSystem(ThreadSystem* threads, Timer* timer)
      : MemFileSystem(threads, timer) {}

  void set_size_extra(int64 extra) { size_extra_ = extra; }
  void set_fail_opens(bool fail) { fail_opens_ = fail; }

  bool Size(const StringPiece& path, int64* size,
            MessageHandler* handler) const override {
    if (!MemFileSystem::Size(path, size, handler)) return false;
    *size += size_extra_;
    return true;
  }

  InputFile* OpenInputFile(const char* filename,
                           MessageHandler* handler) override {
    if (fail_opens_) {
      ++failed_opens_;
      handler->Message(kError, "opening input file %s: permission denied",
                       filename);
      return nullptr;
    }
    return MemFileSystem::OpenInputFile(filename, handler);
  }

  int failed_opens() const { return failed_opens_; }

 private:
  int64 size_extra_ = 0;
  bool fail_opens_ = false;
  int failed_opens_ = 0;
};

// Counts the errors it is given.
class ErrorCountingHandler : public NullMessageHandler {
 public:
  int errors() const { return errors_; }

 protected:
  void MessageVImpl(MessageType type, const char* /*msg*/,
                    va_list /*args*/) override {
    if (type == kError) ++errors_;
  }
  void MessageSImpl(MessageType type,
                    const GoogleString& /*message*/) override {
    if (type == kError) ++errors_;
  }

 private:
  int errors_ = 0;
};

class FileKeyDirectoryCacheTest : public testing::Test {
 protected:
  FileKeyDirectoryCacheTest()
      : timer_(threads_.NewMutex(), MockTimer::kApr_5_2010_ms),
        fs_(&threads_, &timer_),
        cache_(256 * 1024) {}

  void WriteKeys(const char* doc) {
    ASSERT_TRUE(fs_.WriteFile(kPath, doc, &handler_));
  }

  KeyLookupResult::Status Lookup(StringPiece kid) {
    return Get()->GetKey("", kid, 0).status;
  }

  std::shared_ptr<StaticKeyDirectory> Get() {
    return cache_.Get(&fs_, timer_.NowMs(), kPath, &handler_);
  }

  void AdvancePastRecheckInterval() {
    timer_.AdvanceMs(FileKeyDirectoryCache::kRecheckIntervalMs);
  }

  NullThreadSystem threads_;
  MockTimer timer_;
  TestFileSystem fs_;
  NullMessageHandler handler_;
  FileKeyDirectoryCache cache_;
};

TEST_F(FileKeyDirectoryCacheTest, UnchangedFileIsReadOnce) {
  WriteKeys(kKeyA);
  fs_.ClearStats();
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  }
  EXPECT_EQ(1, fs_.num_input_file_opens());
}

TEST_F(FileKeyDirectoryCacheTest, UnchangedFileIsStattedOnlyAfterInterval) {
  // Between changes the stat is the only cost left, so it is also skipped
  // until the recheck interval has passed.
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  fs_.ClearStats();
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  }
  EXPECT_EQ(0, fs_.num_input_file_stats());
  EXPECT_EQ(0, fs_.num_input_file_opens());

  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  EXPECT_EQ(1, fs_.num_input_file_stats());
  EXPECT_EQ(0, fs_.num_input_file_opens());
}

TEST_F(FileKeyDirectoryCacheTest, ChangeWithinIntervalIsNotSeenUntilItPasses) {
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));

  // The change lands inside the recheck interval, with one millisecond left
  // on it: the lookup reuses the last result without touching the file, so
  // the change is invisible.
  timer_.AdvanceMs(FileKeyDirectoryCache::kRecheckIntervalMs - 1);
  WriteKeys(kKeyB);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));

  // One millisecond later the interval has passed, the file is stat'ed
  // again, and the new modification time is seen.
  timer_.AdvanceMs(1);
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("b"));
}

TEST_F(FileKeyDirectoryCacheTest, ChangedFileIsReadAgain) {
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  // Same size, later modification time.
  AdvancePastRecheckInterval();
  WriteKeys(kKeyB);
  fs_.ClearStats();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("b"));
  EXPECT_EQ(1, fs_.num_input_file_opens());
}

TEST_F(FileKeyDirectoryCacheTest, ResizedFileIsReadAgain) {
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  // Same modification time (the file was rewritten at the same instant),
  // different size.
  WriteKeys("{}");
  AdvancePastRecheckInterval();
  fs_.ClearStats();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(1, fs_.num_input_file_opens());
}

TEST_F(FileKeyDirectoryCacheTest, RemovedFileYieldsEmptyDirectory) {
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  ASSERT_TRUE(fs_.RemoveFile(kPath, &handler_));
  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  // And it is picked up again once it is back and the interval has passed.
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
}

TEST_F(FileKeyDirectoryCacheTest, MissingFileIsRememberedForTheInterval) {
  // A file that never existed fails closed, and within the recheck interval
  // the absence itself is remembered rather than stat'ed again.
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
}

TEST_F(FileKeyDirectoryCacheTest, OversizedFileYieldsEmptyDirectory) {
  FileKeyDirectoryCache small_cache(16);
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            small_cache.Get(&fs_, timer_.NowMs(), kPath, &handler_)
                ->GetKey("", "a", 0)
                .status);
}

TEST_F(FileKeyDirectoryCacheTest, OversizedFileIsNotReopened) {
  // A file whose capped read fails and whose reported size is above the cap
  // is too large: a definite answer for this modification time and size.
  // After the one read that found out, it is not opened again at every
  // recheck interval.
  FileKeyDirectoryCache small_cache(16);
  WriteKeys(kKeyA);
  fs_.ClearStats();
  EXPECT_EQ(KeyLookupResult::kNotFound,
            small_cache.Get(&fs_, timer_.NowMs(), kPath, &handler_)
                ->GetKey("", "a", 0)
                .status);
  EXPECT_EQ(1, fs_.num_input_file_opens());
  fs_.ClearStats();
  for (int i = 0; i < 3; ++i) {
    AdvancePastRecheckInterval();
    EXPECT_EQ(KeyLookupResult::kNotFound,
              small_cache.Get(&fs_, timer_.NowMs(), kPath, &handler_)
                  ->GetKey("", "a", 0)
                  .status);
  }
  EXPECT_EQ(0, fs_.num_input_file_opens());
}

TEST_F(FileKeyDirectoryCacheTest, AllocatedSizeAboveTheCapStillLoadsTheKeys) {
  // A file system may report a file's allocation as its size, which can be
  // well above its length. The cap is on the content: a key file within it
  // loads whatever size is reported.
  fs_.set_size_extra(4 * 1024 * 1024);
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  // And a change is still picked up.
  AdvancePastRecheckInterval();
  WriteKeys(kKeyB);
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("b"));
}

TEST_F(FileKeyDirectoryCacheTest, UnreadableFileIsReportedOncePerFileState) {
  // A file that stays unreadable is tried again every interval, but the
  // failure is reported once, not at every try. A change to the file makes
  // the next failure news again.
  ErrorCountingHandler counting;
  WriteKeys(kKeyA);
  fs_.set_fail_opens(true);
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(KeyLookupResult::kNotFound,
              cache_.Get(&fs_, timer_.NowMs(), kPath, &counting)
                  ->GetKey("", "a", 0)
                  .status);
    AdvancePastRecheckInterval();
  }
  EXPECT_EQ(4, fs_.failed_opens());
  EXPECT_EQ(1, counting.errors());

  fs_.set_fail_opens(false);
  WriteKeys(kKeyB);
  fs_.set_fail_opens(true);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            cache_.Get(&fs_, timer_.NowMs(), kPath, &counting)
                ->GetKey("", "b", 0)
                .status);
  EXPECT_EQ(2, counting.errors());

  // Readable again: the keys load at the next try.
  fs_.set_fail_opens(false);
  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kFound,
            cache_.Get(&fs_, timer_.NowMs(), kPath, &counting)
                ->GetKey("", "b", 0)
                .status);
  EXPECT_EQ(2, counting.errors());
}

TEST_F(FileKeyDirectoryCacheTest, FailedReadIsRetriedAfterTheInterval) {
  // The file is there (it can be stat'ed) but cannot be opened, as during a
  // short permission or storage problem. That yields no keys, but it is not
  // an answer about the file's content: once the file can be read again the
  // keys are picked up at the next recheck, although the file's modification
  // time and size never changed.
  WriteKeys(kKeyA);
  fs_.Disable();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  fs_.Enable();

  // Within the interval the failure is remembered: the file is not touched.
  fs_.ClearStats();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(0, fs_.num_input_file_stats());
  EXPECT_EQ(0, fs_.num_input_file_opens());

  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  EXPECT_EQ(1, fs_.num_input_file_opens());
}

TEST_F(FileKeyDirectoryCacheTest, FailedReadDropsThePreviousKeys) {
  // A read that fails after a change never keeps serving the keys of the
  // previous content: a key that was removed must stop verifying.
  WriteKeys(kKeyA);
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("a"));
  AdvancePastRecheckInterval();
  WriteKeys(kKeyB);
  fs_.Disable();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("b"));
  fs_.Enable();
  AdvancePastRecheckInterval();
  EXPECT_EQ(KeyLookupResult::kNotFound, Lookup("a"));
  EXPECT_EQ(KeyLookupResult::kFound, Lookup("b"));
}

TEST_F(FileKeyDirectoryCacheTest, NoPathOrFileSystemYieldsEmptyDirectory) {
  EXPECT_EQ(KeyLookupResult::kNotFound,
            cache_.Get(&fs_, timer_.NowMs(), "", &handler_)
                ->GetKey("", "a", 0)
                .status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            cache_.Get(nullptr, timer_.NowMs(), kPath, &handler_)
                ->GetKey("", "a", 0)
                .status);
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

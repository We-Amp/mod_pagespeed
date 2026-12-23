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

// Unit-test the in-memory filesystem

#include <memory>

#include "test/pagespeed/kernel/base/mem_file_system.h"

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "test/pagespeed/kernel/base/file_system_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"

namespace net_instaweb {

class MemFileSystemTest : public FileSystemTest {
 protected:
  MemFileSystemTest()
      : thread_system_(new NullThreadSystem),
        timer_(thread_system_->NewMutex(), 0),
        mem_file_system_(thread_system_.get(), &timer_) {
    mem_file_system_.set_advance_time_on_update(true, &timer_);
  }
  void DeleteRecursively(const StringPiece& filename) override {
    mem_file_system_.Clear();
  }
  FileSystem* file_system() override { return &mem_file_system_; }
  Timer* timer() override { return &timer_; }
  virtual GoogleString test_tmpdir() { return GTestTempDir(); }

  int FileSize(StringPiece contents) const override {
    return FileContentSize(contents);
  }

  int DefaultDirSize() const override { return 0; }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  MemFileSystem mem_file_system_;

 private:
  MemFileSystemTest(const MemFileSystemTest&) = delete;
  MemFileSystemTest& operator=(const MemFileSystemTest&) = delete;
};

// Write a named file, then read it.
TEST_F(MemFileSystemTest, TestWriteRead) { TestWriteRead(); }

// Write a temp file, then read it.
TEST_F(MemFileSystemTest, TestTemp) { TestTemp(); }

// Write a temp file, close it, append to it, then read it.
TEST_F(MemFileSystemTest, TestAppend) { TestAppend(); }

// Write a temp file, rename it, then read it.
TEST_F(MemFileSystemTest, TestRename) { TestRename(); }

TEST_F(MemFileSystemTest, TestRenameReplace) { TestRenameReplace(); }

// Write a file and successfully delete it.
TEST_F(MemFileSystemTest, TestRemove) { TestRemove(); }

// Write a file and check that it exists.
TEST_F(MemFileSystemTest, TestExists) { TestExists(); }

// Create a file along with its directory which does not exist.
TEST_F(MemFileSystemTest, TestCreateFileInDir) { TestCreateFileInDir(); }

// Make a directory and check that files may be placed in it.
TEST_F(MemFileSystemTest, TestMakeDir) { TestMakeDir(); }

// Create a directory and verify removing it.
TEST_F(MemFileSystemTest, TestRemoveDir) { TestRemoveDir(); }

// We intentionally do not test TestIsDir, TestRecursivelyMakeDir*

#ifdef _WIN32
// The directories are made on the drive the path names, whatever the current
// drive is.
TEST_F(MemFileSystemTest, RecursivelyMakeDirKeepsTheDrive) {
  // The common code: MemFileSystem has an empty one of its own.
  ASSERT_TRUE(mem_file_system_.FileSystem::RecursivelyMakeDir("Q:/logs/site",
                                                              &handler_));
  EXPECT_TRUE(file_system()->Exists("Q:/logs/", &handler_).is_true());
  EXPECT_TRUE(file_system()->Exists("Q:/logs/site/", &handler_).is_true());
  EXPECT_TRUE(file_system()->Exists("/logs/", &handler_).is_false());
}
#endif

TEST_F(MemFileSystemTest, TestListContents) { TestListContents(); }

TEST_F(MemFileSystemTest, TestAtime) { TestAtime(); }

TEST_F(MemFileSystemTest, TestMtime) { TestMtime(); }

TEST_F(MemFileSystemTest, TestMtimeWithAtimeDisabled) {
  mem_file_system_.set_atime_enabled(false);
  TestMtime();
}

TEST_F(MemFileSystemTest, MtimeAtimeAcrossRename) {
  const int kCurrentTimeSec = 12345;
  mem_file_system_.set_advance_time_on_update(false, &timer_);
  timer_.SetTimeMs(kCurrentTimeSec * Timer::kSecondMs);
  ASSERT_TRUE(
      file_system()->WriteFileAtomic("my.file", "hello, world", &handler_));
  int64 mtime_sec = 0, atime_sec = 0;
  ASSERT_TRUE(file_system()->Mtime("my.file", &mtime_sec, &handler_));
  EXPECT_EQ(kCurrentTimeSec, mtime_sec);
  ASSERT_TRUE(file_system()->Atime("my.file", &atime_sec, &handler_));
  EXPECT_EQ(kCurrentTimeSec, atime_sec);
}

TEST_F(MemFileSystemTest, TestDirInfo) { TestDirInfo(); }

TEST_F(MemFileSystemTest, TestSizeOld) {
  // Since we don't have directories, we need to do a slightly
  // different size test.
  GoogleString filename1 = "file-in-dir.txt";
  GoogleString filename2 = "another-file-in-dir.txt";
  GoogleString content1 = "12345";
  GoogleString content2 = "1234567890";
  ASSERT_TRUE(file_system()->WriteFile(filename1.c_str(), content1, &handler_));
  ASSERT_TRUE(file_system()->WriteFile(filename2.c_str(), content2, &handler_));
  int64 size;

  EXPECT_TRUE(file_system()->Size(filename1, &size, &handler_));
  EXPECT_EQ(5, size);
  EXPECT_TRUE(file_system()->Size(filename2, &size, &handler_));
  EXPECT_EQ(10, size);
}

// Since this filesystem doesn't support directories, we skip these tests:
// TestIsDir
// TestRecursivelyMakeDir
// TestRecursivelyMakeDir_NoPermission
// TestRecursivelyMakeDir_FileInPath

namespace {

// Fails Size and Atime, or only Atime, for one named path, as a real
// filesystem does when the file is removed between the directory listing
// and the stat calls of a directory walk.
class StatFailsForOneFile : public MemFileSystem {
 public:
  using MemFileSystem::MemFileSystem;

  void set_stat_failure(const GoogleString& path) { failing_path_ = path; }

  void set_atime_failure(const GoogleString& path) {
    atime_failing_path_ = path;
  }

  bool Size(const StringPiece& path, int64* size,
            MessageHandler* handler) const override {
    if (path == failing_path_) {
      return false;
    }
    return MemFileSystem::Size(path, size, handler);
  }

  bool Atime(const StringPiece& path, int64* timestamp_sec,
             MessageHandler* handler) override {
    if (path == failing_path_ || path == atime_failing_path_) {
      return false;
    }
    return MemFileSystem::Atime(path, timestamp_sec, handler);
  }

 private:
  GoogleString failing_path_;
  GoogleString atime_failing_path_;
};

}  // namespace

// A file whose stat fails mid-traversal must be skipped, not recorded with
// uninitialized size and access time: that info feeds cache-cleaning
// decisions.
TEST(MemFileSystemStatTest, GetDirInfoSkipsFilesThatCannotBeStatted) {
  NullThreadSystem thread_system;
  MockTimer timer(thread_system.NewMutex(), 0);
  StatFailsForOneFile fs(&thread_system, &timer);
  fs.set_advance_time_on_update(true, &timer);
  GoogleMessageHandler handler;

  const GoogleString dir = StrCat(GTestTempDir(), "/stat_fail");
  const GoogleString survivor = StrCat(dir, "/survivor");
  const GoogleString removed = StrCat(dir, "/removed");
  ASSERT_TRUE(fs.MakeDir(dir.c_str(), &handler));
  ASSERT_TRUE(fs.WriteFile(survivor.c_str(), "12345", &handler));
  ASSERT_TRUE(fs.WriteFile(removed.c_str(), "1234567", &handler));

  fs.set_stat_failure(removed);
  FileSystem::DirInfo dir_info;
  fs.GetDirInfo(dir, &dir_info, &handler);

  ASSERT_EQ(static_cast<size_t>(1), dir_info.files.size());
  EXPECT_STREQ(survivor, dir_info.files[0].name);
  EXPECT_EQ(5, dir_info.files[0].size_bytes);
  EXPECT_GT(dir_info.files[0].atime_sec, 0);
  // Only the survivor's size is accounted.
  EXPECT_EQ(5, dir_info.size_bytes);
}

// A file whose Atime fails after its Size succeeded must not contribute
// its size either: the total feeds cache-cleaning decisions and must
// match the entries the walk collected.
TEST(MemFileSystemStatTest, GetDirInfoDoesNotCountAFileWhoseAtimeFails) {
  NullThreadSystem thread_system;
  MockTimer timer(thread_system.NewMutex(), 0);
  StatFailsForOneFile fs(&thread_system, &timer);
  fs.set_advance_time_on_update(true, &timer);
  GoogleMessageHandler handler;

  const GoogleString dir = StrCat(GTestTempDir(), "/atime_fail");
  const GoogleString survivor = StrCat(dir, "/survivor");
  const GoogleString removed = StrCat(dir, "/removed");
  ASSERT_TRUE(fs.MakeDir(dir.c_str(), &handler));
  ASSERT_TRUE(fs.WriteFile(survivor.c_str(), "12345", &handler));
  ASSERT_TRUE(fs.WriteFile(removed.c_str(), "1234567", &handler));

  fs.set_atime_failure(removed);
  FileSystem::DirInfo dir_info;
  fs.GetDirInfo(dir, &dir_info, &handler);

  ASSERT_EQ(static_cast<size_t>(1), dir_info.files.size());
  EXPECT_STREQ(survivor, dir_info.files[0].name);
  EXPECT_EQ(5, dir_info.size_bytes);
}

}  // namespace net_instaweb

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

// Unit-test the stdio file system

#include "pagespeed/kernel/base/stdio_file_system.h"

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

//#include "strings/stringpiece_utils.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/null_statistics.h"
#include "pagespeed/kernel/base/std_timer.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "test/pagespeed/kernel/base/file_system_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

class StdioFileSystemTest : public FileSystemTest {
 protected:
  StdioFileSystemTest() {
    // Create the temp directory, so we are not dependent on test order
    // to make it.
    file_system()->RecursivelyMakeDir(test_tmpdir(), &handler_);

    // Also compute the "small" directory size. This seems to be different on
    // different FSs.
    EXPECT_TRUE(
        stdio_file_system_.Size(test_tmpdir(), &default_dir_size_, &handler_));

    // We also need to know how many blocks an empty file consumes. On ext3,
    // empty files are observed to consume 1 block (4K), while 1 byte files
    // consume 2 blocks. On ext4, empty files consume 0 blocks, and 1 byte files
    // consume 1 block.
    GoogleString tmpfile = test_tmpdir() + "/testfile";
    EXPECT_TRUE(file_system()->WriteFile(tmpfile.c_str(), "", &handler_));
    EXPECT_TRUE(file_system()->Size(tmpfile, &default_file_size_, &handler_));
  }
  ~StdioFileSystemTest() override {}

  void DeleteRecursively(const StringPiece& filename) override {
    GoogleString filename_string;
    filename.CopyToString(&filename_string);
    if (stdio_file_system_.Exists(filename_string.c_str(), &handler_)
            .is_false()) {
      // OK if just not there.
      return;
    }
    DeleteRecursivelyImpl(filename.as_string());
  }
  FileSystem* file_system() override { return &stdio_file_system_; }
  Timer* timer() override { return &timer_; }

  // Disk based file systems should return the number of disk blocks allocated
  // for a file, not the size of the contents.
  int FileSize(StringPiece contents) const override {
#ifdef _WIN32
    // On Windows, Size() returns st_size (actual bytes), not block-based size.
    return contents.size();
#else
    return FileBlockSize(contents, default_file_size_);
#endif
  }

  int DefaultDirSize() const override {
#ifdef _WIN32
    // On Windows, stat st_size for directories is unreliable and
    // filesystem-dependent. GetDirInfoWithProgress observes 0 for directory
    // sizes, so return 0 to match.
    return 0;
#else
    return default_dir_size_;
#endif
  }

 private:
  // This expects the file to not exist, for better error-checking.
  // DeleteRecursively() handles that case.
  void DeleteRecursivelyImpl(const GoogleString& filename) {
    if (stdio_file_system_.IsDir(filename.c_str(), &handler_).is_true()) {
      // Remove everything inside first.
      StringVector files;
      stdio_file_system_.ListContents(filename, &files, &handler_);
      for (const auto& file : files) {
#ifdef _WIN32
        // On Windows, paths start with a drive letter (e.g., "C:/...")
        ASSERT_TRUE(file.size() >= 3 && file[1] == ':');
#else
        ASSERT_TRUE(strings::StartsWith(file, "/"));
#endif
        DeleteRecursivelyImpl(file);
      }

      EXPECT_TRUE(stdio_file_system_.RemoveDir(filename.c_str(), &handler_));
    } else {
      EXPECT_TRUE(stdio_file_system_.RemoveFile(filename.c_str(), &handler_));
    }
  }

  StdTimer timer_;
  StdioFileSystem stdio_file_system_;
  int64 default_dir_size_;
  int64 default_file_size_;

  StdioFileSystemTest(const StdioFileSystemTest&) = delete;
  StdioFileSystemTest& operator=(const StdioFileSystemTest&) = delete;
};

// Write a named file, then read it.
TEST_F(StdioFileSystemTest, TestWriteRead) { TestWriteRead(); }

// Write a temp file, then read it.
TEST_F(StdioFileSystemTest, TestTemp) { TestTemp(); }

// Write a temp file, close it, append to it, then read it.
TEST_F(StdioFileSystemTest, TestAppend) { TestAppend(); }

// Write a temp file, rename it, then read it.
TEST_F(StdioFileSystemTest, TestRename) { TestRename(); }

TEST_F(StdioFileSystemTest, TestRenameReplace) { TestRenameReplace(); }

// Write a file and successfully delete it.
TEST_F(StdioFileSystemTest, TestRemove) { TestRemove(); }

// Write a file and check that it exists.
TEST_F(StdioFileSystemTest, TestExists) { TestExists(); }

// Create a file along with its directory which does not exist.
TEST_F(StdioFileSystemTest, TestCreateFileInDir) { TestCreateFileInDir(); }

// Make a directory and check that files may be placed in it.
TEST_F(StdioFileSystemTest, TestMakeDir) { TestMakeDir(); }

// Create a directory and verify removing it.
TEST_F(StdioFileSystemTest, TestRemoveDir) { TestRemoveDir(); }

// Make a directory and check that it is a directory.
TEST_F(StdioFileSystemTest, TestIsDir) { TestIsDir(); }

// Recursively make directories and check that it worked.
TEST_F(StdioFileSystemTest, TestRecursivelyMakeDir) {
  TestRecursivelyMakeDir();
}

// Check that we cannot create a directory we do not have permissions for.
// Note: depends upon root dir not being writable.
TEST_F(StdioFileSystemTest, TestRecursivelyMakeDir_NoPermission) {
  TestRecursivelyMakeDir_NoPermission();
}

// Check that we cannot create a directory below a file.
TEST_F(StdioFileSystemTest, TestRecursivelyMakeDir_FileInPath) {
  TestRecursivelyMakeDir_FileInPath();
}

// Check that we cannot create a directory below a file.
TEST_F(StdioFileSystemTest, TestListContents) { TestListContents(); }

TEST_F(StdioFileSystemTest, TestMtime) { TestMtime(); }

TEST_F(StdioFileSystemTest, TestDirInfo) { TestDirInfo(); }

// An operation slower than SlowFileLatencyUs is reported once, as a
// warning, on one line: no trailing newline to show up as a second, empty
// entry in the message history.  One at the threshold is not reported.
TEST(StdioFileSystemTimingTest, SlowOperationIsOneWarningLine) {
  MockTimer timer(new NullMutex, 0);
  MockMessageHandler handler(new NullMutex);
  NullStatistics stats;
  StdioFileSystem::InitStats(&stats);
  StdioFileSystem file_system;
  file_system.TrackTiming(50 * Timer::kMsUs, &timer, &stats, &handler);

  int64 start_us = file_system.StartTimer();
  timer.AdvanceUs(50 * Timer::kMsUs);
  file_system.EndTimer("/tmp/fast", "write", start_us);
  EXPECT_EQ(0, handler.TotalMessages());

  start_us = file_system.StartTimer();
  timer.AdvanceMs(78);
  file_system.EndTimer("/tmp/slow", "write", start_us);
  EXPECT_EQ(1, handler.MessagesOfType(kWarning));
  EXPECT_EQ(0, handler.MessagesOfType(kError));

  GoogleString dump;
  StringWriter writer(&dump);
  int64 lines = 0;
  ASSERT_TRUE(handler.DumpWithCount(&writer, &lines));
  EXPECT_EQ(1, lines);
  EXPECT_NE(GoogleString::npos,
            dump.find("Slow write operation on file /tmp/slow: 78ms; "
                      "configure SlowFileLatencyUs to change threshold\n"))
      << dump;
}

#ifndef _WIN32  // Windows files take the rights of their directory.
// Files and directories are writable by their owner only, also in a process
// that cleared its umask, as nginx does.
TEST_F(StdioFileSystemTest, ModesDoNotDependOnTheUmask) {
  const mode_t saved = umask(0);
  const GoogleString dir = StrCat(test_tmpdir(), "/modes");
  DeleteRecursively(dir);
  const GoogleString file = StrCat(dir, "/a/b/file");
  auto mode = [](const GoogleString& name) {
    struct stat st;
    return stat(name.c_str(), &st) == 0 ? st.st_mode & 07777 : 0;
  };
  auto write = [&](FileSystem::OutputFile* out) {
    ASSERT_TRUE(out != nullptr);
    EXPECT_TRUE(out->Write("x", &handler_));
    EXPECT_TRUE(file_system()->Close(out, &handler_));
  };
  EXPECT_TRUE(
      file_system()->RecursivelyMakeDir(StrCat(dir, "/a/b"), &handler_));
  EXPECT_EQ(0755, mode(dir));
  EXPECT_EQ(0755, mode(StrCat(dir, "/a/b")));

  write(file_system()->OpenOutputFileForAppend(file.c_str(), &handler_));
  EXPECT_EQ(0644, mode(file));
  // An existing file that others can write is closed to them, and kept.
  ASSERT_EQ(0, chmod(file.c_str(), 0666));
  write(file_system()->OpenOutputFileForAppend(file.c_str(), &handler_));
  EXPECT_EQ(0644, mode(file));
  GoogleString contents;
  EXPECT_TRUE(file_system()->ReadFile(file.c_str(), &contents, &handler_));
  EXPECT_EQ("xx", contents);
  // A mode the administrator chose for a group is left.
  ASSERT_EQ(0, chmod(file.c_str(), 0660));
  write(file_system()->OpenOutputFileForAppend(file.c_str(), &handler_));
  EXPECT_EQ(0660, mode(file));

  ASSERT_EQ(0, unlink(file.c_str()));
  write(file_system()->OpenOutputFile(file.c_str(), &handler_));
  EXPECT_EQ(0644, mode(file));

  // Through a link: written as before, and the mode of its target is left.
  const GoogleString link = StrCat(dir, "/link");
  ASSERT_EQ(0, chmod(file.c_str(), 0666));
  ASSERT_EQ(0, symlink(file.c_str(), link.c_str()));
  write(file_system()->OpenOutputFile(link.c_str(), &handler_));
  EXPECT_EQ(0666, mode(file));

  // A stricter umask still counts.
  umask(077);
  ASSERT_EQ(0, unlink(file.c_str()));
  write(file_system()->OpenOutputFile(file.c_str(), &handler_));
  EXPECT_EQ(0600, mode(file));
  umask(saved);
}
#endif  // !_WIN32

}  // namespace net_instaweb

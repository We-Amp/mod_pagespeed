// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// SetOwnerThroughDescriptor: what the root process gives to the workers'
// user, and what it leaves alone.

#include "pagespeed/system/file_owner.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <fstream>

#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"

namespace net_instaweb {
namespace {

class FileOwnerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char* tmp = getenv("TEST_TMPDIR");
    GoogleString root = (tmp != nullptr && *tmp != '\0') ? tmp : "/tmp";
    GoogleString pattern = StrCat(root, "/file_owner_test_XXXXXX");
    ASSERT_NE(nullptr, mkdtemp(&pattern[0]));
    dir_ = pattern;
  }

  GoogleString Path(StringPiece name) const { return StrCat(dir_, "/", name); }

  static void WriteFile(const GoogleString& path) {
    std::ofstream out(path.c_str());
    out << "contents";
  }

  SetOwnerResult SetToSelf(const GoogleString& path, OwnerMatch match,
                           GoogleString* why) {
    return SetOwnerThroughDescriptor(path, geteuid(), getegid(), match, why);
  }

  GoogleString dir_;
};

TEST_F(FileOwnerTest, HandsOverADirectory) {
  const GoogleString dir = Path("cache");
  ASSERT_EQ(0, mkdir(dir.c_str(), 0755));
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kDone,
            SetToSelf(dir, OwnerMatch::kUserAndGroup, &why))
      << why;
  EXPECT_EQ(SetOwnerResult::kDone, SetToSelf(dir, OwnerMatch::kUserOnly, &why))
      << why;
}

class SecureFolderTest : public FileOwnerTest {
 protected:
  SecureFolderTest() : handler_(new NullMutex), folder_("") {}

  void SetUp() override {
    FileOwnerTest::SetUp();
    ASSERT_EQ(0, mkdir(Path("top").c_str(), 0755));
    folder_ = Path("top/folder");
    ASSERT_EQ(0, mkdir(folder_.c_str(), 0755));
  }

  // A file that only its owner can write.
  void Add(StringPiece name, mode_t mode = 0644) {
    WriteFile(In(name));
    ASSERT_EQ(0, chmod(In(name).c_str(), mode));
  }

  GoogleString In(StringPiece name) const { return StrCat(folder_, "/", name); }

  // Where a directory of the folder was moved to.
  GoogleString Aside(StringPiece name, const struct stat& st) const {
    return StrCat(In(name), ".untrusted-", Integer64ToString(st.st_ino));
  }

  static mode_t Mode(const GoogleString& path) {
    struct stat st;
    return lstat(path.c_str(), &st) == 0 ? st.st_mode & 07777 : 0;
  }

  void Secure() { SecureFor(geteuid()); }

  void SecureFor(uid_t worker, const StringSet& configured = {}) {
    SecureFolder(StrCat(folder_, "/"), worker,
                 {{"cyclone-", true, FolderEntry::kCache},
                  {"cache.flush", false, FolderEntry::kRecord},
                  {"cache.purge", false, FolderEntry::kRecord},
                  {"packs", false, FolderEntry::kRecord},
                  {"daemon-html", false, FolderEntry::kRecord},
                  {"stats_log_", true, FolderEntry::kLog}},
                 configured, &handler_);
  }

  MockMessageHandler handler_;
  GoogleString folder_;
};

// The usual case: nothing is lost and nothing is said.
TEST_F(SecureFolderTest, LeavesAFolderThatWasNotOpen) {
  for (const char* name :
       {"cyclone-10-a.dat", "cache.purge", "stats_log_global", "mine"}) {
    Add(name);
  }
  Add("cache.flush", 0666);  // so that other accounts can touch it
  for (const mode_t mode : {0755, 0700, 0750, 0775, 01777, 03770}) {
    ASSERT_EQ(0, chmod(folder_.c_str(), mode));
    Secure();
    EXPECT_EQ(mode, Mode(folder_));
    for (const char* name : {"cyclone-10-a.dat", "cache.purge", "cache.flush",
                             "stats_log_global", "mine"}) {
      EXPECT_NE(0, Mode(In(name))) << name;
    }
  }
  EXPECT_EQ(0, handler_.TotalMessages());
}

TEST_F(SecureFolderTest, RemovesALogThatOthersCouldWrite) {
  Add("stats_log_global", 0666);
  Add("stats_log_old", 0666);
  Add("stats_log_kept");
  Secure();
  EXPECT_EQ(0, Mode(In("stats_log_global")));
  EXPECT_EQ(0, Mode(In("stats_log_old")));
  EXPECT_EQ(0644, Mode(In("stats_log_kept")));
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo));
  EXPECT_EQ(0, handler_.MessagesOfType(kWarning));
}

TEST_F(SecureFolderTest, ClosesAnOpenFolderAndCleansIt) {
  Add("cyclone-10-a.dat");
  Add("cache.flush");
  Add("cache.purge", 0666);
  Add("stats_log_global");
  Add("mine", 0666);
  Add("target");
  ASSERT_EQ(0, symlink(In("target").c_str(), In("stats_log_link").c_str()));
  ASSERT_EQ(0, link(In("target").c_str(), In("stats_log_two").c_str()));
  ASSERT_EQ(0, chmod(folder_.c_str(), 0777));
  Secure();
  EXPECT_EQ(0755, Mode(folder_));
  for (const char* gone :
       {"cyclone-10-a.dat", "cache.purge", "stats_log_link", "stats_log_two"}) {
    EXPECT_EQ(0, Mode(In(gone))) << gone;
  }
  for (const char* kept : {"cache.flush", "stats_log_global", "target"}) {
    EXPECT_NE(0, Mode(In(kept))) << kept;
  }
  EXPECT_EQ(0666, Mode(In("mine")));  // not a name of ours
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  // Only once: the next start finds a closed folder.
  Add("cyclone-10-a.dat");
  Secure();
  EXPECT_NE(0, Mode(In("cyclone-10-a.dat")));
  EXPECT_EQ(1, handler_.TotalMessages());
}

// Others may have left something in a directory of ours: it is not used again
// when it, or the folder it is in, was open.
TEST_F(SecureFolderTest, MovesADirectoryAsideThatWasOpen) {
  for (const char* name : {"packs", "daemon-html"}) {
    SCOPED_TRACE(name);
    const auto make = [&](mode_t mode, struct stat* st) {
      ASSERT_EQ(0, mkdir(In(name).c_str(), 0755));
      Add(StrCat(name, "/file"));
      ASSERT_EQ(0, chmod(In(name).c_str(), mode));
      ASSERT_EQ(0, stat(In(name).c_str(), st));
    };
    struct stat st;
    make(0755, &st);
    Secure();
    EXPECT_EQ(0755, Mode(In(name)));  // nothing was open
    ASSERT_EQ(0, chmod(In(name).c_str(), 0777));
    Secure();
    EXPECT_EQ(0, Mode(In(name)));
    EXPECT_EQ(0644, Mode(StrCat(Aside(name, st), "/file")));
    make(0755, &st);
    ASSERT_EQ(0, chmod(folder_.c_str(), 0777));
    Secure();
    EXPECT_EQ(0, Mode(In(name)));
    EXPECT_EQ(0644, Mode(StrCat(Aside(name, st), "/file")));
  }
}

TEST_F(SecureFolderTest, RemovesItsOwnLeftOverProbe) {
  Add(".owner.aB3dE6", 0600);
  for (const char* name : {".owner.aB3dE67", ".owner.aB3dE", ".owner.aB3-E6",
                           ".owner", "x.owner.aB3dE6"}) {
    Add(name, 0600);
  }
  ASSERT_EQ(0, mkdir(In(".owner.aB3dE7").c_str(), 0755));
  Secure();
  EXPECT_EQ(0, Mode(In(".owner.aB3dE6")));
  for (const char* name : {".owner.aB3dE67", ".owner.aB3dE", ".owner.aB3-E6",
                           ".owner", "x.owner.aB3dE6", ".owner.aB3dE7"}) {
    EXPECT_NE(0, Mode(In(name))) << name;
  }
  EXPECT_EQ(0, handler_.TotalMessages());
}

TEST_F(SecureFolderTest, RemovesWhatAnotherUserLeft) {
  if (geteuid() != 0) {
    GTEST_SKIP() << "needs root to make files of another user";
  }
  for (const char* name : {"cache.flush", "cache.purge", "stats_log_a"}) {
    Add(name);
    ASSERT_EQ(0, chown(In(name).c_str(), 5432, 5432));
  }
  ASSERT_EQ(0, mkdir(In("packs").c_str(), 0755));
  ASSERT_EQ(0, chown(In("packs").c_str(), 5432, 5432));
  Secure();  // not open: a deploy account may keep its cache.flush
  EXPECT_NE(0, Mode(In("cache.flush")));
  EXPECT_NE(0, Mode(In("packs")));
  ASSERT_EQ(0, chmod(folder_.c_str(), 0777));
  Secure();
  for (const char* name :
       {"cache.flush", "cache.purge", "stats_log_a", "packs"}) {
    EXPECT_EQ(0, Mode(In(name))) << name;
  }
}

// The workers write in the folder, so one that cannot be given to them is not
// closed.
TEST_F(SecureFolderTest, StaysOpenWhenTheWorkersCannotOwnIt) {
  if (geteuid() == 0) {
    GTEST_SKIP() << "root can give it to them";
  }
  Add("cyclone-10-a.dat");
  Add("stats_log_global", 0666);
  ASSERT_EQ(0, chmod(folder_.c_str(), 0777));
  SecureFor(geteuid() + 1);
  EXPECT_EQ(0777, Mode(folder_));
  EXPECT_NE(0, Mode(In("cyclone-10-a.dat")));
  EXPECT_EQ(0, Mode(In("stats_log_global")));
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
}

// Nor is a log taken away that they could not make again.
TEST_F(SecureFolderTest, KeepsWhatTheWorkersCannotReplace) {
  Add("stats_log_global", 0666);
  ASSERT_EQ(0, mkdir(In("packs").c_str(), 0755));
  ASSERT_EQ(0, chmod(In("packs").c_str(), 0777));
  SecureFor(geteuid() + 1);
  EXPECT_EQ(0666, Mode(In("stats_log_global")));
  EXPECT_EQ(0777, Mode(In("packs")));
  EXPECT_EQ(0, handler_.TotalMessages());
  Secure();
  EXPECT_EQ(0, Mode(In("stats_log_global")));
  EXPECT_EQ(0, Mode(In("packs")));
}

TEST_F(SecureFolderTest, GivesAnOpenFolderToTheWorkers) {
  if (geteuid() != 0) {
    GTEST_SKIP() << "needs root";
  }
  constexpr uid_t kWorker = 5432;
  constexpr uid_t kThird = 5433;
  constexpr gid_t kGroup = 5434;
  struct stat st;
  const auto prepare = [&](uid_t owner, mode_t mode) {
    ASSERT_EQ(0, chown(folder_.c_str(), owner, kGroup));
    ASSERT_EQ(0, chmod(folder_.c_str(), mode));
  };
  for (const uid_t owner : {uid_t{0}, kThird, kWorker}) {
    prepare(owner, 0577);
    SecureFor(kWorker);
    ASSERT_EQ(0, stat(folder_.c_str(), &st));
    EXPECT_EQ(kWorker, st.st_uid);
    EXPECT_EQ(kGroup, st.st_gid);
    EXPECT_EQ(0755, Mode(folder_));
  }
  // Not one that was not open.
  for (const mode_t mode : {0755, 0775, 01777}) {
    prepare(0, mode);
    SecureFor(kWorker);
    ASSERT_EQ(0, stat(folder_.c_str(), &st));
    EXPECT_EQ(0, st.st_uid);
    EXPECT_EQ(mode, Mode(folder_));
  }
  EXPECT_EQ(3, handler_.TotalMessages());
  // Nor one of a third account with other files in it.
  Add("mine");
  prepare(kThird, 0777);
  SecureFor(kWorker);
  ASSERT_EQ(0, stat(folder_.c_str(), &st));
  EXPECT_EQ(kThird, st.st_uid);
  EXPECT_EQ(0777, Mode(folder_));
  EXPECT_EQ(4, handler_.TotalMessages());
  // Nor what a symbolic link points to.
  prepare(0, 0777);
  const GoogleString real = folder_;
  folder_ = Path("link");
  ASSERT_EQ(0, symlink(real.c_str(), folder_.c_str()));
  SecureFor(kWorker);
  ASSERT_EQ(0, stat(real.c_str(), &st));
  EXPECT_EQ(0, st.st_uid);
  EXPECT_EQ(0777, Mode(real));
}

TEST_F(SecureFolderTest, LeavesAParentThatIsConfiguredToo) {
  ASSERT_EQ(0, chmod(Path("top").c_str(), 0777));
  SecureFor(geteuid(), {Path("top")});
  EXPECT_EQ(0777, Mode(Path("top")));
  SecureFor(geteuid(), {StrCat(Path("top"), "/")});
  EXPECT_EQ(0777, Mode(Path("top")));
  EXPECT_EQ(0, handler_.TotalMessages());
}

TEST_F(SecureFolderTest, Parents) {
  // Holds only the folder: closed.
  ASSERT_EQ(0, chmod(Path("top").c_str(), 0777));
  Secure();
  EXPECT_EQ(0755, Mode(Path("top")));
  EXPECT_EQ(0, handler_.TotalMessages());
  // Holds something else: left, with one line.
  WriteFile(Path("top/other"));
  ASSERT_EQ(0, chmod(Path("top").c_str(), 0777));
  Secure();
  EXPECT_EQ(0777, Mode(Path("top")));
  EXPECT_EQ(1, handler_.TotalMessages());
  // Shared on purpose.
  ASSERT_EQ(0, chmod(Path("top").c_str(), 01777));
  Secure();
  EXPECT_EQ(01777, Mode(Path("top")));
  EXPECT_EQ(1, handler_.TotalMessages());
}

TEST_F(SecureFolderTest, SaysSoWhenTheTargetOfALinkIsOpen) {
  Add("cyclone-10-a.dat");
  const GoogleString real = folder_;
  folder_ = Path("link");
  ASSERT_EQ(0, symlink(real.c_str(), folder_.c_str()));
  Secure();
  EXPECT_EQ(0, handler_.TotalMessages());
  ASSERT_EQ(0, chmod(real.c_str(), 0777));
  Secure();
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_EQ(0777, Mode(real));
  EXPECT_NE(0, Mode(StrCat(real, "/cyclone-10-a.dat")));
}

TEST_F(FileOwnerTest, OwnerOfNewFiles) {
  const GoogleString dir = Path("cache");
  uid_t uid = 0;
  gid_t gid = 0;
  EXPECT_FALSE(OwnerOfNewFiles(dir, &uid, &gid));
  ASSERT_EQ(0, mkdir(dir.c_str(), 0755));
  ASSERT_TRUE(OwnerOfNewFiles(dir, &uid, &gid));
  EXPECT_EQ(geteuid(), uid);
  EXPECT_EQ(0, rmdir(dir.c_str()));  // nothing was left in it
}

TEST_F(FileOwnerTest, OwnerOfNewFilesWhenNoneCanBeMade) {
  if (geteuid() == 0) {
    GTEST_SKIP() << "root can write in any directory";
  }
  const GoogleString dir = Path("cache");
  ASSERT_EQ(0, mkdir(dir.c_str(), 0555));
  uid_t uid = 0;
  gid_t gid = 0;
  ASSERT_TRUE(OwnerOfNewFiles(dir, &uid, &gid));
  EXPECT_EQ(geteuid(), uid);
  EXPECT_EQ(getegid(), gid);
}

TEST_F(FileOwnerTest, HandsOverASingleLinkRegularFile) {
  const GoogleString file = Path("data");
  WriteFile(file);
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kDone,
            SetToSelf(file, OwnerMatch::kUserAndGroup, &why))
      << why;
}

TEST_F(FileOwnerTest, LeavesASymbolicLinkAlone) {
  const GoogleString target = Path("elsewhere");
  const GoogleString link = Path("cache");
  ASSERT_EQ(0, mkdir(target.c_str(), 0755));
  ASSERT_EQ(0, symlink(target.c_str(), link.c_str()));
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kSymbolicLink,
            SetToSelf(link, OwnerMatch::kUserAndGroup, &why));
  EXPECT_EQ("not a plain file or directory", why);
}

TEST_F(FileOwnerTest, IgnoresTrailingSlashes) {
  const GoogleString dir = Path("cache");
  const GoogleString target = Path("elsewhere");
  const GoogleString link = Path("linked");
  ASSERT_EQ(0, mkdir(dir.c_str(), 0755));
  ASSERT_EQ(0, mkdir(target.c_str(), 0755));
  ASSERT_EQ(0, symlink(target.c_str(), link.c_str()));
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kDone,
            SetToSelf(StrCat(dir, "//"), OwnerMatch::kUserAndGroup, &why))
      << why;
  EXPECT_EQ(SetOwnerResult::kSymbolicLink,
            SetToSelf(StrCat(link, "/"), OwnerMatch::kUserAndGroup, &why));
}

TEST_F(FileOwnerTest, RefusesAFifo) {
  const GoogleString fifo = Path("cache");
  ASSERT_EQ(0, mkfifo(fifo.c_str(), 0600));
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kFailed,
            SetToSelf(fifo, OwnerMatch::kUserAndGroup, &why));
  EXPECT_EQ("not a plain file or directory", why);
}

TEST_F(FileOwnerTest, RefusesAFileWithASecondLink) {
  const GoogleString other = Path("elsewhere");
  const GoogleString file = Path("data");
  WriteFile(other);
  ASSERT_EQ(0, link(other.c_str(), file.c_str()));
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kFailed,
            SetToSelf(file, OwnerMatch::kUserAndGroup, &why));
  EXPECT_EQ("not a plain file or directory", why);
}

TEST_F(FileOwnerTest, ReportsAMissingPath) {
  GoogleString why;
  EXPECT_EQ(SetOwnerResult::kFailed,
            SetToSelf(Path("missing"), OwnerMatch::kUserAndGroup, &why));
  EXPECT_FALSE(why.empty());
}

TEST_F(FileOwnerTest, ChangesTheOwnerAsRoot) {
  if (geteuid() != 0) {
    GTEST_SKIP() << "needs root";
  }
  constexpr uid_t kWorker = 65534;  // conventionally "nobody"
  const GoogleString dir = Path("cache");
  ASSERT_EQ(0, mkdir(dir.c_str(), 0755));
  GoogleString why;
  ASSERT_EQ(SetOwnerResult::kDone,
            SetOwnerThroughDescriptor(dir, kWorker, kWorker,
                                      OwnerMatch::kUserAndGroup, &why))
      << why;
  struct stat st;
  ASSERT_EQ(0, stat(dir.c_str(), &st));
  EXPECT_EQ(kWorker, st.st_uid);
  EXPECT_EQ(static_cast<gid_t>(kWorker), st.st_gid);
}

}  // namespace
}  // namespace net_instaweb

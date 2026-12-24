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

// Unit tests for the per-site daemon startup-check gate and the
// process-wide registry behind it.
//
// The registry owns ONE adapter per distinct (library, socket, volume)
// triple for the life of the process, which is what keeps a configuration
// rebuild from re-loading the client library.  The adapter itself is faked
// at the library binder, exactly as the shared adapter suite fakes it; the
// volumes are real files in the test's temp directory, so the startup
// check's mirror genuinely runs.  The one case that needs no fake at all --
// the REAL binder against a library that is not there -- is here too: the
// production path must spell the absolute path it tried.

#include "pagespeed/iis/iis_daemon_check.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "pagespeed/iis/iis_event_log.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_abi.h"
#include "test/pagespeed/kernel/base/gtest.h"

#ifdef _WIN32
#include <process.h>  // getpid
#endif

namespace net_instaweb {

namespace {

// A fake peer that models the one behaviour the startup check's mirror is
// written against (the same model the shared adapter suite uses): the
// volume's FILENAME is a function of the size, and an attach opens the file of
// that size or finds none.  Only the startup half is modelled;
// every other entry point is a no-op the check never reaches, except that
// CacheAttach can be told to fail, which is how a test drives the adapter's
// record-cache logging path after a ready verdict.
class MirrorDaemonAbi : public DaemonAbi {
 public:
  MirrorDaemonAbi(uint64_t published_size) : published_size_(published_size) {}

  int VersionMajor() const override { return kRequiredAbiMajor; }
  int VersionMinor() const override { return kRequiredAbiMinor; }

  void CacheConfigInit(PsCacheConfig* config) const override {
    memset(config, 0, sizeof(*config));
    config->struct_size = sizeof(*config);
  }
  bool HasSizedCacheConfigInit() const override { return true; }
  uint64_t SharedConfigVolumeSize(const char*) const override {
    return published_size_;
  }
  bool PublishesVolumeSize() const override { return true; }
  uint32_t SharedConfigGeneration(const char*) const override {
    return DaemonAdapter::kCacheDirGeneration;
  }
  bool PublishesGeneration() const override { return true; }

  bool HasCacheAttach() const override { return true; }
  int CacheAttach(const PsCacheConfig* config, uint32_t /*wait_limit_ms*/,
                  void** out) const override {
    if (open_error_ != kPsOk) {
      return open_error_;
    }
    // The peer's naming: "<stem>-6-<size>" beside the configured stem.
    const GoogleString stem(config->volume_path);
    const size_t slash = stem.find_last_of("/\\");
    const GoogleString parent =
        slash == GoogleString::npos ? "." : stem.substr(0, slash);
    const GoogleString name =
        StrCat(stem.substr(slash == GoogleString::npos ? 0 : slash + 1), "-6-",
               Integer64ToString(static_cast<int64>(config->volume_size)));
    FILE* f = fopen(StrCat(parent, "/", name).c_str(), "r");
    if (f == nullptr) {
      return kPsErrNotFound;
    }
    fclose(f);
    *out = const_cast<MirrorDaemonAbi*>(this);  // Placeholder.
    return kPsOk;
  }
  void CacheClose(void*) const override {}
  const char* StrError(int) const override { return "fake error"; }
  const char* LastErrorMessage() const override { return "fake reason"; }

  // Makes every later CacheAttach fail with this error.
  void set_open_error(int error) { open_error_ = error; }

  // Everything below is never reached by StartupCheck.
  void WriteParamsInit(PsWriteParams*) const override {}
  void NotifyParamsInit(PsNotifyParams*) const override {}
  int CacheWriteOriginalSite(void*, const char*, const char*, const char*,
                             const char*, const PsWriteParams*,
                             void**) const override {
    return kPsErrInvalidArg;
  }
  int WriteData(void*, const void*, size_t) const override {
    return kPsErrInvalidArg;
  }
  int WriteClose(void*) const override { return kPsErrInvalidArg; }
  void WriteAbort(void*) const override {}
  int VaryUncacheable(const char*) const override { return 0; }
  int VaryVariesAccept(const char*) const override { return 0; }
  int ParseCacheControl(const char*, PsCacheControl*) const override {
    return kPsErrInvalidArg;
  }
  uint32_t AgeAdjustedInsertTime(uint32_t, uint32_t) const override {
    return 0;
  }
  uint32_t Classify(const char*, const char*, const char*,
                    const char*) const override {
    return 0;
  }
  int ClassifyContentType(const char*) const override { return 0; }
  int OptionContextSignature(const char*, size_t, char*,
                             size_t) const override {
    return kPsErrInvalidArg;
  }
  int NotifyWorker(const char*, const PsNotifyParams*) const override {
    return kPsErrInvalidArg;
  }
  int CacheReadBestSite(void*, const char*, const char*, const char*,
                        const char*, uint32_t, void**) const override {
    return kPsErrNotFound;
  }
  int CacheReadAlternateSite(void*, const char*, const char*, const char*,
                             const char*, uint8_t, void**) const override {
    return kPsErrNotFound;
  }
  int ReadContent(const void*, const uint8_t**, size_t*) const override {
    return kPsErrNotFound;
  }
  uint32_t ReadMask(const void*) const override { return 0; }
  uint8_t ReadFlags(const void*) const override { return 0; }
  int ReadContentType(const void*) const override { return 0; }
  const char* ReadOriginContentType(const void*) const override {
    return nullptr;
  }
  uint32_t ReadCacheInsertedAt(const void*) const override { return 0; }
  uint32_t ReadOriginMaxAge(const void*) const override { return 0; }
  uint32_t ReadOriginSMaxAge(const void*) const override { return 0; }
  uint16_t ReadOriginCcFlags(const void*) const override { return 0; }
  uint32_t ReadOriginLastModified(const void*) const override { return 0; }
  const char* ReadOriginEtag(const void*) const override { return nullptr; }
  const uint8_t* ReadOriginHtmlHash(const void*) const override {
    return nullptr;
  }
  int ReadIsWorkerProcessed(const void*) const override { return 0; }
  uint32_t ReadOriginContentLength(const void*) const override { return 0; }
  void ReadFree(void*) const override {}
  int EvaluateFreshness(const PsFreshnessInput*, const PsFreshnessConfig*,
                        PsFreshnessResult*) const override {
    return kPsErrInvalidArg;
  }
  int BuildCacheControl(const PsCacheControlInput*, char*, size_t, size_t*,
                        uint32_t*) const override {
    return kPsErrInvalidArg;
  }
  int ServeStatsOpen(const char*, void**) const override {
    return kPsErrNotFound;
  }
  void ServeStatsRecordServeClass(void*, int, uint32_t) const override {}
  void ServeStatsRecordHit(void*, int, uint64_t, uint64_t,
                           uint32_t) const override {}
  void ServeStatsClose(void*) const override {}

 private:
  uint64_t published_size_;
  int open_error_ = kPsOk;
};

// The binder hands the adapter a fresh fake and counts calls: the registry
// must bind once per distinct key, which is what keeps the loader reference
// count flat across configuration rebuilds.
class CountingBinder {
 public:
  explicit CountingBinder(uint64_t published_size)
      : published_size_(published_size) {}

  DaemonAbi* operator()(StringPiece, GoogleString*) {
    ++calls_;
    last_ = new MirrorDaemonAbi(published_size_);
    return last_;
  }

  int calls() const { return calls_; }
  // The fake handed to the adapter on the last call; the adapter owns it,
  // the test keeps the pointer to flip its failure modes.
  MirrorDaemonAbi* last() const { return last_; }

 private:
  uint64_t published_size_;
  std::atomic<int> calls_{0};
  MirrorDaemonAbi* last_ = nullptr;
};

// A site-side handler that records what it received, standing in for the
// factory's handler a real context registers with the registry.
class RecordingHandler : public MessageHandler {
 public:
  bool SawContaining(const GoogleString& needle) const {
    for (const GoogleString& message : messages_) {
      if (message.find(needle) != GoogleString::npos) {
        return true;
      }
    }
    return false;
  }

  int count() const { return static_cast<int>(messages_.size()); }

  GoogleString Dump() const {
    GoogleString out;
    for (const GoogleString& message : messages_) {
      StrAppend(&out, out.empty() ? "" : " | ", message);
    }
    return out;
  }

 protected:
  void MessageSImpl(MessageType type, const GoogleString& message) override {
    messages_.push_back(StrCat("[", MessageTypeToString(type), "] ", message));
  }

  void FileMessageSImpl(MessageType type, const char* /*filename*/,
                        int /*line*/, const GoogleString& message) override {
    MessageSImpl(type, message);
  }

 private:
  std::vector<GoogleString> messages_;
};

#ifdef _WIN32

// UTF-8 to UTF-16 and back for the Windows-API pieces of these tests.
std::wstring ToWide(const GoogleString& utf8) {
  const int length = MultiByteToWideChar(
      CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
  std::wstring wide(length, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                      &wide[0], length);
  return wide;
}

GoogleString ToUtf8(const std::wstring& wide) {
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
                                        static_cast<int>(wide.size()), nullptr,
                                        0, nullptr, nullptr);
  GoogleString utf8(bytes, '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                      &utf8[0], bytes, nullptr, nullptr);
  return utf8;
}

// A one-instance pipe server under a name unique to this test: the startup
// check's probe waits for a listening instance, opens it and closes it
// again at once, which is what makes a genuinely READY verdict
// constructible in a unit test.
class PipeServer {
 public:
  explicit PipeServer(const GoogleString& base_name) {
    handle_ = CreateNamedPipeW(
        ToWide(StrCat("\\\\.\\pipe\\", base_name)).c_str(), PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0,
        nullptr);
  }

  ~PipeServer() {
    if (handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
    }
  }

  bool valid() const { return handle_ != INVALID_HANDLE_VALUE; }

 private:
  HANDLE handle_ = INVALID_HANDLE_VALUE;
};

#endif  // _WIN32

// A pipe base name unique to this process and call site: the machine's pipe
// namespace is shared with everything else running, and a fixed name would
// make the not-ready verdicts depend on no other test (or daemon) having
// created that pipe.
GoogleString UniquePipeName() {
  static std::atomic<int> next{0};
  return StrCat("iis_daemon_check_test_", getpid(), "_", next++);
}

void RemoveDirRecursively(const GoogleString& path) {
#ifdef _WIN32
  WIN32_FIND_DATAA data;
  HANDLE find = FindFirstFileA(StrCat(path, "/*").c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    do {
      if (strcmp(data.cFileName, ".") != 0 &&
          strcmp(data.cFileName, "..") != 0) {
        const GoogleString child = StrCat(path, "/", data.cFileName);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
          RemoveDirRecursively(child);
        } else {
          DeleteFileA(child.c_str());
        }
      }
    } while (FindNextFileA(find, &data));
    FindClose(find);
  }
  RemoveDirectoryA(path.c_str());
#else
  DIR* directory = opendir(path.c_str());
  if (directory != nullptr) {
    while (struct dirent* entry = readdir(directory)) {
      if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
        continue;
      }
      const GoogleString child = StrCat(path, "/", entry->d_name);
      if (unlink(child.c_str()) != 0) {
        RemoveDirRecursively(child);
      }
    }
    closedir(directory);
  }
  rmdir(path.c_str());
#endif
}

class IisDaemonCheckTest : public testing::Test {
 protected:
  void SetUp() override {
    // A directory unique to THIS test (name + pid): Windows reuses process
    // ids and a --gtest_repeat run reuses the process, so a stale directory
    // from an earlier run would leave volume files behind that the mirror
    // then attaches to instead of creating its own.  Removed again in
    // TearDown.
    const testing::TestInfo* info =
        testing::UnitTest::GetInstance()->current_test_info();
    dir_ = StrCat(GTestTempDir(), "/iis_daemon_check_", getpid(), "_",
                  info == nullptr ? "test" : info->name());
    RemoveDirRecursively(dir_);
    mkdir_like();
    registry_ = IisDaemonCheckRegistry::Get();
    registry_->ResetForTesting();
    // The announcement and socket-verdict latches are process-wide by
    // design; these tests assert on messages, so each starts clean.
    DaemonAdapter::ResetAnnouncementsForTesting();
    DaemonAdapter::ResetSocketVerdictsForTesting();
    SetEventLogSinkForTesting(&CountSink);
    log_count = 0;
    last_message.clear();
  }

  void TearDown() override {
    SetEventLogSinkForTesting(nullptr);
    registry_->ResetForTesting();
    RemoveDirRecursively(dir_);
  }

  void mkdir_like() {
#ifdef _WIN32
    _mkdir(dir_.c_str());
#else
    mkdir(dir_.c_str(), 0700);
#endif
  }

  // Creates a volume file for `stem` at `size` using the naming the fake
  // peer models, so a startup check that agrees with the size attaches and
  // one that disagrees finds no volume.
  void CreateVolume(const GoogleString& stem, uint64_t size) {
    const size_t slash = stem.find_last_of("/\\");
    const GoogleString parent =
        slash == GoogleString::npos ? "." : stem.substr(0, slash);
    const GoogleString name =
        StrCat(stem.substr(slash == GoogleString::npos ? 0 : slash + 1), "-6-",
               Integer64ToString(static_cast<int64>(size)));
    FILE* f = fopen(StrCat(parent, "/", name).c_str(), "a");
    ASSERT_TRUE(f != nullptr);
    fclose(f);
  }

  // Installs `binder` as the registry's library binder.
  void InstallBinder(CountingBinder* binder) {
    registry_->set_binder(
        [binder](StringPiece path, GoogleString* error) -> DaemonAbi* {
          return (*binder)(path, error);
        });
  }

  static void CountSink(EventLogLevel level, const char* message) {
    ++log_count;
    last_message = message;
    last_level = level;
  }

  // File-scope sink state (the fixture default-constructs).
  static std::atomic<int> log_count;
  static GoogleString last_message;
  static EventLogLevel last_level;

  IisDaemonCheckRegistry* registry_;
  GoogleString dir_;
};

std::atomic<int> IisDaemonCheckTest::log_count{0};
GoogleString IisDaemonCheckTest::last_message;
EventLogLevel IisDaemonCheckTest::last_level = EventLogLevel::kInfo;

TEST_F(IisDaemonCheckTest, NeitherOptionTouchesTheBinderOrLogsAnything) {
  // With both daemon options unset the gate function must not reach
  // the registry at all -- the binder firing here is the failure.
  registry_->set_binder([](StringPiece, GoogleString*) -> DaemonAbi* {
    ADD_FAILURE() << "the library binder ran although neither daemon option "
                     "is set";
    return nullptr;
  });

  RecordingHandler site;
  IisDaemonCheckRegistry::Result result = CheckSite("", "", &site);

  EXPECT_EQ(nullptr, result.adapter);
  EXPECT_FALSE(result.split);
  EXPECT_EQ(0, registry_->binder_calls());
  EXPECT_EQ(0, site.count());
  EXPECT_EQ(0, log_count.load());
}

TEST_F(IisDaemonCheckTest, OneOptionAloneIsUnavailableWithOneLineAndNoLoad) {
  // Half a configuration is the shared adapter's loud mistake, answered
  // BEFORE any library loads, exactly as on the Apache port: health
  // kUnavailable, in-place optimization off, one announcement.
  CountingBinder binder(0);
  InstallBinder(&binder);
  RecordingHandler site;
  const GoogleString pipe_name = UniquePipeName();

  IisDaemonCheckRegistry::Result result = CheckSite(pipe_name, "", &site);

  ASSERT_NE(nullptr, result.adapter);
  EXPECT_FALSE(result.split);
  EXPECT_EQ(DaemonHealth::kUnavailable, result.adapter->health());
  EXPECT_EQ(0, binder.calls());
  EXPECT_EQ(1, site.count());
  EXPECT_TRUE(site.SawContaining(
      "both the optimizer's socket path and the optimizer's volume path must be set"))
      << site.Dump();

  // The verdict is final for the process, so it gets its OWN warning,
  // not the recheck one: ONE entry, at kWarning, naming BOTH configured
  // paths (the volume one is empty here), saying the module does not
  // check again, and never promising the 30-second recheck.
  EXPECT_EQ(1, log_count.load());
  EXPECT_EQ(EventLogLevel::kWarning, last_level);
  EXPECT_NE(GoogleString::npos, last_message.find(pipe_name))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("DaemonVolumePath (not set)"))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("The check reported: "))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("must be set"))
      << last_message;
  EXPECT_EQ(GoogleString::npos, last_message.find("reported below"))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("does not check again"))
      << last_message;
  EXPECT_EQ(GoogleString::npos, last_message.find("every 30 seconds"))
      << last_message;

  // And the other half alone: the same answer, from its own adapter.
  IisDaemonCheckRegistry::Result volume_only =
      CheckSite("", StrCat(dir_, "/half"), &site);
  ASSERT_NE(nullptr, volume_only.adapter);
  EXPECT_NE(result.adapter, volume_only.adapter);
  EXPECT_FALSE(volume_only.split);
  EXPECT_EQ(DaemonHealth::kUnavailable, volume_only.adapter->health());
  EXPECT_EQ(0, binder.calls());
  // Its line is word for word the one just announced, and the adapter
  // announces a distinct line once per process: still one.
  EXPECT_EQ(1, site.count()) << site.Dump();
  // A DISTINCT configuration, so its own warning: one entry per
  // configuration, this one naming the volume with the socket empty.
  EXPECT_EQ(2, log_count.load());
  EXPECT_EQ(EventLogLevel::kWarning, last_level);
  EXPECT_NE(GoogleString::npos, last_message.find(StrCat(dir_, "/half")))
      << last_message;
  // The socket is empty here: the entry says so, and still carries the
  // cause the adapter announced once for the first configuration.
  EXPECT_NE(GoogleString::npos,
            last_message.find("DaemonSocketPath (not set)"))
      << last_message;
  EXPECT_NE(GoogleString::npos, last_message.find("The check reported:"))
      << last_message;
  EXPECT_NE(GoogleString::npos, last_message.find("must be set"))
      << last_message;
}

TEST_F(IisDaemonCheckTest, ARepeatedCauseIsNeverReplacedByAnotherConfigurations) {
  // The adapter announces a distinct message once per process, so the
  // second half configuration captures nothing. Its entry must still carry
  // ITS OWN cause (half a configuration), not the missing-library cause a
  // different configuration produced in between.
  RecordingHandler site;

  // First half configuration: announces the half-configuration cause.
  IisDaemonCheckRegistry::Result first =
      CheckSite("", StrCat(dir_, "/half-one"), &site);
  ASSERT_NE(nullptr, first.adapter);
  // A different configuration, with the real binder and no client library
  // beside the test binary: a different cause, announced and captured last.
  IisDaemonCheckRegistry::Result library =
      CheckSite(UniquePipeName(), StrCat(dir_, "/no-library"), &site);
  ASSERT_NE(nullptr, library.adapter);
  EXPECT_TRUE(site.SawContaining(DefaultDaemonLibraryPath())) << site.Dump();
  const int before = log_count.load();

  // Second half configuration, another volume: its cause text was already
  // announced, so nothing is captured for it.
  IisDaemonCheckRegistry::Result second =
      CheckSite("", StrCat(dir_, "/half-two"), &site);
  ASSERT_NE(nullptr, second.adapter);
  EXPECT_EQ(DaemonHealth::kUnavailable, second.adapter->health());
  EXPECT_EQ(before + 1, log_count.load());
  EXPECT_NE(GoogleString::npos, last_message.find(StrCat(dir_, "/half-two")))
      << last_message;
  EXPECT_NE(GoogleString::npos, last_message.find("must be set"))
      << last_message;
  EXPECT_EQ(GoogleString::npos,
            last_message.find(DefaultDaemonLibraryPath()))
      << last_message;
}

TEST_F(IisDaemonCheckTest, SameKeySharesOneAdapterAndBindsOnce) {
  // The fake publishes this size and the disk agrees (the matching file
  // already exists), so the check attaches; the pipe is absent, so the
  // verdict is kUnavailable -- same key twice is still ONE adapter and ONE
  // bind, which is what a configuration rebuild asks for.
  const uint64_t published = 1ULL << 30;
  const GoogleString volume = StrCat(dir_, "/volume");
  const GoogleString pipe_name = UniquePipeName();
  CreateVolume(volume, published);
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;

  IisDaemonCheckRegistry::Result first = CheckSite(pipe_name, volume, &site);
  ASSERT_NE(nullptr, first.adapter);
  EXPECT_EQ(DaemonHealth::kUnavailable, first.adapter->health());
  // A second ask for the same key -- what a configuration rebuild does.
  IisDaemonCheckRegistry::Result second = CheckSite(pipe_name, volume, &site);
  ASSERT_NE(nullptr, second.adapter);
  EXPECT_EQ(DaemonHealth::kUnavailable, second.adapter->health());

  EXPECT_EQ(1, binder.calls());
  EXPECT_EQ(first.adapter, second.adapter);
  EXPECT_FALSE(first.split);
  EXPECT_FALSE(second.split);
}

TEST_F(IisDaemonCheckTest, DifferentKeysGetDifferentAdapters) {
  const uint64_t published = 1ULL << 30;
  CreateVolume(StrCat(dir_, "/one"), published);
  CreateVolume(StrCat(dir_, "/two"), published);
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;

  IisDaemonCheckRegistry::Result a =
      CheckSite(UniquePipeName(), StrCat(dir_, "/one"), &site);
  IisDaemonCheckRegistry::Result b =
      CheckSite(UniquePipeName(), StrCat(dir_, "/two"), &site);

  ASSERT_NE(nullptr, a.adapter);
  ASSERT_NE(nullptr, b.adapter);
  EXPECT_EQ(DaemonHealth::kUnavailable, a.adapter->health());
  EXPECT_EQ(DaemonHealth::kUnavailable, b.adapter->health());
  EXPECT_EQ(2, binder.calls());
  EXPECT_NE(a.adapter, b.adapter);
}

#ifdef _WIN32

TEST_F(IisDaemonCheckTest, APresentDaemonWithAMatchingVolumeIsReady) {
  // The one genuinely READY case: a pipe server under a unique name, and a
  // volume file whose size matches what the peer publishes.  The mirror
  // attaches and the socket answers, so the verdict is kReady.
  const uint64_t published = 1ULL << 30;
  const GoogleString volume = StrCat(dir_, "/ready");
  CreateVolume(volume, published);
  const GoogleString pipe_name = UniquePipeName();
  PipeServer server(pipe_name);
  ASSERT_TRUE(server.valid());
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;

  IisDaemonCheckRegistry::Result result = CheckSite(pipe_name, volume, &site);

  ASSERT_NE(nullptr, result.adapter);
  EXPECT_FALSE(result.split);
  EXPECT_EQ(DaemonHealth::kReady, result.adapter->health());
  EXPECT_EQ(1, binder.calls());

  // A worker that starts READY never wrote the warning, so a recovery
  // note must never appear for it either.
  registry_->NoteDaemonRecovered(result.adapter);
  EXPECT_EQ(0, log_count.load());
}

TEST_F(IisDaemonCheckTest, AReattachedServiceWritesOneInfoEntry) {
  // The worker starts without the service (the warning above), the
  // service then comes up, and a serving recheck -- its retry interval
  // bypassed with the adapter's injected clock, so nothing sleeps --
  // reattaches it.  What a site context does when it sees that flip is
  // NoteDaemonRecovered: ONE informational entry, however often it is
  // called and however many sites share the adapter.
  const uint64_t published = 1ULL << 30;
  const GoogleString volume = StrCat(dir_, "/reattach");
  CreateVolume(volume, published);
  const GoogleString pipe_name = UniquePipeName();
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;

  IisDaemonCheckRegistry::Result result = CheckSite(pipe_name, volume, &site);
  ASSERT_NE(nullptr, result.adapter);
  ASSERT_EQ(DaemonHealth::kUnavailable, result.adapter->health());
  ASSERT_EQ(1, log_count.load());

  PipeServer server(pipe_name);
  ASSERT_TRUE(server.valid());
  // The start-up check armed the first retry one interval from ITS now;
  // a clock already past that makes the very next read a real probe.
  result.adapter->set_monotonic_clock([] { return 1LL << 45; });
  ASSERT_EQ(DaemonHealth::kReady, result.adapter->ServingHealth());

  registry_->NoteDaemonRecovered(result.adapter);
  registry_->NoteDaemonRecovered(result.adapter);  // a second site

  EXPECT_EQ(2, log_count.load());
  EXPECT_EQ(EventLogLevel::kInfo, last_level);
  EXPECT_NE(GoogleString::npos, last_message.find(pipe_name))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("in-place optimization through it is on again"))
      << last_message;
}

#endif  // _WIN32

TEST_F(IisDaemonCheckTest, AVolumeOfAnotherSizeKeepsTheSiteServing) {
  // A volume on disk at one size, a daemon that publishes another: the site
  // keeps its other optimizations, nothing is created, and one warning says
  // what is missing, however many sites and rebuilds see it.
  const uint64_t published = 1ULL << 30;
  const GoogleString volume = StrCat(dir_, "/skew");
  CreateVolume(volume, 64ULL << 20);
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;
  const GoogleString pipe_name = UniquePipeName();

  DaemonAdapter* result_adapter = nullptr;
  for (int i = 0; i < 2; ++i) {
    const IisDaemonCheckRegistry::Result result =
        CheckSite(pipe_name, volume, &site);
    ASSERT_NE(nullptr, result.adapter);
    result_adapter = result.adapter;
    EXPECT_FALSE(result.split);
    EXPECT_EQ(DaemonHealth::kUnavailable, result.adapter->health());
    EXPECT_TRUE(result.adapter->unavailable_is_retryable());
    EXPECT_EQ(1, log_count.load());
  }
  EXPECT_EQ(EventLogLevel::kWarning, last_level);
  EXPECT_NE(GoogleString::npos,
            last_message.find("no volume of the size the worker publishes"))
      << last_message;
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume).size());

  // It names the volume as what is missing, not the service, and says that
  // the module looks again.
  EXPECT_NE(GoogleString::npos,
            last_message.find("cannot use the cache volume of the optimizer"))
      << last_message;
  EXPECT_NE(GoogleString::npos, last_message.find(volume)) << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("looks at the volume again every 30 seconds"))
      << last_message;
  EXPECT_EQ(GoogleString::npos,
            last_message.find("started without the optimizer service"))
      << last_message;

  // The note after the recovery does not claim more than is known: the
  // volume is still to be opened.
  registry_->NoteDaemonRecovered(result_adapter);
  EXPECT_EQ(2, log_count.load());
  EXPECT_EQ(EventLogLevel::kInfo, last_level);
  EXPECT_NE(GoogleString::npos, last_message.find("now opens its cache volume"))
      << last_message;
  EXPECT_EQ(GoogleString::npos, last_message.find("is on again"))
      << last_message;
}

TEST_F(IisDaemonCheckTest, TwentyRebuildsLeaveTheHandleCountFlat) {
  // Twenty configuration-rebuild asks for the same key: the registry hands
  // back the SAME adapter, so nothing accumulates.  The load-bearing
  // assertion is binder.calls() == 1 -- on Windows a repeated library load
  // only raises the loader's reference count, which creates no kernel
  // handle, so GetProcessHandleCount cannot see the growth this registry
  // exists to prevent; it is kept as a coarse "nothing else leaked" check,
  // with the tolerance covering unrelated churn in the test process.
  const uint64_t published = 1ULL << 30;
  CreateVolume(StrCat(dir_, "/flat"), published);
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;
  const GoogleString volume = StrCat(dir_, "/flat");
  const GoogleString pipe_name = UniquePipeName();
  const IisDaemonCheckRegistry::Result first =
      CheckSite(pipe_name, volume, &site);
  ASSERT_NE(nullptr, first.adapter);
  EXPECT_FALSE(first.split);
  // Nothing listens on the pipe: the volume matches, the daemon is absent.
  EXPECT_EQ(DaemonHealth::kUnavailable, first.adapter->health());

#ifdef _WIN32
  DWORD before = 0;
  HANDLE process = GetCurrentProcess();
  GetProcessHandleCount(process, &before);
#endif
  for (int i = 0; i < 20; ++i) {
    EXPECT_EQ(first.adapter, CheckSite(pipe_name, volume, &site).adapter);
  }
  EXPECT_EQ(1, binder.calls());
  EXPECT_EQ(DaemonHealth::kUnavailable, first.adapter->health());
#ifdef _WIN32
  DWORD after = 0;
  GetProcessHandleCount(process, &after);
  // Flat within the noise of the process; a per-rebind leak would be +20.
  EXPECT_LE(after, before + 2) << before << " -> " << after;
#endif
}

TEST_F(IisDaemonCheckTest, UnusableDaemonIsNotASplitAndLogsOneWarning) {
  // The daemon publishes no size: the adapter degrades with its own
  // announcement, the site keeps serving, no split.  The "not running
  // yet" family is the one verdict the module rechecks, so it is also the
  // one that reaches the event log whatever UseEventLog says: ONE warning
  // naming the socket, promising the recheck, and carrying the check's
  // own words.
  CountingBinder binder(0);
  InstallBinder(&binder);
  RecordingHandler site;
  const GoogleString pipe_name = UniquePipeName();

  IisDaemonCheckRegistry::Result result =
      CheckSite(pipe_name, StrCat(dir_, "/absent"), &site);

  ASSERT_NE(nullptr, result.adapter);
  EXPECT_EQ(DaemonHealth::kUnavailable, result.adapter->health());
  EXPECT_FALSE(result.split);
  EXPECT_EQ(1, log_count.load());
  EXPECT_EQ(EventLogLevel::kWarning, last_level);
  EXPECT_NE(GoogleString::npos, last_message.find(pipe_name))
      << last_message;
  // The entry says what is wrong, for WHOM, what to DO, and that the
  // module looks again.
  EXPECT_NE(GoogleString::npos,
            last_message.find("for every site configured with this socket"))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("Start the optimizer service"))
      << last_message;
  EXPECT_NE(GoogleString::npos,
            last_message.find("checks for the service again every 30 seconds"))
      << last_message;
  EXPECT_NE(GoogleString::npos, last_message.find("The check reported:"))
      << last_message;
}

TEST_F(IisDaemonCheckTest, AnUnreachableServiceLogsOneWarningHoweverOften) {
  // The volume file matches the size the peer publishes, but nothing
  // listens on the pipe: the "daemon was not running" verdict.  However
  // many sites and configuration rebuilds see it: ONE warning, like the
  // split.  A second socket is a distinct condition, so a second entry.
  const uint64_t published = 1ULL << 30;
  CreateVolume(StrCat(dir_, "/once"), published);
  CreateVolume(StrCat(dir_, "/twice"), published);
  CountingBinder binder(published);
  InstallBinder(&binder);
  RecordingHandler site;
  const GoogleString pipe_name = UniquePipeName();

  const IisDaemonCheckRegistry::Result first =
      CheckSite(pipe_name, StrCat(dir_, "/once"), &site);
  ASSERT_NE(nullptr, first.adapter);
  EXPECT_FALSE(first.split);
  EXPECT_EQ(DaemonHealth::kUnavailable, first.adapter->health());
  EXPECT_EQ(1, log_count.load());
  EXPECT_EQ(EventLogLevel::kWarning, last_level);

  // A rebuilt configuration, another site with the same paths: the SAME
  // adapter, and NO second event-log entry.
  const IisDaemonCheckRegistry::Result again =
      CheckSite(pipe_name, StrCat(dir_, "/once"), &site);
  EXPECT_EQ(first.adapter, again.adapter);
  EXPECT_EQ(1, log_count.load());

  // A second socket is a distinct condition: a second entry.
  const IisDaemonCheckRegistry::Result other =
      CheckSite(UniquePipeName(), StrCat(dir_, "/twice"), &site);
  ASSERT_NE(nullptr, other.adapter);
  EXPECT_EQ(DaemonHealth::kUnavailable, other.adapter->health());
  EXPECT_EQ(2, log_count.load());
}

#ifdef _WIN32

TEST_F(IisDaemonCheckTest, TheDefaultLibraryPathIsAbsoluteBesideTheBinary) {
  const GoogleString path = DefaultDaemonLibraryPath();

  // Fully qualified in the loader's sense: a drive root or a UNC path,
  // never a bare name or anything relative.
  const bool drive =
      path.size() >= 3 && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
  const bool unc = path.size() >= 2 && (path[0] == '\\' || path[0] == '/') &&
                   path[0] == path[1];
  EXPECT_TRUE(drive || unc) << path;
  EXPECT_TRUE(StringCaseEndsWith(path, "\\pagespeed.dll") ||
              StringCaseEndsWith(path, "/pagespeed.dll"))
      << path;

  // Its directory is the directory of the running binary (in this unit
  // test that is the test executable itself; in the module it is the
  // module's own DLL, resolved the same way).
  wchar_t wide[MAX_PATH * 4];
  const DWORD written = GetModuleFileNameW(nullptr, wide, MAX_PATH * 4);
  ASSERT_GT(written, 0u);
  ASSERT_LT(written, static_cast<DWORD>(MAX_PATH * 4));
  const GoogleString binary = ToUtf8(std::wstring(wide, written));
  const size_t slash = binary.find_last_of("\\/");
  ASSERT_NE(GoogleString::npos, slash);
  EXPECT_TRUE(
      StringCaseEqual(path.substr(0, slash + 1), binary.substr(0, slash + 1)))
      << path << " vs " << binary;
}

#endif  // _WIN32

TEST_F(IisDaemonCheckTest, TheRealBinderNamesTheAbsolutePathWhenMissing) {
  // No fake: the production binder runs, and no client library sits beside
  // the test binary, so the load fails and the announcement must spell the
  // ABSOLUTE path it tried (the refusal of a non-absolute path names the
  // bare name instead, which is what makes this test fail against that
  // behaviour).
  RecordingHandler site;

  IisDaemonCheckRegistry::Result result =
      CheckSite(UniquePipeName(), StrCat(dir_, "/no-library"), &site);

  ASSERT_NE(nullptr, result.adapter);
  EXPECT_FALSE(result.split);
  EXPECT_EQ(DaemonHealth::kUnavailable, result.adapter->health());
  EXPECT_TRUE(site.SawContaining(DefaultDaemonLibraryPath()))
      << "messages seen: " << site.Dump();
  // The missing-library verdict is final too, so it gets the SAME kind
  // of entry as half a configuration: one warning, no recheck promise.
  EXPECT_EQ(1, log_count.load());
  EXPECT_EQ(EventLogLevel::kWarning, last_level);
  EXPECT_NE(GoogleString::npos,
            last_message.find("does not check again"))
      << last_message;
  EXPECT_EQ(GoogleString::npos, last_message.find("every 30 seconds"))
      << last_message;
}

#ifdef _WIN32

TEST_F(IisDaemonCheckTest, ARebuiltContextsHandlerReceivesTheAdaptersMessages) {
  // The adapter outlives the site context that asked for it, but a site's
  // handler dies with its context's factory.  This stages the rebuild:
  // register a handler, get the ready adapter, then "edit the
  // configuration" -- deregister the old handler (what Shutdown does) and
  // delete it -- and the adapter's later logging must reach the handler of
  // the rebuilt context only, not the deleted one.
  const uint64_t published = 1ULL << 30;
  const GoogleString volume = StrCat(dir_, "/handoff");
  CreateVolume(volume, published);
  const GoogleString pipe_name = UniquePipeName();
  PipeServer server(pipe_name);
  ASSERT_TRUE(server.valid());
  CountingBinder binder(published);
  InstallBinder(&binder);

  RecordingHandler* first = new RecordingHandler;
  IisDaemonCheckRegistry::Result ready = CheckSite(pipe_name, volume, first);
  ASSERT_NE(nullptr, ready.adapter);
  ASSERT_EQ(DaemonHealth::kReady, ready.adapter->health());

  // The configuration edit: the old context's Shutdown deregisters its
  // factory's handler, and the factory (with the handler) is deleted while
  // the registry's adapter stays.
  registry_->UnregisterSiteHandler(first);
  delete first;

  RecordingHandler rebuilt;
  IisDaemonCheckRegistry::Result again = CheckSite(pipe_name, volume, &rebuilt);
  EXPECT_EQ(ready.adapter, again.adapter);  // same key, reused

  // Drive the adapter's logging path: a failed record-cache open logs
  // through the registry's forwarding handler.
  ASSERT_NE(nullptr, binder.last());
  binder.last()->set_open_error(kPsErrNotFound);
  EXPECT_EQ(nullptr, again.adapter->RecordCache());
  EXPECT_TRUE(rebuilt.SawContaining(
      "in-place optimization waits for the optimizer worker's cache "
      "volume"))
      << rebuilt.Dump();
}

// A handler whose delivery takes a while, as a slow log file would.
class SlowHandler : public MessageHandler {
 public:
  std::atomic<bool> in_delivery{false};
  std::atomic<bool> delivered{false};

 protected:
  void MessageSImpl(MessageType /*type*/,
                    const GoogleString& /*message*/) override {
    in_delivery.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    delivered.store(true);
  }

  void FileMessageSImpl(MessageType type, const char* /*filename*/,
                        int /*line*/, const GoogleString& message) override {
    MessageSImpl(type, message);
  }
};

TEST_F(IisDaemonCheckTest, DeregisteringWaitsForAMessageBeingDelivered) {
  // A site's handler is deregistered and then deleted while the adapter,
  // which stays, may be logging through it on another thread at that very
  // moment.  The deregistration returns only once that delivery is over, and
  // no later message reaches the handler: deleting it right after is safe.
  const uint64_t published = 1ULL << 30;
  const GoogleString volume = StrCat(dir_, "/busy");
  CreateVolume(volume, published);
  const GoogleString pipe_name = UniquePipeName();
  PipeServer server(pipe_name);
  ASSERT_TRUE(server.valid());
  CountingBinder binder(published);
  InstallBinder(&binder);

  SlowHandler* slow = new SlowHandler;
  IisDaemonCheckRegistry::Result ready = CheckSite(pipe_name, volume, slow);
  ASSERT_NE(nullptr, ready.adapter);
  ASSERT_EQ(DaemonHealth::kReady, ready.adapter->health());
  ASSERT_NE(nullptr, binder.last());
  binder.last()->set_open_error(kPsErrNotFound);
  slow->in_delivery.store(false);
  slow->delivered.store(false);

  // The adapter logs a failed record-cache open through the registry.
  std::thread logging([&ready] { ready.adapter->RecordCache(); });
  while (!slow->in_delivery.load()) {
    std::this_thread::yield();
  }
  registry_->UnregisterSiteHandler(slow);
  EXPECT_TRUE(slow->delivered.load())
      << "the handler was deregistered while a message was in delivery";
  delete slow;
  logging.join();

  // Nothing is delivered to it afterwards.
  RecordingHandler rebuilt;
  IisDaemonCheckRegistry::Result again = CheckSite(pipe_name, volume, &rebuilt);
  EXPECT_EQ(ready.adapter, again.adapter);
}

#endif  // _WIN32

}  // namespace

}  // namespace net_instaweb

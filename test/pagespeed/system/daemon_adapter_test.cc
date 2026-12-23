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

// Startup behaviour of the optimizer-daemon adapter, its per-process volume
// handle, and the recorder factories that are built on that handle (they
// live here because this file owns the only fake that counts opens).
//
// The peer is faked at exactly ONE seam: the client-library binder.  A unit
// test cannot install a daemon package, and a fake that reproduced the
// daemon's cache would be a second implementation of the contract under test.
// So the fake stands in only for what a real peer would REPORT -- its ABI
// version, its cache-volume sizing, whether its volume opens -- and every
// other input is real: real filesystem paths, a real AF_UNIX socket for the
// reachability probe, and the adapter's real decision logic throughout.

#include "pagespeed/system/daemon_adapter.h"

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <direct.h>
#include <io.h>
#include <process.h>

#include <cerrno>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#ifdef _WIN32
// After windows.h: the security-API declarations it does not pull in.
#include <aclapi.h>
#include <sddl.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_ipro_recorder.h"
#include "pagespeed/system/daemon_record_arm.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "pagespeed/system/optimizer_volume_state.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/daemon_stub_test_util.h"

namespace net_instaweb {

namespace {

#ifdef _WIN32
// POSIX setenv/unsetenv have no direct Windows spelling; _putenv_s covers
// both, with an empty value for unset.
int setenv(const char* name, const char* value, int) {
  return _putenv_s(name, value);
}
int unsetenv(const char* name) { return _putenv_s(name, ""); }

// The CRT's narrow directory and file calls carry the ANSI code page, not
// UTF-8, so the non-ASCII fixtures below go through the wide APIs directly,
// converting exactly the way the adapter's own scan does.
bool Utf8ToWide(const GoogleString& utf8, std::wstring* out) {
  const int length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(),
                          static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return false;
  }
  out->assign(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(),
                      static_cast<int>(utf8.size()), &(*out)[0], length);
  return true;
}

// Creates (or truncates) one file at a wide path; false on failure.
bool TouchWideFile(const std::wstring& path) {
  const HANDLE handle =
      CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  CloseHandle(handle);
  return true;
}

// Makes a directory the CURRENT process user cannot list -- when a deny ACE
// binds this process; an ELEVATED token's backup and restore privileges
// bypass read denials, so the cases that need the refused listing ASK the
// OS, with one raw listing call, whether the deny bound, and skip with a
// reason when it did not (the exact analogue of the POSIX cases skipping
// under root; the ask never goes through the adapter under test).  The deny
// ACE
// names FILE_LIST_DIRECTORY only, on the current user's own SID: WRITE_DAC
// is not denied, and the owner of an object always holds WRITE_DAC, which
// is exactly what makes the restore possible.  The original DACL is put
// back when the fixture goes away, so the fixture's cleanup can still
// delete what is inside.
class DeniedDirectory {
 public:
  explicit DeniedDirectory(const GoogleString& dir) : dir_(dir) {
    if (!Utf8ToWide(dir, &wide_dir_)) {
      return;
    }
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
      return;
    }
    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    std::vector<char> user(needed);
    if (needed > 0 &&
        GetTokenInformation(token, TokenUser, user.data(), needed, &needed)) {
      const PTOKEN_USER token_user = reinterpret_cast<PTOKEN_USER>(user.data());
      if (token_user->User.Sid != nullptr) {
        ApplyDeny(token_user->User.Sid);
      }
    }
    CloseHandle(token);
  }

  ~DeniedDirectory() {
    if (applied_) {
      // Restore the ORIGINAL DACL before anything tries to list or delete
      // the directory; the ACL pointers live in the descriptor's storage,
      // which is freed only afterwards.
      SetNamedSecurityInfoW(wide_dir_.data(), SE_FILE_OBJECT,
                            DACL_SECURITY_INFORMATION, nullptr, nullptr,
                            original_dacl_, nullptr);
      applied_ = false;
    }
    if (descriptor_ != nullptr) {
      LocalFree(descriptor_);
    }
  }

  DeniedDirectory(const DeniedDirectory&) = delete;
  DeniedDirectory& operator=(const DeniedDirectory&) = delete;

  bool denied() const { return applied_; }

 private:
  // One deny ACE for FILE_LIST_DIRECTORY on `sid`, merged into the current
  // DACL.  SetEntriesInAclW produces canonical order, which puts deny ACEs
  // ahead of the allows already there, so the deny binds even though the
  // same SID also holds an allow.
  void ApplyDeny(PSID sid) {
    EXPLICIT_ACCESSW deny;
    ZeroMemory(&deny, sizeof(deny));
    deny.grfAccessPermissions = FILE_LIST_DIRECTORY;
    deny.grfAccessMode = DENY_ACCESS;
    deny.grfInheritance = NO_INHERITANCE;
    deny.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    deny.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    deny.Trustee.TrusteeType = TRUSTEE_IS_USER;

    PACL original = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(wide_dir_.c_str(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              &original, nullptr,
                              &descriptor) != ERROR_SUCCESS) {
      return;
    }
    // The descriptor owns the ACL it hands out; keep the descriptor and the
    // alias together for the restore, and free both in the destructor.
    PACL merged = nullptr;
    if (SetEntriesInAclW(1, &deny, original, &merged) == ERROR_SUCCESS) {
      if (SetNamedSecurityInfoW(wide_dir_.data(), SE_FILE_OBJECT,
                                DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                merged, nullptr) == ERROR_SUCCESS) {
        original_dacl_ = original;
        descriptor_ = descriptor;
        applied_ = true;
        descriptor = nullptr;
      }
    }
    if (merged != nullptr) {
      LocalFree(merged);
    }
    if (descriptor != nullptr) {
      LocalFree(descriptor);
    }
  }

  GoogleString dir_;
  std::wstring wide_dir_;
  PACL original_dacl_ = nullptr;
  PSECURITY_DESCRIPTOR descriptor_ = nullptr;
  bool applied_ = false;
};
#endif  // _WIN32

// The remediation fragment the permission cases assert on: POSIX names the
// `pagespeed` group join, Windows the access grant on the cache directory.
#ifdef _WIN32
const char kHintFragment[] = "IIS_IUSRS";
#else
const char kHintFragment[] = "not in the `pagespeed` group";
#endif

// The volume-open lock's side file, spelled here exactly as the module
// spells it: the scans must skip this name, and a refusal must never
// remove it, on both platforms.
const char kOpenLockFileName[] = ".pagespeed-module-open.lock";

// A daemon that reports whatever the test tells it to, and — crucially —
// MODELS the behaviour of the attach that the adapter is written against: the
// volume's filename is a function of the size, and an attach opens the file of
// exactly that size or finds none.  It never creates one.  The geohash itself
// is not reproduced (that would be a second implementation of the peer's
// naming); a distinguishable function of the size is enough and is what the
// test needs.
class FakeDaemonAbi : public DaemonAbi {
 public:
  FakeDaemonAbi(GoogleString volume_path, uint64_t published_size,
                bool publishes_size, bool sized_init)
      : volume_path_(std::move(volume_path)),
        published_size_(published_size),
        publishes_size_(publishes_size),
        sized_init_(sized_init) {}

  int VersionMajor() const override { return kRequiredAbiMajor; }
  int VersionMinor() const override { return kRequiredAbiMinor; }

  void CacheConfigInit(PsCacheConfig* config) const override {
    // Models the REAL dispatch, including the part that matters most: which
    // number ends up in struct_size.  The sized spelling records the size it
    // is GIVEN (the loader passes sizeof(PsCacheConfig)); the unsized one
    // records ITS OWN sizeof, which is how a grown peer becomes detectable.
    // A fake that stamped this build's size in both modes would agree with
    // the peer only by accident, and would hide exactly the disagreement the
    // loader's handshake exists to catch.
    if (sized_init_) {
      const size_t writes = std::min(sizeof(PsCacheConfig), grown_struct_bytes);
      observed_write_bytes = writes;
      memset(config, 0, writes);
      config->struct_size = sizeof(PsCacheConfig);
    } else {
      observed_write_bytes = grown_struct_bytes;
      memset(config, 0, grown_struct_bytes);
      config->struct_size = grown_struct_bytes;
    }
    config->volume_size = 1ULL << 30;  // the peer's compiled-in default
    config->ram_cache_size = 8 << 20;  // a peer that DOES offer a RAM tier
    config->max_metadata_size = 4096;
  }

  bool HasSizedCacheConfigInit() const override { return sized_init_; }

  uint64_t SharedConfigVolumeSize(const char* volume_path) const override {
    if (!publishes_size_ || republishes_nothing) {
      return 0;
    }
    return republished_size != 0 ? republished_size : published_size_;
  }

  bool PublishesVolumeSize() const override { return publishes_size_; }

  uint32_t SharedConfigGeneration(const char* volume_path) const override {
    ++generation_reads;
    return publishes_generation ? published_generation : 0;
  }

  bool PublishesGeneration() const override { return publishes_generation; }

  bool HasCacheAttach() const override { return has_attach; }

  int CacheAttach(const PsCacheConfig* config, uint32_t wait_limit_ms,
                  void** out_cache) const override {
    observed_wait_limit_ms = wait_limit_ms;
    // A test can hold the open here until it says go: the witness flips as
    // the open is reached, so another thread can measure against a known
    // state, and the gate releases when it stores non-zero.
    if (open_gate_witness != nullptr) {
      open_gate_witness->store(true);
    }
    while (open_gate != nullptr && open_gate->load() == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    observed_ram_cache_size = config->ram_cache_size;
    observed_volume_size = config->volume_size;
    ++opens;
    if (before_open != nullptr) {
      before_open();
    }
    if (open_error != kPsOk) {
      return open_error;
    }
    // The file of exactly this size, or nothing: attaching never creates one.
    const GoogleString name = VolumeFileFor(volume_path_, config->volume_size);
    FILE* f = fopen(name.c_str(), "r");
    if (f == nullptr) {
      return kPsErrNotFound;
    }
    fclose(f);
    // Fires while the caller is still inside the attach, so a test can change
    // the directory before the caller looks at it again.
    if (after_open != nullptr) {
      after_open(name);
    }
    *out_cache = const_cast<FakeDaemonAbi*>(this);
    return kPsOk;
  }

  void CacheClose(void* cache) const override {
    ++closes;
    if (external_closes != nullptr) {
      ++(*external_closes);
    }
  }
  const char* StrError(int error) const override { return "fake error"; }

  // The peer's per-failure explanation, or its absence.  Both are real
  // states: the entry point is bound optionally, so a daemon package from
  // before it was published answers nullptr and the adapter must still
  // produce a usable line.
  const char* LastErrorMessage() const override {
    return publishes_last_error ? last_error_message : nullptr;
  }

  // The record arm, which nothing in THIS file exercises: these cases are
  // about startup, and the arm has its own tests driven through the real
  // loader against the real stand-in library.  Every one of them therefore
  // refuses rather than quietly succeeding -- a fake that returned success
  // here would let a startup case accidentally "record" something and read
  // as evidence about an arm it never touched.
  void WriteParamsInit(PsWriteParams* params) const override {
    memset(params, 0, sizeof(*params));
    params->struct_size = sizeof(*params);
  }
  void NotifyParamsInit(PsNotifyParams* params) const override {
    memset(params, 0, sizeof(*params));
    params->struct_size = sizeof(*params);
  }
  int CacheWriteOriginalSite(void* /*cache*/, const char* /*url*/,
                             const char* /*hostname*/, const char* /*scheme*/,
                             const char* /*site*/,
                             const PsWriteParams* /*params*/,
                             void** /*out_handle*/) const override {
    return kPsErrInvalidArg;
  }
  int WriteData(void* /*handle*/, const void* /*data*/,
                size_t /*length*/) const override {
    return kPsErrInvalidArg;
  }
  int WriteClose(void* /*handle*/) const override { return kPsErrInvalidArg; }
  void WriteAbort(void* /*handle*/) const override {}
  int VaryUncacheable(const char* /*vary*/) const override { return 1; }
  // Refuses everything, and this pair is CONSISTENT rather than merely both
  // negative: the peer guarantees that a response it refuses never varies on
  // `Accept`, so a fake that refused storage and still claimed the axis would
  // be a peer no real library can be.
  int VaryVariesAccept(const char* /*vary*/) const override { return 0; }
  int ParseCacheControl(const char* /*header_value*/,
                        PsCacheControl* /*out*/) const override {
    return kPsErrInvalidArg;
  }
  uint32_t AgeAdjustedInsertTime(uint32_t now_seconds,
                                 uint32_t /*age_seconds*/) const override {
    return now_seconds;
  }
  uint32_t Classify(const char* /*accept*/, const char* /*user_agent*/,
                    const char* /*save_data*/,
                    const char* /*accept_encoding*/) const override {
    return 0;
  }
  int ClassifyContentType(const char* /*header*/) const override { return 4; }
  int OptionContextSignature(const char* /*payload*/, size_t /*length*/,
                             char* /*out*/,
                             size_t /*out_size*/) const override {
    return kPsErrInvalidArg;
  }
  int NotifyWorker(const char* /*socket_path*/,
                   const PsNotifyParams* /*params*/) const override {
    return kPsErrInvalidArg;
  }

  // The serve arm, on exactly the same terms as the record arm above: this
  // file is about STARTUP, and every read here answers "not found" rather
  // than quietly producing an entry.  A fake that served something would let
  // a startup case read as evidence about an arm it never touched, and the
  // serve arm has its own suite driven through the real loader against the
  // real stand-in.
  int CacheReadBestSite(void* /*cache*/, const char* /*url*/,
                        const char* /*hostname*/, const char* /*scheme*/,
                        const char* /*site*/, uint32_t /*mask*/,
                        void** out_result) const override {
    *out_result = nullptr;
    return kPsErrNotFound;
  }
  int CacheReadAlternateSite(void* /*cache*/, const char* /*url*/,
                             const char* /*hostname*/, const char* /*scheme*/,
                             const char* /*site*/, uint8_t /*alternate_id*/,
                             void** out_result) const override {
    *out_result = nullptr;
    return kPsErrNotFound;
  }
  int ReadContent(const void* /*result*/, const uint8_t** /*out_data*/,
                  size_t* /*out_length*/) const override {
    return kPsErrInvalidArg;
  }
  uint32_t ReadMask(const void* /*result*/) const override { return 0; }
  uint8_t ReadFlags(const void* /*result*/) const override { return 0; }
  int ReadContentType(const void* /*result*/) const override { return 4; }
  const char* ReadOriginContentType(const void* /*result*/) const override {
    return nullptr;
  }
  uint32_t ReadCacheInsertedAt(const void* /*result*/) const override {
    return 0;
  }
  uint32_t ReadOriginMaxAge(const void* /*result*/) const override { return 0; }
  uint32_t ReadOriginSMaxAge(const void* /*result*/) const override {
    return 0;
  }
  uint16_t ReadOriginCcFlags(const void* /*result*/) const override {
    return 0;
  }
  uint32_t ReadOriginLastModified(const void* /*result*/) const override {
    return 0;
  }
  const char* ReadOriginEtag(const void* /*result*/) const override {
    return nullptr;
  }
  const uint8_t* ReadOriginHtmlHash(const void* /*result*/) const override {
    return nullptr;
  }
  int ReadIsWorkerProcessed(const void* /*result*/) const override { return 0; }
  uint32_t ReadOriginContentLength(const void* /*result*/) const override {
    return 0;
  }
  void ReadFree(void* /*result*/) const override {}
  int EvaluateFreshness(const PsFreshnessInput* /*input*/,
                        const PsFreshnessConfig* /*config*/,
                        PsFreshnessResult* /*out*/) const override {
    return kPsErrInvalidArg;
  }
  int BuildCacheControl(const PsCacheControlInput* /*input*/, char* /*buf*/,
                        size_t /*capacity*/, size_t* /*out_len*/,
                        uint32_t* /*out_final_max_age*/) const override {
    return kPsErrInvalidArg;
  }
  int ServeStatsOpen(const char* /*cache_path*/,
                     void** out_handle) const override {
    *out_handle = nullptr;
    return kPsErrNotFound;
  }
  void ServeStatsRecordServeClass(void* /*handle*/, int /*serve_class*/,
                                  uint32_t /*flags*/) const override {}
  void ServeStatsRecordHit(void* /*handle*/, int /*content_type*/,
                           uint64_t /*original_bytes*/,
                           uint64_t /*optimized_bytes*/,
                           uint32_t /*mask*/) const override {}
  void ServeStatsClose(void* /*handle*/) const override {}

  // `<stem>-6-<size>` — the shape DaemonAdapter::VolumeFiles recognises.
  // The digit is the cache's on-disk FORMAT MAJOR.  Neither the matcher nor
  // this fake reads it: `VolumeFiles` requires a digit after the separator
  // and nothing more, so every case below is about where the "-N-<size>"
  // insert LANDS relative to the extension, not about which N it is.  The
  // literal 6 is the major that was in force when these were written and is
  // deliberately left alone across format bumps; pinning it would assert
  // something the code does not check.
  // For an extensioned stem the real cache layer INSERTS "-6-<size>" before
  // the extension ("cache.vol" -> "cache-6-<size>.vol"), splitting on the
  // LAST dot the way std::filesystem does: a leading dot is no extension
  // (".vol" -> ".vol-6-<size>"), a trailing dot is a bare-dot one ("cache."
  // -> "cache-6-<size>."), and a multi-dot name splits at its last dot
  // ("cache.vol.small" -> "cache.vol-6-<size>.small").  The split runs on
  // the BASENAME, as std::filesystem's does -- a naive full-path split would
  // treat a leading-dot basename (or a dotted directory) as an extension and
  // derive a name the real peer never writes.  The fake models all of it:
  // the adapter's matcher is written against exactly this naming, so a fake
  // that only knew the append form could not express the case.
  static GoogleString VolumeFileFor(const GoogleString& path, uint64_t size) {
    const GoogleString inserted =
        StrCat("-6-", Integer64ToString(static_cast<int64>(size)));
    const size_t slash = path.find_last_of('/');
    const GoogleString parent = slash == GoogleString::npos
                                    ? GoogleString()
                                    : path.substr(0, slash + 1);
    const GoogleString base =
        slash == GoogleString::npos ? path : path.substr(slash + 1);
    const size_t dot = base.find_last_of('.');
    if (dot != GoogleString::npos && dot > 0) {
      return StrCat(parent, base.substr(0, dot), inserted, base.substr(dot));
    }
    return StrCat(path, inserted);
  }

  size_t grown_struct_bytes = sizeof(PsCacheConfig);
  int open_error = kPsOk;
  // Called at the start of every open, before the file is looked for.
  std::function<void()> before_open;
  // Called after every open that found its file, with that file's name.
  std::function<void(const GoogleString& name)> after_open;
  // The reason the peer keeps beside the code, and whether it publishes one.
  // The default text is the field failure this seam was added for: the class
  // ("Input/output error") said nothing, the reason said exactly what to fix.
  bool publishes_last_error = true;
  const char* last_error_message =
      "could not set its mode to 0660 (Operation not permitted)";
  // The generation the fake's shared config reports, and whether it reports
  // one at all.  Defaults are the post-H1 contract (generation published,
  // matching this build); a test moves them to play a pre-H1 daemon or a
  // skewed one.
  bool publishes_generation = true;
  uint32_t published_generation = DaemonAdapter::kCacheDirGeneration;
  // False for an optimizer package from before ps_cache_attach.
  bool has_attach = true;

  // Written by every open, and opens can overlap on several threads.
  mutable std::atomic<size_t> observed_ram_cache_size{0};
  mutable std::atomic<uint64_t> observed_volume_size{0};
  mutable std::atomic<uint32_t> observed_wait_limit_ms{0};
  mutable size_t observed_write_bytes = 0;
  // Times the shared config's generation was read: once per start-up check
  // and once per serving-recheck probe, so a test can count probes across
  // threads without sleeping.
  mutable std::atomic<int> generation_reads{0};
  mutable std::atomic<int> opens{0};
  mutable std::atomic<int> closes{0};
  // Set by a test that needs to count closes after the fake itself is gone
  // (adapter destruction frees the fake; the pointee must outlive it).
  int* external_closes = nullptr;
  // What the daemon publishes AFTER this fake was made: a daemon restarted
  // with another cache size while the web server kept running.  0 leaves
  // the size it was made with.
  uint64_t republished_size = 0;
  // The daemon's shared configuration has become unreadable.
  bool republishes_nothing = false;
  // Set by a test that needs the open to block until it says go.
  std::atomic<int>* open_gate = nullptr;
  std::atomic<bool>* open_gate_witness = nullptr;

 private:
  GoogleString volume_path_;
  uint64_t published_size_;
  bool publishes_size_;
  bool sized_init_;
};

#ifndef _WIN32
// Owns a listening AF_UNIX socket so the reachability probe has something real
// to connect to.
class ListeningSocket {
 public:
  explicit ListeningSocket(const GoogleString& path) : path_(path) {
    fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, path_.data(), path_.size());
    bound_ = bind(fd_, reinterpret_cast<struct sockaddr*>(&address),
                  sizeof(address)) == 0 &&
             listen(fd_, 4) == 0;
  }
  ~ListeningSocket() {
    if (fd_ >= 0) close(fd_);
    unlink(path_.c_str());
  }
  bool bound() const { return bound_; }

 private:
  GoogleString path_;
  int fd_ = -1;
  bool bound_ = false;
};

// Releases the listen fd, every parked client fd and the socket file on
// every exit path -- including an ASSERT failure before the end of the case,
// which would otherwise leak them and strand the fixture's rmdir.
class BacklogFillGuard {
 public:
  BacklogFillGuard(int listen_fd, const GoogleString& path)
      : listen_fd_(listen_fd), path_(path) {}
  ~BacklogFillGuard() {
    for (const int client : parked_) {
      close(client);
    }
    if (listen_fd_ >= 0) {
      close(listen_fd_);
    }
    unlink(path_.c_str());
  }

  std::vector<int>* parked() { return &parked_; }
  bool bound() const { return bound_; }
  void set_bound() { bound_ = true; }
  // The errno the failed client connect answered, 0 when the queue filled.
  int fill_errno() const { return fill_errno_; }
  void set_fill_errno(int fill_errno) { fill_errno_ = fill_errno; }

 private:
  std::vector<int> parked_;
  int listen_fd_;
  GoogleString path_;
  bool bound_ = false;
  int fill_errno_ = 0;
};
#endif  // !_WIN32

#ifdef _WIN32
// The reachability-text fragments the absent-socket cases assert on, per
// platform: the error spelling is the OS's, and the start line is generic
// on Windows (it names no unit to start).
const char kNotFoundText[] = "cannot find the file specified";
const char kStartDaemonFragment[] = "start the optimizer worker";
const char kNotExistsStartFragment[] =
    "The named pipe does not exist -- start the optimizer worker";
// The pipe-permission fragment: the optimizer decides who may open its
// pipe, so the sentence names that and the refusal -- no grant.
const char kPipeAccessFragment[] = "the optimizer decides who may open it";
#else
const char kNotFoundText[] = "No such file or directory";
const char kStartDaemonFragment[] = "start the optimizer worker";
const char kNotExistsStartFragment[] =
    "The socket does not exist -- start the optimizer worker";
#endif

#ifdef _WIN32
namespace {
// Spell a configured pipe base name the way the operator recognises it (and
// the way the probe's messages do).
GoogleString FullPipeName(const GoogleString& base) {
  return StrCat("\\\\.\\pipe\\", base);
}
bool Utf8ToWidePath(const GoogleString& utf8, std::wstring* out) {
  const int length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(),
                          static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return false;
  }
  out->assign(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(),
                      static_cast<int>(utf8.size()), &(*out)[0], length);
  return true;
}
}  // namespace

// The raw-OS skip condition for the refused-listing cases: whether a
// listing of `dir` is refused with access denied RIGHT NOW.  Decided by the
// OS call itself, never by the adapter under test -- a broken adapter must
// not be able to turn its own tests into skips.  A listing that fails for
// any other reason is reported through `unexpected` (the case fails with
// the code; it does not skip).
bool DirectoryListingIsRefused(const GoogleString& dir, DWORD* unexpected) {
  *unexpected = 0;
  std::wstring wide;
  if (!Utf8ToWidePath(dir, &wide)) {
    *unexpected = ERROR_INVALID_PARAMETER;
    return false;
  }
  WIN32_FIND_DATAW data;
  HANDLE find = FindFirstFileW((wide + L"\\*").c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    FindClose(find);
    return false;
  }
  const DWORD code = GetLastError();
  if (code == ERROR_ACCESS_DENIED) {
    return true;
  }
  *unexpected = code;
  return false;
}
// A pipe whose DACL denies the current user, so a connect meets access
// denied -- WHEN the denial binds this process.  The cases that need it ask
// the OS for the probe's own first answer and skip with the observed code
// when the denial does not bind (the same elevation caveat the refused
// -listing cases carry).
class DeniedPipe {
 public:
  // `ace` is the SDDL entry before the current user's SID; the default
  // denies everything.  A grant of the worker's client mask models a foreign
  // account, which meets only the Authenticated Users entry.
  explicit DeniedPipe(const GoogleString& base,
                      const wchar_t* ace = L"(D;;FA;;;")
      : full_(FullPipeName(base)) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
      return;
    }
    wchar_t* sid_text = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    do {
      DWORD needed = 0;
      GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
      std::vector<char> user(needed);
      if (needed == 0 || !GetTokenInformation(token, TokenUser, user.data(),
                                              needed, &needed)) {
        break;
      }
      const PTOKEN_USER token_user = reinterpret_cast<PTOKEN_USER>(user.data());
      if (token_user->User.Sid == nullptr ||
          !ConvertSidToStringSidW(token_user->User.Sid, &sid_text)) {
        break;
      }
      // Deny FILE_ALL_ACCESS for the current user, nothing else: the
      // creator's own handle is unaffected.
      const std::wstring sddl_text =
          std::wstring(L"D:") + ace + sid_text + L")";
      SECURITY_ATTRIBUTES attributes;
      ZeroMemory(&attributes, sizeof(attributes));
      attributes.nLength = sizeof(attributes);
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
              sddl_text.c_str(), SDDL_REVISION_1,
              &attributes.lpSecurityDescriptor, nullptr)) {
        break;
      }
      std::wstring wide;
      if (Utf8ToWidePath(full_, &wide)) {
        instance_ =
            CreateNamedPipeW(wide.c_str(), PIPE_ACCESS_DUPLEX,
                             PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                             4096, 4096, 0, &attributes);
      }
      descriptor = attributes.lpSecurityDescriptor;
    } while (false);
    if (descriptor != nullptr) {
      LocalFree(descriptor);
    }
    if (sid_text != nullptr) {
      LocalFree(sid_text);
    }
    CloseHandle(token);
  }

  ~DeniedPipe() {
    if (instance_ != INVALID_HANDLE_VALUE) {
      CloseHandle(instance_);
    }
  }

  DeniedPipe(const DeniedPipe&) = delete;
  DeniedPipe& operator=(const DeniedPipe&) = delete;

  bool created() const { return instance_ != INVALID_HANDLE_VALUE; }

  // Whether OPENING the pipe is refused for this process.  The guard is a
  // raw CreateFileW -- the probe's own first call, not the wait:
  // WaitNamedPipeW performs no access check, so it can succeed (or report
  // absence) for a pipe this identity may not open, and a guard built on it
  // would skip everywhere while the denied branch never ran anywhere.
  // Success means the deny does not bind this token; ERROR_ACCESS_DENIED
  // means it does; anything else is surfaced through `observed_error` for
  // the case to fail with.
  bool access_is_denied_for_this_process() const {
    std::wstring wide;
    if (!Utf8ToWidePath(full_, &wide)) {
      return false;
    }
    HANDLE pipe = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
      CloseHandle(pipe);
      observed_error_ = 0;
      return false;
    }
    observed_error_ = GetLastError();
    return observed_error_ == ERROR_ACCESS_DENIED;
  }

  DWORD observed_error() const { return observed_error_; }

 private:
  GoogleString full_;
  HANDLE instance_ = INVALID_HANDLE_VALUE;
  mutable DWORD observed_error_ = 0;
};

// The ListeningSocket twin: a named-pipe server on its own thread, offering
// instances of `base` for as long as it lives.  The next instance is created
// BEFORE the served one is dropped, so a connecting probe never meets a
// moment with no instance at all; each probe opens and closes at once and
// the server loops.  The connect wait runs OVERLAPPED alongside a stop
// event, so teardown only signals -- no handle is closed out from under a
// wait, and the destructor's join can never block on an unbounded wait
// (the server leaves its last handle open for the destructor to close).
class ListeningSocket {
 public:
  explicit ListeningSocket(const GoogleString& base)
      : full_(FullPipeName(base)) {
    std::wstring wide;
    if (!Utf8ToWidePath(full_, &wide)) {
      return;
    }
    wide_ = wide;
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    connect_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (stop_event_ == nullptr || connect_event_ == nullptr) {
      return;
    }
    thread_ = std::thread([this] { Serve(); });
    // Bounded wait for the first instance to exist: the loop leaves as
    // soon as it does, so the allowance only ever bills a loaded host
    // (issue #208), and widening it from 1 s costs a healthy run nothing.
    for (int i = 0; i < 2000 && !bound_.load(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  ~ListeningSocket() {
    stop_.store(true);
    if (stop_event_ != nullptr) {
      SetEvent(stop_event_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    // The server never closes the instance it is waiting on; it leaves it
    // registered for the destructor, after the join.
    HANDLE leftover = INVALID_HANDLE_VALUE;
    {
      std::lock_guard<std::mutex> lock(mu_);
      leftover = current_;
    }
    if (leftover != INVALID_HANDLE_VALUE) {
      CloseHandle(leftover);
    }
    if (connect_event_ != nullptr) {
      CloseHandle(connect_event_);
    }
    if (stop_event_ != nullptr) {
      CloseHandle(stop_event_);
    }
  }

  bool bound() const { return bound_.load(); }

 private:
  HANDLE MakeInstance() {
    return CreateNamedPipeW(
        wide_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        2 /* the rotation holds two */, 4096, 4096, 0, nullptr);
  }

  void Serve() {
    HANDLE instance = MakeInstance();
    if (instance == INVALID_HANDLE_VALUE) {
      return;
    }
    bound_.store(true);
    for (;;) {
      // A member, not a local: on the stop path the connect is still
      // pending when this thread returns, and the kernel completes it into
      // this structure when the destructor closes the instance.
      ZeroMemory(&overlapped_, sizeof(overlapped_));
      overlapped_.hEvent = connect_event_;
      ResetEvent(connect_event_);
      BOOL connected = ConnectNamedPipe(instance, &overlapped_);
      if (!connected) {
        const DWORD why = GetLastError();
        // ERROR_NO_DATA: a client opened and closed between this instance's
        // creation and this call -- a probe that already came and went,
        // handled like any other served connection.
        if (why == ERROR_PIPE_CONNECTED || why == ERROR_NO_DATA) {
          connected = TRUE;
        } else if (why != ERROR_IO_PENDING) {
          break;
        }
      }
      if (!connected) {
        {
          std::lock_guard<std::mutex> lock(mu_);
          current_ = instance;
        }
        const HANDLE waits[2] = {connect_event_, stop_event_};
        const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        {
          std::lock_guard<std::mutex> lock(mu_);
          // On stop, LEAVE the instance registered for the destructor,
          // which closes it after the join (the pending connect completes
          // into `overlapped_`); on connect, deregister it -- the loop
          // below owns it from here.
          current_ = (wait == WAIT_OBJECT_0) ? INVALID_HANDLE_VALUE : instance;
        }
        if (wait != WAIT_OBJECT_0) {
          return;
        }
      }
      // A client attached and, for the probe, closed at once.  The NEXT
      // instance exists before this one is dropped, so the namespace never
      // has a no-instance moment.
      HANDLE next = MakeInstance();
      DisconnectNamedPipe(instance);
      CloseHandle(instance);
      if (next == INVALID_HANDLE_VALUE) {
        return;
      }
      instance = next;
      if (stop_.load()) {
        {
          std::lock_guard<std::mutex> lock(mu_);
          current_ = instance;
        }
        return;
      }
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (current_ == INVALID_HANDLE_VALUE) {
        current_ = instance;
      }
    }
  }

  GoogleString full_;
  std::wstring wide_;
  OVERLAPPED overlapped_ = {};
  std::thread thread_;
  std::atomic<bool> bound_{false};
  std::atomic<bool> stop_{false};
  std::mutex mu_;
  HANDLE current_ = INVALID_HANDLE_VALUE;
  HANDLE stop_event_ = nullptr;
  HANDLE connect_event_ = nullptr;
};

// The BacklogFillGuard twin: a pipe with ONE instance, taken and held for
// this object's life, so every later probe meets the all-instances-taken
// state -- deterministically, which is why the backlog cases run rather
// than skip on this platform.
class BacklogFillGuard {
 public:
  explicit BacklogFillGuard(const GoogleString& base)
      : full_(FullPipeName(base)) {
    std::wstring wide;
    if (!Utf8ToWidePath(full_, &wide)) {
      return;
    }
    server_ =
        CreateNamedPipeW(wide.c_str(), PIPE_ACCESS_DUPLEX,
                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                         1 /* exactly one instance */, 4096, 4096, 0, nullptr);
    if (server_ == INVALID_HANDLE_VALUE) {
      return;
    }
    bound_ = true;
    client_ = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                          nullptr, OPEN_EXISTING, 0, nullptr);
    if (client_ == INVALID_HANDLE_VALUE) {
      return;
    }
    // Wait until the server side has seen the connection: from here the one
    // instance is taken and the busy state is in force.
    if (ConnectNamedPipe(server_, nullptr) ||
        GetLastError() == ERROR_PIPE_CONNECTED) {
      held_ = true;
    }
  }

  ~BacklogFillGuard() {
    if (client_ != INVALID_HANDLE_VALUE) {
      CloseHandle(client_);
    }
    if (server_ != INVALID_HANDLE_VALUE) {
      DisconnectNamedPipe(server_);
      CloseHandle(server_);
    }
  }

  bool bound() const { return bound_; }
  // The full-queue state is deterministic on this platform: a fixture that
  // failed to hold its one instance is a FAILURE of the case, not a
  // condition to skip on (the POSIX lane skips when the KERNEL answers a
  // full queue with something else; this fixture creates the full queue
  // itself, so it either holds it or the case is broken).
  int fill_errno() const {
    if (!held_) {
      ADD_FAILURE() << "the busy fixture could not hold its pipe instance";
    }
    return EAGAIN;
  }

 private:
  GoogleString full_;
  HANDLE server_ = INVALID_HANDLE_VALUE;
  HANDLE client_ = INVALID_HANDLE_VALUE;
  bool bound_ = false;
  bool held_ = false;
};
#endif  // _WIN32

const uint64_t kDaemonSize = 2ULL << 30;  // NOT the peer's compiled-in default

// Waits up to `timeout_ms` REAL milliseconds for `flag`.  Bounded like
// every wait in this file: a case whose witness never fires must fail,
// not hang the suite.
bool WaitFor(std::atomic<bool>* flag, int timeout_ms) {
  const std::chrono::steady_clock::time_point deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (!flag->load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return flag->load();
}

// Joins a collaborator thread on every way out of a case, releasing its
// park latch first so a parked collaborator cannot outlive the case (the
// same destructor contract the gated-open case below established with its
// FinishAndJoin).
struct ReleaseAndJoin {
  ~ReleaseAndJoin() {
    release->store(true);
    if (thread->joinable()) {
      thread->join();
    }
  }
  std::atomic<bool>* release;
  std::thread* thread;
};

class DaemonAdapterTest : public testing::Test {
 protected:
  DaemonAdapterTest() : handler_(new NullMutex) {
    // A SHORT directory, on purpose.  AF_UNIX paths are capped at ~108 bytes
    // and the test runner's temp directory is routinely longer than that on
    // its own, which would make every socket case fail for a reason that has
    // nothing to do with the adapter.
#ifndef _WIN32
    dir_ = StrCat("/tmp/mps-daemon-", IntegerToString(getpid()));
    mkdir(dir_.c_str(), 0700);
#else
    dir_ = StrCat(GTestTempDir(), "\\mps-daemon-", IntegerToString(_getpid()));
    const int mk = _mkdir(dir_.c_str());
    EXPECT_TRUE(mk == 0 || errno == EEXIST) << dir_;
#endif
    // A forward slash before the leaf name on every platform: the fake's
    // VolumeFileFor splits the path on '/', so the separator is load-bearing
    // (mixed separators in the remainder are fine to Windows APIs).
    volume_ = StrCat(dir_, "/volume");
    // Process-wide by design, so each test starts from a clean slate.
    DaemonAdapter::ResetAnnouncementsForTesting();
    DaemonAdapter::ResetSocketVerdictsForTesting();
    DaemonAdapter::SetVolumeOpenLockDisabledForTesting(false);
  }

  ~DaemonAdapterTest() override {
#ifndef _WIN32
    for (const GoogleString& name : DaemonAdapter::VolumeFiles(volume_)) {
      unlink(StrCat(dir_, "/", name).c_str());
    }
    unlink(StrCat(volume_, ".gen").c_str());
    rmdir(dir_.c_str());
#else
    // The native shape of the POSIX dirent loop on the left: remove the
    // fixture's files, then the directory.
    const GoogleString pattern = StrCat(dir_, "\\*");
    struct _finddata_t found;
    const intptr_t handle = _findfirst(pattern.c_str(), &found);
    if (handle != -1) {
      do {
        if ((found.attrib & _A_SUBDIR) == 0) {
          _unlink(StrCat(dir_, "\\", found.name).c_str());
        }
      } while (_findnext(handle, &found) == 0);
      _findclose(handle);
    }
    _rmdir(dir_.c_str());
#endif
  }

  // Stand in for the daemon having already created its volume at `size`.
  void DaemonCreatedItsVolume(uint64_t size) {
    const GoogleString path = FakeDaemonAbi::VolumeFileFor(volume_, size);
    FILE* f = fopen(path.c_str(), "a");
    ASSERT_TRUE(f != nullptr);
    fclose(f);
#ifndef _WIN32
    ASSERT_EQ(0, chmod(path.c_str(), 0660));  // as the daemon does
#endif
  }

  // Stand in for the daemon having replaced its volume: a full cache purge
  // rewrites "<volume path>.gen" with the next number and a newline.
  void DaemonPublishedGeneration(uint64_t generation) {
    FILE* f = fopen(StrCat(volume_, ".gen").c_str(), "w");
    ASSERT_TRUE(f != nullptr);
    fprintf(f, "%llu\n", static_cast<unsigned long long>(generation));
    fclose(f);
  }

  // The generation file with exactly `text` in it.
  void WriteGenerationFile(const GoogleString& text) {
    FILE* f = fopen(StrCat(volume_, ".gen").c_str(), "w");
    ASSERT_TRUE(f != nullptr);
    fputs(text.c_str(), f);
    fclose(f);
  }

  DaemonAdapter* MakeAdapter(const GoogleString& socket_path) {
    DaemonAdapter* adapter = new DaemonAdapter(socket_path, volume_, &handler_);
    adapter->set_abi_loader(
        [this](StringPiece path, GoogleString* error) -> DaemonAbi* {
          // Serialised so two tests can drive adapters from two threads.
          std::lock_guard<std::mutex> lock(abi_loader_mutex_);
          if (!library_available_) {
            StrAppend(error, "no library at ", path);
            return nullptr;
          }
          FakeDaemonAbi* abi = new FakeDaemonAbi(volume_, published_size_,
                                                 publishes_size_, sized_init_);
          abi->open_error = fake_open_error_;
          abi->grown_struct_bytes = grown_struct_bytes_;
          abi->publishes_generation = publishes_generation_;
          abi->published_generation = published_generation_;
          abi->has_attach = has_attach_;
          abi->publishes_last_error = publishes_last_error_;
          abi->last_error_message = last_error_message_;
          abi->before_open = fake_before_open_;
          abi->after_open = fake_after_open_;
          last_abi_ = abi;
          return abi;
        });
    // Every case drives the retry schedule off `now_ms_`; nothing sleeps.
    adapter->set_monotonic_clock([this]() { return now_ms_; });
    return adapter;
  }

  // An adapter that has reached kReady, ready for the record arm.  The
  // record-cache open is a SECOND open, after startup's, so a case can make
  // startup succeed and that one fail -- which is the field failure: the
  // parent process could open the volume and the dropped children could not.
  // `socket_path` must already be listening.
  DaemonAdapter* ReadyAdapter(const GoogleString& socket_path) {
    DaemonCreatedItsVolume(kDaemonSize);
    DaemonAdapter* adapter = MakeAdapter(socket_path);
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
    EXPECT_EQ(DaemonHealth::kReady, adapter->health());
    return adapter;
  }

  GoogleString SocketPath(const GoogleString& name) {
#ifdef _WIN32
    // A pipe BASE name, unique per process and per call: the pipe namespace
    // is machine-global, and a leftover from a previous run must not answer
    // a case that expects an absent endpoint.
    static std::atomic<int> pipe_counter(0);
    return StrCat("mps-", IntegerToString(_getpid()), "-",
                  IntegerToString(pipe_counter.fetch_add(1)), "-", name);
#else
    return StrCat(dir_, "/", name);
#endif
  }

#ifndef _WIN32
  // Binds a listen(fd, 0) socket at `socket_path` and parks non-blocking
  // clients until its accept queue answers EAGAIN, so a probe meets a full
  // queue. The loop is bounded so a kernel that will not fill it cannot
  // spin. A kernel that answers a full queue with something other than
  // EAGAIN is reported through the guard's fill_errno() for the caller to
  // skip on, rather than failing the case for the wrong reason. The
  // returned guard owns the fds and the socket file.
  std::unique_ptr<BacklogFillGuard> FillBackloggedQueue(
      const GoogleString& socket_path) {
    const int listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    EXPECT_GE(listen_fd, 0);
    auto guard = std::make_unique<BacklogFillGuard>(listen_fd, socket_path);
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (socket_path.size() >= sizeof(address.sun_path)) {
      ADD_FAILURE() << "socket path too long for sun_path: " << socket_path;
      return guard;
    }
    memcpy(address.sun_path, socket_path.data(), socket_path.size());
    if (bind(listen_fd, reinterpret_cast<struct sockaddr*>(&address),
             sizeof(address)) == 0 &&
        listen(listen_fd, 0) == 0) {
      guard->set_bound();
    } else {
      ADD_FAILURE() << "cannot bind/listen on " << socket_path;
    }
    std::vector<int>& parked = *guard->parked();
    for (;;) {
      const int client = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
      EXPECT_GE(client, 0);
      if (connect(client, reinterpret_cast<struct sockaddr*>(&address),
                  sizeof(address)) != 0) {
        const int fill_errno = errno;
        close(client);
        guard->set_fill_errno(fill_errno);
        break;
      }
      parked.push_back(client);
      if (parked.size() >= 1000u) {
        ADD_FAILURE() << "the accept queue never fills";
        guard->set_fill_errno(0);
        break;
      }
    }
    return guard;
  }

  // True when this kernel answered the full accept queue with EAGAIN, the
  // answer the probe's backlog path is built on.  The skip itself stays in
  // the test body: GTEST_SKIP() returns from the function it is written in.
  bool QueueFilledWithEagain(const BacklogFillGuard& fill) {
    return fill.fill_errno() == EAGAIN;
  }
#else
  // The Windows twin: ONE pipe instance, created and held, is the full
  // queue -- deterministically, with no kernel-dependent fill errno to
  // skip on.  Every later probe meets an instance that will not free.
  std::unique_ptr<BacklogFillGuard> FillBackloggedQueue(
      const GoogleString& socket_path) {
    return std::make_unique<BacklogFillGuard>(socket_path);
  }

  bool QueueFilledWithEagain(const BacklogFillGuard& fill) {
    return fill.fill_errno() == EAGAIN;
  }
#endif  // !_WIN32

  // Everything the handler has logged so far, for content assertions.
  GoogleString Messages() {
    GoogleString dump;
    StringWriter writer(&dump);
    handler_.Dump(&writer);
    return dump;
  }

  GoogleString dir_;
  GoogleString volume_;
  MockMessageHandler handler_;
  std::mutex abi_loader_mutex_;
  bool library_available_ = true;
  bool publishes_size_ = true;
  bool sized_init_ = true;
  uint64_t published_size_ = kDaemonSize;
  size_t grown_struct_bytes_ = sizeof(PsCacheConfig);
  int fake_open_error_ = kPsOk;
  bool publishes_generation_ = true;
  bool has_attach_ = true;
  bool publishes_last_error_ = true;
  const char* last_error_message_ =
      "could not set its mode to 0660 (Operation not permitted)";
  uint32_t published_generation_ = DaemonAdapter::kCacheDirGeneration;
  // Wired onto every fake this fixture makes.
  std::function<void()> fake_before_open_;
  std::function<void(const GoogleString& name)> fake_after_open_;
  // The retry schedule's clock.  Advanced by a case, never by time passing.
  int64_t now_ms_ = 0;
  FakeDaemonAbi* last_abi_ = nullptr;

  // The handler's full text, for asserting what a message says.
  GoogleString DumpedMessages() {
    GoogleString dumped;
    StringWriter writer(&dumped);
    handler_.Dump(&writer);
    return dumped;
  }

};

// --- unconfigured -----------------------------------------------------------

TEST_F(DaemonAdapterTest, NoDaemonConfiguredIsSilentAndStarts) {
  DaemonAdapter adapter("", "", &handler_);
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter.StartupCheck());
  EXPECT_EQ(DaemonHealth::kNotConfigured, adapter.health());
  EXPECT_EQ(0, handler_.TotalMessages());
}

TEST_F(DaemonAdapterTest, HalfAConfigurationDegradesButStillStarts) {
  DaemonAdapter adapter("/nonexistent/socket", "", &handler_);
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter.StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter.health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
}

// --- daemon absent / unusable ----------------------------------------------

TEST_F(DaemonAdapterTest, AbsentLibraryTurnsIproOffWithOneLoudLine) {
  library_available_ = false;
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("a.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
}

TEST_F(DaemonAdapterTest, TheLoudLineIsOncePerProcessNotOncePerAdapter) {
  // The deployment doc tells an operator to read the error log once, and a
  // server rebuilds its contexts during startup — so a per-object latch would
  // make that instruction wrong.  Distinct ADAPTERS, same condition, one line.
  library_available_ = false;
  for (int i = 0; i < 5; ++i) {
    std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("a.sock")));
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  }
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
}

TEST_F(DaemonAdapterTest, ADifferentConditionIsStillHeard) {
  // ... but a second server failing a DIFFERENT way must not be swallowed.
  library_available_ = false;
  std::unique_ptr<DaemonAdapter> a(MakeAdapter(SocketPath("a.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, a->StartupCheck());

  library_available_ = true;
  publishes_size_ = false;
  std::unique_ptr<DaemonAdapter> b(MakeAdapter(SocketPath("b.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, b->StartupCheck());
  EXPECT_EQ(2, handler_.MessagesOfType(kError));
}

TEST_F(DaemonAdapterTest, UnreachableSocketTurnsIproOff) {
  DaemonCreatedItsVolume(kDaemonSize);
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("no.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
}

TEST_F(DaemonAdapterTest, AnAbsentSocketSaysToStartTheDaemon) {
  // One half of the H2/H3 startup distinction: a missing socket means the
  // daemon is not running, and the line carries that remediation.
  DaemonCreatedItsVolume(kDaemonSize);
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("gone.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kStartDaemonFragment))
      << Messages();
}

TEST_F(DaemonAdapterTest, AnAbsentSocketAnswersAtOnceWithTheSameText) {
  // The connect deadline changes nothing for a socket that is not there: the
  // same text as before, and it does not wait the deadline out.
  DaemonCreatedItsVolume(kDaemonSize);
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("fast.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  // "At once" is asserted by outcome, not by a wall-clock bound, which a
  // loaded host overruns (issues #208, #318): the not-found text can only
  // come from a connect that failed outright, while a probe that waited
  // the deadline out announces "did not accept a connection" instead, so
  // the finds below separate the two shapes however long the host took.
  EXPECT_NE(GoogleString::npos,
            Messages().find("the optimizer worker does not answer at "))
      << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find(kNotFoundText)) << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find(kStartDaemonFragment))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("did not accept a connection"))
      << Messages();
}

TEST_F(DaemonAdapterTest, ABackloggedListenerCostsTheDeadlineAndNoMore) {
  // Full-queue behaviour: a listener whose every instance is taken makes the
  // probe wait out its deadline rather than hang the start.  On POSIX the
  // queue is filled by parked clients (and a kernel that answers a full
  // queue with something other than EAGAIN skips); on Windows one held pipe
  // instance is the full queue, deterministically.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("full.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  const std::chrono::steady_clock::time_point start =
      std::chrono::steady_clock::now();
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  const int64_t elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start)
          .count();

  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find("did not accept a connection"))
      << Messages();
  // Only the lower bound remains, and it is the load-immune half: it
  // catches a probe that answers early instead of paying the deadline,
  // and host load can only widen the span.  No upper bound: one with
  // headroom for the load this case has seen (10 s, issue #241) cannot
  // tell even a doubled deadline from load, and a probe that never
  // returns is caught by the target's 60 s small-size timeout (see
  // BUILD); a finite EXPECT_LT never sees a hang either.  The "no more"
  // across repeated probes of one path is carried by the latch cases
  // (ASecondProbeOfTheSamePathInsideTheLatchIsFree,
  // TwoThreadsProbingOnePathCannotRaceTheLatch).
  EXPECT_GE(elapsed_ms, 1900) << elapsed_ms;
}

TEST_F(DaemonAdapterTest, ASecondProbeOfTheSamePathInsideTheLatchIsFree) {
  // The deadline is paid once per process per path: the first probe of a
  // backlogged socket costs it, and the second reuses the latched verdict
  // without probing again.  The second probe is checked by outcome, not by
  // a wall-clock bound: the fill guard is dropped first, so the path no
  // longer exists and a probe that slipped past the latch would answer
  // with the absent-socket text, a different line the announcement latch
  // cannot collapse (issue #208).
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("latched.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }

  // The case tests "inside the latch", not expiry, so the latch is
  // lengthened: a host stall over the default 10 s between the two probes
  // would expire it and read like a latch bug.  Expiry stays covered by
  // the 100 ms cases below.
  DaemonAdapter::SetSocketVerdictLatchMsForTesting(600000);

  std::unique_ptr<DaemonAdapter> first(MakeAdapter(socket_path));
  const std::chrono::steady_clock::time_point first_start =
      std::chrono::steady_clock::now();
  EXPECT_EQ(DaemonStartupStatus::kOk, first->StartupCheck());
  const int64_t first_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - first_start)
          .count();
  EXPECT_EQ(DaemonHealth::kUnavailable, first->health());
  // The deadline really was paid, so the latch has a verdict to serve and
  // this case is not vacuous.
  EXPECT_GE(first_ms, 1900) << first_ms;

  // The guard drops: the parked clients and the listener close, and the
  // socket file is unlinked, so the path no longer exists.
  fill.reset();
  std::unique_ptr<DaemonAdapter> second(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, second->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, second->health());
  // The latched verdict, not a fresh probe: a fresh probe of the now
  // absent path would announce the absent-socket text as a second line.
  EXPECT_NE(GoogleString::npos, Messages().find("did not accept a connection"))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find(kNotExistsStartFragment))
      << Messages();
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
}

TEST_F(DaemonAdapterTest, TheLatchIsPerSocketPath) {
  // A socket absent while a different path is latched is still probed for
  // real -- the latch serves only its own path -- and answers with its own
  // ENOENT text.  Checked by outcome, not by a wall-clock bound, which a
  // loaded CI host or a sanitizer build overruns (issue #208).
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("latched2.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }
  std::unique_ptr<DaemonAdapter> latched(MakeAdapter(socket_path));
  ASSERT_EQ(DaemonStartupStatus::kOk, latched->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, latched->health());

  std::unique_ptr<DaemonAdapter> absent(MakeAdapter(SocketPath("gone2.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, absent->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, absent->health());
  EXPECT_NE(GoogleString::npos, Messages().find("did not accept a connection"))
      << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find(kNotExistsStartFragment))
      << Messages();
  // Both messages were heard: their texts differ, so the announcement latch
  // does not collapse them.
  EXPECT_EQ(2, handler_.MessagesOfType(kError)) << Messages();
}

#ifdef _WIN32
TEST_F(DaemonAdapterTest, AnAbsentPipeAnswersAtOnceWhileAnotherPipeIsBusy) {
  // #1050: the probe once waited for an instance BEFORE opening, and on some
  // hosts a wait on an absent name sat out the whole deadline while another
  // pipe had every instance taken (and a probe waiting on it).  The probe
  // opens first now, so an absent pipe answers at once even then.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString busy_path = SocketPath("busy3.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(busy_path);
  ASSERT_TRUE(fill->bound());
  ASSERT_TRUE(QueueFilledWithEagain(*fill));

  // A probe of the busy pipe sits in its wait for the whole deadline, on
  // its own thread, while the absent pipe is probed.
  std::unique_ptr<DaemonAdapter> busy(MakeAdapter(busy_path));
  DaemonHealth busy_health = DaemonHealth::kNotConfigured;
  std::thread busy_thread([&]() {
    EXPECT_EQ(DaemonStartupStatus::kOk, busy->StartupCheck());
    busy_health = busy->health();
  });
  // Long enough for the busy probe to be inside its wait, far short of the
  // deadline it is paying.
  Sleep(200);

  std::unique_ptr<DaemonAdapter> absent(MakeAdapter(SocketPath("gone3.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, absent->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, absent->health());
  // "At once" is asserted by outcome, not by a wall-clock bound, which a
  // loaded host overruns (issues #208, #318): the not-exists line below
  // can only come from the absent pipe's open failing outright, while a
  // probe that sat out the deadline (#1050) announces the deadline text
  // instead, so the finds separate the two shapes however long the host
  // took.

  busy_thread.join();
  EXPECT_EQ(DaemonHealth::kUnavailable, busy_health);
  EXPECT_NE(GoogleString::npos, Messages().find(kNotExistsStartFragment))
      << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find("did not accept a connection"))
      << Messages();
  EXPECT_EQ(2, handler_.MessagesOfType(kError)) << Messages();
}
#endif  // _WIN32

TEST_F(DaemonAdapterTest, AProbeAfterTheLatchExpiryIsARealProbeAgain) {
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("expire.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }
  DaemonAdapter::SetSocketVerdictLatchMsForTesting(100);

  std::unique_ptr<DaemonAdapter> first(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, first->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, first->health());

#ifdef _WIN32
  Sleep(150);
#else
  usleep(150 * 1000);
#endif

  std::unique_ptr<DaemonAdapter> second(MakeAdapter(socket_path));
  const std::chrono::steady_clock::time_point start =
      std::chrono::steady_clock::now();
  EXPECT_EQ(DaemonStartupStatus::kOk, second->StartupCheck());
  const int64_t elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start)
          .count();
  EXPECT_EQ(DaemonHealth::kUnavailable, second->health());
  EXPECT_GE(elapsed_ms, 1900) << elapsed_ms;
}

TEST_F(DaemonAdapterTest, ALatchedPathThatRecoversAnswersAfterExpiry) {
  // The latch must not outlive a recovery: after the interval a probe is a
  // real probe again, and a listener that now accepts answers reachable.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("recover.sock");
  DaemonAdapter::SetSocketVerdictLatchMsForTesting(100);
  {
    std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
    ASSERT_TRUE(fill->bound());
    if (!QueueFilledWithEagain(*fill)) {
      GTEST_SKIP() << "this kernel answers a full queue with "
                   << fill->fill_errno();
    }
    std::unique_ptr<DaemonAdapter> blocked(MakeAdapter(socket_path));
    EXPECT_EQ(DaemonStartupStatus::kOk, blocked->StartupCheck());
    EXPECT_EQ(DaemonHealth::kUnavailable, blocked->health());
  }  // The guard drops: the parked clients and the listener close, and the
  // queue and the path are free.
  ListeningSocket accepting(socket_path);
  ASSERT_TRUE(accepting.bound());

#ifdef _WIN32
  Sleep(150);
#else
  usleep(150 * 1000);
#endif

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  // The ready verdict alone is the assertion (issues #241, #318): the
  // probe is the only path to kReady, so it connected after the expiry,
  // and how long the host took to run it is not the property.
}

TEST_F(DaemonAdapterTest, TwoThreadsProbingOnePathCannotRaceTheLatch) {
  // Two threads may both pay the deadline once for one path; the latch must
  // not race them. Afterwards the path is latched once: a third probe
  // reuses the latched verdict without probing again, and the whole
  // exchange announced exactly one line.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("race.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }

  // The case tests "inside the latch", not expiry, so the latch is
  // lengthened: a host stall over the default 10 s between the racing
  // pair and the third probe would expire it and read like a latch bug.
  // Expiry stays covered by the 100 ms cases above.
  DaemonAdapter::SetSocketVerdictLatchMsForTesting(600000);

  std::unique_ptr<DaemonAdapter> first(MakeAdapter(socket_path));
  std::unique_ptr<DaemonAdapter> second(MakeAdapter(socket_path));
  DaemonHealth first_health = DaemonHealth::kNotConfigured;
  DaemonHealth second_health = DaemonHealth::kNotConfigured;
  std::thread first_thread([&]() {
    EXPECT_EQ(DaemonStartupStatus::kOk, first->StartupCheck());
    first_health = first->health();
  });
  std::thread second_thread([&]() {
    EXPECT_EQ(DaemonStartupStatus::kOk, second->StartupCheck());
    second_health = second->health();
  });
  first_thread.join();
  second_thread.join();
  EXPECT_EQ(DaemonHealth::kUnavailable, first_health);
  EXPECT_EQ(DaemonHealth::kUnavailable, second_health);

  // The guard drops, so the path no longer exists: the latch, set once by
  // the racing pair, must serve the third probe the busy verdict without
  // probing again.  A probe that slipped past the latch would answer with
  // the absent-socket text, a second and different line, so the outcome
  // separates the two however loaded the host is.
  fill.reset();
  std::unique_ptr<DaemonAdapter> third(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, third->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, third->health());
  EXPECT_NE(GoogleString::npos, Messages().find("did not accept a connection"))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find(kNotExistsStartFragment))
      << Messages();
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
}

// --- the serving recheck (#104) ---------------------------------------------
//
// One verdict is not final for the process's life: the daemon was not
// running when the check ran.  ServingHealth() looks for it again, on the
// serving thread, at most once per retry interval per adapter, and only
// ever turns kUnavailable into kReady.  Every other verdict, the split
// above all, stays exactly as final as it was.

TEST_F(DaemonAdapterTest,
       AStoppedDaemonIsPickedUpOnceTheRetryIntervalHasPassed) {
  // The case the issue describes: the worker started while the optimizer was
  // stopped, and the optimizer came up later.
  const GoogleString socket_path = SocketPath("later.sock");
  DaemonCreatedItsVolume(kDaemonSize);
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kStartDaemonFragment))
      << Messages();

  // The optimizer starts.  Inside the retry interval nothing probes, even
  // though the socket now answers.
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
  EXPECT_EQ(0, handler_.MessagesOfType(kInfo)) << Messages();

  // One interval later the recheck reattaches: the verdict flips once, one
  // info line announces it, and the startup error stays the only error.
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find("answers again")) << Messages();
  // The recheck itself opened nothing (the fake counted the startup probe's
  // one open); the volume handle is RecordCache()'s to open, and it opens.
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(1, last_abi_->opens);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(2, last_abi_->opens);
  // A ready verdict is answered from the verdict: no second probe, no
  // second line.
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
}

TEST_F(DaemonAdapterTest, TheRecoveryRetryNeverProbesALatchedPathAgain) {
  // The recheck must not take the deadline a second time for a path the
  // startup probe just paid for: the probe latch holds, and a retry that
  // lands inside it answers from the latch at once and silently.  The
  // injected clock is past the retry interval while real time is still
  // inside the latch, so a recheck that ignored the latch would reattach
  // here.  The shapes are separated by outcome, not by a wall-clock
  // bound, which a loaded host overruns (issues #208, #241, #318): the
  // fill guard is dropped for an accepting listener before the recheck,
  // and an unlatched recheck would connect, flip to kReady and announce
  // "answers again", while the latched answer stays kUnavailable and
  // silent.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("latched-retry.sock");
  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }
  // The latch is lengthened so a multi-second host stall between the
  // startup probe and the recheck cannot expire it and masquerade as a
  // recheck that probed; expiry itself stays covered by the 100 ms cases
  // above.
  DaemonAdapter::SetSocketVerdictLatchMsForTesting(600000);

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_EQ(1, handler_.MessagesOfType(kError));

  // The guard drops and an accepting listener takes the path: the volume
  // is there, the listener answers, and a real recheck would reattach.
  fill.reset();
  ListeningSocket accepting(socket_path);
  ASSERT_TRUE(accepting.bound());

  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  // The latched answer is silent: no new line of either level.
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
  EXPECT_EQ(0, handler_.MessagesOfType(kInfo)) << Messages();
}

TEST_F(DaemonAdapterTest,
       AServingRecheckOfABackloggedListenerCostsTheShortDeadline) {
  // The optimizer was down at start, and now its socket exists but accepts
  // nothing.  The recheck runs on a request thread, so it spends the short
  // deadline, not the two seconds a start-up probe may spend, and it does
  // not latch that miss for the start-up probes.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("recheck-short.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());

  std::unique_ptr<BacklogFillGuard> fill = FillBackloggedQueue(socket_path);
  ASSERT_TRUE(fill->bound());
  if (!QueueFilledWithEagain(*fill)) {
    GTEST_SKIP() << "this kernel answers a full queue with "
                 << fill->fill_errno();
  }

  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  const std::chrono::steady_clock::time_point start =
      std::chrono::steady_clock::now();
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  const int64_t elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start)
          .count();
  // Far under the 2000 ms deadline, with a full second of headroom for a
  // loaded host (issues #208, #241).
  EXPECT_LT(elapsed_ms, 1000) << elapsed_ms;

  // The short miss was not latched: a start-up probe of the same path still
  // pays the full deadline (the lower bound is the load-immune half).
  std::unique_ptr<DaemonAdapter> second(MakeAdapter(socket_path));
  const std::chrono::steady_clock::time_point second_start =
      std::chrono::steady_clock::now();
  EXPECT_EQ(DaemonStartupStatus::kOk, second->StartupCheck());
  const int64_t second_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - second_start)
          .count();
  EXPECT_GE(second_ms, 1900) << second_ms;
}

TEST_F(DaemonAdapterTest, AVolumeOfAnotherSizeIsNotOpenedAndLookedAtAgain) {
  // The size the daemon publishes and the file on disk do not match, as after
  // a change of the cache size that the daemon has not finished.  The server
  // starts, nothing is opened or created, and in-place optimization comes on
  // by itself once the daemon has its volume.
  DaemonCreatedItsVolume(64ULL << 20);
  const GoogleString old_file =
      FakeDaemonAbi::VolumeFileFor(volume_, 64ULL << 20);
  FILE* f = fopen(old_file.c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  ASSERT_NE(EOF, fputs("the worker's volume, with content", f));
  fclose(f);
  const std::vector<GoogleString> before = DaemonAdapter::VolumeFiles(volume_);
  struct stat stat_before;
  ASSERT_EQ(0, stat(old_file.c_str(), &stat_before));
  const GoogleString socket_path = SocketPath("othersize.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(adapter->unavailable_is_retryable());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos,
            Messages().find("no volume of the size the worker publishes"))
      << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find("again every 30 seconds"))
      << Messages();

  // Still no file of that size when the server looks again, for longer than
  // any other error would be tried.
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(0, CountSubstring(Messages(), "in-place optimization is on"));
  for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts + 3; ++i) {
    EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(1, CountSubstring(Messages(), "tries again every 60 seconds"));
  EXPECT_EQ(before, DaemonAdapter::VolumeFiles(volume_));
  struct stat stat_after;
  ASSERT_EQ(0, stat(old_file.c_str(), &stat_after));
  EXPECT_EQ(stat_before.st_size, stat_after.st_size);
  EXPECT_EQ(stat_before.st_ino, stat_after.st_ino);

  DaemonCreatedItsVolume(kDaemonSize);
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AResizeDuringTheStartUpCheckIsHarmless) {
  // The daemon publishes its new size first and creates the new file after
  // that.  This start sees only the old file, and the new one appears during
  // the attach.  The new file is the daemon's, whichever user owns it: it is
  // used and never removed.  (Only root can give it to another user.)
  std::vector<bool> owners = {false};
#ifndef _WIN32
  if (geteuid() == 0) owners.push_back(true);
#endif
  int round = 0;
  for (const bool other_user : owners) {
    SCOPED_TRACE(other_user);
    DaemonCreatedItsVolume(64ULL << 20);
    const GoogleString created =
        FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize);
    remove(created.c_str());
    fake_before_open_ = [&]() {
      DaemonCreatedItsVolume(kDaemonSize);
#ifndef _WIN32
      if (other_user) {
        EXPECT_EQ(0, chown(created.c_str(), 1, 1));
      }
#endif
    };
    const GoogleString socket_path =
        SocketPath(StrCat("resize", IntegerToString(round++), ".sock"));
    ListeningSocket listener(socket_path);
    ASSERT_TRUE(listener.bound());
    std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
    EXPECT_EQ(DaemonHealth::kReady, adapter->health());
    EXPECT_EQ(0, handler_.MessagesOfType(kError)) << Messages();
    EXPECT_TRUE(adapter->RecordCache() != nullptr);
    EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
  }
}

TEST_F(DaemonAdapterTest, ValuesThatChangeDuringTheStartUpCheckAreReadAgain) {
  // The daemon restarts with another size while this start attaches to the
  // volume of the earlier one.
  const uint64_t kResized = 64ULL << 20;
  DaemonCreatedItsVolume(kDaemonSize);
  fake_after_open_ = [&](const GoogleString&) {
    last_abi_->republished_size = kResized;
    DaemonCreatedItsVolume(kResized);
  };
  const GoogleString socket_path = SocketPath("changed.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(adapter->unavailable_is_retryable());
  EXPECT_EQ(last_abi_->opens, last_abi_->closes);
  last_abi_->after_open = nullptr;
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kResized, last_abi_->observed_volume_size);
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AVolumeWithoutItsModeYetIsTriedAgain) {
  // For a moment after the daemon has created the file, other users have
  // access to it, and the library refuses it.
  fake_open_error_ = kPsErrIo;
  last_error_message_ = "the volume has mode 0644, other users can access it";
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("mode.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(adapter->unavailable_is_retryable());
  EXPECT_EQ(1, CountSubstring(Messages(), "has mode 0644")) << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find("again every 30 seconds"));

  // While serving, the ordinary schedule applies.
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
  EXPECT_EQ(1, CountSubstring(Messages(), "(attempt 1 of 12)")) << Messages();
  EXPECT_EQ(2, CountSubstring(Messages(), "has mode 0644")) << Messages();
  last_abi_->open_error = kPsOk;
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
}

TEST_F(DaemonAdapterTest, ADamagedVolumeIsTriedAgain) {
  // The daemon repairs its own volume when it restarts, however long that
  // takes.
  fake_open_error_ = kPsErrCorrupted;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("damaged.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(adapter->unavailable_is_retryable());
  EXPECT_NE(GoogleString::npos, Messages().find("restart the optimizer worker"))
      << Messages();
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts + 3; ++i) {
    EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(1, CountSubstring(Messages(), "tries again every 60 seconds"));
  last_abi_->open_error = kPsOk;
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
}

TEST_F(DaemonAdapterTest, AnUnpublishedVolumeIsPickedUpWhenTheDaemonCreatesIt) {
  // The other recoverable start: the daemon had never run when the check
  // ran, so it published no size and made no volume.  Once it has done
  // both, the next recheck reattaches -- the module never creates the
  // volume itself.
  published_size_ = 0;
  const GoogleString socket_path = SocketPath("novol-retry.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty());

  // The daemon runs for the first time: it publishes a size, creates its
  // volume, and answers.
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->republished_size = kDaemonSize;
  DaemonCreatedItsVolume(kDaemonSize);
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
}

TEST_F(DaemonAdapterTest, AnAbsentVolumeIsPickedUpWhenTheDaemonCreatesIt) {
  // The other recoverable start beside the one above: the daemon HAS
  // published its size but has not created its volume file yet when the
  // check runs.  Once the file is there and the socket answers, the next
  // recheck reattaches -- the module never creates the volume itself.
  const GoogleString socket_path = SocketPath("absent-volume.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty());
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_EQ(0, last_abi_->opens);

  DaemonCreatedItsVolume(kDaemonSize);
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(0, last_abi_->opens) << "the recheck opened nothing";
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
  // The recovery is real: the checked open attaches to the file the daemon
  // made, creating nothing.
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(1, last_abi_->opens);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AFailedRetryWaitsAnotherIntervalBeforeProbingAgain) {
  // A retry that finds the daemon still down has re-armed the interval: the
  // next probe is a full interval later, not at once.  This pins the
  // compare-and-swap that advances the due time on the failure path -- the
  // "at most one probe per interval" property while recovering.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("still-down.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());

  // The first retry probes and fails: the daemon is still down.
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());

  // The daemon comes up at once; the failed retry's re-arm holds the next
  // probe back until another full interval has passed.
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs - 1;
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  now_ms_ += 1;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
}

TEST_F(DaemonAdapterTest, OnlyDaemonNotRunningVerdictsAreRetried) {
  // The design's test 4: every start-up verdict except the three
  // "not running" ones is final for the process's life, and the recheck
  // must leave each of them alone even when the socket answers and a size
  // is published: these are the exits a later edit might wrongly mark
  // retryable.  The open failure is the
  // load-bearing one: its recheck gates would all pass, so only
  // unavailable_is_retryable_ keeps the verdict down.
  const std::vector<std::pair<const char*, std::function<void()>>> faults = {
      {"the client library is absent", [this] { library_available_ = false; }},
      {"the optimizer package publishes no size",
       [this] { publishes_size_ = false; }},
      {"the worker publishes another cache directory generation",
       [this] {
         published_generation_ = DaemonAdapter::kCacheDirGeneration + 1;
       }},
      {"the worker's volume cannot be opened",
       [this] { fake_open_error_ = kPsErrNoSpace; }},
  };
  for (const auto& fault : faults) {
    SCOPED_TRACE(fault.first);
    // Restore the fixture's defaults, then stage this fault.  last_abi_ is
    // reset with them: the library-absent case loads no fake, and a stale
    // pointer from the previous iteration would count the wrong one.
    library_available_ = true;
    publishes_size_ = true;
    published_generation_ = DaemonAdapter::kCacheDirGeneration;
    fake_open_error_ = kPsOk;
    last_abi_ = nullptr;
    fault.second();
    DaemonCreatedItsVolume(kDaemonSize);
    const GoogleString socket_path = SocketPath("final-verdict.sock");
    std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
    ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
    const int opens = last_abi_ != nullptr ? last_abi_->opens.load() : 0;

    // Everything the recheck asks for now answers, and the interval is far
    // behind: a verdict wrongly marked retryable would flip here.
    ListeningSocket listener(socket_path);
    ASSERT_TRUE(listener.bound());
    now_ms_ += 10 * DaemonAdapter::kUnavailableRetryIntervalMs;
    EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
    EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
    if (last_abi_ != nullptr) {
      EXPECT_EQ(opens, last_abi_->opens) << "the recheck opened nothing";
    }
  }
}

TEST_F(DaemonAdapterTest, TwoThreadsRecheckingAfterTheIntervalMakeOneProbe) {
  // The concurrency property, without sleeps: once the interval has passed,
  // however many request threads reach ServingHealth() together, exactly
  // one of them probes -- the compare-and-swap claim is the same idiom the
  // generation check uses.  Two threads start behind a barrier and the fake
  // counts generation reads, one per probe: the start-up check's reads plus
  // exactly one more.  This also puts the recheck's concurrent path under
  // the sanitizer lanes, which nothing else exercises.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("one-probe.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  const int start_reads = last_abi_->generation_reads.load();

  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;

  std::atomic<int> arrived(0);
  std::atomic<bool> go(false);
  std::vector<std::thread> threads;
  for (int i = 0; i < 2; ++i) {
    threads.emplace_back([&adapter, &arrived, &go]() {
      ++arrived;
      while (!go.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      adapter->ServingHealth();
    });
  }
  while (arrived.load(std::memory_order_acquire) < 2) {
    std::this_thread::yield();
  }
  go.store(true, std::memory_order_release);
  for (std::thread& thread : threads) {
    thread.join();
  }

  EXPECT_EQ(start_reads + 1, last_abi_->generation_reads.load())
      << "two threads behind a barrier made more than one probe";
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
}

TEST_F(DaemonAdapterTest, ARecheckThatFlipsReadyIsFollowedByAnOpen) {
  // The whole recheck path in one case: the server starts with the daemon
  // down -- its volume is on disk and its size is published, but nothing
  // answers on the socket -- so the start-up verdict is the retryable one.
  // The daemon then starts; the next recheck flips the verdict, and the open
  // that follows attaches to the volume that was there all along.  Nothing
  // opens at the recheck itself: the open belongs to the record arm.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("recheck-then-open.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  const int startup_opens = last_abi_->opens;

  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(startup_opens, last_abi_->opens) << "the recheck opened nothing";

  // The attach the flipped verdict promises: exactly one checked open, and
  // nothing created -- the volume was the daemon's own.
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(startup_opens + 1, last_abi_->opens);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
}

TEST_F(DaemonAdapterTest, ServingRecheckDueOnlyWhenTheRetryIntervalHasPassed) {
  // The cheap question a request path asks before posting a recheck: a
  // verdict that is final for the process answers no whatever the clock
  // says, and the one retryable verdict answers no until the interval has
  // passed -- and no again right after a probe, whichever way it went.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("recheck-due.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_FALSE(adapter->ServingRecheckDue());

  // One millisecond before the due time it is still no; at it, yes.
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs - 1;
  EXPECT_FALSE(adapter->ServingRecheckDue());
  now_ms_ += 1;
  EXPECT_TRUE(adapter->ServingRecheckDue());

  // A probe that fails re-arms the interval, so no until it passes again.
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  EXPECT_FALSE(adapter->ServingRecheckDue());
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs - 1;
  EXPECT_FALSE(adapter->ServingRecheckDue());
  now_ms_ += 1;
  EXPECT_TRUE(adapter->ServingRecheckDue());

  // A probe that succeeds flips the verdict, and a ready verdict answers no.
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_FALSE(adapter->ServingRecheckDue());

  // Every final verdict answers no however far the clock runs: an unready
  // verdict that is not retried, and the unconfigured adapter.
  library_available_ = false;
  std::unique_ptr<DaemonAdapter> absent(
      MakeAdapter(SocketPath("recheck-due-final.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, absent->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, absent->health());
  ASSERT_FALSE(absent->unavailable_is_retryable());
  now_ms_ += 10 * DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_FALSE(absent->ServingRecheckDue());
  DaemonAdapter unconfigured("", "", &handler_);
  EXPECT_EQ(DaemonStartupStatus::kOk, unconfigured.StartupCheck());
  EXPECT_FALSE(unconfigured.ServingRecheckDue());
}

// --- permission denied vs absent (H2/H3) -----------------------------------
//
// After the daemon's privilege drop its cache directory, socket and shared
// config are group-rw (pagespeed:pagespeed), which makes "the web-server user
// is not in the `pagespeed` group" the most likely field failure -- and
// EACCES must not read as "the daemon is not there".  The chmod cases need a
// process the permission bits actually bind, so they skip under root (CI
// containers run as root, and mode 0000 is still readable there).

TEST_F(DaemonAdapterTest, VolumeDirAccessDistinguishesAbsentFromDenied) {
  EXPECT_EQ(
      DaemonAdapter::DirAccess::kAbsent,
      DaemonAdapter::VolumeDirAccess(StrCat(dir_, "/no-such-parent/volume")));
  EXPECT_EQ(DaemonAdapter::DirAccess::kReadable,
            DaemonAdapter::VolumeDirAccess(volume_));
#ifdef _WIN32
  // A deny ACE for listing on the current user stands in for mode 0000 --
  // WHEN IT BINDS.  It does not under an elevated token (whose backup and
  // restore privileges bypass read denials), which is this platform's
  // analogue of running as root; the case therefore asks the adapter
  // whether the deny bound before asserting it, and skips with the reason
  // when it did not.  The fixture restores the DACL when it goes away.
  DeniedDirectory denied(dir_);
  ASSERT_TRUE(denied.denied());
  DWORD unexpected = 0;
  if (!DirectoryListingIsRefused(dir_, &unexpected)) {
    if (unexpected != 0) {
      FAIL() << "listing the fixture directory failed with unexpected code "
             << unexpected;
    }
    GTEST_SKIP() << "a deny ACE does not bind an elevated process";
  }
  EXPECT_EQ(DaemonAdapter::DirAccess::kDenied,
            DaemonAdapter::VolumeDirAccess(volume_));
#else
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  ASSERT_EQ(0, chmod(dir_.c_str(), 0000));
  EXPECT_EQ(DaemonAdapter::DirAccess::kDenied,
            DaemonAdapter::VolumeDirAccess(volume_));
  EXPECT_EQ(0, chmod(dir_.c_str(), 0700));
#endif
}

TEST_F(DaemonAdapterTest, AnUnlistableCacheDirectoryNamesTheGroup) {
#ifdef _WIN32
  DaemonCreatedItsVolume(kDaemonSize);
  std::unique_ptr<DaemonAdapter> adapter(
      MakeAdapter(SocketPath("denied.sock")));
  // The degrade under test happens before the reachability probe (the probe
  // runs last in the startup check), so no listener is needed for it.
  DeniedDirectory denied(dir_);
  ASSERT_TRUE(denied.denied());
  DWORD unexpected = 0;
  if (!DirectoryListingIsRefused(dir_, &unexpected)) {
    if (unexpected != 0) {
      FAIL() << "listing the fixture directory failed with unexpected code "
             << unexpected;
    }
    GTEST_SKIP() << "a deny ACE does not bind an elevated process";
  }
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kHintFragment)) << Messages();
  // And the volume scan must not have misread the refused listing as "no
  // volume yet" -- the absent message would have sent the operator to start
  // the daemon.
  EXPECT_EQ(GoogleString::npos, Messages().find("start the worker first"))
      << Messages();
#else
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("denied.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  ASSERT_EQ(0, chmod(dir_.c_str(), 0000));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(0, chmod(dir_.c_str(), 0700));
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kHintFragment)) << Messages();
  // And the volume scan must not have misread EACCES as "no volume yet" --
  // the absent message would have sent the operator to start the daemon.
  EXPECT_EQ(GoogleString::npos, Messages().find("start the worker first"))
      << Messages();
#endif
}

TEST_F(DaemonAdapterTest, AnUnreadableSharedConfigNamesTheGroup) {
  // Same distinction one state earlier: the shared config cannot be read, so
  // the size is unknown -- but the cause is permissions, not a daemon that
  // has never run.
  published_size_ = 0;
#ifdef _WIN32
  std::unique_ptr<DaemonAdapter> adapter(
      MakeAdapter(SocketPath("cfgdenied.sock")));
  // The degrade under test happens before the reachability probe (the probe
  // runs last in the startup check), so no listener is needed for it.
  DeniedDirectory denied(dir_);
  ASSERT_TRUE(denied.denied());
  DWORD unexpected = 0;
  if (!DirectoryListingIsRefused(dir_, &unexpected)) {
    if (unexpected != 0) {
      FAIL() << "listing the fixture directory failed with unexpected code "
             << unexpected;
    }
    GTEST_SKIP() << "a deny ACE does not bind an elevated process";
  }
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kHintFragment)) << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("may not be running yet"))
      << Messages();
#else
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  const GoogleString socket_path = SocketPath("cfgdenied.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  ASSERT_EQ(0, chmod(dir_.c_str(), 0000));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(0, chmod(dir_.c_str(), 0700));
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kHintFragment)) << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("may not be running yet"))
      << Messages();
#endif
}

#ifdef _WIN32
static_assert(kPipeClientDesiredAccess ==
                  (FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE),
              "the probe requests read, write and synchronize only");
static_assert((kPipeClientDesiredAccess & FILE_CREATE_PIPE_INSTANCE) == 0,
              "the probe never asks for the pipe instance right");

// The worker grants other accounts exactly 0x12019b on its pipes.  A pipe
// whose only entry grants the current user that mask is reached by this
// process the way a foreign account is: GENERIC_WRITE asks for the pipe
// instance right the mask withholds, the probe's mask does not.
TEST_F(DaemonAdapterTest, TheProbeOpensAPipeThatGrantsOnlyTheClientMask) {
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("pgrant.pipe");
  DeniedPipe pipe(socket_path, L"(A;;0x12019b;;;");
  ASSERT_TRUE(pipe.created());
  std::wstring wide;
  ASSERT_TRUE(Utf8ToWidePath(FullPipeName(socket_path), &wide));

  HANDLE generic = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                               nullptr, OPEN_EXISTING, 0, nullptr);
  if (generic != INVALID_HANDLE_VALUE) {
    CloseHandle(generic);
    GTEST_SKIP() << "the pipe's DACL does not bind this process";
  }
  ASSERT_EQ(static_cast<DWORD>(ERROR_ACCESS_DENIED), GetLastError());

  // The probe opens with kPipeClientDesiredAccess and must get through.  (One
  // open only: the pipe has one instance, which a second open would find
  // taken.)
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health()) << Messages();
}
#endif  // _WIN32

TEST_F(DaemonAdapterTest, APermissionDeniedSocketNamesTheGroup) {
#ifdef _WIN32
  // A pipe whose DACL denies the current user: the connect meets access
  // denied and the line says the daemon refused this identity -- WHEN the
  // denial binds this process (see DeniedPipe for the elevation caveat).  When the pipe's
  // answer is success the deny does not bind this token and the case skips;
  // any answer that is neither success nor access denied fails the case
  // with its code.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("pdenied.pipe");
  DeniedPipe denied(socket_path);
  ASSERT_TRUE(denied.created());
  if (!denied.access_is_denied_for_this_process()) {
    ASSERT_EQ(0u, denied.observed_error())
        << "opening the deny-DACL pipe failed with an unexpected code";
    GTEST_SKIP() << "the pipe's deny DACL does not bind this process";
  }

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kPipeAccessFragment))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find(kStartDaemonFragment))
      << Messages();
#else
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString subdir = StrCat(dir_, "/sub");
  ASSERT_EQ(0, mkdir(subdir.c_str(), 0700));
  const GoogleString socket_path = StrCat(subdir, "/daemon.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  ASSERT_EQ(0, chmod(subdir.c_str(), 0000));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(0, chmod(subdir.c_str(), 0700));
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find(kHintFragment)) << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("start the optimizer worker"))
      << Messages();
  // The listener's destructor unlinks the socket at scope exit, after this --
  // so remove it explicitly, or the rmdir below fails on a non-empty dir.
  EXPECT_EQ(0, unlink(socket_path.c_str()));
  EXPECT_EQ(0, rmdir(subdir.c_str()));
#endif
}

// --- the cache-directory generation handshake ------------------------------
//
// Since the privilege drop the daemon's cache lives in a versioned cold-start
// directory (vN) and the daemon publishes N in its shared config as
// cache_dir_generation.  A skew is a loud handshake failure; an absent field
// is the legacy layout, tolerated and announced once.

TEST_F(DaemonAdapterTest, TheCompiledGenerationIsFour) {
  EXPECT_EQ(4u, DaemonAdapter::kCacheDirGeneration);
}

TEST_F(DaemonAdapterTest, AGenerationMismatchIsALoudHandshakeFailure) {
  // A v1 daemon vs a v4 module: the two layouts share nothing, so the
  // substrate goes down loudly -- and the volume is NEVER opened at the
  // other generation's geometry.
  published_generation_ = 1;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("skew.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find("cache_dir_generation"))
      << Messages();
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, APreH1DaemonIsToleratedWithOneLoudLine) {
  // No generation reader at all (the rc-era daemon): the legacy layout, kept
  // working with the configured paths as-is, announced once per process.
  publishes_generation_ = false;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("legacy.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find("legacy")) << Messages();
  // And it really did keep working: attached to the daemon's volume at the
  // daemon's size, with no second file authored.
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AGenerationOfZeroIsUnknownNotAMismatch) {
  // The reader exists but the field is absent from the shared config: the
  // same tolerance as a pre-H1 daemon, and definitely not read as
  // "generation 0" refusing against a build for generation 4.
  published_generation_ = 0;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("genzero.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_NE(GoogleString::npos, Messages().find("legacy")) << Messages();
}

TEST_F(DaemonAdapterTest, ALowerGenerationIsLookedAtAgain) {
  // The optimizer package is upgraded, its worker has not restarted yet.
  published_generation_ = DaemonAdapter::kCacheDirGeneration - 1;
  const GoogleString socket_path = SocketPath("upgrade.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);

  DaemonCreatedItsVolume(kDaemonSize);
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  last_abi_->published_generation = DaemonAdapter::kCacheDirGeneration;
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(0, last_abi_->opens);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
}

TEST_F(DaemonAdapterTest, ALowerGenerationIsFinalForAnOlderLibrary) {
  // The library stays loaded, and would open a volume of the old format.
  published_generation_ = DaemonAdapter::kCacheDirGeneration - 1;
  has_attach_ = false;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("oldlib.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->published_generation = DaemonAdapter::kCacheDirGeneration;
  now_ms_ += 10 * DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  EXPECT_EQ(0, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, ALibraryThatCannotAttachOpensNothing) {
  // No generation is published, so the generation check does not stop it.
  publishes_generation_ = false;
  has_attach_ = false;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("nolimit.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_NE(GoogleString::npos, Messages().find("older than this module"))
      << Messages();
  now_ms_ += 10 * DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, ADirectoryTheDaemonLeftNamesTheNewPath) {
  // The daemon marks an older directory with its own generation and no size.
  published_size_ = 0;
  const GoogleString dir = dir_;
  const GoogleString configured = volume_;
  const struct {
    const char* path;
    const char* replacement;  // nullptr: not an older directory
  } cases[] = {
      {"/v3/cache", "/v4/cache"},
      {"/v1//cache.vol", "/v4//cache.vol"},
      {"/v4/cache", nullptr},
      {"/v5/cache", nullptr},
      {"/v0/cache", nullptr},
      {"/v03/cache", nullptr},
      {"/v/cache", nullptr},
      {"/v3x/cache", nullptr},
      {"/v3/sub/cache", nullptr},
      {"/cache", nullptr},
  };
  int moved = 0;
  for (const auto& c : cases) {
    SCOPED_TRACE(c.path);
    volume_ = StrCat(dir, c.path);
    std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("m.sock")));
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
    EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
    ASSERT_TRUE(last_abi_ != nullptr);
    EXPECT_EQ(0, last_abi_->opens);
    EXPECT_EQ(c.replacement == nullptr, adapter->unavailable_is_retryable());
    if (c.replacement != nullptr) {
      ++moved;
      EXPECT_NE(GoogleString::npos,
                Messages().find(StrCat("Set DaemonVolumePath to ", dir,
                                       c.replacement, " and restart")))
          << Messages();
    }
  }
  EXPECT_EQ(moved, CountSubstring(Messages(), "has moved"));
  volume_ = configured;
}

TEST_F(DaemonAdapterTest, AnUpgradeWhileServingNamesTheNewPathOnce) {
  published_generation_ = DaemonAdapter::kCacheDirGeneration - 1;
  published_size_ = 0;
  const GoogleString configured = volume_;
  volume_ = StrCat(dir_, "/v3/cache");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(SocketPath("u.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, CountSubstring(Messages(), "has moved"));
  last_abi_->published_generation = DaemonAdapter::kCacheDirGeneration;
  for (int i = 0; i < 3; ++i) {
    now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
    EXPECT_EQ(DaemonHealth::kUnavailable, adapter->ServingHealth());
  }
  EXPECT_EQ(1, CountSubstring(Messages(), "has moved")) << Messages();
  volume_ = configured;
}

TEST_F(DaemonAdapterTest, EveryOpenHasAWaitLimit) {
  const GoogleString socket_path = SocketPath("limit.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> serving(ReadyAdapter(socket_path));
  EXPECT_EQ(DaemonAdapter::kVolumeOpenStartupWaitMs,
            last_abi_->observed_wait_limit_ms);
  EXPECT_TRUE(serving->RecordCacheForRequest() != nullptr);
  EXPECT_EQ(DaemonAdapter::kVolumeOpenServingWaitMs,
            last_abi_->observed_wait_limit_ms);

  std::unique_ptr<DaemonAdapter> worker(ReadyAdapter(socket_path));
  last_abi_->observed_wait_limit_ms = 0;
  EXPECT_TRUE(worker->RecordCacheAtWorkerStart() != nullptr);
  EXPECT_EQ(DaemonAdapter::kVolumeOpenStartupWaitMs,
            last_abi_->observed_wait_limit_ms);
}

TEST_F(DaemonAdapterTest, ABusyVolumeIsTriedAgain) {
  // The worker is still creating a large volume, at the start of the server
  // and at the first request.
  fake_open_error_ = kPsErrBusy;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("busy.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());

  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(1, last_abi_->opens);
  // More often than another error would be tried.
  const int rounds = DaemonAdapter::kRecordCacheMaxAttempts + 3;
  for (int i = 1; i <= rounds; ++i) {
    SCOPED_TRACE(i);
    EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
    EXPECT_EQ(1 + i, last_abi_->opens);
    // Not again before the pause is over.
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs - 1;
    EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
    EXPECT_EQ(1 + i, last_abi_->opens);
    ++now_ms_;
  }
  EXPECT_EQ(1, CountSubstring(Messages(), "tries again every 60 seconds"));
  EXPECT_EQ(0, CountSubstring(Messages(), "(attempt "));

  // Another error starts the ordinary schedule at its first attempt.
  last_abi_->open_error = kPsErrNoSpace;
  EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
  EXPECT_EQ(1, CountSubstring(Messages(), "(attempt 1 of 12)")) << Messages();
  last_abi_->open_error = kPsOk;
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
}

// --- the start-up refusal, repeated once the message history exists -------
//
// A web server resolves the verdict in its parent process, before the shared
// message buffer is attached, so the line StartupCheck logs never reaches the
// admin console's message history.  Each serving child repeats a refusal
// once, as a warning, with the same text.

TEST_F(DaemonAdapterTest, ARefusalIsRepeatedOnceAsAWarningWithTheSameText) {
  published_generation_ = 1;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("skew-again.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_EQ(0, handler_.MessagesOfType(kWarning));

  adapter->ReannounceStartupRefusal();
  adapter->ReannounceStartupRefusal();
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning)) << Messages();
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
  // The same text both times, so the console folds them into one template.
  const GoogleString dump = Messages();
  const GoogleString refusal =
      "in-place optimization is OFF: the optimizer worker publishes cache "
      "directory generation 1 (cache_dir_generation)";
  const size_t first = dump.find(refusal);
  ASSERT_NE(GoogleString::npos, first) << dump;
  EXPECT_NE(GoogleString::npos, dump.find(refusal, first + 1)) << dump;
}

TEST_F(DaemonAdapterTest, ARepeatedRefusalIsOneLinePerProcessAcrossServers) {
  // Three virtual hosts refused for the same reason: one repeat, not three.
  published_generation_ = 1;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("skew-hosts.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  for (int i = 0; i < 3; ++i) {
    std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
    adapter->ReannounceStartupRefusal();
  }
  EXPECT_EQ(1, handler_.MessagesOfType(kError)) << Messages();
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning)) << Messages();
}

TEST_F(DaemonAdapterTest, AHealthyOrUnconfiguredStartRepeatsNothing) {
  // Healthy, with the one legacy-layout note: that note is not a refusal.
  publishes_generation_ = false;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("legacy-again.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kReady, adapter->health());
  adapter->ReannounceStartupRefusal();
  EXPECT_EQ(1, handler_.TotalMessages()) << Messages();

  DaemonAdapter unconfigured("", "", &handler_);
  EXPECT_EQ(DaemonStartupStatus::kOk, unconfigured.StartupCheck());
  unconfigured.ReannounceStartupRefusal();
  EXPECT_EQ(1, handler_.TotalMessages()) << Messages();
}

// --- the size is not known ⇒ degrade, and NEVER open ------------------------

TEST_F(DaemonAdapterTest, AnOlderDaemonThatPublishesNoSizeDegrades) {
  // The attach needs the daemon's real size.  A daemon package that
  // predates the publishing entry point cannot supply it — that is a degrade,
  // not a refusal, because an out-of-step pair is not a corrupt one.
  publishes_size_ = false;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("old.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  // And it must not have touched the volume: opening at a guessed size is the
  // whole failure being guarded against.
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AnUnknownSizeDegradesAndOpensNothing) {
  published_size_ = 0;  // no shared config yet: the daemon has never run
  const GoogleString socket_path = SocketPath("unk.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens);
  EXPECT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty());
}

TEST_F(DaemonAdapterTest, AnUnknownSizeNeverGuessesAgainstAnExistingVolume) {
  // The precise shape of the defect this whole mechanism replaced: the daemon
  // is running with a volume on disk, the module cannot learn its size, and
  // the tempting thing to do is assume a default. Assuming one lands on a
  // DIFFERENT filename and authors a second, permanently cold cache beside a
  // perfectly good one — while reporting healthy.
  //
  // The earlier no-volume-on-disk case cannot catch this: with no volume
  // present, a guess is stopped by a different guard and the wrong code looks
  // right. Here the volume exists, so only "do not guess" saves it.
  DaemonCreatedItsVolume(64ULL << 20);
  published_size_ = 0;
  const GoogleString socket_path = SocketPath("guess.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens) << "the volume was opened at a guessed size";
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size())
      << "a second volume file was created beside the worker's";
}

TEST_F(DaemonAdapterTest, AnOlderDaemonNeverGuessesAgainstAnExistingVolume) {
  // Same property, reached through the other not-known route: the installed
  // daemon package is too old to export the reader at all.
  DaemonCreatedItsVolume(64ULL << 20);
  publishes_size_ = false;
  const GoogleString socket_path = SocketPath("oldg.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, NoVolumeOnDiskDegradesAndCreatesNothing) {
  // The daemon published a size but has not made its volume. Creating one
  // would be a cache nothing else reads.
  const GoogleString socket_path = SocketPath("novol.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, last_abi_->opens);
}

// --- the inherited size -----------------------------------------------------

TEST_F(DaemonAdapterTest, InheritingTheDaemonsSizeAttachesToItsVolume) {
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("ok.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(0, handler_.TotalMessages());
  // Opened at the DAEMON's size, which is deliberately not the peer library's
  // compiled-in default — the value a constant could ever have matched.
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, LeftoverVolumesFromAResizeWarnButStillStart) {
  // The daemon does not delete the volume it stops using when an operator
  // changes the cache size, so more than one file is the EXPECTED steady
  // state after a resize. Refusing here would turn a routine operation into a
  // server that will not come up -- and it is not the failure the check is
  // for, because the published size names exactly one of these files and the
  // attach check proves the module took it.
  DaemonCreatedItsVolume(kDaemonSize);
  DaemonCreatedItsVolume(64ULL << 20);  // left over from a smaller cache
  const GoogleString socket_path = SocketPath("pre.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  // Loud about the wasted disk, because nothing else ever will be.
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  // And it attached rather than adding a third.
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, TheSmallTierCompanionIsNotASecondVolume) {
  // The cache layer may place a small-object companion beside the volume
  // under the same stem. It belongs to ONE cache; counting it would read a
  // healthy directory as a split.  Build the companion through the shipping
  // derivation: the small tier's cache path is "<volume path>.small" and the
  // cache layer fingerprints THAT path, so the companion is the fingerprint
  // of the .small path, not the volume's name with ".small" appended (for an
  // extensionless stem the two coincide; under an extension they diverge --
  // see the extensioned leg below).
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString companion =
      FakeDaemonAbi::VolumeFileFor(StrCat(volume_, ".small"), kDaemonSize);
  FILE* f = fopen(companion.c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);

  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size())
      << "the small-tier companion was counted as a separate volume";
  EXPECT_EQ(0, remove(companion.c_str()));
}

// --- extensioned volume stems ----------------------------------------------
//
// The cache layer derives the physical volume name by inserting
// "-<generation>-<geometry>" BEFORE the stem's extension: a configured
// "cache.vol" becomes "cache-6-<hash>.vol" on disk.  A matcher that only
// knows the append form ("<stem>-<digit>...") can never find that file, and
// reports a running, healthy daemon as "volume does not exist yet".

TEST_F(DaemonAdapterTest, ExtensionedStemFindsTheDaemonsVolume) {
  volume_ = StrCat(dir_, "/cache.vol");
  DaemonCreatedItsVolume(kDaemonSize);

  const std::vector<GoogleString> files = DaemonAdapter::VolumeFiles(volume_);
  ASSERT_EQ(1u, files.size())
      << "the worker's volume is unfindable under an extensioned stem";
  EXPECT_EQ(FakeDaemonAbi::VolumeFileFor("cache.vol", kDaemonSize), files[0]);
}

TEST_F(DaemonAdapterTest, ExtensionedStemDoesNotMatchTheAppendForm) {
  // "cache.vol-6-<hash>" is a name the daemon never derives from a
  // "cache.vol" stem; counting it would attach to a file nothing else reads.
  volume_ = StrCat(dir_, "/cache.vol");
  const GoogleString append_form = StrCat(
      volume_, "-6-", Integer64ToString(static_cast<int64>(kDaemonSize)));
  FILE* f = fopen(append_form.c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);

  EXPECT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty());
  EXPECT_EQ(0, remove(append_form.c_str()));
}

TEST_F(DaemonAdapterTest, ExtensionedVolumePathAttachesToTheDaemonsVolume) {
  // The full startup path on an extensioned stem.  Before the matcher learned
  // the insert-before-extension form this degraded with the misleading
  // "start the daemon first" line while the daemon was running and healthy.
  volume_ = StrCat(dir_, "/cache.vol");
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("ext.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(0, handler_.TotalMessages());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, ExtensionedStemDoesNotUseAVolumeOfAnotherSize) {
  volume_ = StrCat(dir_, "/cache.vol");
  DaemonCreatedItsVolume(64ULL << 20);
  const std::vector<GoogleString> before = DaemonAdapter::VolumeFiles(volume_);
  const GoogleString socket_path = SocketPath("extsize.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_TRUE(adapter->unavailable_is_retryable());
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_EQ(before, DaemonAdapter::VolumeFiles(volume_));
}

void MakeDirLike(const GoogleString& path) {
#ifdef _WIN32
  _mkdir(path.c_str());
#else
  mkdir(path.c_str(), 0700);
#endif
}

void RemoveDirLike(const GoogleString& path) {
#ifdef _WIN32
  _rmdir(path.c_str());
#else
  rmdir(path.c_str());
#endif
}

TEST_F(DaemonAdapterTest, ExtensionedSmallTierCompanionIsNotASecondVolume) {
  // The ".small" exclusion must survive the extensioned form too, on the
  // shape the system actually ships: the small tier's cache path is
  // "<volume path>.small" and fingerprinting splits on the LAST dot, so a
  // "cache.vol" volume gets "cache.vol-6-<size>.small" -- not the
  // append-to-the-volume-name form ("cache-6-<size>.vol.small"), a name the
  // daemon never derives.  Both end in ".small", so the guard kills either;
  // pinning the shipped shape is what keeps this test honest about WHICH
  // name it excludes.
  volume_ = StrCat(dir_, "/cache.vol");
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString companion =
      FakeDaemonAbi::VolumeFileFor(StrCat(volume_, ".small"), kDaemonSize);
  // Pin the shipped shape itself: fingerprinting "<path>.small" splits on
  // the last dot, so the insert lands before ".small", not before ".vol".
  EXPECT_EQ(
      StrCat(dir_, "/cache.vol-6-",
             Integer64ToString(static_cast<int64>(kDaemonSize)), ".small"),
      companion);
  FILE* f = fopen(companion.c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);

  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size())
      << "the small-tier companion was counted as a separate volume";
  EXPECT_EQ(0, remove(companion.c_str()));
}

// --- trailing- and leading-dot volume stems --------------------------------
//
// The cache layer's std::filesystem split gives the two dot edges DIFFERENT
// answers: "cache." is stem "cache" + bare-dot extension ".", so the daemon
// writes "cache-<major>-<hash>."; ".vol" is stem ".vol" with NO extension,
// so the daemon appends ".vol-<major>-<hash>".  The matcher must mirror both
// legs.  The leading-dot leg already agreed; the trailing-dot leg did not --
// the matcher read "cache." as extensionless and matched the whole stem as
// the prefix, a name the daemon never writes, so the startup check reported
// a running, healthy daemon as "volume does not exist yet".

TEST_F(DaemonAdapterTest, TrailingDotStemFindsTheDaemonsVolume) {
#ifdef _WIN32
  // A file name cannot END IN A DOT on this platform: the volume file a
  // trailing-dot stem derives ("cache-6-<size>.") cannot exist in that
  // spelling, so the scan's answer is empty by necessity.  The creation
  // attempt below either fails outright or has its dot stripped by the file
  // system; both leave nothing that matches the stem's extension rule,
  // which is what the assertion pins.  (The ATTACHING legs of this shape
  // are a POSIX-only scenario for the same reason.)
  volume_ = StrCat(dir_, "/cache.");
  FILE* f =
      fopen(FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize).c_str(), "a");
  if (f != nullptr) {
    fclose(f);
  }

  const std::vector<GoogleString> files = DaemonAdapter::VolumeFiles(volume_);
  EXPECT_TRUE(files.empty())
      << "a name ending in a dot matched a trailing-dot stem";
#else
  volume_ = StrCat(dir_, "/cache.");
  DaemonCreatedItsVolume(kDaemonSize);

  const std::vector<GoogleString> files = DaemonAdapter::VolumeFiles(volume_);
  ASSERT_EQ(1u, files.size())
      << "the worker's volume is unfindable under a trailing-dot stem";
  EXPECT_EQ(FakeDaemonAbi::VolumeFileFor("cache.", kDaemonSize), files[0]);
#endif
}

TEST_F(DaemonAdapterTest, TrailingDotVolumePathAttachesToTheDaemonsVolume) {
#ifdef _WIN32
  // The full-startup leg of the trailing-dot stem: the volume file it needs
  // ("cache-6-<size>.") cannot exist in that spelling on this platform (a
  // file name cannot end in a dot), so there is nothing to attach to.  The
  // scan-half of the shape IS assertable and is, one test up.
  GTEST_SKIP() << "a file name cannot end in a dot on this platform";
#else
  // The full startup path on a trailing-dot stem.  Before the matcher
  // mirrored the filesystem split this degraded with the misleading "start
  // the daemon first" line while the daemon was running and healthy.
  volume_ = StrCat(dir_, "/cache.");
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("dot.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kReady, adapter->health());
  EXPECT_EQ(0, handler_.TotalMessages());
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
#endif
}

TEST_F(DaemonAdapterTest, LeadingDotStemFindsTheDaemonsVolume) {
  // The leading-dot leg already agrees on both sides (a leading dot is part
  // of the stem, not an extension); pin it so the trailing-dot fix cannot
  // regress it.
  volume_ = StrCat(dir_, "/.vol");
  DaemonCreatedItsVolume(kDaemonSize);

  const std::vector<GoogleString> files = DaemonAdapter::VolumeFiles(volume_);
  ASSERT_EQ(1u, files.size())
      << "the worker's volume is unfindable under a leading-dot stem";
  EXPECT_EQ(FakeDaemonAbi::VolumeFileFor(".vol", kDaemonSize), files[0]);
}

TEST_F(DaemonAdapterTest, UnopenableVolumeTurnsIproOff) {
  fake_open_error_ = kPsErrIo;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("brk.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
}

#ifdef _WIN32
// --- Windows volume-scan specifics -----------------------------------------
//
// The scan's platform contract: either separator in the configured path (an
// operator writes both spellings), names carried as UTF-8 end to end, and a
// DIRECTORY whose name happens to match the volume shape is not a volume.

TEST_F(DaemonAdapterTest, BackslashStemFindsTheDaemonsVolume) {
  // The daemon's naming is a function of the LEAF ("volume-6-<size>"), so
  // the file is derived through the leaf and then looked for through a
  // backslash stem.
  const GoogleString name = FakeDaemonAbi::VolumeFileFor("volume", kDaemonSize);
  FILE* f = fopen(StrCat(dir_, "\\", name).c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);

  const std::vector<GoogleString> files =
      DaemonAdapter::VolumeFiles(StrCat(dir_, "\\volume"));
  ASSERT_EQ(1u, files.size());
  EXPECT_EQ(name, files[0]);
}

TEST_F(DaemonAdapterTest, ForwardSlashStemFindsTheDaemonsVolume) {
  // The same leaf through a forward-slash stem, which is how a joined path
  // from the configuration reader may arrive.
  const GoogleString name = FakeDaemonAbi::VolumeFileFor("volume", kDaemonSize);
  FILE* f = fopen(StrCat(dir_, "\\", name).c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);

  const std::vector<GoogleString> files =
      DaemonAdapter::VolumeFiles(StrCat(dir_, "/volume"));
  ASSERT_EQ(1u, files.size());
  EXPECT_EQ(name, files[0]);
}

TEST_F(DaemonAdapterTest, FindsTheVolumeUnderANonAsciiDirectory) {
  // "cafe" with a COMBINING ACUTE ACCENT in UTF-8: two bytes, both non-ASCII,
  // so the path cannot ride through any ANSI code page on its way to the
  // wide scan and back.
  const GoogleString non_ascii = StrCat(dir_, "/caf\xcc\x81");
  std::wstring wide_dir;
  ASSERT_TRUE(Utf8ToWide(non_ascii, &wide_dir));
  ASSERT_TRUE(CreateDirectoryW(wide_dir.c_str(), nullptr));

  const GoogleString name = FakeDaemonAbi::VolumeFileFor("volume", kDaemonSize);
  std::wstring wide_file;
  ASSERT_TRUE(Utf8ToWide(StrCat(non_ascii, "/", name), &wide_file));
  ASSERT_TRUE(TouchWideFile(wide_file));

  const std::vector<GoogleString> files =
      DaemonAdapter::VolumeFiles(StrCat(non_ascii, "/volume"));
  ASSERT_EQ(1u, files.size());
  EXPECT_EQ(name, files[0]);

  // The fixture's cleanup only removes plain files in its own directory, so
  // a subdirectory fixture cleans up after itself.
  DeleteFileW(wide_file.c_str());
  RemoveDirectoryW(wide_dir.c_str());
}

#ifdef _WIN32
TEST_F(DaemonAdapterTest, ARootLevelStemNamesTheDriveRootNotNothing) {
  // A drive-relative stem whose only separator is the leading one names a
  // file in the root of the current drive; its parent is that root, as
  // "/volume" names "/" on POSIX -- never an empty string, which every
  // probe would read as absent, and never "\\" + "\\*", which spells a
  // UNC prefix.  The root is listable, so the access check answers
  // readable, and the scan comes back empty rather than confused.
  const GoogleString stem = StrCat("\\volume-", IntegerToString(_getpid()));

  EXPECT_EQ(DaemonAdapter::DirAccess::kReadable,
            DaemonAdapter::VolumeDirAccess(stem));
  EXPECT_TRUE(DaemonAdapter::VolumeFiles(stem).empty());
}
#endif  // _WIN32

TEST_F(DaemonAdapterTest, DoesNotCountADirectoryNamedLikeAVolume) {
  // A DIRECTORY whose name matches the volume shape beside the stem must not
  // be counted; only the real file below it is a volume.  The two names
  // differ so the assertion cannot pass on the directory being skipped for
  // some other reason.
  const GoogleString decoy = StrCat(dir_, "/volume-6-111");
  std::wstring wide_decoy;
  ASSERT_TRUE(Utf8ToWide(decoy, &wide_decoy));
  ASSERT_TRUE(CreateDirectoryW(wide_decoy.c_str(), nullptr));
  const GoogleString name = FakeDaemonAbi::VolumeFileFor("volume", kDaemonSize);
  FILE* f = fopen(StrCat(dir_, "/", name).c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);

  const std::vector<GoogleString> files = DaemonAdapter::VolumeFiles(volume_);
  ASSERT_EQ(1u, files.size())
      << "a directory named like a volume was counted, or the volume was "
         "not found";
  EXPECT_EQ(name, files[0]);

  // The fixture's cleanup only removes plain files, so the decoy directory
  // goes away here.
  RemoveDirectoryW(wide_decoy.c_str());
}
#endif  // _WIN32

// --- the reason behind the error class --------------------------------------
//
// The failure these cases are written from reported "Input/output error" and
// nothing else, for a condition whose actual reason named the fix outright.
// The class alone is not diagnosable, so both open sites report the class WITH
// the peer's own reason wherever the installed library publishes one.

TEST_F(DaemonAdapterTest, TheStartupProbeNamesThePeersReason) {
  fake_open_error_ = kPsErrIo;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("why.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  // The class, so an operator can still grep for it...
  EXPECT_NE(GoogleString::npos, Messages().find("fake error")) << Messages();
  // ...and the reason, which is the half that says what to do.
  EXPECT_NE(GoogleString::npos, Messages().find("Operation not permitted"))
      << Messages();
}

TEST_F(DaemonAdapterTest, AnOlderPeerWithoutAReasonStillNamesTheErrorClass) {
  // The entry point is bound optionally, so a daemon package from before it
  // was published must still produce the line it always produced -- not an
  // empty reason, and not a refusal to start.
  publishes_last_error_ = false;
  fake_open_error_ = kPsErrIo;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("old.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_NE(GoogleString::npos,
            Messages().find("cache volume at " + volume_ + ": fake error"))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("Operation not permitted"))
      << Messages();
}

TEST_F(DaemonAdapterTest, TheRecordCacheOpenNamesThePeersReason) {
  // The field failure was HERE, not at startup: the parent process could open
  // the volume and the dropped children could not, so the startup probe
  // passed and only this open failed.
  const GoogleString socket_path = SocketPath("rec.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;

  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_NE(GoogleString::npos, Messages().find("Operation not permitted"))
      << Messages();
}

TEST_F(DaemonAdapterTest, AnIdlePeerReportingAnEmptyReasonAddsNothing) {
  // The peer clears its buffer on entry to every open, so a library that has
  // the entry point but wrote nothing back into it answers "" rather than
  // nullptr.  Checking only for nullptr would print a bare "()" -- worse than
  // the line this change set out to improve.
  last_error_message_ = "";
  fake_open_error_ = kPsErrIo;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("idle.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_NE(GoogleString::npos,
            Messages().find("cache volume at " + volume_ + ": fake error"))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("()")) << Messages();
}

TEST_F(DaemonAdapterTest, AReasonThatRepeatsTheErrorClassIsNotPrintedTwice) {
  // Some codes are their own explanation, and the peer answers with the same
  // sentence StrError returns.  Joining them blindly would print the words
  // twice and read like two different facts.
  last_error_message_ = "fake error";
  fake_open_error_ = kPsErrIo;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("dup.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(GoogleString::npos, Messages().find("fake error (fake error)"))
      << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find("fake error")) << Messages();
}

TEST_F(DaemonAdapterTest, AnOlderPeerWithoutAReasonStillLogsTheRecordSiteLine) {
  // The symbol-absent case at the site the field failure actually hit.  The
  // startup probe has its own case; this one is the per-process open, which
  // is the one that ran with the web-server user's privileges.
  publishes_last_error_ = false;
  const GoogleString socket_path = SocketPath("recold.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;

  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_NE(GoogleString::npos,
            Messages().find("cache volume at " + volume_ + ": fake error"))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("()")) << Messages();
  // Still counted, still scheduled: a missing explanation is not a missing
  // retry.
  EXPECT_NE(GoogleString::npos, Messages().find("attempt 1 of")) << Messages();
}

// --- the record-cache retry schedule ----------------------------------------

TEST_F(DaemonAdapterTest, AFailedRecordCacheOpenIsNotRetriedWithinItsBackoff) {
  const GoogleString socket_path = SocketPath("bo1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;
  const int opens_after_startup = last_abi_->opens;

  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);

  // Every request in the backoff window: no syscall, and no second log line.
  for (int i = 0; i < 20; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
  }
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs - 1;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
}

TEST_F(DaemonAdapterTest, ARecordCacheOpenIsRetriedOnceItsBackoffElapses) {
  const GoogleString socket_path = SocketPath("bo2.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;
  const int opens_after_startup = last_abi_->opens;

  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens_after_startup + 2, last_abi_->opens);

  // The second backoff is the first doubled, so the wait that was long enough
  // a moment ago is not long enough now.
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens_after_startup + 2, last_abi_->opens);
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens_after_startup + 3, last_abi_->opens);

  // One line per attempt, never one per request.
  EXPECT_EQ(3, handler_.MessagesOfType(kWarning));
}

TEST_F(DaemonAdapterTest, ADaemonThatFinishesStartingIsPickedUpOnARetry) {
  // The whole point of the schedule: a worker that came up while the daemon
  // was still starting used to record nothing for the rest of its life.
  const GoogleString socket_path = SocketPath("heal.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;

  ASSERT_TRUE(adapter->RecordCache() == nullptr);
  last_abi_->open_error = kPsOk;
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  void* cache = adapter->RecordCache();
  EXPECT_TRUE(cache != nullptr);

  // And once open, it stays open and is not re-opened.
  const int opens = last_abi_->opens;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_EQ(cache, adapter->RecordCache());
  EXPECT_EQ(opens, last_abi_->opens);
  // The failure was transient and healed itself; nothing here is an error.
  EXPECT_EQ(0, handler_.MessagesOfType(kError));
}

TEST_F(DaemonAdapterTest, ADurableFailureGivesUpAfterABoundedNumberOfAttempts) {
  const GoogleString socket_path = SocketPath("give.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;
  const int opens_after_startup = last_abi_->opens;

  for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    // Past the largest backoff, so each iteration is genuinely an attempt.
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(opens_after_startup + DaemonAdapter::kRecordCacheMaxAttempts,
            last_abi_->opens);

  // A durable failure must not become one open syscall per request forever.
  for (int i = 0; i < 50; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(opens_after_startup + DaemonAdapter::kRecordCacheMaxAttempts,
            last_abi_->opens);

  // The give-up is the one line that needs an operator, so it is the only
  // one at error level; every attempt before it could still have healed.
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_EQ(DaemonAdapter::kRecordCacheMaxAttempts - 1,
            handler_.MessagesOfType(kWarning));
  EXPECT_NE(GoogleString::npos, Messages().find("Giving up")) << Messages();
}

TEST_F(DaemonAdapterTest, TheBackoffStopsDoublingAtItsCap) {
  const GoogleString socket_path = SocketPath("cap.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;

  // Six failures, each waited out past any backoff the schedule can produce.
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  // The SEVENTH is the first whose uncapped backoff (the first doubled six
  // times, 64s) exceeds the cap.  Everything below asks one question: did the
  // cap hold, or is the schedule still doubling?
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  const int opens = last_abi_->opens;

  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs - 1;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "retried before the cap had elapsed";

  now_ms_ += 1;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens)
      << "still waiting at the cap, so the backoff is not capped -- an "
         "uncapped doubling would have another 4s to run here";
}

TEST_F(DaemonAdapterTest, ConcurrentCallersMakeOneAttemptPerWindowBetweenThem) {
  // The window is the unit of work, not the call.  Two request threads
  // arriving together is the shape a worker actually sees, and the property
  // that matters is that whichever one takes the attempt, the other finds it
  // already taken -- one open syscall and one log line between them, not two.
  const GoogleString socket_path = SocketPath("race.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = 2;
  const int opens_after_startup = last_abi_->opens;

  std::atomic<int> at_the_line(0);
  auto hammer = [&]() {
    // Line the threads up so they genuinely contend rather than running one
    // after the other, which would prove nothing.
    at_the_line.fetch_add(1);
    while (at_the_line.load() < 2) {
    }
    for (int i = 0; i < 200; ++i) {
      EXPECT_TRUE(adapter->RecordCache() == nullptr);
    }
  };
  std::thread first(hammer);
  std::thread second(hammer);
  first.join();
  second.join();

  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
}

TEST_F(DaemonAdapterTest, CloseRecordCacheClosesAnOpenHandleOnce) {
  const GoogleString socket_path = SocketPath("close1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);

  const int closes_at_open = last_abi_->closes;
  adapter->CloseRecordCache();
  EXPECT_EQ(closes_at_open + 1, last_abi_->closes);
}

TEST_F(DaemonAdapterTest, CloseRecordCacheIsIdempotent) {
  const GoogleString socket_path = SocketPath("close2.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);

  const int closes_at_open = last_abi_->closes;
  adapter->CloseRecordCache();
  adapter->CloseRecordCache();
  EXPECT_EQ(closes_at_open + 1, last_abi_->closes);
}

TEST_F(DaemonAdapterTest, CloseRecordCacheWithoutAHandleIsANoOp) {
  const GoogleString socket_path = SocketPath("close3.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);

  const int closes_at_open = last_abi_->closes;
  adapter->CloseRecordCache();  // RecordCache() was never called
  EXPECT_EQ(closes_at_open, last_abi_->closes);
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
}

TEST_F(DaemonAdapterTest, CloseRecordCacheIsFinal) {
  const GoogleString socket_path = SocketPath("close4.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);

  const int opens_at_close = last_abi_->opens;
  adapter->CloseRecordCache();
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  // Past every backoff the retry series can produce: still nothing, and no
  // new open -- a worker that is exiting must not open a fresh handle from a
  // straggling call.
  now_ms_ += 1000 * 1000;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens_at_close, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, TheVolumeGenerationIsKnownOrUnknownNeverGuessed) {
  uint64_t generation = 99;
  // No file: the daemon has never replaced its volume.  Known, and 0.
  EXPECT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  EXPECT_EQ(0u, generation);
  DaemonPublishedGeneration(7);
  EXPECT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  EXPECT_EQ(7u, generation);
  DaemonPublishedGeneration(18446744073709551615ULL);
  EXPECT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  EXPECT_EQ(18446744073709551615ULL, generation);
  // A line that ends in a carriage return and a newline is a complete
  // line too: it is what a writer in text mode produces on Windows -- these
  // helpers included, so there every number above was read in that form.
  // Written here byte for byte, so every platform reads both endings.
  for (const char* text : {"12\n", "12\r\n"}) {
    FILE* f = fopen(StrCat(volume_, ".gen").c_str(), "wb");
    ASSERT_TRUE(f != nullptr);
    fputs(text, f);
    fclose(f);
    generation = 99;
    EXPECT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
    EXPECT_EQ(12u, generation);
  }
  // Empty, cut short before its newline, not a number, or too large to
  // hold: UNKNOWN -- never "generation 0", which would read as a change.
  for (const char* text : {"", "\n", "12", "12\r", "12\rx\n", "x12\n", " 12\n",
                           "-1\n", "18446744073709551616\n"}) {
    WriteGenerationFile(text);
    generation = 99;
    EXPECT_FALSE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation))
        << "[" << text << "]";
    EXPECT_EQ(0u, generation) << "[" << text << "]";
  }
#ifndef _WIN32
  // Present but not readable as a file at all.
  unlink(StrCat(volume_, ".gen").c_str());
  ASSERT_EQ(0, mkdir(StrCat(volume_, ".gen").c_str(), 0700));
  EXPECT_FALSE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  ASSERT_EQ(0, rmdir(StrCat(volume_, ".gen").c_str()));
#endif
}

#ifdef _WIN32
TEST_F(DaemonAdapterTest, TheGenerationFileIsReadNextToADeleteAccessHolder) {
  // The daemon publishes a generation by renaming a temporary file over
  // "<volume path>.gen".  A reader that opens the file without delete
  // sharing fails to open it while another party holds a handle with delete
  // access, and blocks a rename or delete of the file while it reads.
  const GoogleString gen_path = StrCat(volume_, ".gen");
  const GoogleString temp_path = StrCat(volume_, ".gen.tmp");
  DaemonPublishedGeneration(5);
  uint64_t generation = 99;
  ASSERT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  ASSERT_EQ(5u, generation);

  const std::wstring wide_gen(gen_path.begin(), gen_path.end());
  const std::wstring wide_temp(temp_path.begin(), temp_path.end());
  // A handle with delete access and full sharing, standing in for the
  // process that replaces the file.  A reader without delete sharing cannot
  // open the file next to it.
  HANDLE holder =
      CreateFileW(wide_gen.c_str(), GENERIC_READ | DELETE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(INVALID_HANDLE_VALUE, holder);
  generation = 99;
  EXPECT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  EXPECT_EQ(5u, generation);

  // Close the holder: a classic rename cannot replace a file that another
  // handle still has open, so the replace below runs once nothing else holds
  // the file.
  CloseHandle(holder);

  FILE* f = fopen(temp_path.c_str(), "wb");
  ASSERT_TRUE(f != nullptr);
  fputs("6\n", f);
  fclose(f);
  EXPECT_TRUE(MoveFileExW(wide_temp.c_str(), wide_gen.c_str(),
                          MOVEFILE_REPLACE_EXISTING))
      << "error " << GetLastError();
  generation = 99;
  EXPECT_TRUE(DaemonAdapter::ReadVolumeGeneration(volume_, &generation));
  EXPECT_EQ(6u, generation);
}
#endif  // _WIN32

TEST_F(DaemonAdapterTest, AReplacedVolumeIsReopened) {
  // A full cache purge replaced the volume file.  The process must end up
  // on the new file without being restarted.
  const GoogleString socket_path = SocketPath("gen1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;
  const int closes = last_abi_->closes;
  const int errors = handler_.MessagesOfType(kError);
  const int warnings = handler_.MessagesOfType(kWarning);

  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens) << "the volume was not opened again";
  EXPECT_EQ(closes, last_abi_->closes)
      << "the old handle was closed while a request may still hold it";
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  // Routine, not a failure: nothing is logged above the info level.
  EXPECT_EQ(errors, handler_.MessagesOfType(kError));
  EXPECT_EQ(warnings, handler_.MessagesOfType(kWarning));

  // And it settles: the new generation is the one it now holds.
  now_ms_ += 10 * DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

// The time of the replacement that made the volume in use is known from the
// moment its handle is handed out: 0 while the daemon never replaced its
// volume, and the time the generation was published after that.
TEST_F(DaemonAdapterTest, TheTimeOfTheReplacementComesWithTheNewHandle) {
  const GoogleString socket_path = SocketPath("gen1t.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ(0, adapter->VolumeReplacedAtMs());
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(0, adapter->VolumeReplacedAtMs()) << "no generation file yet";

  const int64_t before_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count();
  DaemonPublishedGeneration(1);
  // Seen only at the next look, and known once the new volume is open.
  EXPECT_EQ(0, adapter->VolumeReplacedAtMs());
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int64_t replaced_ms = adapter->VolumeReplacedAtMs();
  // The file's time in whole seconds, on a file system that may round down.
  EXPECT_GE(replaced_ms, before_ms - 2000);
  EXPECT_LE(replaced_ms, before_ms + 60000);

  // It never goes back.
  now_ms_ += 10 * DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(replaced_ms, adapter->VolumeReplacedAtMs());
}

TEST_F(DaemonAdapterTest, TheStaleHandleIsNotHandedOutBeforeTheReopen) {
  // Between the moment the replacement is seen and the reopen, the accessor
  // that never opens must hand out nothing: a request answered by the origin
  // is safe, one answered from the deleted file is not.
  const GoogleString socket_path = SocketPath("gen2.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  ASSERT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  const int opens = last_abi_->opens;

  DaemonPublishedGeneration(1);
  // Inside the check interval nothing has been looked at yet.
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr) << "and it stays so";
  EXPECT_EQ(opens, last_abi_->opens) << "the accessor that never opens opened";

  // The opening accessor then reopens, and both hand out the new handle.
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
}

TEST_F(DaemonAdapterTest, AFailedReopenStaysClosedAndRetries) {
  // The new file cannot be opened yet.  The arm stays closed -- it never
  // falls back to the old handle -- and the ordinary retry schedule picks
  // the volume up.
  const GoogleString socket_path = SocketPath("gen3.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);

  DaemonPublishedGeneration(1);
  last_abi_->open_error = 2;
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  // Still inside the first backoff: nothing, and no open.
  const int opens = last_abi_->opens;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens);

  last_abi_->open_error = kPsOk;
  now_ms_ += DaemonAdapter::kRecordCacheFirstBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
}

TEST_F(DaemonAdapterTest, AnUnchangedGenerationNeverReopens) {
  const GoogleString socket_path = SocketPath("gen4.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  // The daemon replaced its volume some time BEFORE this process opened it:
  // the number on disk is this process's starting point, not a change.
  DaemonPublishedGeneration(5);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  void* cache = adapter->RecordCache();
  ASSERT_TRUE(cache != nullptr);
  const int opens = last_abi_->opens;
  for (int i = 0; i < 20; ++i) {
    now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
    EXPECT_EQ(cache, adapter->RecordCache());
    EXPECT_EQ(cache, adapter->RecordCacheIfOpen());
  }
  EXPECT_EQ(opens, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, AnUnreadableGenerationIsNotAReplacement) {
  // The generation file cannot be read for a while -- out of descriptors, a
  // file caught half written, anything that is not an answer.  That is
  // "unknown": the handle in use stays in use, nothing is set aside, and
  // none of the bounded replacements is spent on it.
  const GoogleString socket_path = SocketPath("gen8.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  DaemonPublishedGeneration(3);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  void* cache = adapter->RecordCache();
  ASSERT_TRUE(cache != nullptr);
  const int opens = last_abi_->opens;

  for (const char* text : {"", "4", "garbage\n"}) {
    WriteGenerationFile(text);
    for (int i = 0; i < 3; ++i) {
      now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
      EXPECT_EQ(cache, adapter->RecordCacheIfOpen()) << "[" << text << "]";
      EXPECT_EQ(cache, adapter->RecordCache()) << "[" << text << "]";
    }
  }
  EXPECT_EQ(opens, last_abi_->opens);

  // Readable again and the same number: still nothing.
  DaemonPublishedGeneration(3);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_EQ(cache, adapter->RecordCache());
  EXPECT_EQ(opens, last_abi_->opens);

  // Readable and a NEW number: that is a replacement.
  DaemonPublishedGeneration(4);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, SetAsideHandlesAreClosedAtTeardownOnly) {
  const GoogleString socket_path = SocketPath("gen5.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int closes = last_abi_->closes;

  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  DaemonPublishedGeneration(2);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(closes, last_abi_->closes) << "nothing is closed while serving";

  // The current handle and the two set aside.
  adapter->CloseRecordCache();
  EXPECT_EQ(closes + 3, last_abi_->closes);
  adapter->CloseRecordCache();
  EXPECT_EQ(closes + 3, last_abi_->closes) << "closing twice closed twice";
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
}

TEST_F(DaemonAdapterTest, DestroyingTheAdapterClosesSetAsideHandles) {
  const GoogleString socket_path = SocketPath("gen6.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  // The fake is freed with the adapter: count through a pointee that
  // outlives it.
  int closes = 0;
  last_abi_->external_closes = &closes;

  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  ASSERT_EQ(0, closes);
  adapter.reset();
  EXPECT_EQ(2, closes) << "the current handle and the one set aside";
}

TEST_F(DaemonAdapterTest, TheProcessFollowsExactlyTheDocumentedReplacements) {
  // The bound, at its boundary.  kMaxVolumeReplacements replacements are
  // followed; the next one stops the process using the cache until it ends
  // -- nothing handed out, no reopen, one error line -- holding exactly
  // kMaxVolumeReplacements + 1 replaced volumes, all closed at teardown.
  const GoogleString socket_path = SocketPath("gen7.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int errors = handler_.MessagesOfType(kError);
  const int closes = last_abi_->closes;

  uint64_t generation = 0;
  for (int i = 0; i < DaemonAdapter::kMaxVolumeReplacements; ++i) {
    DaemonPublishedGeneration(++generation);
    now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
    ASSERT_TRUE(adapter->RecordCache() != nullptr)
        << "replacement " << (i + 1) << " of "
        << DaemonAdapter::kMaxVolumeReplacements << " was not followed";
    ASSERT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  }
  EXPECT_EQ(errors, handler_.MessagesOfType(kError));
  const int opens = last_abi_->opens;

  // One more: the process stops.
  DaemonPublishedGeneration(++generation);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "it reopened past the bound";
  EXPECT_EQ(errors + 1, handler_.MessagesOfType(kError));
  // And it stays stopped, silently, whatever happens next.
  DaemonPublishedGeneration(++generation);
  now_ms_ += 1000 * 1000;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens);
  EXPECT_EQ(errors + 1, handler_.MessagesOfType(kError))
      << "said more than once";
  EXPECT_EQ(closes, last_abi_->closes) << "nothing is closed while running";

  adapter->CloseRecordCache();
  EXPECT_EQ(closes + DaemonAdapter::kMaxVolumeReplacements + 1,
            last_abi_->closes)
      << "the process must hold exactly kMaxVolumeReplacements + 1 replaced "
         "volumes at the bound";
}

TEST_F(DaemonAdapterTest, AReopenWaitsUntilTheDaemonPublishesASize) {
  // The daemon's shared configuration cannot be read at the moment of the
  // reopen: the size is not known, so nothing is opened -- least of all at
  // the size remembered from start-up.
  const GoogleString socket_path = SocketPath("gen12.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;

  last_abi_->republishes_nothing = true;
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "it opened without knowing the size";

  last_abi_->republishes_nothing = false;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, WhatTheWorkerDoesNotPublishYetIsWaitedForWithoutLimit) {
  // No published size, then no readable generation: both pass when the
  // worker is back, however long that takes, so neither uses up the attempts.
  const GoogleString socket_path = SocketPath("gen28.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;
  const int errors = handler_.MessagesOfType(kError);
  const int warnings = handler_.MessagesOfType(kWarning);
  const int rounds = DaemonAdapter::kRecordCacheMaxAttempts + 3;

  last_abi_->republishes_nothing = true;
  for (int i = 0; i < rounds; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(warnings + 1, handler_.MessagesOfType(kWarning)) << Messages();

  last_abi_->republishes_nothing = false;
  WriteGenerationFile("not a number\n");
  for (int i = 0; i < rounds; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(warnings + 2, handler_.MessagesOfType(kWarning)) << Messages();
  EXPECT_EQ(errors, handler_.MessagesOfType(kError)) << Messages();
  EXPECT_EQ(opens, last_abi_->opens);

  DaemonPublishedGeneration(1);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

#ifndef _WIN32
TEST_F(DaemonAdapterTest, AVolumeFileThatCannotBeLookedAtIsWaitedFor) {
  // A dangling link has the volume's name and no file behind it.
  const GoogleString socket_path = SocketPath("gen29.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;
  const GoogleString file = FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize);
  ASSERT_EQ(0, remove(file.c_str()));
  ASSERT_EQ(0, symlink(StrCat(dir_, "/gone").c_str(), file.c_str()));

  for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts + 3; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(opens, last_abi_->opens);
  EXPECT_EQ(1, CountSubstring(Messages(), "tries again every 60 seconds"))
      << Messages();

  ASSERT_EQ(0, remove(file.c_str()));
  DaemonCreatedItsVolume(kDaemonSize);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
}

TEST_F(DaemonAdapterTest, ASharedConfigThatMayNotBeReadIsNamedInTheLog) {
  // The optimizer was started by hand as another user: its directory can be
  // listed, its shared config cannot be read.  The library then answers as
  // if there were none, at start-up and in a serving process.
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  const char kDenied[] =
      "permission denied reading the optimizer's pagespeed-shared.conf";
  const GoogleString conf = StrCat(dir_, "/pagespeed-shared.conf");
  std::ofstream(conf) << "version=1\n";
  const GoogleString socket_path = SocketPath("conf1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_EQ("", DaemonAdapter::SharedConfigDenied(volume_));

  ASSERT_EQ(0, chmod(conf.c_str(), 0000));
  last_abi_->republishes_nothing = true;
  const int errors = handler_.MessagesOfType(kError);
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_NE(GoogleString::npos, Messages().find(kDenied)) << Messages();
  // An error: nginx does not show warnings by default.
  EXPECT_EQ(errors + 1, handler_.MessagesOfType(kError)) << Messages();
  // Readable again: used without a restart of the web server.
  ASSERT_EQ(0, chmod(conf.c_str(), 0600));
  last_abi_->republishes_nothing = false;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);

  // The same at start-up, instead of "it may not be running yet".
  DaemonAdapter::ResetAnnouncementsForTesting();
  published_size_ = 0;
  ASSERT_EQ(0, chmod(conf.c_str(), 0000));
  std::unique_ptr<DaemonAdapter> starting(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, starting->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, starting->health());
  EXPECT_NE(GoogleString::npos,
            Messages().find(StrCat("is not used: ", kDenied)))
      << Messages();
  EXPECT_EQ(GoogleString::npos, Messages().find("may not be running yet"))
      << Messages();
  // No file at all is not a permission problem.
  ASSERT_EQ(0, remove(conf.c_str()));
  EXPECT_EQ("", DaemonAdapter::SharedConfigDenied(volume_));

  // The web server started first, and the file came later: named once, at
  // the next look.
  DaemonAdapter::ResetAnnouncementsForTesting();
  std::unique_ptr<DaemonAdapter> first(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, first->StartupCheck());
  EXPECT_NE(GoogleString::npos, Messages().find("may not be running yet"))
      << Messages();
  const int before = handler_.MessagesOfType(kError);
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
  EXPECT_EQ(DaemonHealth::kUnavailable, first->ServingHealth());
  EXPECT_EQ(before, handler_.MessagesOfType(kError)) << Messages();
  std::ofstream(conf) << "version=1\n";
  ASSERT_EQ(0, chmod(conf.c_str(), 0000));
  for (int i = 0; i < 3; ++i) {
    now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs;
    EXPECT_EQ(DaemonHealth::kUnavailable, first->ServingHealth());
  }
  EXPECT_EQ(before + 1, handler_.MessagesOfType(kError)) << Messages();
  ASSERT_EQ(0, remove(conf.c_str()));
}

TEST_F(DaemonAdapterTest, MissingPermissionStillUsesUpTheAttempts) {
  // Waiting does not give this process a permission: the retries are bounded,
  // the last line is an error, and every line names the likely fix.
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  const GoogleString gen = StrCat(volume_, ".gen");
  // The generation file, then the whole directory.  Without the search bit
  // the names can be listed and no file can be looked at.
  const struct {
    const char* socket;
    const GoogleString path;
    mode_t denied;
    mode_t restored;
  } kCases[] = {{"gen30.sock", gen, 0000, 0600},
                {"gen31.sock", dir_, 0000, 0700},
                {"gen32.sock", dir_, 0400, 0700}};
  for (const auto& test : kCases) {
    SCOPED_TRACE(test.socket);
    const GoogleString socket_path = SocketPath(test.socket);
    ListeningSocket listener(socket_path);
    ASSERT_TRUE(listener.bound());
    DaemonPublishedGeneration(1);
    std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
    ASSERT_TRUE(last_abi_ != nullptr);
    DaemonAdapter::ResetAnnouncementsForTesting();
    const int opens = last_abi_->opens;
    const int errors = handler_.MessagesOfType(kError);
    const int warnings = handler_.MessagesOfType(kWarning);

    ASSERT_EQ(0, chmod(test.path.c_str(), test.denied));
    for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts + 3; ++i) {
      EXPECT_TRUE(adapter->RecordCache() == nullptr);
      now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
    }
    EXPECT_EQ(0, chmod(test.path.c_str(), test.restored));

    EXPECT_EQ(opens, last_abi_->opens);
    EXPECT_EQ(errors + 1, handler_.MessagesOfType(kError)) << Messages();
    EXPECT_LE(warnings + DaemonAdapter::kRecordCacheMaxAttempts - 1,
              handler_.MessagesOfType(kWarning))
        << Messages();
    EXPECT_NE(GoogleString::npos, Messages().find(kHintFragment)) << Messages();
    EXPECT_TRUE(adapter->RecordCache() == nullptr) << "tried after giving up";
  }
}
#endif  // !_WIN32

TEST_F(DaemonAdapterTest,
       AnUnreadableGenerationNeverClearsADetectedReplacement) {
  // Once a replacement has been seen, a read that gives no answer is not
  // evidence against it: the old handle stays out of use, nothing is opened
  // under a number nobody could read, and requests go to the origin until a
  // number can be read again.
  const GoogleString socket_path = SocketPath("gen13.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  DaemonPublishedGeneration(3);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;
  const int closes = last_abi_->closes;

  DaemonPublishedGeneration(4);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCacheIfOpen() == nullptr) << "not detected";

  for (const char* text : {"", "4", "garbage\n"}) {
    WriteGenerationFile(text);
    for (int i = 0; i < 3; ++i) {
      EXPECT_TRUE(adapter->RecordCache() == nullptr) << "[" << text << "]";
      EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr)
          << "[" << text << "]";
      now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
    }
  }
  EXPECT_EQ(opens, last_abi_->opens);
  EXPECT_EQ(closes, last_abi_->closes);

  // Readable again: the new volume is opened.
  DaemonPublishedGeneration(4);
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
}

TEST_F(DaemonAdapterTest, ADetectionIsDroppedOnlyByAKnownMatchingNumber) {
  // The look that raises the alarm runs without the lock.  The decision is
  // taken again under it, and only a number that WAS read and equals the
  // one the handle was opened under puts the handle back in use.
  const GoogleString socket_path = SocketPath("gen14.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  DaemonPublishedGeneration(3);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  void* cache = adapter->RecordCache();
  ASSERT_TRUE(cache != nullptr);
  const int opens = last_abi_->opens;

  DaemonPublishedGeneration(4);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  ASSERT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  DaemonPublishedGeneration(3);
  EXPECT_EQ(cache, adapter->RecordCache());
  EXPECT_EQ(cache, adapter->RecordCacheIfOpen());
  EXPECT_EQ(opens, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, AVolumeIsNotOpenedWhileItsGenerationIsUnknown) {
  // A handle is held against the number read just before its open.  With no
  // number there is nothing to hold it against -- a replacement that came
  // later could never be told from the starting point -- so nothing is
  // opened until the number can be read.
  const GoogleString socket_path = SocketPath("gen15.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;
  const int warnings = handler_.MessagesOfType(kWarning);

  WriteGenerationFile("not a number\n");
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "opened under an unknown number";
  EXPECT_EQ(warnings + 1, handler_.MessagesOfType(kWarning));

  DaemonPublishedGeneration(5);
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
}

TEST_F(DaemonAdapterTest, AHandleWhoseGenerationMovedDuringTheOpenIsNotUsed) {
  // The number is read before the open and again after it.  A handle is
  // handed out only when both reads answered and agree: otherwise it may be
  // on a file the daemon has already replaced.  Such a handle was never
  // handed out, so it is closed at once and the open is tried again.
  const GoogleString socket_path = SocketPath("gen16.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  DaemonPublishedGeneration(5);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  int opens = last_abi_->opens;
  int closes = last_abi_->closes;

  // Unreadable by the time the open returns.
  last_abi_->after_open = [this](const GoogleString&) {
    WriteGenerationFile("5");
  };
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_EQ(closes + 1, last_abi_->closes) << "the unused handle was kept";

  // Readable, but another number by the time the open returns.
  DaemonPublishedGeneration(5);
  last_abi_->after_open = [this](const GoogleString&) {
    DaemonPublishedGeneration(6);
  };
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens + 2, last_abi_->opens);
  EXPECT_EQ(closes + 2, last_abi_->closes);

  // The same number before and after: used.
  last_abi_->after_open = nullptr;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  EXPECT_EQ(opens + 3, last_abi_->opens);
  EXPECT_EQ(closes + 2, last_abi_->closes);
}

TEST_F(DaemonAdapterTest, AReopenUsesTheSizeTheDaemonPublishesNow) {
  // The daemon was restarted with another cache size while this server kept
  // running, and the cache was then purged: one volume file, under another
  // name.  The reopen must land on it, at the size the daemon publishes
  // now, not at the size read when the server started.
  const uint64_t kResized = 64ULL << 20;
  const GoogleString socket_path = SocketPath("gen10.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  ASSERT_EQ(kDaemonSize, last_abi_->observed_volume_size);

  last_abi_->republished_size = kResized;
  ASSERT_EQ(0,
            remove(FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize).c_str()));
  DaemonCreatedItsVolume(kResized);
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kResized, last_abi_->observed_volume_size)
      << "the reopen used the size inherited at start-up";
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size())
      << "the reopen made a volume file";
}

TEST_F(DaemonAdapterTest, AReopenWithNoVolumeFileOpensNothing) {
  // The daemon has not created its new volume (yet).
  const GoogleString socket_path = SocketPath("gen11.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;
  const int warnings = handler_.MessagesOfType(kWarning);
  const GoogleString volume_file =
      FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize);

  ASSERT_EQ(0, remove(volume_file.c_str()));
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "it opened with no volume file there";
  EXPECT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty())
      << "the reopen created a volume file";
  EXPECT_EQ(warnings + 1, handler_.MessagesOfType(kWarning));

#ifndef _WIN32
  // A directory that carries the volume file's name is not a volume file.
  ASSERT_EQ(0, mkdir(volume_file.c_str(), 0700));
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "it opened onto a directory";
  ASSERT_EQ(0, rmdir(volume_file.c_str()));
#endif

  // The daemon creates its volume; the next scheduled attempt attaches.
  DaemonCreatedItsVolume(kDaemonSize);
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AReopenBesideASecondVolumeFileUsesThePublishedSize) {
  // A change of the cache size leaves the old file beside the new one.
  const uint64_t kResized = 64ULL << 20;
  const GoogleString socket_path = SocketPath("gen17.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);

  last_abi_->republished_size = kResized;
  DaemonCreatedItsVolume(kResized);
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kResized, last_abi_->observed_volume_size);
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AnEarlierFormatVolumeFileDoesNotBlockAReopen) {
  // The daemon keeps a volume file written in an earlier cache format when
  // it purges -- it is the operator's way back to the earlier build.  That
  // file is not a candidate for the daemon's volume and must not keep a
  // process from opening the new one.
  const GoogleString socket_path = SocketPath("gen22.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  const GoogleString earlier = StrCat(volume_, "-5-123");
  FILE* f = fopen(earlier.c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;
  const int errors = handler_.MessagesOfType(kError);

  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr)
      << "a kept earlier-format file blocked the reopen";
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_EQ(errors, handler_.MessagesOfType(kError));
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest,
       AProcessStartedAfterAResizeAndAPurgeOpensTheCurrentVolume) {
  // The server read the daemon's cache size when it started.  The daemon
  // was then restarted with another size and its cache purged: the file of
  // the old size is gone.  A worker process that starts NOW makes its first
  // open -- at the size the daemon publishes now, onto the file that is
  // there, creating nothing.
  const uint64_t kResized = 64ULL << 20;
  const GoogleString socket_path = SocketPath("gen23.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);

  last_abi_->republished_size = kResized;
  ASSERT_EQ(0,
            remove(FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize).c_str()));
  DaemonCreatedItsVolume(kResized);
  DaemonPublishedGeneration(1);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kResized, last_abi_->observed_volume_size)
      << "the first open used the size read when the server started";
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size())
      << "the first open created a volume file";
}

TEST_F(DaemonAdapterTest, AResizeDuringAFirstOpenIsHarmless) {
  // The daemon has published its new size and not created the file yet: the
  // process waits, without creating it and without giving up.  Then the file
  // appears during the attach, and is used.
  const uint64_t kResized = 64ULL << 20;
  const GoogleString socket_path = SocketPath("gen24.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int errors = handler_.MessagesOfType(kError);

  last_abi_->republished_size = kResized;
  for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts + 3; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
  EXPECT_EQ(1, CountSubstring(Messages(), "tries again every 60 seconds"));

  last_abi_->before_open = [this]() { DaemonCreatedItsVolume(kResized); };
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kResized, last_abi_->observed_volume_size);
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
  EXPECT_EQ(errors, handler_.MessagesOfType(kError)) << Messages();
}

// --- the state the admin console reads ---------------------------------------

TEST_F(DaemonAdapterTest, TheVolumeStateFollowsThisProcess) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  OptimizerVolumeState::InitStats(&stats);
  const auto get = [&stats](const char* name) {
    return stats.GetUpDownCounter(name)->Get();
  };
  const GoogleString socket_path = SocketPath("state1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  adapter->volume_state_for_testing()->set_wall_clock_for_testing(
      [this] { return now_ms_ + 1790000000000; });
  adapter->PublishVolumeState(&stats, true);
  EXPECT_EQ(0, get(OptimizerVolumeState::kFailedMs));

  // Waiting: said for as long as it lasts, also between the attempts.
  last_abi_->republishes_nothing = true;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  const int64_t since = get(OptimizerVolumeState::kFailingSinceMs);
  EXPECT_LT(0, since);
  EXPECT_EQ(static_cast<int64_t>(OptimizerVolumeProblem::kNotPublished),
            get(OptimizerVolumeState::kReason));
  EXPECT_FALSE(adapter->VolumeUnavailable());
  for (int i = 0; i < 3; ++i) {
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
  }
  EXPECT_EQ(since, get(OptimizerVolumeState::kFailingSinceMs));
  EXPECT_LE(since + OptimizerVolumeState::kGraceMs,
            get(OptimizerVolumeState::kFailedMs));
  EXPECT_EQ(0, get(OptimizerVolumeState::kGaveUpMs));
  EXPECT_TRUE(adapter->VolumeUnavailable());

  // In use, and renewed by requests that only read the handle.
  last_abi_->republishes_nothing = false;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(0, get(OptimizerVolumeState::kFailingSinceMs));
  EXPECT_FALSE(adapter->VolumeUnavailable());
  const int64_t attached = get(OptimizerVolumeState::kAttachedMs);
  EXPECT_LT(0, attached);
  now_ms_ += OptimizerVolumeState::kRenewMs;
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  EXPECT_EQ(attached + OptimizerVolumeState::kRenewMs,
            get(OptimizerVolumeState::kAttachedMs));

  adapter->CloseRecordCache();
  now_ms_ += OptimizerVolumeState::kRenewMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_LE(get(OptimizerVolumeState::kFailedMs),
            get(OptimizerVolumeState::kAttachedMs))
      << "a clean end is no failure";
}

TEST_F(DaemonAdapterTest, AProcessThatGaveUpKeepsSayingSo) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  OptimizerVolumeState::InitStats(&stats);
  const GoogleString socket_path = SocketPath("state2.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  adapter->PublishVolumeState(&stats, true);
  UpDownCounter* gave_up =
      stats.GetUpDownCounter(OptimizerVolumeState::kGaveUpMs);

  last_abi_->open_error = kPsErrIo;
  for (int i = 0; i < DaemonAdapter::kRecordCacheMaxAttempts; ++i) {
    EXPECT_EQ(0, gave_up->Get()) << i;
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  EXPECT_LT(0, gave_up->Get());
  EXPECT_EQ(static_cast<int64_t>(OptimizerVolumeProblem::kCannotOpen),
            stats.GetUpDownCounter(OptimizerVolumeState::kReason)->Get());
  gave_up->Set(0);
  now_ms_ += OptimizerVolumeState::kRenewMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_LT(0, gave_up->Get()) << "not renewed";
}

TEST_F(DaemonAdapterTest, TwoOptimizerDirectoriesOneFailing) {
  // Two virtual hosts of one server: the one that works does not hide the
  // one that does not.
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  OptimizerVolumeState::InitStats(&stats);
  const auto clock = [this] { return now_ms_ + 1790000000000; };
  const GoogleString socket_path = SocketPath("state3.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> works(ReadyAdapter(socket_path));
  std::unique_ptr<DaemonAdapter> fails(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  last_abi_->open_error = kPsErrNotFound;
  for (DaemonAdapter* adapter : {works.get(), fails.get()}) {
    adapter->volume_state_for_testing()->set_wall_clock_for_testing(clock);
    adapter->PublishVolumeState(&stats, true);
  }
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(fails->RecordCache() == nullptr);
    EXPECT_TRUE(works->RecordCache() != nullptr);
    now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  }
  const int64_t failed =
      stats.GetUpDownCounter(OptimizerVolumeState::kFailedMs)->Get();
  EXPECT_LT(stats.GetUpDownCounter(OptimizerVolumeState::kAttachedMs)->Get(),
            failed + OptimizerVolumeState::kStaleMs);
  EXPECT_LE(
      stats.GetUpDownCounter(OptimizerVolumeState::kFailingSinceMs)->Get() +
          OptimizerVolumeState::kGraceMs,
      failed);
}

TEST_F(DaemonAdapterTest, OnlyAConfiguredUnavailableOptimizerIsAFailure) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  OptimizerVolumeState::InitStats(&stats);
  UpDownCounter* failed =
      stats.GetUpDownCounter(OptimizerVolumeState::kFailedMs);
  UpDownCounter* gave_up =
      stats.GetUpDownCounter(OptimizerVolumeState::kGaveUpMs);

  DaemonAdapter none("", "", &handler_);
  EXPECT_EQ(DaemonStartupStatus::kOk, none.StartupCheck());
  none.PublishVolumeState(&stats, true);
  EXPECT_EQ(DaemonHealth::kNotConfigured, none.ServingHealth());
  EXPECT_TRUE(none.RecordCache() == nullptr);
  EXPECT_EQ(0, failed->Get());

  // Not running yet: a failure that is retried.  With in-place optimization
  // off nothing is published, whatever the requests find.
  std::unique_ptr<DaemonAdapter> absent(MakeAdapter(SocketPath("none.sock")));
  EXPECT_EQ(DaemonStartupStatus::kOk, absent->StartupCheck());
  absent->PublishVolumeState(&stats, false);
  EXPECT_EQ(DaemonHealth::kUnavailable, absent->ServingHealth());
  EXPECT_EQ(0, failed->Get());
  absent->PublishVolumeState(&stats, true);
  EXPECT_EQ(DaemonHealth::kUnavailable, absent->ServingHealth());
  EXPECT_LT(0, failed->Get());
  EXPECT_EQ(0, gave_up->Get());

  // Half a configuration is final for the process.
  DaemonAdapter half(SocketPath("half.sock"), "", &handler_);
  EXPECT_EQ(DaemonStartupStatus::kOk, half.StartupCheck());
  half.PublishVolumeState(&stats, false);
  EXPECT_EQ(DaemonHealth::kUnavailable, half.ServingHealth());
  EXPECT_EQ(0, gave_up->Get()) << "in-place optimization is off";
  half.PublishVolumeState(&stats, true);
  EXPECT_LT(0, gave_up->Get());
  EXPECT_EQ(static_cast<int64_t>(OptimizerVolumeProblem::kHalfConfigured),
            stats.GetUpDownCounter(OptimizerVolumeState::kReason)->Get());
}

TEST_F(DaemonAdapterTest, ARecheckThatFindsTheDaemonIsNotAFailure) {
  // Started before the daemon, then idle: the first request finds it
  // answering, and reports no failure that has lasted since the start.
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  OptimizerVolumeState::InitStats(&stats);
  UpDownCounter* failed =
      stats.GetUpDownCounter(OptimizerVolumeState::kFailedMs);
  const GoogleString socket_path = SocketPath("state5.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  adapter->volume_state_for_testing()->set_wall_clock_for_testing(
      [this] { return now_ms_ + 1790000000000; });
  adapter->PublishVolumeState(&stats, true);
  const int64_t at_start = failed->Get();
  EXPECT_LT(0, at_start);

  now_ms_ += int64_t{60} * 60 * 1000;
  DaemonCreatedItsVolume(kDaemonSize);
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  EXPECT_EQ(DaemonHealth::kReady, adapter->ServingHealth());
  EXPECT_EQ(at_start, failed->Get());
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(
      0, stats.GetUpDownCounter(OptimizerVolumeState::kFailingSinceMs)->Get());
}

#ifndef _WIN32
TEST_F(DaemonAdapterTest, AnOpenThatFailsSaysWhichPermissionIsWrong) {
  // The library reports one I/O error for all three.
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  const GoogleString file = FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize);
  const struct {
    const char* socket;
    mode_t mode;
    OptimizerVolumeProblem problem;
  } kCases[] = {
      {"state6.sock", 0000, OptimizerVolumeProblem::kNoPermission},
      {"state7.sock", 0664, OptimizerVolumeProblem::kOpenToOthers},
      {"state8.sock", 0660, OptimizerVolumeProblem::kCannotOpen}};
  for (const auto& test : kCases) {
    SCOPED_TRACE(test.socket);
    std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
    SimpleStats stats(threads.get());
    OptimizerVolumeState::InitStats(&stats);
    const GoogleString socket_path = SocketPath(test.socket);
    ListeningSocket listener(socket_path);
    ASSERT_TRUE(listener.bound());
    std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
    ASSERT_TRUE(last_abi_ != nullptr);
    adapter->PublishVolumeState(&stats, true);
    last_abi_->open_error = kPsErrIo;
    ASSERT_EQ(0, chmod(file.c_str(), test.mode));
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
    EXPECT_EQ(static_cast<int64_t>(test.problem),
              stats.GetUpDownCounter(OptimizerVolumeState::kReason)->Get());
    EXPECT_EQ(0, chmod(file.c_str(), 0660));
  }
}
#endif  // !_WIN32

TEST_F(DaemonAdapterTest, AFirstOpenWithNoVolumeFileOpensNothing) {
  const GoogleString socket_path = SocketPath("gen25.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;

  ASSERT_EQ(0,
            remove(FakeDaemonAbi::VolumeFileFor(volume_, kDaemonSize).c_str()));
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens) << "it opened with no volume file there";
  EXPECT_TRUE(DaemonAdapter::VolumeFiles(volume_).empty());

  DaemonCreatedItsVolume(kDaemonSize);
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest,
       AFirstOpenBesideALeftOverVolumeOfAnotherSizeStillOpens) {
  // After a resize without a purge the file of the earlier size is still
  // there, and the server starts beside it with a warning.  A worker's
  // first open must work there too: the published size names the file.
  const GoogleString socket_path = SocketPath("gen26.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  DaemonCreatedItsVolume(32ULL << 20);
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, ValuesThatChangeDuringAnOpenAreReadAgain) {
  // The daemon publishes another size, or another directory generation, while
  // this process attaches to the volume of the earlier one.
  const uint64_t kResized = 64ULL << 20;
  const GoogleString socket_path = SocketPath("gen18.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);

  last_abi_->after_open = [this](const GoogleString&) {
    last_abi_->published_generation = DaemonAdapter::kCacheDirGeneration + 1;
  };
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(last_abi_->opens, last_abi_->closes);

  last_abi_->after_open = [this](const GoogleString&) {
    last_abi_->republished_size = kResized;
    DaemonCreatedItsVolume(kResized);
  };
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(last_abi_->opens, last_abi_->closes);

  last_abi_->after_open = nullptr;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(kResized, last_abi_->observed_volume_size);
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AVolumeFileThatAppearsDuringAReopenDoesNotMatter) {
  const GoogleString socket_path = SocketPath("gen19.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int errors = handler_.MessagesOfType(kError);

  last_abi_->after_open = [this](const GoogleString&) {
    DaemonCreatedItsVolume(64ULL << 20);
  };
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
  EXPECT_EQ(kDaemonSize, last_abi_->observed_volume_size);
  EXPECT_EQ(errors, handler_.MessagesOfType(kError));
  EXPECT_EQ(2u, DaemonAdapter::VolumeFiles(volume_).size());
}

#ifndef _WIN32
TEST_F(DaemonAdapterTest, AVolumeFileReplacedDuringAReopenIsOpenedAgain) {
  // Same name before and after the open, but not the same file: the handle
  // may be on the deleted one.
  const GoogleString socket_path = SocketPath("gen20.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;
  const int errors = handler_.MessagesOfType(kError);

  last_abi_->after_open = [this](const GoogleString& name) {
    // Another file under the same name; made beside it and renamed over
    // it, so the two never share a file number.
    const GoogleString other = StrCat(dir_, "/replacement");
    FILE* f = fopen(other.c_str(), "w");
    ASSERT_TRUE(f != nullptr);
    fclose(f);
    ASSERT_EQ(0, rename(other.c_str(), name.c_str()));
  };
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_EQ(errors, handler_.MessagesOfType(kError));
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());

  last_abi_->after_open = nullptr;
  now_ms_ += DaemonAdapter::kRecordCacheMaxBackoffMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 2, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, ADirectoryShapedVolumePathIsNotReopened) {
  // When the configured path is a directory, every file inside it counts as
  // a volume file and none can be named as the daemon's.  A reopen cannot
  // be checked there, so there is none: the old handle goes out of use and
  // the process stops using the cache, with one error line.
  const GoogleString socket_path = SocketPath("gen21.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  const int opens = last_abi_->opens;
  const int errors = handler_.MessagesOfType(kError);

  ASSERT_EQ(0, mkdir(volume_.c_str(), 0700));
  DaemonPublishedGeneration(1);
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens);
  EXPECT_EQ(errors + 1, handler_.MessagesOfType(kError));
  now_ms_ += 1000 * 1000;
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens);
  EXPECT_EQ(errors + 1, handler_.MessagesOfType(kError));
  ASSERT_EQ(0, rmdir(volume_.c_str()));
}
#endif

TEST_F(DaemonAdapterTest, DestroyingAfterCloseRecordCacheDoesNotCloseAgain) {
  const GoogleString socket_path = SocketPath("close5.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCache() != nullptr);

  // The fake is freed with the adapter, so the destructor's behaviour is
  // counted into a test-local counter that outlives it.
  int closes_after_death = 0;
  last_abi_->external_closes = &closes_after_death;
  adapter->CloseRecordCache();
  EXPECT_EQ(1, closes_after_death);
  adapter.reset();
  EXPECT_EQ(1, closes_after_death);
}

// --- the non-opening accessor ------------------------------------------------

TEST_F(DaemonAdapterTest, RecordCacheIfOpenOpensNothingAndTouchesNothing) {
  const GoogleString socket_path = SocketPath("ifopen1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens_after_startup = last_abi_->opens;

  // Nothing is open yet, so a retry would be due for a caller that opens.
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
  EXPECT_EQ(opens_after_startup, last_abi_->opens) << "opened anyway";
  // A following RecordCache() still performs its own open, exactly once:
  // the accessor consumed nothing from the retry bookkeeping.
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, RecordCacheIfOpenReturnsTheOpenHandle) {
  const GoogleString socket_path = SocketPath("ifopen2.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));

  void* cache = adapter->RecordCache();
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(cache, adapter->RecordCacheIfOpen());
}

TEST_F(DaemonAdapterTest, RecordCacheIfOpenIsNullAfterClose) {
  const GoogleString socket_path = SocketPath("ifopen3.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));

  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  adapter->CloseRecordCache();
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
}

TEST_F(DaemonAdapterTest, RecordCacheIfOpenNeverWaitsOnAnOpenInFlight) {
  const GoogleString socket_path = SocketPath("ifopen4.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);

  std::atomic<int> open_gate(0);
  std::atomic<bool> open_reached(false);
  last_abi_->open_gate = &open_gate;
  last_abi_->open_gate_witness = &open_reached;
  std::mutex finished_mutex;
  std::condition_variable finished_cv;
  bool finished = false;
  std::thread opening([&]() { adapter->RecordCache(); });
  // A pure hang guard for the OPEN: releases the gate after 30 s at the
  // latest, or at once when the case is over.  It no longer bounds a
  // measured span: the ordering assertion below catches a call that waits
  // at any host speed, so the guard only exists so a wrongly waiting call
  // (or a stalled one) cannot spin the case into the suite's timeout.
  std::thread watchdog([&]() {
    std::unique_lock<std::mutex> lock(finished_mutex);
    finished_cv.wait_for(lock, std::chrono::seconds(30),
                         [&]() { return finished; });
    open_gate.store(1);
  });
  // Declared AFTER both threads, so it is destroyed first: on every way out
  // of this body -- a fatal assertion included -- it wakes the watchdog,
  // opens the gate and joins both threads, and no joinable thread is ever
  // destroyed.
  struct FinishAndJoin {
    ~FinishAndJoin() {
      {
        std::lock_guard<std::mutex> lock(*mutex);
        *finished = true;
      }
      cv->notify_all();
      gate->store(1);
      opening->join();
      watchdog->join();
    }
    std::mutex* mutex;
    std::condition_variable* cv;
    bool* finished;
    std::atomic<int>* gate;
    std::thread* opening;
    std::thread* watchdog;
  } finish_and_join{&finished_mutex, &finished_cv, &finished,
                    &open_gate,      &opening,     &watchdog};

  // Bounds the WAIT FOR the open: a RecordCache() that returns without ever
  // reaching the fake's open (a backoff window, a closed or given-up
  // adapter) must fail this case, not spin it into the suite's timeout.
  const std::chrono::steady_clock::time_point reached_by =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!open_reached.load() &&
         std::chrono::steady_clock::now() < reached_by) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // A is demonstrably inside the slow open, holding the adapter's mutex.
  ASSERT_TRUE(open_reached.load()) << "the fake's open was never reached";
  void* answer = adapter->RecordCacheIfOpen();
  EXPECT_TRUE(answer == nullptr);
  // Asserted by ordering, not by duration: the call returned while the
  // open was still in flight (only the watchdog or the case's end opens
  // the gate), and a call that waited on the open could not return before
  // the gate opened, so this fails a wrong build at any host speed and
  // passes a right one through any stall short of the 30 s guard.
  EXPECT_EQ(0, open_gate.load())
      << "RecordCacheIfOpen() waited for the in-flight open";
}

TEST_F(DaemonAdapterTest, ARequestPathHandleNeverWaitsOnAnOpenInFlight) {
  const GoogleString socket_path = SocketPath("reqpath1.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);

  std::atomic<int> open_gate(0);
  std::atomic<bool> open_reached(false);
  last_abi_->open_gate = &open_gate;
  last_abi_->open_gate_witness = &open_reached;
  std::mutex finished_mutex;
  std::condition_variable finished_cv;
  bool finished = false;
  std::thread opening([&]() { adapter->RecordCache(); });
  // Bounds the OPEN: releases the gate after 1500 ms at the latest, or at
  // once when the measurement below is over.
  std::thread watchdog([&]() {
    std::unique_lock<std::mutex> lock(finished_mutex);
    finished_cv.wait_for(lock, std::chrono::milliseconds(1500),
                         [&]() { return finished; });
    open_gate.store(1);
  });
  // Declared AFTER both threads, so it is destroyed first: on every way out
  // of this body -- a fatal assertion included -- it wakes the watchdog,
  // opens the gate and joins both threads, and no joinable thread is ever
  // destroyed.
  struct FinishAndJoin {
    ~FinishAndJoin() {
      {
        std::lock_guard<std::mutex> lock(*mutex);
        *finished = true;
      }
      cv->notify_all();
      gate->store(1);
      opening->join();
      watchdog->join();
    }
    std::mutex* mutex;
    std::condition_variable* cv;
    bool* finished;
    std::atomic<int>* gate;
    std::thread* opening;
    std::thread* watchdog;
  } finish_and_join{&finished_mutex, &finished_cv, &finished,
                    &open_gate,      &opening,     &watchdog};

  // Bounds the WAIT FOR the open: a RecordCache() that returns without ever
  // reaching the fake's open (a backoff window, a closed or given-up
  // adapter) must fail this case, not spin it into the suite's timeout.
  const std::chrono::steady_clock::time_point reached_by =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!open_reached.load() &&
         std::chrono::steady_clock::now() < reached_by) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // A is demonstrably inside the slow open, holding the adapter's mutex.
  ASSERT_TRUE(open_reached.load()) << "the fake's open was never reached";
  const std::chrono::steady_clock::time_point start =
      std::chrono::steady_clock::now();
  void* answer = adapter->RecordCacheForRequest();
  const int64_t elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start)
          .count();
  EXPECT_TRUE(answer == nullptr);
  // Only RecordCacheForRequest() is timed, and the bound is its cost plus a
  // full second of headroom: a loaded CI host or a sanitizer build can
  // stall even a call that must not wait (issue #208).
  EXPECT_LT(elapsed_ms, 1000) << elapsed_ms;
}

TEST_F(DaemonAdapterTest, ARequestPathHandleIsTheOpenHandle) {
  const GoogleString socket_path = SocketPath("reqpath2.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);

  void* cache = adapter->RecordCache();
  ASSERT_TRUE(cache != nullptr);
  const int opens = last_abi_->opens;
  EXPECT_EQ(cache, adapter->RecordCacheForRequest());
  EXPECT_EQ(cache, adapter->RecordCacheForRequest());
  EXPECT_EQ(opens, last_abi_->opens) << "a steady-state call opened again";
}

TEST_F(DaemonAdapterTest, ARequestPathHandleOpensWhenNothingIsOpen) {
  // First use keeps its semantics: the request that finds nothing open and
  // no open in flight performs the open itself.
  const GoogleString socket_path = SocketPath("reqpath3.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens_after_startup = last_abi_->opens;

  void* cache = adapter->RecordCacheForRequest();
  EXPECT_TRUE(cache != nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);
  EXPECT_EQ(cache, adapter->RecordCacheIfOpen());
}

TEST_F(DaemonAdapterTest, ARequestPathHandleFollowsAVolumeReplacement) {
  const GoogleString socket_path = SocketPath("reqpath4.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_TRUE(adapter->RecordCacheForRequest() != nullptr);
  const int opens = last_abi_->opens;
  const int closes = last_abi_->closes;

  DaemonPublishedGeneration(1);
  // Inside the check interval nothing has been looked at yet.
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
  EXPECT_EQ(opens, last_abi_->opens);

  // The replacement is seen: the lock is free, so this request reopens on
  // its own thread, and the old handle is set aside, not closed.
  now_ms_ += DaemonAdapter::kVolumeGenerationCheckIntervalMs;
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
  EXPECT_EQ(closes, last_abi_->closes);
  EXPECT_TRUE(adapter->RecordCacheIfOpen() != nullptr);
}

#ifndef _WIN32
// A caller that asks while another thread's look at the generation is in
// flight is not answered from that unfinished look.  The generation file is
// a FIFO here, so the first thread's read waits until the test lets it go:
// the second caller must then find out for itself, and it is never handed
// the handle on the volume the daemon has replaced.  Each thread reads a FIFO
// of its own, because of two readers of one FIFO only one gets the number.
TEST_F(DaemonAdapterTest, ACallerDuringAnotherThreadsLookIsNotHandedAReplacedVolume) {
  const GoogleString socket_path = SocketPath("reqpath9.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  void* const before = adapter->RecordCacheForRequest();
  ASSERT_TRUE(before != nullptr);
  const int opens = last_abi_->opens;

  // The daemon replaced its volume, and this process has been idle since:
  // the next look at the generation is due.
  const GoogleString gen = StrCat(volume_, ".gen");
  unlink(gen.c_str());
  ASSERT_EQ(0, mkfifo(gen.c_str(), 0644));
  now_ms_ += 10 * DaemonAdapter::kVolumeGenerationCheckIntervalMs;

  // Waits until a thread has opened the FIFO, and returns the other end: that
  // thread's read ends when a number is written and the end is closed.  -1
  // when the thread has its answer without a read.
  auto wait_for_reader = [&gen](const std::atomic<bool>& done) {
    int fd = -1;
    while (fd < 0 && !done.load()) {
      fd = open(gen.c_str(), O_WRONLY | O_NONBLOCK);  // Fails without a reader.
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return fd;
  };
  auto answer = [](int fd) {
    if (fd >= 0) {
      EXPECT_EQ(2, write(fd, "1\n", 2));
      close(fd);
    }
  };

  // The first thread starts the look that is due and waits in its read.
  std::atomic<bool> first_done{false};
  void* first_result = before;
  std::thread first([&] {
    first_result = adapter->RecordCacheIfOpen();
    first_done.store(true);
  });
  const int first_read = wait_for_reader(first_done);
  EXPECT_GE(first_read, 0) << "the first look did not wait";
  EXPECT_EQ(0, unlink(gen.c_str()));
  EXPECT_EQ(0, mkfifo(gen.c_str(), 0644));

  // The second caller, while that read is still in flight.  It reads for
  // itself, so it waits too: it does not answer from the first thread's
  // unfinished look.
  std::atomic<bool> second_done{false};
  void* second_result = before;
  std::thread second([&] {
    second_result = adapter->RecordCacheIfOpen();
    second_done.store(true);
  });
  const int second_read = wait_for_reader(second_done);
  EXPECT_GE(second_read, 0)
      << "a caller answered while another thread's look was in flight";

  // Every later read finds an ordinary file.
  EXPECT_EQ(0, unlink(gen.c_str()));
  DaemonPublishedGeneration(1);
  answer(first_read);
  answer(second_read);
  first.join();
  second.join();
  EXPECT_TRUE(first_result == nullptr);
  EXPECT_TRUE(second_result == nullptr)
      << "a caller was handed the handle on the replaced volume while "
         "another thread's look at the generation was in flight";
  // Nothing was opened by the accessor that only reports; the next request
  // opens the new volume.
  EXPECT_EQ(opens, last_abi_->opens);
  EXPECT_TRUE(adapter->RecordCacheForRequest() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}
#endif  // !_WIN32

TEST_F(DaemonAdapterTest, ARequestPathHandleIsNullOutsideReady) {
  DaemonAdapter unconfigured("", "", &handler_);
  EXPECT_TRUE(unconfigured.RecordCacheForRequest() == nullptr);

  library_available_ = false;
  const GoogleString socket_path = SocketPath("reqpath5.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
}

TEST_F(DaemonAdapterTest, RecordCacheIfOpenIsNullOutsideReady) {
  // Not configured at all.
  DaemonAdapter unconfigured("", "", &handler_);
  EXPECT_TRUE(unconfigured.RecordCacheIfOpen() == nullptr);

  // Configured but unavailable: health never reaches kReady, so there is no
  // handle to report.
  library_available_ = false;
  const GoogleString socket_path = SocketPath("ifopen5.sock");
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(adapter->RecordCacheIfOpen() == nullptr);
}

TEST_F(DaemonAdapterTest, TheIfOpenFactoryNeverOpensAndTheIfReadyOneOpens) {
  const GoogleString socket_path = SocketPath("ifopen6.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  DaemonRecordRequest request;
  HttpOptions http_options;
  MockTimer timer(new NullMutex, 0);
  const int opens_after_startup = last_abi_->opens;

  EXPECT_TRUE(MakeDaemonIproRecorderIfOpen(adapter.get(), request, http_options,
                                           &timer, &handler_) == nullptr);
  EXPECT_EQ(opens_after_startup, last_abi_->opens) << "the factory opened";

  std::unique_ptr<IproRecorder> ready_recorder(MakeDaemonIproRecorderIfReady(
      adapter.get(), request, http_options, &timer, &handler_));
  EXPECT_TRUE(ready_recorder != nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);

  // With the handle open, both factories build a recorder, and neither opens
  // again.
  std::unique_ptr<IproRecorder> open_recorder(MakeDaemonIproRecorderIfOpen(
      adapter.get(), request, http_options, &timer, &handler_));
  EXPECT_TRUE(open_recorder != nullptr);
  std::unique_ptr<IproRecorder> ready_recorder2(MakeDaemonIproRecorderIfReady(
      adapter.get(), request, http_options, &timer, &handler_));
  EXPECT_TRUE(ready_recorder2 != nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);

  // A response to a request that said no-store is not recorded.
  DaemonRecordRequest no_store = request;
  no_store.request_properties.has_no_store = true;
  EXPECT_TRUE(MakeDaemonIproRecorderIfOpen(adapter.get(), no_store,
                                           http_options, &timer,
                                           &handler_) == nullptr);
  EXPECT_TRUE(MakeDaemonIproRecorderIfReady(adapter.get(), no_store,
                                            http_options, &timer,
                                            &handler_) == nullptr);
}

TEST_F(DaemonAdapterTest, TheIfOpenServeFactoryNeverOpensAndNeedsAHandle) {
  const GoogleString socket_path = SocketPath("serveifopen.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens_after_startup = last_abi_->opens;
  const int64 readers_before = DaemonServeReadersConstructed();

  // (a) No handle open: nullptr, no reader constructed, no open performed.
  EXPECT_TRUE(MakeDaemonServeReaderIfOpen(adapter.get()) == nullptr);
  EXPECT_EQ(readers_before, DaemonServeReadersConstructed());
  EXPECT_EQ(opens_after_startup, last_abi_->opens) << "the factory opened";

  // (b) With the handle open: a reader, constructed +1, still just the one
  // open (the explicit RecordCache(), which is not the factory's doing).
  ASSERT_TRUE(adapter->RecordCache() != nullptr);
  std::unique_ptr<DaemonServeReader> reader(
      MakeDaemonServeReaderIfOpen(adapter.get()));
  EXPECT_TRUE(reader != nullptr);
  EXPECT_EQ(readers_before + 1, DaemonServeReadersConstructed());
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);

  // (d) After the close: nullptr again, and no new reader.  The reader goes
  // first: a close comes after the last reader is destroyed.
  reader.reset();
  adapter->CloseRecordCache();
  EXPECT_TRUE(MakeDaemonServeReaderIfOpen(adapter.get()) == nullptr);
  EXPECT_EQ(readers_before + 1, DaemonServeReadersConstructed());
}

TEST_F(DaemonAdapterTest, TheIfOpenServeFactoryNeedsTheReadyVerdict) {
  // (c) Health not ready and no handle: nullptr.  These two adapters never
  // held a handle, so the handle check alone would refuse them too; the case
  // that pins the health check itself is the next test.
  DaemonAdapter unconfigured("", "", &handler_);
  EXPECT_TRUE(MakeDaemonServeReaderIfOpen(&unconfigured) == nullptr);

  const GoogleString socket_path = SocketPath("serveifopen-dead.sock");
  DaemonCreatedItsVolume(kDaemonSize);
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  EXPECT_TRUE(MakeDaemonServeReaderIfOpen(adapter.get()) == nullptr);
}

TEST_F(DaemonAdapterTest,
       TheIfOpenServeFactoryNeedsTheReadyVerdictEvenWithAHandle) {
  // (c) proper.  A startup check that runs again drops the verdict on entry
  // and leaves the published handle alone, so "a handle with no ready
  // verdict" is a state the adapter can be in.  The factory must refuse it.
  const GoogleString socket_path = SocketPath("serveifopen-drop.sock");
  std::unique_ptr<DaemonAdapter> adapter;
  {
    ListeningSocket listener(socket_path);
    ASSERT_TRUE(listener.bound());
    adapter.reset(ReadyAdapter(socket_path));
    ASSERT_TRUE(adapter->RecordCache() != nullptr);
  }  // The socket goes away.
  DaemonAdapter::ResetSocketVerdictsForTesting();
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(adapter->RecordCacheIfOpen() != nullptr)
      << "the handle is still published";
  const int64 readers_before = DaemonServeReadersConstructed();
  EXPECT_TRUE(MakeDaemonServeReaderIfOpen(adapter.get()) == nullptr);
  EXPECT_EQ(readers_before, DaemonServeReadersConstructed());
}

TEST_F(DaemonAdapterTest, TheIfReadyServeFactoryOpens) {
  // The IfReady side of the shared helper: with no handle it performs the
  // open (one more than startup's) and builds the reader.
  const GoogleString socket_path = SocketPath("serveifready.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens_after_startup = last_abi_->opens;
  const int64 readers_before = DaemonServeReadersConstructed();

  std::unique_ptr<DaemonServeReader> reader(
      MakeDaemonServeReaderIfReady(adapter.get()));
  EXPECT_TRUE(reader != nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);
  EXPECT_EQ(readers_before + 1, DaemonServeReadersConstructed());

  // A second call with the handle already open builds another reader and
  // does not open again.
  std::unique_ptr<DaemonServeReader> reader2(
      MakeDaemonServeReaderIfReady(adapter.get()));
  EXPECT_TRUE(reader2 != nullptr);
  EXPECT_EQ(opens_after_startup + 1, last_abi_->opens);
  EXPECT_EQ(readers_before + 2, DaemonServeReadersConstructed())
      << "the second call must build its own reader";
}

TEST_F(DaemonAdapterTest, TheIfReadyServeFactoryNeedsTheReadyVerdict) {
  DaemonAdapter unconfigured("", "", &handler_);
  EXPECT_TRUE(MakeDaemonServeReaderIfReady(&unconfigured) == nullptr);

  // With the verdict dropped after a handle was opened, the opening factory
  // refuses too, builds nothing and opens nothing.
  const GoogleString socket_path = SocketPath("serveifready-drop.sock");
  std::unique_ptr<DaemonAdapter> adapter;
  {
    ListeningSocket listener(socket_path);
    ASSERT_TRUE(listener.bound());
    adapter.reset(ReadyAdapter(socket_path));
    ASSERT_TRUE(adapter->RecordCache() != nullptr);
  }
  DaemonAdapter::ResetSocketVerdictsForTesting();
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kUnavailable, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens_before = last_abi_->opens;
  const int64 readers_before = DaemonServeReadersConstructed();
  EXPECT_TRUE(MakeDaemonServeReaderIfReady(adapter.get()) == nullptr);
  EXPECT_EQ(opens_before, last_abi_->opens) << "the factory opened";
  EXPECT_EQ(readers_before, DaemonServeReadersConstructed());
}

// --- the RAM tier -----------------------------------------------------------

TEST_F(DaemonAdapterTest, VolumeIsOpenedWithTheRamTierOff) {
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("ram.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  ASSERT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_TRUE(last_abi_ != nullptr);
  ASSERT_EQ(1, last_abi_->opens);
  // The fake offers an 8 MiB tier, so inheriting the peer's default would fail
  // this rather than pass it by luck.
  EXPECT_EQ(0u, last_abi_->observed_ram_cache_size);
}

TEST_F(DaemonAdapterTest, InheritedSizingForcesTheRamTierOffEvenOnRefusal) {
  PsCacheConfig config;
  memset(&config, 0, sizeof(config));
  config.ram_cache_size = 64 << 20;
  EXPECT_FALSE(DaemonAdapter::ApplyInheritedSizing(&config, 0));
  EXPECT_EQ(0u, config.ram_cache_size);
}

TEST_F(DaemonAdapterTest, InheritedSizingRefusesAnUnknownSize) {
  PsCacheConfig config;
  memset(&config, 0, sizeof(config));
  config.volume_size = 12345;
  EXPECT_FALSE(DaemonAdapter::ApplyInheritedSizing(&config, 0));
  EXPECT_NE(0u, config.volume_size) << "0 was substituted as a size";
  EXPECT_TRUE(DaemonAdapter::ApplyInheritedSizing(&config, kDaemonSize));
  EXPECT_EQ(kDaemonSize, config.volume_size);
}

TEST_F(DaemonAdapterTest, TheRamTierMirrorIsZero) {
  EXPECT_EQ(0u, DaemonAdapter::kMirroredRamCacheSizeBytes);
}

// --- the config-init buffer -------------------------------------------------

TEST_F(DaemonAdapterTest, TheConfigInitBufferIsLargerThanTheStruct) {
  // The peer's plain initializer writes ITS struct's worth before anything
  // here can check the size it stamped, so the only protection against a
  // daemon whose struct has grown is slack the module allocated.
  EXPECT_GT(kCacheConfigProbeBytes, sizeof(PsCacheConfig));
}

TEST_F(DaemonAdapterTest, AGrownPeerStructDoesNotEscapeTheBuffer) {
  // A future daemon whose struct is bigger than this build's, using the
  // size-UNAWARE initializer: it writes past sizeof(PsCacheConfig), and must
  // still land inside what this module owns.
  sized_init_ = false;
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("grown.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());

  // The peer's struct is bigger than this build's, so its size-unaware
  // initializer writes past sizeof(PsCacheConfig). Chosen to overrun the bare
  // struct while still landing inside the probe buffer -- which is the whole
  // property. Under ASan this is the case that would report a stack overflow
  // if the adapter ever handed the initializer a bare struct.
  grown_struct_bytes_ = sizeof(PsCacheConfig) * 3;
  ASSERT_GT(grown_struct_bytes_, sizeof(PsCacheConfig));
  ASSERT_LE(grown_struct_bytes_, kCacheConfigProbeBytes);

  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  ASSERT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_TRUE(last_abi_ != nullptr);
  // The peer genuinely wrote past a bare struct. Nothing here catches the
  // overrun by inspection -- ASan does, by reporting a stack-buffer-overflow
  // on this test if the adapter ever passes storage that is merely
  // sizeof(PsCacheConfig). This assertion is what stops the case going quiet
  // if the fake is later changed to write less.
  EXPECT_GT(last_abi_->observed_write_bytes, sizeof(PsCacheConfig))
      << "the fake did not overrun the bare struct, so this proved nothing";
}

// --- the volume-open lock (#226) ---------------------------------------------
//
// The processes of one web server open the volume one after another.  The
// cases here pin the waiting policy of each caller, the degrades, the
// cross-process claim, and the lock's side file staying out of every volume
// scan.

TEST_F(DaemonAdapterTest, AConcurrentStartupMirrorWaitsForTheOther) {
  // The IIS shape: every w3wp runs its own start-up check, so two of them
  // can run at once (web gardens, overlapped recycles).  A's
  // check is parked inside its open, holding the lock from before its first
  // scan; B's check on a second thread cannot reach its own open until A is
  // done.  Nothing listens on the socket, so neither is ever kReady.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("twochecks.sock");
  std::atomic<bool> parked(false);
  std::atomic<bool> release(false);
  fake_after_open_ = [&parked, &release](const GoogleString&) {
    parked.store(true);
    while (!release.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };
  std::unique_ptr<DaemonAdapter> adapter_a(MakeAdapter(socket_path));
  std::thread starter_a([&]() {
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter_a->StartupCheck());
  });
  ReleaseAndJoin join_a{&release, &starter_a};
  ASSERT_TRUE(WaitFor(&parked, 5000)) << "A's check never reached its open";
  FakeDaemonAbi* abi_a = nullptr;
  {
    std::lock_guard<std::mutex> lock(abi_loader_mutex_);
    abi_a = last_abi_;
  }
  ASSERT_TRUE(abi_a != nullptr);
  ASSERT_EQ(1, abi_a->opens);

  // B's start-up check runs on a second thread and cannot get past the
  // lock.  While A is parked, B's opens are zero whatever B's scheduling
  // (a B that has not reached the lock yet also opens nothing); a B that
  // got through would be the regression.
  fake_after_open_ = nullptr;
  std::unique_ptr<DaemonAdapter> adapter_b(MakeAdapter(socket_path));
  std::atomic<bool> b_finished(false);
  DaemonStartupStatus b_status = DaemonStartupStatus::kOk;
  std::thread starter_b([&]() {
    b_status = adapter_b->StartupCheck();
    b_finished.store(true);
  });
  ReleaseAndJoin join_b{&release, &starter_b};
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  FakeDaemonAbi* abi_b = nullptr;
  {
    std::lock_guard<std::mutex> lock(abi_loader_mutex_);
    abi_b = last_abi_;
  }
  ASSERT_TRUE(abi_b != nullptr);
  EXPECT_EQ(0, abi_b->opens) << "B's check ran beside A's";
  EXPECT_FALSE(b_finished.load());

  release.store(true);
  starter_a.join();
  starter_b.join();
  EXPECT_EQ(DaemonStartupStatus::kOk, b_status);
  EXPECT_NE(DaemonHealth::kReady, adapter_b->health());
  EXPECT_EQ(1, abi_b->opens) << "B's own check never ran";
  EXPECT_EQ(1u, DaemonAdapter::VolumeFiles(volume_).size());
}

TEST_F(DaemonAdapterTest, AStartupMirrorThatCannotTakeTheLockIsRetryable) {
  // The start-up wait is bounded: five seconds, on the injected clock, so
  // the wait costs the case a few poll intervals rather than five real
  // seconds.  The verdict is the retryable "not running yet" one, nothing
  // is opened, and the serving recheck recovers the arm once the holder is
  // gone.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("lockwait.sock");
  std::atomic<bool> parked(false);
  std::atomic<bool> release(false);
  fake_after_open_ = [&parked, &release](const GoogleString&) {
    parked.store(true);
    while (!release.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };
  std::unique_ptr<DaemonAdapter> adapter_a(MakeAdapter(socket_path));
  std::thread starter_a([&]() {
    EXPECT_EQ(DaemonStartupStatus::kOk, adapter_a->StartupCheck());
  });
  ReleaseAndJoin join_a{&release, &starter_a};
  ASSERT_TRUE(WaitFor(&parked, 5000)) << "A's check never reached its open";

  fake_after_open_ = nullptr;
  std::unique_ptr<DaemonAdapter> adapter_b(MakeAdapter(socket_path));
  // Each clock read advances the virtual clock by two seconds, so B's
  // five-second start-up wait ends after three poll intervals.
  adapter_b->set_monotonic_clock([this]() {
    now_ms_ += 2000;
    return now_ms_;
  });
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter_b->StartupCheck());
  EXPECT_EQ(DaemonHealth::kUnavailable, adapter_b->health());
  EXPECT_TRUE(adapter_b->unavailable_is_retryable());
  {
    std::lock_guard<std::mutex> lock(abi_loader_mutex_);
    ASSERT_TRUE(last_abi_ != nullptr);
    EXPECT_EQ(0, last_abi_->opens) << "B opened while A held the lock";
  }
  EXPECT_NE(GoogleString::npos,
            DumpedMessages().find("another process of this server is opening"))
      << DumpedMessages();

  release.store(true);
  starter_a.join();

  // The retryable promise, kept: once the holder is gone and the interval
  // elapses, the recheck recovers the arm (RecordCache() then performs the
  // checked open on the recovered state, under the lock).
  adapter_b->set_monotonic_clock([this]() { return now_ms_; });
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  now_ms_ += DaemonAdapter::kUnavailableRetryIntervalMs + 1000;
  EXPECT_EQ(DaemonHealth::kReady, adapter_b->ServingHealth());
}

TEST_F(DaemonAdapterTest, ABusyOpenLockIsQuiet) {
  // Twenty busy tries: no open, no line, and no attempt of the schedule
  // spent.  The open that succeeds once the lock is free is the proof the
  // counter never moved: twenty real attempts would long since have given
  // up for good (the schedule holds twelve).
  const GoogleString socket_path = SocketPath("busyquiet.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;
  const GoogleString dump_before = DumpedMessages();

  DaemonAdapter::VolumeOpenLockSlot holder;
  ASSERT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &holder));
  for (int i = 0; i < 20; ++i) {
    EXPECT_TRUE(adapter->RecordCache() == nullptr);
  }
  EXPECT_EQ(opens, last_abi_->opens) << "an open ran under a held lock";
  EXPECT_EQ(dump_before.size(), DumpedMessages().size()) << DumpedMessages();

  holder.reset();
  now_ms_ += DaemonAdapter::kVolumeOpenLockBusyRetryMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, AWorkerStartOpenWaitsForTheOpenLock) {
  // The worker-start open meets a held lock, waits, and opens once the
  // holder lets go inside the budget.
  const GoogleString socket_path = SocketPath("startwait.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;

  DaemonAdapter::VolumeOpenLockSlot holder;
  ASSERT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &holder));
  std::atomic<bool> done(false);
  void* handle = nullptr;
  std::thread opener([&]() {
    handle = adapter->RecordCacheAtWorkerStart();
    done.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_FALSE(done.load()) << "the open did not wait for the held lock";
  holder.reset();
  opener.join();
  EXPECT_TRUE(handle != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, ARequestPathOpenStillAnswersAtOnceOnABusyLock) {
  const GoogleString socket_path = SocketPath("reqnowait.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;

  DaemonAdapter::VolumeOpenLockSlot holder;
  ASSERT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &holder));
  const auto start = std::chrono::steady_clock::now();
  EXPECT_TRUE(adapter->RecordCacheForRequest() == nullptr);
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_LT(std::chrono::steady_clock::now() - start,
            std::chrono::milliseconds(1000));
  EXPECT_EQ(opens, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, AnUnsupportedOpenLockFallsBackToTodaysOpen) {
  // A filesystem with no usable lock (some NFS mounts; a cache directory
  // the lock file cannot be created in): the open proceeds exactly as it
  // did before the lock existed, with one info line per PROCESS -- so a
  // second adapter's start-up and serving opens say nothing more.
  DaemonAdapter::SetVolumeOpenLockDisabledForTesting(true);
  const GoogleString socket_path = SocketPath("nolock.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(ReadyAdapter(socket_path));
  ASSERT_TRUE(last_abi_ != nullptr);
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo)) << Messages();
  EXPECT_NE(GoogleString::npos, Messages().find("cannot coordinate"))
      << Messages();

  const GoogleString socket_path_b = SocketPath("nolock2.sock");
  ListeningSocket listener_b(socket_path_b);
  ASSERT_TRUE(listener_b.bound());
  std::unique_ptr<DaemonAdapter> second(ReadyAdapter(socket_path_b));
  EXPECT_TRUE(second->RecordCache() != nullptr);
  EXPECT_EQ(1, handler_.MessagesOfType(kInfo))
      << "the note is once per process, not once per adapter";
}

TEST_F(DaemonAdapterTest, TheOpenLockConflictsInsideOneProcessAndReleases) {
  // Unit coverage of the helper and the lock's shape rules.  flock (and
  // LockFileEx) conflict between two opens of one directory, not only
  // between processes -- that is what serializes two adapters of one
  // process.  The lock follows the VOLUME PATH's directory: a stem locks
  // its parent, a directory-shaped path locks itself.
  DaemonAdapter::VolumeOpenLockSlot first;
  ASSERT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &first));
  DaemonAdapter::VolumeOpenLockSlot second;
  EXPECT_FALSE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &second))
      << "a second open in this process took the same lock";

  first.reset();
  DaemonAdapter::VolumeOpenLockSlot third;
  EXPECT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &third))
      << "the lock did not release with its slot";

  // A different directory is a different lock ...
  const GoogleString shaped = StrCat(dir_, "/shaped");
  MakeDirLike(shaped);
  DaemonAdapter::VolumeOpenLockSlot shaped_slot;
  EXPECT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(shaped, &shaped_slot))
      << "a directory-shaped path could not lock its own directory";
  // ... and a stem inside that directory locks the same directory the
  // directory-shaped path did: its parent.
  DaemonAdapter::VolumeOpenLockSlot inner;
  EXPECT_FALSE(DaemonAdapter::HoldVolumeOpenLockForTesting(
      StrCat(shaped, "/inner"), &inner))
      << "a stem did not lock its parent directory";
  RemoveDirLike(shaped);
}

TEST_F(DaemonAdapterTest, TheLockFileIsNeverAVolumeFile) {
  // The lock's side file must never count as a volume.  On Windows the
  // lock itself creates it; on POSIX the lock is the directory and the
  // file is staged by hand to exercise the same skip.  Two shapes: a
  // directory-shaped configured path, where every regular file inside
  // counts and an unskipped lock file would read as a second cache; and
  // the stem shape.
  const GoogleString shaped = StrCat(dir_, "/dirvol");
  MakeDirLike(shaped);
  const GoogleString shaped_volume =
      FakeDaemonAbi::VolumeFileFor(shaped, kDaemonSize);
  FILE* f = fopen(shaped_volume.c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);
  DaemonAdapter::VolumeOpenLockSlot shaped_slot;
#ifdef _WIN32
  // Taking the lock creates the file for real on this platform.
  ASSERT_TRUE(
      DaemonAdapter::HoldVolumeOpenLockForTesting(shaped, &shaped_slot));
#else
  f = fopen(StrCat(shaped, "/", kOpenLockFileName).c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);
#endif
  const std::vector<GoogleString> shaped_files =
      DaemonAdapter::VolumeFiles(shaped);
  ASSERT_EQ(1u, shaped_files.size()) << JoinCollection(shaped_files, ", ");
  EXPECT_EQ(GoogleString::npos, shaped_files[0].find(kOpenLockFileName))
      << JoinCollection(shaped_files, ", ");
#ifdef _WIN32
  shaped_slot.reset();
#endif

  // The stem shape (on Windows the adapter's own start-up check creates the
  // real lock file; on POSIX it is staged).
#ifndef _WIN32
  f = fopen(StrCat(dir_, "/", kOpenLockFileName).c_str(), "a");
  ASSERT_TRUE(f != nullptr);
  fclose(f);
#endif
  DaemonCreatedItsVolume(64ULL << 20);
  const GoogleString socket_path = SocketPath("lockfile.sock");
  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  const std::vector<GoogleString> files = DaemonAdapter::VolumeFiles(volume_);
  EXPECT_EQ(1u, files.size()) << JoinCollection(files, ", ");
  const GoogleString lock_beside = StrCat(dir_, "/", kOpenLockFileName);
  FILE* lock_file = fopen(lock_beside.c_str(), "r");
  ASSERT_TRUE(lock_file != nullptr) << "the lock file was removed";
  fclose(lock_file);

  // Cleanup the fixture's skips do not know about: the lock file beside
  // the stem is not in any VolumeFiles() listing, and the shaped
  // directory is not the fixture's own.
  remove(shaped_volume.c_str());
  remove(StrCat(shaped, "/", kOpenLockFileName).c_str());
  RemoveDirLike(shaped);
  remove(lock_beside.c_str());
}

#ifndef _WIN32  // fork()/waitpid(): the lock's cross-process claim
TEST_F(DaemonAdapterTest, TheOpenLockHoldsAcrossProcesses) {
  // The lock is a flock on the cache directory, so the claim to pin is
  // between two real processes, not only two threads.  The parent stays
  // single-threaded and creates no adapter before the fork (the Cyclone
  // cache tests' rule: nothing live is forked); the child takes the lock
  // and says so over a pipe; the parent's serving open cannot run until
  // the child lets go.
  DaemonCreatedItsVolume(kDaemonSize);
  const GoogleString socket_path = SocketPath("forkopen.sock");
  int go[2];
  int held[2];
  ASSERT_EQ(0, pipe(go));
  ASSERT_EQ(0, pipe(held));
  const pid_t pid = fork();
  ASSERT_NE(-1, pid);
  if (pid == 0) {
    // CHILD: static calls and pipe syscalls only -- no adapter, no
    // threads, nothing of the fixture.
    close(go[1]);
    close(held[0]);
    char signal = 0;
    if (read(go[0], &signal, 1) != 1) _exit(3);
    DaemonAdapter::VolumeOpenLockSlot slot;
    if (!DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &slot)) {
      _exit(4);
    }
    if (write(held[1], "h", 1) != 1) _exit(5);
    if (read(go[0], &signal, 1) != 1) _exit(6);
    slot.reset();
    _exit(0);
  }
  close(go[0]);
  close(held[1]);
  // On any early exit of this test, signal the child and reap it: a child
  // left holding the lock would hang the next test's start-up check.
  struct ChildGuard {
    pid_t pid;
    int* go_write;
    int* held_read;
    bool reaped = false;
    ~ChildGuard() {
      if (!reaped) {
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
      }
      close(*go_write);
      close(*held_read);
    }
  } guard{pid, &go[1], &held[0]};

  ListeningSocket listener(socket_path);
  ASSERT_TRUE(listener.bound());
  std::unique_ptr<DaemonAdapter> adapter(MakeAdapter(socket_path));
  EXPECT_EQ(DaemonStartupStatus::kOk, adapter->StartupCheck());
  ASSERT_EQ(DaemonHealth::kReady, adapter->health());
  ASSERT_TRUE(last_abi_ != nullptr);
  const int opens = last_abi_->opens;  // the start-up check's

  ASSERT_EQ(1, write(go[1], "g", 1));
  char signal = 0;
  ASSERT_EQ(1, read(held[0], &signal, 1));  // the child holds the lock

  const GoogleString dump_before = DumpedMessages();
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens)
      << "the open ran while another process held the lock";
  EXPECT_EQ(dump_before.size(), DumpedMessages().size())
      << "the busy try printed a line";
  // Inside the quiet window: still nothing.
  EXPECT_TRUE(adapter->RecordCache() == nullptr);
  EXPECT_EQ(opens, last_abi_->opens);

  ASSERT_EQ(1, write(go[1], "r", 1));
  int status = 0;
  ASSERT_EQ(pid, waitpid(pid, &status, 0));
  guard.reaped = true;
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(0, WEXITSTATUS(status));
  now_ms_ += DaemonAdapter::kVolumeOpenLockBusyRetryMs;
  EXPECT_TRUE(adapter->RecordCache() != nullptr);
  EXPECT_EQ(opens + 1, last_abi_->opens);
}

TEST_F(DaemonAdapterTest, AReleasedOpenLockCanBeTakenByAForkedChild) {
  // Acquiring and releasing happen inside one call, so a forked child
  // never inherits a held lock: a parent that took and released the lock
  // leaves a child that can take it.
  DaemonAdapter::VolumeOpenLockSlot slot;
  ASSERT_TRUE(DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &slot));
  slot.reset();

  int result[2];
  ASSERT_EQ(0, pipe(result));
  const pid_t pid = fork();
  ASSERT_NE(-1, pid);
  if (pid == 0) {
    close(result[0]);
    DaemonAdapter::VolumeOpenLockSlot child_slot;
    const char took =
        DaemonAdapter::HoldVolumeOpenLockForTesting(volume_, &child_slot) ? 1
                                                                          : 0;
    if (write(result[1], &took, 1) != 1) _exit(9);
    _exit(0);  // the slot releases at exit
  }
  close(result[1]);
  char took = 0;
  ASSERT_EQ(1, read(result[0], &took, 1));
  int status = 0;
  ASSERT_EQ(pid, waitpid(pid, &status, 0));
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(0, WEXITSTATUS(status));
  EXPECT_EQ(1, took) << "the child could not take the lock the parent released "
                        "before the fork";
  close(result[0]);
}
#endif  // !_WIN32

// --- the REAL loader ---------------------------------------------------------
//
// Everything above injects a loader, so none of it executes LoadDaemonAbi:
// not the symbol binding, not the version gate, and not the layout handshake.
// These drive the real thing against a real shared object.

class LoadDaemonAbiTest : public testing::Test {
 protected:
  void SetUp() override {
    // Each case sets what it needs; start from a known state so a leftover
    // from a previous case cannot make a later one pass.
    for (const char* v :
         {"PS_STUB_MAJOR", "PS_STUB_MINOR", "PS_STUB_STRUCT_SIZE",
          "PS_STUB_SCRIBBLE", "PS_STUB_VOLUME_SIZE", "PS_STUB_GENERATION"}) {
      unsetenv(v);
    }
  }

  static GoogleString StubPath(const GoogleString& name) {
    return StubLibraryPath(name.c_str());
  }

  GoogleString error_;
};

TEST_F(LoadDaemonAbiTest, LoadsAWellBehavedLibrary) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_EQ(kRequiredAbiMajor, abi->VersionMajor());
  EXPECT_TRUE(abi->HasSizedCacheConfigInit());
  EXPECT_TRUE(abi->PublishesVolumeSize());
}

TEST_F(LoadDaemonAbiTest, TheSizedInitializerIsToldThisBuildsStructSize) {
  // The defect this pins: handing the sized spelling the size of the probe
  // BUFFER makes it describe a struct the caller does not have, and the
  // handshake then rejects every library that implements the contract
  // correctly -- so no daemon version can ever be usable.
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;

  alignas(std::max_align_t) unsigned char storage[kCacheConfigProbeBytes];
  memset(storage, kCacheConfigProbeCanary, sizeof(storage));
  PsCacheConfig* config = reinterpret_cast<PsCacheConfig*>(storage);
  abi->CacheConfigInit(config);
  EXPECT_EQ(sizeof(PsCacheConfig), config->struct_size);
}

TEST_F(LoadDaemonAbiTest, LoadsALibraryWithoutTheSizedInitializer) {
  // An older daemon package. It must still load: the sized initializer is an
  // optional improvement, not a requirement.
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_unsized.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_FALSE(abi->HasSizedCacheConfigInit());
}

TEST_F(LoadDaemonAbiTest, BindsTheGenerationReaderWhenPresent) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_TRUE(abi->PublishesGeneration());
  EXPECT_EQ(DaemonAdapter::kCacheDirGeneration,
            abi->SharedConfigGeneration("/unused"));
  EXPECT_TRUE(abi->HasCacheAttach());
  setenv("PS_STUB_GENERATION", "1", 1);
  EXPECT_EQ(1u, abi->SharedConfigGeneration("/unused"));
}

#ifndef _WIN32
// The library starts threads in this call, which must take no signal of the
// server. One that arrives during the call is handled after it, whether the
// attach succeeds or not.
TEST_F(LoadDaemonAbiTest, ASignalDuringAnAttachIsHandledAfterIt) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  static volatile sig_atomic_t handled = 0;
  struct sigaction action = {};
  action.sa_handler = [](int) { handled = handled + 1; };
  struct sigaction saved;
  ASSERT_EQ(0, sigaction(SIGTERM, &action, &saved));
  setenv("PS_STUB_ATTACH_RAISE", IntegerToString(SIGTERM).c_str(), 1);
  void* cache = nullptr;
  const int attached = abi->CacheAttach(nullptr, 1, &cache);
  const int handled_after_one = handled;
  const GoogleString pending_one = getenv("PS_STUB_ATTACH_PENDING");
  // Without a place for the handle the attach fails.
  const int refused = abi->CacheAttach(nullptr, 1, nullptr);
  const int handled_after_two = handled;
  const GoogleString pending_two = getenv("PS_STUB_ATTACH_PENDING");
  unsetenv("PS_STUB_ATTACH_RAISE");
  unsetenv("PS_STUB_ATTACH_PENDING");
  sigaction(SIGTERM, &saved, nullptr);
  EXPECT_EQ(kPsOk, attached);
  EXPECT_EQ("1", pending_one);
  EXPECT_EQ(1, handled_after_one);
  EXPECT_NE(kPsOk, refused);
  EXPECT_EQ("1", pending_two);
  EXPECT_EQ(2, handled_after_two);
}
#endif  // _WIN32

TEST_F(LoadDaemonAbiTest, LoadsALibraryWithoutTheGenerationReader) {
  // A pre-H1 daemon package exports no cache_dir_generation reader. It must
  // still load: the generation is bound OPTIONALLY, and its absence is the
  // adapter's legacy-layout case, not a refusal.
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_no_generation.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_FALSE(abi->PublishesGeneration());
  EXPECT_FALSE(abi->HasCacheAttach());
  void* cache = nullptr;
  EXPECT_EQ(kPsErrInvalidArg, abi->CacheAttach(nullptr, 1, &cache));
  EXPECT_EQ(0u, abi->SharedConfigGeneration("/unused"));
}

TEST_F(LoadDaemonAbiTest, ALibraryOlderThanTheHtmlPolicyStillLoads) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_FALSE(abi->PublishesHtmlStorePolicy());
  EXPECT_EQ(nullptr, abi->HtmlStoreReasonName(0));
  size_t len = 0;
  EXPECT_EQ(-1, abi->HtmlDecisionFormat(nullptr, nullptr, 0, nullptr, 0, &len));
}

TEST_F(LoadDaemonAbiTest, BindsTheHtmlPolicyWhenPresent) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_html_policy.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_TRUE(abi->PublishesHtmlStorePolicy());
  EXPECT_STREQ("none", abi->HtmlStoreReasonName(0));
}

TEST_F(LoadDaemonAbiTest, BindsTheLastErrorReporterWhenPresent) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  ASSERT_TRUE(abi->LastErrorMessage() != nullptr);
  EXPECT_STREQ("stub reason", abi->LastErrorMessage());
}

TEST_F(LoadDaemonAbiTest, LoadsALibraryWithoutTheLastErrorReporter) {
  // A daemon package from before the per-failure explanation was published.
  // Bound OPTIONALLY, so it must still load; the whole cost of its absence is
  // that an error line carries the error class alone -- which is the line
  // this module emitted before the reporter existed.
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_no_last_error.so"), &error_));
  ASSERT_TRUE(abi != nullptr) << error_;
  EXPECT_TRUE(abi->LastErrorMessage() == nullptr);
}

TEST_F(LoadDaemonAbiTest, RefusesAMismatchedMajorVersion) {
  setenv("PS_STUB_MAJOR", "2", 1);
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("API")) << error_;
}

TEST_F(LoadDaemonAbiTest, RefusesAMinorBelowTheFloor) {
  // The floor is a REFUSAL, not a degrade, and this is the case that says so.
  // A daemon one minor short does not RESERVE the flag bit the record arm
  // stamps and the serve arm falls through on, and there is no safe answer for
  // that: the byte's unknown bits ride through verbatim, so this module would
  // be the only thing that believed 0x08 meant anything while some later 1.x
  // could allocate it for something else. The minor below THAT is missing the
  // store-side `Vary: Accept` predicate, whose absence is the
  // silent-wrong-bytes outcome. Either way the library is refused at startup,
  // in the operator's log, rather than used with one rule quietly missing.
  setenv("PS_STUB_MINOR", "7", 1);
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("1.7")) << error_;
  EXPECT_NE(GoogleString::npos,
            error_.find(StrCat(IntegerToString(kRequiredAbiMajor), ".",
                               IntegerToString(kRequiredAbiMinor))))
      << error_;
}

TEST_F(LoadDaemonAbiTest, AcceptsALaterMinor) {
  // The minor is a FLOOR, not an equality: a newer daemon must still load, or
  // every daemon release would strand every module build before it.
  setenv("PS_STUB_MINOR", "15", 1);
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  EXPECT_TRUE(abi != nullptr) << error_;
}

TEST_F(LoadDaemonAbiTest, RefusesALibraryMissingTheVaryAcceptPredicate) {
  // The library REPORTS a version at or above the floor and does not export
  // what that version publishes. This is the only case that distinguishes a
  // REQUIRED binding from an optional one -- against a truthful library the
  // two are indistinguishable -- so without it "the Vary-Accept predicate is
  // in the floor" would be a comment rather than a property. An optional
  // binding
  // would load this library and then call a null pointer on the first
  // response, or silently answer "does not vary on Accept" for every one.
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_no_varies_accept.so"), &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("ps_vary_varies_accept")) << error_;
}

TEST_F(LoadDaemonAbiTest, TheVersionIsAskedBeforeTheRestOfTheSurface) {
  // Ordering, and it is diagnostics rather than safety: both paths refuse. A
  // daemon below the floor is missing entry points BY DEFINITION, so binding
  // first makes it fail on whichever symbol it happens to lack -- which reads
  // to an operator as a broken package rather than an old one. This library is
  // both too old and missing the symbol; the message must be the version one,
  // which names what it has, what is needed, and therefore what to do.
  setenv("PS_STUB_MINOR", "6", 1);
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_no_varies_accept.so"), &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("reports API 1.6")) << error_;
  EXPECT_EQ(GoogleString::npos, error_.find("does not export")) << error_;
}

TEST_F(LoadDaemonAbiTest, RefusesAnUnsizedLibraryWithADifferentLayout) {
  // On the unsized path the peer stamps its OWN sizeof, so a disagreement is
  // real and the library must be refused before any field is used.
  setenv("PS_STUB_STRUCT_SIZE", "96", 1);
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub_unsized.so"), &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("layout")) << error_;
}

TEST_F(LoadDaemonAbiTest, ASizedLibraryEchoingASizeIsNotTreatedAsAMismatch) {
  // The mirror image of the case above, and the reason the two paths are
  // checked differently: on the sized path struct_size is whatever we passed
  // in, so it can never disagree and must never be read as disagreement.
  setenv("PS_STUB_STRUCT_SIZE", "96", 1);  // ignored by the sized spelling
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  EXPECT_TRUE(abi != nullptr) << error_;
}

TEST_F(LoadDaemonAbiTest, RefusesASizedLibraryThatWritesPastTheStatedSize) {
  // What IS checkable on the sized path: the promise that made it preferable.
  setenv("PS_STUB_SCRIBBLE", "16", 1);
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubPath("libdaemon_stub.so"), &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("wrote past")) << error_;
}

TEST_F(LoadDaemonAbiTest, ReportsAMissingLibraryWithoutCrashing) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi("/nonexistent/libpagespeed.so", &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_FALSE(error_.empty());
}

#ifdef _WIN32
TEST_F(LoadDaemonAbiTest, ATextFileNamedAsALibraryIsRefusedWithItsPath) {
  // Errors are values, on every refusal shape: a file that is no library at
  // all returns nullptr with the path AND a rendered reason in the message,
  // not a crash, not a dialog.
  const GoogleString path = StrCat(GTestTempDir(), "\\not-a-library.dll");
  FILE* f = fopen(path.c_str(), "wb");
  ASSERT_TRUE(f != nullptr) << path;
  ASSERT_EQ(4, static_cast<int>(fwrite("text", 1, 4, f)));
  fclose(f);
  std::unique_ptr<DaemonAbi> abi(LoadDaemonAbi(path, &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find(path)) << error_;
  EXPECT_NE(GoogleString::npos, error_.find("cannot load")) << error_;
  EXPECT_GT(error_.size(), path.size() + 20)
      << "the message must carry a rendered reason, not the path alone: "
      << error_;
  EXPECT_EQ(0, _unlink(path.c_str()));
}

TEST_F(LoadDaemonAbiTest, AWrongArchitectureLibraryIsRefusedWithItsPath) {
  // A 32-bit system library that is NOT a KnownDLL stands in for the wrong
  // architecture (a KnownDLL can be satisfied from the already-mapped 64-bit
  // copy on some builds, turning the case red for the wrong reason).  The
  // directory comes from the system, not from a hardcoded drive.
  char dir[MAX_PATH];
  const UINT length = GetSystemWow64DirectoryA(dir, sizeof(dir));
  if (length == 0 || length >= sizeof(dir)) {
    GTEST_SKIP() << "no 32-bit system directory on this machine to stand in "
                    "as the wrong architecture";
  }
  const GoogleString path = StrCat(dir, "\\wininet.dll");
  if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    GTEST_SKIP() << "no 32-bit system library at " << path
                 << " to stand in as the wrong architecture";
  }
  std::unique_ptr<DaemonAbi> abi(LoadDaemonAbi(path, &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find(path)) << error_;
  EXPECT_NE(GoogleString::npos, error_.find("cannot load")) << error_;
  EXPECT_GT(error_.size(), path.size() + 20)
      << "the message must carry a rendered reason, not the path alone: "
      << error_;
}

TEST_F(LoadDaemonAbiTest, ABareLibraryNameIsRefusedBeforeAnySearch) {
  // The loader searches NO directories on this platform: a bare name is
  // refused with its own sentence, before the API is touched.
  std::unique_ptr<DaemonAbi> abi(LoadDaemonAbi("libdaemon_stub.so", &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("must be absolute")) << error_;
}

TEST_F(LoadDaemonAbiTest, ARelativeLibraryPathIsRefusedBeforeAnySearch) {
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi("system\\libdaemon_stub.so", &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("must be absolute")) << error_;
}

TEST_F(LoadDaemonAbiTest, AHighByteRelativePathIsRefusedWithoutUB) {
  // A valid UTF-8 relative path whose first byte is >= 0x80: the gate must
  // refuse it for its form (and never index a locale table out of range).
  const char* path = "\xE6\x97\xA5\xE6\x9C\xAC/lib.dll";
  std::unique_ptr<DaemonAbi> abi(LoadDaemonAbi(path, &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("must be absolute")) << error_;
  EXPECT_NE(GoogleString::npos, error_.find(path)) << error_;
}

TEST_F(LoadDaemonAbiTest, AUncPathPassesTheAbsoluteFormGate) {
  // Both absolute FORMS are accepted: drive-letter (every loader case above)
  // and UNC.  This path fails for its target, not for its form.
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi("\\\\localhost\\C$\\no-such-directory\\x.dll", &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_EQ(GoogleString::npos, error_.find("must be absolute"))
      << "a UNC path must not be refused for its form: " << error_;

  // The same gate takes the forward-slash UNC form: the API treats the
  // separators as equivalent, so refusing it would misname a loadable path.
  error_.clear();
  std::unique_ptr<DaemonAbi> abi2(
      LoadDaemonAbi("//localhost/C$/no-such-directory/x.dll", &error_));
  EXPECT_TRUE(abi2 == nullptr);
  EXPECT_EQ(GoogleString::npos, error_.find("must be absolute"))
      << "the forward-slash UNC form must not be refused for its form: "
      << error_;
}

TEST_F(LoadDaemonAbiTest, AnEmptyPathIsItsOwnMessage) {
  std::unique_ptr<DaemonAbi> abi(LoadDaemonAbi("", &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("path is empty")) << error_;
}

TEST_F(LoadDaemonAbiTest, InvalidUtf8IsItsOwnMessage) {
  const char path[] = {'D', ':', '\\', 'x', '\xFF', 'y', '\0'};
  std::unique_ptr<DaemonAbi> abi(LoadDaemonAbi(path, &error_));
  EXPECT_TRUE(abi == nullptr);
  EXPECT_NE(GoogleString::npos, error_.find("not valid UTF-8")) << error_;
}
#endif  // _WIN32

}  // namespace

}  // namespace net_instaweb

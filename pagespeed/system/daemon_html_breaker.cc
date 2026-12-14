// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/daemon_html_breaker.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
// clang-format on
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <optional>
#include <thread>
#include <utility>

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/timer.h"

namespace net_instaweb {

namespace {

// "pshb1 " generation(20) " " state(1) " " counter(2) " " trip_time(20) " "
// checksum(16 hex) "\n": every record has the same width, so a write
// replaces the whole record in place.  The checksum (FNV-1a 64 over every
// byte before it) makes a record torn by a power loss mid-write read as
// unreadable, never as a different well-formed record.
constexpr char kPrefix[] = "pshb1 ";
constexpr size_t kPrefixBytes = sizeof(kPrefix) - 1;
constexpr size_t kGenerationDigits = 20;
constexpr size_t kStateDigits = 1;
constexpr size_t kCounterDigits = 2;
constexpr size_t kTimeDigits = 20;
constexpr size_t kChecksumDigits = 16;
constexpr size_t kBodyBytes = kPrefixBytes + kGenerationDigits + 1 +
                              kStateDigits + 1 + kCounterDigits + 1 +
                              kTimeDigits + 1;
constexpr size_t kRecordBytes = kBodyBytes + kChecksumDigits + 1;

// The advisory lock covers one byte far past the record, so that on Windows
// (where byte-range locks are mandatory) it never blocks the record's own
// reads and writes.
constexpr uint64 kLockOffset = uint64{1} << 30;
constexpr auto kLockWait = std::chrono::milliseconds(2000);
constexpr auto kLockRetry = std::chrono::milliseconds(5);

// fcntl record locks belong to the PROCESS, and closing any descriptor of
// the file drops them, so every use of a record file in this process goes
// through this mutex.
std::mutex& ProcessTripFileMutex() {
  static std::mutex* m = new std::mutex;
  return *m;
}

uint64 Fnv1a64(StringPiece bytes) {
  uint64 h = 14695981039346656037ULL;
  for (const char c : bytes) {
    h ^= static_cast<uint8_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

bool IsSiteIdForTrip(StringPiece site) {
  if (site.size() != 64) return false;
  for (const char c : site) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

bool ParseDecimal(StringPiece digits, uint64* out) {
  uint64 value = 0;
  for (const char c : digits) {
    if (c < '0' || c > '9') return false;
    const uint64 d = static_cast<uint64>(c - '0');
    if (value > (UINT64_MAX - d) / 10) return false;
    value = value * 10 + d;
  }
  *out = value;
  return true;
}

// kRead: a shared lock, waited for.  kTryRead: a shared lock, one attempt
// (busy() when another holds it).  kCreate: create the file if absent,
// exclusive lock (created() says whether this call made it).  kExisting:
// open only an existing file (missing() when there is none), exclusive lock.
enum class OpenMode : uint8_t { kRead, kTryRead, kCreate, kExisting };

bool Writes(OpenMode mode) {
  return mode == OpenMode::kCreate || mode == OpenMode::kExisting;
}

#ifdef _WIN32

std::wstring Wide(const GoogleString& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                    static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                      static_cast<int>(s.size()), w.data(), n);
  return w;
}

class TripFile {
 public:
  // On success the file is open and locked (shared for the reads, exclusive
  // for the writes).
  TripFile(const GoogleString& path, OpenMode mode) {
    const std::wstring wpath = Wide(path);
    if (wpath.empty()) return;
    const DWORD access =
        Writes(mode) ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD flags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT;
    h_ = CreateFileW(wpath.c_str(), access, share, nullptr,
                     mode == OpenMode::kCreate ? OPEN_ALWAYS : OPEN_EXISTING,
                     flags, nullptr);
    const DWORD err = GetLastError();
    if (h_ == INVALID_HANDLE_VALUE) {
      missing_ = err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
      return;
    }
    created_ = mode == OpenMode::kCreate && err != ERROR_ALREADY_EXISTS;
    const DWORD lock_flags = LOCKFILE_FAIL_IMMEDIATELY |
                             (Writes(mode) ? LOCKFILE_EXCLUSIVE_LOCK : 0);
    const auto deadline = std::chrono::steady_clock::now() + kLockWait;
    for (;;) {
      OVERLAPPED ov{};
      ov.Offset = static_cast<DWORD>(kLockOffset & 0xFFFFFFFFu);
      ov.OffsetHigh = static_cast<DWORD>(kLockOffset >> 32);
      if (LockFileEx(h_, lock_flags, 0, 1, 0, &ov)) {
        locked_ = true;
        return;
      }
      if (mode == OpenMode::kTryRead) {
        busy_ = GetLastError() == ERROR_LOCK_VIOLATION;
        return;
      }
      if (std::chrono::steady_clock::now() >= deadline) return;
      std::this_thread::sleep_for(kLockRetry);
    }
  }
  ~TripFile() {
    if (h_ == INVALID_HANDLE_VALUE) return;
    if (locked_) {
      OVERLAPPED ov{};
      ov.Offset = static_cast<DWORD>(kLockOffset & 0xFFFFFFFFu);
      ov.OffsetHigh = static_cast<DWORD>(kLockOffset >> 32);
      UnlockFileEx(h_, 0, 1, 0, &ov);
    }
    CloseHandle(h_);
  }
  TripFile(const TripFile&) = delete;
  TripFile& operator=(const TripFile&) = delete;

  bool missing() const { return missing_; }
  bool created() const { return created_; }
  bool busy() const { return busy_; }
  bool ready() const { return locked_; }

  // The file's first bytes (one more than a record, to see a longer file),
  // or nullopt on an I/O error.
  std::optional<GoogleString> ReadRecord() {
    char buf[kRecordBytes + 1];
    OVERLAPPED ov{};
    DWORD got = 0;
    if (!ReadFile(h_, buf, sizeof(buf), &got, &ov)) {
      if (GetLastError() != ERROR_HANDLE_EOF) return std::nullopt;
      got = 0;
    }
    return GoogleString(buf, got);
  }

  bool WriteRecord(const GoogleString& record) {
    OVERLAPPED ov{};
    DWORD wrote = 0;
    if (!WriteFile(h_, record.data(), static_cast<DWORD>(record.size()), &wrote,
                   &ov) ||
        wrote != record.size()) {
      return false;
    }
    LARGE_INTEGER end;
    end.QuadPart = static_cast<LONGLONG>(record.size());
    if (!SetFilePointerEx(h_, end, nullptr, FILE_BEGIN) || !SetEndOfFile(h_)) {
      return false;
    }
    return FlushFileBuffers(h_) != 0;
  }

 private:
  HANDLE h_ = INVALID_HANDLE_VALUE;
  bool missing_ = false;
  bool created_ = false;
  bool busy_ = false;
  bool locked_ = false;
};

#else  // !_WIN32

class TripFile {
 public:
  TripFile(const GoogleString& path, OpenMode mode) {
    if (mode == OpenMode::kCreate) {
      fd_ = ::open(path.c_str(),
                   O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0660);
      if (fd_ >= 0) {
        created_ = true;
        // Exact mode, whatever the umask: the cache group shares the file.
        (void)::fchmod(fd_, 0660);
        // Make the new directory entry durable once, so a power loss right
        // after the first write cannot lose the file (which would read as
        // never tripped).
        const GoogleString::size_type slash = path.rfind('/');
        const GoogleString dir = slash == GoogleString::npos
                                     ? GoogleString(".")
                                     : path.substr(0, slash == 0 ? 1 : slash);
        const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
          (void)::fsync(dfd);
          ::close(dfd);
        }
      } else if (errno == EEXIST) {
        fd_ = ::open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
      }
    } else {
      fd_ = ::open(path.c_str(),
                   (Writes(mode) ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC);
      if (fd_ < 0) missing_ = errno == ENOENT;
    }
    if (fd_ < 0) return;
    struct flock fl{};
    fl.l_type = Writes(mode) ? F_WRLCK : F_RDLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = static_cast<off_t>(kLockOffset);
    fl.l_len = 1;
    const auto deadline = std::chrono::steady_clock::now() + kLockWait;
    for (;;) {
      if (::fcntl(fd_, F_SETLK, &fl) == 0) {
        locked_ = true;
        return;
      }
      const bool contended = errno == EAGAIN || errno == EACCES;
      if (mode == OpenMode::kTryRead) {
        busy_ = contended || errno == EINTR;
        return;
      }
      if (!contended && errno != EINTR) return;
      if (std::chrono::steady_clock::now() >= deadline) return;
      std::this_thread::sleep_for(kLockRetry);
    }
  }
  ~TripFile() {
    if (fd_ < 0) return;
    if (locked_) {
      struct flock fl{};
      fl.l_type = F_UNLCK;
      fl.l_whence = SEEK_SET;
      fl.l_start = static_cast<off_t>(kLockOffset);
      fl.l_len = 1;
      (void)::fcntl(fd_, F_SETLK, &fl);
    }
    ::close(fd_);
  }
  TripFile(const TripFile&) = delete;
  TripFile& operator=(const TripFile&) = delete;

  bool missing() const { return missing_; }
  bool created() const { return created_; }
  bool busy() const { return busy_; }
  bool ready() const { return locked_; }

  std::optional<GoogleString> ReadRecord() {
    char buf[kRecordBytes + 1];
    size_t got = 0;
    while (got < sizeof(buf)) {
      const ssize_t n =
          ::pread(fd_, buf + got, sizeof(buf) - got, static_cast<off_t>(got));
      if (n < 0) {
        if (errno == EINTR) continue;
        return std::nullopt;
      }
      if (n == 0) break;
      got += static_cast<size_t>(n);
    }
    return GoogleString(buf, got);
  }

  bool WriteRecord(const GoogleString& record) {
    size_t written = 0;
    while (written < record.size()) {
      const ssize_t n =
          ::pwrite(fd_, record.data() + written, record.size() - written,
                   static_cast<off_t>(written));
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) return false;
      written += static_cast<size_t>(n);
    }
    // A longer foreign file being repaired keeps no tail past the record.
    if (::ftruncate(fd_, static_cast<off_t>(record.size())) != 0) return false;
    return ::fsync(fd_) == 0;
  }

 private:
  int fd_ = -1;
  bool missing_ = false;
  bool created_ = false;
  bool busy_ = false;
  bool locked_ = false;
};

#endif  // _WIN32

// The record bytes as a read outcome.
DaemonHtmlTripRead ParseRead(const GoogleString& bytes,
                             DaemonHtmlTripRecord* record) {
  return ParseDaemonHtmlTripRecord(bytes, record)
             ? DaemonHtmlTripRead::kOk
             : DaemonHtmlTripRead::kUnreadable;
}

class FileTripStore : public DaemonHtmlTripStore {
 public:
  explicit FileTripStore(GoogleString path) : path_(std::move(path)) {}

  DaemonHtmlTripRead Read(DaemonHtmlTripRecord* record,
                          bool wait_for_empty) override {
    // An empty file is one whose creator has not written its first record
    // yet (it creates the file, then takes the lock), or one whose creator
    // died first.  When asked, wait for it as long as a lock is waited for,
    // with this process's other uses of record files free to run between
    // attempts; then, or at once when not asked, it is unreadable.
    const auto deadline = std::chrono::steady_clock::now() + kLockWait;
    for (;;) {
      {
        std::lock_guard<std::mutex> in_process(ProcessTripFileMutex());
        TripFile file(path_, OpenMode::kRead);
        if (file.missing()) return DaemonHtmlTripRead::kMissing;
        if (!file.ready()) return DaemonHtmlTripRead::kUnreadable;
        std::optional<GoogleString> bytes = file.ReadRecord();
        if (!bytes.has_value()) return DaemonHtmlTripRead::kUnreadable;
        if (!bytes->empty()) return ParseRead(*bytes, record);
      }
      if (!wait_for_empty || std::chrono::steady_clock::now() >= deadline) {
        return DaemonHtmlTripRead::kUnreadable;
      }
      std::this_thread::sleep_for(kLockRetry);
    }
  }

  DaemonHtmlTripRead TryRead(DaemonHtmlTripRecord* record) override {
    // Never waits: not for this process's own use of the file, not for the
    // OS lock, not for an empty file.
    std::unique_lock<std::mutex> in_process(ProcessTripFileMutex(),
                                            std::try_to_lock);
    if (!in_process.owns_lock()) return DaemonHtmlTripRead::kBusy;
    TripFile file(path_, OpenMode::kTryRead);
    if (file.missing()) return DaemonHtmlTripRead::kMissing;
    if (file.busy()) return DaemonHtmlTripRead::kBusy;
    if (!file.ready()) return DaemonHtmlTripRead::kUnreadable;
    std::optional<GoogleString> bytes = file.ReadRecord();
    if (!bytes.has_value()) return DaemonHtmlTripRead::kUnreadable;
    if (bytes->empty()) return DaemonHtmlTripRead::kEmpty;
    return ParseRead(*bytes, record);
  }

  bool Update(
      DaemonHtmlTripUpdate kind,
      const std::function<bool(DaemonHtmlTripRead, const DaemonHtmlTripRecord&,
                               DaemonHtmlTripRecord*)>& decide) override {
    std::lock_guard<std::mutex> in_process(ProcessTripFileMutex());
    TripFile file(path_, kind == DaemonHtmlTripUpdate::kTrip
                             ? OpenMode::kCreate
                             : OpenMode::kExisting);
    if (kind == DaemonHtmlTripUpdate::kRearm && file.missing()) {
      // A re-arm never creates the file: there is nothing to clear.
      DaemonHtmlTripRecord next;
      (void)decide(DaemonHtmlTripRead::kMissing, DaemonHtmlTripRecord(), &next);
      return true;
    }
    if (!file.ready()) return false;
    // Always read under the lock, even when this call created the file: a
    // writer that opened it a moment later may have locked and written
    // first.
    std::optional<GoogleString> bytes = file.ReadRecord();
    if (!bytes.has_value()) return false;
    DaemonHtmlTripRecord current;
    DaemonHtmlTripRead read = DaemonHtmlTripRead::kMissing;
    if (!bytes->empty()) {
      read = ParseRead(*bytes, &current);
      if (read != DaemonHtmlTripRead::kOk) current = DaemonHtmlTripRecord();
    } else if (!file.created() && kind == DaemonHtmlTripUpdate::kRearm) {
      // An existing empty file: its creator died before its first write
      // (or the write failed).  Every reader runs it as unreadable, so a
      // re-arm sees it so too and can clear it.  A trip write takes it as
      // "nothing recorded yet" and writes its trip over it.
      read = DaemonHtmlTripRead::kUnreadable;
    }
    DaemonHtmlTripRecord next;
    if (!decide(read, current, &next)) return true;
    return file.WriteRecord(RenderDaemonHtmlTripRecord(next));
  }

 private:
  const GoogleString path_;
};

class MemoryTripStore : public DaemonHtmlTripStore {
 public:
  DaemonHtmlTripRead Read(DaemonHtmlTripRecord* record, bool) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!exists_) return DaemonHtmlTripRead::kMissing;
    *record = record_;
    return DaemonHtmlTripRead::kOk;
  }
  DaemonHtmlTripRead TryRead(DaemonHtmlTripRecord* record) override {
    return Read(record, false);
  }
  bool Update(
      DaemonHtmlTripUpdate kind,
      const std::function<bool(DaemonHtmlTripRead, const DaemonHtmlTripRecord&,
                               DaemonHtmlTripRecord*)>& decide) override {
    std::lock_guard<std::mutex> lock(mutex_);
    DaemonHtmlTripRecord next;
    if (!decide(
            exists_ ? DaemonHtmlTripRead::kOk : DaemonHtmlTripRead::kMissing,
            exists_ ? record_ : DaemonHtmlTripRecord(), &next)) {
      return true;
    }
    if (!exists_ && kind == DaemonHtmlTripUpdate::kRearm) return true;
    record_ = next;
    exists_ = true;
    return true;
  }

 private:
  std::mutex mutex_;
  bool exists_ = false;
  DaemonHtmlTripRecord record_;
};

}  // namespace

DaemonHtmlBreakerState DaemonHtmlInvariantClass(DaemonHtmlInvariant counter) {
  switch (counter) {
    case DaemonHtmlInvariant::kHitForbiddenHeader:
    case DaemonHtmlInvariant::kServedCredentialedRefused:
      return DaemonHtmlBreakerState::kContent;
    case DaemonHtmlInvariant::kHitRecorded:
    case DaemonHtmlInvariant::kUnexpectedValidate:
      return DaemonHtmlBreakerState::kHitPath;
    case DaemonHtmlInvariant::kNone:
      break;
  }
  return DaemonHtmlBreakerState::kArmed;
}

const char* DaemonHtmlInvariantName(DaemonHtmlInvariant counter) {
  switch (counter) {
    case DaemonHtmlInvariant::kHitForbiddenHeader:
      return "daemon_html_hit_forbidden_header";
    case DaemonHtmlInvariant::kServedCredentialedRefused:
      return "daemon_html_served_credentialed_refused";
    case DaemonHtmlInvariant::kHitRecorded:
      return "daemon_html_hit_recorded";
    case DaemonHtmlInvariant::kUnexpectedValidate:
      return "daemon_html_unexpected_validate";
    case DaemonHtmlInvariant::kNone:
      break;
  }
  return "none";
}

const char* DaemonHtmlBreakerStateName(DaemonHtmlBreakerState state) {
  switch (state) {
    case DaemonHtmlBreakerState::kHitPath:
      return "hit-path";
    case DaemonHtmlBreakerState::kContent:
      return "content";
    case DaemonHtmlBreakerState::kArmed:
      break;
  }
  return "armed";
}

const char* DaemonHtmlRearmOutcomeName(DaemonHtmlRearmOutcome outcome) {
  switch (outcome) {
    case DaemonHtmlRearmOutcome::kRearmed:
      return "rearmed";
    case DaemonHtmlRearmOutcome::kNotTripped:
      return "not_tripped";
    case DaemonHtmlRearmOutcome::kRefused:
      return "refused";
    case DaemonHtmlRearmOutcome::kFailed:
      break;
  }
  return "failed";
}

int DaemonHtmlBreakerModeRankCap(DaemonHtmlBreakerState state) {
  switch (state) {
    case DaemonHtmlBreakerState::kHitPath:
      return 2;
    case DaemonHtmlBreakerState::kContent:
      return 1;
    case DaemonHtmlBreakerState::kArmed:
      break;
  }
  return 3;
}

GoogleString DaemonHtmlTripPath(StringPiece volume_path, StringPiece site) {
  if (volume_path.empty() || !IsSiteIdForTrip(site)) return GoogleString();
  return StrCat(volume_path, ".html-trip.", site);
}

size_t DaemonHtmlTripRecordBytes() { return kRecordBytes; }

GoogleString RenderDaemonHtmlTripRecord(const DaemonHtmlTripRecord& record) {
  char body[kBodyBytes + 1];
  const int64 time_s = record.trip_time_s < 0 ? 0 : record.trip_time_s;
  std::snprintf(body, sizeof(body), "%s%020llu %01u %02u %020llu ", kPrefix,
                static_cast<unsigned long long>(record.generation),
                static_cast<unsigned>(record.state),
                static_cast<unsigned>(record.counter),
                static_cast<unsigned long long>(time_s));
  char sum[kChecksumDigits + 2];
  std::snprintf(
      sum, sizeof(sum), "%016llx\n",
      static_cast<unsigned long long>(Fnv1a64(StringPiece(body, kBodyBytes))));
  return StrCat(StringPiece(body, kBodyBytes),
                StringPiece(sum, kChecksumDigits + 1));
}

bool ParseDaemonHtmlTripRecord(StringPiece bytes, DaemonHtmlTripRecord* out) {
  if (bytes.size() != kRecordBytes || bytes[kRecordBytes - 1] != '\n' ||
      bytes.substr(0, kPrefixBytes) != StringPiece(kPrefix, kPrefixBytes)) {
    return false;
  }
  // Separators at their fixed places.
  size_t at = kPrefixBytes;
  const size_t gen_at = at;
  at += kGenerationDigits;
  if (bytes[at++] != ' ') return false;
  const size_t state_at = at;
  at += kStateDigits;
  if (bytes[at++] != ' ') return false;
  const size_t counter_at = at;
  at += kCounterDigits;
  if (bytes[at++] != ' ') return false;
  const size_t time_at = at;
  at += kTimeDigits;
  if (bytes[at++] != ' ') return false;
  const StringPiece sum = bytes.substr(at, kChecksumDigits);
  uint64 want = 0;
  for (const char c : sum) {
    uint64 d = 0;
    if (c >= '0' && c <= '9') {
      d = static_cast<uint64>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      d = static_cast<uint64>(c - 'a') + 10;
    } else {
      return false;
    }
    want = (want << 4) | d;
  }
  if (Fnv1a64(bytes.substr(0, kBodyBytes)) != want) return false;
  uint64 generation = 0;
  uint64 state = 0;
  uint64 counter = 0;
  uint64 time_s = 0;
  if (!ParseDecimal(bytes.substr(gen_at, kGenerationDigits), &generation) ||
      !ParseDecimal(bytes.substr(state_at, kStateDigits), &state) ||
      !ParseDecimal(bytes.substr(counter_at, kCounterDigits), &counter) ||
      !ParseDecimal(bytes.substr(time_at, kTimeDigits), &time_s)) {
    return false;
  }
  // A generation or trip time at its type's maximum is refused too, so that
  // the next generation and a moved-forward trip time never overflow: such
  // a record is not one this build writes.
  if (state > static_cast<uint64>(DaemonHtmlBreakerState::kContent) ||
      counter > static_cast<uint64>(kDaemonHtmlInvariantMax) ||
      generation == UINT64_MAX || time_s >= static_cast<uint64>(INT64_MAX)) {
    return false;
  }
  DaemonHtmlTripRecord r;
  r.generation = generation;
  r.state = static_cast<DaemonHtmlBreakerState>(state);
  r.counter = static_cast<DaemonHtmlInvariant>(counter);
  r.trip_time_s = static_cast<int64>(time_s);
  // A tripped record names the counter of its class; an armed one names
  // none.  Anything else is not a record this build wrote.
  if (r.state == DaemonHtmlBreakerState::kArmed) {
    if (r.counter != DaemonHtmlInvariant::kNone || r.trip_time_s != 0) {
      return false;
    }
  } else if (DaemonHtmlInvariantClass(r.counter) != r.state) {
    return false;
  }
  *out = r;
  return true;
}

std::unique_ptr<DaemonHtmlTripStore> NewDaemonHtmlTripFileStore(
    const GoogleString& path) {
  return std::make_unique<FileTripStore>(path);
}

std::unique_ptr<DaemonHtmlTripStore> NewDaemonHtmlTripMemoryStore() {
  return std::make_unique<MemoryTripStore>();
}

// ---------------------------------------------------------------------------
// DaemonHtmlBreaker

DaemonHtmlBreaker::DaemonHtmlBreaker(Deps deps) : deps_(std::move(deps)) {
  if (deps_.store == nullptr) {
    deps_.store = NewDaemonHtmlTripMemoryStore();
    deps_.persisted = false;
  }
}

DaemonHtmlBreaker::~DaemonHtmlBreaker() = default;

void DaemonHtmlBreaker::Count(Variable* v) {
  if (v != nullptr) v->Add(1);
}

void DaemonHtmlBreaker::PublishLocked() {
  DaemonHtmlBreakerState s = adopted_.state;
  if (unreadable_) s = DaemonHtmlBreakerState::kContent;
  if (has_pending_ && pending_.state > s) s = pending_.state;
  if (floor_ > s) s = floor_;
  state_.store(s, std::memory_order_release);
}

bool DaemonHtmlBreaker::NoteInvariant(DaemonHtmlInvariant counter) {
  const DaemonHtmlBreakerState cls = DaemonHtmlInvariantClass(counter);
  if (cls == DaemonHtmlBreakerState::kArmed) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  // Already waiting to write a trip at least this strong: this increment
  // is part of it.
  if (has_pending_ && pending_.state >= cls) return false;
  const DaemonHtmlBreakerState before = state_.load(std::memory_order_relaxed);
  has_pending_ = true;
  pending_.state = cls;
  pending_.counter = counter;
  pending_.trip_time_s =
      deps_.timer == nullptr ? 0 : deps_.timer->NowMs() / Timer::kSecondMs;
  ++pending_seq_;
  PublishLocked();
  if (cls > before) {
    Count(cls == DaemonHtmlBreakerState::kContent ? deps_.tripped_content
                                                  : deps_.tripped_hit_path);
  }
  return true;
}

void DaemonHtmlBreaker::FlushPending() {
  std::lock_guard<std::mutex> io(io_mutex_);
  FlushPendingLocked();
}

void DaemonHtmlBreaker::FlushPendingLocked() {
  DaemonHtmlTripRecord pending;
  uint64 seq = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_pending_) return;
    pending = pending_;
    seq = pending_seq_;
  }
  // Decided under the file's lock: the larger of the stored state and this
  // trip, in the record's current generation.  A record that cannot be read
  // is left as it is (it already reads as the strongest trip everywhere),
  // and the trip keeps waiting until a re-arm makes the record readable.
  bool record_unreadable = false;
  bool changed = false;
  DaemonHtmlTripRecord before;
  DaemonHtmlTripRecord after;
  const bool ok = deps_.store->Update(
      DaemonHtmlTripUpdate::kTrip,
      [&](DaemonHtmlTripRead read, const DaemonHtmlTripRecord& current,
          DaemonHtmlTripRecord* next) {
        if (read == DaemonHtmlTripRead::kUnreadable) {
          record_unreadable = true;
          return false;
        }
        before = current;
        after = current;
        if (pending.state <= current.state) return false;
        after.state = pending.state;
        after.counter = pending.counter;
        // Over an earlier trip of this generation the trip time always moves
        // forward, so every change of the record changes the (generation, trip
        // time) a re-arm names: a stronger trip in the same second as the one
        // an operator saw still makes that operator's re-arm refuse.
        after.trip_time_s =
            current.state == DaemonHtmlBreakerState::kArmed
                ? pending.trip_time_s
                : std::max(pending.trip_time_s, current.trip_time_s + 1);
        *next = after;
        changed = true;
        return true;
      });
  bool log_failure = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ok && record_unreadable) {
      // The trip keeps waiting; the reading path (OnTick) counts and logs
      // the unreadable record and runs this process at kContent.
    } else if (ok) {
      // Never lowers the published state.  In the generation this process
      // adopted, the record only rises, so it is adopted.  A record of
      // another generation (a re-arm since this process last read) is not:
      // adopting it is OnTick's, after the purge epoch is read again; here
      // it only raises the floor.  Nor does a write clear an unreadable
      // state: only a read does.
      if (!unreadable_ && after.generation == adopted_.generation &&
          after.state >= adopted_.state) {
        adopted_ = after;
      } else if (after.state > floor_) {
        floor_ = after.state;
        ++floor_seq_;
      }
      write_failure_logged_ = false;
      if (pending_seq_ == seq) has_pending_ = false;
    } else {
      changed = false;
      log_failure = !write_failure_logged_;
      write_failure_logged_ = true;
    }
    PublishLocked();
  }
  if (!ok) {
    Count(deps_.write_failed);
    if (log_failure && deps_.handler != nullptr) {
      deps_.handler->Message(
          kError,
          "DaemonHtmlCache breaker: could not write the trip of site %s "
          "(%s, class %s) to its record; the site stays tripped in this "
          "process and the write is retried at every breaker tick",
          deps_.site_label.c_str(), DaemonHtmlInvariantName(pending.counter),
          DaemonHtmlBreakerStateName(pending.state));
    }
    return;
  }
  if (changed) LogTransition(before, after);
}

void DaemonHtmlBreaker::LogTransition(const DaemonHtmlTripRecord& before,
                                      const DaemonHtmlTripRecord& after) {
  if (deps_.handler == nullptr) return;
  deps_.handler->Message(
      kError,
      "DaemonHtmlCache breaker tripped for site %s: %s moved (class %s, was "
      "%s), generation %llu; the site now runs at most %s until an operator "
      "re-arms it",
      deps_.site_label.c_str(), DaemonHtmlInvariantName(after.counter),
      DaemonHtmlBreakerStateName(after.state),
      DaemonHtmlBreakerStateName(before.state),
      static_cast<unsigned long long>(after.generation),
      after.state == DaemonHtmlBreakerState::kContent ? "report-only"
                                                      : "serve-variants");
}

void DaemonHtmlBreaker::OnTick(const std::function<bool()>& refresh_fence) {
  std::lock_guard<std::mutex> io(io_mutex_);
  FlushPendingLocked();
  bool was_unreadable = false;
  uint64 floor_seq = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    was_unreadable = unreadable_;
    // A floor raised after this read (a peek while the tick waits) is newer
    // than the record read here, so adopting this record must keep it.
    floor_seq = floor_seq_;
  }
  // An empty file is waited on once, on the way into unreadable; while it
  // stays unreadable a tick does not wait again.
  DaemonHtmlTripRecord read_record;
  const DaemonHtmlTripRead read =
      deps_.store->Read(&read_record, /*wait_for_empty=*/!was_unreadable);
  DaemonHtmlBreakerState current;
  DaemonHtmlBreakerState next;
  uint64 adopted_generation = 0;
  bool pending = false;
  DaemonHtmlBreakerState pending_state = DaemonHtmlBreakerState::kArmed;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    current = state_.load(std::memory_order_relaxed);
    adopted_generation = adopted_.generation;
    pending = has_pending_;
    pending_state = pending_.state;
  }
  const bool readable =
      read == DaemonHtmlTripRead::kOk || read == DaemonHtmlTripRead::kMissing;
  if (!readable) {
    next = DaemonHtmlBreakerState::kContent;
  } else {
    if (read == DaemonHtmlTripRead::kMissing) {
      read_record = DaemonHtmlTripRecord();
    }
    next = read_record.state;
    if (pending && pending_state > next) next = pending_state;
  }
  // The purge epoch is read again before a record of another generation is
  // adopted (a re-arm, whether or not this process ever saw the trip), and
  // before the state leaves kContent, so the entries a content re-arm
  // purged are fenced here before anything serves again.  When it cannot be
  // read, nothing is adopted this tick.  (A failed epoch read also fences
  // every entry of the site until a read succeeds.)
  const bool fence_needed =
      (readable && read_record.generation != adopted_generation) ||
      (current == DaemonHtmlBreakerState::kContent &&
       next < DaemonHtmlBreakerState::kContent);
  if (fence_needed && !(refresh_fence && refresh_fence())) {
    // Nothing is adopted without the fence, but a raise never waits on it:
    // a stronger record (or an unreadable one) applies now.
    std::lock_guard<std::mutex> lock(mutex_);
    if (next > floor_) {
      floor_ = next;
      ++floor_seq_;
      PublishLocked();
    }
    return;
  }
  bool log_unreadable = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!readable) {
      log_unreadable = !unreadable_;
      unreadable_ = true;
    } else {
      // Adopted as it is: a newer cleared generation drops what was
      // adopted before, and nothing adopted is written back.  The floor
      // (a peek, or a write into a generation not adopted yet) is in the
      // record just read.
      adopted_ = read_record;
      unreadable_ = false;
      if (floor_seq_ == floor_seq) floor_ = DaemonHtmlBreakerState::kArmed;
    }
    PublishLocked();
  }
  if (log_unreadable) {
    Count(deps_.file_unreadable);
    if (deps_.handler != nullptr) {
      deps_.handler->Message(
          kError,
          "DaemonHtmlCache breaker: the trip record of site %s cannot be "
          "read, so the site runs report-only (fail closed) until it can be "
          "read; re-arm it from the HTML cache console to clear it",
          deps_.site_label.c_str());
    }
  }
}

bool DaemonHtmlBreaker::PeekRaise(bool* needs_tick) {
  if (needs_tick != nullptr) *needs_tick = false;
  DaemonHtmlTripRecord record;
  const DaemonHtmlTripRead read = deps_.store->TryRead(&record);
  DaemonHtmlBreakerState raise = DaemonHtmlBreakerState::kArmed;
  switch (read) {
    case DaemonHtmlTripRead::kBusy:
    case DaemonHtmlTripRead::kEmpty:
      return false;
    case DaemonHtmlTripRead::kMissing:
      record = DaemonHtmlTripRecord();
      raise = DaemonHtmlBreakerState::kArmed;
      break;
    case DaemonHtmlTripRead::kUnreadable:
      raise = DaemonHtmlBreakerState::kContent;
      break;
    case DaemonHtmlTripRead::kOk:
      raise = record.state;
      break;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (raise > floor_) {
    floor_ = raise;
    ++floor_seq_;
    PublishLocked();
  }
  // A record of another generation than the adopted one means a re-arm (or
  // a file removed) since this process last read: adopting it needs the
  // purge epoch read again first, which is the tick's.  Until then this
  // read tells nothing, so the request is not answered from the cache.
  const bool told = read == DaemonHtmlTripRead::kUnreadable ||
                    record.generation == adopted_.generation;
  if (needs_tick != nullptr) *needs_tick = !told;
  return told;
}

DaemonHtmlRearmResult DaemonHtmlBreaker::Rearm(
    uint64 generation, int64 trip_time_s,
    const std::function<bool()>& purge_site) {
  std::lock_guard<std::mutex> io(io_mutex_);
  // This process may already run tripped on a trip that is not in the
  // record yet (NoteInvariant publishes at once; the write follows on the
  // blocking runner).  Write it first, so the comparison below sees it and
  // the answer is the real one: refused naming the record, or a re-arm of
  // exactly that trip.
  FlushPendingLocked();
  DaemonHtmlRearmResult result;
  uint64 known_generation = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    known_generation = adopted_.generation;
  }
  bool purge_failed = false;
  const bool ok = deps_.store->Update(
      DaemonHtmlTripUpdate::kRearm,
      [&](DaemonHtmlTripRead read, const DaemonHtmlTripRecord& current,
          DaemonHtmlTripRecord* next) {
        result.before = current;
        result.before_unreadable = read == DaemonHtmlTripRead::kUnreadable;
        result.after = current;
        if (result.before_unreadable) {
          // Unknowable: cleared only when asked for exactly that, and as a
          // content trip (purged first), into a generation past every one
          // this process knew.
          if (generation != 0 || trip_time_s != 0) {
            result.outcome = DaemonHtmlRearmOutcome::kRefused;
            return false;
          }
          result.before = DaemonHtmlTripRecord();
          result.before.generation = known_generation;
          result.before.state = DaemonHtmlBreakerState::kContent;
        } else if (current.state == DaemonHtmlBreakerState::kArmed) {
          result.outcome = DaemonHtmlRearmOutcome::kNotTripped;
          return false;
        } else if (current.generation != generation ||
                   current.trip_time_s != trip_time_s) {
          result.outcome = DaemonHtmlRearmOutcome::kRefused;
          return false;
        }
        if (result.before.state == DaemonHtmlBreakerState::kContent &&
            (!purge_site || !purge_site())) {
          purge_failed = true;
          result.outcome = DaemonHtmlRearmOutcome::kFailed;
          return false;
        }
        DaemonHtmlTripRecord cleared;
        cleared.generation = result.before.generation + 1;
        *next = cleared;
        result.after = cleared;
        result.outcome = DaemonHtmlRearmOutcome::kRearmed;
        return true;
      });
  if (!ok) {
    result.outcome = DaemonHtmlRearmOutcome::kFailed;
    result.after = result.before;
  }
  bool trip_unwritten = false;
  if (result.outcome == DaemonHtmlRearmOutcome::kNotTripped) {
    // The record is armed, but this process still runs tripped on a trip
    // it could not write above: nothing was cleared, so this is no success.
    std::lock_guard<std::mutex> lock(mutex_);
    if (has_pending_) {
      trip_unwritten = true;
      result.outcome = DaemonHtmlRearmOutcome::kFailed;
    }
  }
  switch (result.outcome) {
    case DaemonHtmlRearmOutcome::kRearmed: {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        // This process's own waiting trip survives: it is written into the
        // new generation at the next write.
        adopted_ = result.after;
        unreadable_ = false;
        floor_ = DaemonHtmlBreakerState::kArmed;
        PublishLocked();
      }
      Count(deps_.rearmed);
      result.message = StrCat(
          "re-armed: cleared ", DaemonHtmlInvariantName(result.before.counter),
          " (class ", DaemonHtmlBreakerStateName(result.before.state), ")",
          result.before.state == DaemonHtmlBreakerState::kContent
              ? " and purged the site's stored pages"
              : "",
          "; generation ", Integer64ToString(result.after.generation));
      if (deps_.handler != nullptr) {
        deps_.handler->Message(
            kWarning,
            "DaemonHtmlCache breaker re-armed for site %s: cleared %s (class "
            "%s, tripped at %lld, generation %llu)%s; now generation %llu",
            deps_.site_label.c_str(),
            result.before_unreadable
                ? "an unreadable record"
                : DaemonHtmlInvariantName(result.before.counter),
            DaemonHtmlBreakerStateName(result.before.state),
            static_cast<long long>(result.before.trip_time_s),
            static_cast<unsigned long long>(result.before.generation),
            result.before.state == DaemonHtmlBreakerState::kContent
                ? ", and purged the site's stored pages"
                : "",
            static_cast<unsigned long long>(result.after.generation));
      }
      break;
    }
    case DaemonHtmlRearmOutcome::kRefused:
      Count(deps_.rearm_refused);
      result.message =
          result.before_unreadable
              ? GoogleString(
                    "refused: the record cannot be read; re-arm with "
                    "generation 0 and trip time 0 to clear it")
              : StrCat("refused: the record now holds generation ",
                       Integer64ToString(result.before.generation),
                       " tripped at ",
                       Integer64ToString(result.before.trip_time_s), " by ",
                       DaemonHtmlInvariantName(result.before.counter),
                       "; reload and re-arm that trip");
      break;
    case DaemonHtmlRearmOutcome::kNotTripped:
      result.message = "nothing to re-arm: the site is not tripped";
      break;
    case DaemonHtmlRearmOutcome::kFailed:
      if (purge_failed) {
        result.message =
            "failed: the site's stored pages could not be purged, so the "
            "trip was kept; try again";
      } else if (trip_unwritten) {
        result.message =
            "failed: this server process has a trip that could not be "
            "written to the record yet, so nothing was cleared; reload and "
            "try again once the trip shows in the record";
      } else {
        result.message =
            "failed: the trip record could not be written; try again";
      }
      break;
  }
  return result;
}

DaemonHtmlBreakerStatus DaemonHtmlBreaker::Status() const {
  std::lock_guard<std::mutex> lock(mutex_);
  DaemonHtmlBreakerStatus s;
  s.persisted = deps_.persisted;
  s.state = state_.load(std::memory_order_relaxed);
  s.record = adopted_;
  s.unreadable = unreadable_;
  s.write_pending = has_pending_;
  s.pending = pending_;
  return s;
}

}  // namespace net_instaweb

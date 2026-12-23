// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/util/integrity_pin_table.h"

#ifdef _WIN32
// Without wincrypt.h, whose macros break the headers of the crypto library.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/vfs.h>
#else
#include <sys/mount.h>
#include <sys/param.h>
#endif
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <thread>

#include "base/logging.h"
#include "openssl/rand.h"
#include "openssl/sha.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"

namespace net_instaweb {

const char IntegrityPinTable::kFileName[] = "integrity-pins.v1";

namespace {

constexpr char kMagic[16] = "integrity-pins1";

// A slot holds 48 bits of hash and the day (since 1970) the name was last
// seen. The day is never 0, so neither is a used slot.
constexpr uint64 kDayMask = 0xffff;
constexpr uint64 kTagMask = ~kDayMask;

int64 DayOf(int64 now_ms) { return now_ms / Timer::kDayMs; }

uint64 MakeSlot(uint64 tag, int64 today) {
  return (tag & kTagMask) | (static_cast<uint64>(today) & kDayMask);
}

// Days since the slot was seen. Negative when the clock was set back.
int64 Age(uint64 slot, int64 today) {
  return today - static_cast<int64>(slot & kDayMask);
}

// A recent entry never makes room for another one. An entry from the future
// is not recent: after the clock was wrong it must not stay for years.
bool IsRecent(uint64 slot, int64 today) {
  const int64 age = Age(slot, today);
  return age >= -1 && age <= 1;
}

bool IsActiveWildcard(uint64 slot, int64 today) {
  const int64 age = Age(slot, today);
  return slot != 0 && age >= -1 && age <= IntegrityPinTable::kWildcardDays;
}

uint64 Load(const uint64& word) {
  return std::atomic_ref<uint64>(const_cast<uint64&>(word))
      .load(std::memory_order_acquire);
}

// On failure `expected` holds the current value.
bool Replace(uint64* word, uint64* expected, uint64 value) {
  return std::atomic_ref<uint64>(*word).compare_exchange_strong(
      *expected, value, std::memory_order_acq_rel);
}

bool ClaimDay(uint64* word, int64 today) {
  uint64 seen = Load(*word);
  return seen != static_cast<uint64>(today) &&
         Replace(word, &seen, static_cast<uint64>(today));
}

}  // namespace

// The file. The header is written before the file gets its name and does not
// change afterwards; all words behind it are read and written atomically.
struct IntegrityPinTable::Layout {
  char magic[16];
  uint64 size;
  uint8 seed[32];
  int64 created_ms;

  uint64 full_bucket_log_day;
  uint64 any_wildcard;  // Not 0 once a wildcard was set.
  uint64 all_wildcard;  // The slot for owners that found no room below.
  uint64 all_wildcard_log_day;
  uint64 wildcards[kMaxWildcards];
  uint64 wildcard_log_days[kMaxWildcards];

  alignas(4096) uint64 slots[kBuckets][kSlotsPerBucket];
};

namespace {

// Memory shared with the processes forked from this one.
void* MapAnonymous(size_t size) {
#ifdef _WIN32
  void* memory =
      VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  CHECK(memory != nullptr);
#else
  void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE,
                      MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  CHECK(memory != MAP_FAILED);
#endif
  return memory;
}

enum class OpenStatus {
  kOk,
  kMissing,
  kBad,       // Not a table of this version: to be replaced.
  kUnusable,  // To be left alone.
};

GoogleString RandomSuffix() {
  uint8 random[8];
  RAND_bytes(random, sizeof(random));
  GoogleString suffix;
  for (uint8 byte : random) {
    StrAppend(&suffix, IntegerToString(byte), "-");
  }
  suffix.pop_back();
  return suffix;
}

#ifdef _WIN32

GoogleString LastError() {
  return StrCat("error ", Integer64ToString(GetLastError()));
}

HANDLE OpenShared(const GoogleString& path, DWORD disposition) {
  return CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     nullptr, disposition,
                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                     nullptr);
}

OpenStatus OpenAndMap(const GoogleString& path, size_t size, size_t header_size,
                      bool (*header_ok)(const void*), void** memory,
                      GoogleString* why) {
  HANDLE file = OpenShared(path, OPEN_EXISTING);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    *why = LastError();
    return error == ERROR_FILE_NOT_FOUND ? OpenStatus::kMissing
                                         : OpenStatus::kUnusable;
  }
  BY_HANDLE_FILE_INFORMATION info;
  if (!GetFileInformationByHandle(file, &info) ||
      (info.dwFileAttributes &
       (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
    *why = "it is not a regular file";
    CloseHandle(file);
    return OpenStatus::kUnusable;
  }
  const uint64 file_size =
      (static_cast<uint64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (file_size != size) {
    CloseHandle(file);
    return OpenStatus::kBad;
  }
  HANDLE mapping =
      CreateFileMappingA(file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
  *why = LastError();
  CloseHandle(file);
  if (mapping == nullptr) {
    return OpenStatus::kUnusable;
  }
  void* mapped = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
  *why = LastError();
  CloseHandle(mapping);
  if (mapped == nullptr) {
    return OpenStatus::kUnusable;
  }
  if (!header_ok(mapped)) {
    UnmapViewOfFile(mapped);
    return OpenStatus::kBad;
  }
  *memory = mapped;
  return OpenStatus::kOk;
}

// Writes the file under a name of its own and then gives it `path`, unless
// there is a file of that name by then.
bool WriteNew(const GoogleString& path, const void* contents, size_t size,
              GoogleString* why) {
  const GoogleString temp = StrCat(path, ".tmp.", RandomSuffix());
  HANDLE file = OpenShared(temp, CREATE_NEW);
  if (file == INVALID_HANDLE_VALUE) {
    *why = LastError();
    return false;
  }
  DWORD written = 0;
  bool ok =
      WriteFile(file, contents, static_cast<DWORD>(size), &written, nullptr) &&
      written == size && FlushFileBuffers(file);
  *why = LastError();
  CloseHandle(file);
  if (ok && !MoveFileExA(temp.c_str(), path.c_str(), 0)) {
    const DWORD error = GetLastError();
    *why = LastError();
    ok = error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS;
  }
  DeleteFileA(temp.c_str());  // Gone already when it was moved.
  return ok;
}

bool MoveAside(const GoogleString& path) {
  return MoveFileExA(path.c_str(), StrCat(path, ".bad").c_str(),
                     MOVEFILE_REPLACE_EXISTING);
}

// Two processes that find one damaged file at the same moment can end up with
// a table each until they restart.
struct DirectoryLock {
  explicit DirectoryLock(const GoogleString& directory) {}
};

#else  // !_WIN32

// Held while a damaged file is replaced. Without it (when the directory
// cannot be locked) the replacement still works for one process.
class DirectoryLock {
 public:
  explicit DirectoryLock(const GoogleString& directory)
      : fd_(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {
    if (fd_ >= 0) {
      flock(fd_, LOCK_EX);
    }
  }
  ~DirectoryLock() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }

 private:
  const int fd_;
  DirectoryLock(const DirectoryLock&) = delete;
  DirectoryLock& operator=(const DirectoryLock&) = delete;
};

GoogleString LastError() { return strerror(errno); }

// A mapping of a file on a network filesystem can fail at any access.
bool IsOnNetworkFilesystem(int fd) {
  struct statfs info;
  if (fstatfs(fd, &info) != 0) {
    return false;
  }
#ifdef __linux__
  constexpr uint32 kNfs = 0x6969, kSmb = 0x517b, kCifs = 0xff534d42,
                   kSmb2 = 0xfe534d42;
  const uint32 type = static_cast<uint32>(info.f_type);
  return type == kNfs || type == kSmb || type == kCifs || type == kSmb2;
#else
  return (info.f_flags & MNT_LOCAL) == 0;
#endif
}

// Every check comes before the file is mapped, and nothing is ever written to
// a file that fails one: another process may have it mapped.
OpenStatus OpenAndMap(const GoogleString& path, size_t size, size_t header_size,
                      bool (*header_ok)(const void*), void** memory,
                      GoogleString* why) {
  const int fd =
      open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    *why = LastError();
    return errno == ENOENT ? OpenStatus::kMissing : OpenStatus::kUnusable;
  }
  struct Closer {
    ~Closer() { close(fd); }
    int fd;
  } closer{fd};

  struct stat info;
  // The process that makes the file removes its temporary name just after it
  // gave it this one.
  for (int i = 0;; ++i) {
    if (fstat(fd, &info) != 0) {
      *why = LastError();
      return OpenStatus::kUnusable;
    }
    if (!S_ISREG(info.st_mode)) {
      *why = "it is not a regular file";
      return OpenStatus::kUnusable;
    }
    if (info.st_uid != geteuid()) {
      *why = "it belongs to another user";
      return OpenStatus::kUnusable;
    }
    if (info.st_nlink == 1) {
      break;
    }
    if (i == 40) {
      return OpenStatus::kBad;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (IsOnNetworkFilesystem(fd)) {
    *why = "it is on a network filesystem";
    return OpenStatus::kUnusable;
  }
  std::unique_ptr<char[]> header(new char[header_size]);
  if (static_cast<size_t>(info.st_size) != size ||
      pread(fd, header.get(), header_size, 0) !=
          static_cast<ssize_t>(header_size) ||
      !header_ok(header.get())) {
    return OpenStatus::kBad;
  }
  void* mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (mapped == MAP_FAILED) {
    *why = LastError();
    return OpenStatus::kUnusable;
  }
  *memory = mapped;
  return OpenStatus::kOk;
}

// Writes the file under a name of its own and then gives it `path`, unless
// there is a file of that name by then. All bytes are written, so a disk
// without room shows here and not at a later access of the mapping.
bool WriteNew(const GoogleString& path, const void* contents, size_t size,
              GoogleString* why) {
  const GoogleString temp = StrCat(path, ".tmp.", RandomSuffix());
  const int fd =
      open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
           S_IRUSR | S_IWUSR);
  if (fd < 0) {
    *why = LastError();
    return false;
  }
  bool ok = true;
  const char* from = static_cast<const char*>(contents);
  for (size_t left = size; ok && left > 0;) {
    const ssize_t written = write(fd, from, left);
    if (written > 0) {
      from += written;
      left -= written;
    } else if (written == 0 || errno != EINTR) {
      ok = false;
    }
  }
  ok = ok && fsync(fd) == 0;
  if (!ok) {
    *why = LastError();
  }
  close(fd);
  if (ok && link(temp.c_str(), path.c_str()) != 0) {
    *why = LastError();
    ok = errno == EEXIST;
  }
  unlink(temp.c_str());
  return ok;
}

bool MoveAside(const GoogleString& path) {
  return rename(path.c_str(), StrCat(path, ".bad").c_str()) == 0;
}

#endif  // _WIN32

}  // namespace

void IntegrityPinTable::Initialize(int64 now_ms, Layout* layout) {
  memcpy(layout->magic, kMagic, sizeof(kMagic));
  layout->size = sizeof(Layout);
  RAND_bytes(layout->seed, sizeof(layout->seed));
  layout->created_ms = now_ms;
}

std::unique_ptr<IntegrityPinTable> IntegrityPinTable::CreateAnonymous(
    int64 now_ms) {
  Layout* layout = static_cast<Layout*>(MapAnonymous(sizeof(Layout)));
  Initialize(now_ms, layout);
  return std::unique_ptr<IntegrityPinTable>(
      new IntegrityPinTable(layout, false));
}

std::unique_ptr<IntegrityPinTable> IntegrityPinTable::Open(
    const GoogleString& directory, int64 now_ms, MessageHandler* handler) {
  static_assert(sizeof(Layout) == 4096 + 8 * kBuckets * kSlotsPerBucket);
  static_assert(offsetof(Layout, slots) == 4096);
  const GoogleString path = StrCat(directory, "/", kFileName);
  auto header_ok = [](const void* header) {
    uint64 size;
    memcpy(&size, static_cast<const char*>(header) + offsetof(Layout, size),
           sizeof(size));
    return memcmp(header, kMagic, sizeof(kMagic)) == 0 &&
           size == sizeof(Layout);
  };
  GoogleString why = "it keeps changing";
  std::unique_ptr<DirectoryLock> lock;
  // Each round ends with a file that this or another process put there; more
  // than a few rounds means that something else interferes.
  for (int i = 0; i < 10; ++i) {
    void* memory = nullptr;
    const OpenStatus status =
        OpenAndMap(path, sizeof(Layout), offsetof(Layout, slots), header_ok,
                   &memory, &why);
    if (status == OpenStatus::kOk) {
      return std::unique_ptr<IntegrityPinTable>(
          new IntegrityPinTable(static_cast<Layout*>(memory), true));
    }
    if (status == OpenStatus::kUnusable) {
      break;
    }
    if (status == OpenStatus::kBad) {
      if (lock == nullptr) {
        // Another process may be replacing it: look again when it is done,
        // so that its new file is not taken for the damaged one.
        lock = std::make_unique<DirectoryLock>(directory);
        continue;
      }
      handler->Message(kWarning,
                       "%s is damaged. It is renamed to %s.bad and a new one "
                       "is made.",
                       path.c_str(), path.c_str());
      if (!MoveAside(path)) {
        why = LastError();
        break;
      }
    }
    std::unique_ptr<Layout> fresh = std::make_unique<Layout>();
    Initialize(now_ms, fresh.get());
    if (!WriteNew(path, fresh.get(), sizeof(Layout), &why)) {
      break;
    }
  }
  handler->Message(
      kWarning,
      "Cannot use %s (%s). Which files pages name with an integrity hash is "
      "kept in memory instead, and is forgotten when the server restarts.",
      path.c_str(), why.c_str());
  return CreateAnonymous(now_ms);
}

IntegrityPinTable::~IntegrityPinTable() {
#ifdef _WIN32
  if (persistent_) {
    UnmapViewOfFile(layout_);
  } else {
    VirtualFree(layout_, 0, MEM_RELEASE);
  }
#else
  munmap(layout_, sizeof(Layout));
#endif
}

int64 IntegrityPinTable::created_ms() const { return layout_->created_ms; }

// Keyed with the seed, so nobody can choose names that share a bucket.
uint64 IntegrityPinTable::Hash(StringPiece owner, StringPiece name) const {
  const uint64 owner_size = owner.size();
  SHA256_CTX sha;
  SHA256_Init(&sha);
  SHA256_Update(&sha, layout_->seed, sizeof(layout_->seed));
  SHA256_Update(&sha, &owner_size, sizeof(owner_size));
  SHA256_Update(&sha, owner.data(), owner.size());
  SHA256_Update(&sha, name.data(), name.size());
  uint8 digest[SHA256_DIGEST_LENGTH];
  SHA256_Final(digest, &sha);
  uint64 hash;
  memcpy(&hash, digest, sizeof(hash));
  return hash;
}

IntegrityPinTable::PinResult IntegrityPinTable::Pin(StringPiece owner,
                                                    StringPiece name,
                                                    int64 now_ms) {
  const int64 today = DayOf(now_ms);
  const uint64 hash = Hash(owner, name);
  uint64* bucket = layout_->slots[hash % kBuckets];
  const uint64 wanted = MakeSlot(hash, today);
  // Every lost race means that another writer changed the bucket, perhaps by
  // adding this very name, so the whole bucket is read again.
  while (true) {
    int room = -1;
    uint64 room_value = 0;
    bool retry = false;
    for (int i = 0; i < kSlotsPerBucket; ++i) {
      uint64 slot = Load(bucket[i]);
      if (slot != 0 && (slot & kTagMask) == (wanted & kTagMask)) {
        if (slot == wanted || Replace(&bucket[i], &slot, wanted)) {
          return PinResult::kKnown;
        }
        retry = true;
        break;
      }
      if (slot == 0) {
        // Slots are filled in order and never emptied: nothing follows.
        room = i;
        room_value = 0;
        break;
      }
      if (!IsRecent(slot, today)) {
        // An age below zero means a clock that was wrong: goes first.
        const uint64 age = static_cast<uint64>(Age(slot, today));
        if (room == -1 || age > static_cast<uint64>(Age(room_value, today))) {
          room = i;
          room_value = slot;
        }
      }
    }
    if (retry) {
      continue;
    }
    if (room == -1) {
      return PinResult::kNoRoom;
    }
    if (Replace(&bucket[room], &room_value, wanted)) {
      return PinResult::kAdded;
    }
  }
}

IntegrityPinTable::Answer IntegrityPinTable::Lookup(StringPiece owner,
                                                    StringPiece name,
                                                    int64 now_ms) const {
  const int64 today = DayOf(now_ms);
  const uint64 hash = Hash(owner, name);
  const uint64* bucket = layout_->slots[hash % kBuckets];
  bool full = true;
  for (int i = 0; i < kSlotsPerBucket; ++i) {
    const uint64 slot = Load(bucket[i]);
    if (slot == 0) {
      return Answer::kNotPinned;
    }
    if ((slot & kTagMask) == (hash & kTagMask)) {
      return Answer::kPinned;
    }
    full = full && IsRecent(slot, today);
  }
  return full ? Answer::kFullBucket : Answer::kNotPinned;
}

uint64 IntegrityPinTable::WildcardTag(StringPiece owner) const {
  return Hash(owner, "") & kTagMask;  // No URL has an empty name.
}

int IntegrityPinTable::FindWildcard(uint64 tag, int64 today) const {
  for (int i = 0; i < kMaxWildcards; ++i) {
    const uint64 slot = Load(layout_->wildcards[i]);
    if ((slot & kTagMask) == tag && IsActiveWildcard(slot, today)) {
      return i;
    }
  }
  return -1;
}

void IntegrityPinTable::PinEverything(StringPiece owner, int64 now_ms) {
  const int64 today = DayOf(now_ms);
  const uint64 tag = WildcardTag(owner);
  const uint64 wanted = MakeSlot(tag, today);
  std::atomic_ref<uint64>(layout_->any_wildcard)
      .store(1, std::memory_order_release);
  while (true) {
    int place = FindWildcard(tag, today);
    for (int i = 0; place == -1 && i < kMaxWildcards; ++i) {
      if (!IsActiveWildcard(Load(layout_->wildcards[i]), today)) {
        place = i;
      }
    }
    uint64* slot =
        place == -1 ? &layout_->all_wildcard : &layout_->wildcards[place];
    uint64 seen = Load(*slot);
    if (seen == wanted) {
      return;
    }
    // The slot may have been taken since it was chosen.
    if (place != -1 && (seen & kTagMask) != tag &&
        IsActiveWildcard(seen, today)) {
      continue;
    }
    if (Replace(slot, &seen, wanted)) {
      return;
    }
  }
}

bool IntegrityPinTable::IsEverythingPinned(StringPiece owner,
                                           int64 now_ms) const {
  if (Load(layout_->any_wildcard) == 0) {
    return false;
  }
  const int64 today = DayOf(now_ms);
  return IsActiveWildcard(Load(layout_->all_wildcard), today) ||
         FindWildcard(WildcardTag(owner), today) != -1;
}

IntegrityPinTable::Usage IntegrityPinTable::GetUsage(int64 now_ms) const {
  const int64 today = DayOf(now_ms);
  Usage usage;
  for (const auto& bucket : layout_->slots) {
    int recent = 0;
    for (const uint64& word : bucket) {
      const uint64 slot = Load(word);
      if (slot != 0) {
        ++usage.pins;
        recent += IsRecent(slot, today) ? 1 : 0;
      }
    }
    usage.full_buckets += recent == kSlotsPerBucket ? 1 : 0;
  }
  for (const uint64& word : layout_->wildcards) {
    usage.wildcards += IsActiveWildcard(Load(word), today) ? 1 : 0;
  }
  usage.wildcards +=
      IsActiveWildcard(Load(layout_->all_wildcard), today) ? 1 : 0;
  return usage;
}

bool IntegrityPinTable::ClaimFullBucketLog(int64 now_ms) {
  return ClaimDay(&layout_->full_bucket_log_day, DayOf(now_ms));
}

bool IntegrityPinTable::ClaimWildcardLog(StringPiece owner, int64 now_ms) {
  const int64 today = DayOf(now_ms);
  const int place = FindWildcard(WildcardTag(owner), today);
  return ClaimDay(place == -1 ? &layout_->all_wildcard_log_day
                              : &layout_->wildcard_log_days[place],
                  today);
}

}  // namespace net_instaweb

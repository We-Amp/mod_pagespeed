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

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <iterator>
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

const char IntegrityPinTable::kFileName[] = "integrity-pins.v2";

namespace {

constexpr char kMagic[16] = "integrity-pins2";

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

// Whether an entry still keeps a bucket full for Lookup(): one day longer than
// it is recent. A name that finds no room when the entries are a day old has
// to count as pinned until the end of the next day, like one that is stored.
bool FillsBucket(uint64 slot, int64 today) {
  const int64 age = Age(slot, today);
  return age >= -1 && age <= 2;
}

// A mark is good for `days` after its day.
bool IsActive(uint64 slot, int64 today, int days) {
  const int64 age = Age(slot, today);
  return slot != 0 && age >= -1 && age <= days;
}

// As long as a pin is kept, see IsRecent().
constexpr int kOverBudgetDays = 1;

// Another process can be past midnight already.
bool IsFromToday(uint64 slot, int64 today) {
  const int64 age = Age(slot, today);
  return slot != 0 && age >= -1 && age <= 0;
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

// Days on which owners were marked, in `size` places.
template <int size>
struct OwnerMarks {
  uint64 any;  // Not 0 once an owner was marked.
  uint64 all;  // The slot for owners that found no room below.
  uint64 all_log_day;
  uint64 owners[size];
  uint64 log_days[size];
};

// The index of the active slot of the owner, or -1.
template <int size>
int FindMark(const OwnerMarks<size>& marks, uint64 tag, int64 today, int days) {
  for (int i = 0; i < size; ++i) {
    const uint64 slot = Load(marks.owners[i]);
    if ((slot & kTagMask) == tag && IsActive(slot, today, days)) {
      return i;
    }
  }
  return -1;
}

// `tag` is a function, because a tag costs a hash and is seldom needed.
template <int size, typename Tag>
bool IsMarked(const OwnerMarks<size>& marks, Tag tag, int64 today, int days) {
  return Load(marks.any) != 0 && (IsActive(Load(marks.all), today, days) ||
                                  FindMark(marks, tag(), today, days) != -1);
}

template <int size>
void Mark(uint64 tag, int64 today, int days, OwnerMarks<size>* marks) {
  const uint64 wanted = MakeSlot(tag, today);
  std::atomic_ref<uint64>(marks->any).store(1, std::memory_order_release);
  while (true) {
    // One pass: all who mark this owner now see the same first free place, or
    // the one that took it.
    int place = -1;
    for (int i = 0; i < size; ++i) {
      const uint64 slot_i = Load(marks->owners[i]);
      if (!IsActive(slot_i, today, days)) {
        place = place == -1 ? i : place;
      } else if ((slot_i & kTagMask) == tag) {
        place = i;
        break;
      }
    }
    uint64* slot = place == -1 ? &marks->all : &marks->owners[place];
    uint64 seen = Load(*slot);
    if (IsFromToday(seen, today) && (place == -1 || (seen & kTagMask) == tag)) {
      return;
    }
    // The slot may have been taken since it was chosen.
    if (place != -1 && (seen & kTagMask) != tag &&
        IsActive(seen, today, days)) {
      continue;
    }
    if (Replace(slot, &seen, wanted)) {
      return;
    }
  }
}

template <int size>
IntegrityPinTable::LogClaim ClaimMarkLog(uint64 tag, int64 today, int days,
                                         OwnerMarks<size>* marks) {
  const int place = FindMark(*marks, tag, today, days);
  if (place != -1) {
    return ClaimDay(&marks->log_days[place], today)
               ? IntegrityPinTable::LogClaim::kServer
               : IntegrityPinTable::LogClaim::kNone;
  }
  return IsActive(Load(marks->all), today, days) &&
                 ClaimDay(&marks->all_log_day, today)
             ? IntegrityPinTable::LogClaim::kAllServers
             : IntegrityPinTable::LogClaim::kNone;
}

template <int size>
int CountMarks(const OwnerMarks<size>& marks, int64 today, int days) {
  int count = IsActive(Load(marks.all), today, days) ? 1 : 0;
  for (const uint64& word : marks.owners) {
    count += IsActive(Load(word), today, days) ? 1 : 0;
  }
  return count;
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
  OwnerMarks<kMaxWildcards> wildcards;
  uint64 foreign_name_refused;  // The day, as in a slot.
  uint64 foreign_name_log_day;
  uint64 shared_budget_used;  // As in budgets_used.

  // Which server has which budget on which day, and what it has used of it:
  // the day and, above it, the number of places.
  alignas(4096) uint64 budget_servers[kMaxServers];
  uint64 budgets_used[kMaxServers];
  OwnerMarks<kMaxServers> over_budget;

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
  constexpr size_t kHeaderSize = offsetof(Layout, budget_servers);
  static_assert(kHeaderSize == 4096);
  static_assert(offsetof(Layout, slots) == size_t{10} * 4096);
  static_assert(sizeof(Layout) ==
                offsetof(Layout, slots) +
                    sizeof(uint64) * kBuckets * kSlotsPerBucket);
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
        OpenAndMap(path, sizeof(Layout), kHeaderSize, header_ok, &memory, &why);
    if (status == OpenStatus::kOk) {
      std::unique_ptr<IntegrityPinTable> table(
          new IntegrityPinTable(static_cast<Layout*>(memory), true));
      table->RestoreSigns();
      return table;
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
                                                    StringPiece server,
                                                    int64 now_ms) {
  const int64 today = DayOf(now_ms);
  const uint64 hash = Hash(owner, name);
  // Two processes that store or renew the same name at the same moment both
  // pay for it; that is rare and only counts too much.
  PinResult charged = PinResult::kKnown;  // Not asked yet.
  // False when the name is refused. The marks are set then.
  auto charge = [&] {
    if (charged == PinResult::kKnown) {
      charged = Charge(OwnerTag(server), today);
    }
    if (charged == PinResult::kAdded) {
      return true;
    }
    if (owner != server &&
        !IsFromToday(Load(layout_->foreign_name_refused), today)) {
      std::atomic_ref<uint64>(layout_->foreign_name_refused)
          .store(MakeSlot(0, today), std::memory_order_release);
    }
    Mark(OwnerTag(server), today, kOverBudgetDays, &layout_->over_budget);
    return false;
  };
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
        if (IsFromToday(slot, today)) {
          return PinResult::kKnown;
        }
        if (!charge()) {
          return charged;
        }
        if (Replace(&bucket[i], &slot, wanted)) {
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
    if (!charge()) {
      return charged;
    }
    if (Replace(&bucket[room], &room_value, wanted)) {
      return PinResult::kAdded;
    }
  }
}

// Charge() fills the budget places in order and never empties them, and Pin()
// stores or refuses a name only after it. Mark() sets `any` before its mark.
// All of these writes release and the loads here and in Lookup()
// acquire, so whoever can see a name or a mark sees these words too.
// RestoreSigns() sees to files that a crash left without them.
bool IntegrityPinTable::IsUnused() const {
  return Load(layout_->budget_servers[0]) == 0 &&
         Load(layout_->wildcards.any) == 0 &&
         Load(layout_->over_budget.any) == 0;
}

// The system writes the pages of the file to disk in any order. After a crash
// of the machine the names or marks can be there without the words that say
// so. Those are set again here, before this process uses the table. When they
// are set for nothing the only cost is time.
void IntegrityPinTable::RestoreSigns() {
  auto is_empty = [](const auto& words) {
    return std::all_of(std::begin(words), std::end(words),
                       [](const uint64& word) { return Load(word) == 0; });
  };
  auto restore = [&](auto* marks) {
    if (Load(marks->any) == 0 &&
        !(Load(marks->all) == 0 && is_empty(marks->owners))) {
      std::atomic_ref<uint64>(marks->any).store(1, std::memory_order_release);
    }
  };
  restore(&layout_->wildcards);
  restore(&layout_->over_budget);
  if (IsUnused() &&
      !(Load(layout_->foreign_name_refused) == 0 &&
        Load(layout_->shared_budget_used) == 0 &&
        is_empty(layout_->budget_servers) && is_empty(layout_->budgets_used) &&
        std::all_of(std::begin(layout_->slots), std::end(layout_->slots),
                    is_empty))) {
    // A place of 1970, which Charge() may take. Whoever was first is right.
    uint64 seen = 0;
    Replace(&layout_->budget_servers[0], &seen, MakeSlot(0, 1));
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
    full = full && FillsBucket(slot, today);
  }
  return full ? Answer::kFullBucket : Answer::kNotPinned;
}

uint64 IntegrityPinTable::OwnerTag(StringPiece owner) const {
  return Hash(owner, "") & kTagMask;  // No URL has an empty name.
}

uint64 IntegrityPinTable::ImagesTag(StringPiece server) const {
  return Hash(server, "images") & kTagMask;  // A name starts with '/'.
}

IntegrityPinTable::PinResult IntegrityPinTable::Charge(uint64 server_tag,
                                                       int64 today) {
  uint64* used = nullptr;
  uint64 day = static_cast<uint64>(today) & kDayMask;
  while (used == nullptr) {
    int room = -1;
    for (int i = 0; used == nullptr && i < kMaxServers; ++i) {
      const uint64 slot = Load(layout_->budget_servers[i]);
      if (!IsFromToday(slot, today)) {
        room = room == -1 ? i : room;
      } else if ((slot & kTagMask) == server_tag) {
        used = &layout_->budgets_used[i];
        day = slot & kDayMask;
      }
    }
    if (used == nullptr && room == -1) {
      used = &layout_->shared_budget_used;
    } else if (used == nullptr) {
      uint64 seen = Load(layout_->budget_servers[room]);
      if (!IsFromToday(seen, today)) {
        Replace(&layout_->budget_servers[room], &seen,
                MakeSlot(server_tag, today));
      }
      // Whoever won: the first place of this server is the one that counts.
    }
  }
  uint64 seen = Load(*used);
  while (true) {
    const uint64 count = (seen & kDayMask) == day ? seen >> 16 : 0;
    if (count >= kMaxPlacesPerDay) {
      return used == &layout_->shared_budget_used ? PinResult::kOverSharedBudget
                                                  : PinResult::kOverBudget;
    }
    if (Replace(used, &seen, ((count + 1) << 16) | day)) {
      return PinResult::kAdded;
    }
  }
}

void IntegrityPinTable::PinEverything(StringPiece owner, int64 now_ms) {
  Mark(OwnerTag(owner), DayOf(now_ms), kWildcardDays, &layout_->wildcards);
}

bool IntegrityPinTable::IsEverythingPinned(StringPiece owner,
                                           int64 now_ms) const {
  return IsMarked(
      layout_->wildcards, [&] { return OwnerTag(owner); }, DayOf(now_ms),
      kWildcardDays);
}

bool IntegrityPinTable::IsOverBudget(StringPiece server, bool images,
                                     int64 now_ms) const {
  return IsMarked(
      layout_->over_budget,
      [&] { return images ? ImagesTag(server) : OwnerTag(server); },
      DayOf(now_ms), kOverBudgetDays);
}

void IntegrityPinTable::NoteRefusedImage(StringPiece server, int64 now_ms) {
  Mark(ImagesTag(server), DayOf(now_ms), kOverBudgetDays,
       &layout_->over_budget);
}

bool IntegrityPinTable::WasForeignNameRefused(int64 now_ms) const {
  return IsActive(Load(layout_->foreign_name_refused), DayOf(now_ms),
                  kOverBudgetDays);
}

IntegrityPinTable::Usage IntegrityPinTable::GetUsage(int64 now_ms) const {
  const int64 today = DayOf(now_ms);
  Usage usage;
  for (const auto& bucket : layout_->slots) {
    int filled = 0;
    for (const uint64& word : bucket) {
      const uint64 slot = Load(word);
      if (slot != 0) {
        ++usage.pins;
        filled += FillsBucket(slot, today) ? 1 : 0;
      }
    }
    usage.full_buckets += filled == kSlotsPerBucket ? 1 : 0;
  }
  usage.wildcards = CountMarks(layout_->wildcards, today, kWildcardDays);
  for (const uint64& word : layout_->budget_servers) {
    usage.budgets += IsFromToday(Load(word), today) ? 1 : 0;
  }
  usage.over_budget = CountMarks(layout_->over_budget, today, kOverBudgetDays);
  return usage;
}

bool IntegrityPinTable::ClaimFullBucketLog(int64 now_ms) {
  return ClaimDay(&layout_->full_bucket_log_day, DayOf(now_ms));
}

IntegrityPinTable::LogClaim IntegrityPinTable::ClaimWildcardLog(
    StringPiece owner, int64 now_ms) {
  return ClaimMarkLog(OwnerTag(owner), DayOf(now_ms), kWildcardDays,
                      &layout_->wildcards);
}

IntegrityPinTable::LogClaim IntegrityPinTable::ClaimOverBudgetLog(
    StringPiece server, int64 now_ms) {
  return ClaimMarkLog(OwnerTag(server), DayOf(now_ms), kOverBudgetDays,
                      &layout_->over_budget);
}

bool IntegrityPinTable::ClaimForeignNameLog(int64 now_ms) {
  return ClaimDay(&layout_->foreign_name_log_day, DayOf(now_ms));
}

}  // namespace net_instaweb

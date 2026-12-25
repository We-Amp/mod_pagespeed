// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/file_owner.h"

#ifndef _WIN32

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

SetOwnerResult SetOwnerThroughDescriptor(const GoogleString& path, uid_t uid,
                                         gid_t gid, OwnerMatch match,
                                         GoogleString* error) {
  // The path must be a plain file or directory owned by the configured
  // user: O_NOFOLLOW, and no wait on a path that is neither (O_NONBLOCK,
  // O_NOCTTY).  Trailing slashes are dropped first: the configured path may
  // carry them, and with one O_NOFOLLOW would not apply to the last name.
  GoogleString name = path;
  while (name.size() > 1 && name.back() == '/') {
    name.pop_back();
  }
  int fd = -1;
  do {
    fd = open(name.c_str(),
              O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    if (errno == ELOOP) {
      *error = "not a plain file or directory";
      return SetOwnerResult::kSymbolicLink;
    }
    *error = strerror(errno);
    return SetOwnerResult::kFailed;
  }
  bool ok = false;
  struct stat st;
  if (fstat(fd, &st) != 0) {
    *error = strerror(errno);
  } else if (!S_ISDIR(st.st_mode) &&
             !(S_ISREG(st.st_mode) && st.st_nlink == 1)) {
    *error = "not a plain file or directory";
  } else {
    const bool already_right =
        st.st_uid == uid &&
        (match == OwnerMatch::kUserOnly || st.st_gid == gid);
    // fchown only when the owner is not already right.
    if (already_right || fchown(fd, uid, gid) == 0) {
      ok = true;
    } else {
      *error = strerror(errno);
    }
  }
  close(fd);
  return ok ? SetOwnerResult::kDone : SetOwnerResult::kFailed;
}

namespace {

constexpr char kProbePrefix[] = ".owner.";

// The name of a file that OwnerOfNewFiles() makes, with what mkstemp() puts
// in the place of XXXXXX.
bool IsProbeName(StringPiece name) {
  constexpr size_t kPrefix = sizeof(kProbePrefix) - 1;
  return name.size() == kPrefix + 6 &&
         strings::StartsWith(name, kProbePrefix) &&
         std::all_of(name.begin() + kPrefix, name.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z');
         });
}

}  // namespace

bool OwnerOfNewFiles(const GoogleString& directory, uid_t* uid, gid_t* gid) {
  GoogleString name = StrCat(directory, "/", kProbePrefix, "XXXXXX");
  const int fd = mkstemp(name.data());
  struct stat st;
  if (fd < 0) {
    // A full or read-only disk says nothing about the owner.
    *uid = geteuid();
    *gid = getegid();
    return stat(directory.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  }
  const bool ok = fstat(fd, &st) == 0;
  close(fd);
  unlink(name.c_str());
  if (ok) {
    *uid = st.st_uid;
    *gid = st.st_gid;
  }
  return ok;
}

namespace {

// Everyone can write here, and rename and remove what others made. With the
// sticky bit a directory is shared on purpose, like /tmp.
bool IsOpenDirectory(const struct stat& st) {
  return S_ISDIR(st.st_mode) && (st.st_mode & S_IWOTH) != 0 &&
         (st.st_mode & S_ISVTX) == 0;
}

// Returns whether the directory is closed to others now. Some mounts show one
// fixed mode, and accept the change without making it.
bool CloseDirectory(int fd, const struct stat& before) {
  struct stat after;
  // The owner may be new, and keeps what everyone could do.
  const mode_t mode = before.st_mode | ((before.st_mode & S_IRWXO) << 6);
  return fchmod(fd, mode & 07777 & ~(S_IWGRP | S_IWOTH)) == 0 &&
         fstat(fd, &after) == 0 && !IsOpenDirectory(after);
}

std::vector<FolderEntry>::const_iterator FindEntry(
    const std::vector<FolderEntry>& entries, const GoogleString& name) {
  return std::find_if(
      entries.begin(), entries.end(), [&name](const FolderEntry& entry) {
        return entry.is_prefix ? strings::StartsWith(name, entry.name)
                               : name == entry.name;
      });
}

int OpenDirectory(const GoogleString& path, int flags) {
  return open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | flags);
}

// The names in the directory of `fd`, which stays open.
std::vector<GoogleString> NamesIn(int fd) {
  std::vector<GoogleString> names;
  const int copy = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  DIR* dir = copy < 0 ? nullptr : fdopendir(copy);
  if (dir == nullptr) {
    if (copy >= 0) {
      close(copy);
    }
    return names;
  }
  while (const struct dirent* entry = readdir(dir)) {
    const GoogleString name = entry->d_name;
    if (name != "." && name != "..") {
      names.push_back(name);
    }
  }
  closedir(dir);
  return names;
}

// Makes `worker` the owner of the open directory `fd`, so that it can write
// there once the directory is closed. The group stays, so nobody gains access.
// Not for a directory of a third account that holds more than `entries`: that
// one is not ours. False, with the reason in *why, when the owner is another.
bool GiveToWorker(int fd, const GoogleString& folder, uid_t worker,
                  const std::vector<FolderEntry>& entries, struct stat* st,
                  GoogleString* why) {
  uid_t uid;
  gid_t gid;
  // Root can write anywhere, and some mounts show one owner for everything.
  if (st->st_uid == worker || worker == 0 ||
      (worker == geteuid() && OwnerOfNewFiles(folder, &uid, &gid) &&
       st->st_uid == uid)) {
    return true;
  }
  if (st->st_uid != 0 && st->st_uid != geteuid()) {
    for (const GoogleString& name : NamesIn(fd)) {
      if (!IsProbeName(name) && FindEntry(entries, name) == entries.end()) {
        *why = "it belongs to another account and holds other files";
        return false;
      }
    }
  }
  if (fchown(fd, worker, static_cast<gid_t>(-1)) != 0) {
    *why = strerror(errno);
    return false;
  }
  // Some mounts accept the change without making it.
  if (fstat(fd, st) != 0 || st->st_uid != worker) {
    *why = "the owner did not change";
    return false;
  }
  return true;
}

// An earlier version may have created the parents of a folder open to
// everyone. One that holds nothing but our folder is closed; about any other
// the operator has to decide, because something else may depend on it. One of
// `configured` is left to its own SecureFolder().
void CloseParents(const GoogleString& folder, uid_t worker,
                  const StringSet& configured, MessageHandler* handler) {
  for (size_t slash = folder.find('/', 1); slash != GoogleString::npos;
       slash = folder.find('/', slash + 1)) {
    const GoogleString parent = folder.substr(0, slash);
    if (configured.count(parent) != 0 ||
        configured.count(StrCat(parent, "/")) != 0) {
      continue;
    }
    const int fd = OpenDirectory(parent, 0);
    if (fd < 0) {
      continue;
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && IsOpenDirectory(st)) {
      const bool ours =
          st.st_uid == 0 || st.st_uid == geteuid() || st.st_uid == worker;
      if (!ours || NamesIn(fd).size() != 1 || !CloseDirectory(fd, st)) {
        handler->Message(kWarning,
                         "Every user of this machine can write to %s, and so "
                         "replace %s. Take that permission away unless "
                         "something else needs it.",
                         parent.c_str(), folder.c_str());
      }
    }
    close(fd);
  }
}

}  // namespace

void SecureFolder(const GoogleString& path, uid_t worker,
                  const std::vector<FolderEntry>& entries,
                  const StringSet& configured, MessageHandler* handler) {
  GoogleString folder = path;
  while (folder.size() > 1 && folder.back() == '/') {
    folder.pop_back();
  }
  if (folder.empty() || folder[0] != '/') {
    return;
  }
  CloseParents(folder, worker, configured, handler);

  const int fd = OpenDirectory(folder, O_NOFOLLOW);
  struct stat st;
  if (fd < 0) {
    // A symbolic link and what it points to are the operator's.
    if (stat(folder.c_str(), &st) == 0 && IsOpenDirectory(st)) {
      handler->Message(kWarning,
                       "%s is a symbolic link to a directory that every user "
                       "of this machine can write to. Take that permission "
                       "away.",
                       folder.c_str());
    }
    return;
  }
  bool was_open = false;
  const bool open_before = fstat(fd, &st) == 0 && IsOpenDirectory(st);
  GoogleString why;
  if (open_before && !GiveToWorker(fd, folder, worker, entries, &st, &why)) {
    handler->Message(kWarning,
                     "Every user of this machine can write to %s. It stays "
                     "open, because the workers of this server need it and "
                     "could not be made its owner: %s. Make them its owner "
                     "and take that permission away.",
                     folder.c_str(), why.c_str());
  } else if (open_before) {
    was_open = CloseDirectory(fd, st);
    if (!was_open) {
      handler->Message(kWarning,
                       "Every user of this machine can write to %s, and that "
                       "permission could not be taken away.",
                       folder.c_str());
    }
  }

  // Whether the workers can make a file or directory again that is taken away.
  const bool replaceable =
      worker == geteuid()
          ? faccessat(fd, ".", W_OK, AT_EACCESS) == 0
          : st.st_uid == worker || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0;

  uid_t new_uid = geteuid();
  gid_t new_gid;
  if (was_open) {
    (void)OwnerOfNewFiles(folder, &new_uid, &new_gid);
  }
  int removed = 0;
  for (const GoogleString& name : NamesIn(fd)) {
    if (IsProbeName(name)) {
      // Left behind by a process that was killed.
      if (fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 &&
          S_ISREG(st.st_mode) && st.st_nlink == 1 &&
          (st.st_uid == geteuid() || st.st_uid == new_uid)) {
        unlinkat(fd, name.c_str(), 0);
      }
      continue;
    }
    const auto entry = FindEntry(entries, name);
    if (entry == entries.end() ||
        fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
      continue;
    }
    const bool plain = S_ISREG(st.st_mode) && st.st_nlink == 1;
    const bool writable = S_ISREG(st.st_mode) && (st.st_mode & S_IWOTH) != 0;
    const bool ours = st.st_uid == 0 || st.st_uid == geteuid() ||
                      st.st_uid == worker || st.st_uid == new_uid;
    if (S_ISDIR(st.st_mode)) {
      // Not looked into: moved out of the way when others could put something
      // in it. Not in a folder that stays open, where the next one would be
      // open too.
      if (was_open || (!open_before && replaceable && IsOpenDirectory(st))) {
        const GoogleString aside =
            StrCat(name, ".untrusted-", Integer64ToString(st.st_ino));
        if (renameat(fd, name.c_str(), fd, aside.c_str()) == 0) {
          handler->Message(kInfo,
                           "Every user of this machine could write to %s/%s. "
                           "It is now called %s, and a new one is made when "
                           "needed.",
                           folder.c_str(), name.c_str(), aside.c_str());
        }
      }
      continue;
    }
    bool remove = was_open && (!plain || !ours || writable);
    switch (entry->kind) {
      case FolderEntry::kCache:
        remove = was_open;
        break;
      case FolderEntry::kLog:
        remove = remove || (writable && replaceable);
        break;
      case FolderEntry::kRecord:
        break;
    }
    if (remove) {
      removed += unlinkat(fd, name.c_str(), 0) == 0;
    }
  }
  close(fd);
  if (was_open) {
    handler->Message(kWarning,
                     "Every user of this machine could write to %s. It is "
                     "closed to them now, and %d files in it that they may "
                     "have changed were removed.",
                     folder.c_str(), removed);
  } else if (removed > 0) {
    handler->Message(kInfo,
                     "Removed %d files in %s that every user of this machine "
                     "could write to.",
                     removed, folder.c_str());
  }
}

}  // namespace net_instaweb

#endif  // !_WIN32

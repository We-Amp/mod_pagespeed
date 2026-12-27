// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/file_key_directory_cache.h"

#include "pagespeed/kernel/base/null_message_handler.h"

namespace net_instaweb {
namespace webbotauth {

std::shared_ptr<StaticKeyDirectory> FileKeyDirectoryCache::Get(
    FileSystem* fs, int64 now_ms, const GoogleString& path,
    MessageHandler* handler) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(path);
    // The stat itself is what the request path pays for between changes:
    // serve the last result without touching the file system until the
    // recheck interval has passed.
    if (it != entries_.end() &&
        now_ms - it->second.last_check_ms < kRecheckIntervalMs) {
      return it->second.directory;
    }
  }

  int64 mtime_sec = 0;
  int64 size = 0;
  if (fs == nullptr || path.empty() || !fs->Size(path, &size, handler) ||
      !fs->Mtime(path, &mtime_sec, handler)) {
    // Missing or unreadable: no keys, remembered like any other result so a
    // missing file is not stat'ed on every lookup either.
    if (fs != nullptr && !path.empty()) {
      std::shared_ptr<StaticKeyDirectory> empty =
          std::make_shared<StaticKeyDirectory>(StringPiece());
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[path] = Entry{-1, -1, now_ms, empty};
    }
    return std::make_shared<StaticKeyDirectory>(StringPiece());
  }

  // Whether a read of the file in this very state already failed, and was
  // reported then.
  bool failure_reported = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(path);
    if (it != entries_.end()) {
      if (it->second.mtime_sec == mtime_sec && it->second.size == size) {
        it->second.last_check_ms = now_ms;
        return it->second.directory;
      }
      failure_reported = it->second.failed_mtime_sec == mtime_sec &&
                         it->second.failed_size == size;
    }
  }

  // Read outside the lock; a concurrent reader of the same change just
  // stores an equivalent directory. The read itself enforces the size cap,
  // on the file's length: `size` above is what the file system reports as
  // the file's size, which can be its allocation rather than its length,
  // so it is not what decides whether the file is read.
  GoogleString jwks_doc;
  NullMessageHandler quiet;
  if (!fs->ReadFile(path.c_str(), max_file_bytes_, &jwks_doc,
                    failure_reported ? &quiet : handler)) {
    jwks_doc.clear();
    if (max_file_bytes_ < 0 || size <= max_file_bytes_) {
      // The file is there but could not be read, and it is not reported as
      // larger than the cap. That says nothing about its content, so it is
      // not remembered under the file's modification time and size, which
      // would keep the answer "no keys" for as long as the file stays
      // unchanged: the read is tried again after the interval, without
      // reporting the same failure again. No keys until then; the previous
      // content is never kept, so a key that was removed stops verifying.
      std::shared_ptr<StaticKeyDirectory> empty =
          std::make_shared<StaticKeyDirectory>(StringPiece());
      std::lock_guard<std::mutex> lock(mutex_);
      entries_[path] = Entry{-1, -1, now_ms, empty, mtime_sec, size};
      return empty;
    }
    // Reported as larger than the cap, and the capped read failed: taken as
    // too large, a definite answer for this modification time and size, so
    // the file is not opened again until one of them changes.
  }
  std::shared_ptr<StaticKeyDirectory> directory =
      std::make_shared<StaticKeyDirectory>(jwks_doc);
  std::lock_guard<std::mutex> lock(mutex_);
  entries_[path] = Entry{mtime_sec, size, now_ms, directory};
  return directory;
}

}  // namespace webbotauth
}  // namespace net_instaweb

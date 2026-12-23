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

#include "pagespeed/system/daemon_adapter.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_abi.h"

#ifndef _WIN32
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#else
#include <windows.h>
#endif

namespace net_instaweb {

namespace {

// Conditions already announced in this process.
//
// Process-wide, not per-adapter: a server re-reads its configuration during
// startup and rebuilds its server contexts, so a per-object latch delivers one
// line per rebuild while promising one line per condition.  Keyed on the
// message so a second virtual host failing a DIFFERENT way is still heard --
// the same reasoning the daemon's own version-skew reporting uses.
struct Announcements {
  std::mutex mu;
  std::set<GoogleString> seen;
};

Announcements* announcements() {
  // Allocated once and never freed, deliberately: this is the no-destructor
  // idiom, not an oversight. The object has to outlive every caller, and
  // giving it a destructor would schedule one to run during static
  // destruction, where a late StartupCheck would touch a destroyed mutex.
  //
  // It is also not a leak in any tool's sense -- the pointer lives in static
  // storage, so it stays reachable for the life of the process and leak
  // checkers treat it as a root rather than as lost memory.
  static Announcements* a = new Announcements;
  return a;
}

bool ShouldAnnounce(const GoogleString& message) {
  Announcements* a = announcements();
  std::lock_guard<std::mutex> lock(a->mu);
  return a->seen.insert(message).second;
}

// Start-up refusals already repeated in this process (see
// DaemonAdapter::ReannounceStartupRefusal).  A latch of its own: a child
// process inherits the one above across fork, and in the parent it already
// holds the text, so reusing it would silence every repeat.  Never freed,
// for the same reason as announcements().
Announcements* reannouncements() {
  static Announcements* a = new Announcements;
  return a;
}

bool ShouldReannounce(const GoogleString& message) {
  Announcements* a = reannouncements();
  std::lock_guard<std::mutex> lock(a->mu);
  return a->seen.insert(message).second;
}

// True iff `name` looks like a daemon volume file for `stem`: the stem, then
// "-<digits>", then the rest.  The digit is what keeps an unrelated sibling
// that merely starts with the stem out of the count.
//
// One wrinkle: the cache layer derives the physical volume name by INSERTING
// "-<generation>-<geometry>" before the stem's extension, so a stem of
// "cache.vol" yields "cache-6-<hash>.vol", never "cache.vol-6-<hash>".  An
// extensioned stem is therefore matched as <base> + "-<digit>" + ... + <ext>;
// matching it by plain prefix would find nothing, and the caller would read a
// running, healthy daemon as "volume does not exist yet".
//
// COUPLED TO THE DAEMON'S NAMING, and one exclusion is load-bearing: the
// cache layer can place a small-object companion beside the volume under the
// same stem with a ".small" suffix.  That is part of ONE cache, not a second
// one, so counting it would read a healthy directory as a split.  It is inert
// in shipping configurations today (the small tier is off), which is exactly
// why it has to be handled here rather than discovered later.
bool IsVolumeNameFor(StringPiece name, StringPiece stem) {
  if (StringCaseEndsWith(name, ".small")) {
    return false;
  }
  // Split the stem at its last dot, mirroring the cache layer's
  // std::filesystem split: for an extensioned stem the daemon inserts
  // "-<generation>-<geometry>" before the extension, so the base is the
  // prefix to match and the extension is a required suffix.  The two dot
  // edges differ, and both must agree with the daemon's side:
  //  - a LEADING dot is not an extension on either side (".vol" has stem
  //    ".vol" and no extension, so the daemon appends: ".vol-<maj>-<hash>");
  //  - a TRAILING dot IS one ("cache." splits as stem "cache" plus the
  //    bare-dot extension ".", so the daemon writes "cache-<maj>-<hash>."
  //    and the matched name must END with that dot).  Reading a trailing
  //    dot as extensionless matches the whole "cache." as the prefix -- a
  //    name the daemon never writes, leaving its volume unfindable.
  // An extensionless stem matches by prefix alone.
  StringPiece prefix = stem;
  StringPiece extension;
  const size_t dot = stem.find_last_of('.');
  if (dot != StringPiece::npos && dot > 0) {
    prefix = stem.substr(0, dot);
    extension = stem.substr(dot);
  }
  if (!StringCaseStartsWith(name, prefix)) {
    return false;
  }
  if (!extension.empty() && !StringCaseEndsWith(name, extension)) {
    return false;
  }
  if (name.size() < prefix.size() + extension.size() + 2) {
    return false;
  }
  if (name[prefix.size()] != '-') {
    return false;
  }
  const char c = name[prefix.size() + 1];
  return c >= '0' && c <= '9';
}

// The reachability probe's deadline: the probe runs while the server
// starts, and a daemon that exists but is not accepting (stopped, or its
// accept queue full) must never hang a start.
constexpr int64_t kSocketConnectDeadlineMs = 2000;

// The deadline of the serving-health recheck, which runs on a request
// thread: two POSIX backlog retries or one pipe wait.  A daemon that is up
// but briefly busy is simply found by the next recheck.
constexpr int64_t kServingRecheckDeadlineMs = 100;
// How often a backlog-full connect (EAGAIN) is retried inside that deadline.
constexpr int64_t kSocketConnectRetryMs = 50;
// The deadline message below says "2 seconds"; keep the two in step.
static_assert(kSocketConnectDeadlineMs == 2000, "message says two seconds");
// How long a probe that reached the deadline is remembered for its path:
// long enough to cover one start's pass over all servers, short enough that
// a later graceful restart or reload in the same process re-probes a daemon
// that has since recovered.  A daemon that starts accepting inside this
// window is not noticed by the checks made inside it: only the serving
// recheck (ServingHealth, on its own longer interval) picks the daemon up
// again without a restart.
constexpr int64_t kSocketVerdictLatchMs = 10000;

// The deadline message for a probe that did not get accepted in time,
// produced in exactly one place so the real timed-out probe and the latched
// verdict report byte-identically.
void AppendDaemonDeadlineMessage(GoogleString* error,
                                 const GoogleString& spelled) {
  StrAppend(error, "the optimizer worker did not accept a connection at ",
            spelled, " within ", kSocketConnectDeadlineMs / 1000,
            " seconds -- it may be stopped or overloaded.");
}

// The volume-open lock's side file, named here so the scans that skip it
// and the lock that creates it (Windows only; POSIX flocks the directory
// itself and creates nothing, see VolumeOpenLock below) cannot drift
// apart.  The leading dot keeps it out of every stem-matched volume scan;
// the scans skip it by name as well, because a directory-shaped configured
// path counts every regular file inside.
const char kVolumeOpenLockFileName[] = ".pagespeed-module-open.lock";

#ifndef _WIN32
void ScanDirectory(const GoogleString& dir, StringPiece stem,
                   std::vector<GoogleString>* out) {
  DIR* d = opendir(dir.c_str());
  if (d == nullptr) {
    return;
  }
  while (struct dirent* e = readdir(d)) {
    const StringPiece name(e->d_name);
    if (name == "." || name == "..") {
      continue;
    }
    // The open lock's side file, never a volume in either scan shape
    // (nothing creates it on this platform; the skip keeps the two
    // listers symmetric).
    if (name == kVolumeOpenLockFileName) {
      continue;
    }
    if (!stem.empty() && !IsVolumeNameFor(name, stem)) {
      continue;
    }
    GoogleString full = StrCat(dir, "/", name);
    struct stat st;
    if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      out->push_back(name.as_string());
    }
  }
  closedir(d);
}

// Whether `dir` can be looked inside, and if not, WHY.  opendir, not stat:
// listing the directory is exactly what the volume scan above does, so its
// failure mode is the one worth reporting -- and "permission denied" must not
// read as "the daemon is not there" (see VolumeDirAccess).
DaemonAdapter::DirAccess ProbeDir(const GoogleString& dir) {
  DIR* d = opendir(dir.c_str());
  if (d != nullptr) {
    closedir(d);
    return DaemonAdapter::DirAccess::kReadable;
  }
  return (errno == EACCES || errno == EPERM)
             ? DaemonAdapter::DirAccess::kDenied
             : DaemonAdapter::DirAccess::kAbsent;
}
#endif

#ifdef _WIN32

// UTF-8 at the edge, wide at the API: the adapter's paths are UTF-8
// everywhere else in this tree, so the conversion happens here and nowhere
// else.  Invalid UTF-8 is refused (the callers treat that as an absent
// directory or an empty scan), never crashed on.
bool Utf8ToWide(const GoogleString& utf8, std::wstring* out) {
  if (utf8.empty()) {
    return false;
  }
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

bool WideToUtf8(const std::wstring& wide, GoogleString* out) {
  const int length = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
                                         static_cast<int>(wide.size()), nullptr,
                                         0, nullptr, nullptr);
  if (length <= 0) {
    return false;
  }
  out->resize(length);
  WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                      &(*out)[0], length, nullptr, nullptr);
  return true;
}

// GetLastError() rendered as UTF-8 text, with the trailing line break
// FormatMessage appends trimmed -- the Windows spelling of the POSIX
// probe's strerror clauses.
GoogleString WindowsErrorText(DWORD code) {
  wchar_t* message = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPWSTR>(&message), 0, nullptr);
  GoogleString out;
  if (length != 0 && message != nullptr) {
    std::wstring trimmed(message, length);
    while (!trimmed.empty() &&
           (trimmed.back() == L'\r' || trimmed.back() == L'\n' ||
            trimmed.back() == L' ')) {
      trimmed.pop_back();
    }
    WideToUtf8(trimmed, &out);
  }
  if (message != nullptr) {
    LocalFree(message);
  }
  if (out.empty()) {
    out = "error " + Integer64ToString(static_cast<int64_t>(code));
  }
  return out;
}

// The pattern that lists `wide_dir`.  A directory that already ends in a
// separator -- the root of the current drive, "\\" -- takes the bare
// wildcard: "\\" + "\\*" would spell a UNC prefix, not that root.
std::wstring ListingPattern(const std::wstring& wide_dir) {
  if (!wide_dir.empty() &&
      (wide_dir.back() == L'\\' || wide_dir.back() == L'/')) {
    return wide_dir + L"*";
  }
  return wide_dir + L"\\*";
}

// The Windows spelling of the POSIX scan above, same contract: every regular
// file in `dir` whose name matches the stem (or every regular file, for an
// empty stem), as names, sorted and deduplicated by the caller.
void ScanDirectory(const GoogleString& dir, StringPiece stem,
                   std::vector<GoogleString>* out) {
  std::wstring wide_dir;
  if (!Utf8ToWide(dir, &wide_dir)) {
    return;
  }
  WIN32_FIND_DATAW data;
  HANDLE find = FindFirstFileW(ListingPattern(wide_dir).c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    return;
  }
  do {
    if (wcscmp(data.cFileName, L".") == 0 ||
        wcscmp(data.cFileName, L"..") == 0) {
      continue;
    }
    // A directory is not a volume file, whatever its name: a directory named
    // like one beside the stem must not be counted.
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      continue;
    }
    GoogleString name;
    // A name that does not survive the UTF-8 round trip cannot match a
    // UTF-8 stem and is skipped rather than mangled.
    if (!WideToUtf8(data.cFileName, &name)) {
      continue;
    }
    // The open lock's own side file: never a volume, in either scan shape.
    // A directory-shaped configured path counts every regular file inside,
    // so this skip is what keeps the lock file out of that count.
    if (name == kVolumeOpenLockFileName) {
      continue;
    }
    if (!stem.empty() && !IsVolumeNameFor(name, stem)) {
      continue;
    }
    out->push_back(name);
  } while (FindNextFileW(find, &data));
  FindClose(find);
}

// The Windows spelling of ProbeDir, same contract: listing the directory is
// exactly what the volume scan does, so its failure mode is the one worth
// reporting.  Access denied is distinguished from every other failure because
// it names a different fix (see the remediation hint below).
DaemonAdapter::DirAccess ProbeDir(const GoogleString& dir) {
  std::wstring wide_dir;
  if (!Utf8ToWide(dir, &wide_dir)) {
    return DaemonAdapter::DirAccess::kAbsent;
  }
  WIN32_FIND_DATAW data;
  HANDLE find = FindFirstFileW(ListingPattern(wide_dir).c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    FindClose(find);
    return DaemonAdapter::DirAccess::kReadable;
  }
  return GetLastError() == ERROR_ACCESS_DENIED
             ? DaemonAdapter::DirAccess::kDenied
             : DaemonAdapter::DirAccess::kAbsent;
}
#endif  // _WIN32

// The remediation line for the failure H2/H3 make the most likely, per
// platform.  POSIX: after the daemon's privilege drop its cache directory,
// volume, socket and shared config are group-rw (0660/0640
// pagespeed:pagespeed), and a web-server user outside the `pagespeed` group
// gets EACCES where a pre-drop deployment got in.  Windows: the group model
// is not the mechanism, an access grant on the cache directory is, so the
// sentence names that instead.  Named in every permission-denied degrade so
// the fix is one command.
#ifdef _WIN32
const char kGroupMembershipHint[] =
    " The web server's worker identity probably has no access grant on the "
    "optimizer worker's cache directory. Grant it Modify on that directory, "
    "inherited by the files below (for the built-in application-pool "
    "identities, `icacls \"<cache directory>\" /grant "
    "\"IIS_IUSRS:(OI)(CI)M\"`), and restart the web server.";
#else
const char kGroupMembershipHint[] =
    " The web-server user is probably not in the `pagespeed` group, which "
    "owns the optimizer worker's cache and socket since the worker's "
    "privilege drop. Add it (for example `usermod -a -G pagespeed www-data`, "
    "or `apache`/`nginx` on an RPM host) and restart the web server.";
#endif

// `denied` is what DaemonAdapter::SharedConfigDenied says.
GoogleString SharedConfigDeniedMessage(const GoogleString& volume_path,
                                       const GoogleString& denied) {
  return StrCat(
      "in-place optimization is OFF: the optimizer worker's cache volume at ",
      volume_path, " is not used: ", denied, ".");
}

// Whether a file is there but this process may not read it.  Waiting for the
// daemon does not change that; an operator does.
bool FileAccessIsDenied(const GoogleString& path) {
#ifdef _WIN32
  std::wstring wide;
  if (!Utf8ToWide(path, &wide)) {
    return false;
  }
  HANDLE handle =
      CreateFileW(wide.c_str(), GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return GetLastError() == ERROR_ACCESS_DENIED;
  }
  CloseHandle(handle);
  return false;
#else
  return faccessat(AT_FDCWD, path.c_str(), R_OK, AT_EACCESS) != 0 &&
         (errno == EACCES || errno == EPERM);
#endif
}

// Whether a failed CacheAttach can succeed later without anything being done
// to this server: the volume does not exist yet, another process is working on
// it, or it is damaged, which the daemon repairs when it restarts.
bool AttachErrorCanPass(int error) {
  return error == kPsErrNotFound || error == kPsErrBusy ||
         error == kPsErrCorrupted;
}

// `reason` with what an operator needs to know about a failed CacheAttach at
// `volume_size`.
GoogleString ExplainAttachError(int error, uint64_t volume_size,
                                const GoogleString& reason) {
  if (error == kPsErrNotFound) {
    return StrCat("there is no volume of the size the worker publishes (",
                  Integer64ToString(static_cast<int64>(volume_size)),
                  " bytes) yet, and this module does not create it: ", reason);
  }
  if (error == kPsErrCorrupted) {
    return StrCat(reason,
                  ". The worker repairs its volume when it starts: restart "
                  "the optimizer worker");
  }
  return reason;
}

// The cache format number in a volume file's name: the digits that follow
// "<stem>-" (see IsVolumeNameFor for the shape).  -1 for a name with none.
int VolumeFormatOf(StringPiece name, StringPiece stem) {
  StringPiece prefix = stem;
  const size_t dot = stem.find_last_of('.');
  if (dot != StringPiece::npos && dot > 0) {
    prefix = stem.substr(0, dot);
  }
  int format = -1;
  for (size_t i = prefix.size() + 1; i < name.size(); ++i) {
    const char c = name[i];
    if (c < '0' || c > '9' || format > 100000) {
      break;
    }
    format = (format < 0 ? 0 : format * 10) + (c - '0');
  }
  return format;
}

// Of the volume files a scan reported, the ones in the CURRENT cache
// format: those whose name carries the highest format number present.  The
// daemon removes its own format's files when it purges and deliberately
// keeps a file written in an earlier format (the operator's way back to the
// earlier build), so a file with a lower number is never the daemon's
// volume and never a candidate.
std::vector<GoogleString> CurrentFormatVolumeFiles(
    const GoogleString& volume_path, const std::vector<GoogleString>& files) {
#ifdef _WIN32
  const size_t slash = volume_path.find_last_of("/\\");
#else
  const size_t slash = volume_path.find_last_of('/');
#endif
  const GoogleString stem =
      slash == GoogleString::npos ? volume_path : volume_path.substr(slash + 1);
  int highest = -1;
  for (const GoogleString& name : files) {
    highest = std::max(highest, VolumeFormatOf(name, stem));
  }
  std::vector<GoogleString> current;
  for (const GoogleString& name : files) {
    if (VolumeFormatOf(name, stem) == highest) {
      current.push_back(name);
    }
  }
  return current;
}

// Whether `volume_path` lies in a cache directory v<M> of a generation before
// this build's, and if so the same path in this build's directory.
bool InOlderCacheDirectory(const GoogleString& volume_path,
                           GoogleString* replacement) {
#ifdef _WIN32
  static const char kSeparators[] = "/\\";
#else
  static const char kSeparators[] = "/";
#endif
  size_t end = volume_path.find_last_of(kSeparators);
  if (end == GoogleString::npos) {
    return false;
  }
  end = volume_path.find_last_not_of(kSeparators, end);
  if (end == GoogleString::npos) {
    return false;
  }
  ++end;
  const size_t separator = volume_path.find_last_of(kSeparators, end - 1);
  const size_t begin = separator == GoogleString::npos ? 0 : separator + 1;
  const StringPiece name = StringPiece(volume_path).substr(begin, end - begin);
  if (name.size() < 2 || name.size() > 9 || name[0] != 'v' || name[1] == '0') {
    return false;
  }
  uint32_t generation = 0;
  for (const char c : name.substr(1)) {
    if (c < '0' || c > '9') {
      return false;
    }
    generation = generation * 10 + static_cast<uint32_t>(c - '0');
  }
  if (generation >= DaemonAdapter::kCacheDirGeneration) {
    return false;
  }
  *replacement = StrCat(volume_path.substr(0, begin), "v",
                        Integer64ToString(DaemonAdapter::kCacheDirGeneration),
                        volume_path.substr(end));
  return true;
}

// The daemon moved its cache to a newer directory and marked this one: its own
// generation, no volume size.
GoogleString CacheMovedMessage(const GoogleString& volume_path,
                               const GoogleString& replacement) {
  return StrCat(
      "in-place optimization is OFF: the optimizer worker's cache has moved "
      "and ",
      volume_path, " is no longer used. Set DaemonVolumePath to ", replacement,
      " and restart the web server.");
}

// What makes a volume file THIS file rather than another one under the same
// name: the device and file numbers.  A file that was deleted and created
// again keeps its name and changes these.
struct VolumeFileIdentity {
  uint64_t device = 0;
  uint64_t file = 0;
  bool operator==(const VolumeFileIdentity& other) const {
    return device == other.device && file == other.file;
  }
};

// Whether the configured volume path is itself a directory.
bool VolumePathIsDirectory(const GoogleString& volume_path) {
#ifdef _WIN32
  std::wstring wide;
  if (!Utf8ToWide(volume_path, &wide)) {
    return false;
  }
  const DWORD attributes = GetFileAttributesW(wide.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
  struct stat st;
  return stat(volume_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

// The identity of the volume file `name` that a VolumeFiles scan reported
// beside the stem `volume_path`.  False when there is no regular file of
// that name there, or it cannot be looked at.  Looks; changes nothing.
bool ReadVolumeFileIdentity(const GoogleString& volume_path,
                            const GoogleString& name,
                            VolumeFileIdentity* identity) {
#ifdef _WIN32
  const size_t slash = volume_path.find_last_of("/\\");
  const GoogleString full =
      slash == GoogleString::npos
          ? name
          : StrCat(volume_path.substr(0, slash + 1), name);
  std::wstring wide;
  if (!Utf8ToWide(full, &wide)) {
    return false;
  }
  // No access requested and every kind of sharing allowed: this must not
  // get in the way of the daemon deleting or renaming the file.
  HANDLE handle = CreateFileW(
      wide.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info;
  const bool ok = GetFileInformationByHandle(handle, &info) != 0 &&
                  (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
  CloseHandle(handle);
  if (!ok) {
    return false;
  }
  identity->device = info.dwVolumeSerialNumber;
  identity->file = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) |
                   static_cast<uint64_t>(info.nFileIndexLow);
  return true;
#else
  const size_t slash = volume_path.find_last_of('/');
  const GoogleString full =
      slash == GoogleString::npos
          ? name
          : StrCat(volume_path.substr(0, slash + 1), name);
  struct stat st;
  if (stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return false;
  }
  identity->device = static_cast<uint64_t>(st.st_dev);
  identity->file = static_cast<uint64_t>(st.st_ino);
  return true;
#endif
}

// The directory the open lock is taken on: the configured path itself when
// it names a directory, its parent when it names the stem the volume sits
// beside -- the same two shapes the volume scans read.
GoogleString VolumeOpenLockDir(const GoogleString& volume_path) {
  if (VolumePathIsDirectory(volume_path)) {
    return volume_path;
  }
#ifdef _WIN32
  const size_t slash = volume_path.find_last_of("/\\");
#else
  const size_t slash = volume_path.find_last_of('/');
#endif
  if (slash == GoogleString::npos) {
    return ".";
  }
  if (slash == 0) {
#ifdef _WIN32
    return "\\";
#else
    return "/";
#endif
  }
  return volume_path.substr(0, slash);
}

// Whether this process may not list the volume's directory or, on POSIX, not
// look at the files in it.  Without that second permission a scan finds no
// volume file although the names can be read.
bool VolumeDirIsDenied(const GoogleString& volume_path) {
  if (DaemonAdapter::VolumeDirAccess(volume_path) ==
      DaemonAdapter::DirAccess::kDenied) {
    return true;
  }
#ifdef _WIN32
  return false;
#else
  return faccessat(AT_FDCWD, VolumeOpenLockDir(volume_path).c_str(), X_OK,
                   AT_EACCESS) != 0 &&
         (errno == EACCES || errno == EPERM);
#endif
}

// What the published state calls a CacheAttach that failed with `error`.  The
// daemon's library reports several causes as one I/O error; the two an
// operator corrects in different ways are told apart from the files.
OptimizerVolumeProblem AttachProblem(int error,
                                     const GoogleString& volume_path) {
  switch (error) {
    case kPsErrNotFound:
      return OptimizerVolumeProblem::kMissing;
    case kPsErrBusy:
      return OptimizerVolumeProblem::kBusy;
    case kPsErrCorrupted:
      return OptimizerVolumeProblem::kDamaged;
    case kPsErrVersionMismatch:
      return OptimizerVolumeProblem::kMismatch;
    default:
      break;
  }
  if (VolumeDirIsDenied(volume_path)) {
    return OptimizerVolumeProblem::kNoPermission;
  }
  if (error != kPsErrIo) {
    return OptimizerVolumeProblem::kCannotOpen;
  }
#ifdef _WIN32
  const size_t slash = volume_path.find_last_of("/\\");
#else
  const size_t slash = volume_path.find_last_of('/');
#endif
  const GoogleString dir = slash == GoogleString::npos
                               ? GoogleString()
                               : volume_path.substr(0, slash + 1);
  for (const GoogleString& name : CurrentFormatVolumeFiles(
           volume_path, DaemonAdapter::VolumeFiles(volume_path))) {
    const GoogleString path = StrCat(dir, name);
    if (FileAccessIsDenied(path)) {
      return OptimizerVolumeProblem::kNoPermission;
    }
#ifndef _WIN32
    // Refused by the library until the daemon has set the mode.
    struct stat file;
    if (lstat(path.c_str(), &file) == 0 && S_ISREG(file.st_mode) &&
        (file.st_mode & S_IRWXO) != 0) {
      return OptimizerVolumeProblem::kOpenToOthers;
    }
#endif
  }
  return OptimizerVolumeProblem::kCannotOpen;
}

// Whether Acquire answers kUnsupported unconditionally: the one way to
// replay the pre-lock behaviour against the same adapter logic.  Relaxed,
// because the tests set it before the threads that read it exist.
std::atomic<bool> g_volume_open_lock_disabled_for_testing{false};

// ONE LOCK AROUND EVERY VOLUME OPEN THIS MODULE MAKES.  It lets the processes
// of one web server -- its children, the adapters of its virtual hosts, on IIS
// the w3wp processes -- look at the directory, attach and look again one after
// another.  It dates from the time when an open could create a volume file and
// a process then removed its own.  Attaching creates nothing and nothing here
// removes a file, so the lock no longer protects any file.
//
// WHAT THE LOCK IS, and why not a file named after the volume: any name
// built from the volume stem is one the scans count, so a lock file of the module's own creating would be taken for a
// volume.  POSIX flocks the cache DIRECTORY (O_RDONLY open,
// no file created, no write permission needed); Windows has no directory
// locks, so it locks byte 0 of a hidden side file named
// kVolumeOpenLockFileName above.  Both conflict between two opens in one
// process as well as across processes, so sibling ADAPTERS serialize too.
//
// WHO TAKES IT AND WHO DOES NOT.  Every module open of the volume --
// Resolve()'s start-up check and RecordCache()'s serving open, checked
// and unchecked alike -- runs under it, and always BEFORE the cache
// library's own init lock, never after.  The optimizer daemon never takes
// it: it owns the volume and its own locks, and no lock order between the
// two products exists to invert.
//
// THE DEGRADES.  A filesystem with no usable flock (some NFS mounts) or a
// cache directory the lock file cannot be created in answers
// kUnsupported: the open proceeds exactly as it did before the lock
// existed, with one info line per process.  A busy lock is not an error:
// the start-up path waits it out (bounded by the caller), and the serving
// path backs off quietly.  A process still running the previous build
// during an overlapping upgrade takes no lock at all; that residual ends
// when it exits.
class VolumeOpenLock {
 public:
  enum class Result : std::uint8_t {
    kHeld,         // *out holds the lock until it is destroyed
    kBusy,         // held elsewhere; wait_ms, if any, is spent
    kUnsupported,  // no usable lock here; proceed without one
  };

  // Takes the lock for `volume_path`'s directory, polling every
  // kVolumeOpenLockPollMs up to `wait_ms` (0 means one try, no wait, and
  // the clock is never asked).  `now_ms` is the caller's monotonic clock,
  // so a test can time the wait out without sleeping it out.
  static Result Acquire(const GoogleString& volume_path, int64_t wait_ms,
                        const DaemonAdapter::MonotonicClock& now_ms,
                        VolumeOpenLock* out);

  // Closing the descriptor or handle is the whole release: on POSIX close
  // drops the flock with it, on Windows the byte-range lock dies with the
  // handle, and nothing is left on disk for POSIX at all.
  ~VolumeOpenLock();
  VolumeOpenLock() = default;
  VolumeOpenLock(const VolumeOpenLock&) = delete;
  VolumeOpenLock& operator=(const VolumeOpenLock&) = delete;

 private:
#ifdef _WIN32
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int fd_ = -1;
#endif
};

// How often a waiting acquisition retries the non-blocking take.
constexpr int64_t kVolumeOpenLockPollMs = 10;

VolumeOpenLock::~VolumeOpenLock() {
#ifdef _WIN32
  if (handle_ != INVALID_HANDLE_VALUE) {
    CloseHandle(handle_);
  }
#else
  if (fd_ >= 0) {
    close(fd_);
  }
#endif
}

#ifndef _WIN32
VolumeOpenLock::Result VolumeOpenLock::Acquire(
    const GoogleString& volume_path, int64_t wait_ms,
    const DaemonAdapter::MonotonicClock& now_ms, VolumeOpenLock* out) {
  if (g_volume_open_lock_disabled_for_testing.load(std::memory_order_relaxed)) {
    return Result::kUnsupported;
  }
  // O_CLOEXEC so no forked child (Apache children, nginx workers) inherits
  // a held lock through an exec -- and acquiring and releasing inside one
  // call means the parent holds nothing at fork time anyway.
  const int fd = open(VolumeOpenLockDir(volume_path).c_str(),
                      O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    // No directory to lock, or no permission to open it: the permission
    // failures fail louder elsewhere, and an arm that still optimizes
    // without coordination beats one that refuses to optimize.
    return Result::kUnsupported;
  }
  int64_t deadline_ms = 0;
  bool deadline_known = false;
  for (;;) {
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
      out->fd_ = fd;
      return Result::kHeld;
    }
    const int error = errno;
    if (error != EWOULDBLOCK && error != EAGAIN && error != EINTR) {
      // ENOLCK, EOPNOTSUPP, EINVAL and friends: this filesystem offers no
      // lock here, so the caller proceeds unlocked.
      break;
    }
    if (wait_ms <= 0) {
      close(fd);
      return Result::kBusy;
    }
    if (!deadline_known) {
      // The deadline is computed on the first BUSY try only, so a
      // wait_ms of 0 never asks the clock at all.
      deadline_known = true;
      deadline_ms = now_ms() + wait_ms;
    } else if (now_ms() >= deadline_ms) {
      close(fd);
      return Result::kBusy;
    }
    usleep(static_cast<useconds_t>(1000 * kVolumeOpenLockPollMs));
  }
  close(fd);
  return Result::kUnsupported;
}
#else
VolumeOpenLock::Result VolumeOpenLock::Acquire(
    const GoogleString& volume_path, int64_t wait_ms,
    const DaemonAdapter::MonotonicClock& now_ms, VolumeOpenLock* out) {
  if (g_volume_open_lock_disabled_for_testing.load(std::memory_order_relaxed)) {
    return Result::kUnsupported;
  }
  const GoogleString dir = VolumeOpenLockDir(volume_path);
  const GoogleString file =
      (!dir.empty() && (dir.back() == '\\' || dir.back() == '/'))
          ? StrCat(dir, kVolumeOpenLockFileName)
          : StrCat(dir, "\\", kVolumeOpenLockFileName);
  std::wstring wide;
  if (!Utf8ToWide(file, &wide)) {
    return Result::kUnsupported;
  }
  // Every kind of sharing: the file is only a lock target, and an
  // operator's delete or a backup must never be blocked by it.  HIDDEN,
  // like every leading-dot side file on this platform.
  HANDLE handle =
      CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    // No directory, or an identity that cannot create the file there:
    // today's unlocked behaviour rather than a dead arm.
    return Result::kUnsupported;
  }
  int64_t deadline_ms = 0;
  bool deadline_known = false;
  for (;;) {
    // Byte 0 only, exclusive, never blocking: a byte-range lock on a
    // handle conflicts with every other handle of the file, including a
    // second one in this same process.
    OVERLAPPED overlapped;
    ZeroMemory(&overlapped, sizeof(overlapped));
    if (LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                   0, 1, 0, &overlapped) != 0) {
      out->handle_ = handle;
      return Result::kHeld;
    }
    if (GetLastError() != ERROR_LOCK_VIOLATION) {
      break;
    }
    if (wait_ms <= 0) {
      CloseHandle(handle);
      return Result::kBusy;
    }
    if (!deadline_known) {
      deadline_known = true;
      deadline_ms = now_ms() + wait_ms;
    } else if (now_ms() >= deadline_ms) {
      CloseHandle(handle);
      return Result::kBusy;
    }
    Sleep(static_cast<DWORD>(kVolumeOpenLockPollMs));
  }
  CloseHandle(handle);
  return Result::kUnsupported;
}
#endif  // _WIN32

// The one-line note for a cache directory whose open lock cannot be taken
// at all: the open proceeds exactly as before the lock existed, and the
// operator learns that coordination is off rather than wondering.  Both
// call sites share this, and ShouldAnnounce keeps the two of them to one
// line per process.
void AnnounceUnsupportedVolumeOpenLock(MessageHandler* handler,
                                       const GoogleString& volume_path) {
  if (handler == nullptr) {
    return;
  }
  // Which of the three it is, so the line does not read as a lock fault
  // when the directory is simply not there yet or not reachable.
  const char* cause = "this filesystem does not support the lock";
  switch (DaemonAdapter::VolumeDirAccess(volume_path)) {
    case DaemonAdapter::DirAccess::kAbsent:
      cause = "the cache directory does not exist";
      break;
    case DaemonAdapter::DirAccess::kDenied:
      cause = "the cache directory is not accessible to this process";
      break;
    case DaemonAdapter::DirAccess::kReadable:
      break;
  }
  const GoogleString message = StrCat(
      "cannot coordinate opens of the optimizer worker's cache volume at ",
      volume_path,
      " between this server's processes, because no lock can be taken on "
      "that cache directory (",
      cause,
      "); in-place optimization still runs, and a "
      "process starting exactly as another discards a cache file it "
      "created could attach to that file");
  if (ShouldAnnounce(message)) {
    handler->Message(kInfo, "%s", message.c_str());
  }
}

// Probe verdicts already reached in this process, keyed by the socket path
// exactly as configured: a probe that reached the deadline is remembered
// with a monotonic expiry.  Process-wide, not per-adapter, for the same
// reason as the announcement latch above: one start's pass over all servers
// pays the deadline once per path, and after the expiry the next probe is a
// real probe again.  Only the timed-out outcome is latched -- every
// immediate outcome already costs nothing, and caching it would only create
// staleness.
struct SocketVerdicts {
  std::mutex mu;
  std::map<GoogleString, int64_t> deadline_expiries_ms;
  int64_t latch_ms = kSocketVerdictLatchMs;
};

SocketVerdicts* socket_verdicts() {
  // Same no-destructor idiom as announcements() above, and for the same
  // reason: the latch has to outlive every caller, and a destructor would
  // run during static destruction, where a late probe would touch a
  // destroyed mutex.  It is also not a leak in any tool's sense.
  static SocketVerdicts* v = new SocketVerdicts;
  return v;
}

// A path that already cost one probe its deadline is answered from the
// latch inside the interval: the verdict and its message are the ones a
// real timed-out probe would produce, and the deadline is not paid twice.
// Shared by both platforms' probes; only the timed-out outcome is latched,
// every immediate outcome still answers at once, every time.  `now_ms` is
// the caller's steady clock, the same clock the deadlines are taken on.
bool SocketDeadlineIsLatched(const GoogleString& spelled, int64_t now_ms) {
  SocketVerdicts* verdicts = socket_verdicts();
  std::lock_guard<std::mutex> lock(verdicts->mu);
  const auto it = verdicts->deadline_expiries_ms.find(spelled);
  if (it == verdicts->deadline_expiries_ms.end()) {
    return false;
  }
  if (it->second > now_ms) {
    return true;
  }
  verdicts->deadline_expiries_ms.erase(it);
  return false;
}

// Records one deadline verdict, reaping expired entries while the lock is
// held anyway so a path that is never probed again does not keep one for
// the life of the process.
void RecordSocketDeadline(const GoogleString& spelled, int64_t now_ms) {
  SocketVerdicts* verdicts = socket_verdicts();
  std::lock_guard<std::mutex> lock(verdicts->mu);
  for (auto it = verdicts->deadline_expiries_ms.begin();
       it != verdicts->deadline_expiries_ms.end();) {
    if (it->second <= now_ms) {
      it = verdicts->deadline_expiries_ms.erase(it);
    } else {
      ++it;
    }
  }
  verdicts->deadline_expiries_ms[spelled] = now_ms + verdicts->latch_ms;
}

// The peer's report of a call that has just failed: the error class it
// returned, plus the sentence the peer kept about THIS failure when the
// installed library publishes one.
//
// CALL IT IMMEDIATELY AFTER THE FAILING CALL and nothing else -- the peer's
// explanation describes the last failure on this thread, so anything that
// re-enters the library first replaces it.  The reason is captured here, into
// a string this module owns, before any of the filesystem checks that decorate
// the same message run.
//
// The two are joined rather than substituted because they answer different
// questions and the field failure needed both: the class is what an operator
// greps for and what the daemon's own documentation is indexed by, while the
// reason is the part that says what to do.  A library too old to publish a
// reason yields exactly the line this module produced before.
GoogleString DescribeDaemonError(const DaemonAbi* abi, int error) {
  // THE REASON IS READ FIRST, before StrError, and copied out of the peer's
  // storage in the same breath.  The rule this function documents is that
  // nothing may re-enter the library between the failure and the read, and a
  // function that broke its own rule would be the one place the ordering is
  // easiest to get wrong later: StrError is a lookup today, but it is the
  // peer's code, and "today it does not touch the buffer" is not a property
  // this side can hold.  Reading first costs nothing and removes the
  // question.
  const char* peer_reason = abi->LastErrorMessage();
  // Copied, not aliased: the peer hands back a pointer into a thread_local
  // buffer it clears on the next open, so the borrowed pointer is
  // only good until this module calls the library again.
  const GoogleString reason(peer_reason == nullptr ? "" : peer_reason);

  GoogleString described(abi->StrError(error));
  // Empty and absent are the same answer -- the peer leaves the buffer empty
  // when it has nothing to say, so a caller that only checked for nullptr
  // would print a bare "()".  And a reason that merely repeats the class is
  // not a second fact; appending it would print the same words twice.
  if (!reason.empty() && described != reason) {
    StrAppend(&described, " (", reason, ")");
  }
  return described;
}

}  // namespace

int64_t DaemonAdapter::MonotonicNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

int64_t DaemonAdapter::BackoffMsAfter(int attempts) {
  int64_t backoff = kRecordCacheFirstBackoffMs;
  // Doubling by shifting would need its own overflow argument; multiplying up
  // to the cap and stopping there needs none, and the loop runs at most
  // kRecordCacheMaxAttempts times.
  for (int i = 1; i < attempts && backoff < kRecordCacheMaxBackoffMs; ++i) {
    backoff *= 2;
  }
  return std::min(backoff, kRecordCacheMaxBackoffMs);
}

DaemonAdapter::DaemonAdapter(StringPiece socket_path, StringPiece volume_path,
                             MessageHandler* handler)
    : socket_path_(socket_path.data(), socket_path.size()),
      volume_path_(volume_path.data(), volume_path.size()),
      library_path_(kDefaultDaemonLibraryName),
      handler_(handler),
      abi_loader_(&LoadDaemonAbi),
      monotonic_clock_(&DaemonAdapter::MonotonicNowMs) {}

DaemonAdapter::~DaemonAdapter() {
  record_cache_published_.store(nullptr, std::memory_order_release);
  if (record_cache_ != nullptr && abi_ != nullptr) {
    abi_->CacheClose(record_cache_);
    record_cache_ = nullptr;
  }
  if (abi_ != nullptr) {
    for (void* retired : retired_record_caches_) {
      abi_->CacheClose(retired);
    }
  }
  retired_record_caches_.clear();
}

bool DaemonAdapter::ReadVolumeGeneration(StringPiece volume_path,
                                         uint64_t* generation) {
  *generation = 0;
  const GoogleString path = StrCat(volume_path, ".gen");
  char buffer[32];
  size_t length = 0;
#ifdef _WIN32
  // Open with every kind of sharing, FILE_SHARE_DELETE included: the daemon
  // publishes a new generation by renaming a temporary file over this one,
  // and a plain open (the C runtime's share mode has no delete) would make
  // that rename fail for as long as this read has the file open.  Wide
  // path, as everywhere else in this file: the paths are UTF-8 here.
  std::wstring wide;
  if (!Utf8ToWide(path, &wide)) {
    return false;
  }
  HANDLE handle =
      CreateFileW(wide.c_str(), GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    // Absent is an answer (generation 0); any other failure is not.
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
  }
  DWORD got = 0;
  const BOOL read_ok = ReadFile(
      handle, buffer, static_cast<DWORD>(sizeof(buffer)), &got, nullptr);
  CloseHandle(handle);
  if (!read_ok) {
    return false;
  }
  length = static_cast<size_t>(got);
#else
  errno = 0;
  FILE* file = fopen(path.c_str(), "rb");
  if (file == nullptr) {
    // ABSENT is an answer: the daemon has never replaced its volume, which
    // is generation 0.  Every other failure -- no descriptors left,
    // permission denied, an I/O error -- is not an answer about the volume
    // at all, and must not be read as "generation 0".
    return errno == ENOENT;
  }
  length = fread(buffer, 1, sizeof(buffer), file);
  fclose(file);
#endif
  // The daemon writes a decimal number and a newline, and replaces the file
  // atomically.  Anything else -- nothing at all, no newline after the
  // digits (a file caught half written by some other writer), a leading
  // character that is not a digit, a number that does not fit -- is
  // UNKNOWN.
  uint64_t value = 0;
  size_t digits = 0;
  size_t i = 0;
  for (; i < length; ++i) {
    const char c = buffer[i];
    if (c < '0' || c > '9') {
      break;
    }
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (value > (UINT64_MAX - digit) / 10) {
      return false;
    }
    value = value * 10 + digit;
    ++digits;
  }
  // The line may end in a carriage return and a newline: a writer in text
  // mode on Windows produces that, and it is as complete a line as one that
  // ends in the newline alone.  A carriage return with no newline after it
  // is a line cut short.
  if (i < length && buffer[i] == '\r') {
    ++i;
  }
  if (digits == 0 || i >= length || buffer[i] != '\n') {
    return false;
  }
  *generation = value;
  return true;
}

namespace {

int64_t WallClockNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// When "<volume_path>.gen" was last written, in milliseconds since the
// epoch: 0 when there is no such file (the daemon never replaced its
// volume), and the present moment when the time cannot be read.
int64_t VolumeGenerationWrittenAtMs(StringPiece volume_path) {
  const GoogleString path = StrCat(volume_path, ".gen");
#ifdef _WIN32
  std::wstring wide;
  if (!Utf8ToWide(path, &wide)) {
    return WallClockNowMs();
  }
  WIN32_FILE_ATTRIBUTE_DATA data;
  if (!GetFileAttributesExW(wide.c_str(), GetFileExInfoStandard, &data)) {
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
               ? 0
               : WallClockNowMs();
  }
  ULARGE_INTEGER ticks;
  ticks.LowPart = data.ftLastWriteTime.dwLowDateTime;
  ticks.HighPart = data.ftLastWriteTime.dwHighDateTime;
  // 100 ns ticks since 1601-01-01; 11644473600 s lie between that and 1970.
  const int64_t ms =
      static_cast<int64_t>(ticks.QuadPart / 10000) - INT64_C(11644473600000);
  return ms > 0 ? ms : WallClockNowMs();
#else
  struct stat st;
  if (stat(path.c_str(), &st) != 0) {
    return errno == ENOENT ? 0 : WallClockNowMs();
  }
  // Whole seconds, as the fences compare: an entry of the same second as
  // the replacement counts as older.
  const int64_t ms = static_cast<int64_t>(st.st_mtime) * 1000;
  return ms > 0 ? ms : WallClockNowMs();
#endif
}

}  // namespace

bool DaemonAdapter::VolumeWasReplaced() const {
  if (record_cache_replaced_.load(std::memory_order_acquire)) {
    return true;
  }
  const int64_t now_ms = monotonic_clock_();
  int64_t next_ms = generation_next_check_ms_.load();
  if (now_ms < next_ms) {
    // The last look is recent.  Its answer is known only once it has
    // finished: while a look is in flight this caller reads the file itself,
    // and never answers from a read that has not reported back.  A look
    // sets the flag before it stops counting, so a count of zero here means
    // every look that moved the due time has reported, and the flag is its
    // answer.
    if (generation_looks_in_flight_.load() == 0) {
      return record_cache_replaced_.load(std::memory_order_acquire);
    }
    return LookAtVolumeGeneration(now_ms);
  }
  // A look is due.  Counted BEFORE the due time moves, so no caller can
  // find the new due time without also finding this look in flight.  One
  // caller moves the due time; one that loses that race still looks for
  // itself, for the same reason as above.  So the file is read once per
  // interval, plus once by each caller that arrives while a read is in
  // flight -- at most one read per thread in the process, and none on a
  // server whose requests run on one thread.
  struct LookInFlight {
    explicit LookInFlight(std::atomic<int>* count) : count_(count) {
      count_->fetch_add(1);
    }
    ~LookInFlight() { count_->fetch_sub(1); }
    std::atomic<int>* count_;
  } in_flight(&generation_looks_in_flight_);
  generation_next_check_ms_.compare_exchange_strong(
      next_ms, now_ms + kVolumeGenerationCheckIntervalMs);
  return LookAtVolumeGeneration(now_ms);
}

bool DaemonAdapter::LookAtVolumeGeneration(int64_t now_ms) const {
  uint64_t generation = 0;
  if (!ReadVolumeGeneration(volume_path_, &generation)) {
    // UNKNOWN, with nothing detected so far.  Not a replacement: the handle
    // in use stays in use, and the next interval asks again.
    return record_cache_replaced_.load(std::memory_order_acquire);
  }
  if (generation == record_cache_generation_.load(std::memory_order_acquire)) {
    volume_state_.NoteAttached(now_ms);
    return record_cache_replaced_.load(std::memory_order_acquire);
  }
  record_cache_replaced_.store(true, std::memory_order_release);
  return true;
}

void* DaemonAdapter::RecordCache() {
  if (health_.load(std::memory_order_acquire) != DaemonHealth::kReady ||
      abi_ == nullptr) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(record_cache_mutex_);
  return RecordCacheLocked(0);
}

void* DaemonAdapter::RecordCacheAtWorkerStart() {
  if (health_.load(std::memory_order_acquire) != DaemonHealth::kReady ||
      abi_ == nullptr) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(record_cache_mutex_);
  return RecordCacheLocked(kVolumeOpenLockStartupWaitMs);
}

void* DaemonAdapter::RecordCacheForRequest() {
  if (health_.load(std::memory_order_acquire) != DaemonHealth::kReady ||
      abi_ == nullptr) {
    return nullptr;
  }
  // Steady state: the published, unreplaced handle is exactly what the
  // locked path would return without changing anything, so no lock.
  if (void* handle = RecordCacheIfOpen()) {
    return handle;
  }
  // Nothing usable is published.  Whoever gets the lock decides (first
  // open, reopen after a replacement, retry after a backoff); a request
  // that finds an open in flight does not queue behind it but goes to the
  // origin, the same fail-closed direction a replaced volume already takes.
  std::unique_lock<std::mutex> lock(record_cache_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    return nullptr;
  }
  return RecordCacheLocked(0);
}

void* DaemonAdapter::RecordCacheLocked(int64_t lock_wait_ms) {
  if (record_cache_ != nullptr && !record_cache_closed_ &&
      VolumeWasReplaced()) {
    // Decided again under the lock, against the number this handle is held
    // against: the look that raised the flag ran without it, and may have
    // raced the open that produced this very handle.
    const int64_t recheck_now_ms = monotonic_clock_();
    if (recheck_now_ms < replaced_recheck_ms_) {
      // The last read under the lock gave no answer and the next is not due.
      return nullptr;
    }
    uint64_t generation = 0;
    if (!ReadVolumeGeneration(volume_path_, &generation)) {
      // UNKNOWN, after a replacement was seen.  That is no evidence against
      // it: the flag stays, the handle stays out of use, and the question is
      // asked again one interval from now.
      replaced_recheck_ms_ = recheck_now_ms + kVolumeGenerationCheckIntervalMs;
      volume_state_.NoteFailing(OptimizerVolumeProblem::kNotPublished, false,
                                recheck_now_ms);
      return nullptr;
    }
    if (generation ==
        record_cache_generation_.load(std::memory_order_relaxed)) {
      // A number that WAS read, and it is this handle's own: the flag came
      // from a look that raced this handle's open.  Back in use.
      record_cache_replaced_.store(false, std::memory_order_release);
    } else {
      // The daemon replaced its volume (a full cache purge).  This handle
      // is on the deleted file: stop handing it out, and set it aside -- a
      // recorder may still hold it, so it is not closed here.
      record_cache_published_.store(nullptr, std::memory_order_release);
      retired_record_caches_.push_back(record_cache_);
      record_cache_ = nullptr;
      record_cache_replaced_.store(false, std::memory_order_release);
      record_cache_attempts_ = 0;
      record_cache_next_attempt_ms_ = 0;
      record_cache_reopening_ = true;
      ++volume_replacements_;
      if (volume_replacements_ > kMaxVolumeReplacements) {
        // The bound.  This process holds kMaxVolumeReplacements + 1
        // replaced volumes open and will not take on another: it stops
        // using the cache until it ends.
        record_cache_gave_up_ = true;
        volume_state_.NoteFailing(OptimizerVolumeProblem::kReplacedTooOften,
                                  true, recheck_now_ms);
        if (handler_ != nullptr) {
          const GoogleString message = StrCat(
              "nothing will be recorded for in-place optimization: the "
              "optimizer worker's cache volume at ",
              volume_path_, " has been replaced more than ",
              IntegerToString(kMaxVolumeReplacements),
              " times since this process started, and each replaced volume "
              "stays open (its disk space and address space held) until the "
              "process exits. In-place optimization stays off in this "
              "process until the web server is restarted or its worker "
              "processes are recycled.");
          if (ShouldAnnounce(message)) {
            handler_->Message(kError, "%s", message.c_str());
          }
        }
      } else if (handler_ != nullptr) {
        const GoogleString message = StrCat(
            "the optimizer worker replaced its cache volume at ", volume_path_,
            " (generation ", Integer64ToString(static_cast<int64>(generation)),
            "); opening the new volume");
        if (ShouldAnnounce(message)) {
          handler_->Message(kInfo, "%s", message.c_str());
        }
      }
    }
  }
  if (record_cache_ != nullptr || record_cache_gave_up_ ||
      record_cache_closed_) {
    // Opened, or done trying.  Either way there is nothing left to decide.
    if (!record_cache_closed_) {
      volume_state_.Renew(monotonic_clock_());
    }
    return record_cache_;
  }
  int64_t now_ms = monotonic_clock_();
  if (record_cache_attempts_ > 0 && now_ms < record_cache_next_attempt_ms_) {
    // Inside a backoff window.  This is the common path once something is
    // wrong -- it is what keeps a durable failure from costing an open
    // syscall, and a log line, on every request.
    volume_state_.Renew(now_ms);
    return nullptr;
  }
  if (now_ms < open_lock_retry_ms_) {
    // Inside the open lock's quiet window: another process of this server
    // is opening the volume.  Or the last try has to wait for the optimizer
    // worker (wait_for_worker below), which has a longer window.  Silent and
    // uncounted on purpose, in contrast with the backoff above.
    volume_state_.Renew(now_ms);
    return nullptr;
  }
  // THE OPEN LOCK: one try, no waiting, on request threads and on nginx's
  // record pool thread, so a held lock answers nullptr at once and is tried again
  // after kVolumeOpenLockBusyRetryMs.  Only the worker-start open
  // (RecordCacheAtWorkerStart) passes a wait budget; it runs off the event
  // loop, before the worker serves.  Held, it spans the scan below, the open
  // and the scan after it (see VolumeOpenLock); RAII releases it on every way
  // out of this function.
  VolumeOpenLock open_lock;
  const VolumeOpenLock::Result open_lock_result = VolumeOpenLock::Acquire(
      volume_path_, lock_wait_ms, monotonic_clock_, &open_lock);
  if (lock_wait_ms > 0) {
    // A waited acquire can take seconds; the retry and backoff stamps below
    // must count from now, not from before the wait.
    now_ms = monotonic_clock_();
  }
  if (open_lock_result == VolumeOpenLock::Result::kBusy) {
    open_lock_retry_ms_ = now_ms + kVolumeOpenLockBusyRetryMs;
    volume_state_.NoteFailing(OptimizerVolumeProblem::kBusy, false, now_ms);
    return nullptr;
  }
  if (open_lock_result == VolumeOpenLock::Result::kUnsupported) {
    AnnounceUnsupportedVolumeOpenLock(handler_, volume_path_);
  }
  ++record_cache_attempts_;

  // This process is not allowed to look at what the open needs.  Waiting
  // does not change that, an operator does, so it takes the bounded retry
  // schedule and says why, once per attempt.
  const auto access_denied = [&](const GoogleString& reason) -> void* {
    const bool giving_up = record_cache_attempts_ >= kRecordCacheMaxAttempts;
    if (giving_up) {
      record_cache_gave_up_ = true;
    } else {
      record_cache_next_attempt_ms_ =
          now_ms + BackoffMsAfter(record_cache_attempts_);
    }
    volume_state_.NoteFailing(OptimizerVolumeProblem::kNoPermission, giving_up,
                              now_ms);
    if (handler_ != nullptr) {
      GoogleString message = StrCat(
          "nothing will be recorded for in-place optimization: the optimizer "
          "worker's cache volume at ",
          volume_path_, " cannot be used: ", reason, ": permission denied.",
          kGroupMembershipHint, " (attempt ",
          IntegerToString(record_cache_attempts_), " of ",
          IntegerToString(kRecordCacheMaxAttempts), ")");
      if (giving_up) {
        StrAppend(&message,
                  ". Giving up: in-place optimization stays off in this "
                  "process until the web server is restarted.");
      }
      if (ShouldAnnounce(message)) {
        handler_->Message(giving_up ? kError : kWarning, "%s", message.c_str());
      }
    }
    return nullptr;
  };
  // There is nothing to use yet, and only the optimizer worker can change
  // that: it publishes no size or no readable generation, or its volume is
  // not there, is busy, is damaged, or was replaced while it was being
  // opened.  However long it takes, waiting helps, so no attempt
  // of the schedule is spent and one line per process and reason says it.
  // The pause counts from now, after any wait inside the open.
  const auto wait_for_worker = [&](OptimizerVolumeProblem problem,
                                   const GoogleString& reason) -> void* {
    --record_cache_attempts_;
    const int64_t failed_ms = monotonic_clock_();
    open_lock_retry_ms_ = failed_ms + kRecordCacheMaxBackoffMs;
    volume_state_.NoteFailing(problem, false, failed_ms);
    if (handler_ != nullptr) {
      const GoogleString message = StrCat(
          "in-place optimization waits for the optimizer worker's cache "
          "volume at ",
          volume_path_, ": ", reason, ". This process tries again every ",
          Integer64ToString(kRecordCacheMaxBackoffMs / 1000), " seconds.");
      if (ShouldAnnounce(message)) {
        // Only an operator can give a permission, and a server that logs
        // errors only (nginx by default) must show it.
        handler_->Message(problem == OptimizerVolumeProblem::kNoPermission
                              ? kError
                              : kWarning,
                          "%s", message.c_str());
      }
    }
    return nullptr;
  };
  // An open that cannot be checked at all.  Not retried: the process stops
  // using the cache until it ends, and says so once.
  const auto stop_for_good = [&](const GoogleString& reason) -> void* {
    record_cache_gave_up_ = true;
    volume_state_.NoteFailing(OptimizerVolumeProblem::kReplacedTooOften, true,
                              now_ms);
    if (handler_ != nullptr) {
      const GoogleString message = StrCat(
          "nothing will be recorded for in-place optimization: the optimizer "
          "worker's cache volume at ",
          volume_path_, " is not used: ", reason,
          ". In-place optimization stays off in this process until the web "
          "server is restarted or its worker processes are recycled.");
      if (ShouldAnnounce(message)) {
        handler_->Message(kError, "%s", message.c_str());
      }
    }
    return nullptr;
  };

  // EVERY OPEN IN A SERVING PROCESS LOOKS BEFORE IT OPENS AND AGAIN AFTER --
  // a process's first open as much as a reopen -- because the daemon can
  // restart with another cache size, or purge its cache, at any moment.
  //
  // Before: the size the daemon publishes NOW, not the one read when the
  // server started.  It names exactly one volume, and CacheAttach opens that
  // one or none, so other files beside it, such as the one left behind by a
  // change of the size, do not matter.  Every file's identity is noted.
  //
  // The one exception is a configured path that is itself a directory,
  // where every file inside counts as a volume file and none can be named
  // as the daemon's.  No supported configuration has that shape.  A first
  // open there is made as it always was, at the size the start-up check
  // verified; a reopen is not made at all.
  uint64_t volume_size = inherited_volume_size_;
  std::vector<GoogleString> volume_files_before;
  std::vector<VolumeFileIdentity> volume_identities_before;
  const bool checked_open = !VolumePathIsDirectory(volume_path_);
  if (!checked_open && record_cache_reopening_) {
    return stop_for_good(
        "the worker replaced it, and the configured path is a directory, "
        "where the worker's volume file cannot be told from the other files "
        "in it, so the new volume is not opened");
  }
  if (checked_open) {
    volume_size = abi_->SharedConfigVolumeSize(volume_path_.c_str());
    if (volume_size == 0) {
      if (VolumeDirIsDenied(volume_path_)) {
        return access_denied("the size the worker publishes cannot be read");
      }
      const GoogleString denied = SharedConfigDenied(volume_path_);
      if (!denied.empty()) {
        return wait_for_worker(OptimizerVolumeProblem::kNoPermission, denied);
      }
      return wait_for_worker(
          OptimizerVolumeProblem::kNotPublished,
          "the worker does not publish the size of its cache volume at the "
          "moment, or this process cannot read it");
    }
    volume_files_before = VolumeFiles(volume_path_);
    const std::vector<GoogleString> candidates =
        CurrentFormatVolumeFiles(volume_path_, volume_files_before);
    if (candidates.empty()) {
      if (VolumeDirIsDenied(volume_path_)) {
        return access_denied("the worker's cache directory cannot be read");
      }
      return wait_for_worker(
          OptimizerVolumeProblem::kMissing,
          "the worker has not created its volume file yet, and this module "
          "does not create it");
    }
    for (const GoogleString& name : volume_files_before) {
      VolumeFileIdentity identity;
      if (!ReadVolumeFileIdentity(volume_path_, name, &identity)) {
        const GoogleString reason =
            StrCat("the volume file ", name, " cannot be looked at");
        if (VolumeDirIsDenied(volume_path_)) {
          return access_denied(reason);
        }
        return wait_for_worker(OptimizerVolumeProblem::kMissing, reason);
      }
      volume_identities_before.push_back(identity);
    }
  }

  alignas(std::max_align_t) unsigned char
      config_storage[kCacheConfigProbeBytes] = {};
  PsCacheConfig* config = reinterpret_cast<PsCacheConfig*>(config_storage);
  abi_->CacheConfigInit(config);
  if (!ApplyInheritedSizing(config, volume_size)) {
    // NOT retried, and this is the one open failure that still latches: the
    // size is the daemon's own and re-deriving the configuration from the
    // same number cannot reach a different answer.  Retrying it would be a
    // schedule with no state to wait for.
    record_cache_gave_up_ = true;
    volume_state_.NoteFailing(OptimizerVolumeProblem::kCannotOpen, true,
                              now_ms);
    return nullptr;
  }
  config->volume_path = volume_path_.c_str();

  // The generation this handle will be held against, read BEFORE the open:
  // a replacement that lands between this read and the open then shows as a
  // difference at the read after it.  No answer, no open.
  uint64_t generation_before_open = 0;
  if (!ReadVolumeGeneration(volume_path_, &generation_before_open)) {
    const char kReason[] =
        "the generation the worker publishes beside it cannot be read";
    if (FileAccessIsDenied(StrCat(volume_path_, ".gen"))) {
      return access_denied(kReason);
    }
    return wait_for_worker(OptimizerVolumeProblem::kNotPublished, kReason);
  }
  const uint32_t directory_generation =
      abi_->SharedConfigGeneration(volume_path_.c_str());
  void* cache = nullptr;
  const int open_error = abi_->CacheAttach(
      config,
      lock_wait_ms > 0 ? kVolumeOpenStartupWaitMs : kVolumeOpenServingWaitMs,
      &cache);
  if (open_error != kPsOk) {
    // Described FIRST, before the filesystem probe below: the peer's reason
    // lives in a buffer it clears on the next open, so it has to be
    // copied out before this module does anything else.
    const GoogleString reason = DescribeDaemonError(abi_.get(), open_error);
    if (AttachErrorCanPass(open_error)) {
      return wait_for_worker(
          AttachProblem(open_error, volume_path_),
          ExplainAttachError(open_error, volume_size, reason));
    }
    const bool giving_up = record_cache_attempts_ >= kRecordCacheMaxAttempts;
    const OptimizerVolumeProblem problem =
        AttachProblem(open_error, volume_path_);
    volume_state_.NoteFailing(problem, giving_up, now_ms);
    if (giving_up) {
      record_cache_gave_up_ = true;
    } else {
      record_cache_next_attempt_ms_ =
          now_ms + BackoffMsAfter(record_cache_attempts_);
    }
    if (handler_ != nullptr) {
      GoogleString message = StrCat(
          "nothing will be recorded for in-place optimization: cannot open "
          "the optimizer worker's cache volume at ",
          volume_path_, ": ", reason);
      // This open runs in the request-serving process, which is the one that
      // carries the web-server user's group memberships -- so a permission
      // failure HERE is the group join the startup probe (which may run with
      // different privileges) could not see.
      if (problem == OptimizerVolumeProblem::kNoPermission) {
        StrAppend(&message, kGroupMembershipHint);
      }
      // The attempt counter is part of the TEXT, not just of the sentence:
      // the announcement latch is keyed on the message, so counting here is
      // what lets each attempt be heard once while still holding a repeated
      // failure to one line per attempt rather than one per request.
      StrAppend(&message, " (attempt ", IntegerToString(record_cache_attempts_),
                " of ", IntegerToString(kRecordCacheMaxAttempts), ")");
      if (giving_up) {
        StrAppend(&message,
                  ". Giving up: in-place optimization stays off in this "
                  "process until the web server is restarted.");
      }
      if (ShouldAnnounce(message)) {
        // Warning while the arm may still recover on its own, error only for
        // the state that needs an operator.  A start-up race that heals on
        // the second attempt should not page anyone.
        handler_->Message(giving_up ? kError : kWarning, "%s", message.c_str());
      }
    }
    return nullptr;
  }
  if (checked_open) {
    // Is this handle still on the volume the daemon uses?  A file that was
    // there before and is now gone or another file may have been the one
    // that was opened, and new published values mean another volume.  A file
    // that only APPEARED is none of this process's business: attaching makes
    // none, so somebody else did, normally the daemon after a change of its
    // cache size.  The handle was never handed out, so closing it here cannot
    // pull a mapping out from under a request.
    bool replaced = false;
    for (size_t i = 0; !replaced && i < volume_files_before.size(); ++i) {
      VolumeFileIdentity identity;
      replaced = !ReadVolumeFileIdentity(volume_path_, volume_files_before[i],
                                         &identity) ||
                 !(identity == volume_identities_before[i]);
    }
    if (replaced ||
        abi_->SharedConfigVolumeSize(volume_path_.c_str()) != volume_size ||
        abi_->SharedConfigGeneration(volume_path_.c_str()) !=
            directory_generation) {
      abi_->CacheClose(cache);
      return wait_for_worker(
          OptimizerVolumeProblem::kChangedWhileOpening,
          "the worker replaced it while this process was opening it");
    }
  }
  // Read again AFTER the open.  Only a handle whose number was known before
  // and is the same now is handed out; one that is not is closed here, and
  // the open is tried again.
  uint64_t generation_after_open = 0;
  if (!ReadVolumeGeneration(volume_path_, &generation_after_open) ||
      generation_after_open != generation_before_open) {
    abi_->CacheClose(cache);
    return wait_for_worker(
        OptimizerVolumeProblem::kChangedWhileOpening,
        "the generation the worker publishes beside it changed, or could "
        "not be read, while the volume was being opened");
  }
  record_cache_generation_.store(generation_before_open,
                                 std::memory_order_release);
  // Before the handle is handed out: whoever stores through it finds the
  // time of the replacement that made this volume.
  const int64_t replaced_at_ms = VolumeGenerationWrittenAtMs(volume_path_);
  if (replaced_at_ms > volume_replaced_at_ms_.load(std::memory_order_acquire)) {
    volume_replaced_at_ms_.store(replaced_at_ms, std::memory_order_release);
  }
  generation_next_check_ms_.store(now_ms + kVolumeGenerationCheckIntervalMs);
  record_cache_replaced_.store(false, std::memory_order_release);
  replaced_recheck_ms_ = 0;
  record_cache_ = cache;
  record_cache_published_.store(record_cache_, std::memory_order_release);
  volume_state_.NoteAttached(now_ms);
  return record_cache_;
}

void* DaemonAdapter::RecordCacheIfOpen() const {
  if (record_cache_published_.load(std::memory_order_acquire) == nullptr) {
    return nullptr;
  }
  if (VolumeWasReplaced()) {
    // The daemon replaced its volume and this handle is on the deleted
    // file.  Handing out nothing sends the request to the origin, which is
    // always safe; RecordCache() opens the new volume.
    return nullptr;
  }
  // Loaded AFTER the check, so a caller that was held up across another
  // thread's whole set-aside and reopen is handed the new handle, not the
  // one it saw before.
  return record_cache_published_.load(std::memory_order_acquire);
}

void DaemonAdapter::CloseRecordCache() {
  std::lock_guard<std::mutex> lock(record_cache_mutex_);
  record_cache_published_.store(nullptr, std::memory_order_release);
  if (record_cache_ != nullptr && abi_ != nullptr) {
    abi_->CacheClose(record_cache_);
    record_cache_ = nullptr;
  }
  // The handles set aside when the daemon replaced its volume: the port
  // that calls this has finished or joined every holder, which is the
  // condition under which they may finally be closed.
  if (abi_ != nullptr) {
    for (void* retired : retired_record_caches_) {
      abi_->CacheClose(retired);
    }
  }
  retired_record_caches_.clear();
  // Final: RecordCache() reports nothing and never reopens from here.  Its
  // own flag, not the retry schedule's gave-up latch -- a clean close is not
  // a failure.
  record_cache_closed_ = true;
}

void DaemonAdapter::ResetAnnouncementsForTesting() {
  for (Announcements* a : {announcements(), reannouncements()}) {
    std::lock_guard<std::mutex> lock(a->mu);
    a->seen.clear();
  }
}

void DaemonAdapter::ResetSocketVerdictsForTesting() {
  SocketVerdicts* verdicts = socket_verdicts();
  std::lock_guard<std::mutex> lock(verdicts->mu);
  verdicts->deadline_expiries_ms.clear();
  verdicts->latch_ms = kSocketVerdictLatchMs;
}

void DaemonAdapter::SetSocketVerdictLatchMsForTesting(int64_t latch_ms) {
  SocketVerdicts* verdicts = socket_verdicts();
  std::lock_guard<std::mutex> lock(verdicts->mu);
  verdicts->latch_ms = latch_ms;
}

void DaemonAdapter::SetVolumeOpenLockDisabledForTesting(bool disabled) {
  g_volume_open_lock_disabled_for_testing.store(disabled,
                                                std::memory_order_relaxed);
}

bool DaemonAdapter::HoldVolumeOpenLockForTesting(StringPiece volume_path,
                                                 VolumeOpenLockSlot* out) {
  // A zero wait never asks the clock, so the production steady clock is
  // passed without a thought: the helper either holds at once or not at
  // all.
  const GoogleString path(volume_path.data(), volume_path.size());
  VolumeOpenLock* lock = new VolumeOpenLock;
  if (VolumeOpenLock::Acquire(path, 0, MonotonicNowMs, lock) ==
      VolumeOpenLock::Result::kHeld) {
    out->reset(lock);
    return true;
  }
  delete lock;
  return false;
}

bool DaemonAdapter::ApplyInheritedSizing(PsCacheConfig* config,
                                         uint64_t inherited_size) {
  // Unconditional, and before any early return: no path out of this function
  // may leave a RAM tier this module did not choose.
  config->ram_cache_size = kMirroredRamCacheSizeBytes;
  if (inherited_size == 0) {
    // Not a size.  Substituting one here is exactly the defect this whole
    // mechanism exists to prevent, so it is refused rather than defaulted.
    return false;
  }
  config->volume_size = inherited_size;
  return true;
}

std::vector<GoogleString> DaemonAdapter::VolumeFiles(StringPiece volume_path) {
  std::vector<GoogleString> out;
  const GoogleString path(volume_path.data(), volume_path.size());
  if (path.empty()) {
    return out;
  }
#ifdef _WIN32
  // The same two shapes as POSIX: the configured path is a directory the
  // volume lives inside, and/or a stem the volume sits beside.  Either
  // separator may appear -- an operator writes both spellings -- so the
  // stem/parent split takes the LAST of either.
  std::wstring wide_path;
  // A configured path that is not valid UTF-8 yields an empty result, never
  // a crash: the path is configuration data, and a probe must not take the
  // server down over it.
  if (!Utf8ToWide(path, &wide_path)) {
    return out;
  }
  const DWORD attributes = GetFileAttributesW(wide_path.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES &&
      (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    ScanDirectory(path, StringPiece(), &out);
  }
  const size_t slash = path.find_last_of("/\\");
  // A stem directly under the root of the current drive (`\volume`) scans
  // that root, mirroring the POSIX rule for `/volume`.
  const GoogleString parent = slash == GoogleString::npos ? GoogleString(".")
                              : slash == 0                ? GoogleString("\\")
                                           : path.substr(0, slash);
  const GoogleString stem =
      slash == GoogleString::npos ? path : path.substr(slash + 1);
  if (!stem.empty()) {
    ScanDirectory(parent, stem, &out);
  }
#else
  struct stat st;
  if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    // The configured path is a directory; the volume lives inside it.
    ScanDirectory(path, StringPiece(), &out);
  }
  // ... and/or the configured path is a stem, with the volume beside it.
  const size_t slash = path.find_last_of('/');
  const GoogleString parent =
      slash == GoogleString::npos ? GoogleString(".") : path.substr(0, slash);
  const GoogleString stem =
      slash == GoogleString::npos ? path : path.substr(slash + 1);
  if (!stem.empty()) {
    ScanDirectory(parent, stem, &out);
  }
#endif
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

GoogleString DaemonAdapter::SharedConfigDenied(StringPiece volume_path) {
  // Where the library reads it: beside the volume.
#ifdef _WIN32
  const size_t slash = volume_path.find_last_of("/\\");
#else
  const size_t slash = volume_path.find_last_of('/');
#endif
  if (slash == StringPiece::npos ||
      !FileAccessIsDenied(
          StrCat(volume_path.substr(0, slash + 1), "pagespeed-shared.conf"))) {
    return GoogleString();
  }
#ifdef _WIN32
  return "permission denied reading the optimizer's pagespeed-shared.conf. "
         "Grant the web server's worker identity access to the optimizer "
         "worker's cache directory";
#else
  return "permission denied reading the optimizer's pagespeed-shared.conf. "
         "Only the user and group the optimizer runs as may read it: run the "
         "optimizer as the user `pagespeed`, not as root, and add the "
         "web-server user to the `pagespeed` group and restart the web server";
#endif
}

DaemonAdapter::DirAccess DaemonAdapter::VolumeDirAccess(
    StringPiece volume_path) {
  const GoogleString path(volume_path.data(), volume_path.size());
  if (path.empty()) {
    return DirAccess::kAbsent;
  }
  // The configured path may name the directory the volume lives in, or be a
  // stem the volume sits beside -- the same two shapes VolumeFiles scans.
#ifdef _WIN32
  std::wstring wide_path;
  if (!Utf8ToWide(path, &wide_path)) {
    return DirAccess::kAbsent;
  }
  const DWORD attributes = GetFileAttributesW(wide_path.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES &&
      (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return ProbeDir(path);
  }
  const size_t slash = path.find_last_of("/\\");
  // A stem directly under the root of the current drive (`\volume`) scans
  // that root, mirroring the POSIX rule for `/volume` -- never an empty
  // parent that reads as no directory at all.
  const GoogleString parent = slash == GoogleString::npos ? GoogleString(".")
                              : slash == 0                ? GoogleString("\\")
                                           : path.substr(0, slash);
  return ProbeDir(parent);
#else
  struct stat st;
  if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    return ProbeDir(path);
  }
  const size_t slash = path.find_last_of('/');
  const GoogleString parent = slash == GoogleString::npos ? GoogleString(".")
                              : slash == 0                ? GoogleString("/")
                                           : path.substr(0, slash);
  return ProbeDir(parent);
#endif
}

bool DaemonAdapter::SocketAnswers(StringPiece path, GoogleString* error,
                                  int64_t deadline_budget_ms) {
#ifdef _WIN32
  // The configured "socket path" on this platform is a PIPE BASE NAME; the
  // client library prepends the device prefix, verbatim, and so does the
  // probe, so the messages spell the pipe the way the operator recognises
  // it.  The probe is the standard named-pipe client sequence minus the
  // write: open the pipe first, and wait for an instance only when the open
  // says every instance is taken; a successful open is closed again at once.
  const GoogleString configured(path.data(), path.size());
  const GoogleString spelled = StrCat("\\\\.\\pipe\\", configured);
  if (SocketDeadlineIsLatched(spelled, MonotonicNowMs())) {
    AppendDaemonDeadlineMessage(error, spelled);
    return false;
  }
  std::wstring wide_spelled;
  if (!Utf8ToWide(spelled, &wide_spelled)) {
    StrAppend(
        error,
        "the optimizer's socket path is not valid UTF-8 and cannot name a "
        "pipe: ",
        configured);
    return false;
  }

  const int64_t deadline_ms = MonotonicNowMs() + deadline_budget_ms;
  bool connected = false;
  bool timed_out = false;
  DWORD last_error = 0;
  bool access_denied = false;
  bool not_found = false;
  // Set when WaitNamedPipeW has just reported a free instance: a busy open
  // right after that lost the instance to another client, and is paced
  // before waiting again rather than spinning.
  bool instance_was_free = false;
  while (!connected && !timed_out) {
    if (deadline_ms - MonotonicNowMs() <= 0) {
      timed_out = true;
      break;
    }
    // The open comes FIRST: an absent pipe answers ERROR_FILE_NOT_FOUND at
    // once and definitively, where a wait on a name with no instance can sit
    // out its whole timeout on some hosts (#1050).
    // SECURITY_IDENTIFICATION: the open identifies this process and nothing
    // more; whatever answers under the configured name cannot act as it.
    // The access is spelled out, not GENERIC_WRITE: that maps to
    // FILE_GENERIC_WRITE, which includes FILE_APPEND_DATA, and on a named
    // pipe that bit is FILE_CREATE_PIPE_INSTANCE, which the worker's DACL
    // withholds from other accounts. The probe only opens and closes.
    HANDLE pipe =
        CreateFileW(wide_spelled.c_str(), kPipeClientDesiredAccess, 0, nullptr,
                    OPEN_EXISTING,
                    SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
      CloseHandle(pipe);
      connected = true;
      break;
    }
    last_error = GetLastError();
    if (last_error == ERROR_FILE_NOT_FOUND) {
      not_found = true;
      break;
    }
    if (last_error == ERROR_ACCESS_DENIED) {
      access_denied = true;
      break;
    }
    if (last_error != ERROR_PIPE_BUSY && last_error != ERROR_SEM_TIMEOUT) {
      break;
    }
    // Every instance is taken: wait inside what remains of the deadline,
    // exactly the treatment a full POSIX accept queue gets.
    if (instance_was_free) {
      // Paced exactly like the POSIX lane's backlog retry, so a busy open
      // loops at the same rate instead of spinning.
      const int64_t left_ms = deadline_ms - MonotonicNowMs();
      if (left_ms > 0) {
        Sleep(static_cast<DWORD>(
            std::min<int64_t>(kSocketConnectRetryMs, left_ms)));
      }
    }
    instance_was_free = false;
    const int64_t remaining_ms = deadline_ms - MonotonicNowMs();
    if (remaining_ms <= 0) {
      // Never pass 0: to WaitNamedPipeW that is NMPWAIT_USE_DEFAULT_WAIT.
      timed_out = true;
      break;
    }
    if (WaitNamedPipeW(wide_spelled.c_str(),
                       static_cast<DWORD>(remaining_ms))) {
      // An instance is available NOW.  Another client may still take it
      // first; the open above retries inside what remains of the deadline.
      instance_was_free = true;
      continue;
    }
    last_error = GetLastError();
    if (last_error == ERROR_SEM_TIMEOUT) {
      timed_out = true;
      break;
    }
    if (last_error == ERROR_FILE_NOT_FOUND) {
      // The daemon closed its last instance between the open and the wait.
      not_found = true;
      break;
    }
    if (last_error == ERROR_ACCESS_DENIED) {
      access_denied = true;
      break;
    }
    break;
  }

  if (timed_out) {
    AppendDaemonDeadlineMessage(error, spelled);
    // Only the full-length probe latches: a short recheck that missed its
    // 100 ms says nothing about the two seconds start-up checks allow.
    if (deadline_budget_ms == kSocketConnectDeadlineMs) {
      RecordSocketDeadline(spelled, MonotonicNowMs());
    }
  } else if (!connected) {
    StrAppend(error, "the optimizer worker does not answer at ", spelled, ": ",
              WindowsErrorText(last_error));
    // Distinguish the two causes an operator can act on: a refused open
    // says who refused and why no grant here can fix it; an absent pipe
    // means the daemon is not running.
    if (access_denied) {
      // A PIPE is not a directory: no grant this module can name would fix
      // a refused open here, because the optimizer daemon decides who may
      // open its pipe.  The sentence says what happened and to whom.
      StrAppend(error,
                " The optimizer worker refused the web server's worker "
                "identity access to that pipe; the optimizer decides who "
                "may open it.");
    } else if (not_found) {
      StrAppend(error,
                " The named pipe does not exist -- start the optimizer "
                "worker.");
    }
  }
  return connected;
#else
  const GoogleString spelled(path.data(), path.size());
  struct sockaddr_un address;
  memset(&address, 0, sizeof(address));
  address.sun_family = AF_UNIX;
  if (spelled.size() >= sizeof(address.sun_path)) {
    StrAppend(
        error,
        "the optimizer's socket path is too long for this platform: ", spelled);
    return false;
  }
  memcpy(address.sun_path, spelled.data(), spelled.size());

  // A path that already cost one probe its deadline is not re-probed inside
  // the latch interval: the verdict and its message are the ones a real
  // timed-out probe would produce.
  if (SocketDeadlineIsLatched(spelled, MonotonicNowMs())) {
    AppendDaemonDeadlineMessage(error, spelled);
    return false;
  }

  // Non-blocking from creation: the connect below is deadline-bounded, and a
  // blocking connect can wait indefinitely on a daemon that is not accepting.
  // Close-on-exec as well: the probe runs in the parent before it forks.
#if defined(SOCK_NONBLOCK) && defined(SOCK_CLOEXEC)
  const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
#else
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd >= 0) {
    // Read-modify-write on the status flags, and fail closed: an fd that
    // stays blocking would silently reinstate the unbounded wait the
    // deadline below removes.
    const int flags = fcntl(fd, F_GETFL, 0);
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 || flags < 0 ||
        fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
      const int saved_errno = errno;
      close(fd);
      fd = -1;
      errno = saved_errno;
    }
  }
#endif
  if (fd < 0) {
    StrAppend(error, "cannot create a socket to reach the optimizer worker: ",
              strerror(errno));
    return false;
  }

  const int64_t deadline_ms = MonotonicNowMs() + deadline_budget_ms;
  bool connected = false;
  bool timed_out = false;
  int connect_errno = 0;

  // Attempt the connect until it succeeds, goes in flight (EINPROGRESS), or
  // fails outright.  EAGAIN -- what Linux returns for a unix stream socket
  // whose listener's backlog is full -- retries at a short fixed interval,
  // because the socket is not in a connecting state and poll() cannot wait
  // it out; on macOS a full queue answers ECONNREFUSED at once instead.
  // EINTR takes the same bounded retry, so a signal storm cannot spin.
  // Both consume only the remaining deadline.
  while (!connected && !timed_out) {
    errno = 0;
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&address),
                sizeof(address)) == 0) {
      connected = true;
      break;
    }
    connect_errno = errno;
    if (connect_errno == EISCONN) {
      // An interrupted connect completes asynchronously; the retry reports
      // the connection that already succeeded.
      connected = true;
    } else if (connect_errno == EINTR || connect_errno == EAGAIN) {
      const int64_t remaining_ms = deadline_ms - MonotonicNowMs();
      if (remaining_ms <= 0) {
        timed_out = true;
      } else {
        usleep(1000 * std::min(kSocketConnectRetryMs, remaining_ms));
      }
    } else {
      break;
    }
  }

  // A connect in flight completes asynchronously: wait for writability
  // inside the deadline, then read SO_ERROR for the verdict.  AF_UNIX stream
  // sockets do not take this arm on Linux or the BSDs -- their connect
  // completes synchronously or fails at once -- it stays for correctness if
  // the probe is ever pointed at another family.
  if (!connected && !timed_out &&
      (connect_errno == EINPROGRESS || connect_errno == EALREADY)) {
    for (;;) {
      const int64_t remaining_ms = deadline_ms - MonotonicNowMs();
      if (remaining_ms <= 0) {
        timed_out = true;
        break;
      }
      struct pollfd pfd;
      pfd.fd = fd;
      pfd.events = POLLOUT;
      pfd.revents = 0;
      errno = 0;
      const int ready = poll(&pfd, 1, static_cast<int>(remaining_ms));
      if (ready > 0) {
        int so_error = 0;
        socklen_t so_error_len = sizeof(so_error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_error_len) !=
            0) {
          connect_errno = errno;
        } else if (so_error != 0) {
          connect_errno = so_error;
        } else if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 &&
                   (pfd.revents & POLLOUT) == 0) {
          // The peer signalled an error or hang-up with nothing pending.
          connect_errno = ECONNRESET;
        } else {
          connected = true;
        }
        break;
      }
      if (ready == 0) {
        timed_out = true;
        break;
      }
      if (errno != EINTR) {
        connect_errno = errno;
        break;
      }
      // EINTR: wait again, against the recomputed remaining deadline.
    }
  }

  if (timed_out) {
    // Latch the verdict with its expiry: the next probe of this path inside
    // the interval answers from the latch instead of costing the deadline
    // again.  After the expiry the next probe is a real probe again.
    AppendDaemonDeadlineMessage(error, spelled);
    // Only the full-length probe latches: a short recheck that missed its
    // 100 ms says nothing about the two seconds start-up checks allow.
    if (deadline_budget_ms == kSocketConnectDeadlineMs) {
      RecordSocketDeadline(spelled, MonotonicNowMs());
    }
  } else if (!connected) {
    StrAppend(error, "the optimizer worker does not answer at ", spelled, ": ",
              strerror(connect_errno));
    // Distinguish the two causes an operator can act on.  After H2/H3 a
    // permission failure means the group join is missing; an absent socket
    // means the daemon is not running.
    if (connect_errno == EACCES || connect_errno == EPERM) {
      StrAppend(error, kGroupMembershipHint);
    } else if (connect_errno == ENOENT) {
      StrAppend(error,
                " The socket does not exist -- start the optimizer "
                "worker (for example `systemctl start pagespeed-optimizer`).");
    }
  }
  close(fd);
  return connected;
#endif
}

DaemonStartupStatus DaemonAdapter::Resolve(GoogleString* error) {
  health_.store(DaemonHealth::kUnavailable, std::memory_order_release);
  // Only the exits below that mean "the daemon was not running yet" turn
  // this back on; everything else is final for the process.
  unavailable_is_retryable_ = false;
  extra_volume_warning_.clear();
  legacy_generation_layout_ = false;
  unavailable_problem_.store(OptimizerVolumeProblem::kNotAnswering);

  if (socket_path_.empty() && volume_path_.empty()) {
    health_.store(DaemonHealth::kNotConfigured, std::memory_order_release);
    return DaemonStartupStatus::kOk;
  }
  if (!configured()) {
    // Half a configuration is a configuration mistake, and a loud one already
    // — the operator sees this the first time they start.  Deliberately not a
    // refusal: refusing belongs to the failures that are silent.
    unavailable_problem_.store(OptimizerVolumeProblem::kHalfConfigured);
    StrAppend(
        error,
        "in-place optimization is OFF: both the optimizer's socket path and "
        "the optimizer's volume path must be set, and only one of them is");
    return DaemonStartupStatus::kOk;
  }

  GoogleString why;
  abi_.reset(abi_loader_(library_path_, &why));
  if (abi_ == nullptr) {
    unavailable_problem_.store(OptimizerVolumeProblem::kLibraryUnusable);
    StrAppend(error, "in-place optimization is OFF: ", why);
    return DaemonStartupStatus::kOk;
  }

  if (!abi_->PublishesVolumeSize()) {
    // An older daemon package: it cannot tell us the size it opened its volume
    // with, so there is no size to attach with.  Degrade — an
    // out-of-step package pair is not a reason to refuse a start — and, above
    // all, do not open anything.  Guessing the size here is the split-brain.
    unavailable_problem_.store(OptimizerVolumeProblem::kLibraryUnusable);
    StrAppend(error,
              "in-place optimization is OFF: the installed optimizer worker "
              "does not publish the size of its cache volume, so this module "
              "cannot open that volume without risking a second, separate "
              "cache. Install an optimizer package matching this module.");
    return DaemonStartupStatus::kOk;
  }

  // The cache-directory handshake.  Since the daemon's privilege drop its
  // cache lives in a versioned cold-start directory (vN) and the daemon
  // publishes N in its shared config as cache_dir_generation.  A published
  // generation this build is not written for means the two layouts share
  // NOTHING, so the substrate goes down loudly here rather than attaching to
  // a directory whose contents mean something else -- the loud handshake
  // failure, never a silent split-brain.  Nothing is opened on this path.
  const uint32_t generation =
      abi_->SharedConfigGeneration(volume_path_.c_str());
  if (generation != 0 && generation != kCacheDirGeneration) {
    unavailable_problem_.store(OptimizerVolumeProblem::kMismatch);
    StrAppend(error,
              "in-place optimization is OFF: the optimizer worker publishes "
              "cache directory generation ",
              Integer64ToString(static_cast<int64>(generation)),
              " (cache_dir_generation) and this module is built for "
              "generation ",
              Integer64ToString(static_cast<int64>(kCacheDirGeneration)),
              ". The two cache layouts share nothing; nothing was opened and "
              "nothing was created. Install a module and optimizer package "
              "pair that agree.");
    // A lower one is what an upgraded optimizer package shows until its
    // worker has restarted.  Not with a library from before this generation:
    // it stays loaded, and it opens volumes of the old format.
    unavailable_is_retryable_ =
        generation < kCacheDirGeneration && abi_->HasCacheAttach();
    return DaemonStartupStatus::kOk;
  }
  if (!abi_->HasCacheAttach()) {
    // Reached without a published generation: every library that publishes
    // this build's generation has the function.
    unavailable_problem_.store(OptimizerVolumeProblem::kLibraryUnusable);
    StrAppend(error,
              "in-place optimization is OFF: the installed optimizer library "
              "is older than this module and cannot open the cache volume "
              "without possibly creating a second one. Install an optimizer "
              "package matching this module.");
    return DaemonStartupStatus::kOk;
  }
  // 0 is "unknown", not a generation: a pre-H1 daemon publishes no such field
  // (or its package is too old to export the reader).  That is the legacy,
  // unversioned layout, and it is TOLERATED -- the configured paths are used
  // as-is, exactly as before the field existed.  The tolerance is announced
  // once on the healthy path below, where it would otherwise be invisible.
  legacy_generation_layout_ = (generation == 0);

  const uint64_t inherited = abi_->SharedConfigVolumeSize(volume_path_.c_str());
  inherited_volume_size_ = inherited;
  GoogleString replacement;
  if (inherited == 0 && generation == kCacheDirGeneration &&
      InOlderCacheDirectory(volume_path_, &replacement)) {
    // Final: no volume appears here again, whatever the daemon does.
    unavailable_problem_.store(OptimizerVolumeProblem::kMoved);
    StrAppend(error, CacheMovedMessage(volume_path_, replacement));
    return DaemonStartupStatus::kOk;
  }
  if (inherited == 0) {
    // Either the daemon has never run (no shared config to read), or its
    // config is unreadable, or it declares a schema this build refuses.  All
    // of them mean the same thing here: the size is not known, so the volume
    // is not opened.
    if (VolumeDirAccess(volume_path_) == DirAccess::kDenied) {
      // "Unreadable" because of PERMISSIONS, not absence: since the
      // privilege drop the shared config is group-readable only (0640
      // pagespeed:pagespeed), so this is the group join that did not happen.
      unavailable_problem_.store(OptimizerVolumeProblem::kNoPermission);
      StrAppend(error,
                "in-place optimization is OFF: cannot read the optimizer "
                "worker's shared configuration beside ",
                volume_path_, ": permission denied.", kGroupMembershipHint);
      return DaemonStartupStatus::kOk;
    }
    // The daemon has never published its size, in the way time can fix: it
    // may simply not be running yet.  This is one of the exits the serving
    // recheck retries.
    unavailable_is_retryable_ = true;
    const GoogleString denied = SharedConfigDenied(volume_path_);
    if (!denied.empty()) {
      unavailable_problem_.store(OptimizerVolumeProblem::kNoPermission);
      StrAppend(error, SharedConfigDeniedMessage(volume_path_, denied));
      return DaemonStartupStatus::kOk;
    }
    unavailable_problem_.store(OptimizerVolumeProblem::kNotPublished);
    StrAppend(error,
              "in-place optimization is OFF: the optimizer worker has not "
              "published the size of its cache volume at ",
              volume_path_,
              " (it may not be running yet). This module will not open that "
              "volume without knowing the size the worker uses.");
    return DaemonStartupStatus::kOk;
  }

  // THE OPEN LOCK (see VolumeOpenLock above).  The wait is bounded: five seconds covers a web
  // garden or a fleet of children recycling onto one volume, and a timeout
  // is the one verdict the serving recheck tries again after its interval.
  {
    VolumeOpenLock open_lock;
    const VolumeOpenLock::Result open_lock_result =
        VolumeOpenLock::Acquire(volume_path_, kVolumeOpenLockStartupWaitMs,
                                monotonic_clock_, &open_lock);
    if (open_lock_result == VolumeOpenLock::Result::kBusy) {
      unavailable_is_retryable_ = true;
      volume_not_ready_ = true;
      unavailable_problem_.store(OptimizerVolumeProblem::kBusy);
      StrAppend(error,
                "in-place optimization is OFF: another process of this "
                "server is opening the optimizer worker's cache volume; "
                "in-place optimization will be retried");
      return DaemonStartupStatus::kOk;
    }
    if (open_lock_result == VolumeOpenLock::Result::kUnsupported) {
      AnnounceUnsupportedVolumeOpenLock(handler_, volume_path_);
    }

    const std::vector<GoogleString> before = VolumeFiles(volume_path_);
    if (before.empty()) {
      if (VolumeDirAccess(volume_path_) == DirAccess::kDenied) {
        // The scan found nothing because it was not ALLOWED to look: the cache
        // directory is group-only (2770 pagespeed:pagespeed) since the
        // privilege drop.  Reported apart from the absent case below, because
        // "start the daemon" is the wrong fix for this one.
        unavailable_problem_.store(OptimizerVolumeProblem::kNoPermission);
        StrAppend(error,
                  "in-place optimization is OFF: cannot look inside the "
                  "optimizer worker's cache directory at ",
                  volume_path_, ": permission denied.", kGroupMembershipHint);
        return DaemonStartupStatus::kOk;
      }
      // The daemon published a size but its volume file is not there.
      // Creating it is exactly what must not happen: the daemon is the
      // volume's owner and a volume we invent is one nothing else reads.
      // Also a race time can fix -- the daemon may not have finished
      // starting -- so the serving recheck retries this exit too.
      unavailable_is_retryable_ = true;
      volume_not_ready_ = true;
      unavailable_problem_.store(OptimizerVolumeProblem::kMissing);
      StrAppend(error,
                "in-place optimization is OFF: the optimizer worker's cache "
                "volume does not exist yet at ",
                volume_path_,
                ". This module never creates it — start the worker first.");
      return DaemonStartupStatus::kOk;
    }
    if (before.size() > 1) {
      // Several volume files is the EXPECTED steady state after an operator
      // changes the daemon's cache size: the filename encodes the geometry and
      // the daemon does not remove the file it used to use, so the old one is
      // simply left behind.  Refusing to start here would turn a routine resize
      // into a server that will not come up.
      //
      // Nor is it ambiguous: the daemon publishes which size it is using, and
      // CacheAttach opens the file of that size or none.  So: say something
      // an operator can act on, and carry on.
      extra_volume_warning_ = StrCat(
          "the optimizer worker's cache directory holds more than one cache "
          "volume (",
          JoinCollection(before, ", "),
          "). Only the one matching the size the worker publishes is in use; "
          "the others are left over from an earlier cache size and are just "
          "occupying disk. They can be removed while the worker is stopped.");
    }

    alignas(std::max_align_t) unsigned char
        config_storage[kCacheConfigProbeBytes] = {};
    PsCacheConfig* config = reinterpret_cast<PsCacheConfig*>(config_storage);
    abi_->CacheConfigInit(config);
    if (!ApplyInheritedSizing(config, inherited)) {
      unavailable_problem_.store(OptimizerVolumeProblem::kCannotOpen);
      StrAppend(
          error,
          "in-place optimization is OFF: the optimizer worker reported an "
          "unusable cache volume size");
      return DaemonStartupStatus::kOk;
    }
    config->volume_path = volume_path_.c_str();

    void* cache = nullptr;
    const int open_error =
        abi_->CacheAttach(config, kVolumeOpenStartupWaitMs, &cache);
    if (open_error != kPsOk) {
      const GoogleString reason = DescribeDaemonError(abi_.get(), open_error);
      // kPsErrIo is what a volume gives whose mode the daemon has not set
      // yet.  A serving process tries that one a limited number of times.
      unavailable_is_retryable_ =
          AttachErrorCanPass(open_error) || open_error == kPsErrIo;
      volume_not_ready_ = unavailable_is_retryable_;
      unavailable_problem_.store(AttachProblem(open_error, volume_path_));
      StrAppend(error,
                "in-place optimization is OFF: cannot open the optimizer "
                "worker's cache volume at ",
                volume_path_, ": ",
                ExplainAttachError(open_error, inherited, reason));
      if (unavailable_is_retryable_) {
        StrAppend(error, ". This server looks at it again every ",
                  Integer64ToString(kUnavailableRetryIntervalMs / 1000),
                  " seconds.");
      }
      return DaemonStartupStatus::kOk;
    }
    // The probe is all this check needs the volume for.  Holding it open
    // across the server's fork into worker processes would hand every child
    // a handle it never asked for.
    abi_->CacheClose(cache);

    // The daemon may have restarted with other values in the meantime.  What
    // else lies in the directory does not matter: attaching made no file, so
    // one that appeared is the daemon's.  The open of a serving process does
    // its own checks on the file it opens.
    if (abi_->SharedConfigVolumeSize(volume_path_.c_str()) != inherited ||
        abi_->SharedConfigGeneration(volume_path_.c_str()) != generation) {
      unavailable_is_retryable_ = true;
      volume_not_ready_ = true;
      unavailable_problem_.store(OptimizerVolumeProblem::kChangedWhileOpening);
      StrAppend(error,
                "in-place optimization is OFF: the optimizer worker changed "
                "its cache volume at ",
                volume_path_,
                " while this server was opening it. This server looks at it "
                "again every ",
                Integer64ToString(kUnavailableRetryIntervalMs / 1000),
                " seconds.");
      return DaemonStartupStatus::kOk;
    }
  }  // open lock; SocketAnswers needs no lock

  if (!SocketAnswers(socket_path_, &why)) {
    // The daemon was not running when the check ran -- the one verdict the
    // serving recheck looks for again.
    unavailable_is_retryable_ = true;
    StrAppend(error, "in-place optimization is OFF: ", why);
    return DaemonStartupStatus::kOk;
  }

  health_.store(DaemonHealth::kReady, std::memory_order_release);
  if (legacy_generation_layout_) {
    // Reported even though the server is healthy: the tolerance is a
    // deliberate, working state, and one loud line is what keeps it from
    // being mistaken for the generation handshake having passed.  The same
    // latch keeps it to one line per process.
    StrAppend(
        error,
        "the optimizer worker does not publish a cache directory "
        "generation (cache_dir_generation): treating it as the legacy, "
        "pre-privilege-drop layout and using the configured paths "
        "as-is. This is expected with an optimizer package from before the "
        "privilege drop and disappears when the worker is upgraded.");
  }
  if (!extra_volume_warning_.empty()) {
    // Reported even though the server is healthy: nothing else will ever
    // mention the wasted disk, and the same latch keeps it to one line.
    StrAppend(error, extra_volume_warning_);
  }
  return DaemonStartupStatus::kOk;
}

DaemonStartupStatus DaemonAdapter::StartupCheck() {
  GoogleString error;
  const DaemonStartupStatus status = Resolve(&error);
  if (unavailable_is_retryable_) {
    // The first retry of the "not running" verdict is due one interval after
    // the check that produced it, not immediately.
    unavailable_retry_due_ms_.store(
        monotonic_clock_() + kUnavailableRetryIntervalMs,
        std::memory_order_release);
  }
  // Kept so a serving child can repeat it once its message history exists.
  // Only a verdict that leaves the arm off is a refusal: the healthy-path
  // notes (legacy layout, left-over volumes) are not repeated.
  startup_refusal_ =
      health_.load(std::memory_order_acquire) == DaemonHealth::kReady
          ? GoogleString()
          : error;
  if (!error.empty() && handler_ != nullptr && ShouldAnnounce(error)) {
    handler_->Message(kError, "%s", error.c_str());
  }
  return status;
}

DaemonHealth DaemonAdapter::ServingHealth() const {
  const DaemonHealth verdict = RecheckedHealth();
  // After the recheck: the first request after an idle time may be the one
  // that finds the daemon answering.
  if (verdict == DaemonHealth::kUnavailable) {
    NoteUnavailable();
  }
  return verdict;
}

DaemonHealth DaemonAdapter::RecheckedHealth() const {
  const DaemonHealth verdict = health_.load(std::memory_order_acquire);
  if (verdict != DaemonHealth::kUnavailable || !unavailable_is_retryable_) {
    // Ready, unconfigured, or one of the verdicts that are final for the
    // process: the serving seam takes the answer as it stands.
    return verdict;
  }
  const int64_t now_ms = monotonic_clock_();
  int64_t due_ms = unavailable_retry_due_ms_.load(std::memory_order_relaxed);
  if (now_ms < due_ms) {
    return verdict;
  }
  // One thread per interval probes; the rest answer from the verdict, the
  // same claim idiom as the generation check.
  if (!unavailable_retry_due_ms_.compare_exchange_strong(
          due_ms, now_ms + kUnavailableRetryIntervalMs,
          std::memory_order_relaxed)) {
    return verdict;
  }
  // The re-check, deliberately without opening anything and without
  // reloading the library: abi() is borrowed by the serve arms, and
  // RecordCache() is the one that performs the checked open.  Any failure
  // returns silently -- the start-up line already said why, and a repeat of
  // it every thirty seconds would be noise.
  GoogleString why;
  if (abi_ == nullptr) {
    return verdict;
  }
  const uint32_t generation =
      abi_->SharedConfigGeneration(volume_path_.c_str());
  if (generation != 0 && generation != kCacheDirGeneration) {
    unavailable_problem_.store(OptimizerVolumeProblem::kMismatch,
                               std::memory_order_relaxed);
    return verdict;
  }
  const uint64_t published = abi_->SharedConfigVolumeSize(volume_path_.c_str());
  if (published == 0) {
    // Two things are worth a line, because waiting does not help: the daemon
    // was upgraded while this process ran, or it started after this process
    // and this process may not read what it publishes.
    const GoogleString denied = SharedConfigDenied(volume_path_);
    if (!denied.empty()) {
      unavailable_problem_.store(OptimizerVolumeProblem::kNoPermission,
                                 std::memory_order_relaxed);
      const GoogleString message =
          SharedConfigDeniedMessage(volume_path_, denied);
      if (handler_ != nullptr && ShouldAnnounce(message)) {
        handler_->Message(kError, "%s", message.c_str());
      }
      return verdict;
    }
    GoogleString replacement;
    const bool moved = generation == kCacheDirGeneration &&
                       InOlderCacheDirectory(volume_path_, &replacement);
    unavailable_problem_.store(moved ? OptimizerVolumeProblem::kMoved
                                     : OptimizerVolumeProblem::kNotPublished,
                               std::memory_order_relaxed);
    if (moved && handler_ != nullptr) {
      const GoogleString message = CacheMovedMessage(volume_path_, replacement);
      if (ShouldAnnounce(message)) {
        handler_->Message(kError, "%s", message.c_str());
      }
    }
    return verdict;
  }
  if (CurrentFormatVolumeFiles(volume_path_, VolumeFiles(volume_path_))
          .empty()) {
    unavailable_problem_.store(OptimizerVolumeProblem::kMissing,
                               std::memory_order_relaxed);
    return verdict;
  }
  if (!SocketAnswers(socket_path_, &why, kServingRecheckDeadlineMs)) {
    unavailable_problem_.store(OptimizerVolumeProblem::kNotAnswering,
                               std::memory_order_relaxed);
    return verdict;
  }
  // Stored only on the success path, immediately before the verdict flips:
  // RecordCache()'s directory-path branch reads it after seeing kReady, so
  // the release store below orders it, and a retry that fails a later gate
  // no longer writes it at all (successive intervals can claim different
  // threads, and a plain write per claim was a formal race).
  inherited_volume_size_ = published;
  health_.store(DaemonHealth::kReady, std::memory_order_release);
  // A refusal that is no longer true must not be repeated into any message
  // history attached later.
  startup_refusal_.clear();
  if (handler_ != nullptr) {
    const GoogleString message =
        StrCat("the optimizer worker at ", socket_path_,
               volume_not_ready_
                   ? " answers: this process now tries to open its cache "
                     "volume again"
                   : " answers again: in-place optimization is on");
    if (ShouldAnnounce(message)) {
      handler_->Message(kInfo, "%s", message.c_str());
    }
  }
  return DaemonHealth::kReady;
}

void DaemonAdapter::NoteUnavailable() const {
  if (health_.load(std::memory_order_acquire) == DaemonHealth::kUnavailable) {
    volume_state_.NoteFailing(
        unavailable_problem_.load(std::memory_order_relaxed),
        /*gave_up=*/!unavailable_is_retryable_, monotonic_clock_());
  }
}

void DaemonAdapter::PublishVolumeState(Statistics* statistics,
                                       bool in_place_optimization) {
  if (in_place_optimization) {
    volume_state_.AddStatistics(statistics, monotonic_clock_());
    NoteUnavailable();
  }
}

bool DaemonAdapter::ServingRecheckDue() const {
  const DaemonHealth verdict = health_.load(std::memory_order_acquire);
  if (verdict != DaemonHealth::kUnavailable || !unavailable_is_retryable_) {
    // Ready, unconfigured, or one of the verdicts that are final for the
    // process: there is no recheck to be due.
    return false;
  }
  return monotonic_clock_() >=
         unavailable_retry_due_ms_.load(std::memory_order_relaxed);
}

void DaemonAdapter::ReannounceStartupRefusal() {
  if (startup_refusal_.empty() || handler_ == nullptr ||
      !ShouldReannounce(startup_refusal_)) {
    return;
  }
  // A warning: the parent already wrote the error to the server's error log;
  // this line is for the message history, which the parent could not reach.
  handler_->Message(kWarning, "%s", startup_refusal_.c_str());
}

}  // namespace net_instaweb

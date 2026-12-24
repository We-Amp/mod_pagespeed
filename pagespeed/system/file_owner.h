// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Handing a file or directory the server created as root to the user its
// workers run as.

#ifndef PAGESPEED_SYSTEM_FILE_OWNER_H_
#define PAGESPEED_SYSTEM_FILE_OWNER_H_

#ifndef _WIN32

#include <sys/types.h>

#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class MessageHandler;

// Which existing ownership counts as already right.
enum class OwnerMatch {
  kUserAndGroup,  // change unless both the user and the group match
  kUserOnly,      // change only when the user differs
};

enum class SetOwnerResult {
  kDone,          // the owner is now uid:gid (or already matched)
  kSymbolicLink,  // the path is a symbolic link: left as it is
  kFailed,        // not done; the reason is in *error
};

// Gives `path` to uid:gid.  The path must be a plain file (one link) or a
// directory; a symbolic link is left as it is and reported as such, anything
// else is reported and left alone.  Trailing slashes are ignored.  Nothing
// changes when the ownership already matches per `match`.
SetOwnerResult SetOwnerThroughDescriptor(const GoogleString& path, uid_t uid,
                                         gid_t gid, OwnerMatch match,
                                         GoogleString* error);

// The owner that a file this process creates in `directory` gets: normally its
// effective user, but some mounts show one fixed owner for every file. The
// effective user too when no file can be made there now. False when there is
// no such directory.
bool OwnerOfNewFiles(const GoogleString& directory, uid_t* uid, gid_t* gid);

// A name that SecureFolder() may remove.
struct FolderEntry {
  enum Kind {
    kCache,   // goes when the folder was open
    kRecord,  // goes when the folder was open, unless it is a plain file of
              // root or the workers that others cannot write
    kLog,     // like kRecord, and also when others can write it in a folder
              // that was not open
  };
  GoogleString name;
  bool is_prefix;
  Kind kind;
};

// Closes a folder of the server that everyone can write, after making `worker`,
// the user of the server's workers, its owner. When that is not possible the
// folder stays open, because the workers have to write there. Then removes the
// `entries` in it that others may have made or changed. A directory among
// them is renamed when it or the folder was open, and not looked into. No
// other name is touched, except a file that OwnerOfNewFiles() left behind.
// Parents of the folder are closed when they hold nothing else and are not
// folders of the server themselves (`configured`). A folder with
// the sticky bit, and one configured as a symbolic link, stays as it is. Says
// what it did or could not do.
//
// Not for a configuration test: the start after it would no longer see that
// the folder was open.
void SecureFolder(const GoogleString& path, uid_t worker,
                  const std::vector<FolderEntry>& entries,
                  const StringSet& configured, MessageHandler* handler);

}  // namespace net_instaweb

#endif  // !_WIN32

#endif  // PAGESPEED_SYSTEM_FILE_OWNER_H_

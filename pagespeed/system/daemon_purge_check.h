// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The question the file record and serve arms ask before they store or serve
// an entry of the optimizer's cache: is it covered by an admin purge?  On its
// own so the two arms can ask it without depending on what answers it
// (DaemonFilePurgeFence).

#ifndef PAGESPEED_SYSTEM_DAEMON_PURGE_CHECK_H_
#define PAGESPEED_SYSTEM_DAEMON_PURGE_CHECK_H_

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class DaemonPurgeCheck {
 public:
  virtual ~DaemonPurgeCheck() = default;

  // Whether an entry stored at `stamp_s` (seconds) in `site`'s keyspace
  // under `scheme`, `host_and_port` and `path_and_query`, the fields the
  // file entry is keyed on, is covered by a purge this process knows of.
  // Thread-safe, and reads no file: callable on any request thread.
  virtual bool Covers(StringPiece site, StringPiece scheme,
                      StringPiece host_and_port, StringPiece path_and_query,
                      uint32 stamp_s) = 0;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_PURGE_CHECK_H_

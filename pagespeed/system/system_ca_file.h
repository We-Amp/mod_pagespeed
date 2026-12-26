/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 We-Amp B.V.
 */

// The CA certificates that a server uses when neither SslCertFile nor
// SslCertDirectory is set. Distributions keep them in different places, and one
// module binary runs on several, so the place is looked up on the machine.

#ifndef PAGESPEED_SYSTEM_SYSTEM_CA_FILE_H_
#define PAGESPEED_SYSTEM_SYSTEM_CA_FILE_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// True for a regular file that this process can open for reading.
bool IsReadableFile(const GoogleString& path);

// The usual places, in the order in which they are tried.
const StringVector& SystemCaFiles();

// The first readable file of `paths`, or an empty string.
GoogleString FirstReadableFile(const StringVector& paths);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_SYSTEM_CA_FILE_H_

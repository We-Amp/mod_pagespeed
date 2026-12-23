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

// The query values that a public admin console (PublicAdminAccess on) keeps
// from a reader who does not come from the server itself.

#ifndef PAGESPEED_SYSTEM_QUERY_MASK_H_
#define PAGESPEED_SYSTEM_QUERY_MASK_H_

#include <cstddef>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// `url` with every part of its query, split at '&' and ';', replaced by "***".
// The name of a parameter stays when the part is clearly a name and a value; in
// doubt the whole part is replaced.  The path stays.  The optimizer masks the
// URLs in its answers by the same rule; keep the two alike.
//
// For display only.  A masked URL names no cache entry.
GoogleString MaskQueryValues(StringPiece url);

// Text that may hold URLs, such as a log message: whatever follows a '?', up
// to white space, a double quote or an angle bracket, is masked as a query, and
// the user name and password of a URL of any scheme become "***".  The time is
// linear in the length of the text: `bytes_searched`, for tests, is how much
// was read to find each next '?' and "://", at most twice that length.
GoogleString MaskQueryValuesInText(StringPiece text,
                                   size_t* bytes_searched = nullptr);

// The text of a configuration: the query of every http(s) URL is masked, and
// the user name and password of a URL of any scheme become "***".  Every other
// '?' stays, since it can be a wildcard, and so does the query of a URL with a
// '*' before it.
GoogleString MaskUrlSecretsInConfig(StringPiece config);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_QUERY_MASK_H_

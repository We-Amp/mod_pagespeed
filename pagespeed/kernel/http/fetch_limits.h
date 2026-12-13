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

// Upper bounds on a response fetched from an origin, shared by the
// fetchers so every one of them enforces the same limits.

#ifndef PAGESPEED_KERNEL_HTTP_FETCH_LIMITS_H_
#define PAGESPEED_KERNEL_HTTP_FETCH_LIMITS_H_

#include <cstddef>

namespace net_instaweb {

// Response body: 256 MiB, which covers every realistic web resource. A
// response over it ends the fetch as failed.
inline constexpr size_t kMaxFetchResponseBodyBytes =
    static_cast<size_t>(256) * 1024 * 1024;

// Response headers in total: 1 MiB, far beyond any legitimate header set.
inline constexpr size_t kMaxFetchResponseHeaderBytes =
    static_cast<size_t>(1) * 1024 * 1024;

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_FETCH_LIMITS_H_

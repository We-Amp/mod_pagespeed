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

#ifndef PAGESPEED_KERNEL_HTTP_COMPRESSED_BODY_H_
#define PAGESPEED_KERNEL_HTTP_COMPRESSED_BODY_H_

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

// What a cache asks before it stores a response as the plain form of its URL.
// The headers alone do not answer it.  A header rule can state the coding of
// a compressed file after the headers were read ("Header set" on Apache,
// customHeaders on IIS), and a coding can also be the server's own, applied
// after the body was captured.

// Whether the URL names a compressed file: its path ends in .br, .gz or .zst.
bool UrlNamesCompressedFile(StringPiece url);

// Whether the body of a text resource (HTML, CSS, JS, SVG) is compressed.
// Gzip and zstd have a signature.  Brotli has none, but its bytes are no
// text: either one of the first four is a control character that text does
// not use, or there is one later together with bytes that are not UTF-8.
// Text in another character set, UTF-16 with a byte order mark included, and
// a script with a raw control character are not taken for compressed.
bool TextIsCompressed(StringPiece body);

// Whether `body` is compressed, given its content type in `headers`.  Text is
// judged as above.  Other bodies have a signature of their own; when it is
// missing, a coding in `headers`, or an image that looks like brotli, counts
// as compressed.
bool BodyIsCompressed(StringPiece body, const ResponseHeaders& headers);

// Whether the response the module fetched from `url` is compressed in a way
// that an optimization cannot undo.  Gzip that the headers state, and nothing
// else, is unpacked before use and does not count.  A file named .br or .zst
// does, whatever its bytes look like.
bool FetchedInputIsCompressed(StringPiece url, StringPiece body,
                              const ResponseHeaders& headers);

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_COMPRESSED_BODY_H_

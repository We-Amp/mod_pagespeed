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

#ifndef PAGESPEED_APACHE_HEADER_UTIL_H_
#define PAGESPEED_APACHE_HEADER_UTIL_H_

#include <cstddef>
#include <memory>

#include "pagespeed/kernel/base/callback.h"
#include "pagespeed/kernel/base/string_util.h"

struct request_rec;

namespace net_instaweb {

class RequestHeaders;
class ResponseHeaders;

// Defines a predicate function used to select which request-headers
// to copy.  The callback sets the bool* arg (.second) to true if
// it wants to include the header.
//
// The StringPiece is the name of the header.
using HeaderPredicateFn = Callback2<StringPiece, bool*>;

// Converts Apache header structure into RequestHeaders, selecting
// only those for which the predicate sets its bool* argument to true.
// If the predicate is NULL, then all the headers are transferred.
//
// The predicate should be created with NewPermanentCallback and stored
// in a std::unique_ptr<Callback2>, so that it is deleted after this function
// completes.
void ApacheRequestToRequestHeaders(const request_rec& request,
                                   RequestHeaders* request_headers,
                                   HeaderPredicateFn* predicate);

// Fully converts apache request header structure into RequestHeaders.
inline void ApacheRequestToRequestHeaders(const request_rec& request,
                                          RequestHeaders* request_headers) {
  return ApacheRequestToRequestHeaders(request, request_headers, nullptr);
}

// Converts Apache header structure (request.headers_out) into ResponseHeaders
// headers. If err_headers is not NULL then request.err_headers_out is copied
// into it. In the event that headers == err_headers, the headers from
// request.err_headers_out will be appended to the list of headers, but no
// merging occurs.
void ApacheRequestToResponseHeaders(const request_rec& request,
                                    ResponseHeaders* headers,
                                    ResponseHeaders* err_headers);

// Appends the values of the header lines called name in err_headers_out, where
// httpd keeps what a CGI script or PHP-FPM sent (and "Header always set" put)
// until it merges them with headers_out when sending the response.
void ErrHeaderValues(const request_rec& request, const char* name,
                     StringVector* values);

// Adds to `headers` the Content-Encoding the origin itself applied to the
// response, which headers_out cannot show before the protocol filters merge
// it in: a script origin's headers sit in err_headers_out, and the coding
// mod_mime derived from an AddEncoding extension sits in
// request->content_encoding. An encoding already in `headers` stands.
void AddOriginContentEncoding(const request_rec& request,
                              ResponseHeaders* headers);

// Converts the ResponseHeaders to the output headers.  This function
// does not alter the status code or the major/minor version of the
// Apache request.
void ResponseHeadersToApacheRequest(const ResponseHeaders& response_headers,
                                    request_rec* request);

// Converts ResponseHeaders into Apache request err_headers.  This
// function does not alter the status code or the major/minor version
// of the Apache request.
void ErrorHeadersToApacheRequest(const ResponseHeaders& err_response_headers,
                                 request_rec* request);

// Remove downstream filters that might corrupt our caching headers.
void DisableDownstreamHeaderFilters(request_rec* request);

// Debug utility for printing Apache headers to stdout
void PrintHeaders(request_rec* request);

// Get request->headers_out as a string, intended for tests.
GoogleString HeadersOutToString(request_rec* request);

// Get request->subprocess_env as a string, intended for tests.
GoogleString SubprocessEnvToString(request_rec* request);

// Updates headers related to caching (but not Cache-Control).  Unsets them
// in both headers_out and err_headers_out, which httpd merges when sending
// the response.
void DisableCachingRelatedHeaders(request_rec* request);

// Updates caching headers to ensure the resulting response is not cached.
// Removes any max-age specification, and adds max-age=0, no-cache.  The
// computed value takes the Cache-Control directives of both headers_out and
// err_headers_out into account, and is written to headers_out only.  A
// private or no-store on any Cache-Control line of either table is kept.
void DisableCacheControlHeader(request_rec* request);

// Adds s-maxage to the response's Cache-Control for in-place resources.
// Cache-Control values are read from both request->headers_out and
// request->err_headers_out (php-fpm, CGI and 'Header always set' write to the
// latter), and combined into ONE Cache-Control header in headers_out; the
// origin's copy is removed from whichever table it came from.
//
// Returns false, leaving both tables untouched, if no s-maxage should be
// added (for example no-cache, private, or no-transform is present, or the
// request was authenticated: it carried Authorization, or request->user is
// set, or ResponseHeaders::MayAddSMaxAgeForRequest does not allow it).
// On true, *had_original says whether the response had a Cache-Control at
// all and *original holds the origin's value (multiple headers joined with
// ", ").
bool ApplyInPlaceSMaxAge(request_rec* request, int s_maxage_sec,
                         bool* had_original, GoogleString* original);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_HEADER_UTIL_H_

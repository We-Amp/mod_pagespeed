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

// What a public admin console (PublicAdminAccess on) may see of the server's
// file-system layout and internal addresses.  The configuration and log
// answers are shortened where they are written, so every reader of them,
// downloads included, gets the same text.
//
// A server path keeps only its last component: "/var/cache/pagespeed"
// becomes "…/pagespeed" (U+2026, then the path's own separator).  A path of
// one component says nothing more and stays as it is.  An address of an
// internal service becomes "[internal address]".
//
// What counts as a path, read left to right by a tokenizer (no pattern
// search), and only where a token starts (the start of the text, or after
// white space or one of ( [ { = , ; : < > | ` and quotes):
//  - an absolute POSIX path, "/a/b";
//  - a home-relative path, "~/a/b";
//  - a Windows drive path, "C:\a\b" or "C:/a/b", and a UNC path,
//    "\\server\share\a";
//  - the path of a "file://" URL;
//  - a socket spec, "unix:/a/b.sock" (the path after the colon), and so
//    any second path after a colon, "/a/b:/c/d";
//  - a path in quotes, which may hold spaces or "$": "'/a/my site/b'".
// An unquoted path ends at white space, a quote, one of , ; : | < > ` or an
// unbalanced ) ] }; dots that end a sentence after it stay outside.
//
// Left as they are: every other URL ("https://host/a/b" keeps its request
// path), a protocol-relative "//host/a", a pattern holding "*" or "?" (an
// Allow or Disallow wildcard, a request path with a query), and a slash
// inside a word ("Chrome/127.0.0.0", "text/html").

#ifndef PAGESPEED_SYSTEM_ADMIN_PATH_SHORTENER_H_
#define PAGESPEED_SYSTEM_ADMIN_PATH_SHORTENER_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// What stands in for the components of a path that are left out.
extern const char kShortenedPathEllipsis[];  // "…", UTF-8
// What stands in for an internal service's address.
extern const char kInternalAddress[];  // "[internal address]"

// Free text, such as a log line: every server path shortened.  Addresses
// are left as they are: free text cannot tell a server's address from a
// version number or a client's address.
GoogleString ShortenServerPaths(StringPiece text);

// A message line (the message history, the optimizer's log): paths as in
// ShortenServerPaths, and internal addresses written as kInternalAddress
// where the text marks them as addresses: the host and port of a URL whose
// host is internal, an internal address with a port ("10.0.0.5:6379",
// "[fd00::5]:6379", "localhost:8080"), and the cache server the module's
// own Redis and memcached messages name.  An address without a port stays.
GoogleString ShortenServerMessage(StringPiece text);

// The configuration text RewriteOptions::OptionsToString writes.  Paths
// are shortened as in ShortenServerPaths, except in the options whose value
// is a request path on this server (AdminPath, BeaconUrl, ...).  In the
// options that name a server or a socket (RedisServer, MemcachedServers,
// DistributedRewriteServers, DaemonSocketPath, DaemonApiSocketPath,
// FetchProxy, TestProxy, ExperimentalCentralControllerPort) every
// entry that is not a path is an internal service's host[:port] and becomes
// kInternalAddress.  In option values and Domain Lawyer mappings a URL
// whose host is internal (loopback, private, link-local or unique-local IP,
// "localhost", a name without a dot, or a .local, .internal, .lan or
// .home.arpa name) has its host and port replaced by kInternalAddress; its
// request path stays.  An option named for a host or address (ending in Host, Proxy,
// Server, Address or Endpoint) whose value is one internal host:port
// becomes kInternalAddress too.
GoogleString ShortenServerPathsInConfig(StringPiece config);

// A JSON answer (the optimizer's log page, a cache entry lookup): every
// string value in the document, at any depth, shortened as in
// ShortenServerMessage; numbers, keys and structure stay.  Reads `body` strictly (one JSON object, no
// comments or trailing data, no repeated key, bounded nesting) and returns
// false, leaving `out` alone, when it cannot.
bool ShortenServerPathsInJson(StringPiece body, GoogleString* out);

// The same strict reading of one JSON object, with the query values of the
// URLs in every string masked (query_mask.h).
bool MaskQueryValuesInJson(StringPiece body, GoogleString* out);

// `path` known to be one file system path (a path option's value, a cache
// file, a rule pack file): keeps its last component, whatever spaces or
// pattern characters the rest holds.  "C:\Program Files\PageSpeed\cache"
// becomes "…\cache".  A value that does not start like an absolute path
// goes through ShortenServerPaths instead.
GoogleString ShortenWholePath(StringPiece path);

// The status text of the cache backends (Cyclone files, memcached and
// redis servers): paths shortened as in ShortenServerPaths, and every
// address of an internal service written as kInternalAddress, with its
// port.  An address is a token (it starts the text or follows white space
// or one of ( [ { = , ; : < > | ` and quotes, never a slash or a word) that
// is an internal IPv4 or IPv6 literal, "localhost", a .local, .internal,
// .lan or .home.arpa name, or one of `server_hosts`, the hosts the
// configuration names as cache servers.  A version number, a counter, a
// "name:value" field and a slash-joined product token stay.
GoogleString ShortenCacheBackendStatus(StringPiece text,
                                       const StringVector& server_hosts);

// A "host[:port]" the admin answers name the server by: kInternalAddress
// when the host is internal (IsInternalHost, which counts a name without a
// dot), otherwise as it is.
GoogleString MaskInternalHostPort(StringPiece host_port);

// Whether `host` (no port; an IPv6 address with or without its brackets)
// names an internal service, as ShortenServerPathsInConfig decides it.
bool IsInternalHost(StringPiece host);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_ADMIN_PATH_SHORTENER_H_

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

#include "pagespeed/apache/header_util.h"

#include <cstddef>
#include <cstdio>
#include <memory>
#include <utility>

#include "apr_strings.h"
#include "base/logging.h"
#include "http_core.h"
#include "http_protocol.h"
#include "pagespeed/apache/apr_timer.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/callback.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/caching_headers.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

namespace {

using RequestPredicatePair = std::pair<RequestHeaders*, HeaderPredicateFn*>;

int AddAttributeCallback(void* rec, const char* key, const char* value) {
  RequestPredicatePair* rpp = static_cast<RequestPredicatePair*>(rec);
  bool ok = true;
  if (rpp->second != nullptr) {
    ok = false;  // Default to false if the predicate doesn't set *ok.
    rpp->second->Run(key, &ok);
  }
  if (ok) {
    rpp->first->Add(key, value);
  }
  return 1;
}

int AddResponseAttributeCallback(void* rec, const char* key,
                                 const char* value) {
  ResponseHeaders* response_headers = static_cast<ResponseHeaders*>(rec);
  response_headers->Add(key, value);
  return 1;
}

int CollectValueCallback(void* rec, const char* key, const char* value) {
  static_cast<StringVector*>(rec)->push_back(value == nullptr ? "" : value);
  return 1;
}

template <typename T>
void FixUpH2Version(T* headers) {
  // mod_h2 sets protocol version to 2.0 when h2 (or h2c) are in use.
  // This conservatively sets it back to 1.1 in the header objects
  // (with h2 support kept track of separately), for defensive reasons:
  // The only place the major.minor protocol version shows up is in HTTP*1*
  // messages, and talking about HTTP/2.0 in them makes no sense.
  if (headers->major_version() == 2 && headers->minor_version() == 0) {
    headers->set_major_version(1);
    headers->set_minor_version(1);
  }
}

}  // namespace

void ApacheRequestToRequestHeaders(const request_rec& request,
                                   RequestHeaders* request_headers,
                                   HeaderPredicateFn* predicate) {
  RequestPredicatePair rpp(request_headers, predicate);
  if (request.method != nullptr) {
    request_headers->set_method(
        RequestHeaders::MethodFromString(request.method));
  }
  if (request.proto_num >= 1000) {
    // proto_num is the version number of protocol; 1.1 = 1001
    request_headers->set_major_version(request.proto_num / 1000);
    request_headers->set_minor_version(request.proto_num % 1000);

    FixUpH2Version(request_headers);
  }
  apr_table_do(AddAttributeCallback, &rpp, request.headers_in, NULL);
}

void ApacheRequestToResponseHeaders(const request_rec& request,
                                    ResponseHeaders* headers,
                                    ResponseHeaders* err_headers) {
  headers->set_status_code(request.status);
  if (request.proto_num >= 1000) {
    // proto_num is the version number of protocol; 1.1 = 1001
    headers->set_major_version(request.proto_num / 1000);
    headers->set_minor_version(request.proto_num % 1000);

    FixUpH2Version(headers);
  }
  apr_table_do(AddResponseAttributeCallback, headers, request.headers_out,
               NULL);
  // httpd sends request.content_type, whatever headers_out says: a filter
  // that converts the body changes only the former, and a proxied response
  // has both.
  if (request.content_type != nullptr &&
      headers->Has(HttpAttributes::kContentType)) {
    headers->Replace(HttpAttributes::kContentType, request.content_type);
  }
  if (err_headers != nullptr) {
    apr_table_do(AddResponseAttributeCallback, err_headers,
                 request.err_headers_out, NULL);
  }
}

void ErrHeaderValues(const request_rec& request, const char* name,
                     StringVector* values) {
  if (request.err_headers_out != nullptr) {
    apr_table_do(CollectValueCallback, values, request.err_headers_out, name,
                 NULL);
  }
}

void AddOriginContentEncoding(const request_rec& request,
                              ResponseHeaders* headers) {
  if (headers->Has(HttpAttributes::kContentEncoding)) {
    // headers_out already states one, and nothing between here and the
    // protocol filters adds a second.
    return;
  }
  // Before the protocol filters merge them, the origin's own coding sits in
  // either of two places headers_out does not show: a script origin's
  // headers (err_headers_out -- CGI, FastCGI, PHP), or the coding mod_mime
  // derived from the file name's AddEncoding extension
  // (request->content_encoding -- a pre-compressed asset). A snapshot taken
  // at a pre-protocol seam states the bytes' encoding only if it looks here.
  const char* encoding =
      apr_table_get(request.err_headers_out, HttpAttributes::kContentEncoding);
  if (encoding == nullptr || *encoding == '\0') {
    encoding = request.content_encoding;
  }
  if (encoding != nullptr && encoding[0] != '\0') {
    headers->Replace(HttpAttributes::kContentEncoding, encoding);
  }
}

void AddResponseHeadersToRequestHelper(const ResponseHeaders& response_headers,
                                       request_rec* request,
                                       apr_table_t* table) {
  for (int i = 0, n = response_headers.NumAttributes(); i < n; ++i) {
    const GoogleString& name = response_headers.Name(i);
    const GoogleString& value = response_headers.Value(i);
    if (StringCaseEqual(name, HttpAttributes::kContentType)) {
      // ap_set_content_type does not make a copy of the string, we need
      // to duplicate it.
      char* ptr = apr_pstrdup(request->pool, value.c_str());
      ap_set_content_type(request, ptr);
    } else {
      // apr_table_add makes copies of both head key and value, so we do not
      // have to duplicate them.
      apr_table_add(table, name.c_str(), value.c_str());
    }
  }
}

void ResponseHeadersToApacheRequest(const ResponseHeaders& response_headers,
                                    request_rec* request) {
  AddResponseHeadersToRequestHelper(response_headers, request,
                                    request->headers_out);
}

void ErrorHeadersToApacheRequest(const ResponseHeaders& err_response_headers,
                                 request_rec* request) {
  AddResponseHeadersToRequestHelper(err_response_headers, request,
                                    request->err_headers_out);
}

void DisableDownstreamHeaderFilters(request_rec* request) {
  // Prevent downstream filters from corrupting our headers.
  ap_filter_t* filter = request->output_filters;
  while (filter != nullptr) {
    ap_filter_t* next = filter->next;
    if ((StringCaseEqual(filter->frec->name, "MOD_EXPIRES")) ||
        (StringCaseEqual(filter->frec->name, "FIXUP_HEADERS_OUT"))) {
      ap_remove_output_filter(filter);
    }
    filter = next;
  }
}

int PrintAttributeCallback(void* rec, const char* key, const char* value) {
  fprintf(stdout, "    %s: %s\n", key, value);
  return 1;
}

// This routine is intended for debugging so fprintf to stdout is the way
// to get instant feedback.
void PrintHeaders(request_rec* request) {
  puts("Input headers:");
  apr_table_do(PrintAttributeCallback, nullptr, request->headers_in, NULL);
  puts("Output headers:");
  apr_table_do(PrintAttributeCallback, nullptr, request->headers_out, NULL);
  puts("Err_Output headers:");
  apr_table_do(PrintAttributeCallback, nullptr, request->err_headers_out, NULL);
  fflush(stdout);
}

int StringAttributeCallback(void* rec, const char* key, const char* value) {
  GoogleString* out = static_cast<GoogleString*>(rec);
  out->append(key);
  out->append(": ");
  out->append(value);
  out->append("\n");
  return 1;
}

GoogleString HeadersOutToString(request_rec* request) {
  GoogleString out;
  apr_table_do(StringAttributeCallback, &out, request->headers_out, NULL);
  return out;
}

GoogleString SubprocessEnvToString(request_rec* request) {
  GoogleString out;
  apr_table_do(StringAttributeCallback, &out, request->subprocess_env, NULL);
  return out;
}

class ApacheCachingHeaders : public CachingHeaders {
 public:
  explicit ApacheCachingHeaders(request_rec* request)
      : CachingHeaders(request->status), request_(request) {}

  bool Lookup(const StringPiece& key, StringPieceVector* values) override {
    // httpd sends err_headers_out merged with headers_out, so a header can
    // be present in both tables at once: a Cache-Control set by php-fpm, a
    // CGI script or "Header always set" sits in err_headers_out while
    // headers_out may hold another one.  Collect the values from both
    // tables, in the order httpd sends them.
    bool found = false;
    for (apr_table_t* table :
         {request_->err_headers_out, request_->headers_out}) {
      const char* value = apr_table_get(table, key.as_string().c_str());
      if (value != nullptr) {
        found = true;
        SplitStringPieceToVector(value, ",", values, true);
      }
    }
    if (found) {
      for (auto& value : *values) {
        TrimWhitespace(&value);
      }
    }
    return found;
  }

  bool IsLikelyStaticResourceType() const override {
    DCHECK(false);  // not called in our use-case.
    return false;
  }

  bool IsCacheableResourceStatusCode() const override {
    DCHECK(false);  // not called in our use-case.
    return false;
  }

 private:
  request_rec* request_;

  ApacheCachingHeaders(const ApacheCachingHeaders&) = delete;
  ApacheCachingHeaders& operator=(const ApacheCachingHeaders&) = delete;
};

namespace {

// The private and no-store stated on any Cache-Control line of a response.
struct CacheControlLimits {
  bool is_private = false;
  bool no_store = false;
};

void NoteCacheControlLimits(StringPiece field_value,
                            CacheControlLimits* limits) {
  StringPieceVector elements;
  SplitStringPieceToVector(field_value, ",", &elements,
                           true /* omit empty strings */);
  for (StringPiece element : elements) {
    StringPiece::size_type eq = element.find('=');
    StringPiece name =
        eq == StringPiece::npos ? element : element.substr(0, eq);
    TrimWhitespace(&name);
    if (StringCaseEqual(name, HttpAttributes::kPrivate)) {
      limits->is_private = true;
    } else if (StringCaseEqual(name, HttpAttributes::kNoStore)) {
      limits->no_store = true;
    }
  }
}

}  // namespace

void DisableCacheControlHeader(request_rec* request) {
  // Turn off Cache-Control header for the HTTP requests.
  ApacheCachingHeaders headers(request);
  // The generated value accounts for the Cache-Control directives of both
  // tables (Lookup reads err_headers_out too), so compute it before touching
  // either table. The response must carry only ours: drop the origin's from
  // err_headers_out, then write ours to headers_out.
  GoogleString value = headers.GenerateDisabledCacheControl();

  // Never more storable than the operator or the origin said: a private or
  // no-store on any Cache-Control line, in either table, stays on ours.
  StringVector lines;
  if (request->err_headers_out != nullptr) {
    apr_table_do(CollectValueCallback, &lines, request->err_headers_out,
                 HttpAttributes::kCacheControl, nullptr);
  }
  apr_table_do(CollectValueCallback, &lines, request->headers_out,
               HttpAttributes::kCacheControl, nullptr);
  CacheControlLimits stated, kept;
  for (const GoogleString& line : lines) {
    NoteCacheControlLimits(line, &stated);
  }
  NoteCacheControlLimits(value, &kept);
  if (stated.is_private && !kept.is_private) {
    StrAppend(&value, ", ", HttpAttributes::kPrivate);
  }
  if (stated.no_store && !kept.no_store) {
    StrAppend(&value, ", ", HttpAttributes::kNoStore);
  }
  apr_table_unset(request->err_headers_out, HttpAttributes::kCacheControl);
  apr_table_set(request->headers_out, HttpAttributes::kCacheControl,
                value.c_str());
}

bool ApplyInPlaceSMaxAge(request_rec* request, int s_maxage_sec,
                         bool* had_original, GoogleString* original) {
  // Never on the response to an authenticated request: one that carried
  // Authorization, or one Apache authenticated by any scheme (request->user).
  // The recorder classifies both as authorized and refuses to store such a
  // response unless the origin marked it public, and s-maxage is one of the
  // directives that lets a shared cache store a response to an authenticated
  // request and reuse it for other clients (RFC 9111 section 3.5): adding it
  // would grant downstream caches a permission the origin did not give.
  if (apr_table_get(request->headers_in, HttpAttributes::kAuthorization) !=
          nullptr ||
      request->user != nullptr) {
    return false;
  }
  // Nor on anything but a response ResponseHeaders::MayAddSMaxAgeForRequest
  // allows, judged on both tables as the response will be sent.
  ResponseHeaders unstamped;
  ApacheRequestToResponseHeaders(
      *request, &unstamped,
      request->err_headers_out != nullptr ? &unstamped : nullptr);
  // The content type reaches headers_out only at AP_FTYPE_PROTOCOL.
  if (request->content_type != nullptr &&
      unstamped.Lookup1(HttpAttributes::kContentType) == nullptr) {
    unstamped.Replace(HttpAttributes::kContentType, request->content_type);
  }
  // httpd adds the Date later still, and without one nothing counts as
  // cacheable.
  AprTimer timer;
  unstamped.SetDate(timer.NowMs());
  unstamped.ComputeCaching();
  const RequestHeaders::Properties request_properties(
      apr_table_get(request->headers_in, HttpAttributes::kCookie) != nullptr,
      apr_table_get(request->headers_in, HttpAttributes::kCookie2) != nullptr,
      false /* an authenticated request was refused above */);
  if (!unstamped.MayAddSMaxAgeForRequest(request_properties)) {
    return false;
  }
  StringVector values;
  // err_headers_out first, then headers_out: the order Apache uses when it
  // merges the two tables.
  if (request->err_headers_out != nullptr) {
    apr_table_do(CollectValueCallback, &values, request->err_headers_out,
                 HttpAttributes::kCacheControl, nullptr);
  }
  apr_table_do(CollectValueCallback, &values, request->headers_out,
               HttpAttributes::kCacheControl, nullptr);
  GoogleString existing;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      existing += ", ";
    }
    existing += values[i];
  }
  GoogleString updated;
  if (!ResponseHeaders::ApplySMaxAge(s_maxage_sec, existing, &updated)) {
    return false;
  }
  *had_original = !values.empty();
  *original = existing;
  // Merge into a single header: drop the origin's copy from both tables.
  apr_table_unset(request->headers_out, HttpAttributes::kCacheControl);
  if (request->err_headers_out != nullptr) {
    apr_table_unset(request->err_headers_out, HttpAttributes::kCacheControl);
  }
  apr_table_set(request->headers_out, HttpAttributes::kCacheControl,
                updated.c_str());
  return true;
}

void DisableCachingRelatedHeaders(request_rec* request) {
  // Turn off headers related to caching (but not Cache-Control) for the
  // HTTP requests.
  const StringPieceVector& response_headers_to_remove =
      HttpAttributes::CachingHeadersToBeRemoved();
  for (auto i : response_headers_to_remove) {
    apr_table_unset(request->headers_out, i.as_string().c_str());
    // The response is sent with err_headers_out merged in, where php-fpm,
    // CGI scripts and "Header always set" put their caching headers; unset
    // them there as well, or they would survive next to ours.
    apr_table_unset(request->err_headers_out, i.as_string().c_str());
  }
}

}  // namespace net_instaweb

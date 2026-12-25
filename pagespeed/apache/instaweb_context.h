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

#ifndef PAGESPEED_APACHE_INSTAWEB_CONTEXT_H_
#define PAGESPEED_APACHE_INSTAWEB_CONTEXT_H_

#include <memory>

#include "net/instaweb/http/public/request_context.h"
#include "pagespeed/apache/apache_child_exit.h"
#include "pagespeed/apache/html_flush_window.h"
#include "pagespeed/automatic/html_detector.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/user_agent_matcher.h"

// The httpd header must be after the
// apache_rewrite_driver_factory.h. Otherwise, the compiler will
// complain "strtoul_is_not_a_portable_function_use_strtol_instead".
#include "apr_pools.h"
#include "pagespeed/apache/apache_httpd_includes.h"

namespace net_instaweb {

class ApacheServerContext;
class GoogleUrl;
class GzipInflater;
class QueryParams;
class RequestHeaders;
class ResponseHeaders;
class RewriteDriver;
class RewriteOptions;

const char kPagespeedOriginalUrl[] = "mod_pagespeed_original_url";

// Saved beside kPagespeedOriginalUrl: whether httpd's reading of the request
// and the module's name the same resource (see
// InstawebContext::SaveInPlaceUrlAgreement).
const char kPagespeedInPlaceUrlAgreement[] =
    "mod_pagespeed_in_place_url_agreement";

// Saved beside it: the same for the path alone (RequestPathReadsAlike).
const char kPagespeedPathReadAlike[] = "mod_pagespeed_path_read_alike";

// Saved beside it: httpd's request->uri at the time the verdict was made
// (see InstawebContext::InPlaceTargetKept).
const char kPagespeedInPlaceUri[] = "mod_pagespeed_in_place_uri";

// Saved beside it, in the fixups phase before mod_rewrite's fixup (and after
// mod_proxy's where httpd runs that one first): the file and handler httpd
// mapped the request to before any later fixup (a per-directory rewrite, a
// [P] rule, an alias in an <If>) could move it (see
// InstawebContext::SaveInPlaceTarget).
const char kPagespeedInPlaceFilename[] = "mod_pagespeed_in_place_filename";
const char kPagespeedInPlaceHandler[] = "mod_pagespeed_in_place_handler";

// Set by the first instance of the HTML output filter that looks at a
// response (see InstawebContext::ClaimHtmlFilterDecision).
const char kPagespeedHtmlFilterDecided[] = "mod_pagespeed_html_filter_decided";

// Saved beside it: the method of the request the client sent (see
// InstawebContext::SaveClientMethod).
const char kPagespeedClientMethod[] = "mod_pagespeed_client_method";

// Generic deleter meant to be used with apr_pool_cleanup_register().
template <class T>
apr_status_t apache_cleanup(void* object) {
  if (ApacheChildEndsInRequest()) return APR_SUCCESS;
  T* resolved = static_cast<T*>(object);
  delete resolved;
  return APR_SUCCESS;
}

// Context for an HTML rewrite.
//
// One is created for responses that appear to be HTML (although there is
// a basic sanity check that the first non-space char is '<').
//
// The rewriter will put the rewritten content into the output string when
// flushed or finished. We call Flush when we see the FLUSH bucket, and
// call Finish when we see the EOS bucket.
//
// TODO(sligocki): Factor out similarities between this and ProxyFetch.
class DaemonHtmlRecording;

class InstawebContext {
 public:
  enum ContentEncoding { kNone, kGzip, kDeflate, kOther };
  enum ContentDetectionState { kStart, kHtml, kNotHtml };

  // Takes ownership of request_headers.
  InstawebContext(request_rec* request, RequestHeaders* request_headers,
                  const ContentType& content_type,
                  ApacheServerContext* server_context,
                  const GoogleString& base_url,
                  const RequestContextPtr& request_context,
                  const QueryParams& pagespeed_query_params,
                  const QueryParams& pagespeed_option_cookies,
                  bool use_custom_options, const RewriteOptions& options);
  ~InstawebContext();

  void Rewrite(const char* input, int size);
  void Flush();
  void Finish();

  // True when a FLUSH bucket passed on now would make Apache send the response
  // headers as the origin wrote them while a filter may still edit them: the
  // page's Vary names are added to them, and the rule_packs filter rewrites a
  // Link header when it reaches the end of the head. So until the parser has
  // seen data (a flush that arrives before the first body bytes, as a proxied
  // origin's header write produces) the flush has nothing of ours to flush
  // and is better held back. Only while the body is undecided: once it is
  // known, a flush is passed on.
  bool FlushWouldSendEditableHeaders() const;

  apr_bucket_brigade* bucket_brigade() const { return bucket_brigade_; }
  // DaemonHtmlCache: the HTML cache engine's recording of this response, or
  // nullptr when the option is off.  Owned by the request pool.
  DaemonHtmlRecording* daemon_html_recording() const {
    return daemon_html_recording_;
  }
  void set_daemon_html_recording(DaemonHtmlRecording* recording) {
    daemon_html_recording_ = recording;
  }
  ContentEncoding content_encoding() const { return content_encoding_; }
  ApacheServerContext* apache_server_context() { return server_context_; }
  const GoogleString& output() { return output_; }
  bool empty() const { return output_.empty(); }
  void clear() { output_.clear(); }  // TODO(jmarantz): needed?

  ResponseHeaders* response_headers() { return response_headers_.get(); }

  bool sent_headers() { return sent_headers_; }
  void set_sent_headers(bool sent) { sent_headers_ = sent; }

  bool populated_headers() const { return populated_headers_; }

  // Populated response_headers_ with the request's headers_out table.
  void PopulateHeaders(request_rec* request);

  // Looks up the apache server context from the server rec.
  // TODO(jmarantz): Is there a better place to put this?  It needs to
  // be used by both mod_instaweb.cc and instaweb_handler.cc.
  static ApacheServerContext* ServerContextFromServerRec(server_rec* server);

  // Returns a fetchable URI from a request, using the request pool.
  static const char* MakeRequestUrl(const RewriteOptions& global_options,
                                    request_rec* request);

  // The scheme MakeRequestUrl gives the URL of a request whose target is a
  // path: httpd's scheme for the request, or a valid X-Forwarded-Proto when
  // the server respects it.
  static StringPiece OriginFormScheme(const RewriteOptions& global_options,
                                      request_rec* request);

  // Records whether httpd and the module read this request alike, beside the
  // URL MakeRequestUrl saved, and returns it.  In-place optimization keys its
  // lookups and recordings on `url`, the module's parse of the request line;
  // httpd matched <Location> and <Directory> and applied its access rules on
  // its own reading: `request->uri` (normalized, before any module rewrites
  // it) on `server_host` under `server_scheme` (see OriginFormScheme),
  // merging runs of slashes when `merge_slashes`.
  // Called at translate_name time.  A request that follows another -- an
  // internal redirect or a subrequest -- keeps the verdict of the request its
  // URL came from, found exactly as MakeRequestUrl finds that URL; the
  // verdict is computed only for a request that starts a chain.
  static bool SaveInPlaceUrlAgreement(request_rec* request,
                                      const GoogleUrl& url,
                                      StringPiece server_scheme,
                                      StringPiece server_host,
                                      bool merge_slashes);

  // The verdict SaveInPlaceUrlAgreement recorded for this request, or for the
  // request its URL came from.  False when none was recorded.
  static bool InPlaceUrlAgreed(request_rec* request);

  // Whether httpd and the module read the same path in the target of the
  // request that the module's URL came from (RequestPathReadsAlike), as
  // recorded by SaveInPlaceUrlAgreement.  False when nothing was recorded.
  static bool PathReadAlike(request_rec* request);

  // The verdict of the request the client sent, never one a request that
  // follows it computed for itself: for a request that starts a chain its
  // own, for any other the verdict found on the requests it follows.  False
  // when none was recorded there (the first request's translate_name hook
  // did not run, or the walk stopped at a not-found).
  static bool ClientUrlAgreed(request_rec* request);

  // Whether a response to `request` may be recorded in place: it is the
  // request the client sent (no internal redirect, no subrequest), httpd
  // still serves it under the URI it read when the verdict was saved, and
  // mod_rewrite did not rewrite it to another target.  A rewrite can pick
  // the target from a request header, a cookie or a file on disk, and its
  // response is then not the URL's for every client.  Such a request is
  // neither looked up nor recorded.
  static bool InPlaceTargetKept(const request_rec* request);

  // Whether a response to `request` is recorded under `record_url`: only
  // when that URL's query is byte for byte request->args
  // (InPlaceQueryAgrees).  Lookup is not affected.
  static bool InPlaceRecordQueryAgrees(const request_rec* request,
                                       const GoogleUrl& record_url);

  // Whether httpd is answering `request` with an error: the request for a
  // local ErrorDocument, which starts with the status of the request that
  // failed (as does any request it is redirected to in turn), and the
  // subrequests made while serving one.  The module leaves such a request to
  // httpd.
  static bool IsErrorPass(const request_rec* request);

  // True the first time it is called for `request`, false after.  The HTML
  // output filter decides once per response whether to rewrite it: a
  // configuration that names MOD_PAGESPEED_OUTPUT_FILTER twice (the
  // package's server-wide AddOutputFilterByType plus one in a virtual host)
  // runs two instances, and the first strips the PageSpeed option lines from
  // the response as it reads them, so a second instance that decided again
  // would rewrite a response that said "PageSpeed: off" (the admin console
  // among them).
  static bool ClaimHtmlFilterDecision(request_rec* request);

  // Saves the file and handler the request is mapped to, in the fixups
  // phase before mod_rewrite (see InstawebHandler::RegisterInPlaceTargetHooks),
  // for InPlaceTargetKept.
  static void SaveInPlaceTarget(request_rec* request);

  // Saves the method of the request the client sent, at translate_name
  // time, beside the URL agreement: the request's own method for a request
  // that starts a chain, else the one the request it follows saved.  httpd
  // rewrites the method of a request to GET before some internal redirects
  // (an ErrorDocument, a CGI script's local Location), and the redirected
  // request copies it, so a later request's own method may not be the
  // client's.
  static void SaveClientMethod(request_rec* request);

  // The method SaveClientMethod saved for this request or the one it
  // follows; without one, the first token of the request line (which an
  // internal redirect carries over unchanged).  Never null.
  static const char* ClientMethod(request_rec* request);

  // The device class (phone, tablet, desktop) a page view's property-cache
  // lookup is keyed by, which is also recorded on the driver.
  //
  // It is read from the request's own User-Agent header, the same source the
  // beacon handler classifies the posting browser from.  The two have to
  // agree: the nonce handed out with an instrumented page is stored in the
  // entry this lookup reads, and a browser's report is only accepted when its
  // nonce is found in the entry for the reporting browser's class.
  //
  // It must not be read from the driver: the lookup runs before the driver is
  // given the request headers, so the driver's user agent is still empty
  // there, and an empty user agent classifies as desktop.
  static UserAgentMatcher::DeviceType DeviceTypeForPropertyCacheLookup(
      const RequestHeaders& request_headers, RewriteDriver* driver);

 private:
  class WindowSink;

  DaemonHtmlRecording* daemon_html_recording_ = nullptr;
  void ComputeContentEncoding(request_rec* request);
  void BlockingPropertyCacheLookup();
  void ProcessBytes(const char* input, int size);

  // Checks to see if there was an experiment cookie sent with the request.
  // If there was not, set one, and add a Set-Cookie header to the
  // response headers.
  // If there was one, make sure to set the options state appropriately.
  void SetExperimentStateAndCookie(request_rec* request,
                                   RewriteOptions* options);

  GoogleString output_;  // content after instaweb rewritten.
  apr_bucket_brigade* bucket_brigade_;
  ContentEncoding content_encoding_;
  const ContentType content_type_;

  ApacheServerContext* server_context_;
  RewriteDriver* rewrite_driver_;
  StringWriter string_writer_;
  std::unique_ptr<GzipInflater> inflater_;
  HtmlDetector html_detector_;
  GoogleString absolute_url_;
  std::unique_ptr<RequestHeaders> request_headers_;
  std::unique_ptr<ResponseHeaders> response_headers_;
  bool started_parse_;
  // Cuts the body into windows and flushes between them.
  HtmlFlushWindow flush_window_;
  bool sent_headers_;
  bool populated_headers_;

  InstawebContext(const InstawebContext&) = delete;
  InstawebContext& operator=(const InstawebContext&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_INSTAWEB_CONTEXT_H_

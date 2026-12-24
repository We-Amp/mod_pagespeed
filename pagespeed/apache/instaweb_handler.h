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

// The Apache handler for rewritten resources and a couple other Apache hooks.

#ifndef PAGESPEED_APACHE_INSTAWEB_HANDLER_H_
#define PAGESPEED_APACHE_INSTAWEB_HANDLER_H_

#include <memory>

#include "apr_pools.h"   // for apr_status_t
#include "apr_tables.h"  // for apr_array_header_t
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "pagespeed/apache/apache_fetch.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/query_params.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
// The httpd header must be after the instaweb_context.h. Otherwise,
// the compiler will complain
// "strtoul_is_not_a_portable_function_use_strtol_instead".
#include "pagespeed/apache/apache_httpd_includes.h"

namespace net_instaweb {

// Request note the not-found reporting (ApacheServerContext::ReportNotFound
// helpers) leaves when it counted and logged a 404 but did not itself write
// anything to the client: the Apache handler then returns HTTP_NOT_FOUND so
// httpd's ap_die path, and the site's ErrorDocument, produce the response.
extern const char kPagespeedNotFoundNote[];

class ApacheConfig;
class ApacheRequestContext;
class ApacheRewriteDriverFactory;
class ApacheServerContext;
class IproRecorder;
struct DaemonRecordRequest;
struct DaemonServeDecision;
struct DaemonServeRequest;

// Context for handling a request, computing options and request headers in
// the constructor.
//
// TODO(jmarantz): There are many static methods in this class.  Some
// of them need to stay that way as they are used as C entry points.
// Some are helper methods, and we could adopt a policy of requiring
// the static methods to instantiate the class (possibly making its
// constructor lighter weight) and then calling them explicitly.  For
// the time being, we'll leave these static methods with the
// non-compliant lower_case_names_with_underscores naming convention
// and fix their naming when we update whether they should be static
// or not.
class InstawebHandler {
 public:
  explicit InstawebHandler(request_rec* request);
  ~InstawebHandler();

  // Any PageSpeed query params are removed.
  const GoogleUrl& stripped_gurl() const { return stripped_gurl_; }
  const RequestContextPtr request_context() const { return request_context_; }
  bool use_custom_options() const { return custom_options_.get() != nullptr; }
  const QueryParams& query_params() { return rewrite_query_.query_params(); }
  const QueryParams& pagespeed_query_params() {
    return rewrite_query_.pagespeed_query_params();
  }
  const QueryParams& pagespeed_option_cookies() {
    return rewrite_query_.pagespeed_option_cookies();
  }

  void RemoveStrippedResponseHeadersFromApacheRequest();

  // Makes a driver from the request_context and options.  Note that
  // this can only be called once, as it potentially mutates the options
  // as it transfers ownership of custom_options. The driver is owned by
  // the InstawebHandler and will be cleaned up at destruction, unless you
  // call DisownDriver().
  RewriteDriver* MakeDriver();

  // Prevent "this" from cleaning up rewrite_driver_ at destruction.
  void DisownDriver();

  // Allocates a Fetch object associated with the current request and
  // the specified URL.  Include in debug_info anything that's cheap to create
  // and would be informative if something went wrong with the fetch.
  // If any uses will be from other threads you must set buffered=true to keep
  // your other thread from getting blocked if our output is being read by a
  // slow reader.
  ApacheFetch* MakeFetch(const GoogleString& url, bool buffered,
                         StringPiece debug_info);

  // Allocates a Fetch object associated with the current request and its URL.
  // Please read the comment above before setting buffered=false.
  ApacheFetch* MakeFetch(bool buffered, StringPiece debug_info) {
    return MakeFetch(original_url_, buffered, debug_info);
  }

  // Attempts to handle this as a proxied resource (see
  // MapProxyDomain). Returns false if the proxy handling didn't
  // occur, and another handler should take over the request.
  bool HandleAsProxy();

  // Whether the URL is one that HandleAsProxy() is for.
  bool IsProxyMapped();

  // Tries to acts as a full-featured proxy, handling both HTML and
  // resources.
  void HandleAsProxyForAll();

  // DaemonHtmlCache: answers a request for a page's Markdown copy
  // (serve-variants), or with the stored page replayed through the rewriter
  // (serve-cached-html), from the optimizer's volume when the HTML cache
  // engine allows it (apache_daemon_html.h).  Returns false, with the
  // request untouched, for every request it does not answer.  Needs no
  // in-place optimization.  The handler's one serve point.
  bool ServeDaemonHtml();

  // Attempts to handle this as an in-place resource. Returns false if
  // the in-place handling didn't occur, and another handler should take
  // over the request.
  bool HandleAsInPlace();

  // Unconditionally handles a resource that looks like a .pagespeed. resource,
  // whether the result is success or failure.
  void HandleAsPagespeedResource();

  // Waits for an outstanding fetch (obtained by MakeFetch) to complete.  On
  // failure, a failure response will be sent to the client.  The request is
  // handled unconditionally.
  void WaitForFetch();

  // Loads the URL based on the fetchers and other infrastructure in the
  // factory, returning true if the request was handled.  This is used
  // both for slurping and for handling URLs ending with proxy_suffix.
  bool ProxyUrl();

  // Checks to see whether the configuration has set up cookie-based
  // proxy authentication.  If so, and the cookies are not present,
  // clients will be redirected to a page where the cookies can be
  // obtained.  Returns true if the client is authorized for proxying.
  // Return false and responds to the request_ if the client was not
  // authorized.
  bool AuthenticateProxy();

  RequestHeaders* ReleaseRequestHeaders() { return request_headers_.release(); }

  // Returns the options, whether they were custom-computed due to htaccess
  // file, query params, or headers, or were the default options for the vhost.
  const ApacheConfig* options() { return options_; }

  // Was this request made by mod_pagespeed itself? If so, we should not try to
  // handle it, just let Apache deal with it like normal.
  static bool is_pagespeed_subrequest(request_rec* request);

  // Handle mod_pagespeed-specific requests. Handles both .pagespeed. rewritten
  // resources and /mod_pagespeed_statistics, /mod_pagespeed_beacon, etc.
  static apr_status_t instaweb_handler(request_rec* request);

  // Save the original URL as a request "note" before mod_rewrite has
  // a chance to corrupt mod_pagespeed's generated URLs, which would
  // prevent instaweb_handler from being able to decode the resource.
  static apr_status_t save_url_hook(request_rec* request);

  // A fixups hook before mod_rewrite's: saves the file and handler the
  // request is mapped to (InstawebContext::SaveInPlaceTarget).  Always
  // declines.
  static int save_in_place_target_hook(request_rec* request);

  // A fixups hook after mod_proxy's: saves the mapping too, once mod_proxy
  // has put a ProxyPass target into its final form, but only where httpd
  // runs it before mod_rewrite's fixups (see NoteInPlaceTargetHookOrder).
  // The later of the two saves stands; where this one saves, both run
  // before mod_rewrite's fixup and the later one runs after mod_proxy's.
  // Always declines.
  static int save_in_place_proxied_target_hook(request_rec* request);

  // Registers the two fixups hooks above.  The mapping must be saved before
  // mod_rewrite's fixup and, for a ProxyPass, after mod_proxy's; httpd up
  // to 2.4.62 runs mod_proxy's fixup first and 2.4.63 and later run
  // mod_rewrite's first, so no single hook can name both without closing a
  // cycle in httpd's hook sort, which then never ends.  Each hook names one
  // of them.
  static void RegisterInPlaceTargetHooks();

  // Whether, in the sorted fixups hooks `fixups` (ap_hook_get_fixups()),
  // save_in_place_proxied_target_hook runs before every mod_rewrite fixup.
  static bool ProxiedTargetHookPrecedesRewrite(
      const apr_array_header_t* fixups);

  // Reads the sorted fixups hooks once httpd has sorted them (post_config)
  // and lets save_in_place_proxied_target_hook save only when it precedes
  // mod_rewrite's fixups.
  static void NoteInPlaceTargetHookOrder();

  // Implementation of the Apache 'translate_name' hook. Used by the actual hook
  // 'save_url_hook' and directly when we already have the server context.
  static apr_status_t save_url_in_note(request_rec* request,
                                       ApacheServerContext* server_context);

  // By default, apache imposes limitations on URL segments of around
  // 256 characters that appear to correspond to filename limitations.
  // To prevent that, we hook map_to_storage for our own purposes.
  static apr_status_t instaweb_map_to_storage(request_rec* request);

  // This must be called on any in-place recorder allocated by
  // instaweb_handler before calling DoneAndSetHeaders() on it.
  static void AboutToBeDoneWithRecorder(request_rec* request,
                                        IproRecorder* recorder);

  // Attaches an in-place recorder to this response, transferring ownership to
  // the request pool.  The in-place output filters drive its lifecycle.
  //
  // `rewrite_caching_headers` is a SUBSTRATE decision -- see the definition.
  void AttachInPlaceRecorder(IproRecorder* recorder,
                             bool rewrite_caching_headers);

  // One request header, read straight off the Apache request rather than off
  // request_headers_, which has been stripped for resource fetching.
  StringPiece RequestHeader(const char* name) const;

  // Gathers what the daemon-side recorder needs about the request, before the
  // response starts.  See the definition for why it cannot wait.
  void BuildDaemonRecordRequest(
      const RequestHeaders::Properties& request_properties,
      DaemonRecordRequest* request);

  // The four request fields the peer's classifier derives a capability mask
  // from, and the density hint applied on top.  ONE reader for both arms; see
  // the definition.
  void CapabilityHeaders(StringPiece* accept, StringPiece* user_agent,
                         StringPiece* save_data, StringPiece* accept_encoding,
                         StringPiece* sec_ch_dpr) const;

  // Gathers what the daemon-side SERVE arm needs about the request.
  void BuildDaemonServeRequest(DaemonServeRequest* request);

  // The site of this request's server record, for both daemon arms: the
  // digest of the record's derived fragment when it has one, else of its
  // server context's global configuration.  Never of options_, which also
  // hold per-directory settings that do not choose the site.
  GoogleString DaemonSiteId() const;

  // Records one serve class against the peer's serve-stats mmap.
  void RecordDaemonServeClass(int serve_class);

  // Records one worker-processed serve HIT against the peer's serve-stats
  // mmap.  The GATE is the caller's; see ServeFromDaemonSubstrate.
  void RecordDaemonServeHit(const DaemonServeDecision& decision);

  // Answers this request from the optimizer daemon's shared cache if it can.
  // A false return is the substrate declining, not an error.
  bool ServeFromDaemonSubstrate();

  // Whether a response this handler writes is handed to the serving chain's
  // compressor: a 200 of a compressible media type whose body is NOT already
  // content-coded.  A stored compressed copy from the optimizer's cache is
  // the coded case -- compressing it again would send bytes no client can
  // decode.  Public and static so the rule is testable without a live httpd.
  static bool AttachesCompressor(int status_code, const char* content_type,
                                 bool body_already_encoded);

 private:
  // Evaluate custom_options based upon global_options, directory-specific
  // options and query-param/request-header options. Stores computed options
  // in custom_options_ if needed.  Sets options_ to point to the correct
  // options to use.
  void ComputeCustomOptions();

  // The body of instaweb_handler, which gives a request it declines back the
  // filename instaweb_map_to_storage cleared.
  static apr_status_t instaweb_handler_impl(request_rec* request);

  // `body_already_encoded`: the body carries a content coding (a stored
  // compressed copy, labelled by the caller), so the compressor is not
  // attached.  Every other caller sends identity bodies and keeps the
  // default.
  static void send_out_headers_and_body(request_rec* request,
                                        const ResponseHeaders& response_headers,
                                        const GoogleString& output,
                                        bool body_already_encoded = false);

  // Determines whether the url can be handled as a mod_pagespeed or in-place
  // optimized resource, and handles it, returning true.  Success status is
  // written to the status code in the response headers.
  static bool handle_as_resource(ApacheServerContext* server_context,
                                 request_rec* request, GoogleUrl* gurl);

  // Write response headers and send out headers and output, including
  // the option for a custom Content-Type.
  static void write_handler_response(const StringPiece& output,
                                     request_rec* request,
                                     ContentType content_type,
                                     const StringPiece& cache_control);
  static void write_handler_response(const StringPiece& output,
                                     request_rec* request);

  // Returns request URL if it was a .pagespeed. rewritten resource URL.
  // Otherwise returns NULL. Since other Apache modules can change request->uri,
  // we stow the original request URL in a note. This method reads that note
  // and thus should return the URL that the browser actually requested (rather
  // than a mod_rewrite altered URL).
  static const char* get_instaweb_resource_url(
      request_rec* request, ApacheServerContext* server_context);

  // Helper function to support the LogRequestHeadersHandler.  Called
  // once for each header to write header data in a form suitable for
  // javascript inlining.  Used only for tests.
  static int log_request_headers(void* logging_data, const char* key,
                                 const char* value);

  // Answers a request for one of the module's static assets.  Returns true
  // when the request was answered (the asset itself, or the module's
  // not-found response); returns false, without answering, when the
  // server's path and the module's own reading of the request path do not
  // name the same file under the static asset prefix -- the caller then
  // returns HTTP_NOT_FOUND so the server sends its own not-found response.
  static bool instaweb_static_handler(request_rec* request,
                                      ApacheServerContext* server_context,
                                      const GoogleUrl& gurl);

  static apr_status_t instaweb_statistics_handler(
      request_rec* request, ApacheServerContext* server_context,
      ApacheRewriteDriverFactory* factory);

  // Append the query params from a request into data. This just
  // parses the query params from a request URL. For parsing the query
  // params from a POST body, use parse_body_from_post(). Return true
  // if successful, otherwise, returns false and sets ret to the
  // appropriate status.
  static bool parse_query_params(const request_rec* request, GoogleString* data,
                                 apr_status_t* ret);

  // Read the body from a POST request and append to data. Return true
  // if successful, otherwise, returns false and sets ret to the
  // appropriate status.
  static bool parse_body_from_post(const request_rec* request,
                                   GoogleString* data, apr_status_t* ret);

  // Read the raw POST body without content-type validation.
  // Used for JSON API endpoints.
  static bool read_post_body(const request_rec* request, GoogleString* data,
                             apr_status_t* ret);

  static apr_status_t instaweb_beacon_handler(
      request_rec* request, ApacheServerContext* server_context);

  static bool IsBeaconUrl(const RewriteOptions::BeaconUrl& beacons,
                          const GoogleUrl& gurl);

  request_rec* request_;
  RequestContextPtr request_context_;
  ApacheRequestContext* apache_request_context_;  // owned by request_context_.
  // Storage the daemon serve request's StringPieces borrow from.  Members
  // rather than locals because the request outlives the frame that fills it.
  GoogleString daemon_serve_url_;
  GoogleString daemon_serve_host_;
  GoogleString daemon_serve_scheme_;
  GoogleString daemon_serve_site_;

  ApacheServerContext* server_context_;
  std::unique_ptr<RequestHeaders> request_headers_;
  std::unique_ptr<ResponseHeaders> response_headers_;
  GoogleString original_url_;
  GoogleUrl stripped_gurl_;  // Any PageSpeed query params are removed.
  std::unique_ptr<ApacheConfig> custom_options_;

  // These options_ can be in one of three states:
  //   - they can point to the config's global_options
  //   - they can point to the custom_options_
  //   - after driver creation, they can point to the rewrite_driver_->options()
  // Thus this set of options is not owned by this class.
  //
  // In all three of these states, the pointer and semantics will always be
  // the same.  Only the ownership changes.
  const ApacheConfig* options_;
  RewriteDriver* rewrite_driver_;
  bool driver_owned_;
  int num_response_attributes_;
  RewriteQuery rewrite_query_;
  ApacheFetch* fetch_;

  InstawebHandler(const InstawebHandler&) = delete;
  InstawebHandler& operator=(const InstawebHandler&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_INSTAWEB_HANDLER_H_

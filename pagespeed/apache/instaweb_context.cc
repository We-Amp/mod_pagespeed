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

#include "pagespeed/apache/instaweb_context.h"

#include <memory>

#include "apr_strings.h"
#include "base/logging.h"
#include "http_config.h"
#include "http_core.h"
#include "http_protocol.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/experiment_matcher.h"
#include "net/instaweb/rewriter/public/html_vary_filter.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rule_pack_provider.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/apache/apache_server_context.h"
#include "pagespeed/apache/apache_webbotauth.h"
#include "pagespeed/apache/header_util.h"
#include "pagespeed/apache/instaweb_handler.h"
#include "pagespeed/apache/mod_instaweb.h"
#include "pagespeed/kernel/base/atomic_bool.h"
#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/query_params.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/user_agent_matcher.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/system/inplace_url_agreement.h"

namespace net_instaweb {

// Number of times to go down the request->prev chain looking for an
// absolute url.
const int kRequestChainLimit = 5;

namespace {

// Values of the notes kPagespeedInPlaceUrlAgreement and
// kPagespeedPathReadAlike.
const char kInPlaceUrlAgrees[] = "<AGREES>";
const char kInPlaceUrlDiffers[] = "<DIFFERS>";

// The value of `note` on the request this one follows, found the way
// MakeRequestUrl finds the original URL: down the prev chain of internal
// redirects, stopping at a request the module answered with a not-found
// (what follows that one is httpd serving the site's ErrorDocument, an
// unrelated URL), then down the main chain of subrequests; at most
// kRequestChainLimit steps each.  nullptr when no request there has it.
const char* NoteFromRequestChain(request_rec* request, const char* note) {
  const char* value = nullptr;
  request_rec* prev = request->prev;
  for (int i = 0;
       (value == nullptr) && (prev != nullptr) && (i < kRequestChainLimit);
       ++i, prev = prev->prev) {
    if (apr_table_get(prev->notes, kPagespeedNotFoundNote) != nullptr) {
      break;
    }
    value = apr_table_get(prev->notes, note);
  }
  request_rec* main = request->main;
  for (int i = 0;
       (value == nullptr) && (main != nullptr) && (i < kRequestChainLimit);
       ++i, main = main->main) {
    value = apr_table_get(main->notes, note);
  }
  return value;
}

// Tracks a single property-cache lookup.
class PropertyCallback : public PropertyPage {
 public:
  PropertyCallback(const StringPiece& url,
                   const StringPiece& options_signature_hash,
                   UserAgentMatcher::DeviceType device_type,
                   RewriteDriver* driver, ThreadSystem* thread_system)
      : PropertyPage(PropertyPage::kPropertyCachePage, url,
                     options_signature_hash,
                     UserAgentMatcher::DeviceTypeSuffix(device_type),
                     driver->request_context(), thread_system->NewMutex(),
                     driver->server_context()->page_property_cache()),
        driver_(driver) {}

  bool done() const { return done_.value(); }

 protected:
  void Done(bool success) override {
    driver_->set_property_page(this);
    done_.set_value(true);
  }

 private:
  RewriteDriver* driver_;
  AtomicBool done_;
  PropertyCallback(const PropertyCallback&) = delete;
  PropertyCallback& operator=(const PropertyCallback&) = delete;
};

}  // namespace

InstawebContext::InstawebContext(
    request_rec* request, RequestHeaders* request_headers,
    const ContentType& content_type, ApacheServerContext* server_context,
    const GoogleString& absolute_url, const RequestContextPtr& request_context,
    const QueryParams& pagespeed_query_params,
    const QueryParams& pagespeed_option_cookies, bool use_custom_options,
    const RewriteOptions& options)
    : content_encoding_(kNone),
      content_type_(content_type),
      server_context_(server_context),
      string_writer_(&output_),
      absolute_url_(absolute_url),
      request_headers_(request_headers),
      started_parse_(false),
      sent_headers_(false),
      populated_headers_(false) {
  if (options.running_experiment()) {
    // The experiment framework requires custom options because it has to make
    // changes based on what ExperimentSpec the user should be seeing.
    use_custom_options = true;
  }
  if (use_custom_options) {
    // TODO(jmarantz): this is a temporary hack until we sort out better
    // memory management of RewriteOptions.  This will drag on performance.
    // We need to do this because we are changing RewriteDriver to keep
    // a reference to its options throughout its lifetime to refer to the
    // domain lawyer and other options.
    RewriteOptions* custom_options = options.Clone();

    // If we're running an experiment, determine the state of this request and
    // reset the options accordingly.
    if (custom_options->running_experiment()) {
      SetExperimentStateAndCookie(request, custom_options);
    }
    server_context_->ComputeSignature(custom_options);
    rewrite_driver_ = server_context_->NewCustomRewriteDriver(custom_options,
                                                              request_context);
  } else {
    rewrite_driver_ = server_context_->NewRewriteDriver(request_context);
  }

  // Set or clear sticky option cookies as appropriate.
  rewrite_driver_->set_pagespeed_query_params(
      pagespeed_query_params.ToEscapedString());
  rewrite_driver_->set_pagespeed_option_cookies(
      pagespeed_option_cookies.ToEscapedString());
  GoogleUrl gurl(absolute_url_);
  // Temporary headers for our cookies.
  ResponseHeaders resp_headers(
      rewrite_driver_->options()->ComputeHttpOptions());
  if (rewrite_driver_->SetOrClearPageSpeedOptionCookies(gurl, &resp_headers)) {
    // TODO(matterbury): Rationalize how we add/update response headers.
    // This context has a response_headers_ member that's barely used, although
    // it is used by the related RewriteDriver; should we just add these to that
    // and rely on them being converted to Apache headers later?
    ResponseHeadersToApacheRequest(resp_headers, request);
  }

  BlockingPropertyCacheLookup();
  rewrite_driver_->EnableBlockingRewrite(request_headers);

  ComputeContentEncoding(request);
  apr_pool_cleanup_register(request->pool, this,
                            apache_cleanup<InstawebContext>,
                            apr_pool_cleanup_null);

  bucket_brigade_ =
      apr_brigade_create(request->pool, request->connection->bucket_alloc);

  if (content_encoding_ == kGzip || content_encoding_ == kDeflate) {
    // TODO(jmarantz): consider keeping a pool of these if they are expensive
    // to initialize.
    if (content_encoding_ == kGzip) {
      inflater_ = std::make_unique<GzipInflater>(GzipInflater::kGzip);
    } else {
      inflater_ = std::make_unique<GzipInflater>(GzipInflater::kDeflate);
    }
    inflater_->Init();
    inflater_->set_max_inflated_bytes(GzipInflater::kMaxInflatedHtmlBytes);
  }

  // Make the entire request headers available to filters.
  rewrite_driver_->SetRequestHeaders(*request_headers_.get());
  // After SetRequestHeaders, which would discard it.
  ApacheApplyWebBotAuthVerdict(request, server_context_->global_config(),
                               rewrite_driver_);

  response_headers_ = std::make_unique<ResponseHeaders>(
      rewrite_driver_->options()->ComputeHttpOptions());
  rewrite_driver_->set_response_headers_ptr(response_headers_.get());
  // TODO(lsong): Bypass the string buffer, write data directly to the next
  // apache bucket.
  rewrite_driver_->SetWriter(&string_writer_);
}

InstawebContext::~InstawebContext() {}

// Hands the window's pieces to the parser.
class InstawebContext::WindowSink {
 public:
  explicit WindowSink(InstawebContext* context) : context_(context) {}
  void Parse(const char* data, size_t size) {
    context_->ProcessBytes(data, static_cast<int>(size));
  }
  // Only a parse that has started, and has got past the events held back
  // until the document type is known, has anything a flush could release.
  bool CanFlush() const {
    return context_->started_parse_ &&
           context_->html_detector_.already_decided() &&
           FlushWouldRelease(*context_->rewrite_driver_);
  }
  void Flush() { context_->Flush(); }

 private:
  InstawebContext* context_;
};

void InstawebContext::Rewrite(const char* input, int size) {
  WindowSink sink(this);
  if (inflater_.get() != nullptr) {
    char buf[kStackBufferSize];
    inflater_->SetInput(input, size);
    while (inflater_->HasUnconsumedInput()) {
      int num_inflated_bytes = inflater_->InflateBytes(buf, kStackBufferSize);
      if (num_inflated_bytes < 0 && inflater_->limit_exceeded()) {
        // The rest of the response is dropped, as it is for a corrupt one.
        rewrite_driver_->message_handler()->Message(
            kWarning, "Compressed HTML inflates to more than %d bytes",
            static_cast<int>(GzipInflater::kMaxInflatedHtmlBytes));
        break;
      }
      DCHECK_LE(0, num_inflated_bytes) << "Corrupted zip inflation";
      if (num_inflated_bytes > 0) {
        flush_window_.Add(&sink, buf, num_inflated_bytes);
      }
    }
  } else {
    DCHECK_LE(0, size) << "negatively sized buffer passed from apache";
    if (size > 0) {
      flush_window_.Add(&sink, input, size);
    }
  }
}

void InstawebContext::Flush() {
  if (html_detector_.already_decided() && started_parse_) {
    // A flush while events are held back releases nothing, so it does not
    // start a new window.
    const bool releases = FlushWouldRelease(*rewrite_driver_);
    rewrite_driver_->Flush();
    if (releases) {
      flush_window_.Flushed();
    }
  }
}

bool InstawebContext::FlushWouldSendEditableHeaders() const {
  if (sent_headers_ || html_detector_.already_decided()) {
    // Headers already went out; or the body is known, so either Flush()
    // reaches the driver and its filters learn that the headers are no longer
    // writable, or it is not HTML and nothing edits the headers any more.
    return false;
  }
  const RewriteOptions* options = rewrite_driver_->options();
  StringVector vary_tokens;
  HtmlVaryFilter::HtmlVaryTokens(*options, &vary_tokens);
  if (!vary_tokens.empty()) {
    return true;
  }
  if (!options->Enabled(RewriteOptions::kRulePacks) ||
      options->rule_pack_files().empty()) {
    return false;
  }
  // Only a pack with a canonical `link_header` rule edits the headers; any
  // of the configured packs may be one.
  const RulePackProvider* provider =
      rewrite_driver_->server_context()->rule_pack_provider();
  if (provider == nullptr) return false;
  for (const GoogleString& path : options->rule_pack_files()) {
    if (provider->PackEditsLinkHeader(path)) return true;
  }
  return false;
}

void InstawebContext::Finish() {
  if (!html_detector_.already_decided()) {
    // We couldn't determine whether this is HTML or not till the very end,
    // so serve it unmodified.
    html_detector_.ReleaseBuffered(&output_);
  }

  if (started_parse_) {
    rewrite_driver_->FinishParse();
  } else {
    rewrite_driver_->Cleanup();
  }
}

void InstawebContext::PopulateHeaders(request_rec* request) {
  if (!populated_headers_) {
    ResponseHeaders err_headers(
        rewrite_driver_->options()->ComputeHttpOptions());
    ApacheRequestToResponseHeaders(*request, response_headers_.get(),
                                   &err_headers);
    // httpd sends the err_headers_out lines itself, so they are not written
    // back with response_headers_.
    StringVector policies;
    ErrHeaderValues(*request, HttpAttributes::kContentSecurityPolicy,
                    &policies);
    for (const GoogleString& policy : policies) {
      rewrite_driver_->AddServerCspHeader(policy);
    }
    // httpd sends these too: the cookies of a script are often here.
    if (RewriteDriver::HeadersMayBePrivate(
            err_headers, rewrite_driver_->request_headers())) {
      rewrite_driver_->set_page_may_be_private();
    }
    populated_headers_ = true;
  }
}

void InstawebContext::ProcessBytes(const char* input, int size) {
  CHECK_LT(0, size);

  if (!html_detector_.already_decided()) {
    if (html_detector_.ConsiderInput(StringPiece(input, size))) {
      if (html_detector_.probable_html()) {
        // Note that we use started_parse_ and not probable_html()
        // in all other spots as an error fallback.
        started_parse_ =
            rewrite_driver_->StartParseWithType(absolute_url_, content_type_);
        if (started_parse_) {
          // The Vary tokens depend on the options alone. Name them now, as
          // the proxy fetch does, rather than leaving it to the filter: a
          // flush can make the headers read-only before the filter runs.
          HtmlVaryFilter::AddVaryTokens(rewrite_driver_);
        }
      }

      // If we buffered up any bytes in previous calls, make sure to
      // release them.
      GoogleString buffer;
      html_detector_.ReleaseBuffered(&buffer);
      if (!buffer.empty()) {
        // Recurse on initial buffer of whitespace before processing
        // this call's input below.
        ProcessBytes(buffer.data(), buffer.size());
      }
    }
  }

  // Either as effect of above or initially at entry.
  if (html_detector_.already_decided()) {
    if (started_parse_) {
      rewrite_driver_->ParseText(input, size);
    } else {
      // Looks like something that's not HTML.  Send it directly to the
      // output buffer.
      output_.append(input, size);
    }
  }
}

void InstawebContext::ComputeContentEncoding(request_rec* request) {
  // Check if the content is gzipped. Steal from mod_deflate.
  const char* encoding =
      apr_table_get(request->headers_out, HttpAttributes::kContentEncoding);
  if (encoding != nullptr) {
    const char* err_enc = apr_table_get(request->err_headers_out,
                                        HttpAttributes::kContentEncoding);
    if (err_enc != nullptr) {
      // We don't properly handle stacked encodings now.
      content_encoding_ = kOther;
    }
  } else {
    encoding = apr_table_get(request->err_headers_out,
                             HttpAttributes::kContentEncoding);
  }

  if (encoding != nullptr) {
    if (StringCaseEqual(encoding, HttpAttributes::kGzip)) {
      content_encoding_ = kGzip;
    } else if (StringCaseEqual(encoding, HttpAttributes::kDeflate)) {
      content_encoding_ = kDeflate;
    } else {
      content_encoding_ = kOther;
    }
  }
}

void InstawebContext::BlockingPropertyCacheLookup() {
  PropertyCallback* property_callback = nullptr;
  PropertyCache* pcache = server_context_->page_property_cache();
  if (pcache->enabled()) {
    // From the request's headers, not from the driver: the driver is given
    // the request headers later in the constructor.
    UserAgentMatcher::DeviceType device_type =
        DeviceTypeForPropertyCacheLookup(*request_headers_, rewrite_driver_);
    GoogleString options_signature_hash =
        server_context_->GetRewriteOptionsSignatureHash(
            rewrite_driver_->options());

    property_callback =
        new PropertyCallback(absolute_url_, options_signature_hash, device_type,
                             rewrite_driver_, server_context_->thread_system());
    pcache->ReadWithCohorts(
        RewriteDriver::GetCohortList(pcache, rewrite_driver_->options(),
                                     server_context_),
        property_callback);
    rewrite_driver_->PropertyCacheSetupDone();
    DCHECK(property_callback->done());
  }
}

UserAgentMatcher::DeviceType InstawebContext::DeviceTypeForPropertyCacheLookup(
    const RequestHeaders& request_headers, RewriteDriver* driver) {
  // The request's own header, as the shared lookup the other servers use
  // reads it.  A request without one is classified from the empty string,
  // which is desktop.
  const char* user_agent = request_headers.Lookup1(HttpAttributes::kUserAgent);
  UserAgentMatcher::DeviceType device_type =
      driver->server_context()->user_agent_matcher()->GetDeviceTypeForUA(
          user_agent != nullptr ? StringPiece(user_agent) : StringPiece());
  driver->set_device_type(device_type);
  return device_type;
}

ApacheServerContext* InstawebContext::ServerContextFromServerRec(
    server_rec* server) {
  return static_cast<ApacheServerContext*> ap_get_module_config(
      server->module_config, &pagespeed_module);
}

// This function stores the request uri on the first call, and then
// uses that value for all future calls.  This should prevent the url
// from changing due to changes to the reqeust from other modules.
// In some code paths, a new request is made that throws away the old
// url.  Therefore, if we have not yet stored the url, check to see if
// there was a previous request in this chain, and use its url as the
// original.
const char* InstawebContext::MakeRequestUrl(
    const RewriteOptions& global_options, request_rec* request) {
  const char* url = apr_table_get(request->notes, kPagespeedOriginalUrl);

  if (url == nullptr) {
    // Go down the prev chain to see if there this request was a rewrite
    // from another one.  We want to store the uri the user passed in,
    // not what we re-wrote it to.  We should not iterate down this
    // chain more than once (MakeRequestUrl will already have been
    // called for request->prev, before this request is created).
    // However, max out at 5 iterations, just in case.
    //
    // The exception is a request that follows one the module answered with
    // a not-found (kPagespeedNotFoundNote): that is httpd serving the site's
    // ErrorDocument, an unrelated URL.  Taking the failed URL as its
    // original would make the module answer the error document with the same
    // not-found again, so the redirect stops here and the request's own URL
    // is used.
    //
    // Chase 'main' chain as well, clamping at kRequestChainLimit loops.
    // This will eliminate spurious 'index.html' noise we've seen from
    // slurps.  See 'make apache_debug_slurp_test' -- the attempt to
    // slurp 'www.example.com'.  The reason this is necessary is that
    // mod_dir.c's fixup_dir() calls ap_internal_fast_redirect in
    // http_request.c, which mutates the original requests's uri fields,
    // leaving little trace of the url we actually need to resolve.  Also
    // note that http_request.c:ap_internal_fast_redirect 'overlays'
    // the source r.notes onto the dest r.notes, which in this case would
    // work against us if we don't first propagate the OriginalUrl.
    //
    // Both walks are NoteFromRequestChain's, shared with the in-place
    // agreement saved beside this URL.
    url = NoteFromRequestChain(request, kPagespeedOriginalUrl);

    // ap_construct_url() only works when request->unparsed_uri is relative.
    // But sometimes (with mod_proxy/slurping) we see request->unparsed_uri
    // as an absolute URL. So we check if request->unparsed_uri is already
    // an absolute URL first. If so, use it as-is, otherwise ap_construct_url().
    if (url == nullptr) {
      if (request->unparsed_uri == nullptr) {
        LOG(DFATAL) << "build_context_for_request should verify unparsed_uri "
                       "is non-null.";
        return nullptr;
      }

      GoogleUrl gurl(request->unparsed_uri);
      if (gurl.IsAnyValid()) {
        url = apr_pstrdup(request->pool, request->unparsed_uri);
      } else {
        url = ap_construct_url(request->pool, request->unparsed_uri, request);
      }
    }

    // Fix URL based on X-Forwarded-Proto.
    // http://github.com/apache/incubator-pagespeed-mod/issues/546
    // For example, if Apache gives us the URL "http://www.example.com/"
    // and there is a header: "X-Forwarded-Proto: https", then we update
    // this base URL to "https://www.example.com/".
    if (global_options.respect_x_forwarded_proto()) {
      const char* x_forwarded_proto =
          apr_table_get(request->headers_in, HttpAttributes::kXForwardedProto);
      if (x_forwarded_proto != nullptr) {
        if (StringCaseEqual(x_forwarded_proto, "http") ||
            StringCaseEqual(x_forwarded_proto, "https")) {
          StringPiece url_sp(url);
          StringPiece::size_type colon_pos = url_sp.find(":");
          if (colon_pos != StringPiece::npos) {
            // Replace URL protocol with that specified in X-Forwarded-Proto.
            GoogleString new_url =
                StrCat(x_forwarded_proto, url_sp.substr(colon_pos));
            url = apr_pstrdup(request->pool, new_url.c_str());
          }
        } else {
          LOG(WARNING) << "Unsupported X-Forwarded-Proto: " << x_forwarded_proto
                       << " for URL " << url << " protocol not changed.";
        }
      }
    }

    // Note: apr_table_setn does not take ownership of url, it is owned by
    // the Apache pool.
    apr_table_setn(request->notes, kPagespeedOriginalUrl, url);
  }
  return url;
}

StringPiece InstawebContext::OriginFormScheme(
    const RewriteOptions& global_options, request_rec* request) {
  // The same rule MakeRequestUrl applies to the URL it builds.
  StringPiece scheme = ap_http_scheme(request);
  if (global_options.respect_x_forwarded_proto()) {
    const char* x_forwarded_proto =
        apr_table_get(request->headers_in, HttpAttributes::kXForwardedProto);
    if (x_forwarded_proto != nullptr &&
        (StringCaseEqual(x_forwarded_proto, "http") ||
         StringCaseEqual(x_forwarded_proto, "https"))) {
      scheme = x_forwarded_proto;
    }
  }
  return scheme;
}

bool InstawebContext::SaveInPlaceUrlAgreement(request_rec* request,
                                              const GoogleUrl& url,
                                              StringPiece server_scheme,
                                              StringPiece server_host,
                                              bool merge_slashes) {
  const char* verdict =
      apr_table_get(request->notes, kPagespeedInPlaceUrlAgreement);
  if (verdict == nullptr) {
    verdict = NoteFromRequestChain(request, kPagespeedInPlaceUrlAgreement);
  }
  if (verdict == nullptr) {
    // A request line may name a scheme other than the one httpd serves the
    // request under; httpd then routes it on the Host header and its own
    // scheme, so the scheme is part of the reading.  And the request line
    // must already spell the path the way the module keys it: a proxied
    // request (nocanon, or a rewrite to the raw target) reaches its origin
    // as sent.  And the Host header names the host of the module's URL
    // (InPlaceHostHeaderAgrees).
    const char* host_header =
        request->headers_in == nullptr
            ? nullptr
            : apr_table_get(request->headers_in, HttpAttributes::kHost);
    const bool agrees =
        url.IsWebValid() && (request->uri != nullptr) &&
        (request->unparsed_uri != nullptr) &&
        StringCaseEqual(url.Scheme(), server_scheme) &&
        InPlaceUrlAgrees(request->uri, server_host, url.PathSansQuery(),
                         url.Host(), merge_slashes) &&
        InPlaceRawPathIsCanonical(request->unparsed_uri, url.PathSansQuery()) &&
        (host_header == nullptr ||
         InPlaceHostHeaderAgrees(host_header, url.Host()));
    verdict = agrees ? kInPlaceUrlAgrees : kInPlaceUrlDiffers;
    if (request->uri != nullptr) {
      apr_table_set(request->notes, kPagespeedInPlaceUri, request->uri);
    }
  }
  // Computed only for a request that starts a chain, like the verdict above.
  if (NoteFromRequestChain(request, kPagespeedPathReadAlike) == nullptr &&
      request->unparsed_uri != nullptr && url.IsWebValid()) {
    apr_table_setn(
        request->notes, kPagespeedPathReadAlike,
        RequestPathReadsAlike(request->unparsed_uri, url.PathSansQuery())
            ? kInPlaceUrlAgrees
            : kInPlaceUrlDiffers);
  }
  // Both values are string literals, so the table need not copy them.
  apr_table_setn(request->notes, kPagespeedInPlaceUrlAgreement, verdict);
  return strcmp(verdict, kInPlaceUrlAgrees) == 0;
}

bool InstawebContext::InPlaceUrlAgreed(request_rec* request) {
  const char* verdict =
      apr_table_get(request->notes, kPagespeedInPlaceUrlAgreement);
  if (verdict == nullptr) {
    verdict = NoteFromRequestChain(request, kPagespeedInPlaceUrlAgreement);
  }
  return (verdict != nullptr) && (strcmp(verdict, kInPlaceUrlAgrees) == 0);
}

bool InstawebContext::PathReadAlike(request_rec* request) {
  const char* verdict = NoteFromRequestChain(request, kPagespeedPathReadAlike);
  if (verdict == nullptr) {
    verdict = apr_table_get(request->notes, kPagespeedPathReadAlike);
  }
  return (verdict != nullptr) && (strcmp(verdict, kInPlaceUrlAgrees) == 0);
}

bool InstawebContext::ClientUrlAgreed(request_rec* request) {
  const char* verdict =
      (request->prev == nullptr && request->main == nullptr)
          ? apr_table_get(request->notes, kPagespeedInPlaceUrlAgreement)
          : NoteFromRequestChain(request, kPagespeedInPlaceUrlAgreement);
  return (verdict != nullptr) && (strcmp(verdict, kInPlaceUrlAgrees) == 0);
}

namespace {

// The method of the request line the client sent: the_request, which every
// internal redirect carries over unchanged (a subrequest has none, which
// reads as the empty method: not GET, and unsafe).
const char* RequestLineMethod(request_rec* request) {
  const char* line = request->the_request;
  if (line == nullptr) return "";
  const char* end = line;
  while (*end != '\0' && *end != ' ' && *end != '\t') ++end;
  return apr_pstrmemdup(request->pool, line, end - line);
}

}  // namespace

namespace {

// Whether `request` still runs the handler saved at fixups.  When none was
// set, httpd runs the handler with the response's media type (or its
// default handler) filled in for the duration of the handler phase; that is
// the same handler.
bool InPlaceHandlerKept(const char* saved, const request_rec* request) {
  const StringPiece now(request->handler == nullptr ? "" : request->handler);
  if (*saved != '\0') return now == saved;
  if (now.empty() || now == "default-handler") return true;
  if (request->content_type == nullptr) return false;
  StringPiece type(request->content_type);
  type = type.substr(0, type.find(';'));
  TrimWhitespace(&type);
  return now == type;
}

}  // namespace

void InstawebContext::SaveInPlaceTarget(request_rec* request) {
  apr_table_set(request->notes, kPagespeedInPlaceFilename,
                request->filename == nullptr ? "" : request->filename);
  apr_table_set(request->notes, kPagespeedInPlaceHandler,
                request->handler == nullptr ? "" : request->handler);
}

bool InstawebContext::InPlaceTargetKept(const request_rec* request) {
  if (request->prev != nullptr || request->main != nullptr ||
      request->uri == nullptr) {
    return false;
  }
  const char* saved = apr_table_get(request->notes, kPagespeedInPlaceUri);
  if (saved == nullptr || strcmp(saved, request->uri) != 0) {
    return false;
  }
  // A fixup that moved the request to another file or handler: a
  // per-directory rewrite, a [P] rule proxying it to another server, an
  // alias in an <If>.  A request whose mapping was never saved is refused
  // too.
  const char* filename =
      apr_table_get(request->notes, kPagespeedInPlaceFilename);
  const char* handler = apr_table_get(request->notes, kPagespeedInPlaceHandler);
  if (filename == nullptr || handler == nullptr ||
      strcmp(filename, request->filename == nullptr ? "" : request->filename) !=
          0 ||
      !InPlaceHandlerKept(handler, request)) {
    return false;
  }
  // A per-directory rule leaves the request to mod_rewrite's own handler,
  // which redirects it internally after this module's handler has run.
  if ((request->filename != nullptr &&
       strncmp(request->filename, "redirect:", 9) == 0) ||
      (request->handler != nullptr &&
       strcmp(request->handler, "redirect-handler") == 0)) {
    return false;
  }
  // mod_rewrite notes how its server-context rules ended; "0" is no rule
  // applied.  A rewrite to a local file keeps request->uri and changes only
  // the file served, so the note is the one trace of it.
  const char* rewritten =
      apr_table_get(request->notes, "mod_rewrite_rewritten");
  return rewritten == nullptr || strcmp(rewritten, "0") == 0;
}

bool InstawebContext::InPlaceRecordQueryAgrees(const request_rec* request,
                                               const GoogleUrl& record_url) {
  return InPlaceQueryAgrees(request->args == nullptr ? "" : request->args,
                            record_url);
}

bool InstawebContext::ClaimHtmlFilterDecision(request_rec* request) {
  if (apr_table_get(request->notes, kPagespeedHtmlFilterDecided) != nullptr) {
    return false;
  }
  apr_table_setn(request->notes, kPagespeedHtmlFilterDecided, "1");
  return true;
}

bool InstawebContext::IsErrorPass(const request_rec* request) {
  // ap_die sets the error status on the request that failed before it
  // redirects to a local ErrorDocument, and the redirected request starts
  // with that status.  A subrequest starts at HTTP_OK again, so the requests
  // it is part of are read too.
  for (const request_rec* r = request; r != nullptr; r = r->main) {
    for (const request_rec* p = r; p != nullptr; p = p->prev) {
      if (p->status != HTTP_OK) return true;
    }
  }
  return false;
}

void InstawebContext::SaveClientMethod(request_rec* request) {
  if (apr_table_get(request->notes, kPagespeedClientMethod) != nullptr) return;
  const char* method = NoteFromRequestChain(request, kPagespeedClientMethod);
  if (method == nullptr) {
    // A request that starts a chain: its method is the client's, read
    // before any later stage could rewrite it.  A request that follows
    // another one whose note cannot be found (the chain walk stops at an
    // ErrorDocument after a not-found, or the first request's translate_name
    // hook did not run) may carry a method httpd rewrote: the request line's
    // is the client's.
    method = (request->prev != nullptr || request->main != nullptr)
                 ? RequestLineMethod(request)
                 : (request->method == nullptr ? "" : request->method);
  }
  apr_table_set(request->notes, kPagespeedClientMethod, method);
}

const char* InstawebContext::ClientMethod(request_rec* request) {
  const char* method = apr_table_get(request->notes, kPagespeedClientMethod);
  if (method == nullptr) {
    method = NoteFromRequestChain(request, kPagespeedClientMethod);
  }
  if (method != nullptr) return method;
  return RequestLineMethod(request);
}

void InstawebContext::SetExperimentStateAndCookie(request_rec* request,
                                                  RewriteOptions* options) {
  // If we didn't get a valid (i.e. currently-running experiment) value from
  // the cookie, determine which experiment this request should end up in
  // and set the cookie accordingly.
  bool need_cookie =
      server_context_->experiment_matcher()->ClassifyIntoExperiment(
          *request_headers_, *server_context_->user_agent_matcher(), options);
  if (need_cookie) {
    ResponseHeaders resp_headers(options->ComputeHttpOptions());
    const char* url = apr_table_get(request->notes, kPagespeedOriginalUrl);
    int experiment_value = options->experiment_id();
    server_context_->experiment_matcher()->StoreExperimentData(
        experiment_value, url,
        (server_context_->timer()->NowMs() +
         options->experiment_cookie_duration_ms()),
        &resp_headers);
    ResponseHeadersToApacheRequest(resp_headers, request);
  }
}

}  // namespace net_instaweb

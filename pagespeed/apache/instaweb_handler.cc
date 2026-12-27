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

#include "pagespeed/apache/instaweb_handler.h"

#include <cstddef>
#include <memory>

#include "apr_strings.h"  // for apr_pstrdup  // NOLINT
#include "base/logging.h"
#include "http_config.h"
#include "http_core.h"
#include "http_protocol.h"
#include "http_request.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/cache_url_async_fetcher.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/option_context.h"
#include "net/instaweb/rewriter/public/resource_fetch.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/apache/apache_admin_local_request.h"
#include "pagespeed/apache/apache_child_exit.h"
#include "pagespeed/apache/apache_config.h"
#include "pagespeed/apache/apache_daemon_html.h"
#include "pagespeed/apache/apache_fetch.h"
#include "pagespeed/apache/apache_logging_includes.h"
#include "pagespeed/apache/apache_message_handler.h"
#include "pagespeed/apache/apache_request_context.h"
#include "pagespeed/apache/apache_rewrite_driver_factory.h"
#include "pagespeed/apache/apache_server_context.h"
#include "pagespeed/apache/apache_static_asset_path.h"
#include "pagespeed/apache/apache_webbotauth.h"
#include "pagespeed/apache/apache_writer.h"
#include "pagespeed/apache/apr_timer.h"
#include "pagespeed/apache/header_util.h"
#include "pagespeed/apache/in_place_not_modified_vary_fetch.h"
#include "pagespeed/apache/in_place_record_brigade.h"
#include "pagespeed/apache/instaweb_context.h"
#include "pagespeed/apache/mod_instaweb.h"
#include "pagespeed/apache/simple_buffered_apache_fetch.h"
#include "pagespeed/apache/streaming_pagespeed_resource_fetch.h"
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/automatic/proxy_interface.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/escaping.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/system/admin_site.h"
#include "pagespeed/system/daemon_ipro_recorder.h"
#include "pagespeed/system/daemon_record_arm.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "pagespeed/system/in_place_resource_recorder.h"
#include "pagespeed/system/ipro_record_gate.h"
#include "pagespeed/system/ipro_recorder.h"
#include "pagespeed/system/operator_policy.h"
#include "pagespeed/system/serve_host_names.h"
#include "pagespeed/system/site_cache_fragment.h"
#include "pagespeed/system/webbotauth_service.h"
#include "util_filter.h"

namespace net_instaweb {

namespace {

const char kAdminHandler[] = "pagespeed_admin";
const char kGlobalAdminHandler[] = "pagespeed_global_admin";
const char kStatisticsHandler[] = "mod_pagespeed_statistics";
const char kConsoleHandler[] = "pagespeed_console";
const char kGlobalStatisticsHandler[] = "mod_pagespeed_global_statistics";
const char kMessageHandler[] = "mod_pagespeed_message";

// The URL leaves save_url_in_note claims for the admin handlers.
bool IsAdminHandlerLeaf(StringPiece leaf) {
  return leaf == kStatisticsHandler || leaf == kConsoleHandler ||
         leaf == kGlobalStatisticsHandler || leaf == kMessageHandler ||
         leaf == kAdminHandler;
}

// Whether a request with this handler is left to httpd's core handler (no
// handler set, or an explicit default-handler) or names one of the admin
// handlers, which answer only when access is allowed.
bool IsDefaultOrAdminHandler(const char* handler) {
  if (handler == nullptr || AP_IS_DEFAULT_HANDLER_NAME(handler)) return true;
  const StringPiece name(handler);
  return name == "default-handler" || name == kGlobalAdminHandler ||
         IsAdminHandlerLeaf(name);
}

// Returns the textual client IP for `request`. Reads Apache 2.4's
// useragent_ip (mod_remoteip-aware). 1.1 targets Apache 2.4 only; the
// vendored httpd24 tree provides this field. Empty string if unavailable.
const char* ClientIpForAdminWarning(request_rec* request) {
  const char* ip = request->useragent_ip;
  return ip != nullptr ? ip : "";
}
const char kLogRequestHeadersHandler[] = "mod_pagespeed_log_request_headers";
const char kGenerateResponseWithOptionsHandler[] =
    "mod_pagespeed_response_options_handler";
const char kResourceUrlNote[] = "mod_pagespeed_resource";
const char kResourceUrlNo[] = "<NO>";
const char kResourceUrlYes[] = "<YES>";

// Set the maximum size we allow for processing a POST body. The limit of 128k
// is based on a best guess for the maximum size of beacons required for
// critical CSS.
// TODO(jud): Factor this out, potentially into an option, and pass the value to
// any filters using beacons with POST requests (CriticalImagesBeaconFilter for
// instance).
const size_t kMaxPostSizeBytes = 131072;

// Request note left when a .pagespeed. resource fetch was refused with 403
// (e.g. its URL signature does not verify) and nothing was written to the
// client: the handler then returns HTTP_FORBIDDEN.
const char kPagespeedForbiddenNote[] = "mod_pagespeed_forbidden";

// Request note holding the filename instaweb_map_to_storage cleared.
const char kPagespeedClearedFilenameNote[] = "mod_pagespeed_cleared_filename";

// instaweb_map_to_storage takes a request the module may answer off the
// filesystem: it clears request->filename and keeps core_map_to_storage from
// mapping it.  A request the module's handler then declines goes on to the
// handlers of other modules with its filename.  Its last path segment was
// never looked up on disk, so it is passed on as naming no file.
void RestoreClearedFilename(request_rec* request) {
  if (request->filename != nullptr) return;
  const char* filename =
      apr_table_get(request->notes, kPagespeedClearedFilenameNote);
  if (filename == nullptr) return;
  request->filename = apr_pstrdup(request->pool, filename);
  request->finfo.filetype = APR_NOFILE;
}

}  // namespace

// Declared extern in instaweb_handler.h; defined outside the anonymous
// namespace so it has external linkage.
const char kPagespeedNotFoundNote[] = "mod_pagespeed_not_found";

InstawebHandler::InstawebHandler(request_rec* request)
    : request_(request),
      server_context_(
          InstawebContext::ServerContextFromServerRec(request->server)),
      rewrite_driver_(nullptr),
      driver_owned_(true),
      num_response_attributes_(0),
      fetch_(nullptr) {
  apache_request_context_ = server_context_->NewApacheRequestContext(request);
  request_context_.reset(apache_request_context_);

  // Global options
  options_ = server_context_->global_config();

  request_headers_ = std::make_unique<RequestHeaders>();
  ApacheRequestToRequestHeaders(*request, request_headers_.get());

  original_url_ = InstawebContext::MakeRequestUrl(*options_, request);
  apache_request_context_->set_url(original_url_);

  // Note: request_context_ must be initialized before ComputeCustomOptions().
  ComputeCustomOptions();
  request_context_->set_options(options_->ComputeHttpOptions());
}

InstawebHandler::~InstawebHandler() {
  // If fetch_ is null we either never tried to fetch anything or it took
  // ownership of itself after timing out.
  if (fetch_ != nullptr) {
    WaitForFetch();
    delete fetch_;
  }
  if (driver_owned_ && rewrite_driver_ != nullptr) {
    rewrite_driver_->Cleanup();
    rewrite_driver_ = nullptr;
  }
}

void InstawebHandler::WaitForFetch() {
  if (fetch_ == nullptr) {
    return;  // Nothing to wait for.
  }
  fetch_->Wait();
}

void InstawebHandler::DisownDriver() {
  DCHECK(rewrite_driver_ != nullptr);
  driver_owned_ = false;
}

// Makes a driver from the request_context and options.  Note that
// this can only be called once, as it potentially mutates the options
// as it transfers ownership of custom_options.
RewriteDriver* InstawebHandler::MakeDriver() {
  CHECK(fetch_ == nullptr) << "Call MakeDriver before MakeFetch";
  DCHECK(rewrite_driver_ == nullptr)
      << "We can only call MakeDriver once per InstawebHandler:"
      << original_url_;

  rewrite_driver_ =
      ResourceFetch::GetDriver(stripped_gurl_, custom_options_.release(),
                               server_context_, request_context_);

  // If there were custom options, the ownership of the memory has
  // now been transferred to the driver, but options_ still points
  // to the same object, so it can still be used as long as the
  // driver is alive.  However, for Karma, and in case some other
  // option-merging is added to the driver someday, let's use the
  // pointer from the driver now.
  options_ = ApacheConfig::DynamicCast(rewrite_driver_->options());
  return rewrite_driver_;
}

ApacheFetch* InstawebHandler::MakeFetch(const GoogleString& url, bool buffered,
                                        StringPiece debug_info) {
  DCHECK(fetch_ == nullptr);
  // ApacheFetch takes ownership of request_headers.
  RequestHeaders* request_headers = new RequestHeaders();
  ApacheRequestToRequestHeaders(*request_, request_headers);
  ApacheWriter* writer =
      new ApacheWriter(request_, server_context_->thread_system());
  if (rewrite_driver_ == nullptr) {
    MakeDriver();
  }
  fetch_ = new ApacheFetch(url, debug_info, rewrite_driver_, writer,
                           request_headers, request_context_, options_,
                           server_context_->message_handler());
  fetch_->set_buffered(buffered || options_->force_buffering());
  // The fetch set the driver's request headers, which would discard it.
  ApacheApplyWebBotAuthVerdict(request_, server_context_->global_config(),
                               rewrite_driver_);
  return fetch_;
}

/* static */
bool InstawebHandler::AttachesCompressor(int status_code,
                                         const char* content_type,
                                         bool body_already_encoded) {
  return !body_already_encoded && status_code == HttpStatus::kOK &&
         StreamingPagespeedResourceFetch::IsCompressibleContentType(
             content_type);
}

/* static */
void InstawebHandler::send_out_headers_and_body(
    request_rec* request, const ResponseHeaders& response_headers,
    const GoogleString& output, bool body_already_encoded) {
  // We always disable downstream header filters when sending out
  // pagespeed resources, since we've captured them in the origin fetch.
  ResponseHeadersToApacheRequest(response_headers, request);
  request->status = response_headers.status_code();
  DisableDownstreamHeaderFilters(request);
  if (AttachesCompressor(response_headers.status_code(), request->content_type,
                         body_already_encoded)) {
    // Make sure compression is enabled for this response.  Never for a body
    // that already carries a content coding: the stored compressed copy is
    // sent as it is.  (A compressor the site configuration adds by type
    // also leaves it alone: mod_deflate and mod_brotli skip a response whose
    // headers already name a coding.)
    ap_add_output_filter("DEFLATE", nullptr, request, request->connection);
  }

  // Recompute the content-length, because the content may have changed.
  ap_set_content_length(request, output.size());
  // Send the body
  ap_rwrite(output.c_str(), output.size(), request);
}

// Evaluate custom_options based upon global_options, directory-specific
// options and query-param/request-header options. Stores computed options
// in custom_options_ if needed.  Sets options_ to point to the correct
// options to use.
void InstawebHandler::ComputeCustomOptions() {
  // Set directory specific options.  These will be the options for the
  // directory the resource is in, which under some configurations will be
  // different from the options for the directory that the referencing html is
  // in.  This can lead to us using different options here when regenerating
  // the resource than would be used if the resource were generated as part of
  // a rewrite kicked off by a request for the referencing html file.  This is
  // hard to fix, so instead we're documenting that you must make sure the
  // configuration for your resources matches the configuration for your html
  // files.
  {
    // In subscope so directory_options can't be used later by mistake since
    // it should only be used for computing the custom options.
    ApacheConfig* directory_options =
        static_cast<ApacheConfig*> ap_get_module_config(
            request_->per_dir_config, &pagespeed_module);
    if ((directory_options != nullptr) && directory_options->modified()) {
      custom_options_.reset(
          server_context_->apache_factory()->NewRewriteOptions());
      custom_options_->Merge(*options_);
      directory_options->Freeze();
      custom_options_->Merge(*directory_options);
    }
  }

  // TODO(sligocki): Move inside PSOL.
  // Merge in query-param or header-based options.
  // Note: We do not generally get response headers in the resource flow,
  // so NULL is passed in instead.
  stripped_gurl_.Reset(original_url_);

  // Note: options is not actually the final options for this request, but the
  // final options depend upon the ResponseHeaders, so these are the best we
  // have. As long as we don't allow changing implicit cache TTL in
  // ResponseHeaders, this should be fine.
  const RewriteOptions* directory_aware_options =
      (custom_options_.get() != nullptr) ? custom_options_.get() : options_;
  response_headers_ = std::make_unique<ResponseHeaders>(
      directory_aware_options->ComputeHttpOptions());

  // Copy headers_out and err_headers_out into response_headers.
  // Note that err_headers_out will come after the headers_out in the list of
  // headers. Because of this, err_headers_out will effectively override
  // headers_out when we call GetQueryOptions as it applies the header options
  // in order.
  ApacheRequestToResponseHeaders(*request_, response_headers_.get(),
                                 response_headers_.get());
  num_response_attributes_ = response_headers_->NumAttributes();

  // Get the remote configuration options before GetQueryOptions, as the query
  // options should override the remote config.
  if (!directory_aware_options->remote_configuration_url().empty()) {
    std::unique_ptr<RewriteOptions> remote_options(
        directory_aware_options->Clone());

    server_context_->GetRemoteOptions(remote_options.get(), false);
    if (custom_options_.get() == nullptr) {
      custom_options_.reset(
          server_context_->apache_factory()->NewRewriteOptions());
      custom_options_->Merge(*options_);
    }
    custom_options_->Merge(*remote_options);
  }

  // An .htaccess file may tighten the per-request work bounds of its
  // directory but not loosen them beyond the virtual host's.
  if (custom_options_.get() != nullptr &&
      ApacheConfig::DynamicCast(custom_options_.get())->set_from_htaccess()) {
    custom_options_->LimitWorkBoundsTo(*options_);
  }

  if (!server_context_->GetQueryOptions(
          request_context(), directory_aware_options, &stripped_gurl_,
          request_headers_.get(), response_headers_.get(), &rewrite_query_)) {
    server_context_->message_handler()->Message(
        kWarning,
        "Invalid PageSpeed query params or headers for "
        "request %s. Serving with default options.",
        stripped_gurl_.spec_c_str());
  }
  const RewriteOptions* query_options = rewrite_query_.options();
  if (query_options != nullptr) {
    if (custom_options_.get() == nullptr) {
      custom_options_.reset(
          server_context_->apache_factory()->NewRewriteOptions());
      custom_options_->Merge(*options_);
    }
    custom_options_->MergeRequestOptions(*query_options);
    // Don't run any experiments if we're handling a customized request, unless
    // EnrollExperiment is on.
    if (!custom_options_->enroll_experiment()) {
      custom_options_->LeaveRunningExperiment();
    }
  }

  // The request's server record may share its server context with other
  // records; its cache keyspace is its own.  A CacheFragment set for the
  // request's directory, or by remote configuration, still wins.
  const GoogleString* site_fragment =
      server_context_->apache_factory()->site_cache_fragment(request_->server);
  if (site_fragment != nullptr) {
    const RewriteOptions* effective =
        (custom_options_.get() != nullptr) ? custom_options_.get() : options_;
    if (effective->cache_fragment() ==
            server_context_->global_config()->cache_fragment() &&
        effective->cache_fragment() != *site_fragment) {
      if (custom_options_.get() == nullptr) {
        custom_options_.reset(
            server_context_->apache_factory()->NewRewriteOptions());
        custom_options_->Merge(*options_);
      }
      custom_options_->set_cache_fragment(*site_fragment);
    }
  }

  if (custom_options_.get() != nullptr) {
    options_ = custom_options_.get();
  }
}

void InstawebHandler::RemoveStrippedResponseHeadersFromApacheRequest() {
  // Write back the modified response headers if any have been stripped by
  // GetQueryOptions (which indicates that options were found).
  // Note: GetQueryOptions should not add or mutate headers, only remove
  // them.
  DCHECK(response_headers_->NumAttributes() <= num_response_attributes_);
  if (response_headers_->NumAttributes() < num_response_attributes_) {
    // Something was stripped, but we don't know if it came from
    // headers_out or err_headers_out.  We need to treat them separately.
    if (apr_is_empty_table(request_->err_headers_out)) {
      // We know that response_headers were all from request->headers_out
      apr_table_clear(request_->headers_out);
      ResponseHeadersToApacheRequest(*response_headers_, request_);
    } else if (apr_is_empty_table(request_->headers_out)) {
      // We know that response_headers were all from err_headers_out
      apr_table_clear(request_->err_headers_out);
      ErrorHeadersToApacheRequest(*response_headers_, request_);
    } else {
      // We don't know which table changed, so scan them individually and
      // write them both back. This should be a rare case and could be
      // optimized a bit if we find that we're spending time here.
      ResponseHeaders tmp_err_resp_headers(options_->ComputeHttpOptions());
      ResponseHeaders tmp_resp_headers(options_->ComputeHttpOptions());
      ThreadSystem* thread_system = server_context_->thread_system();
      std::unique_ptr<ApacheConfig> unused_opts1 =
          std::make_unique<ApacheConfig>("unused_options1", thread_system);
      std::unique_ptr<ApacheConfig> unused_opts2 =
          std::make_unique<ApacheConfig>("unused_options2", thread_system);

      ApacheRequestToResponseHeaders(*request_, &tmp_resp_headers,
                                     &tmp_err_resp_headers);

      // Use ScanHeader's parsing logic to find and strip the PageSpeed
      // options from the headers. Use NULL for device_properties as no
      // device property information is needed for the stripping.
      RequestContextPtr null_request_context;
      RewriteQuery::ScanHeader(
          RewriteQuery::kAllOptions, "" /* request option override */,
          null_request_context, &tmp_err_resp_headers,
          nullptr /* device_properties */, unused_opts1.get(),
          server_context_->message_handler());
      RewriteQuery::ScanHeader(
          RewriteQuery::kAllOptions, "" /* request option override */,
          null_request_context, &tmp_resp_headers,
          nullptr /* device_properties */, unused_opts2.get(),
          server_context_->message_handler());

      // Write the stripped headers back to the Apache record.
      apr_table_clear(request_->err_headers_out);
      apr_table_clear(request_->headers_out);
      ResponseHeadersToApacheRequest(tmp_resp_headers, request_);
      ErrorHeadersToApacheRequest(tmp_err_resp_headers, request_);
      // Note that the ordering here matches the comment above the
      // call to ApacheRequestToResponseHeaders in
      // ComputeCustomOptions.
    }
  }
}

// Handle url as .pagespeed. rewritten resource.  The response is streamed
// to the client as it is produced, through an unbuffered ApacheFetch, the
// same mechanism the in-place (IPRO) path uses: the fetch callbacks all
// run on this request thread while WaitForFetch() pumps the driver's
// scheduler sequence, and each Write() goes straight to ap_rwrite.
void InstawebHandler::HandleAsPagespeedResource() {
  RewriteDriver* driver = MakeDriver();
  MakeFetch(false /* not buffered */, "ps-resource");
  // The old buffered path never sent X-Content-Type-Options on resources;
  // whatever nosniff the response should carry is already present in its
  // headers (e.g. via FixFetchFallbackHeaders).  is_proxy solely controls
  // whether ApacheFetch adds its own nosniff header, so use it to keep the
  // wire behavior unchanged.
  fetch_->set_is_proxy(true);
  // On failure we answer the request ourselves below, exactly like the old
  // buffered path did; ApacheFetch must not emit the failed fetch's
  // headers or body.
  fetch_->set_handle_error(false);
  DisownDriver();

  StreamingPagespeedResourceFetch streaming_fetch(request_, fetch_);
  ResourceFetch::StartWithDriver(stripped_gurl_,
                                 ResourceFetch::kDontAutoCleanupDriver,
                                 server_context_, driver, &streaming_fetch);
  // Unlike the old ResourceFetch::BlockingFetch flow, there is no
  // wall-clock ceiling here: like the IPRO path, WaitForFetch() pumps the
  // driver's scheduler sequence until the fetch reports Done.  Every
  // segment of that wait is individually bounded:
  //  - HTTP cache lookups: Cyclone and the shm/LRU L1 answer synchronously
  //    (CycloneCache::Get); external caches sit behind AsyncCache, which
  //    reports kNotFound immediately when unhealthy and cancels queued
  //    lookups under load-shedding, with memcached/redis I/O timeouts
  //    underneath (SystemCaches::ConstructExternalCacheInterfaces*).
  //  - Reconstruction: origin fetches are bounded by the fetcher timeout
  //    (CurlUrlAsyncFetcher), and the rewrite is bounded by the fetch
  //    deadline alarm (RewriteContext::FetchContext::SetupDeadlineAlarm)
  //    where an input fallback exists, or by low-priority-worker
  //    load-shedding cancellation otherwise.
  //  - Cross-thread deliveries are queued to the scheduler sequence, whose
  //    Add() signals the scheduler so Wait() wakes immediately.
  // Wait() logs "Waiting for completion" if this ever runs long.
  WaitForFetch();

  if (!fetch_->status_ok()) {
    if (!fetch_->response_committed() &&
        fetch_->response_headers()->status_code() == HttpStatus::kForbidden) {
      // The resource fetch refused the request (e.g. an invalid URL
      // signature): let the handler return HTTP_FORBIDDEN.
      apr_table_set(request_->notes, kPagespeedForbiddenNote, "1");
    } else if (!fetch_->response_committed()) {
      // Nothing was sent to the client: with handle_error disabled,
      // ApacheFetch suppresses all output for error responses.  Count the
      // 404 (resource_404_count), log it at info, and let the handler return
      // HTTP_NOT_FOUND, so the site's ErrorDocument applies.
      server_context_->ReportResourceNotFound(original_url_, request_);
      apr_table_set(request_->notes, kPagespeedNotFoundNote, "1");
    } else {
      // Headers (and possibly an error body) already reached the client --
      // e.g. ApacheFetch's missing-Content-Type 403 -- so emitting a second
      // response is not possible; just log.
      server_context_->message_handler()->Message(
          kInfo, "Resource fetch for %s failed after response was committed.",
          original_url_.c_str());
    }
  }
  driver->Cleanup();
}

static apr_status_t DeleteInPlaceRecorder(void* object) {
  if (ApacheChildEndsInRequest()) return APR_SUCCESS;
  IproRecorder* recorded = static_cast<IproRecorder*>(object);
  delete recorded;
  return APR_SUCCESS;
}

// Attaches `recorder` to the response so the in-place output filters drive
// its lifecycle.  Takes ownership through the request pool.
//
// `rewrite_caching_headers` decides whether the middle filter is attached at
// all, and it is a SUBSTRATE decision rather than a configuration one.  That
// filter shortens the response's downstream lifetime with an `s-maxage` --
// ten seconds by default -- and the reason it exists is that the classic
// path is about to start serving an unoptimized response from its own cache
// and wants downstream caches to come back soon for the optimized one.  On a
// substrate where this module serves nothing back, that trade has no upside
// and a real cost: it would collapse every eligible response's downstream
// freshness while giving nothing in return, which is not a recording change,
// it is a serving change.
void InstawebHandler::AttachInPlaceRecorder(IproRecorder* recorder,
                                            bool rewrite_caching_headers) {
  // See mod_instaweb.cc:mod_pagespeed_register_hooks for why the classic path
  // needs all three filters.
  //
  // The filters share one struct in the request pool that holds the recorder,
  // not the recorder itself: instaweb_in_place_check_headers_filter deletes
  // the recorder at EOS and sets it to null there, and the filters ahead of it
  // can still be called after that.
  InPlaceRecording* recording = static_cast<InPlaceRecording*>(
      apr_pcalloc(request_->pool, sizeof(*recording)));
  recording->recorder = recorder;
  ap_add_output_filter(kModPagespeedInPlaceOriginCachingName, recording,
                       request_, request_->connection);
  ap_add_output_filter(kModPagespeedInPlaceFilterName, recording, request_,
                       request_->connection);
  if (rewrite_caching_headers) {
    ap_add_output_filter(kModPagespeedInPlaceFixHeadersName, recording,
                         request_, request_->connection);
  }
  ap_add_output_filter(kModPagespeedInPlaceCheckHeadersName, recording,
                       request_, request_->connection);
  // Add a contingency cleanup path in case some module munches
  // (or doesn't produce at all) an EOS bucket. If everything
  // goes well, we will just remove it befoe cleaning up ourselves.
  apr_pool_cleanup_register(request_->pool, recorder, DeleteInPlaceRecorder,
                            apr_pool_cleanup_null);
}

// Reads one request header straight off the Apache request.
//
// Deliberately not request_headers_, which has been stripped of headers that
// must not travel on a resource fetch -- and which is therefore the wrong
// place to ask what the CLIENT sent.  apr_table_get is case insensitive.
StringPiece InstawebHandler::RequestHeader(const char* name) const {
  const char* value = apr_table_get(request_->headers_in, name);
  return value == nullptr ? StringPiece() : StringPiece(value);
}

// Gathers everything the daemon-side recorder needs about the REQUEST.
//
// Done here, before the response starts, because the recorder outlives this
// handler: it is driven by output filters that run after handle_as_resource
// has returned, by which point the resolved options this reads may be gone.
// The four request fields the peer's classifier derives a capability mask
// from, read off the Apache request.
//
// ONE EXTRACTION POINT FOR BOTH ARMS, and that is the point of the function
// rather than a tidy-up.  The mask a request SELECTS with has to be the mask
// a recording of that same request would NOTIFY at; two independent readings
// of one client's headers would let the two arms disagree about what the
// client can decode, and the disagreement would be invisible -- each arm
// would look correct on its own. There is no assertion that could pin that
// from outside, so the shared reader is the pin.
void InstawebHandler::CapabilityHeaders(StringPiece* accept,
                                        StringPiece* user_agent,
                                        StringPiece* save_data,
                                        StringPiece* accept_encoding,
                                        StringPiece* sec_ch_dpr) const {
  *accept = RequestHeader(HttpAttributes::kAccept);
  *user_agent = RequestHeader(HttpAttributes::kUserAgent);
  *save_data = RequestHeader("Save-Data");
  *accept_encoding = RequestHeader(HttpAttributes::kAcceptEncoding);
  *sec_ch_dpr = RequestHeader("Sec-CH-DPR");
}

void InstawebHandler::BuildDaemonRecordRequest(
    const RequestHeaders::Properties& request_properties,
    DaemonRecordRequest* request) {
  request->request_properties = request_properties;
  request->has_origin =
      apr_table_get(request_->headers_in, HttpAttributes::kOrigin) != nullptr;
  stripped_gurl_.PathAndLeaf().CopyToString(&request->url);
  stripped_gurl_.HostAndPort().CopyToString(&request->hostname);
  stripped_gurl_.Scheme().CopyToString(&request->scheme);
  request->site = DaemonSiteId();
  // When the request entered httpd: the stored original's age counts from
  // here, as the HTML cache's does.
  request->request_start_ms = apr_time_as_msec(request_->request_time);

  StringPiece accept, user_agent, save_data, accept_encoding, sec_ch_dpr;
  CapabilityHeaders(&accept, &user_agent, &save_data, &accept_encoding,
                    &sec_ch_dpr);
  accept.CopyToString(&request->accept);
  user_agent.CopyToString(&request->user_agent);
  save_data.CopyToString(&request->save_data);
  accept_encoding.CopyToString(&request->accept_encoding);
  sec_ch_dpr.CopyToString(&request->sec_ch_dpr);

  request->ignore_origin_no_transform =
      options_ != nullptr && !options_->disable_rewrite_on_no_transform();
  // The resolved configuration for THIS request, stated as a value.
  //
  // Both halves or neither: a payload with no signature has no name.  A
  // refusal here is not an error and is not logged per request -- it means
  // this request's configuration could not be named, and the record arm
  // responds by keeping the original and asking for nothing, which is the
  // gate's kNoOptionContext outcome.
  if (options_ != nullptr &&
      OptionContext::Compute(*options_, &request->option_context,
                             &request->option_signature) !=
          OptionContextStatus::kOk) {
    request->option_context.clear();
    request->option_signature.clear();
  }
}

// Gathers everything the daemon-side serve arm needs about the REQUEST.
//
// The five capability fields come from CapabilityHeaders, which is also what
// the record side uses -- the same five values, from one reader, for the
// reason stated there.
void InstawebHandler::BuildDaemonServeRequest(DaemonServeRequest* request) {
  stripped_gurl_.PathAndLeaf().CopyToString(&daemon_serve_url_);
  stripped_gurl_.HostAndPort().CopyToString(&daemon_serve_host_);
  stripped_gurl_.Scheme().CopyToString(&daemon_serve_scheme_);
  daemon_serve_site_ = DaemonSiteId();
  request->url = daemon_serve_url_;
  request->hostname = daemon_serve_host_;
  request->scheme = daemon_serve_scheme_;
  request->site = daemon_serve_site_;

  CapabilityHeaders(&request->accept, &request->user_agent, &request->save_data,
                    &request->accept_encoding, &request->sec_ch_dpr);
  request->if_none_match = RequestHeader(HttpAttributes::kIfNoneMatch);
  request->if_modified_since = RequestHeader(HttpAttributes::kIfModifiedSince);

  // The reload directives, handed over raw: whether they mean a forced
  // reload, and whether that bypasses the cache at all, is the arm's call
  // (DecideClientDirectives and the directory's
  // ModPagespeedIgnoreClientDirectives), so the three ports cannot drift.
  request->cache_control = RequestHeader(HttpAttributes::kCacheControl);
  request->pragma = RequestHeader(HttpAttributes::kPragma);
  // A request carrying Origin is a CORS request, which the arm leaves to the
  // plain path (daemon_serve_reason::kCorsRequest) unless it is one to the
  // page's own origin (RequestIsSameOrigin).  httpd has joined repeated lines
  // of either header.
  request->origin = RequestHeader(HttpAttributes::kOrigin);
  request->sec_fetch_site = RequestHeader(HttpAttributes::kSecFetchSite);
}

GoogleString InstawebHandler::DaemonSiteId() const {
  return ApacheDaemonHtmlSiteId(request_->server, server_context_);
}

namespace {

// Whether any Accept line names a Markdown type: the requests the HTML
// cache's serve gate can answer at all.  The rest skip it without building
// their facts.
int FindMarkdownAccept(void* rec, const char* /*key*/, const char* value) {
  if (value != nullptr &&
      FindIgnoreCase(value, "markdown") != StringPiece::npos) {
    *static_cast<bool*>(rec) = true;
    return 0;  // Stop.
  }
  return 1;
}

}  // namespace

bool InstawebHandler::ServeDaemonHtml() {
  const ApacheConfig* config = server_context_->global_config();
  // Never a subrequest, and never the first pass of a per-directory rewrite:
  // that one only redirects, and the final request is the one answered.  An
  // internal redirect reaches the engine, which answers only a vouched
  // front-controller hop and counts the others with their cause.
  if (!DaemonHtmlCacheServes(config->daemon_html_cache()) ||
      !config->agent_optimize() || request_->main != nullptr ||
      ApacheDaemonHtmlRewriteFirstPass(request_)) {
    return false;
  }
  DaemonHtmlEngine* engine = server_context_->daemon_html_engine();
  if (engine == nullptr) return false;
  // Below serve-cached-html (as configured, or as the library and the
  // circuit breaker allow) only a Markdown request can be answered: the
  // rest skip the engine without building their facts.
  if (engine->effective_mode() < DaemonHtmlMode::kServeCachedHtml) {
    bool asks_markdown = false;
    apr_table_do(FindMarkdownAccept, &asks_markdown, request_->headers_in,
                 HttpAttributes::kAccept, nullptr);
    if (!asks_markdown) return false;
  }
  DaemonHtmlRequestFacts facts;
  FillApacheDaemonHtmlRequestFacts(request_, server_context_, options_,
                                   stripped_gurl_, &facts);
  ApacheDaemonHtmlPort port(request_, engine,
                            server_context_->daemon_html_in_flight());
  // The one serve point: a Markdown answer (kFinal), or the stored page
  // replayed at the rewriter's input (kAsOrigin), both already sent.
  // The whole serve, its counters and decision line included, runs inside
  // the in-flight count, so the engine outlives it at child exit.
  ApacheDaemonHtmlInFlight* in_flight =
      server_context_->daemon_html_in_flight();
  in_flight->Enter();
  const DaemonHtmlServeResult result = engine->Serve(facts, &port);
  in_flight->Leave();
  // A Markdown answer is an agent page too; a stored page (kAsOrigin) is
  // counted by the output filter, as any HTML page response.
  ApacheCountDaemonHtmlAgentAnswer(request_, facts, result,
                                   server_context_->agent_class_counters());
  // The HTML cache latency histograms: what the cache did with the request,
  // and a Markdown answer's sample (an HTML page's is recorded at its end).
  ApacheDaemonHtmlLatencyAfterServe(
      request_, result, port.answer_end_us(),
      server_context_->daemon_html_latency_histograms());
  return result.kind == DaemonHtmlServeResult::kFinal ||
         result.kind == DaemonHtmlServeResult::kAsOrigin;
}

// Records ONE serve class against the peer's serve-stats mmap.  A no-op when
// no daemon is configured for this server.
void InstawebHandler::RecordDaemonServeClass(int serve_class) {
  if (server_context_->daemon_serve_stats() != nullptr) {
    server_context_->daemon_serve_stats()->Record(serve_class);
  }
}

// Records ONE serve HIT against the peer's serve-stats mmap: the per-type
// original/optimized byte totals and the hit count.  In this topology the
// MODULE is the serving front end -- the daemon only writes alternates and
// never answers a request -- so without this call the daemon's serve_savings
// counters can never move here.  The GATE is the caller's; this helper
// only translates the decision into the peer's accounting vocabulary: the
// entry's content class, the origin length the saving is measured against,
// the bytes actually served, the served variant's mask (which answers the
// SVG-served accounting on the peer's side), and the host the serve is
// attributed to: a name this virtual host's configuration lists, read from
// the request's own server record, the main server's and whether the
// configuration states the record's ServerName (VouchedServeHost,
// ApacheConfiguredHostNames), so a Host value a visitor chose never becomes
// a site of its own, and a virtual host without a ServerName of its own
// never records under a name httpd gave it, in the peer's statistics.
// The entry itself was looked up for the request's host, as before.
void InstawebHandler::RecordDaemonServeHit(
    const DaemonServeDecision& decision) {
  if (server_context_->daemon_serve_stats() != nullptr) {
    const GoogleString host = VouchedServeHost(
        stripped_gurl_.Host(),
        ApacheConfiguredHostNames(
            request_->server, server_context_->apache_factory()->main_server(),
            server_context_->apache_factory()->stated_server_names()));
    if (decision.encoded_origin_known) {
      // The entry says what the origin bytes come to in the encoding served,
      // so the saving can be split into the encoding's and the rewrite's.
      server_context_->daemon_serve_stats()->RecordHitSplit(
          decision.ps_content_type, decision.origin_content_length,
          decision.encoded_origin_length, decision.body.size(),
          decision.stored_mask, host);
    } else {
      server_context_->daemon_serve_stats()->RecordHit(
          decision.ps_content_type, decision.origin_content_length,
          decision.body.size(), decision.stored_mask, host);
    }
  }
}

// Answers this request from the optimizer daemon's shared cache, if it can.
//
// Returns true when the response has been emitted and the handler is done.
// A false return is the substrate DECLINING -- not an error: the request then
// goes out by the plain, non-in-place path, exactly as it would on a server
// with no daemon at all, and the recording branch above runs.
bool InstawebHandler::ServeFromDaemonSubstrate() {
  // The single construction site, asked the way the record side asks its
  // own: nullptr unless the daemon owns the in-place cache for this server
  // AND this process has a usable handle on its volume.
  std::unique_ptr<DaemonServeReader> reader(
      MakeDaemonServeReaderIfReady(server_context_->daemon_adapter()));
  if (reader == nullptr) {
    // THIS IS A CLASSIFIED SERVE TOO, and counting it is what keeps the
    // partition honest.  Reaching this branch at all means the disposition is
    // kDaemonSubstrate, i.e. the adapter's health said the daemon owns the
    // in-place cache -- so a null reader is not "no daemon configured", it is
    // this PROCESS having no usable handle on the volume.  Returning silently
    // made a dead volume indistinguishable from no traffic: neither counter
    // moved, their documented sum was false, and the peer's skew class was
    // unreachable from production even though a unit test covered it.
    RecordDaemonServeClass(kPsServeClassOriginalSkew);
    server_context_->rewrite_stats()->ipro_daemon_fallthrough()->Add(1);
    return false;
  }

  // The operator's switch for the optimizer's stored compressed copies
  // (ModPagespeedDaemonServeStoredEncodings), per server or virtual host.
  // Off, the arm selects and labels exactly as it always has.
  reader->set_serve_stored_encodings(options_ != nullptr &&
                                     options_->daemon_serve_stored_encodings());
  // The client directives that change nothing
  // (ModPagespeedIgnoreClientDirectives), as the request's directory has them.
  if (options_ != nullptr) {
    reader->set_ignored_client_directives(
        options_->ignored_client_directives());
  }
  // InPlaceCorsGuard: a CORS request is not answered from the volume.
  reader->set_cors_guard(options_ == nullptr ||
                         options_->in_place_cors_guard());
  // An entry an admin purge covers is not served.
  reader->set_purge_fence(server_context_->file_purge_fence());

  // Lets the arm notice, while it serves a stored original, that the URL's
  // optimized copy has gone missing (DaemonServeDecision::lost_optimized_copy).
  // The limiter is this process's own: one look per URL per window, however
  // many requests and threads serve it.
  reader->set_heal_notify_limiter(ProcessDaemonHealNotifyLimiter());

  DaemonServeRequest serve_request;
  BuildDaemonServeRequest(&serve_request);
  // A file that a page names with an integrity hash is not changed.
  bool vary_on_origin;
  reader->set_original_only(server_context_->MustServeOriginal(
      stripped_gurl_, serve_request.origin, serve_request.sec_fetch_site,
      &vary_on_origin));
  reader->set_vary_on_origin(vary_on_origin);
  const DaemonServeDecision decision =
      reader->Serve(serve_request, server_context_->timer()->NowMs() / 1000);

  // EXACTLY ONE CLASS PER RESPONSE, recorded here because this is the only
  // place that knows the whole outcome -- including a fall-through, which is
  // a classified serve of origin bytes and not an absence of one.
  RecordDaemonServeClass(decision.serve_class);
  if (decision.client_reload_ignored) {
    server_context_->rewrite_stats()->client_directives_ignored()->Add(1);
  }

  if (decision.verdict == DaemonServeVerdict::kFallThrough) {
    server_context_->rewrite_stats()->ipro_daemon_fallthrough()->Add(1);
    // AN AGE-EXPIRED VARIANT IS THE ONE FALL-THROUGH THE WORKER CANNOT HEAL
    // FROM THE PLAIN PATH.  The request now goes to the origin and is
    // re-recorded, and the record arm notifies the worker -- but the
    // worker's processed-set dedup answers that notification "already
    // processed, skipping", because the URL was optimized once and nothing
    // in the expiry lifecycle clears the dedup entry.  The variant is
    // declined on freshness on EVERY request and the notification that
    // would rebuild it is swallowed every time: the URL regresses to
    // origin-serving one freshness lifetime after optimization, permanently.
    // The origin-refreshed sentinel is the worker's heal for
    // exactly this transition -- it purges the stale variant set, clears
    // dedup and rebuilds -- so the flagged fall-through is answered with it
    // here, before the re-record it precedes.
    //
    // The ask is the arm's helper, on the fallback re-notify's terms: fire
    // and forget, once, no retry; both halves of the option context or
    // neither; and the two counters move on SEND OUTCOMES only, so a
    // suppression (an unflagged fall-through, an unnameable configuration)
    // moves neither and a failed send moves the failure one.  Asked only
    // when the decision SAYS there is something to ask for: the context
    // computation is not free, and an ordinary cold-key fall-through -- the
    // common case -- should not pay it.
    if (decision.stale_variant_expired_by_age) {
      DaemonAdapter* adapter = server_context_->daemon_adapter();
      GoogleString option_context, option_signature;
      if (adapter != nullptr && adapter->abi() != nullptr &&
          options_ != nullptr &&
          OptionContext::Compute(*options_, &option_context,
                                 &option_signature) ==
              OptionContextStatus::kOk) {
        RewriteStats* stats = server_context_->rewrite_stats();
        DaemonServeOriginRefreshedNotify(
            *adapter->abi(), adapter->socket_path(), serve_request, decision,
            option_context, option_signature,
            stats->ipro_daemon_refresh_notified(),
            stats->ipro_daemon_refresh_notify_failed());
      }
    }
    return false;
  }

  // A STORED COMPRESSED COPY: the coding is the entry's, read off its stored
  // mask by the arm -- never this request's.  Only a reader whose switch is
  // on ever produces one, and only for a client that listed the coding.
  const bool encoded_body = !decision.content_encoding.empty();

  ResponseHeaders response_headers;
  response_headers.set_major_version(1);
  response_headers.set_minor_version(1);
  response_headers.SetStatusAndReason(
      decision.not_modified ? HttpStatus::kNotModified : HttpStatus::kOK);
  if (!decision.cache_control.empty()) {
    response_headers.Add(HttpAttributes::kCacheControl, decision.cache_control);
  }
  if (!decision.etag.empty()) {
    response_headers.Add(HttpAttributes::kEtag, decision.etag);
  }
  // `Vary` IS COMPOSED ONCE, ABOVE THE 200/304 BRANCH, and that placement is
  // the fix rather than an arrangement of it.  The two legs used to state the
  // field independently: a 200 went out with `Vary: Accept, Accept-Encoding`
  // -- `Accept` from the arm, `Accept-Encoding` from the compressor attached
  // a few lines down -- and the 304 that revalidated the same entry seconds
  // later went out with `Vary: Accept`.  A cache updates its stored header
  // fields from the 304 (RFC 9111 4.3.4), so it was told the response varies
  // on a NARROWER set than the one it had keyed on, which is the dangerous
  // direction.  One call site cannot disagree with itself.
  //
  // THE MEDIA TYPE HANDED TO THE PREDICATE IS THE ONE THE COMPRESSOR WILL
  // SEE, not this request's inherited type: the 200 leg writes the response
  // headers first, and writing a `Content-Type` is what sets the request's
  // own (ResponseHeadersToApacheRequest calls ap_set_content_type), so the
  // attach a few lines down tests exactly this string whenever the decision
  // has one.  The selection is the arm's, so that it is a rule with a case
  // over it rather than a ternary nothing observes; see
  // ServeCompressorMediaType.
  const char* compressor_media_type =
      ServeCompressorMediaType(decision, request_->content_type);
  const GoogleString vary = ServeVaryFieldValue(
      decision, StreamingPagespeedResourceFetch::IsCompressibleContentType(
                    compressor_media_type));
  if (!vary.empty()) {
    response_headers.Add(HttpAttributes::kVary, vary);
  }
  // `Age` ON EVERY HIT, including the 304.  What goes out carries the entry's
  // full remaining lifetime, so a cache downstream told `max-age=600` and not
  // told the response is already 500 seconds old keeps it for 1100. RFC 9111
  // s5.1 requires a cache that has the information to send it, and this arm
  // has it: the peer's freshness evaluator computed it on the way here.
  response_headers.Add(HttpAttributes::kAge,
                       IntegerToString(decision.age_seconds));
  if (!decision.not_modified) {
    if (!decision.content_type.empty()) {
      response_headers.Add(HttpAttributes::kContentType, decision.content_type);
    }
    // The coding of the stored copy, on the 200 only: a 304 carries no body
    // to decode.  Its `Vary: Accept-Encoding` is the arm's, composed above
    // for both legs.
    if (encoded_body) {
      response_headers.Add(HttpAttributes::kContentEncoding,
                           decision.content_encoding);
    }
    // `Last-Modified` IS THE ORIGIN'S, so it goes on origin bytes and on
    // nothing else.  Putting it on an optimized variant would advertise the
    // origin's validator for a representation the origin never produced --
    // two planes' validators on one response, and the one a client is most
    // likely to send back.
    if (decision.verdict == DaemonServeVerdict::kServeOriginal &&
        decision.origin_last_modified != 0) {
      response_headers.SetLastModified(
          static_cast<int64>(decision.origin_last_modified) * Timer::kSecondMs);
    }
  }
  response_headers.ComputeCaching();

  if (decision.not_modified) {
    // A 304 carries no body and must not be given a length.  Emitted by
    // hand rather than through send_out_headers_and_body, which sets a
    // content length unconditionally.
    ResponseHeadersToApacheRequest(response_headers, request_);
    request_->status = HttpStatus::kNotModified;
    DisableDownstreamHeaderFilters(request_);
  } else {
    GoogleString body;
    decision.body.CopyToString(&body);
    send_out_headers_and_body(request_, response_headers, body, encoded_body);

    // A 200 IS A SERVE; a 304 is not, and neither is an origin-byte or
    // unoptimized answer.  Record the hit here, on the 200 leg only, gated on
    // the same three facts the peer's own front ends gate on: the arm
    // classified the serve OPTIMIZED, the entry was produced by the worker,
    // and it carries the origin length the saving is measured against.  In
    // this topology the module is the only serving front end, so this is the
    // only place the daemon's serve_savings counters can move.  A HEAD sends
    // no body, so it saves no bytes and records no hit.
    if (request_->header_only == 0 &&
        decision.serve_class == kPsServeClassOptimized &&
        decision.worker_processed && decision.origin_content_length > 0) {
      RecordDaemonServeHit(decision);
    }
  }

  // The sizes of an optimized response are counted by the same call, for a
  // GET that was answered with the whole body.
  DaemonServeSent sent;
  sent.get_request =
      request_->method_number == M_GET && request_->header_only == 0;
  sent.body_sent = sent.get_request && !decision.not_modified;
  sent.body_size = decision.body.size();
  sent.range_request = !RequestHeader("Range").empty();
  sent.user_agent = serve_request.user_agent;
  RecordDaemonServeCounters(server_context_->rewrite_stats(), decision, sent);

  // A FALLBACK HIT IS SERVED -- and now it is also ANSWERED.  The serve
  // recorded nothing, so without this call nothing would ever ask the worker
  // for the variant this client's mask names, and the family would converge
  // on the viewport, density and Save-Data axes only if a miss happened to
  // come first.  One notification, fire and forget, covering every axis the
  // served mask differs on -- viewport, density, Save-Data and format alike.
  // The arm's helper owns the detection re-check, the 0x04 gate and the SVG
  // carve-out (DaemonServeFallbackRenotify).
  //
  // Asked only when the decision SAYS there is something to ask for: the
  // option-context computation below is not free, and an exact serve -- the
  // steady state of a converged family -- should not pay it.  A request whose
  // configuration cannot be named asks for nothing, mirroring the record
  // gate's kNoOptionContext outcome.
  //
  // The two counters are the helper's to move, on SEND OUTCOMES only: a
  // suppression here (the 0x04 gate, an unnameable context) moves neither,
  // and a failed send moves the failure one -- so at rollout a dead socket
  // reads as `notify_failed` climbing while a quiet converged family reads
  // as both flat.
  if (decision.fallback_hit) {
    DaemonAdapter* adapter = server_context_->daemon_adapter();
    GoogleString option_context, option_signature;
    if (adapter != nullptr && adapter->abi() != nullptr &&
        options_ != nullptr &&
        OptionContext::Compute(*options_, &option_context, &option_signature) ==
            OptionContextStatus::kOk) {
      RewriteStats* stats = server_context_->rewrite_stats();
      DaemonServeFallbackRenotify(*adapter->abi(), adapter->socket_path(),
                                  serve_request, decision, option_context,
                                  option_signature,
                                  stats->ipro_daemon_fallback_notified(),
                                  stats->ipro_daemon_fallback_notify_failed());
    }
  }

  // A LOST OPTIMIZED COPY WAS SERVED AS THE ORIGINAL -- and is ASKED FOR.
  // The stored original is a correct answer and the response above is
  // unchanged by this.  But a durable-original serve records nothing and
  // notifies nothing, and this URL's entry still looks optimized (its
  // compressed copies are there), so nothing else would ever ask the worker
  // to write the optimized copy again: the URL would stay unoptimized until
  // it was purged (or, with a worker that looks for missing copies itself,
  // until its stored original expired).  One ordinary notification, fire
  // and forget; the arm's limiter has already held it to about once per URL
  // per window (DaemonServeLostCopyNotify).  The same single ask answers an
  // original recorded while the worker was down: a stored original with no
  // variant in the cache (renotify_original_only), which an exact hit never
  // re-notifies.
  //
  // Asked only when the decision SAYS there is something to ask for, with
  // the request's own configuration named, and counted on SEND OUTCOMES
  // only -- exactly the fallback re-notify's terms.
  if (decision.lost_optimized_copy || decision.renotify_original_only) {
    DaemonAdapter* adapter = server_context_->daemon_adapter();
    GoogleString option_context, option_signature;
    if (adapter != nullptr && adapter->abi() != nullptr &&
        options_ != nullptr &&
        OptionContext::Compute(*options_, &option_context, &option_signature) ==
            OptionContextStatus::kOk) {
      RewriteStats* stats = server_context_->rewrite_stats();
      DaemonServeLostCopyNotify(
          *adapter->abi(), adapter->socket_path(), serve_request, decision,
          option_context, option_signature, stats->ipro_daemon_heal_notified(),
          stats->ipro_daemon_heal_notify_failed());
    }
  }
  return true;
}

// Handle url with In Place Resource Optimization (IPRO) flow.
bool InstawebHandler::HandleAsInPlace() {
  bool handled = false;

  // A page the HTML cache answered is never recorded again.
  if (ApacheDaemonHtmlServedFromCache(request_)) return handled;

  // Requests with a non-NULL main pointer are internal requests created by
  // Apache or a module in it, such as a mod_include include; the HTML output
  // filter already declines them.  Declining is load-bearing here in a way it
  // is not there.  MakeRequestUrl resolves a subrequest's URL by chasing
  // request->main, so the in-place paths would run under the INCLUDING page's
  // URL rather than the included resource's, and on a miss the recorder is
  // attached to the subrequest: one of its output filters is protocol-level,
  // httpd allocates it from the subrequest pool, and that pool is destroyed
  // before the main request finishes, leaving the protocol filter chain the
  // subrequest shares with the main request pointing at freed memory.  Let
  // the subrequest pass through untouched; the main request keeps its
  // in-place behaviour exactly as before.
  if (request_->main != nullptr) {
    ap_log_rerror(APLOG_MARK, APLOG_DEBUG, APR_SUCCESS, request_,
                  "Request not in-place optimized because: "
                  "request->main != NULL");
    return handled;
  }

  // In-place optimization keys its lookups and recordings on the URL the
  // module parsed from the request line; httpd matched its <Location> and
  // <Directory> sections, applied its access rules and chooses the response
  // on its own reading of that line.  An entry is only right when both
  // readings name the same resource, so a request they read differently is
  // left to Apache as it is: no lookup, no daemon serve, no recording.
  // Decided at translate_name time (SaveInPlaceUrlAgreement).
  if (!InstawebContext::InPlaceUrlAgreed(request_)) {
    ap_log_rerror(APLOG_MARK, APLOG_DEBUG, APR_SUCCESS, request_,
                  "Request not in-place optimized because: Apache and the "
                  "module read the request differently: %s",
                  request_->uri);
    return handled;
  }

  // A request httpd redirected internally or rewrote to another target is
  // left to Apache: what httpd serves for it is not what is kept under the
  // URL, so the request is neither looked up nor recorded
  // (InstawebContext::InPlaceTargetKept).
  if (!InstawebContext::InPlaceTargetKept(request_)) {
    ap_log_rerror(APLOG_MARK, APLOG_DEBUG, APR_SUCCESS, request_,
                  "Request not in-place optimized because: httpd redirected "
                  "or rewrote it: %s",
                  request_->uri);
    return handled;
  }

  // Any other request is looked up, but its response is recorded only under
  // the query httpd serves (InstawebContext::InPlaceRecordQueryAgrees).
  const bool may_record =
      InstawebContext::InPlaceRecordQueryAgrees(request_, stripped_gurl_);

  // Which in-place substrate this server is on.  Resolved once at startup;
  // read here, never recomputed and never logged from, so a missing daemon
  // costs one line at startup rather than one per request.
  const IproDisposition disposition =
      IproDispositionFor(server_context_->daemon_health());
  if (disposition == IproDisposition::kOff) {
    // A daemon was configured and is not usable.  In-place optimization is
    // off: nothing is served from the classic in-place cache and nothing is
    // recorded into it.  The request falls through to ordinary serving.
    return handled;
  }

  // We need to see if the origin request has cookies, so examine the
  // Apache request directly, as request_headers_ has been stripped of
  // headers we don't want to transmit for resource fetches.
  //
  // Note that apr_table_get is case insensitive. See
  // http://apr.apache.org/docs/apr/2.0/group__apr__tables.html#ga4db13e3915c6b9a3142b175d4c15d915
  //
  // Computed BEFORE the substrate branch, and used by both.  These are the
  // request-side facts that decide whether a response may be kept in a cache
  // other requests can reach -- authorization above all -- and neither
  // substrate is entitled to a weaker answer than the other.
  RequestHeaders::Properties request_properties(
      apr_table_get(request_->headers_in, HttpAttributes::kCookie) != nullptr,
      apr_table_get(request_->headers_in, HttpAttributes::kCookie2) != nullptr,
      (apr_table_get(request_->headers_in, HttpAttributes::kAuthorization) !=
       nullptr) ||
          (request_->user != nullptr));

  if (disposition == IproDisposition::kDaemonSubstrate) {
    // The optimizer daemon owns the in-place cache for this server.  This
    // handler asks it for an answer FIRST, and records only when there was
    // none: a request that can be served from the shared cache has nothing
    // to record, and recording it anyway would re-store an original the
    // daemon already holds.
    //
    // THE CONVERGENCE CONTRACT THAT ORDERING IMPLIES.  Because a serve
    // records nothing, a served request used to be invisible to the worker --
    // including a FALLBACK hit, where the variant served is not the one the
    // client's mask names on the viewport, density or Save-Data axes.  On
    // this seam those axes now converge via the re-notify in
    // ServeFromDaemonSubstrate: the fallback hit is served, and exactly one
    // fire-and-forget notification asks the worker for the client's variant,
    // gated on the durable original's kPsFlagOriginVariesAccept bit and on a
    // nameable option context (see DaemonServeFallbackRenotify for both).
    // The FORMAT axis keeps its old path for a genuinely MISSING format: a
    // format the client did not advertise is refused and retried by exact id
    // rather than served, so when no servable variant exists at all it still
    // converges by miss -> record -> notify.  An ORIGINAL-format fallback,
    // though, converges via this re-notify with no miss involved: the
    // original-format sibling IS served (any client can decode it), its mask
    // differs from the client's on the format axis alone, and the re-notify
    // asks for the client's format sibling directly.  What the re-notify
    // never covers is a permanently client-unmatchable variant class -- SVG
    // -- because such a variant is never served on this arm; that is the
    // inherited carve-out, documented beside the gate.
    //
    // THE FILTER THAT SHORTENS A RESPONSE'S DOWNSTREAM LIFETIME IS STILL NOT
    // ATTACHED, and the reason has changed rather than gone away.  It exists
    // to cover a classic in-place serve of UNOPTIMIZED bytes, by asking
    // downstream caches to come back soon for the optimized ones.  On this
    // substrate the optimized bytes are what gets served, under a
    // `Cache-Control` the peer builds from the origin state it stored -- so
    // an `s-maxage` bolted on afterwards would not be a safety margin, it
    // would be a second, disagreeing answer to the freshness question,
    // shortening every response the substrate serves correctly.  A
    // fall-through does emit the origin's own response, which is the
    // unoptimized case -- but it emits it by the PLAIN path, exactly as if
    // this module were not installed, and that path is not this filter's to
    // shorten either.
    //
    // A HEAD carries no body, so there is nothing to record; the classic path
    // declines to record one for the same reason.
    //
    // Recorded on every eligible MISS, not only on a cold one.  Re-recording
    // REPLACES the previous copy: the superseded copy is unlinked as the
    // replacement is written, and an entry that reaches the storage layer's
    // limit on versions of one entry resets and accepts writes again rather
    // than freezing.  Several server processes can still record the same URL
    // at the same moment -- each holds its own handle on the shared volume --
    // and there is no cross-process ordering available here to prevent that;
    // the cost is the work of storing the body again, not growth that
    // outlasts the replacement.
    if (ServeFromDaemonSubstrate()) {
      return true;
    }
    if (!request_->header_only && may_record) {
      DaemonRecordRequest record_request;
      BuildDaemonRecordRequest(request_properties, &record_request);
      IproRecorder* recorder = MakeDaemonIproRecorderIfReady(
          server_context_->daemon_adapter(), record_request,
          options_->ComputeHttpOptions(), server_context_->timer(),
          server_context_->message_handler(), server_context_->rewrite_stats(),
          server_context_->file_purge_fence());
      if (recorder != nullptr) {
        AttachInPlaceRecorder(recorder, false /* rewrite_caching_headers */);
      }
    }
    return handled;
  }

  RewriteDriver* driver = MakeDriver();
  MakeFetch(false /* not buffered */, "ipro");
  fetch_->set_handle_error(false);

  // THE 304 LEG STATES THE `Vary` ITS 200 STATES.  The classic path
  // composes no encoding axis itself: the 200's `Vary: Accept-Encoding`
  // token is stamped by the serving chain's compressor as the optimized
  // bytes are written out, and that compressor states nothing on a
  // bodyless 304, so the two legs of one response used to disagree about
  // what the response varies on.  The wrapper closes the gap on the 304 leg
  // alone, from the same media-type question the compressor is asked; see
  // InPlaceNotModifiedVaryFetch for what that composition does and does not
  // reproduce of the compressor's own decision.
  InPlaceNotModifiedVaryFetch vary_fetch(request_->content_type,
                                         request_->header_only != 0, fetch_);

  DisownDriver();
  driver->FetchInPlaceResource(stripped_gurl_, false /* proxy_mode */,
                               &vary_fetch);
  WaitForFetch();
  if (fetch_->status_ok()) {
    server_context_->rewrite_stats()->ipro_served()->Add(1);
    handled = true;
  } else if ((fetch_->response_headers()->status_code() ==
              CacheUrlAsyncFetcher::kNotInCacheStatus) &&
             !request_->header_only && !may_record) {
    // A miss whose response is not this URL's: nothing is recorded.
    server_context_->rewrite_stats()->ipro_not_in_cache()->Add(1);
  } else if ((fetch_->response_headers()->status_code() ==
              CacheUrlAsyncFetcher::kNotInCacheStatus) &&
             !request_->header_only) {
    server_context_->rewrite_stats()->ipro_not_in_cache()->Add(1);
    // This URL was not found in cache (neither the input resource nor
    // a ResourceNotCacheable entry) so we need to get it into cache
    // (or at least a note that it cannot be cached stored there).
    // We do that using an Apache output filter.
    //
    // We use stripped_gurl_.Spec() rather than 'original_url_' for
    // InPlaceResourceRecorder as we want any ?ModPagespeed query-params to
    // be stripped from the cache key before we store the result in HTTPCache.
    //
    // The recorder is built through the record gate rather than here: that
    // function is the single place in the tree allowed to construct one, and
    // it returns nullptr for every substrate other than the classic one.
    InPlaceResourceRecorder* recorder = MakeIproRecorderIfClassic(
        disposition, request_context_, stripped_gurl_.Spec(),
        driver->CacheFragment(), request_properties,
        options_->ipro_max_response_bytes(),
        options_->ipro_max_concurrent_recordings(),
        server_context_->http_cache(), server_context_->statistics(),
        server_context_->message_handler());
    if (recorder != nullptr) {
      AttachInPlaceRecorder(recorder, true /* rewrite_caching_headers */);
    }
  } else {
    server_context_->rewrite_stats()->ipro_not_rewritable()->Add(1);
  }
  driver->Cleanup();

  return handled;
}

bool InstawebHandler::IsProxyMapped() {
  bool is_proxy = false;
  GoogleString mapped_url;
  GoogleString host_header;
  options_->domain_lawyer()->MapOriginUrl(stripped_gurl_, &mapped_url,
                                          &host_header, &is_proxy);
  return is_proxy;
}

bool InstawebHandler::HandleAsProxy() {
  // Consider Issue 609: proxying an external CSS file via MapProxyDomain, and
  // the CSS file makes reference to a font file, which mod_pagespeed does not
  // know anything about, and does not know how to absolutify.  We need to
  // handle the request for the external font file here, even if IPRO (in place
  // resource optimization) is off.
  bool is_proxy = false;
  GoogleString mapped_url;
  GoogleString host_header;
  if (options_->domain_lawyer()->MapOriginUrl(stripped_gurl_, &mapped_url,
                                              &host_header, &is_proxy) &&
      is_proxy) {
    // TODO(jmarantz): make this unbuffered, verifying that it will
    // only call back to apache on the request thread.
    RewriteDriver* driver = MakeDriver();
    MakeFetch(mapped_url, true /* buffered */, "proxy");
    fetch_->set_is_proxy(true);
    // Only this fetch hands third-party content to browsers under this
    // server's own domain, so only it drops the origin's Set-Cookie and the
    // other hop-by-hop headers.  The module's own cookies on proxied HTML
    // (experiment assignment) ride the same fetch and are dropped with
    // them; every other ApacheFetch serves module-generated responses.
    fetch_->set_strip_cookies(true);
    fetch_->set_whole_or_error(true);
    DisownDriver();
    server_context_->proxy_fetch_factory()->StartNewProxyFetch(
        mapped_url, fetch_, driver, nullptr, nullptr, is_proxy);
    WaitForFetch();
    return true;  // handled
  }
  return false;  // declined
}

void InstawebHandler::HandleAsProxyForAll() {
  static const char kLoopValue[] = "MPS";

  // Note: we can't use MakeFetch here as we want ProxyInterface to create the
  // RewriteDriver.
  std::unique_ptr<RequestHeaders> request_headers =
      std::make_unique<RequestHeaders>();
  ApacheRequestToRequestHeaders(*request_, request_headers.get());

  // Do loop detection.
  if (request_headers->HasValue(HttpAttributes::kXPageSpeedLoop, kLoopValue)) {
    write_handler_response(
        "Loop detected on fetch in ProxyAllRequests mode; "
        "you may need to authorize more domains. ",
        request_);
    return;
  }
  request_headers->Add(HttpAttributes::kXPageSpeedLoop, kLoopValue);
  SimpleBufferedApacheFetch fetch(request_context_, request_headers.release(),
                                  server_context_->thread_system(), request_,
                                  server_context_->message_handler());

  ProxyInterface proxy_interface(
      ApacheServerContext::kProxyInterfaceStatsPrefix,
      apache_request_context_->local_ip(),
      apache_request_context_->local_port(), server_context_,
      server_context_->statistics());
  proxy_interface.Fetch(original_url_, server_context_->message_handler(),
                        &fetch);

  fetch.Wait();
}

// Determines whether the url can be handled as a mod_pagespeed or in-place
// optimized resource, and handles it, returning true.  Success status is
// written to the status code in the response headers.
/* static */
bool InstawebHandler::handle_as_resource(ApacheServerContext* server_context,
                                         request_rec* request,
                                         GoogleUrl* gurl) {
  if (!gurl->IsWebValid()) {
    return false;
  }

  InstawebHandler instaweb_handler(request);
  std::unique_ptr<RequestHeaders> request_headers =
      std::make_unique<RequestHeaders>();
  const RewriteOptions* options = instaweb_handler.options();

  // Finally, do the actual handling.
  bool handled = false;
  if (!InstawebContext::PathReadAlike(request) &&
      (server_context->IsPagespeedResource(*gurl) ||
       instaweb_handler.IsProxyMapped())) {
    // httpd read the path differently, so it answers.
  } else if (server_context->IsPagespeedResource(*gurl)) {
    handled = true;
    instaweb_handler.HandleAsPagespeedResource();
  } else if (instaweb_handler.HandleAsProxy() ||
             // Its own gate, ahead of in-place optimization's: a page's
             // Markdown copy or stored page is answered with in-place
             // optimization off too.
             instaweb_handler.ServeDaemonHtml()) {
    handled = true;
  } else if (options->in_place_rewriting_enabled() && options->enabled() &&
             options->IsAllowed(gurl->Spec())) {
    handled = instaweb_handler.HandleAsInPlace();
  }

  return handled;
}

// Write response headers and send out headers and output, including the option
// for a custom Content-Type.
//
// TODO(jmarantz): consider deleting this helper method putting all responses
// through ApacheFetch.
/* static */
void InstawebHandler::write_handler_response(const StringPiece& output,
                                             request_rec* request,
                                             ContentType content_type,
                                             const StringPiece& cache_control) {
  // We don't need custom options for our produced resources. In fact, options
  // shouldn't matter.
  ResponseHeaders response_headers(kDeprecatedDefaultHttpOptions);
  response_headers.SetStatusAndReason(HttpStatus::kOK);
  response_headers.set_major_version(1);
  response_headers.set_minor_version(1);

  response_headers.Add(HttpAttributes::kContentType, content_type.mime_type());
  // http://msdn.microsoft.com/en-us/library/ie/gg622941(v=vs.85).aspx
  // Script and styleSheet elements will reject responses with
  // incorrect MIME types if the server sends the response header
  // "X-Content-Type-Options: nosniff". This is a security feature
  // that helps prevent attacks based on MIME-type confusion.
  response_headers.Add(HttpAttributes::kXContentTypeOptions,
                       HttpAttributes::kNosniff);
  AprTimer timer;
  int64 now_ms = timer.NowMs();
  response_headers.SetDate(now_ms);
  response_headers.SetLastModified(now_ms);
  response_headers.Add(HttpAttributes::kCacheControl, cache_control);
  send_out_headers_and_body(request, response_headers, output.as_string());
}

/* static */
void InstawebHandler::write_handler_response(const StringPiece& output,
                                             request_rec* request) {
  write_handler_response(output, request, kContentTypeHtml,
                         HttpAttributes::kNoCacheMaxAge0);
}

// Returns request URL if it was a .pagespeed. rewritten resource URL.
// Otherwise returns NULL. Since other Apache modules can change request->uri,
// we stow the original request URL in a note. This method reads that note
// and thus should return the URL that the browser actually requested (rather
// than a mod_rewrite altered URL).
/* static */
const char* InstawebHandler::get_instaweb_resource_url(
    request_rec* request, ApacheServerContext* server_context) {
  const char* resource = apr_table_get(request->notes, kResourceUrlNote);

  // If our translate_name hook, save_url_hook, failed to run because some
  // other module's translate_hook returned OK first, then run it now. The
  // main reason we try to do this early is to save our URL before mod_rewrite
  // mutates it.
  if (resource == nullptr) {
    InstawebHandler::save_url_in_note(request, server_context);
    resource = apr_table_get(request->notes, kResourceUrlNote);
  }

  if (resource != nullptr && strcmp(resource, kResourceUrlNo) == 0) {
    return nullptr;
  }

  const char* url = apr_table_get(request->notes, kPagespeedOriginalUrl);
  return url;
}

namespace {

// Used by log_request_headers for testing only.
struct HeaderLoggingData {
  HeaderLoggingData(StringWriter* writer_in, MessageHandler* handler_in)
      : writer(writer_in), handler(handler_in) {}
  StringWriter* writer;
  MessageHandler* handler;
};

}  // namespace

// Helper function to support the LogRequestHeadersHandler.  Called once for
// each header to write header data in a form suitable for javascript inlining.
// Used only for tests.
/* static */
int InstawebHandler::log_request_headers(void* logging_data, const char* key,
                                         const char* value) {
  HeaderLoggingData* hld = static_cast<HeaderLoggingData*>(logging_data);
  StringWriter* writer = hld->writer;
  MessageHandler* handler = hld->handler;

  GoogleString escaped_key;
  GoogleString escaped_value;

  EscapeToJsStringLiteral(key, false, &escaped_key);
  EscapeToJsStringLiteral(value, false, &escaped_value);

  writer->Write("alert(\"", handler);
  writer->Write(escaped_key, handler);
  writer->Write("=", handler);
  writer->Write(escaped_value, handler);
  writer->Write("\");\n", handler);

  return 1;  // Continue iteration.
}

/* static */
bool InstawebHandler::instaweb_static_handler(
    request_rec* request, ApacheServerContext* server_context,
    const GoogleUrl& gurl) {
  // Answered only when the server's path and the module's own reading of the
  // request path name the same file under the static asset prefix; anything
  // else is left to the server.
  const StringPiece file_name = ApacheStaticAssetName(
      request->parsed_uri.path, gurl.PathSansQuery(),
      server_context->apache_factory()->static_asset_prefix());
  if (file_name.empty()) {
    return false;
  }
  StaticAssetManager* static_asset_manager =
      server_context->static_asset_manager();
  StringPiece file_contents;
  StringPiece cache_header;
  ContentType content_type;
  if (static_asset_manager->GetAsset(file_name, &file_contents, &content_type,
                                     &cache_header)) {
    write_handler_response(file_contents, request, content_type, cache_header);
  } else {
    // A name under the static asset prefix the module does not know: count
    // the 404 (resource_404_count), log it at info, and let the handler
    // return HTTP_NOT_FOUND, so the site's ErrorDocument applies.
    server_context->ReportResourceNotFound(request->parsed_uri.path, request);
    apr_table_set(request->notes, kPagespeedNotFoundNote, "1");
  }
  return true;
}

// Append the query params from a request into data. This just parses the query
// params from a request URL. For parsing the query params from a POST body, use
// parse_body_from_post(). Return true if successful, otherwise, returns false
// and sets ret to the appropriate status.
/* static */
bool InstawebHandler::parse_query_params(const request_rec* request,
                                         GoogleString* data,
                                         apr_status_t* ret) {
  // Add a dummy host (www.example.com) to the request URL to make it absolute
  // so that GoogleUrl can be used for parsing.
  GoogleUrl base("http://www.example.com");
  GoogleUrl url(base, request->unparsed_uri);

  if (!url.IsWebValid() || !url.has_query()) {
    *ret = HTTP_BAD_REQUEST;
    return false;
  }

  url.Query().AppendToString(data);
  return true;
}

// Read the body from a POST request and append to data. Return true if
// successful, otherwise, returns false and sets ret to the appropriate status.
bool InstawebHandler::parse_body_from_post(const request_rec* request,
                                           GoogleString* data,
                                           apr_status_t* ret) {
  if (request->method_number != M_POST) {
    *ret = HTTP_METHOD_NOT_ALLOWED;
    return false;
  }

  // Verify that the request has the correct content type for a form POST
  // submission. Ideally, we could use request->content_type here, but that is
  // coming back as NULL, even when the header was set correctly.
  const char* content_type =
      apr_table_get(request->headers_in, HttpAttributes::kContentType);
  if (content_type == nullptr) {
    *ret = HTTP_BAD_REQUEST;
    return false;
  }
  GoogleString mime_type;
  GoogleString charset;
  if (!ParseContentType(content_type, &mime_type, &charset)) {
    *ret = HTTP_BAD_REQUEST;
    return false;
  }
  // TODO(jud): Set the charset on the beacon to a known value (say, UTF-8), and
  // check here that it's as expected. Intended as a cheap-and-nasty test that
  // the beacon came from our JS and not some black hat. Easily subvertible but
  // better than nothing (?).
  if (!StringCaseEqual(mime_type, "application/x-www-form-urlencoded") &&
      !StringCaseEqual(mime_type, "multipart/form-data")) {
    *ret = HTTP_BAD_REQUEST;
    return false;
  }

  // Setup the number of bytes to try to read from the POST body. If the
  // Content-Length header is set, use it, otherwise try to pull up to
  // kMaxPostSizeBytes.
  int content_len = kMaxPostSizeBytes;
  const char* content_len_str =
      apr_table_get(request->headers_in, HttpAttributes::kContentLength);
  if (content_len_str != nullptr) {
    if (!StringToInt(content_len_str, &content_len)) {
      *ret = HTTP_BAD_REQUEST;
      return false;
    }
    if (static_cast<size_t>(content_len) > kMaxPostSizeBytes) {
      *ret = HTTP_REQUEST_ENTITY_TOO_LARGE;
      return false;
    }
  }

  // Parse the incoming brigade and add the contents to data. In apache 2.4 we
  // could just use ap_parse_form_data. See the example at
  // http://httpd.apache.org/docs/2.4/developer/modguide.html#snippets.
  apr_bucket_brigade* bbin =
      apr_brigade_create(request->pool, request->connection->bucket_alloc);

  bool eos = false;

  while (!eos) {
    apr_status_t rv =
        ap_get_brigade(request->input_filters, bbin, AP_MODE_READBYTES,
                       APR_BLOCK_READ, content_len);
    if (rv != APR_SUCCESS) {
      // Form input read failed.
      *ret = HTTP_INTERNAL_SERVER_ERROR;
      return false;
    }
    for (apr_bucket* bucket = APR_BRIGADE_FIRST(bbin);
         bucket != APR_BRIGADE_SENTINEL(bbin);
         bucket = APR_BUCKET_NEXT(bucket)) {
      if (!APR_BUCKET_IS_METADATA(bucket)) {
        const char* buf = nullptr;
        size_t bytes = 0;
        rv = apr_bucket_read(bucket, &buf, &bytes, APR_BLOCK_READ);
        if (rv != APR_SUCCESS) {
          *ret = HTTP_INTERNAL_SERVER_ERROR;
          return false;
        }
        if (data->length() + bytes > kMaxPostSizeBytes) {
          *ret = HTTP_REQUEST_ENTITY_TOO_LARGE;
          return false;
        }
        data->append(buf, bytes);
      } else if (APR_BUCKET_IS_EOS(bucket)) {
        eos = true;
        break;
      }
    }
    apr_brigade_cleanup(bbin);
  }

  // No need to modify ret as it is only used if reading the POST failed.
  return true;
}

// Read the raw POST body without content-type validation.
bool InstawebHandler::read_post_body(const request_rec* request,
                                     GoogleString* data, apr_status_t* ret) {
  if (request->method_number != M_POST) {
    *ret = HTTP_METHOD_NOT_ALLOWED;
    return false;
  }

  int content_len = kMaxPostSizeBytes;
  const char* content_len_str =
      apr_table_get(request->headers_in, HttpAttributes::kContentLength);
  if (content_len_str != nullptr) {
    if (!StringToInt(content_len_str, &content_len)) {
      *ret = HTTP_BAD_REQUEST;
      return false;
    }
    if (static_cast<size_t>(content_len) > kMaxPostSizeBytes) {
      *ret = HTTP_REQUEST_ENTITY_TOO_LARGE;
      return false;
    }
  }

  apr_bucket_brigade* bbin =
      apr_brigade_create(request->pool, request->connection->bucket_alloc);
  bool eos = false;
  while (!eos) {
    apr_status_t rv =
        ap_get_brigade(request->input_filters, bbin, AP_MODE_READBYTES,
                       APR_BLOCK_READ, content_len);
    if (rv != APR_SUCCESS) {
      *ret = HTTP_INTERNAL_SERVER_ERROR;
      return false;
    }
    for (apr_bucket* bucket = APR_BRIGADE_FIRST(bbin);
         bucket != APR_BRIGADE_SENTINEL(bbin);
         bucket = APR_BUCKET_NEXT(bucket)) {
      if (!APR_BUCKET_IS_METADATA(bucket)) {
        const char* buf = nullptr;
        size_t bytes = 0;
        rv = apr_bucket_read(bucket, &buf, &bytes, APR_BLOCK_READ);
        if (rv != APR_SUCCESS) {
          *ret = HTTP_INTERNAL_SERVER_ERROR;
          return false;
        }
        if (data->length() + bytes > kMaxPostSizeBytes) {
          *ret = HTTP_REQUEST_ENTITY_TOO_LARGE;
          return false;
        }
        data->append(buf, bytes);
      } else if (APR_BUCKET_IS_EOS(bucket)) {
        eos = true;
        break;
      }
    }
    apr_brigade_cleanup(bbin);
  }
  return true;
}

/* static */
apr_status_t InstawebHandler::instaweb_beacon_handler(
    request_rec* request, ApacheServerContext* server_context) {
  GoogleString data;
  apr_status_t ret = DECLINED;
  if (request->method_number == M_GET) {
    if (!parse_query_params(request, &data, &ret)) {
      return ret;
    }
  } else if (request->method_number == M_POST) {
    GoogleString query_param_data, post_data;
    // Even if the beacon is a POST, the originating url should be in the query
    // params, not the POST body.
    if (!parse_query_params(request, &query_param_data, &ret)) {
      return ret;
    }
    if (!parse_body_from_post(request, &post_data, &ret)) {
      return ret;
    }
    StrAppend(&data, query_param_data, "&", post_data);
  } else {
    return HTTP_METHOD_NOT_ALLOWED;
  }
  RequestContextPtr request_context(
      server_context->NewApacheRequestContext(request));
  StringPiece user_agent =
      apr_table_get(request->headers_in, HttpAttributes::kUserAgent);
  server_context->HandleBeacon(data, user_agent, request_context);
  apr_table_set(request->headers_out, HttpAttributes::kCacheControl,
                HttpAttributes::kNoCacheMaxAge0);
  return HTTP_NO_CONTENT;
}

/* static */
bool InstawebHandler::IsBeaconUrl(const RewriteOptions::BeaconUrl& beacons,
                                  const GoogleUrl& gurl) {
  // Check if the full path without query parameters equals the beacon URL,
  // either the http or https version (we're too lazy to check specifically).
  // This handles both GETs, which include query parameters, and POSTs,
  // which will only have the originating url in the query params.
  if (!gurl.IsWebValid()) {
    return false;
  }
  // Ignore query params in the beacon URLs. Normally the beacon URL won't have
  // a query param, but it could have been added using ModPagespeedBeaconUrl.
  return (gurl.PathSansQuery() == beacons.http_in ||
          gurl.PathSansQuery() == beacons.https_in);
}

/* static */
bool InstawebHandler::is_pagespeed_subrequest(request_rec* request) {
  StringPiece user_agent =
      apr_table_get(request->headers_in, HttpAttributes::kUserAgent);
  return (user_agent.find(kModPagespeedSubrequestUserAgent) != user_agent.npos);
}

/* static */
apr_status_t InstawebHandler::instaweb_handler(request_rec* request) {
  // Every way out of the handler that passes the request on, with the module
  // on, off or unplugged.
  const apr_status_t ret = instaweb_handler_impl(request);
  if (ret == DECLINED) {
    RestoreClearedFilename(request);
  }
  return ret;
}

/* static */
apr_status_t InstawebHandler::instaweb_handler_impl(request_rec* request) {
  apr_status_t ret = DECLINED;
  ApacheServerContext* server_context =
      InstawebContext::ServerContextFromServerRec(request->server);
  ApacheConfig* global_config = server_context->global_config();
  // Escape ASAP if we're in unplugged mode.
  if (global_config->unplugged()) {
    return DECLINED;
  }
  // A request httpd answers with an error, such as the site's local
  // ErrorDocument, is left to httpd: it is not answered as a .pagespeed.
  // resource, by proxying or in place.
  if (InstawebContext::IsErrorPass(request)) {
    return DECLINED;
  }
  // The HTML cache binds every stored page to the target this request runs,
  // read here, at the entry of the first handler, before any handler could
  // change it; the serve below and the store at the output filter both
  // read this note.
  if (server_context->daemon_html_engine() != nullptr) {
    ApacheDaemonHtmlNoteTarget(request);
  }

  // Flushing the cache mutates global_options, so this has to happen before we
  // construct the options that we use to decide whether IPRO is enabled.  Note
  // that the global_config might be altered by this, but the pointer will not
  // change.
  server_context->FlushCacheIfNecessary();
  server_context->TickDaemonHtmlEngine();

  ApacheRewriteDriverFactory* factory = server_context->apache_factory();
  ApacheMessageHandler* message_handler = factory->apache_message_handler();
  StringPiece request_handler_str = request->handler;

  const char* url = InstawebContext::MakeRequestUrl(*global_config, request);
  GoogleUrl gurl;
  if (url == nullptr || !gurl.Reset(url)) {
    return DECLINED;  // URL not valid, let someone other module handle.
  }

  // Loopback determination for StrictAdminAccess (opt-in, default off). Uses
  // the validated client connection IP (mod_remoteip-aware useragent_ip), NOT
  // the client-controlled Host header. When StrictAdminAccess is off this value
  // is ignored by the *AccessAllowed overloads below, preserving today's
  // default-open behavior exactly.
  const bool client_is_loopback =
      IsLoopbackClientIp(ClientIpForAdminWarning(request));

  if (global_config->proxy_all_requests_mode() && gurl.IsWebValid()) {
    InstawebHandler instaweb_handler(request);
    // TODO(morlovich): Still export stats and the like?
    instaweb_handler.HandleAsProxyForAll();
    return APACHE_OK;
  }

  if (request_handler_str == kStatisticsHandler &&
      global_config->StatisticsAccessAllowed(gurl, client_is_loopback)) {
    WarnIfNonLoopbackAdminAccess(ClientIpForAdminWarning(request),
                                 AdminHandlerFamily::kStatistics,
                                 kStatisticsHandler, message_handler,
                                 global_config->public_admin_access());
    InstawebHandler instaweb_handler(request);
    server_context->StatisticsPage(
        false /* not global */, instaweb_handler.query_params(),
        instaweb_handler.options(),
        instaweb_handler.MakeFetch(false /* unbuffered */, "local-stats"));
    return APACHE_OK;
  } else if (request_handler_str == kGlobalStatisticsHandler &&
             global_config->GlobalStatisticsAccessAllowed(gurl,
                                                          client_is_loopback)) {
    WarnIfNonLoopbackAdminAccess(ClientIpForAdminWarning(request),
                                 AdminHandlerFamily::kGlobalStatistics,
                                 kGlobalStatisticsHandler, message_handler,
                                 global_config->public_admin_access());
    InstawebHandler instaweb_handler(request);
    server_context->StatisticsPage(
        true /* global */, instaweb_handler.query_params(),
        instaweb_handler.options(),
        instaweb_handler.MakeFetch(false /* unbuffered */, "global-stats"));
    return APACHE_OK;
  } else if (request_handler_str == kAdminHandler &&
             global_config->AdminAccessAllowed(gurl, client_is_loopback)) {
    WarnIfNonLoopbackAdminAccess(
        ClientIpForAdminWarning(request), AdminHandlerFamily::kAdmin,
        kAdminHandler, message_handler, global_config->public_admin_access());
    InstawebHandler instaweb_handler(request);
    // Read POST body for JSON API endpoints.
    GoogleString request_body;
    if (request->method_number == M_POST) {
      apr_status_t body_ret;
      if (!InstawebHandler::read_post_body(request, &request_body, &body_ret)) {
        request_body.clear();
        ap_log_rerror(APLOG_MARK, APLOG_WARNING, body_ret, request,
                      "Failed to read admin POST body (status=%d), "
                      "proceeding with empty body",
                      body_ret);
      }
    }
    // The fetch has to be buffered because if it's a cache lookup it could
    // complete asynchrously via the rewrite thread.
    ApacheFetch* admin_fetch =
        instaweb_handler.MakeFetch(true /* buffered */, "local-admin");
    admin_fetch->request_headers()->set_method(
        RequestHeaders::MethodFromString(request->method));
    // The host this virtual host records its serves under (the same rule as
    // the serve hit): a per-host console sees that row of the optimizer's
    // serve savings and no other site's.
    server_context->AdminPage(
        false /* not global */, instaweb_handler.stripped_gurl(),
        instaweb_handler.query_params(), instaweb_handler.options(),
        admin_fetch, request_body,
        VouchedServeHost(
            instaweb_handler.stripped_gurl().Host(),
            ApacheConfiguredHostNames(
                request->server,
                server_context->apache_factory()->main_server(),
                server_context->apache_factory()->stated_server_names())),
        ApacheAdminRequestIsLocal(request));
    ret = APACHE_OK;
  } else if (request_handler_str == kGlobalAdminHandler &&
             global_config->GlobalAdminAccessAllowed(gurl,
                                                     client_is_loopback)) {
    WarnIfNonLoopbackAdminAccess(ClientIpForAdminWarning(request),
                                 AdminHandlerFamily::kGlobalAdmin,
                                 kGlobalAdminHandler, message_handler,
                                 global_config->public_admin_access());
    InstawebHandler instaweb_handler(request);
    // Read POST body for JSON API endpoints.
    GoogleString request_body;
    if (request->method_number == M_POST) {
      apr_status_t body_ret;
      if (!InstawebHandler::read_post_body(request, &request_body, &body_ret)) {
        request_body.clear();
        ap_log_rerror(APLOG_MARK, APLOG_WARNING, body_ret, request,
                      "Failed to read global admin POST body (status=%d), "
                      "proceeding with empty body",
                      body_ret);
      }
    }
    // The fetch has to be buffered because if it's a cache lookup it could
    // complete asynchrously via the rewrite thread.
    ApacheFetch* admin_fetch =
        instaweb_handler.MakeFetch(true /* buffered */, "global-admin");
    admin_fetch->request_headers()->set_method(
        RequestHeaders::MethodFromString(request->method));
    server_context->AdminPage(
        true /* global */, instaweb_handler.stripped_gurl(),
        instaweb_handler.query_params(), instaweb_handler.options(),
        admin_fetch, request_body, StringPiece() /* own_serve_host */,
        ApacheAdminRequestIsLocal(request));
    ret = APACHE_OK;
  } else if (IsPurgeRequest(request->method,
                            global_config->enable_cache_purge(),
                            global_config->purge_method())) {
    InstawebHandler instaweb_handler(request);
    // I'm not convinced that the purge handler must complete synchronously.  It
    // schedules work on the rewrite driver factory's scheduler, and while in my
    // testing it processes everything on the calling thread I'm not sure this
    // is part of the contract.  The response is just headers and a few bytes of
    // body, so buffering is basically free.  To be on the safe side let's
    // buffer this one too.
    // The handler's options hold this directory's BlockPurges.
    server_context->PurgeMethodRequest(
        instaweb_handler.original_url_, instaweb_handler.options(),
        instaweb_handler.MakeFetch(true /* buffered */, "purge"));
    ret = APACHE_OK;
  } else if (request_handler_str == kConsoleHandler &&
             global_config->ConsoleAccessAllowed(gurl, client_is_loopback)) {
    WarnIfNonLoopbackAdminAccess(
        ClientIpForAdminWarning(request), AdminHandlerFamily::kConsole,
        kConsoleHandler, message_handler, global_config->public_admin_access());
    InstawebHandler instaweb_handler(request);
    server_context->ConsoleHandler(
        *instaweb_handler.options(), AdminSite::kOther,
        instaweb_handler.query_params(),
        instaweb_handler.MakeFetch(false /* unbuffered */, "console"));
    ret = APACHE_OK;
  } else if (request_handler_str == kMessageHandler &&
             global_config->MessagesAccessAllowed(gurl, client_is_loopback)) {
    WarnIfNonLoopbackAdminAccess(
        ClientIpForAdminWarning(request), AdminHandlerFamily::kMessages,
        kMessageHandler, message_handler, global_config->public_admin_access());
    InstawebHandler instaweb_handler(request);
    server_context->MessageHistoryHandler(
        *instaweb_handler.options(), AdminSite::kOther,
        instaweb_handler.query_params(),
        instaweb_handler.MakeFetch(false /* unbuffered */, "messages"));
    ret = APACHE_OK;
  } else if (request_handler_str == kLogRequestHeadersHandler) {
    // For testing CustomFetchHeader.
    GoogleString output;
    StringWriter writer(&output);
    HeaderLoggingData header_logging_data(&writer, message_handler);
    apr_table_do(&log_request_headers, &header_logging_data,
                 request->headers_in, NULL);

    write_handler_response(output, request, kContentTypeJavascript, "public");
    ret = APACHE_OK;
  } else if (strcmp(request->handler, kGenerateResponseWithOptionsHandler) ==
                 0 &&
             request->uri != nullptr && request->parsed_uri.query != nullptr) {
    // This handler is only needed for apache_system_test. It adds headers to
    // headers_out and/or err_headers_out to test handling of parameters in
    // those resources.
    if (strstr(request->parsed_uri.query, "headers_out") != nullptr) {
      apr_table_add(request->headers_out, "PageSpeed", "off");
    } else if (strstr(request->parsed_uri.query, "headers_errout") != nullptr) {
      apr_table_add(request->err_headers_out, "PageSpeed", "off");
    } else if (strstr(request->parsed_uri.query, "headers_override") !=
               nullptr) {
      apr_table_add(request->headers_out, "PageSpeed", "off");
      apr_table_add(request->headers_out, "PageSpeedFilters",
                    "-remove_comments");
      apr_table_add(request->err_headers_out, "PageSpeed", "on");
      apr_table_add(request->err_headers_out, "PageSpeedFilters",
                    "+remove_comments");
    } else if (strstr(request->parsed_uri.query, "headers_combine") !=
               nullptr) {
      apr_table_add(request->headers_out, "PageSpeed", "on");
      apr_table_add(request->err_headers_out, "PageSpeedFilters",
                    "+remove_comments");
    }
  } else {
    const char* url = InstawebContext::MakeRequestUrl(*global_config, request);
    // Do not try to rewrite our own sub-request.
    if (url != nullptr) {
      GoogleUrl gurl(url);
      if (!gurl.IsWebValid()) {
        ap_log_rerror(APLOG_MARK, APLOG_DEBUG, APR_SUCCESS, request,
                      "Ignoring invalid URL: %s", gurl.spec_c_str());
      } else if (WebBotAuthService::CounterEndpointOn(
                     global_config->web_bot_auth_public_counter()) &&
                 request->main == nullptr && request->method_number == M_GET &&
                 gurl.PathSansQuery() == WebBotAuthService::kCounterPath) {
        // The opt-in Web Bot Auth counter (GET and HEAD; httpd sends no body
        // for a HEAD). Hidden, it is left to httpd and answered as any
        // missing file is.
        ResponseHeaders response_headers(global_config->ComputeHttpOptions());
        GoogleString body;
        if (ApacheWebBotAuthCounterResponse(
                request, global_config, server_context->web_bot_auth_service(),
                AprTimer().NowMs(), &response_headers, &body)) {
          send_out_headers_and_body(request, response_headers, body);
          ret = APACHE_OK;
        }
      } else if (IsBeaconUrl(global_config->beacon_url(), gurl)) {
        ret = instaweb_beacon_handler(request, server_context);
        // For the beacon accept any method; for all others only allow GETs.
      } else if (request->filename == nullptr &&
                 IsAdminHandlerLeaf(gurl.LeafSansQuery()) &&
                 IsDefaultOrAdminHandler(request->handler)) {
        // instaweb_map_to_storage took this admin-leaf request off the
        // filesystem, so httpd's core handler would try to open a null
        // filename and answer 403 with an error line.  No admin handler
        // answered it above (none is configured for this path, or access
        // was refused): it is not found, as on the other ports.
        ret = HTTP_NOT_FOUND;
      } else if (request->method_number != M_GET ||
                 // The client's method too: a request httpd turned into a
                 // GET (an ErrorDocument or a CGI local Location after a
                 // POST) reaches none of the module's answers below,
                 // rewritten resources, in-place and proxy included, with
                 // the HTML cache on or off.
                 !ApacheDaemonHtmlClientMethodIsGet(request)) {
        ap_log_rerror(APLOG_MARK, APLOG_DEBUG, APR_SUCCESS, request,
                      "Not rewriting non-GET %d of %s", request->method_number,
                      gurl.spec_c_str());
      } else if (gurl.PathSansLeaf() ==
                 server_context->apache_factory()->static_asset_prefix()) {
        // Not answered as one of the module's static assets: the server
        // sends its own not-found response, as nginx does.
        if (instaweb_static_handler(request, server_context, gurl)) {
          ret = APACHE_OK;
        } else {
          ret = HTTP_NOT_FOUND;
        }
      } else if (!is_pagespeed_subrequest(request) &&
                 handle_as_resource(server_context, request, &gurl)) {
        ret = APACHE_OK;
      }

      // Check for HTTP_NO_CONTENT here since that's the status used for a
      // successfully handled beacon, and for HTTP_NOT_FOUND since that is
      // the answer for a request under the static asset prefix.
      if (ret != APACHE_OK && ret != HTTP_NO_CONTENT && ret != HTTP_NOT_FOUND &&
          gurl.Host() != "localhost" &&
          (global_config->slurping_enabled() || global_config->test_proxy() ||
           !global_config->domain_lawyer()->proxy_suffix().empty())) {
        // TODO(jmarantz): Consider moving the InstawebHandler up above
        // where we assign 'const char* url' above because we are repeating
        // a bunch of string-hacking here in the constructor.  However, we
        // really want the query-param evaluation happening inside the
        // constructor here.
        InstawebHandler instaweb_handler(request);
        if (instaweb_handler.ProxyUrl()) {
          ret = APACHE_OK;
        }
      }
    }
  }

  // A module-counted not-found that was not itself written to the client
  // (unknown .pagespeed. resource, missing static asset, failed slurp):
  // returning HTTP_NOT_FOUND sends the request through httpd's ap_die, so
  // the site's ErrorDocument applies, as it already does for the
  // static-asset prefix branch above.
  if (ret == APACHE_OK &&
      apr_table_get(request->notes, kPagespeedNotFoundNote) != nullptr) {
    ret = HTTP_NOT_FOUND;
  }
  if (ret == APACHE_OK &&
      apr_table_get(request->notes, kPagespeedForbiddenNote) != nullptr) {
    ret = HTTP_FORBIDDEN;
  }
  return ret;
}

// This translator must be inserted into the translate_name chain
// prior to mod_rewrite.  By saving the original URL in a
// request->notes and using that in our handler, we prevent
// mod_rewrite from borking URL names that need to be handled by
// mod_pagespeed.
//
// This hack seems to be the most robust way to immunize mod_pagespeed
// from when mod_rewrite rewrites the URL.  We still need mod_rewrite
// to do required complex processing of the filename (e.g. prepending
// the DocumentRoot) so mod_authz_host is happy, so we return DECLINED
// even for mod_pagespeed resources.
//
// One alternative strategy is to return OK to bypass mod_rewrite
// entirely, but then we'd have to duplicate the functionality in
// mod_rewrite that prepends the DocumentRoot, which is itself
// complex.  See mod_rewrite.c:hook_fixup(), and look for calls to
// ap_document_root().
//
// Or we could return DECLINED but set a note "mod_rewrite_rewritten"
// to try to convince mod_rewrite to leave our URLs alone, which seems
// fragile as that's an internal string literal in mod_rewrite.c and
// is not documented anywhere.
//
// Another strategy is to return OK but leave request->filename NULL.
// In that case, the server kernel generates an ominous 'info' message:
//
//     [info] [client ::1] Module bug?  Request filename is missing for URI
//     /mod_pagespeed_statistics
//
// This is generated by httpd/src/server/request.c line 486, and right
// above that is this comment:
//
//     "OK" as a response to a real problem is not _OK_, but to
//     allow broken modules to proceed, we will permit the
//     not-a-path filename to pass the following two tests.  This
//     behavior may be revoked in future versions of Apache.  We
//     still must catch it later if it's heading for the core
//     handler.  Leave INFO notes here for module debugging.
//
// It seems like the simplest, most robust approach is to squirrel
// away the original URL *before* mod_rewrite sees it in
// kPagespeedOriginalUrl "mod_pagespeed_url" and use *that* rather than
// request->unparsed_uri (which mod_rewrite might have mangled) when
// processing the request.
//
// Additionally we store whether or not this request is a pagespeed
// resource or not in kResourceUrlNote.
/* static */
int InstawebHandler::save_in_place_target_hook(request_rec* request) {
  InstawebContext::SaveInPlaceTarget(request);
  return DECLINED;
}

namespace {

const char kModProxyName[] = "mod_proxy.c";
const char kModRewriteName[] = "mod_rewrite.c";

// Set in post_config, before httpd starts any child, from the order httpd
// sorted the fixups hooks into; read-only while requests are served.
bool proxied_target_hook_precedes_rewrite = false;

}  // namespace

/* static */
int InstawebHandler::save_in_place_proxied_target_hook(request_rec* request) {
  if (proxied_target_hook_precedes_rewrite) {
    InstawebContext::SaveInPlaceTarget(request);
  }
  return DECLINED;
}

/* static */
void InstawebHandler::RegisterInPlaceTargetHooks() {
  // Before mod_rewrite's fixup, which applies the per-directory rules, on
  // every httpd.  Nothing orders mod_rewrite before this hook, so this
  // cannot close a cycle.
  static const char* const kBeforeRewriteFixup[] = {kModRewriteName, nullptr};
  ap_hook_fixups(save_in_place_target_hook, nullptr, kBeforeRewriteFixup,
                 APR_HOOK_FIRST);
  // After mod_proxy's fixup, which puts the target of a ProxyPass into its
  // final form (query, port, escaping).  Ahead of the other APR_HOOK_FIRST
  // fixups, so that where mod_proxy's fixup runs before mod_rewrite's (httpd
  // up to 2.4.62) this one does too.
  static const char* const kAfterProxyFixup[] = {kModProxyName, nullptr};
  ap_hook_fixups(save_in_place_proxied_target_hook, kAfterProxyFixup, nullptr,
                 APR_HOOK_FIRST - 1);
}

/* static */
bool InstawebHandler::ProxiedTargetHookPrecedesRewrite(
    const apr_array_header_t* fixups) {
  if (fixups == nullptr) return false;
  const ap_LINK_fixups_t* links =
      reinterpret_cast<const ap_LINK_fixups_t*>(fixups->elts);
  for (int i = 0; i < fixups->nelts; ++i) {
    if (links[i].pFunc == &save_in_place_proxied_target_hook) return true;
    if (links[i].szName != nullptr &&
        strcmp(links[i].szName, kModRewriteName) == 0) {
      return false;
    }
  }
  return false;
}

/* static */
void InstawebHandler::NoteInPlaceTargetHookOrder() {
  proxied_target_hook_precedes_rewrite =
      ProxiedTargetHookPrecedesRewrite(ap_hook_get_fixups());
}

/* static */
apr_status_t InstawebHandler::save_url_hook(request_rec* request) {
  ApacheServerContext* server_context =
      InstawebContext::ServerContextFromServerRec(request->server);
  return save_url_in_note(request, server_context);
}

/* static */
apr_status_t InstawebHandler::save_url_in_note(
    request_rec* request, ApacheServerContext* server_context) {
  // Escape ASAP if we're in unplugged mode.
  if (server_context->global_config()->unplugged()) {
    return DECLINED;
  }

  // This call to MakeRequestUrl() not only returns the url but also
  // saves it for future use so that if another module changes the
  // url in the request, we still have the original one.
  const char* url = InstawebContext::MakeRequestUrl(
      *server_context->global_options(), request);
  GoogleUrl gurl(url);

  // Saved beside the URL, while request->uri is still httpd's own normalized
  // reading of the request (no module has rewritten it yet).  httpd merges
  // runs of slashes unless MergeSlashes is off for this server.
  const core_server_config* core_config =
      static_cast<const core_server_config*>(
          ap_get_core_module_config(request->server->module_config));
  InstawebContext::SaveInPlaceUrlAgreement(
      request, gurl,
      InstawebContext::OriginFormScheme(*server_context->global_options(),
                                        request),
      ap_get_server_name_for_url(request),
      core_config->merge_slashes != AP_CORE_CONFIG_OFF);
  InstawebContext::SaveClientMethod(request);

  bool bypass_mod_rewrite = false;
  if (gurl.IsWebValid()) {
    // Note: We cannot use request->handler because it may not be set yet :(
    // TODO(sligocki): Make this robust to custom statistics and beacon URLs.
    if (IsAdminHandlerLeaf(gurl.LeafSansQuery()) ||
        gurl.PathSansLeaf() ==
            server_context->apache_factory()->static_asset_prefix() ||
        IsBeaconUrl(server_context->global_options()->beacon_url(), gurl) ||
        server_context->IsPagespeedResource(gurl)) {
      bypass_mod_rewrite = true;
    }
  }

  if (bypass_mod_rewrite) {
    apr_table_set(request->notes, kResourceUrlNote, kResourceUrlYes);
  } else {
    // Leave behind a note for non-instaweb requests that says that
    // our handler got called and we decided to pass.  This gives us
    // one final chance at serving resources in the presence of a
    // module that intercepted 'translate_name' before mod_pagespeed.
    // The absence of this marker indicates that translate_name did
    // not get a chance to run, and thus we should try to look at
    // the URI directly.
    apr_table_set(request->notes, kResourceUrlNote, kResourceUrlNo);
  }
  return DECLINED;
}

// Override core_map_to_storage for pagespeed resources.
/* static */
apr_status_t InstawebHandler::instaweb_map_to_storage(request_rec* request) {
  if (request->proxyreq == PROXYREQ_REVERSE) {
    // If Apache is acting as a reverse proxy for this request there is no
    // point in walking the directory because it doesn't apply to this
    // server's htdocs tree, it applies to the server we are proxying to.
    // This can result in it raising a 403 because some path doesn't exist.
    // Note that experimenting shows that it doesn't matter if we return OK
    // or DECLINED here, at least with URLs that aren't overly long; also,
    // we actually fetch the DECODED URL (no .pagespeed. etc) from the proxy
    // server and we rewrite it ourselves.
    return DECLINED;
  }

  if (request->filename == nullptr) {
    // We set filename to NULL below, and it appears other modules do too
    // (the WebSphere plugin for example; see issue 610), so to prevent a
    // dereference of NULL.
    return DECLINED;
  }

  ApacheServerContext* server_context =
      InstawebContext::ServerContextFromServerRec(request->server);
  if (server_context->global_config()->unplugged()) {
    // If we're in unplugged mode then none of our hooks apply so escape ASAP.
    return DECLINED;
  }

  // The handler leaves an ErrorDocument pass to httpd, so the server core
  // maps its document.
  if (InstawebContext::IsErrorPass(request)) {
    return DECLINED;
  }

  if (get_instaweb_resource_url(request, server_context) == nullptr) {
    return DECLINED;
  }

  // core_map_to_storage does at least two things:
  //  1) checks filename length limits
  //  2) determines directory specific options
  // We want (2) but not (1).  If we simply return OK we will keep
  // core_map_to_storage from running and let through our long filenames but
  // resource requests that require regeneration will not respect directory
  // specific options.
  //
  // To fix this we need to be more dependent on apache internals than we
  // would like.  core_map_to_storage always calls ap_directory_walk(request),
  // which does both (1) and (2) and appears to work entirely off of
  // request->filename.  But ap_directory_walk doesn't care whether the last
  // request->segment of the path actually exists.  So if we change the
  // request->filename from something like:
  //    /var/www/path/to/LEAF_WHICH_MAY_BE_HUGE.pagespeed.FILTER.HASH.EXT
  // to:
  //    /var/www/path/to/A
  // then we will bypass the filename length limit without harming the load of
  // directory specific options.
  //
  // So: modify request->filename in place to cut it off after the last '/'
  // character and replace the whole leaf with 'A', and then call
  // ap_directory_walk to figure out custom options.
  //
  // Keep a copy of the full name first: ap_directory_walk replaces
  // request->filename with a canonicalized path of its own (server/request.c
  // assigns it a fresh pool string), so the truncation cannot be undone in
  // place afterwards.  ap_file_walk below matches <Files> and <FilesMatch>
  // sections against the leaf of request->filename, and it must see the
  // real resource name: a stand-in leaf makes those sections match nothing,
  // or, for a pattern matching "A", every .pagespeed. URL at once.
  char* resource_filename = apr_pstrdup(request->pool, request->filename);
  char* filename_starting_at_last_slash = strrchr(request->filename, '/');
  if (filename_starting_at_last_slash != nullptr &&
      filename_starting_at_last_slash[1] != '\0') {
    filename_starting_at_last_slash[1] = 'A';
    filename_starting_at_last_slash[2] = '\0';
  }
  // Mirror core_map_to_storage (server/core.c): directory walk, then file
  // walk, and a non-OK from either is the answer to map_to_storage.  The
  // file walk makes <Files> and <FilesMatch> sections apply to .pagespeed.
  // resources; this hook returns OK below, so core's own walks never run.
  apr_status_t access_status = ap_directory_walk(request);
  // The directory walk left its own path in request->filename; put the real
  // resource name back (ap_file_walk reads only its basename).
  request->filename = resource_filename;
  if (access_status == APACHE_OK) {
    access_status = ap_file_walk(request);
  }
  if (access_status != APACHE_OK) {
    return access_status;
  }

  // mod_speling, if enabled, looks for the filename on the file system,
  // and tries to "correct" the spelling.  This is not desired for
  // mod_pagesped resources, but mod_speling will not do this damage
  // when request->filename == NULL.  See line 219 of
  // http://svn.apache.org/viewvc/httpd/httpd/trunk/modules/mappers/
  // mod_speling.c?revision=983065&view=markup
  //
  // Note that mod_speling runs 'hook_fixups' at APR_HOOK_LAST, and
  // we are currently running instaweb_map_to_storage in map_to_storage
  // HOOK_FIRST-2, which is a couple of phases before hook_fixups.
  //
  // Note that request->filename holds the full real resource name here
  // (restored above for the file walk), not the truncated stand-in.  It is
  // kept in a note for a request the handler declines after all
  // (RestoreClearedFilename).
  apr_table_setn(request->notes, kPagespeedClearedFilenameNote,
                 resource_filename);
  request->filename = nullptr;

  // While setting request->filename helps get mod_speling (as well as
  // mod_mime and mod_mime_magic) out of our hair, it causes crashes
  // in mod_negotiation (if on) when finfo.filetype is APR_NOFILE.
  // So we give it a type that's something other than APR_NOFILE (plus we
  // also don't want APR_DIR, since that would make mod_mime to set the
  // mimetype to httpd/unix-directory).
  request->finfo.filetype = APR_UNKFILE;

  // Keep core_map_to_storage from running and rejecting our long filenames.
  return APACHE_OK;
}

/* static */
void InstawebHandler::AboutToBeDoneWithRecorder(request_rec* request,
                                                IproRecorder* recorder) {
  apr_pool_cleanup_kill(request->pool, recorder, DeleteInPlaceRecorder);
}

}  // namespace net_instaweb

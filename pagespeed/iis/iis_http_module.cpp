// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/iis_http_module.h"

#define _WINSOCKAPI_
#define _WINSOCKAPI_
#include <windows.h>
#include <sal.h>
#include <httpserv.h>
#include <winternl.h>
#include <ntstatus.h>
#include <memory>

#include <time.h>


#include "base/logging.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/resource_fetch.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/rewriter/public/option_context.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/base/std_timer.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/automatic/proxy_interface.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/kernel/http/query_params.h"

#include "pagespeed/system/admin_site.h"
#include "pagespeed/system/daemon_ipro_recorder.h"
#include "pagespeed/system/in_place_resource_recorder.h"
#include "pagespeed/system/ipro_record_gate.h"
#include "pagespeed/system/loopback_route_fetcher.h"
#include "pagespeed/system/operator_policy.h"
#include "pagespeed/system/serve_host_names.h"
#include "pagespeed/system/module_entity_tags.h"
#include "pagespeed/system/site_cache_fragment.h"

#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/util/statistics_logger.h"
#include "pagespeed/kernel/base/statistics.h"

#include "pagespeed/iis/iis_global_constants.h"
#include "pagespeed/iis/iis_config_util.h"
#include "pagespeed/iis/util.h"
#include "pagespeed/iis/iis_option_token.h"
#include "pagespeed/iis/iis_proxy_fetch_completion.h"
#include "pagespeed/iis/iis_daemon_record.h"
#include "net/instaweb/public/global_constants.h"
#include "pagespeed/iis/iis_daemon_serve.h"
#include "pagespeed/iis/iis_daemon_html_capture.h"
#include "pagespeed/iis/iis_daemon_html_serve.h"
#include "pagespeed/iis/iis_registration.h"
#include "pagespeed/iis/iis_final_view_module.h"
#include "pagespeed/iis/iis_url_port.h"
#include "pagespeed/iis/iis_entity_chunk.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "pagespeed/iis/iis_process_context.h"
#include "pagespeed/iis/iis_rewrite_driver_factory.h"
#include "pagespeed/iis/iis_misc.h"
#include "pagespeed/iis/iis_message_handler.h"
#include "pagespeed/iis/iis_server_context.h"
#include "pagespeed/iis/iis_rewrite_options.h"
#include "pagespeed/iis/iis_module_request_context.h"
#include "pagespeed/iis/iis_configuration.h"
#include "pagespeed/iis/iis_module_misc.h"
#include "pagespeed/iis/iis_request_context.h"
#include "pagespeed/iis/iis_ip_string.h"
#include "pagespeed/iis/iis_admin_path_match.h"
#include "pagespeed/iis/iis_inplace_url_agreement.h"
#include "pagespeed/iis/iis_local_request.h"
#include <atomic>

namespace net_instaweb
{
	// Writes text wrapped in a <pre> block
	void IisHttpModule::WritePre(StringPiece str, Writer* writer, MessageHandler* handler) {
		writer->Write("<pre>\n", handler);
		writer->Write(str, handler);
		writer->Write("</pre>\n", handler);
	}

	// Write response headers and send out headers and output, including the option
	//     for a custom Content-Type.
	void IisHttpModule::WriteHandlerResponse(IN IHttpContext * pHttpContext, const StringPiece& output, ContentType content_type, const StringPiece& cache_control) {
		ResponseHeaders response_headers;
		response_headers.SetStatusAndReason(HttpStatus::kOK);
		response_headers.set_major_version(1);
		response_headers.set_minor_version(1);

		response_headers.Add(HttpAttributes::kContentType, content_type.mime_type());
		StdTimer timer;
		int64 now_ms = timer.NowMs();
		response_headers.SetDate(now_ms);
		response_headers.SetLastModified(now_ms);
		response_headers.Add(HttpAttributes::kCacheControl, cache_control);


		IHttpResponse* r = pHttpContext->GetResponse();
		//now copy pagespeed response header to iis output
		r->SetStatus(response_headers.status_code(), response_headers.reason_phrase());
		for (size_t i = 0; i < response_headers.NumAttributes(); i++)
		{
			const GoogleString& name_gs = response_headers.Name(i);
			const GoogleString& value_gs = response_headers.Value(i);
			r->SetHeader(name_gs.c_str(), value_gs.c_str(), value_gs.length(), true);
		}

		WriteResponseMessage(pHttpContext, (PVOID)output.data(), output.length(), true);

	}

	void IisHttpModule::WriteHandlerResponse(IN IHttpContext * pHttpContext, const StringPiece& output, ContentType content_type) {
		WriteHandlerResponse(pHttpContext, output, kContentTypeHtml, HttpAttributes::kNoCache);
	}

	void IisHttpModule::WriteHandlerResponse(IN IHttpContext * pHttpContext, const StringPiece& output) {
		WriteHandlerResponse(pHttpContext, output, kContentTypeHtml);
	}

	bool has_own_iispeed_config(IHttpContext *pHttpContext)
	{
		// Engage gate: a site engages when it has its OWN per-site config
		// (tier 3 of the precedence chain documented in iis_config_util.h).
		// Routed through the shared resolver's tier-3 primitive so the gate,
		// the request-time merge, and the FileID watch probe the exact same
		// file. Deliberately scoped to the per-site file (not the
		// %ProgramData% base): a site without its own config stays
		// disengaged, so single-site behavior — including opt-out by removing
		// the per-site file — is unchanged.
		return iis_config_util::SiteConfigExists(
			ws2s(pHttpContext->GetApplication()->GetApplicationPhysicalPath()));
	}

	bool IisHttpModule::IsLocalRequest(IN IHttpContext* pHttpContext, const IisRewriteOptions* options, bool assume_proxied_opt_in)
	{
		IHttpRequest* request = pHttpContext->GetRequest();
		GoogleString remote_ip_address = GetIPString(request->GetRemoteAddress());
		GoogleString local_ip_address = GetIPString(request->GetLocalAddress());
		// Judged on the headers the client sent: the record the global
		// GL_PRE_BEGIN_REQUEST notification kept before any inbound rewrite
		// could add X-Original-URL.  Without a readable record, every
		// forwarding header present now counts.
		GoogleString arrival_record;
		PCWSTR arrival = nullptr;
		DWORD arrival_length = 0;
		if (SUCCEEDED(pHttpContext->GetRootContext()->GetServerVariable(
				kIisArrivalForwardingVariable, &arrival, &arrival_length)) &&
			arrival != nullptr) {
			for (const wchar_t* c = arrival; *c != L'\0'; ++c) {
				if (*c > 0x7f || arrival_record.size() > 8) {
					arrival_record.clear();
					break;
				}
				arrival_record.push_back(static_cast<char>(*c));
			}
		}
		bool has_forwarding_headers = IisRequestIsRelayed(
			[request](const char* name) { return request->GetHeader(name) != nullptr; },
			arrival_record);
		// Without options (the site failed to start) the secure default applies
		// unless the caller passes the failed site's own options.
		bool treat_proxied_as_local =
			assume_proxied_opt_in ||
			(options != nullptr && options->treat_proxied_requests_as_local());

		return IisIsLocalRequest(IsLoopbackClientIp(remote_ip_address),
			remote_ip_address, local_ip_address, has_forwarding_headers,
			treat_proxied_as_local);
	}

	// A site whose configured optimizer service is not usable keeps
	// serving, so nothing on the wire says why in-place optimization is
	// off.  This repeats the diagnostic page's machine-readable value for
	// that state on LOCAL requests only -- visitors must not see internal
	// state -- reading the LIVE verdict, so the header disappears again
	// once a recheck has reattached the service (the unreachable verdict
	// is the one that recovers; the final verdicts carry the header until
	// the pool recycles).  Called from the top of OnSendResponse, and
	// again after the HTML path's Clear(), which wipes headers set
	// earlier in the notification: a degraded site still rewrites HTML,
	// and the home page is the first thing an operator checks.
	void IisHttpModule::SetDaemonInitStatusHeaderIfLocal(
		IN IHttpContext* pHttpContext, IisInnerRequestContext* innerContext)
	{
		if (!IsLocalRequest(pHttpContext, innerContext->server_context()->config())) {
			return;
		}
		const DaemonHealth health =
			innerContext->server_context()->daemon_health();
		const char* daemon_init_status = DaemonInitStatusToken(health,
			health == DaemonHealth::kReady &&
			innerContext->server_context()->daemon_adapter()->
				VolumeUnavailable());
		if (daemon_init_status == nullptr) {
			return;
		}
		IHttpResponse* response = pHttpContext->GetResponse();
		if (response == nullptr) {
			return;
		}
		response->SetHeader("X-Pagespeed-Init-Status", daemon_init_status,
			(USHORT)strlen(daemon_init_status), true);
		// The header is internal state and must never reach a visitor
		// through a cache.  In this state IPRO is off, so a static file
		// takes the "no recorder, no html" bail further down BEFORE the
		// HTML path's own DisableKernelCache, and http.sys caches a
		// static file hit twice within ten seconds by default: a cached
		// copy would hand the header to every later visitor, with no way
		// to invalidate it and long past recovery.  The user (output)
		// cache policy is disarmed the same way, for output-cache
		// profiles.  Local request, degraded verdict only, so the cost
		// is nil.
		response->DisableKernelCache();
		auto cache_policy = response->GetCachePolicy();
		if (cache_policy != nullptr) {
			auto user_cache = cache_policy->GetUserCachePolicy();
			if (user_cache != nullptr) {
				user_cache->Policy = HttpCachePolicyNocache;
			}
		}
	}
	namespace RequestRouting {
		enum Response {
			kError,
			kNotUnderstood,
			kStaticContent,
			kInvalidUrl,
			kPagespeedDisabled,
			kBeacon,
			kStatistics,
			kGlobalStatistics,
			kConsole,
			kMessages,
			kAdmin,
			kCachePurge,
			kGlobalAdmin,
			kPagespeedSubrequest,
			kNotHeadOrGet,
			kErrorResponse,
			kResource,
		};
	}  // namespace RequestRouting


	// Set us up for processing a request.  Creates a request context and determines
	// which handler should deal with the request.
	RequestRouting::Response ps_route_request(IN IHttpContext* pHttpContext,
		IisModuleRequestContext* request_context,
		bool is_resource_fetch) {
		auto inner_context = request_context->GetInnerContext();
		IisServerContext* server_context = inner_context->server_context();
		if (!server_context->global_options()->enabled()) {
			// Not enabled for this server block.
			return RequestRouting::kPagespeedDisabled;
		}

		//if (r->err_status != 0) {
		//	return RequestRouting::kErrorResponse;
		//}

		// TODO(oschaaf): was via determine_url
		GoogleString url_string(inner_context->url());
		GoogleUrl url(url_string);;

		if (!url.IsWebValid()) {
			//ngx_log_error(NGX_LOG_ERR, r->connection->log, 0, "invalid url");

			// Let nginx deal with the error however it wants; we will see a NULL ctx in
			// the body filter or content handler and do nothing.
			return RequestRouting::kInvalidUrl;
		}
		StringPiece user_agent = StringPiece(pHttpContext->GetRequest()->GetHeader("User-Agent"));
		if (user_agent.find(kModPagespeedSubrequestUserAgent) != user_agent.npos) {
			return RequestRouting::kPagespeedSubrequest;
		}
		else if (
			url.PathSansLeaf() == dynamic_cast<IisRewriteDriverFactory*>(
			server_context->factory())->static_asset_prefix()) {
			return RequestRouting::kStaticContent;
		}

		const IisRewriteOptions* global_options = server_context->config();

		StringPiece path = url.PathSansQuery();
		auto stat_path = global_options->statistics_path();
		if (StringCaseEqual(path, global_options->statistics_path())) {
			return RequestRouting::kStatistics;
		}
		else if (StringCaseEqual(path, global_options->global_statistics_path())) {
			return RequestRouting::kGlobalStatistics;
		}
		else if (StringCaseEqual(path, global_options->console_path())) {
			return RequestRouting::kConsole;
		}
		else if (StringCaseEqual(path, global_options->messages_path())) {
			return RequestRouting::kMessages;
		}
		else if (
			// The admin handlers get everything under a path (/path/*) while all the
			// other handlers only get exact matches (/path).  So match all paths
			// at or below the handler path (at a '/' boundary).
			IisAdminPathMatches(path, global_options->admin_path())) {
			return RequestRouting::kAdmin;
		}
		else if (IisAdminPathMatches(path, global_options->global_admin_path())) {
			return RequestRouting::kGlobalAdmin;
		}
		else if (IsPurgeRequest(pHttpContext->GetRequest()->GetHttpMethod(),
			global_options->enable_cache_purge(),
			global_options->purge_method())) {
			return RequestRouting::kCachePurge;
		}

		const GoogleString* beacon_url;
		if (pHttpContext->GetRequest()->GetRawHttpRequest()->pSslInfo != nullptr) {
			beacon_url = &(global_options->beacon_url().https);
		}
		else {
			beacon_url = &(global_options->beacon_url().http);
		}

		if (url.PathSansQuery() == StringPiece(*beacon_url)) {
			return RequestRouting::kBeacon;
		}

		return RequestRouting::kResource;
	}

	const char* SyncReadPostBody(IN IHttpContext* pHttpContext)
	{
		static const off_t kMaxPostSizeBytes = 131072;
		DWORD cbBytesReceived = 0;
		DWORD pos = 0;
		DWORD bufferSize = kMaxPostSizeBytes;
		void * pvRequestBody = pHttpContext->AllocateRequestMemory(kMaxPostSizeBytes + 1); //+1 for \0

		if (nullptr == pvRequestBody)
		{
			OutputDebugStringA("failed to allocate request memory for the post body");
			DCHECK(false);
			return nullptr;
		}
		while (pHttpContext->GetRequest()->GetRemainingEntityBytes() != 0)
		{
			if (bufferSize == 0)
			{
				OutputDebugStringA("beacon post too large, bailing out");
				//DCHECK(false);
				return nullptr;
			}
			HRESULT hr = pHttpContext->GetRequest()->ReadEntityBody(
				((char *)pvRequestBody) + pos, bufferSize, false, &cbBytesReceived, nullptr);


			if (FAILED(hr))
			{
				// End of data is okay.
				if (ERROR_HANDLE_EOF != (hr & 0x0000FFFF))
				{
					OutputDebugStringA("failed to allocate request memory for the post body");
					DCHECK(false);
					return nullptr;
				}
				pos += cbBytesReceived;
				break;
			}
			bufferSize -= cbBytesReceived;
			pos += cbBytesReceived;

		}


		((char*)pvRequestBody)[pos] = 0;

		return (const char*)pvRequestBody;
	}

	// Whether the admin-style page for `response_category` may be served to this
	// request: local requests, plus hosts on the matching *Domains allowlist.
	static bool AdminPageAccessAllowed(bool is_local,
		RequestRouting::Response response_category, const GoogleUrl& url,
		const IisRewriteOptions* options)
	{
		const FastWildcardGroup* domains = &options->admin_domains();
		switch (response_category) {
		case RequestRouting::kStatistics:
			domains = &options->statistics_domains();
			break;
		case RequestRouting::kGlobalStatistics:
			domains = &options->global_statistics_domains();
			break;
		case RequestRouting::kConsole:
			domains = &options->console_domains();
			break;
		case RequestRouting::kMessages:
			domains = &options->messages_domains();
			break;
		case RequestRouting::kGlobalAdmin:
			domains = &options->global_admin_domains();
			break;
		default:
			break;
		}
		bool allowlist_configured = !domains->empty();
		bool host_on_allowlist = allowlist_configured &&
			domains->Match(url.Host().as_string(), false /* default deny */);
		return IisAdminAccessAllowed(INFO_URLS_LOCAL_ONLY, is_local,
			allowlist_configured, host_on_allowlist);
	}

	// Maps a RequestRouting category that is served as an admin/statistics
	// handler to the AdminHandlerFamily + URL handler name the shared exposure
	// warning (WarnIfNonLoopbackAdminAccess) uses. kCachePurge is ruled to the
	// admin family: purge lives under /pagespeed_admin's authority, not its
	// own family. Anything else falls back to kAdmin/"pagespeed_admin"
	// defensively; only the admin/statistics/console/messages/purge
	// categories are expected to reach here.
	static AdminHandlerFamily AdminFamilyFor(RequestRouting::Response response_category, const char** handler_name)
	{
		switch (response_category) {
		case RequestRouting::kStatistics:
			*handler_name = "pagespeed_statistics";
			return AdminHandlerFamily::kStatistics;
		case RequestRouting::kGlobalStatistics:
			*handler_name = "pagespeed_global_statistics";
			return AdminHandlerFamily::kGlobalStatistics;
		case RequestRouting::kConsole:
			*handler_name = "pagespeed_console";
			return AdminHandlerFamily::kConsole;
		case RequestRouting::kMessages:
			*handler_name = "pagespeed_message";
			return AdminHandlerFamily::kMessages;
		case RequestRouting::kGlobalAdmin:
			*handler_name = "pagespeed_global_admin";
			return AdminHandlerFamily::kGlobalAdmin;
		case RequestRouting::kAdmin:
		case RequestRouting::kCachePurge:
		default:
			*handler_name = "pagespeed_admin";
			return AdminHandlerFamily::kAdmin;
		}
	}

	REQUEST_NOTIFICATION_STATUS
		IisHttpModule::OnBeginRequest(IN IHttpContext * pHttpContext, IN IHttpEventProvider * pProvider)
	{
		UNREFERENCED_PARAMETER(pProvider);
		IHttpRequest* request = pHttpContext->GetRequest();
		StringPieceVector if_none_match, if_modified_since;
		USHORT length = 0;
		PCSTR value = request->GetHeader(HttpAttributes::kIfNoneMatch, &length);
		if (value != nullptr && length > 0) {
			if_none_match.push_back(StringPiece(value, length));
		}
		length = 0;
		value = request->GetHeader(HttpAttributes::kIfModifiedSince, &length);
		if (value != nullptr && length > 0) {
			if_modified_since.push_back(StringPiece(value, length));
		}
		if (StashClientConditionals(if_none_match, if_modified_since,
		                            &client_conditionals_)) {
			// Both are removed or the request goes no further: a module tag
			// must never reach a handler.  Only a field that is present is
			// deleted.
			if (FAILED(request->DeleteHeader(HttpAttributes::kIfNoneMatch)) ||
			    (!if_modified_since.empty() &&
			     FAILED(request->DeleteHeader(HttpAttributes::kIfModifiedSince)))) {
				pHttpContext->GetResponse()->SetStatus(500, "Internal Server Error");
				return RQ_NOTIFICATION_FINISH_REQUEST;
			}
		}
		return RQ_NOTIFICATION_CONTINUE;
	}

	// For a request the module steps aside from before it keeps any state for
	// it.  The send notification never sees such a request, so this is the
	// only place its answer can be kept out of IIS's response caches: an HTML
	// page IIS answers plain here (an If-Range request without a Range, a
	// Range in a unit IIS does not serve, ...) would otherwise be handed by
	// HTTP.sys or the output cache to every later visitor of the URL, without
	// the module.  A 206 is never cached, so this costs nothing there.
	static REQUEST_NOTIFICATION_STATUS LeaveToIisUncached(IHttpContext* pHttpContext)
	{
		DisarmResponseCaches(pHttpContext->GetResponse());
		return RQ_NOTIFICATION_CONTINUE;
	}

	REQUEST_NOTIFICATION_STATUS
		IisHttpModule::OnResolveRequestCache(IN IHttpContext * pHttpContext, IN IHttpEventProvider * pProvider)
	{
		// Counts this thread as inside the module for the whole handler.
		ModuleEntry<IisProcessContext> whole_handler;
		if (!whole_handler.entered()) {
			return LeaveToIisUncached(pHttpContext);
		}
		if (!has_own_iispeed_config(pHttpContext))
		{
			log(pHttpContext, "no configuration - bail");
			return RQ_NOTIFICATION_CONTINUE;
		}
		if (!pHttpContext->GetConnection()->IsConnected()) {
			log(pHttpContext, "Connection not connected - bail");
			return LeaveToIisUncached(pHttpContext);
		}


		auto checkContext = pHttpContext;
		while (checkContext) // if we have a context here we will bail
		{
			auto container = checkContext->GetModuleContextContainer();
			if (container)
			{
				auto currentModuleContext = container->GetModuleContext(module_creator_->module_id());
				if (currentModuleContext)
					return RQ_NOTIFICATION_CONTINUE;
			}
			checkContext = checkContext->GetParentContext();
		} 

		auto ret = OnBeginRequestPageSpeed(pHttpContext, pProvider);
		if (ret == RQ_NOTIFICATION_PENDING)
			return ret;
		if (!IisModuleRequestContext::GetRequestContext(pHttpContext))
		{
			auto container = pHttpContext->GetModuleContextContainer();
			if (container)
			{
				container->SetModuleContext(new IisModuleRequestContext(), module_creator_->module_id());
			}
		}
		return ret;
	}



// `count` UTF-16 units of `data` as UTF-8 in *out.  False, with *out
// cleared, for an empty input or one the conversion refuses; with
// WC_ERR_INVALID_CHARS in `flags` an unpaired surrogate is refused rather
// than read as U+FFFD.
static bool IisWideToUtf8(const wchar_t* data, size_t count, DWORD flags,
                          GoogleString* out) {
  out->clear();
  if (data == nullptr || count == 0) {
    return false;
  }
  const int len = WideCharToMultiByte(CP_UTF8, flags, data,
                                      static_cast<int>(count), nullptr, 0,
                                      nullptr, nullptr);
  if (len <= 0) {
    return false;
  }
  out->assign(len, '\0');
  if (WideCharToMultiByte(CP_UTF8, flags, data, static_cast<int>(count),
                          &(*out)[0], len, nullptr, nullptr) != len) {
    out->clear();
    return false;
  }
  return true;
}

// The decoded path IIS routes the request on, as UTF-8 without query: the
// one kept beside X-PRISTINE-URL before any module could change the request,
// else the request's own.
static GoogleString IisRoutedPath(IHttpContext* http_context) {
  PCWSTR wide = nullptr;
  DWORD wide_len = 0;
  std::wstring path;
  if (SUCCEEDED(http_context->GetRootContext()->GetServerVariable(
          "X-PRISTINE-PATH", &wide, &wide_len)) &&
      wide != nullptr) {
    path.assign(wide);
  } else {
    const HTTP_REQUEST* raw =
        http_context->GetRootContext()->GetRequest()->GetRawHttpRequest();
    if (raw == nullptr || raw->CookedUrl.pAbsPath == nullptr) {
      return GoogleString();
    }
    path.assign(raw->CookedUrl.pAbsPath,
                raw->CookedUrl.AbsPathLength / sizeof(WCHAR));
  }
  GoogleString utf8;
  IisWideToUtf8(path.data(), path.size(), 0, &utf8);
  return utf8;
}

// The request target as the client sent it: the one kept before any module
// could change the request, else the request's own.  Empty when neither can
// be read.
static GoogleString IisSentTarget(IHttpContext* http_context) {
  PCWSTR pristine = nullptr;
  DWORD pristine_length = 0;
  GoogleString target;
  if (SUCCEEDED(http_context->GetRootContext()->GetServerVariable(
          kIisPristineTargetVariable, &pristine, &pristine_length)) &&
      IisPristineTarget(pristine, pristine_length, &target)) {
    return target;
  }
  const HTTP_REQUEST* raw =
      http_context->GetRootContext()->GetRequest()->GetRawHttpRequest();
  if (raw == nullptr || raw->pRawUrl == nullptr || raw->RawUrlLength == 0) {
    return GoogleString();
  }
  return GoogleString(raw->pRawUrl, raw->RawUrlLength);
}

// In-place optimization keys its lookups and recordings on the URL the
// module parsed; IIS routed the request, matched its <location> sections
// and applied request filtering on its own decoded reading of the path.  An
// entry is only right when both name the same path, and the request target
// as sent spells it the way the module keys it.  `iis_path` receives IIS's
// reading.
static bool IisInPlaceUrlAgreesForRequest(IHttpContext* http_context,
                                          const GoogleUrl& url,
                                          GoogleString* iis_path) {
  *iis_path = IisRoutedPath(http_context);
  return !iis_path->empty() &&
         IisInPlaceRequestAgrees(*iis_path, IisSentTarget(http_context),
                                 url.PathSansQuery());
}

// Whether IIS still executes the request under the path and query it routed
// it on: a response to a request URL Rewrite sent to another path, or gave
// another query, is not recorded in place (IisInPlaceRecordUrlKept).  The
// query kept at arrival must be readable.
static bool IisInPlaceRecordAllowed(IHttpContext* http_context) {
  const HTTP_REQUEST* raw = http_context->GetRequest()->GetRawHttpRequest();
  if (raw == nullptr || raw->CookedUrl.pAbsPath == nullptr) {
    return false;
  }
  PCWSTR routed_query = nullptr;
  DWORD routed_query_len = 0;
  std::wstring routed_query_wide;
  if (FAILED(http_context->GetRootContext()->GetServerVariable(
          "X-PRISTINE-QUERY", &routed_query, &routed_query_len)) ||
      routed_query == nullptr ||
      !IisPristineQuery(routed_query, wcslen(routed_query),
                        &routed_query_wide)) {
    return false;
  }
  GoogleString routed_query_utf8;
  IisWideToUtf8(routed_query_wide.data(), routed_query_wide.size(), 0,
                &routed_query_utf8);
  GoogleString current_path;
  IisWideToUtf8(raw->CookedUrl.pAbsPath,
                raw->CookedUrl.AbsPathLength / sizeof(WCHAR), 0, &current_path);
  GoogleString current_query;
  if (raw->CookedUrl.pQueryString != nullptr) {
    IisWideToUtf8(raw->CookedUrl.pQueryString,
                  raw->CookedUrl.QueryStringLength / sizeof(WCHAR), 0,
                  &current_query);
  }
  return IisInPlaceRecordUrlKept(IisRoutedPath(http_context),
                                 routed_query_utf8, current_path,
                                 current_query);
}

// The IIS site id of the site that admitted the request; 0 without one.
static uint32_t RequestIisSiteId(IHttpContext* http_context) {
  IHttpSite* site = http_context->GetSite();
  return site != nullptr ? site->GetSiteId() : 0;
}

static bool ServeFromIisDaemonSubstrate(IHttpContext* http_context,
                                        IisInnerRequestContext* request_context,
                                        const RewriteOptions* options) {
  IisServerContext* server_context = request_context->server_context();
  RewriteStats* stats = server_context->rewrite_stats();

  // The single construction site, asked the way the record arm asks its own:
  // null unless the daemon owns the in-place cache for this site AND this
  // worker process has a usable handle on its volume.
  // Exactly one class per response reaches the peer's serve-stats mapping,
  // this function being the only place that knows the whole outcome -- a
  // fall-through included, which is a classified serve of origin bytes and
  // not the absence of one.
  DaemonServeStats* serve_stats = server_context->daemon_serve_stats();

  // The reader is obtained through the factory that OPENS the volume if this
  // process has not yet: an IIS request thread may block, as Apache's does,
  // and the alternative accessor exists for ports whose serve runs on an
  // event loop.
  std::unique_ptr<DaemonServeReader> reader(
      MakeDaemonServeReaderIfReady(server_context->daemon_adapter()));
  if (reader == nullptr) {
    // Reaching this at all means the daemon owns the site, so a null reader
    // is not "no daemon configured": it is this worker process having no
    // usable handle on the volume. Counted and said, or a dead volume would
    // be indistinguishable from no traffic.
    server_context->message_handler()->Message(
        kInfo,
        "in-place serve: no usable handle on the optimizer's cache "
        "volume in this worker process: %s",
        request_context->gurl()->spec_c_str());
    if (serve_stats != nullptr) {
      serve_stats->Record(kPsServeClassOriginalSkew);
    }
    stats->ipro_daemon_fallthrough()->Add(1);
    return false;
  }

  // The client directives that change nothing (IgnoreClientDirectives), as
  // the configuration has them for the request's path.
  if (options != nullptr) {
    reader->set_ignored_client_directives(options->ignored_client_directives());
  }
  const IisRewriteOptions* iis_options = server_context->config();
  // InPlaceCorsGuard: a CORS request is not answered from the volume.
  reader->set_cors_guard(iis_options == nullptr ||
                         iis_options->in_place_cors_guard());
  // An entry an admin purge covers is not served.
  reader->set_purge_fence(server_context->file_purge_fence());
  // Lets the arm notice, while it serves a stored original, that the URL's
  // optimized copy has gone missing (DaemonServeDecision::lost_optimized_copy).
  // The limiter is this process's own: one look per URL per window, however
  // many requests and threads serve it.
  reader->set_heal_notify_limiter(ProcessDaemonHealNotifyLimiter());

  // The site of the IIS site that admitted the request, from its server
  // context's fragment (set per IIS site in GetServerContext); "" when the
  // request's site is not the one the context was created for.
  const GoogleString site = IisRequestSiteId(
      RequestIisSiteId(http_context),
      request_context->process_context()->site_id(),
      server_context->global_options()->cache_fragment());
  DaemonServeRequest serve_request;
  BuildDaemonServeRequest(http_context, *request_context->gurl(), site,
                          &serve_request);
  // A file that a page names with an integrity hash is not changed.
  bool vary_on_origin;
  reader->set_original_only(server_context->MustServeOriginal(
      *request_context->gurl(), serve_request.origin,
      serve_request.sec_fetch_site, &vary_on_origin));
  reader->set_vary_on_origin(vary_on_origin);
  const DaemonServeDecision decision =
      reader->Serve(serve_request, server_context->timer()->NowMs() / 1000);

  if (serve_stats != nullptr) {
    serve_stats->Record(decision.serve_class);
  }
  if (decision.client_reload_ignored) {
    stats->client_directives_ignored()->Add(1);
  }

  if (decision.verdict == DaemonServeVerdict::kFallThrough) {
    // The request goes to the origin and, on a GET, to the record arm. An
    // age-expired variant also sends the origin-refreshed sentinel, below;
    // the fallback re-notify belongs to the served path further down.
    // Routine fall-throughs are not logged per request: HTML never has an
    // entry in steady state (nothing records it), so it arrives as no-entry,
    // and a stale HTML entry is declined as html-classic-chain.
    if (decision.reason != daemon_serve_reason::kHtmlClassicChain &&
        decision.reason != daemon_serve_reason::kNoEntry) {
      server_context->message_handler()->Message(
          kInfo,
          "in-place serve: the optimizer worker's cache had no answer (serve "
          "class %d) for %s",
          decision.serve_class, request_context->gurl()->spec_c_str());
    }
    stats->ipro_daemon_fallthrough()->Add(1);
    // AN AGE-EXPIRED VARIANT IS THE ONE FALL-THROUGH THE WORKER CANNOT HEAL
    // BY ITSELF. The request now goes to the origin and is recorded again,
    // and that record notifies the worker -- which answers its own
    // notification "already processed", because the URL was optimized once
    // and nothing in the expiry lifecycle clears that. The variant would be
    // declined on freshness on every request from then on. The sentinel is
    // the worker's heal for exactly this transition, so it is sent before
    // the record it precedes.
    //
    // Asked only when the decision says there is something to ask for: the
    // option context is not free, and an ordinary cold miss must not pay for
    // it. A configuration that cannot be named asks for nothing, as on the
    // record side.
    if (decision.stale_variant_expired_by_age) {
      DaemonAdapter* adapter = server_context->daemon_adapter();
      GoogleString option_context, option_signature;
      if (adapter != nullptr && adapter->abi() != nullptr &&
          options != nullptr &&
          OptionContext::Compute(*options, &option_context,
                                 &option_signature) ==
              OptionContextStatus::kOk) {
        DaemonServeOriginRefreshedNotify(
            *adapter->abi(), adapter->socket_path(), serve_request, decision,
            option_context, option_signature,
            stats->ipro_daemon_refresh_notified(),
            stats->ipro_daemon_refresh_notify_failed());
      }
    }
    return false;
  }

  const bool head_request =
      StringCaseEqual(http_context->GetRequest()->GetHttpMethod(), "HEAD");
  IisServeResponse response;
  ComposeIisServeResponse(
      decision,
      IisCompressibleMediaType(ServeCompressorMediaType(decision, nullptr)),
      head_request, &response);

  // The body is copied out of the peer's result before the reader goes -- the
  // decision points into memory the READER owns -- and into request memory,
  // not this frame: the write below hands the buffer to IIS, which may still
  // be reading it when this function has returned, and every other write path
  // on this port allocates the same way.
  char* body = nullptr;
  const size_t body_size = response.has_body ? response.body.size() : 0;
  if (response.has_body && body_size > 0) {
    body = static_cast<char*>(http_context->AllocateRequestMemory(
        static_cast<DWORD>(body_size)));
    if (body == nullptr) {
      // Nothing has been written yet, so the request can still go to the
      // origin and be recorded: decline rather than answer with nothing.
      stats->ipro_daemon_fallthrough()->Add(1);
      return false;
    }
    memcpy(body, response.body.data(), body_size);
  }
  reader.reset();

  // Set before a byte goes out: the send notification runs on this same
  // stack, and it must not take this response for one of its own.
  request_context->set_leave(true);

  IHttpResponse* iis_response = http_context->GetResponse();
  // A body this module produced must never be cached by IIS: it would be
  // handed to every client for its lifetime with no way to invalidate it.
  DisarmResponseCaches(iis_response);
  iis_response->SetStatus(
      static_cast<USHORT>(response.status),
      response.status == 304 ? "Not Modified" : "OK");
  for (size_t i = 0; i < response.headers.size(); ++i) {
    const GoogleString& name = response.headers[i].first;
    const GoogleString& value = response.headers[i].second;
    iis_response->SetHeader(name.c_str(), value.c_str(),
                            static_cast<USHORT>(value.size()), TRUE);
  }
  if (response.status != 304) {
    // The module's own header, as the classic path states it: without it a
    // response this module answered is indistinguishable from one the server
    // produced, for an operator and for the loop check alike.
    const GoogleString version = options->EffectiveXHeaderValue();
    if (!version.empty()) {
      iis_response->SetHeader(kPageSpeedHeader, version.c_str(),
                              static_cast<USHORT>(version.size()), TRUE);
    }
    GoogleString length =
        IntegerToString(static_cast<int>(response.content_length));
    iis_response->SetHeader(HttpAttributes::kContentLength, length.c_str(),
                            static_cast<USHORT>(length.size()), TRUE);
  }
  if (response.has_body && body != nullptr) {
    WriteResponseMessage(http_context, body, body_size, true);
  }
  // The peer measures its saving on the bytes that actually went out, so a
  // hit is recorded on the body legs only, and only for an entry the worker
  // produced with an origin length to measure against.
  if (serve_stats != nullptr && response.has_body &&
      decision.serve_class == kPsServeClassOptimized &&
      decision.worker_processed && decision.origin_content_length != 0) {
    // A serve is attributed to a host name only when the site's
    // configuration vouches for it.  This port does not read its sites'
    // bound host names yet, so it supplies none: the serve is recorded
    // without a host and counts under "other" -- never under a Host value a
    // visitor chose.  The entry was looked up for the request's host.
    serve_stats->RecordHit(decision.ps_content_type,
                           decision.origin_content_length, body_size,
                           decision.stored_mask,
                           VouchedServeHost(serve_request.hostname,
                                            ConfiguredHostNames()));
  }
  // One answered request, counted once by the shared rule: an optimized
  // variant moves ipro_daemon_served and its per-class split, the stored
  // original's bytes move ipro_daemon_served_original.  A 200, a 304 and a
  // HEAD alike, and the three counters cover every in-place-eligible
  // request between them.
  // The sizes of an optimized response are counted by the same call, for a
  // GET that was answered with the whole body.
  DaemonServeSent sent;
  sent.get_request =
      StringCaseEqual(http_context->GetRequest()->GetHttpMethod(), "GET");
  sent.body_sent = sent.get_request && response.has_body;
  sent.body_size = body_size;
  // By length, as this module's other Range test: an absent header may be
  // returned as an empty string.
  sent.range_request =
      StringPiece(http_context->GetRequest()->GetHeader("Range")).length() > 0;
  sent.user_agent = serve_request.user_agent;
  RecordDaemonServeCounters(stats, decision, sent);

  // A FALLBACK HIT IS SERVED -- and it is also ANSWERED. The serve recorded
  // nothing, so without this nothing would ever ask the worker for the
  // variant this client's capabilities actually name, and the family would
  // converge on the viewport, density and Save-Data axes only if a miss
  // happened to come first. One notification, fire and forget; the arm's
  // helper owns the re-check, the flag gate and the carve-out, and moves the
  // two counters on send outcomes only -- so a suppression moves neither and
  // a dead socket reads as the failure counter climbing.
  if (decision.fallback_hit) {
    DaemonAdapter* adapter = server_context->daemon_adapter();
    GoogleString option_context, option_signature;
    if (adapter != nullptr && adapter->abi() != nullptr && options != nullptr &&
        OptionContext::Compute(*options, &option_context, &option_signature) ==
            OptionContextStatus::kOk) {
      DaemonServeFallbackRenotify(
          *adapter->abi(), adapter->socket_path(), serve_request, decision,
          option_context, option_signature,
          stats->ipro_daemon_fallback_notified(),
          stats->ipro_daemon_fallback_notify_failed());
    }
  }
  // A LOST OPTIMIZED COPY WAS SERVED AS THE ORIGINAL -- and is ASKED FOR.
  // The stored original is a correct answer and the response above is
  // unchanged by this. But a stored-original serve records nothing, and the
  // URL's entry still looks optimized, so nothing else would ask the worker
  // to write the optimized copy again until the stored original expired.
  // One notification, fire and forget; the arm's limiter has already held it
  // to about once per URL per window. The same single ask answers an original
  // recorded while the worker was down (renotify_original_only). Counted on
  // send outcomes only, as the fallback re-notify above.
  if (decision.lost_optimized_copy || decision.renotify_original_only) {
    DaemonAdapter* adapter = server_context->daemon_adapter();
    GoogleString option_context, option_signature;
    if (adapter != nullptr && adapter->abi() != nullptr && options != nullptr &&
        OptionContext::Compute(*options, &option_context, &option_signature) ==
            OptionContextStatus::kOk) {
      DaemonServeLostCopyNotify(
          *adapter->abi(), adapter->socket_path(), serve_request, decision,
          option_context, option_signature, stats->ipro_daemon_heal_notified(),
          stats->ipro_daemon_heal_notify_failed());
    }
  }
  return true;
}

	// IIS frees a stored module context through CleanupStoredContext() when
	// the request ends, but only once SetModuleContext() has taken the context
	// over. CreateRequestContext() takes the parsed URL over only when it
	// returns a context; on failure the URL stays with the caller. Every
	// return between those two calls must therefore free what it still owns
	// through this one path: the request context when one was built (with it
	// the inner context, the parsed URL and the claimed process-context
	// reference), and just the parsed URL when there is none.
	static void FreeUnstoredRequestState(IisModuleRequestContext* ctx, GoogleUrl* gurl)
	{
		if (ctx != nullptr) {
			// The same free path IIS runs for a stored context.
			ctx->CleanupStoredContext();
		}
		else {
			delete gurl;
		}
	}

	// Drops a base fetch that was created but never handed to PSOL
	// (InitiatePropertyCacheLookup / CreateNewProxyFetch): at that point the
	// request context's pointer and the completion reference are still its
	// only two holders (IisBaseFetch starts at two references), so dropping it
	// releases both. Never `delete` the fetch directly: the day earlier code
	// hands it to PSOL or takes another reference first, a direct delete
	// turns into a use-after-free while the refcount path stays correct.
	static void DropUnstartedBaseFetch(IisInnerRequestContext* innerContext)
	{
		IisBaseFetch* base_fetch = innerContext->base_fetch();
		innerContext->set_base_fetch(nullptr);
		if (base_fetch != nullptr) {
			base_fetch->ReleaseRef();
			base_fetch->ReleaseRef();
		}
	}

	// DaemonHtmlCache: the request target as the client sent it, path and
	// query, with the scheme and authority of an absolute-form target taken
	// off (the policy reads a path).
	static GoogleString IisRawRequestTarget(const HTTP_REQUEST* raw)
	{
		if (raw == nullptr || raw->pRawUrl == nullptr || raw->RawUrlLength == 0) {
			return "/";
		}
		StringPiece target(raw->pRawUrl, raw->RawUrlLength);
		if (target[0] != '/') {
			const size_t scheme_end = target.find("://");
			const size_t path_start = scheme_end == StringPiece::npos
				? StringPiece::npos
				: target.find('/', scheme_end + 3);
			if (path_start == StringPiece::npos) {
				return "/";
			}
			target.remove_prefix(path_start);
		}
		return target.as_string();
	}

	// DaemonHtmlCache: every request header line as http.sys parsed it, for
	// the request guard (C API 1.15).  The names of the known headers are
	// the request's HTTP_HEADER_ID order.
	static void IisRequestHeaderLines(const HTTP_REQUEST* raw,
	                                  DaemonHtmlHeaderLines* lines)
	{
		static const char* const kKnownRequestHeaders[] = {
			"Cache-Control", "Connection", "Date", "Keep-Alive", "Pragma",
			"Trailer", "Transfer-Encoding", "Upgrade", "Via", "Warning",
			"Allow", "Content-Length", "Content-Type", "Content-Encoding",
			"Content-Language", "Content-Location", "Content-MD5",
			"Content-Range", "Expires", "Last-Modified", "Accept",
			"Accept-Charset", "Accept-Encoding", "Accept-Language",
			"Authorization", "Cookie", "Expect", "From", "Host", "If-Match",
			"If-Modified-Since", "If-None-Match", "If-Range",
			"If-Unmodified-Since", "Max-Forwards", "Proxy-Authorization",
			"Referer", "Range", "TE", "Translate", "User-Agent"};
		if (raw == nullptr) return;
		const HTTP_REQUEST_HEADERS& headers = raw->Headers;
		size_t known =
			sizeof(kKnownRequestHeaders) / sizeof(kKnownRequestHeaders[0]);
		if (known > static_cast<size_t>(HttpHeaderRequestMaximum)) {
			known = static_cast<size_t>(HttpHeaderRequestMaximum);
		}
		for (size_t i = 0; i < known; ++i) {
			const HTTP_KNOWN_HEADER& h = headers.KnownHeaders[i];
			if (h.pRawValue == nullptr) continue;
			lines->emplace_back(kKnownRequestHeaders[i],
				GoogleString(h.pRawValue, h.RawValueLength));
		}
		for (USHORT i = 0; i < headers.UnknownHeaderCount &&
		                   headers.pUnknownHeaders != nullptr; ++i) {
			const HTTP_UNKNOWN_HEADER& h = headers.pUnknownHeaders[i];
			if (h.pName == nullptr) continue;
			lines->emplace_back(GoogleString(h.pName, h.NameLength),
				h.pRawValue == nullptr
					? GoogleString()
					: GoogleString(h.pRawValue, h.RawValueLength));
		}
	}

	// DaemonHtmlCache: the URL the request executes now: its cooked
	// absolute path and query (which IHttpRequest::SetUrl, as URL Rewrite
	// calls it, updates), each as UTF-8 behind its length ("<n>:<path>" then
	// "<n>:<query>"), so a decoded "?" in the path never reads as a query.
	// Empty when it cannot be read, or holds a lone surrogate: the request
	// is then neither stored nor served.
	static GoogleString IisCookedTarget(IHttpContext* http_context)
	{
		const HTTP_REQUEST* raw = http_context->GetRequest()->GetRawHttpRequest();
		if (raw == nullptr || raw->CookedUrl.pAbsPath == nullptr) {
			return GoogleString();
		}
		GoogleString path;
		if (!IisWideToUtf8(raw->CookedUrl.pAbsPath,
				raw->CookedUrl.AbsPathLength / sizeof(WCHAR),
				WC_ERR_INVALID_CHARS, &path)) {
			return GoogleString();
		}
		GoogleString query;
		if (raw->CookedUrl.pQueryString != nullptr &&
			raw->CookedUrl.QueryStringLength > 0 &&
			!IisWideToUtf8(raw->CookedUrl.pQueryString,
				raw->CookedUrl.QueryStringLength / sizeof(WCHAR),
				WC_ERR_INVALID_CHARS, &query)) {
			return GoogleString();
		}
		return StrCat(IntegerToString(static_cast<int>(path.size())), ":", path,
			IntegerToString(static_cast<int>(query.size())), ":", query);
	}

	// Classifies the request once (IisInnerRequestContext::agent_class_slot)
	// from the User-Agent value as IIS holds it (HTTP.sys may have joined
	// repeated lines with ", ", which is not a token boundary).  IIS has no
	// signature verifier here.
	static void ResolveIisAgentClass(IHttpContext* http_context,
		IisInnerRequestContext* inner) {
		DaemonHtmlAgentClassSlot* slot = inner->agent_class_slot();
		if (slot->resolved()) return;
		USHORT ua_length = 0;
		PCSTR ua = http_context->GetRequest()->GetHeader(HttpHeaderUserAgent, &ua_length);
		slot->Resolve(ua == nullptr ? StringPiece() : StringPiece(ua, ua_length),
			DaemonHtmlAgentSignature::kNone);
	}

	// AgentClassCounters: counts the request once by agent class when its
	// response is an HTML page, a 200 of an HTML type, that the module
	// handles: OnSendResponse calls it only for a GET or POST (never a HEAD)
	// once the request's options say PageSpeed is on, so `pagespeed off`
	// counts nothing.  Counting only: no HTML cache engine, copy or decision
	// log is needed.  Counts are per worker process, as every IIS statistic
	// is.
	static void CountIisAgentClassPage(IHttpContext* http_context,
		IisInnerRequestContext* inner) {
		IisServerContext* sc = inner->server_context();
		const DaemonHtmlAgentClassCounters* counters =
			sc == nullptr ? nullptr : sc->agent_class_counters();
		if (counters == nullptr || inner->agent_class_slot()->counted()) return;
		PCSTR method = http_context->GetRequest()->GetHttpMethod();
		if (method == nullptr || StringCaseEqual(method, "HEAD")) return;
		IHttpResponse* response = http_context->GetResponse();
		if (response == nullptr) return;
		USHORT status = 0;
		response->GetStatus(&status);
		if (status != 200) return;
		USHORT ct_len = 0;
		PCSTR ct = response->GetHeader(HttpHeaderContentType, &ct_len);
		if (ct == nullptr || ct_len == 0) return;
		const net_instaweb::ContentType* type =
			net_instaweb::MimeTypeToContentType(StringPiece(ct, ct_len));
		if (type == nullptr || !type->IsHtmlLike()) return;
		ResolveIisAgentClass(http_context, inner);
		inner->agent_class_slot()->CountOnce(counters);
	}

	// AgentClassCounters: counts the request once by agent class for the
	// Markdown answer the HTML cache made for it, when it counts
	// (DaemonHtmlAgentAnswerMayCount, DaemonHtmlAgentAnswerCounts: a 200 to
	// anything but a HEAD, with PageSpeed on).  Once per request, an HTML
	// page response included.
	static void CountIisAgentClassAnswer(IHttpContext* http_context,
		IisInnerRequestContext* inner, const DaemonHtmlRequestFacts& facts,
		const DaemonHtmlServeResult& result) {
		IisServerContext* sc = inner->server_context();
		const DaemonHtmlAgentClassCounters* counters =
			sc == nullptr ? nullptr : sc->agent_class_counters();
		if (counters == nullptr || !DaemonHtmlAgentAnswerMayCount(facts) ||
			!DaemonHtmlAgentAnswerCounts(result)) return;
		ResolveIisAgentClass(http_context, inner);
		inner->agent_class_slot()->CountOnce(counters);
	}

	// DaemonHtmlCache: one request, as the HTML cache engine reads it.
	// Taken after IIS authentication and authorization (at
	// RESOLVE_REQUEST_CACHE for a serve, at the send for a store), for the
	// reason the in-place recording takes its authorization fact there.
	// `options` are the request's resolved options.  `at_store` adds the
	// store's own agreement test: a request IIS handed to a handler with
	// path info after the file (PATH_INFO beyond SCRIPT_NAME) names a URL
	// the cache key does not.
	static void BuildIisDaemonHtmlFacts(IHttpContext* http_context,
	                                    IisInnerRequestContext* inner,
	                                    const RewriteOptions* options,
	                                    bool at_store,
	                                    DaemonHtmlRequestFacts* facts)
	{
		IHttpRequest* request = http_context->GetRequest();
		const HTTP_REQUEST* raw = request->GetRawHttpRequest();
		PCSTR method = request->GetHttpMethod();
		facts->method = method == nullptr ? "" : method;
		facts->scheme = (raw != nullptr && raw->pSslInfo != nullptr) ? "https" : "http";
		// The target as the client sent it, taken before any module could
		// rewrite the request.  When it cannot be read, the request is never
		// stored or served: its current target may be another module's.
		PCWSTR pristine = nullptr;
		DWORD pristine_length = 0;
		const bool pristine_read =
			SUCCEEDED(http_context->GetRootContext()->GetServerVariable(
				kIisPristineTargetVariable, &pristine, &pristine_length)) &&
			IisPristineTarget(pristine, pristine_length, &facts->path);
		if (!pristine_read) {
			facts->path = IisRawRequestTarget(raw);
		}
		// For the request guard and the cookie classes (C API 1.15): the
		// target as the client sent it, and every request header line.
		facts->raw_path = facts->path;
		facts->request_headers.clear();
		IisRequestHeaderLines(raw, &facts->request_headers);
		// The host of the URL this module keys the request on, with the
		// port the request came in on unless it is the scheme's default: the
		// URL an admin purge on this port names, so a purge finds the entry
		// on a site bound to another port.  The port is the connection's,
		// never one a request header could remove.
		facts->host = inner->gurl()->Host().as_string();
		if (facts->host.find(':') != GoogleString::npos) {
			facts->host = StrCat("[", facts->host, "]");
		}
		const int local_port = inner->local_port();
		if (local_port > 0 &&
			!(facts->scheme == "https" && local_port == 443) &&
			!(facts->scheme == "http" && local_port == 80)) {
			StrAppend(&facts->host, ":", IntegerToString(local_port));
		}
		// With RespectXForwardedProto on (the site's setting), the scheme a
		// TLS-terminating front forwards is the one the page is keyed on.
		// The host keeps the connection's port rule above, so with a back
		// end on a port other than the scheme's default the key names that
		// port too.
		facts->scheme = DaemonHtmlKeyedScheme(facts->scheme,
			facts->request_headers,
			inner->server_context()->global_options()->respect_x_forwarded_proto());
		USHORT length = 0;
		PCSTR value = nullptr;
		facts->site = IisRequestSiteId(
			RequestIisSiteId(http_context),
			inner->process_context()->site_id(),
			inner->server_context()->global_options()->cache_fragment());
		// The server and this module read the path alike, and the request
		// spells it the one way the cache keys it (iis_daemon_html_serve.h).
		GoogleString iis_path;
		facts->url_agreed = pristine_read &&
			IisInPlaceUrlAgreesForRequest(http_context, *inner->gurl(), &iis_path) &&
			IisHtmlCachePathIsCanonical(facts->path);
		if (facts->url_agreed && at_store) {
			PCWSTR script = nullptr;
			DWORD script_length = 0;
			PCWSTR path_info = nullptr;
			DWORD path_info_length = 0;
			if (SUCCEEDED(http_context->GetServerVariable("SCRIPT_NAME", &script, &script_length)) &&
				SUCCEEDED(http_context->GetServerVariable("PATH_INFO", &path_info, &path_info_length)) &&
				script != nullptr && path_info != nullptr &&
				path_info_length > script_length) {
				facts->url_agreed = false;
			}
		}
		// Every request is bound to the URL it executes after URL Rewrite,
		// read once at RESOLVE_REQUEST_CACHE (both the serve and the store
		// read that copy): a rule that sends some visitors to another URL
		// never hands them that URL's page.  An unread target is never
		// stored or served (empty_target).
		facts->internal_target = inner->daemon_html_target();
		facts->target_required = true;
		// Informational: URL Rewrite (or another module) changed the URL the
		// request executes; the pristine and the cooked path are compared
		// without their queries (one raw, one decoded, so an escaped path
		// also reads as changed).
		{
			GoogleString cooked_path;
			const HTTP_REQUEST* cooked = request->GetRawHttpRequest();
			if (cooked != nullptr && cooked->CookedUrl.pAbsPath != nullptr) {
				IisWideToUtf8(cooked->CookedUrl.pAbsPath,
					cooked->CookedUrl.AbsPathLength / sizeof(WCHAR), 0, &cooked_path);
			}
			const size_t query = facts->path.find('?');
			facts->target_rewritten = !cooked_path.empty() &&
				cooked_path != facts->path.substr(0, query);
		}
		// A module that changed the URL after RESOLVE_REQUEST_CACHE, where
		// the target was read, makes the answer come from a target the
		// stamp does not name: the store re-reads it and refuses on any
		// difference.
		if (at_store && !facts->internal_target.empty() &&
			IisCookedTarget(http_context) != facts->internal_target) {
			facts->internal = true;
			facts->internal_cause = "target_changed";
		}
		const IisAuthFacts auth = ReadIisAuthFacts(http_context);
		facts->has_authorization = auth.has_authorization_header ||
			request->GetHeader(HttpHeaderProxyAuthorization) != nullptr;
		facts->authenticated_user = auth.user_authenticated ||
			auth.has_remote_user || auth.has_client_certificate;
		facts->has_cookie = request->GetHeader("Cookie") != nullptr ||
			request->GetHeader("Cookie2") != nullptr;
		facts->cookie_lines.clear();
		{
			USHORT cookie_length = 0;
			PCSTR cookie = request->GetHeader("Cookie", &cookie_length);
			if (cookie != nullptr) {
				facts->cookie_lines.emplace_back(cookie, cookie_length);
			}
		}
		length = 0;
		value = request->GetHeader(HttpHeaderCacheControl, &length);
		if (value != nullptr) {
			facts->has_cache_control = true;
			facts->cache_control.assign(value, length);
		}
		length = 0;
		value = request->GetHeader(HttpHeaderPragma, &length);
		if (value != nullptr) {
			facts->has_pragma = true;
			facts->pragma.assign(value, length);
		}
		length = 0;
		value = request->GetHeader(HttpHeaderAccept, &length);
		if (value != nullptr) {
			facts->accept_lines.emplace_back(value, length);
		}
		// As received: IIS joins repeated lines with ", ", one list.
		length = 0;
		value = request->GetHeader(HttpHeaderAcceptEncoding, &length);
		if (value != nullptr) {
			facts->accept_encoding_lines.emplace_back(value, length);
		}
		// The conditionals as they arrived (the begin-request notification
		// may have removed a module tag from the request since).
		CopyClientConditionals(inner->client_conditionals(), facts);
		facts->agent_class = inner->agent_class();
		facts->has_if_match = request->GetHeader(HttpHeaderIfMatch) != nullptr;
		facts->has_if_unmodified_since =
			request->GetHeader(HttpHeaderIfUnmodifiedSince) != nullptr;
		facts->has_range = request->GetHeader(HttpHeaderRange) != nullptr;
		facts->has_if_range = request->GetHeader(HttpHeaderIfRange) != nullptr;
		facts->has_origin = request->GetHeader("Origin") != nullptr;
		facts->ajax_marker = IisDaemonHtmlAjaxMarker(
			[request](const char* name, StringPiece* header_value) {
				USHORT header_length = 0;
				PCSTR raw_value = request->GetHeader(name, &header_length);
				if (raw_value == nullptr) return false;
				*header_value = StringPiece(raw_value, header_length);
				return true;
			});
		if (options != nullptr) {
			facts->options_enabled_and_allowed =
				options->enabled() && options->IsAllowed(inner->gurl()->Spec());
			// The value for this request's path: read from the same options at
			// the serve point and at the store.
			facts->agent_optimize = options->agent_optimize();
			facts->ignored_client_directives =
				options->ignored_client_directives();
			if (OptionContext::Compute(*options, &facts->option_context,
				&facts->option_signature) != OptionContextStatus::kOk) {
				facts->option_context.clear();
				facts->option_signature.clear();
			}
		}
		// When the request arrived, stamped before any other module ran; this
		// context's creation, later, when that cannot be read.
		facts->capture_start_ms = inner->created_ms();
		PCWSTR start = nullptr;
		DWORD start_length = 0;
		int64 start_ms = 0;
		if (SUCCEEDED(http_context->GetRootContext()->GetServerVariable(
				kIisRequestStartVariable, &start, &start_length)) &&
			IisParseRequestStartMs(start, start_length, &start_ms) &&
			start_ms <= facts->capture_start_ms) {
			facts->capture_start_ms = start_ms;
		}
	}

	// DaemonHtmlCache: what the engine runs a store's volume work on.  An IIS
	// request thread may block, so it runs inline, on the thread that
	// releases the request.  Stateless; one per process.
	class IisDaemonHtmlInlineRunner : public DaemonHtmlPort {
	public:
		void RunBlocking(DaemonHtmlCommit commit) override { commit.Run(); }
		// A recording never emits: these are the serve's.
		bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult&, bool) override { return false; }
		void MarkNoCompress() override {}
		void RemoveClientConditionals() override {}
	};
	static IisDaemonHtmlInlineRunner iis_daemon_html_inline_runner;

	// DaemonHtmlCache: the Markdown serve's port for one request, at
	// RESOLVE_REQUEST_CACHE.  The answer is not sent from here: it is kept
	// in the main registration's module context for the final-view
	// registration, which sends it with exactly its header set after IIS's
	// own header and compression stages (iis_daemon_html_serve.h).  What
	// leaves this stage is an empty placeholder with the answer's status,
	// which no cache may store and only that registration replaces.
	class IisDaemonHtmlServePort : public DaemonHtmlPort {
	public:
		IisDaemonHtmlServePort(IHttpContext* http_context, IisInnerRequestContext* inner)
			: http_context_(http_context), inner_(inner) {}

		void RunBlocking(DaemonHtmlCommit commit) override { commit.Run(); }

		// Applied only together with the answer, in ClearAndEmitAllowlisted:
		// an answer that is not kept leaves the response's compression as
		// the server configures it.
		void MarkNoCompress() override { no_compress_ = true; }

		bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult& result, bool head) override {
			if (result.status != 200 && result.status != 304) return false;
			std::unique_ptr<IisMarkdownAnswer> answer(new IisMarkdownAnswer);
			answer->status = result.status;
			answer->headers = result.headers;
			if (!head && result.status == 200) answer->body = result.body;
			IHttpResponse* response = http_context_->GetResponse();
			if (response == nullptr) return false;
			// Nothing of the response has been made yet at this stage, so a
			// failure here leaves it as it was and the request falls through.
			// The placeholder has the answer's own status, never an error:
			// IIS takes the status for its log and its request counters
			// before the final-view send replaces the placeholder.
			const int placeholder = IisMarkdownPlaceholderStatus(*answer);
			if (placeholder == 0) return false;
			response->Clear();
			bool placed = SUCCEEDED(response->SetStatus(static_cast<USHORT>(placeholder),
				placeholder == 304 ? "Not Modified" : "OK", 0, S_OK, nullptr, TRUE));
			// Never stored and never taken for the page's HTML, should it
			// go out as it is.
			for (const auto& line : IisMarkdownPlaceholderLines()) {
				placed = placed && SUCCEEDED(response->SetHeader(line.first.c_str(),
					line.second.c_str(), static_cast<USHORT>(line.second.size()), TRUE));
			}
			if (!placed) {
				response->Clear();
				return false;
			}
			// Never kept by IIS's response caches: the answer is per client.
			DisarmResponseCaches(response);
			// Dynamic compression is IIS's last stage before the final-view
			// send; static compression never sees an answer made here.  Set
			// last, so no failure above leaves an HTML response uncompressed.
			// If it cannot be set, a compressed response is never finalised
			// (PlanIisMarkdownFinal): the client gets an error.
			if (no_compress_) {
				http_context_->SetServerVariable("IIS_EnableDynamicCompression", L"0");
			}
			inner_->set_markdown_answer(std::move(answer));
			return true;
		}

		void RemoveClientConditionals() override {}

	private:
		IHttpContext* http_context_;
		IisInnerRequestContext* inner_;
		bool no_compress_ = false;
	};

	// Whether the final-view registration marked this request when it began
	// (IisFinalViewModule::OnBeginRequest): that entry runs for the request,
	// so its send will replace a placeholder left for it.
	static bool IisFinalViewMarkedRequest(IHttpContext* http_context)
	{
		IHttpContext* root = http_context->GetRootContext();
		IHttpRequest* request = root == nullptr ? nullptr : root->GetRequest();
		const HTTP_REQUEST* raw = request == nullptr ? nullptr : request->GetRawHttpRequest();
		if (raw == nullptr) {
			return false;
		}
		PCWSTR mark = nullptr;
		DWORD mark_length = 0;
		return SUCCEEDED(root->GetServerVariable(kIisFinalViewMarkVariable, &mark, &mark_length)) &&
			IisFinalViewMarked(mark, mark_length, raw->RequestId);
	}

	// DaemonHtmlCache serve-variants: answers the request with the page's
	// Markdown copy when the engine has one for it.  True when the answer is
	// kept for the final-view registration and the request is done here.
	static bool ServeIisMarkdownAnswer(IHttpContext* http_context,
	                                   IisInnerRequestContext* inner,
	                                   const RewriteOptions* options)
	{
		IisServerContext* server_context = inner->server_context();
		if (!server_context->daemon_html_serves_variants()) {
			return false;
		}
		DaemonHtmlEngine* engine = server_context->daemon_html_engine(
			inner->process_context()->site_id());
		if (engine == nullptr) {
			return false;
		}
		// The final-view entry sends the answer: only for a request that
		// entry marked when it began, and never again on this site after an
		// answer could not be sent.  Any other request gets its HTML.
		if (!IisFinalViewMarkedRequest(http_context) ||
			server_context->daemon_html_final_view_missing()) {
			return false;
		}
		DaemonHtmlRequestFacts facts;
		BuildIisDaemonHtmlFacts(http_context, inner, options, /*at_store=*/false, &facts);
		IisDaemonHtmlServePort port(http_context, inner);
		const bool trace = IisServerContext::daemon_html_trace_on();
		GoogleString trace_url;
		if (trace) {
			trace_url = StrCat(facts.scheme, "://", facts.host, facts.path);
			server_context->TraceDaemonHtml("serve-begin", trace_url, "");
		}
		const DaemonHtmlServeResult result = engine->Serve(facts, &port);
		if (trace) {
			server_context->TraceDaemonHtml("serve-end", trace_url,
				StrCat("kind=", IntegerToString(result.kind), " reason=", result.reason));
		}
		CountIisAgentClassAnswer(http_context, inner, facts, result);
		// The HTML cache latency histograms: what the cache did with the
		// request, sampled at the final-view registration's last send.  IIS
		// never serves the stored page, so only a Markdown request is
		// looked up (DaemonHtmlLatencyLookedUp).
		inner->agent_class_slot()->set_latency_outcome(
			DaemonHtmlLatencyLookedUp(facts, /*serves_page=*/false)
				? DaemonHtmlLatencyOutcomeOf(result)
				: DaemonHtmlLatencyOutcome::kUncached);
		if (result.kind != DaemonHtmlServeResult::kFinal) {
			return false;
		}
		// Set before the placeholder goes out: the main registration's
		// send runs for it and must leave it alone.
		inner->set_leave(true);
		return true;
	}

	// DaemonHtmlCache: starts the HTML cache engine's capture of an HTML
	// response the module has just handed to the rewriter
	// (iis_daemon_html_capture.h).  `origin` is the response's header table
	// at entry to this send, before the module changed it; `inflated` says
	// the body the rewriter reads is the decoded one.  `unreadable_coding`
	// says the module cannot decode the response and lets it pass: the engine
	// refuses such a page for its coding, whatever its body, so it is finished
	// here and only counted.  Nothing of the request or the response is
	// changed.
	static void StartDaemonHtmlCapture(IHttpContext* http_context,
	                                   IisInnerRequestContext* inner,
	                                   const RewriteOptions* options,
	                                   const DaemonHtmlHeaderLines& origin,
	                                   bool inflated,
	                                   bool unreadable_coding)
	{
		DaemonHtmlEngine* engine = inner->server_context()->daemon_html_engine(
			inner->process_context()->site_id());
		if (engine == nullptr) {
			return;
		}
		DaemonHtmlRequestFacts facts;
		BuildIisDaemonHtmlFacts(http_context, inner, options, /*at_store=*/true, &facts);

		bool unavailable = false;
		// The commit runs inline when IIS releases the request.
		std::unique_ptr<DaemonHtmlRecording> recording =
			engine->StartRecording(facts, &iis_daemon_html_inline_runner, &unavailable);
		if (recording == nullptr) {
			if (unavailable) {
				engine->CountUnavailable();
			}
			return;
		}
		std::unique_ptr<IisDaemonHtmlCapture> capture(
			new IisDaemonHtmlCapture(std::move(recording)));
		capture->SetOrigin(200, origin, inflated);
		if (unreadable_coding) {
			capture->NoteBodyEnd(/*decoded_whole=*/true);
			capture->Finish();
			return;
		}
		if (IisServerContext::daemon_html_trace_on()) {
			inner->set_daemon_html_trace_url(StrCat(facts.scheme, "://", facts.host, facts.path));
		}
		inner->set_daemon_html_capture(std::move(capture));
	}

	// DaemonHtmlCache: a Range or If-Range request that asks for Markdown is
	// never answered from a copy; IIS answers it.  The engine still sees it,
	// so it counts the request's fall-through reason as the other servers do.
	// The port it gets never emits.
	static void NoteIisRangeRequest(IHttpContext* http_context,
	                                IisInnerRequestContext* inner)
	{
		PCSTR method = http_context->GetRequest()->GetHttpMethod();
		if (method == nullptr ||
			!(StringCaseEqual(method, "GET") || StringCaseEqual(method, "HEAD"))) {
			return;
		}
		IisServerContext* server_context = inner->server_context();
		if (server_context == nullptr || !server_context->daemon_html_serves_variants()) {
			return;
		}
		DaemonHtmlEngine* engine = server_context->daemon_html_engine(
			inner->process_context()->site_id());
		if (engine == nullptr) {
			return;
		}
		// The site's options, not the request's: those are resolved later in
		// the pipeline, which a range request must not enter, and they only
		// change what is counted here (nothing is served or stored).
		DaemonHtmlRequestFacts facts;
		BuildIisDaemonHtmlFacts(http_context, inner, server_context->global_options(),
			/*at_store=*/false, &facts);
		engine->Serve(facts, &iis_daemon_html_inline_runner);
	}

	REQUEST_NOTIFICATION_STATUS
		IisHttpModule::OnBeginRequestPageSpeed(IN IHttpContext * pHttpContext, IN IHttpEventProvider * pProvider)
	{
		// This handler keeps the site state until its thread leaves the
		// module.
		ModuleEntry<IisProcessContext> entry;
		if (!entry.entered()) {
			return LeaveToIisUncached(pHttpContext);
		}
		// oschaaf: state is to keep it thread safe
		std::mbstate_t state = std::mbstate_t();
		auto request = pHttpContext->GetRootContext()->GetRequest();
		PCWSTR tmpx = nullptr;
		DWORD len = 0;
		// We set this in our global prebegin request hook, in an attempt to beat
		// any other modules/filters that modify the url.  A failed lookup says
		// nothing about the out-parameters, so it counts as an absent variable
		// and its pointer is never read.
		if (FAILED(pHttpContext->GetRootContext()->GetServerVariable("X-PRISTINE-URL", &tmpx, &len))) {
			tmpx = nullptr;
		}
		if (tmpx == nullptr) {
			log(pHttpContext, "Missing X-PRISTINE-URL -> retry on raw http request url..");
			tmpx = pHttpContext->GetRootContext()->GetRequest()->GetRawHttpRequest()->CookedUrl.pFullUrl;
		}
		// Note: we have actually seen this happen at Lee's machine.
		const wchar_t* wstr = tmpx;
		if (wstr == nullptr)
		{
			log(pHttpContext, "CookedUrl was NULL. Bail!");
			return LeaveToIisUncached(pHttpContext);
		}

		// A Range or If-Range request is left to IIS.  One whose Accept names
		// Markdown is first shown to the HTML cache (after its request context
		// exists, below), which never answers it and counts why, as on the
		// other servers; any other leaves here.
		StringPiece range = StringPiece(pHttpContext->GetRequest()->GetHeader("Range"));
		StringPiece if_range = StringPiece(pHttpContext->GetRequest()->GetHeader("If-Range"));
		const bool range_request = range.length() > 0 || if_range.length() > 0;
		if (range_request &&
			FindIgnoreCase(StringPiece(pHttpContext->GetRequest()->GetHeader(HttpHeaderAccept)),
				"markdown") == StringPiece::npos) {
			if (range.length() > 0) {
				log(pHttpContext, "Range request. Bail");
				return LeaveToIisUncached(pHttpContext);
			}
			log(pHttpContext, "If-Range request. Bail");
			return LeaveToIisUncached(pHttpContext);
		}

		int url_len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, 0, nullptr);
		if (url_len == 0)
		{
			log(pHttpContext, "Could not convert url 1");
			return LeaveToIisUncached(pHttpContext);
		}
		char *url = (char*)pHttpContext->AllocateRequestMemory(url_len + 32); // we could add https or a port
		url_len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, url, url_len, 0, nullptr);
		if (url_len == 0)
		{
			log(pHttpContext, "Could not convert url 2");
			return LeaveToIisUncached(pHttpContext);
		}


		log(pHttpContext, "pristine url [%s]", url);

		bool https = pHttpContext->GetRequest()->GetRawHttpRequest()->pSslInfo != nullptr;
		int port = ntohs(((PSOCKADDR_IN)pHttpContext->GetRequest()->GetLocalAddress())->sin_port);
		// The port goes when it is the default one for the connection's
		// scheme (iis_url_port.h).  X-Forwarded-Proto is applied once the
		// options are known (CreateRequestContext).
		const GoogleString connection_url = IisConnectionUrl(url, https, port);
		if (connection_url.size() + 1 != static_cast<size_t>(url_len)) {
			memcpy(url, connection_url.c_str(), connection_url.size() + 1);
			url_len = static_cast<int>(connection_url.size()) + 1;
			log(pHttpContext, "noport processing url [%s]", url);
		}

		log(pHttpContext, "processed url [%s]", url);

		GoogleUrl* gurl = new GoogleUrl(url);
		bool valid = !gurl->is_empty() && gurl->IsWebValid();
		if (!valid)
		{
			log(pHttpContext, "Invalid url, bailing out");
			delete gurl;
			return LeaveToIisUncached(pHttpContext);
		}
		StringPiece ua = StringPiece(pHttpContext->GetRequest()->GetHeader("User-Agent"));
		// check asyncwinhttp.cpp when you need to change this.
		// TODO(oschaaf): mod_pagespeed is actually defined in net/instaweb/public/version.h
		// bail out early for iispeed subrequests. this can possibly cause recursion when resource requests end up being
		// html when served
		if (ua.find("mod_pagespeed") != ua.npos)
		{
			// The module's own fetch of an input: its answer must never be
			// kept by IIS's response caches under the public URL.
			log(pHttpContext, "Pagespeed user agent detected, bailing out");
			delete gurl;
			return LeaveToIisUncached(pHttpContext);
		}


		log(pHttpContext, "OnBeginRequest: [%s]", gurl->spec_c_str());
		GoogleString checkpath = FindConfigFile(ws2s(pHttpContext->GetApplication()->GetApplicationPhysicalPath()));
		IisProcessContext* failed_pc = nullptr;
		bool unplugged = false;
		IisModuleRequestContext* ctx = CreateRequestContext(pHttpContext, checkpath, url, url_len, gurl, &failed_pc, &unplugged);
		if (ctx != nullptr && ctx->GetInnerContext() != nullptr) {
			entry.Hold(ctx->GetInnerContext()->process_context());
		}
		if (unplugged) {
			log(pHttpContext, "PageSpeed is unplugged for this site. Bail");
			FreeUnstoredRequestState(ctx, gurl);
			return LeaveToIisUncached(pHttpContext);
		}
		if (ctx == nullptr && range_request) {
			log(pHttpContext, "Range request without a request context. Bail");
			FreeUnstoredRequestState(ctx, gurl);
			return LeaveToIisUncached(pHttpContext);
		}
		if (ctx == nullptr) {
			if (!IsLocalRequest(pHttpContext,
				failed_pc != nullptr ? failed_pc->root_options() : nullptr)) {
				log(pHttpContext, "OnBeginRequest: Failed to create a request context, bail");
				FreeUnstoredRequestState(ctx, gurl);
				return LeaveToIisUncached(pHttpContext);
			}

			// Local-only diagnostic page. We keep HTTP 200 so anything
			// (browser, curl, monitoring) renders the body, and emit a
			// machine-readable X-Pagespeed-Init-Status header that test
			// fixtures and CI can match on without scraping prose. The
			// exact status values are part of the test/operator contract:
			//   cache-path-empty | cache-path-missing |
			//   cache-path-not-writable | cache-path-create-failed |
			//   log-dir-create-failed | daemon-volume-split |
			//   post-config-failed | startup-failed
			// Two further values, daemon-unavailable and
			// daemon-volume-unavailable, never appear on this
			// page: a site whose configured optimizer service is not
			// usable keeps serving and never fails init. It is set on
			// NORMAL responses instead, local requests only (see
			// SetDaemonInitStatusHeaderIfLocal and
			// DaemonInitStatusToken).
			GoogleString body;
			StringWriter writer(&body);
			GoogleMessageHandler handler;
			GoogleString site_id = ws2s(pHttpContext->GetApplication()->GetApplicationId());
			GoogleString init_status;

			if (failed_pc == nullptr) {
				init_status = "startup-failed";
				writer.Write(StrCat(
					"mod_pagespeed failed to start.\n\n",
					"Site: ", site_id, "\n",
					"(no detail captured — check the Windows Application "
					"event log and pagespeed LogDir)\n"), &handler);
			} else {
				// Rename note: failed_init_path() supersedes
				// failed_cache_path(). For cache-path failure kinds it
				// still holds the cache path; for kLogDirCreateFailed
				// it holds the LogDir path. The local var name stays
				// `cache_path` on the cache cases for minimum diff;
				// the kLogDirCreateFailed case below names it
				// `log_dir` for clarity at the writer call.
				const GoogleString& cache_path = failed_pc->failed_init_path();
				const GoogleString& identity   = failed_pc->app_pool_identity();
				const GoogleString& os_err     = failed_pc->init_error_message();

				switch (failed_pc->init_failure_kind()) {
				case IisProcessContext::InitFailureKind::kCachePathEmpty:
					init_status = "cache-path-empty";
					writer.Write(StrCat(
						"mod_pagespeed is not running: no FileCachePath is configured.\n\n",
						"Site:        ", site_id, "\n",
						"Config file: ", checkpath.empty() ? GoogleString("(none found)") : checkpath, "\n\n",
						"Add to pagespeed.config:\n",
						"  pagespeed FileCachePath \"C:\\ProgramData\\We-Amp\\PageSpeed\\cache\"\n",
						"...then recycle the application pool.\n"), &handler);
					break;
				case IisProcessContext::InitFailureKind::kCachePathMissing:
					init_status = "cache-path-missing";
					writer.Write(StrCat(
						"mod_pagespeed is not running: the configured FileCachePath does not exist\n",
						"and we did not auto-create it.\n\n",
						"FileCachePath: ", cache_path, "\n",
						"Identity:      ", identity, "\n",
						"OS error:      ", os_err, "\n\n",
						"We only auto-create paths under:\n",
						"  C:\\ProgramData\\We-Amp\\PageSpeed\\cache\\\n",
						"  C:\\ProgramData\\We-Amp\\IISWebSpeed\\cache\\\n",
						"This is your own path - please create it manually:\n",
						"  mkdir \"", cache_path, "\"\n",
						"  icacls \"", cache_path, "\" /grant \"", identity, "\":(OI)(CI)M\n",
						"...then recycle the application pool.\n"), &handler);
					break;
				case IisProcessContext::InitFailureKind::kCachePathUnwritable:
					init_status = "cache-path-not-writable";
					writer.Write(StrCat(
						"mod_pagespeed is not running: the FileCachePath is not writable by the worker identity.\n\n",
						"FileCachePath: ", cache_path, "\n",
						"Identity:      ", identity, "\n",
						"OS error:      ", os_err, "\n\n",
						"Grant Modify to the worker identity:\n",
						"  icacls \"", cache_path, "\" /grant \"", identity, "\":(OI)(CI)M\n",
						"...then recycle the application pool.\n"), &handler);
					break;
				case IisProcessContext::InitFailureKind::kCachePathCreateFailed:
					init_status = "cache-path-create-failed";
					writer.Write(StrCat(
						"mod_pagespeed is not running: auto-create of the per-site cache directory failed.\n\n",
						"FileCachePath: ", cache_path, "\n",
						"Identity:      ", identity, "\n",
						"OS error:      ", os_err, "\n\n",
						"This usually indicates EDR/AV blocking a CreateDirectoryW or\n",
						"DACL write on the canonical product tree. Check your endpoint\n",
						"security product's block log for the OS error above. As a\n",
						"manual fallback, create the directory and grant Modify to the\n",
						"worker identity:\n",
						"  mkdir \"", cache_path, "\"\n",
						"  icacls \"", cache_path, "\" /grant \"", identity, "\":(OI)(CI)M\n",
						"...then recycle the application pool.\n"), &handler);
					break;
				case IisProcessContext::InitFailureKind::kDaemonVolumeSplit:
					init_status = "daemon-volume-split";
					writer.Write(StrCat(
						"mod_pagespeed is not running: the module refused to engage because"
						" of the optimizer worker's cache volume.\n\n",
						"Volume path: ", cache_path, "\n\n",
						"The Application event log entry from the source PageSpeed"
						" gives the reason. Correct it, then recycle the application"
						" pool.\n"),
						&handler);
					break;
				case IisProcessContext::InitFailureKind::kLogDirCreateFailed: {
					// Parallel to
					// kCachePathCreateFailed above but for the LogDir
					// path. The narrower icacls hint — (RX,W) instead
					// of M — mirrors Product.wxs GrantLogAcl: workers
					// append to logs but admin owns rotation, so the
					// runtime auto-create grant withholds DELETE.
					init_status = "log-dir-create-failed";
					// failed_init_path() holds the LogDir on this
					// failure kind; aliased locally for clarity.
					const GoogleString& log_dir = cache_path;
					writer.Write(StrCat(
						"mod_pagespeed is not running: auto-create of the log directory failed.\n\n",
						"LogDir:    ", log_dir, "\n",
						"Identity:  ", identity, "\n",
						"OS error:  ", os_err, "\n\n",
						"This usually indicates EDR/AV blocking a CreateDirectoryW or\n",
						"DACL write on the canonical product tree. Check your endpoint\n",
						"security product's block log for the OS error above. As a\n",
						"manual fallback, create the directory and grant Read+Execute+Write\n",
						"(without Modify/Delete) to the worker identity:\n",
						"  mkdir \"", log_dir, "\"\n",
						"  icacls \"", log_dir, "\" /grant \"", identity, "\":(OI)(CI)(RX,W)\n",
						"...then recycle the application pool.\n"), &handler);
					break;
				}
				case IisProcessContext::InitFailureKind::kPostConfigFailed:
					init_status = "post-config-failed";
					writer.Write(StrCat(
						"mod_pagespeed failed to start.\n\n",
						"Site:   ", site_id, "\n",
						"Reason: ", os_err, "\n"), &handler);
					break;
				case IisProcessContext::InitFailureKind::kOk:
				case IisProcessContext::InitFailureKind::kUnknown:
				default:
					init_status = "startup-failed";
					writer.Write(StrCat(
						"mod_pagespeed failed to start.\n\n",
						"Site: ", site_id, "\n",
						"(see pagespeed LogDir for details)\n"), &handler);
					break;
				}
			}

			writer.Write(
				"\n(this page is only shown when viewing on the local machine — "
				"your visitors will see the normal, but unoptimized website)\n",
				&handler);

			IHttpResponse* r = pHttpContext->GetResponse();
			r->SetStatus(200, "OK");
			// Machine-readable status header; stable across body wording.
			r->SetHeader("X-Pagespeed-Init-Status",
				init_status.c_str(), (USHORT)init_status.size(), true);
			GoogleString scl = size_t_to_str(body.size());
			r->SetHeader("Content-Length", scl.c_str(), (USHORT)scl.size(), true);
			r->SetHeader("Content-Type", "text/plain; charset=utf-8",
				(USHORT)strlen("text/plain; charset=utf-8"), true);
			r->SetHeader(HttpAttributes::kCacheControl, "no-store",
				(USHORT)strlen("no-store"), true);
			WriteResponseMessage(pHttpContext, (PVOID)body.data(), body.size(), true);
			FreeUnstoredRequestState(ctx, gurl);
			return RQ_NOTIFICATION_FINISH_REQUEST;
		}


		// The client's conditionals as they arrived, for the HTML cache: this
		// module object took them at the begin-request notification.
		ctx->GetInnerContext()->set_client_conditionals(client_conditionals_);
		// The agent class, classified once per request: here, where the
		// request's one context is created (a child request finds its
		// parent's), for a site whose HTML cache engine reads it; counted only
		// for the HTML page response (CountIisAgentClassPage), which
		// classifies it first on a site without an engine.  The HTML cache
		// latency histograms' start is stamped first, on the same slot
		// (IisRecordDaemonHtmlLatencyAtSend); a site whose HTML cache is off
		// has no engine, so it stamps nothing.
		{
			IisInnerRequestContext* inner = ctx->GetInnerContext();
			IisServerContext* sc = inner->server_context();
			DaemonHtmlEngine* engine = sc == nullptr ? nullptr :
				sc->daemon_html_engine(inner->process_context()->site_id());
			if (engine != nullptr) {
				inner->agent_class_slot()->StampLatencyStart(DaemonHtmlLatencyNowUs());
				ResolveIisAgentClass(pHttpContext, inner);
				// The target the request is bound to: the URL it executes
				// after URL Rewrite (which runs before this stage), read here
				// once, so the serve below and the store at the send bind the
				// same one.
				inner->set_daemon_html_target(IisCookedTarget(pHttpContext));
			}
		}
		if (range_request) {
			NoteIisRangeRequest(pHttpContext, ctx->GetInnerContext());
			log(pHttpContext, "Range request counted by the HTML cache. Bail");
			FreeUnstoredRequestState(ctx, gurl);
			return LeaveToIisUncached(pHttpContext);
		}
		bool is_resource = ctx->GetInnerContext()->is_resource();
		// TODO(oschaaf): 1.9-> is_resource arg not used?!
		auto response_category = ps_route_request(pHttpContext, ctx, is_resource);
		bool is_an_admin_handler =
			response_category == RequestRouting::kStatistics ||
			response_category == RequestRouting::kGlobalStatistics ||
			response_category == RequestRouting::kConsole ||
			response_category == RequestRouting::kMessages ||
			response_category == RequestRouting::kAdmin ||
			response_category == RequestRouting::kGlobalAdmin ||
			response_category == RequestRouting::kCachePurge;

		auto innerContext = ctx->GetInnerContext();
		bool accept_post = !is_resource || (response_category == RequestRouting::kBeacon || response_category == RequestRouting::kCachePurge);
		if (!accept_post && StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(), "POST")){
			log(pHttpContext, "POST to non-beacon url - bail");
			innerContext->set_leave(true);
			if (innerContext->base_fetch() != nullptr) {
				delete innerContext->base_fetch();
				innerContext->set_base_fetch(nullptr);
			}
			FreeUnstoredRequestState(ctx, gurl);
			return LeaveToIisUncached(pHttpContext);
		}

		innerContext->server_context()->FlushCacheIfNecessary();
		innerContext->server_context()->MaybeTickDaemonHtmlEngine();


		pHttpContext->GetModuleContextContainer()->SetModuleContext(ctx, module_creator_->module_id());

		auto server_context = innerContext->server_context();
		if (IisServerContext::daemon_html_trace_on()) {
			// Test equipment: which worker took which client connection, for
			// a test that names server processes.
			const PSOCKADDR_IN remote =
				(PSOCKADDR_IN)pHttpContext->GetRequest()->GetRemoteAddress();
			server_context->TraceDaemonHtml("request", innerContext->url(),
				StrCat("method=", pHttpContext->GetRequest()->GetHttpMethod(),
					" client_port=", IntegerToString(remote == nullptr ? 0 : ntohs(remote->sin_port))));
		}
		// If null, that means use global options.
		net_instaweb::RewriteOptions* tmp = nullptr;
		std::unique_ptr<RequestHeaders> request_headers(new RequestHeaders);
		IisModuleBaseFetch::PopulateRequestHeaders(pHttpContext, request_headers.get());
		// TODO(oschaaf): this is a relatively expensive hack. Since the IPRO change, it now
		// becomes apparent that determine_options modified innerContext->gurl(), to remove
		// the PageSpeed/PageSpeedFilters querystring options. So we can't re-use that here again.
		// So we recreate the original GoogleUrl se we can determine again.
		GoogleUrl xgurl(innerContext->url());
		GoogleString pagespeed_query_params;
		GoogleString pagespeed_option_cookies;
		bool ok = true;
		ok = determine_options(pHttpContext, innerContext, request_headers.get(), nullptr, &tmp, innerContext->GetPagespeedRequestContext(),
		     &xgurl, &pagespeed_query_params, &pagespeed_option_cookies);
		std::unique_ptr<net_instaweb::RewriteOptions> custom_options(tmp);
		if (!ok)
		{
			log(pHttpContext, "determine options failed!");
			if (custom_options.get())
			{
				innerContext->set_leave(true);
			}
			if (innerContext->base_fetch() != nullptr) {
				delete innerContext->base_fetch();
				innerContext->set_base_fetch(nullptr);
			}
			return RQ_NOTIFICATION_CONTINUE;
		}
		
		PSOCKADDR_IN addr_in = (PSOCKADDR_IN)pHttpContext->GetRequest()->GetLocalAddress();
		GoogleString ip_address = GetIPString((PSOCKADDR)addr_in);
		RewriteOptions* remote_options = ps_determine_remote_options(server_context, ip_address, *innerContext->gurl());

		if (remote_options != nullptr) {
			if (custom_options.get() == nullptr) {
				custom_options.reset(innerContext->server_context()->global_options()->Clone());
			}
			MergeRemoteOptions(*remote_options, *innerContext->experiment_assignment(), custom_options.get());
			delete remote_options;
			remote_options = nullptr;
		}

		net_instaweb::RewriteOptions* options;
		if (custom_options.get() == nullptr)
		{
			options = server_context->global_options();
		}
		else
		{
			server_context->ComputeSignature(custom_options.get());
			options = custom_options.get();
		}

		bool admin_page_is_local = is_an_admin_handler &&
			IsLocalRequest(pHttpContext, server_context->config());
		if (is_an_admin_handler && !AdminPageAccessAllowed(admin_page_is_local, response_category, *innerContext->gurl(), server_context->config())) {
			log(pHttpContext, "Declining serving of an admin page: access not allowed");
			// A direct-looking client that carries forwarding headers is
			// the shape of a same-server proxy: say once how to serve it.
			static std::atomic<bool> proxied_decline_warned(false);
			if (IsLocalRequest(pHttpContext, server_context->config(), true) &&
				!proxied_decline_warned.exchange(true)) {
				server_context->message_handler()->Message(kWarning,
					"A request relayed by a reverse proxy on this server was refused "
					"an admin, statistics, console or message page. To serve such "
					"requests, allow the host with AdminDomains or StatisticsDomains, "
					"or set TreatProxiedRequestsAsLocal on.");
			}
			if (response_category == RequestRouting::kCachePurge) {
				// The purge method is the module's: a refused purge is
				// answered here, so it never reaches the site's handler and
				// never looks like a purge that succeeded.
				innerContext->set_leave(true);
				if (innerContext->base_fetch() != nullptr) {
					delete innerContext->base_fetch();
					innerContext->set_base_fetch(nullptr);
				}
				static const char kPurgeRefused[] = "Purge refused\n";
				IHttpResponse* r = pHttpContext->GetResponse();
				r->Clear();
				r->SetStatus(403, "Forbidden");
				r->SetHeader("Content-Type", "text/plain", 10, true);
				r->SetHeader("Cache-Control", "no-cache, no-store", 18, true);
				const GoogleString length =
					IntegerToString(static_cast<int>(sizeof(kPurgeRefused) - 1));
				r->SetHeader("Content-Length", length.c_str(), (USHORT)length.size(), true);
				WriteResponseMessage(pHttpContext, (PVOID)kPurgeRefused,
					sizeof(kPurgeRefused) - 1, true);
				return RQ_NOTIFICATION_FINISH_REQUEST;
			}
			is_an_admin_handler = false;
		} 
		else if (is_an_admin_handler) {
			log(pHttpContext, "Serving admin page");
			if (!admin_page_is_local) {
				// Defense-in-depth: log one warning per handler family per
				// process lifetime if a non-loopback client reaches an
				// admin/statistics endpoint. IIS site bindings/IP restrictions
				// are the real gate; see pagespeed/system/admin_site.h.
				const char* handler_name = "pagespeed_admin";
				AdminHandlerFamily family = AdminFamilyFor(response_category, &handler_name);
				WarnIfNonLoopbackAdminAccess(
					GetIPString(pHttpContext->GetRequest()->GetRemoteAddress()),
					family, handler_name, server_context->message_handler(),
					server_context->config()->public_admin_access());
			}
			QueryParams query_params;
			query_params.ParseFromUrl(*ctx->GetInnerContext()->gurl());
			innerContext->set_leave(true);
			innerContext->GetPagespeedRequestContext()->set_options(options->ComputeHttpOptions());
			ctx->set_base_fetch(new IisModuleBaseFetch(pHttpContext, FetchType::kResource, innerContext->process_context()->handler(), innerContext->GetPagespeedRequestContext(), nullptr));

			StdTimer timer;
			int64 now_ms = timer.NowMs();
			ctx->base_fetch()->response_headers()->SetDateAndCaching(
				now_ms, 0 /* max-age */, ", no-cache");

			if (response_category == RequestRouting::kStatistics ||
				response_category == RequestRouting::kGlobalStatistics) {
				server_context->StatisticsPage(
					response_category == RequestRouting::kGlobalStatistics,
					query_params,
					server_context->config(),
					ctx->base_fetch());
			}
			else if (response_category == RequestRouting::kConsole) {
				server_context->ConsoleHandler(
					*server_context->config(),
					AdminSite::kStatistics,
					query_params,
					ctx->base_fetch());
			}
			else if (response_category == RequestRouting::kMessages) {
				ctx->base_fetch()->request_headers()->set_method(
					RequestHeaders::MethodFromString(pHttpContext->GetRequest()->GetHttpMethod()));
				server_context->MessageHistoryHandler(
					*server_context->config(),
					AdminSite::kOther,
					query_params,
					ctx->base_fetch());
			}
			else if (response_category == RequestRouting::kAdmin ||
				response_category == RequestRouting::kGlobalAdmin) {
				// Read POST body for JSON-API endpoints, matching the Apache,
				// nginx and Envoy ports (which read+pass the body here too).
				StringPiece request_body;
				if (StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(),
				                    "POST")) {
					const char* body = SyncReadPostBody(pHttpContext);
					if (body != nullptr) {
						request_body = StringPiece(body);
					}
				}
				ctx->base_fetch()->request_headers()->set_method(
					RequestHeaders::MethodFromString(pHttpContext->GetRequest()->GetHttpMethod()));
				// From the server itself: the peer's socket address is
				// loopback (::1, 127/8 or ::ffff:127.x) or the server's own
				// address, and there is no forwarding header. Never the site's
				// TreatProxiedRequestsAsLocal: a relayed request is not local
				// here.
				IHttpRequest* admin_request = pHttpContext->GetRequest();
				SOCKADDR* admin_peer = admin_request->GetRemoteAddress();
				const GoogleString admin_peer_ip = GetIPString(admin_peer);
				const bool admin_peer_is_server =
					(admin_peer != nullptr &&
					 LoopbackRouteFetcher::IsLoopbackAddr(admin_peer)) ||
					(!admin_peer_ip.empty() &&
					 admin_peer_ip ==
						 GetIPString(admin_request->GetLocalAddress()));
				const bool admin_request_is_local =
					admin_peer_is_server &&
					IsLocalRequest(pHttpContext, /*options=*/nullptr,
						/*assume_proxied_opt_in=*/false);
				server_context->AdminPage(
					response_category == RequestRouting::kGlobalAdmin,
					*ctx->GetInnerContext()->gurl(),
					query_params,
					custom_options == nullptr ? server_context->config()
					: custom_options.get(),
					ctx->base_fetch(),
					request_body,
					StringPiece() /* own_serve_host */,
					admin_request_is_local);
			}
			else if (response_category == RequestRouting::kCachePurge) {
				// `options` hold this URL's match blocks.
				server_context->PurgeMethodRequest(
					ctx->GetInnerContext()->url(), options, ctx->base_fetch());
			}
			else {
				CHECK(false);
			}

			return RQ_NOTIFICATION_PENDING;
		} else if (is_resource)
		{
			innerContext->set_leave(true);
			innerContext->GetPagespeedRequestContext()->set_options(options->ComputeHttpOptions());
			ctx->set_base_fetch(new IisModuleBaseFetch(pHttpContext, FetchType::kResource, innerContext->process_context()->handler(), innerContext->GetPagespeedRequestContext(), nullptr));

			std::unique_ptr<ProxyFetchPropertyCallbackCollector>
				property_callback(
				ProxyFetchFactory::InitiatePropertyCacheLookup(
				true /* is_resource_fetch */,
				*innerContext->gurl(),
				innerContext->server_context(),
				options,
				innerContext->base_fetch()));

			ResourceFetch::Start(
				*gurl, custom_options.release(),
				server_context, innerContext->base_fetch());
			return RQ_NOTIFICATION_PENDING;
		}
		else if (response_category == RequestRouting::kStaticContent)
		{
			innerContext->set_leave(true);
			// Strip out the common prefix url before sending to
			// StaticJavascriptManager.
			StringPiece path_and_leaf = gurl->PathAndLeaf();
			log(pHttpContext, "%s", path_and_leaf.as_string().c_str());

			IisRewriteDriverFactory* fac = (IisRewriteDriverFactory*)server_context->factory();

			StringPiece file_name(path_and_leaf.substr(fac->static_asset_prefix().size()));
			log(pHttpContext, "%s", file_name.as_string().c_str());

			StringPiece file_contents;
			StringPiece cache_header;
			ContentType content_type;
			bool found = server_context->static_asset_manager()->GetAsset(
				file_name, &file_contents, &content_type, &cache_header);
			if (!found) {
				return RQ_NOTIFICATION_CONTINUE;
			}

			IHttpResponse* r = pHttpContext->GetResponse();

			r->SetStatus(200, "OK");
			GoogleString scl = size_t_to_str(file_contents.size());
			r->SetHeader("Content-Length", scl.c_str(), scl.size(), true);
			r->SetHeader("Content-Type", content_type.mime_type(), strlen(content_type.mime_type()), true);
			r->SetHeader("Cache-Control", cache_header.as_string().c_str(), cache_header.size(), true);
			r->SetHeader("ETag", "W/\"0\"", 5, true);
			WriteResponseMessage(pHttpContext, (PVOID)file_contents.data(), file_contents.size(), true);
			return RQ_NOTIFICATION_FINISH_REQUEST;
		}
		else if (response_category == RequestRouting::kBeacon) {
			bool beacon_handler_ok = false;

			StringPiece unparsed_uri(url, url_len);
			stringpiece_ssize_type question_mark_index = unparsed_uri.find("?");
			StringPiece beacon_get_data;
			StringPiece beacon_post_data;

			if (question_mark_index == StringPiece::npos) {
				beacon_get_data = "";
			}
			else {
				beacon_get_data = unparsed_uri.substr(
					question_mark_index + 1, unparsed_uri.size() - (question_mark_index + 1));
			}

			if (!strcmp(pHttpContext->GetRequest()->GetHttpMethod(), "POST"))
			{
				const char* data = SyncReadPostBody(pHttpContext);
				if (data != nullptr)
				{
					beacon_post_data = StringPiece(data);
				}
				else {
					innerContext->server_context()->message_handler()->Message(kInfo, "NO Beacon post data read??");
				}
			}

			GoogleString beacon_data = StrCat(
				beacon_get_data, "&", beacon_post_data);

			beacon_handler_ok = server_context->HandleBeacon(beacon_data, StringPiece(pHttpContext->GetRequest()->GetHeader("User-Agent")), innerContext->GetPagespeedRequestContext());

			IHttpResponse* r = pHttpContext->GetResponse();
			r->ClearHeaders();
			r->SetHeader("Cache-Control", "max-age=0, no-cache", strlen("max-age=0, no-cache"), true);

			if (beacon_handler_ok)
			{
				r->SetStatus(204, "No Content");
			}
			else
			{
				// OS: Serve up the beacon as a 204 anyhow. This is a temporary fix to make sure the beacon does not
				// show up as a http/500 in the webmaster tools. Apparently, Google's crawler attempts to find the 
				// reference it sees in javascript
				innerContext->server_context()->message_handler()->Message(kWarning, "Beacon not handled OK!");
				r->SetStatus(204, "No Content");
			}
			return RQ_NOTIFICATION_FINISH_REQUEST;
		}
		else if ((StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(), "GET") ||
		          StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(), "HEAD")) &&
		         ServeIisMarkdownAnswer(pHttpContext, innerContext, options)) {
			// DaemonHtmlCache serve-variants: the page's Markdown copy, ahead
			// of the in-place gate and whatever in-place optimization is set
			// to.  The answer goes out from the final-view registration's send.
			return RQ_NOTIFICATION_FINISH_REQUEST;
		}
		else if (options->in_place_rewriting_enabled() &&
			options->enabled() &&
			options->IsAllowed(innerContext->gurl()->Spec()) &&
			(StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(), "GET") || StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(), "HEAD"))
			) {
			// Whatever answers an in-place request -- the module's optimized
			// copy, the original it serves while optimizing, the recorder's
			// pass-through, or IIS alone when the module leaves the request --
			// is kept out of IIS's response caches when it is a type the
			// module could optimize (decided at send time, by content type).
			innerContext->set_in_place_candidate(true);
			// A request IIS and the module read differently is left to IIS
			// as it is: no lookup, no daemon serve, no recording.
			GoogleString iis_path;
			if (!IisInPlaceUrlAgreesForRequest(pHttpContext, *innerContext->gurl(), &iis_path)) {
				log(pHttpContext, "in-place left to IIS: IIS and the module read the request differently [%s]", iis_path.c_str());
				return RQ_NOTIFICATION_CONTINUE;
			}
			// Nor one whose Host header names another host than the one the
			// module keys the URL on: the site answers for the Host header.
			if (!IisInPlaceHostAgrees(pHttpContext->GetRequest()->GetHeader(HttpHeaderHost),
			                          innerContext->gurl()->Host())) {
				log(pHttpContext, "in-place left to IIS: the Host header does not name the keyed host");
				return RQ_NOTIFICATION_CONTINUE;
			}
			// A daemon CONFIGURED site never enters the classic machinery
			// below -- not the cache lookup, not the base fetch, not the
			// pending completion.  Nothing may be served from or recorded
			// into the classic in-place cache while the daemon owns the
			// site, including entries left there from before the daemon
			// options were set; and a configured-but-unavailable daemon
			// means in-place optimization is OFF for the site, exactly as
			// on the other ports, rather than a silent fall back to the
			// classic cache.
			const IproDisposition daemon_disposition =
				IproDispositionFor(innerContext->server_context()->daemon_health());
			if (daemon_disposition != IproDisposition::kClassic) {
				// The daemon answers first, as on the Apache port: a request
				// the shared cache can answer has nothing to record, and
				// recording it would re-store an original the daemon holds.
				if (daemon_disposition == IproDisposition::kDaemonSubstrate &&
					ServeFromIisDaemonSubstrate(pHttpContext, innerContext, options)) {
					// Nothing further in this request belongs to this
					// module: the send notification runs on this same stack
					// and must not look at a response this arm has already
					// finished, so the flag is set BEFORE the write.
					return RQ_NOTIFICATION_FINISH_REQUEST;
				}
				// A HEAD carries no body, so there is nothing to record.
				if (daemon_disposition == IproDisposition::kDaemonSubstrate &&
					StringCaseEqual(pHttpContext->GetRequest()->GetHttpMethod(), "GET")) {
					DaemonRecordRequest record_request;
					BuildDaemonRecordRequest(pHttpContext, *innerContext->gurl(),
						options,
						IisRequestSiteId(RequestIisSiteId(pHttpContext),
							innerContext->process_context()->site_id(),
							innerContext->server_context()
								->global_options()->cache_fragment()),
						innerContext->created_ms(),
						&record_request);
					innerContext->set_recorder(
						MakeDaemonIproRecorderIfReady(
							innerContext->server_context()->daemon_adapter(),
							record_request,
							options->ComputeHttpOptions(),
							innerContext->server_context()->timer(),
							innerContext->server_context()->message_handler(),
							innerContext->server_context()->rewrite_stats(),
							innerContext->server_context()->file_purge_fence()));
					// A null recorder (no usable volume handle on the shared
					// volume) leaves the response unrecorded; the response
					// sites below already guard on a null recorder.
				}
				return RQ_NOTIFICATION_CONTINUE;
			}
			ctx->set_base_fetch(new IisModuleBaseFetch(pHttpContext, FetchType::kInPlace, innerContext->process_context()->handler(), innerContext->GetPagespeedRequestContext(), innerContext));
			innerContext->base_fetch()->request_context()->set_options(options->ComputeHttpOptions());
			// TODO(oschaaf): uncommented in 1.9
			//ctx->base_fetch()->SetRequestHeadersTakingOwnership(request_headers.release());
			// Do not store driver in request_context, it's not safe.
			RewriteDriver* driver;
			if (custom_options.get() == nullptr) {
				driver = innerContext->server_context()->NewRewriteDriver(
					innerContext->base_fetch()->request_context());
			}
			else {
				// NewCustomRewriteDriver takes ownership of custom_options.
				driver = innerContext->server_context()->NewCustomRewriteDriver(
					custom_options.release(), innerContext->base_fetch()->request_context());
			}
			driver->SetRequestHeaders(*innerContext->base_fetch()->request_headers());

			innerContext->set_driver(driver);
			VLOG(1) << "Trying to serve rewritten resource in-place: "
				<< innerContext->gurl()->spec_c_str();

			// TODO(oschaaf): seems unused
			innerContext->set_in_place(true);
				// TODO(oschaaf):
			//innerContext->base_fetch()->set_handle_error(false);
			innerContext->driver()->FetchInPlaceResource(
				*innerContext->gurl(), false /* proxy_mode */, innerContext->base_fetch());

			return RQ_NOTIFICATION_PENDING;
		}
		return RQ_NOTIFICATION_CONTINUE;
	}

	// Marks the thread running OnSendResponse as the one that may call into IIS
	// for an HTML base fetch (see the thread rule in iis_module_base_fetch.h).
	// Release() before the final hand-off: after Done() the fetch may be gone.
	class ScopedIisOwner
	{
	public:
		ScopedIisOwner() : fetch_(nullptr) {}
		~ScopedIisOwner() { Release(); }
		void Arm(IisModuleBaseFetch* fetch)
		{
			Release();
			fetch_ = fetch;
			if (fetch_ != nullptr) fetch_->EnterNotification();
		}
		void Release()
		{
			IisModuleBaseFetch* fetch = fetch_;
			fetch_ = nullptr;
			if (fetch != nullptr) fetch->LeaveNotification();
		}
	private:
		IisModuleBaseFetch* fetch_;
		ScopedIisOwner(const ScopedIisOwner&) = delete;
		ScopedIisOwner& operator=(const ScopedIisOwner&) = delete;
	};

	// Holds the HTML rewriter back from the response headers it shares with
	// this module until this thread has copied them into IIS (#430): the
	// rewriter's filters edit those headers from the first parse on, and
	// CollectHeaders walks them. Armed in the send that creates the rewriter,
	// before its first Write; released straight after the header copy.
	// Release() before Done(): after Done() the ProxyFetch may be gone, so
	// the destructor is only a backstop for paths that never reach Done().
	class ScopedHtmlWorkerHold
	{
	public:
		ScopedHtmlWorkerHold() : fetch_(nullptr) {}
		~ScopedHtmlWorkerHold() { Release(); }
		// A null fetch (CreateNewProxyFetch can fail) leaves the guard unarmed.
		void Arm(ProxyFetch* fetch)
		{
			Release();
			fetch_ = fetch;
			if (fetch_ != nullptr) fetch_->HoldHtmlWorker();
		}
		bool armed() const { return fetch_ != nullptr; }
		void Release()
		{
			ProxyFetch* fetch = fetch_;
			fetch_ = nullptr;
			if (fetch != nullptr) fetch->ReleaseHtmlWorker();
		}
	private:
		ProxyFetch* fetch_;
		ScopedHtmlWorkerHold(const ScopedHtmlWorkerHold&) = delete;
		ScopedHtmlWorkerHold& operator=(const ScopedHtmlWorkerHold&) = delete;
	};

	// Request memory for a response body chunk: lives as long as the request.
	static void* AllocateResponseChunk(void* context, DWORD size)
	{
		return static_cast<IHttpContext*>(context)->AllocateRequestMemory(size);
	}

	// Ends a recording that no longer wants the response body, with the
	// headers as they stand and as incomplete: nothing is stored.  The
	// recorder does no blocking work in that state, so this runs inline.
	static void FinishRecorder(IHttpContext* http_context,
		IisInnerRequestContext* inner_context)
	{
		ResponseHeaders response_headers;
		response_headers.SetDate(inner_context->server_context()->timer()->NowMs());
		IisModuleBaseFetch::PopulateResponseHeaders(http_context, &response_headers);
		// Deletes the recorder.
		inner_context->recorder()->DoneAndSetHeaders(&response_headers, false);
		inner_context->set_recorder(nullptr);
	}

	REQUEST_NOTIFICATION_STATUS
		IisHttpModule::OnSendResponse(IN IHttpContext * pHttpContext, IN ISendResponseProvider * pProvider)
	{
		// The RequestOptionOverride token is a credential an origin may send
		// with its option headers.  This port never reads it from a response,
		// and it must not reach the client: removed from every response,
		// before anything below bails, copies or records the headers.
		RemoveOptionOverrideToken(pHttpContext->GetResponse());

		IisModuleRequestContext* request_context = IisModuleRequestContext::GetRequestContext(pHttpContext);

		if (!request_context){
			log(pHttpContext, "OnSendResponse - no request_context, bail");
			return RQ_NOTIFICATION_CONTINUE;
		}

		auto innerContext = request_context->GetInnerContext();

		if (innerContext == nullptr) {
			log(pHttpContext, "OnSendResponse - no innerContext, bail");
			return RQ_NOTIFICATION_CONTINUE;
		}

		// This handler keeps the site state until its thread leaves the
		// module.
		ModuleEntry<IisProcessContext> entry;
		if (!entry.entered()) {
			// The module is stopping.  The response stays out of IIS's
			// caches, as one the begin handler leaves.  A page the rewriter
			// already holds part of cannot be completed: the connection is
			// reset, so no client or cache takes what was sent for the whole
			// page.  A response the module has not touched goes out as it is.
			DisarmResponseCaches(pHttpContext->GetResponse());
			if (innerContext->proxy_fetch() != nullptr &&
				pHttpContext->GetResponse() != nullptr) {
				pHttpContext->GetResponse()->ResetConnection();
			}
			return RQ_NOTIFICATION_CONTINUE;
		}
		entry.Hold(innerContext->process_context());

		// A later send of a response already handed to the rewriter: from here
		// on this thread, and only this one, may touch the response until the
		// final send hands it over. (The first send arms once the rewriter
		// exists, below.)
		ScopedIisOwner iis_owner;
		// Armed only in the send that creates the rewriter (below).
		ScopedHtmlWorkerHold html_worker_hold;
		if (innerContext->proxy_fetch() != nullptr) {
			iis_owner.Arm(request_context->base_fetch());
		}

		SetDaemonInitStatusHeaderIfLocal(pHttpContext, innerContext);

		log(pHttpContext, "OnSendResponse: [%s]", innerContext->url());
		innerContext->set_send_response_seen(true);

		// DaemonHtmlCache serve-variants: any HTML response of a site that can
		// answer an agent with a page's Markdown copy stays out of IIS's
		// response caches, whoever produced it and whether or not the module
		// rewrites it: the kernel cache would answer the agent with the HTML.
		if (innerContext->server_context()->daemon_html_serves_variants()) {
			USHORT ct_len = 0;
			PCSTR ct = pHttpContext->GetResponse()->GetHeader(HttpHeaderContentType, &ct_len);
			if (ct != nullptr && ct_len > 0) {
				const net_instaweb::ContentType* type =
					net_instaweb::MimeTypeToContentType(StringPiece(ct, ct_len));
				if (type != nullptr && type->IsHtmlLike()) {
					DisarmResponseCaches(pHttpContext->GetResponse());
				}
			}
		}

		// An in-place request's response, whoever produced it, stays out of
		// IIS's response caches when the module could optimize its type:
		// those caches would answer later requests for the URL without the
		// module.  Other types (documents, fonts, media, archives) keep IIS's
		// caching.  Decided here, before the response goes out.
		if (innerContext->in_place_candidate()) {
			USHORT ct_len = 0;
			PCSTR ct = pHttpContext->GetResponse()->GetHeader(HttpHeaderContentType, &ct_len);
			if (IsInPlaceOptimizableType(ct, ct_len)) {
				DisarmResponseCaches(pHttpContext->GetResponse());
			}
		}


		//if we get here, we can only be rewriting html
		IHttpResponse * pHttpResponse = pHttpContext->GetResponse();



		if (pHttpResponse == nullptr)
		{
			log(pHttpContext, "OnSendResponse - no pHttpResponse, bail");
			DCHECK(false);
			return RQ_NOTIFICATION_CONTINUE;
		}

		bool more_data = (pProvider->GetFlags() & HTTP_SEND_RESPONSE_FLAG_MORE_DATA) != 0;
		bool mx = pHttpResponse->GetHeadersSuppressed();
		HTTP_RESPONSE *pResponseStruct = pHttpResponse->GetRawHttpResponse();
		if (pResponseStruct == nullptr)
		{
			log(pHttpContext, "OnSendResponse - no pResponseStruct, bail");
			DCHECK(false);
			return RQ_NOTIFICATION_CONTINUE;
		}

		if (!pHttpContext->GetConnection()->IsConnected()) {
			// stop rewriting for disconnected clients.
			if (innerContext->proxy_fetch() != nullptr) {
				log(pHttpContext, "SendResponse -> Connection not connected - bail");
				if (innerContext->daemon_html_capture() != nullptr) {
					innerContext->daemon_html_capture()->NoteAborted();
				}
				// proxy_fetch()->Done() can synchronously tear the request down
				// and free innerContext (HandleDone -> IndicateCompletion ->
				// CleanupStoredContext). Clear state first, Done() last, never
				// touch innerContext afterwards. See iis_proxy_fetch_completion.h.
				// The hand-off precedes the owner release, which precedes Done().
				if (request_context->base_fetch() != nullptr) {
					request_context->base_fetch()->HandOffToCompletion();
				}
				// Done() may free the ProxyFetch: the hold's destructor must not reach it.
				html_worker_hold.Release();
				iis_owner.Release();
				FinishProxyFetchAndLeave<IisInnerRequestContext, ProxyFetch>(innerContext);
				return RQ_NOTIFICATION_PENDING;
			}
		}


		if (innerContext->is_resource() || innerContext->leave())
		{
			log(pHttpContext, "OnSendResponse --- bail");
			//resources are handled completely in onbeginrequest
			return RQ_NOTIFICATION_CONTINUE;
		}
		else
		{
			PCSTR http_request_method = pHttpContext->GetRequest()->GetHttpMethod();
			if (!(StringCaseEqual(http_request_method, "GET") || StringCaseEqual(http_request_method, "POST")))
			{
				log(pHttpContext, "OnSendResponse - not GET or POST, bail");
				innerContext->set_leave(true);
				return RQ_NOTIFICATION_CONTINUE;
			}

			// DaemonHtmlCache: the origin's header table, taken below for an HTML
			// response when the option is on.
			bool daemon_html_wanted = false;
			DaemonHtmlHeaderLines daemon_html_origin;
			if (innerContext->proxy_fetch() == nullptr)
			{
				USHORT ct_len;
				PCSTR ct = pHttpContext->GetResponse()->GetHeader(HttpHeaderContentType, &ct_len);

				if (ct && ct_len > 0)
				{
					log(pHttpContext, "OnSendResponse --- content-type: [%.*s]", ct_len, ct);
					std::string scontent_type;
					scontent_type.append(ct, ct_len);
					// We don't know what this request is, but we only want to send html through
					// to pagespeed.  Check the content type header and find out.
					const net_instaweb::ContentType* content_type = net_instaweb::MimeTypeToContentType(scontent_type);
					if (content_type != nullptr && content_type->IsHtmlLike())
					{
						StringPiece xmicrosoftajax = StringPiece(pHttpContext->GetRequest()->GetHeader("X-MicrosoftAjax"));
						StringPiece xrequestedwith = StringPiece(pHttpContext->GetRequest()->GetHeader("X-Requested-With"));
						StringPiece xprototype = StringPiece(pHttpContext->GetRequest()->GetHeader("X-Prototype-Version"));

						if (xmicrosoftajax.length() > 0 || (xrequestedwith.length() > 0 && StringCaseEqual(xrequestedwith, "XMLHttpRequest")) || xprototype.size() > 0)
						{
							log(pHttpContext, "OnSendResponse --- AJAX request -> no html rewriting.");
							// The plain page this request gets must not be kept by IIS's
							// response caches: they would hand it to every later visitor
							// of the URL without the module, until the file changes.
							DisarmResponseCaches(pHttpResponse);
						}
						else
						{
							innerContext->set_rewrite_html(true);
							// DaemonHtmlCache: the response as the handler produced it,
							// before this module changes anything, for the capture
							// started once the rewriter has it (as on Apache and nginx,
							// a 200 the module rewrites).
							// Without an engine (off, or report-only without a
							// library that publishes the store policy) nothing is
							// copied.
							if (innerContext->server_context()->global_options()->daemon_html_cache() !=
							    net_instaweb::RewriteOptions::kDaemonHtmlCacheOff &&
							    innerContext->server_context()->daemon_html_engine(
							        innerContext->process_context()->site_id()) != nullptr) {
								daemon_html_wanted = true;
								daemon_html_origin = IisResponseHeaderLines(*pResponseStruct);
							}
						}
					}
				}
				else
				{
					log(pHttpContext, "OnSendResponse --- no content type");
				}

				// The in-place recorder judges the response from its status,
				// type and stated length here, before any of the body is read:
				// a response it will not keep is left to IIS as it is, file
				// chunks included.  IIS's response caches are left on only
				// for a refusal the headers of a 200 decided (a type that is
				// never optimized, a length over the limit): every other
				// refusal says nothing lasting about the URL, so later
				// requests for it must still reach the module.
				if (!innerContext->rewrite_html()) {
					const bool had_recorder = innerContext->recorder() != nullptr;
					bool refused_at_headers = false;
					// THE AUTHORIZATION FACT IS TAKEN HERE, after IIS
					// authentication has run: connection-based Windows
					// authentication sends no Authorization header on follow-up
					// requests on one keep-alive connection, so the begin-time
					// header presence alone would read an authenticated request as
					// anonymous and place a private response in a cache other
					// users' requests reach.  One rule for both arms: the serve
					// arm takes its facts at this same point.  When in doubt the
					// request counts as authorized -- nothing is recorded.
					// Deliberately stricter than the other ports, which fold the
					// authentication fact into the request properties and can
					// still record a public response to an authenticated request;
					// this port refuses the whole recording instead.
					if (innerContext->recorder() != nullptr) {
						if (IisRequestIsAuthorized(ReadIisAuthFacts(pHttpContext))) {
							// One line per refused recording, through the site's
							// handler so an operator can see why an authenticated
							// site never records: the alternative silence looks
							// like a broken substrate.
							innerContext->server_context()->message_handler()->Message(
								kInfo,
								"in-place optimization: authorized request, "
								"not recorded: %s",
								innerContext->gurl()->spec_c_str());
							innerContext->recorder()->Fail();
							innerContext->recorder()->DoneAndSetHeaders(nullptr, false);
							innerContext->set_recorder(nullptr);
						}
					}

					// A response IIS executes under another path than the one it
					// routed the request on (a URL Rewrite rule, possibly chosen from
					// a request header) is not this URL's: nothing is recorded.
					if (innerContext->recorder() != nullptr &&
						!IisInPlaceRecordAllowed(pHttpContext)) {
						innerContext->recorder()->Fail();
						innerContext->recorder()->DoneAndSetHeaders(nullptr, false);
						innerContext->set_recorder(nullptr);
					}

					if (pProvider->GetHeadersBeingSent() && innerContext->recorder() != nullptr)
					{
						ResponseHeaders response_headers;
						response_headers.SetDate(innerContext->server_context()->timer()->NowMs());
						IisModuleBaseFetch::PopulateResponseHeaders(pHttpContext, &response_headers);
						GoogleString s;
						StringWriter sw(&s);
						response_headers.WriteAsHttp(&sw, nullptr);
						// A complete response without a stated length: its length is
						// what its body chunks add up to.  Stated to the recorder
						// only, so it can refuse a response over its size limit
						// before any of it is read.
						ULONGLONG body_length = 0;
						if (response_headers.status_code() == 200 &&
							ResponseLengthFromEntityChunks(
								!more_data,
								response_headers.Has(HttpAttributes::kContentLength),
								response_headers.Has(HttpAttributes::kTransferEncoding),
								pResponseStruct->pEntityChunks, pResponseStruct->EntityChunkCount,
								&body_length)) {
							response_headers.SetContentLength(static_cast<int64>(body_length));
							log(pHttpContext,
								"IPRO->no stated length, taken from the body: %s bytes",
								Integer64ToString(static_cast<int64>(body_length)).c_str());
						}
						if (response_headers.status_code() == 200) {
							log(pHttpContext, "IPRO->consider response headers: %s", s.c_str());
							// kFullHeaders only on this port: the headers are
							// complete when the recorder first sees them.  The
							// encoded-refusal therefore happens at Done, after the
							// body has been accumulated (bounded by the recorder's
							// content cap), not here.
							const bool wanted_body = innerContext->recorder()->wants_body();
							innerContext->recorder()->ConsiderResponseHeaders(IproRecorder::kFullHeaders, &response_headers);
							refused_at_headers = wanted_body && !innerContext->recorder()->wants_body();
						}
						else {
							// TODO(oschaaf): for 304, we should be able to cancel out the recorder 
							// without updating any stats. Probably goes for status >200 && < 399.
							// E.g. this is a benign failure, which should just be retried on the next 
							// opportunity. No seriuous consequences here AFAICT, so low priority.
							log(pHttpContext, "IPRO-> abort recording due to status <> 200 (%d)", response_headers.status_code());
							innerContext->recorder()->Fail();
							innerContext->recorder()->DoneAndSetHeaders(nullptr, false);
							innerContext->set_recorder(nullptr);

						}
					}
					if (innerContext->recorder() != nullptr &&
						!innerContext->recorder()->wants_body()) {
						FinishRecorder(pHttpContext, innerContext);
					}
					if (had_recorder && innerContext->recorder() == nullptr &&
						!refused_at_headers) {
						DisarmResponseCaches(pHttpResponse);
					}
				}

				if (!innerContext->rewrite_html() && innerContext->recorder() == nullptr) {
					log(pHttpContext, "OnSendResponse --- no recorder, no html - bail");
					innerContext->set_leave(true);
					return RQ_NOTIFICATION_CONTINUE;
				}

				pHttpResponse->DisableKernelCache();
				auto cp = pHttpResponse->GetCachePolicy();
				auto kcp = cp->GetKernelCachePolicy();
				if (kcp) {
					kcp->Policy = HttpCachePolicyNocache;
					kcp->SecondsToLive = 0;
				}
				auto vbh = cp->GetVaryByHeaders();
				auto vbq = cp->GetVaryByQueryStrings();
				auto vbv = cp->GetVaryByValue();
				auto kcis = cp->GetKernelCacheInvalidatorSet();

				auto ucp = cp->GetUserCachePolicy();
				if (ucp) {
					ucp->Policy = HttpCachePolicyNocache;
				}

				
			}

			// While nothing of this response has been consumed yet, a response
			// whose body cannot be read in full goes out unchanged. Chunks served
			// from the kernel fragment cache cannot be read here at all. File
			// chunks are read into request memory up front and replaced by memory
			// chunks, so a file that changes size between its length lookup and
			// the read can never leave a hole in what the rewriter sees.
			if (innerContext->proxy_fetch() == nullptr &&
				(!AllEntityChunksReadable(pResponseStruct->pEntityChunks, pResponseStruct->EntityChunkCount) ||
				 !ConvertFileChunksToMemory(pResponseStruct->pEntityChunks, pResponseStruct->EntityChunkCount,
					MAXDWORD, &AllocateResponseChunk, pHttpContext)))
			{
				log(pHttpContext, "OnSendResponse --- response has chunks that cannot be read, bail");
				if (innerContext->recorder() != nullptr) {
					innerContext->recorder()->Fail();
					innerContext->recorder()->DoneAndSetHeaders(nullptr, false);
					innerContext->set_recorder(nullptr);
				}
				innerContext->set_leave(true);
				return RQ_NOTIFICATION_CONTINUE;
			}

			// TODO(oschaaF): if first time, and we want to rewrite html, etc
			if (innerContext->rewrite_html() && innerContext->proxy_fetch() == nullptr)
			{
				if (innerContext->recorder() != nullptr) {
					innerContext->recorder()->Fail();
					innerContext->recorder()->DoneAndSetHeaders(nullptr, false);
					innerContext->set_recorder(nullptr);
					// release any pagespeed request pointer we have from IPRO here.
				}

				log(pHttpContext, "OnSendResponse --- Create base fetch for sending HTML into PSOL");
				// TODO(oschaaf): we can create the base fetch later, we just need the request headers.
				// Fix that later
				innerContext->createNewPageSpeedRequestPointer();
				request_context->set_base_fetch(new IisModuleBaseFetch(pHttpContext, FetchType::kHtml, innerContext->process_context()->handler(), innerContext->GetPagespeedRequestContext(), innerContext));

				size_t len = 0;
				for (int c = 0; c < pResponseStruct->EntityChunkCount; c++)
				{
					char * data = nullptr;


					HTTP_DATA_CHUNK *currentchunk = pResponseStruct->pEntityChunks + c;
					switch (currentchunk->DataChunkType)
					{
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkFromMemory:
						len += currentchunk->FromMemory.BufferLength;
						break;
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkFromFragmentCache:
						len += 10; // should have content
						break;
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkFromFragmentCacheEx:
						len += 10; // should have content
						break;
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkFromFileHandle:
						/*auto lng=currentchunk->FromFileHandle.ByteRange.Length.QuadPart;
						if (lng==-1) lng=100;*/

						len += 10; // should have content
						break;
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkTrailers:
						// Trailer delivery in the HTTP Server API is reserved
						// for a future release (the pTrailers fields must be
						// NULL today), so a chunk of this kind is never
						// delivered in pEntityChunks.
						break;
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkFromWinHttpFastForwarding:
						// An internal WinHttp transport construct: its payload
						// is all reserved bytes, and it never appears in a
						// server-side response entity chunk.
						break;
					case HTTP_DATA_CHUNK_TYPE::HttpDataChunkMaximum:
						// Sentinel that terminates the enumeration; never
						// delivered as an actual chunk type.
						break;
					}

				}
				if (len == 0 && !pProvider->GetHeadersBeingSent())
				{
					log(pHttpContext, "no content,no headers!");
				}

				ResponseHeaders hdrs;
				{
					HTTP_RESPONSE *resp = pResponseStruct;
					for (int i = resp->Headers.UnknownHeaderCount - 1; i >= 0 && resp->Headers.pUnknownHeaders != nullptr; i--)
					{
						HTTP_UNKNOWN_HEADER *hdr = &resp->Headers.pUnknownHeaders[i];
						std::string header(hdr->pName);
						if (header == "PageSpeed" ||
							header == "PageSpeedFilters" ||
							header == "PageSpeedCssFlattenMaxBytes" ||
							header == "PageSpeedCssImageInlineMaxBytes" ||
							header == "PageSpeedCssInlineMaxBytes" ||
							header == "PageSpeedImageInlineMaxBytes" ||
							header == "PageSpeedJsInlineMaxBytes"
							)
						{
							hdrs.Add(hdr->pName, hdr->pRawValue);
							pHttpContext->GetResponse()->DeleteHeader(hdr->pName);
						}
					}
				}

				// If null, that means use global options.
				net_instaweb::RewriteOptions* tmp = nullptr;
				GoogleString pagespeed_query_params;
				GoogleString pagespeed_option_cookies;

				bool ok = determine_options(pHttpContext, innerContext, innerContext->base_fetch()->request_headers()
					, &hdrs
					//innerContext->base_fetch()->response_headers()
					, &tmp, innerContext->base_fetch()->request_context(), innerContext->gurl(), &pagespeed_query_params, &pagespeed_option_cookies);
				std::unique_ptr<net_instaweb::RewriteOptions> custom_options(tmp);

				if (!ok)
				{
					log(pHttpContext, "determine options failed!");
					innerContext->set_leave(true);
					DropUnstartedBaseFetch(innerContext);
					return RQ_NOTIFICATION_FINISH_REQUEST;
				}

				PSOCKADDR_IN addr_in = (PSOCKADDR_IN)pHttpContext->GetRequest()->GetLocalAddress();
				GoogleString ip_address = GetIPString((PSOCKADDR)addr_in);

				RewriteOptions* remote_options = ps_determine_remote_options(innerContext->server_context(), ip_address, *innerContext->gurl());
				if (remote_options != nullptr) {
					if (custom_options.get() == nullptr) {
						custom_options.reset(innerContext->server_context()->global_options()->Clone());
					}
					MergeRemoteOptions(*remote_options, *innerContext->experiment_assignment(), custom_options.get());
					delete remote_options;
					remote_options = nullptr;
				}

				net_instaweb::RewriteOptions* options;
				if (custom_options.get() == nullptr)
				{
					options = innerContext->server_context()->global_options();

				}
				else
				{
					innerContext->server_context()->ComputeSignature(custom_options.get());
					options = custom_options.get();
				}

				RequestContextPtr ctx = innerContext->GetPagespeedRequestContext();
				ctx->set_options(options->ComputeHttpOptions());
				if (!options->enabled() || !options->IsAllowed(innerContext->gurl()->spec_c_str()))
				{
					log(pHttpContext, "pagespeed disabled");
					DropUnstartedBaseFetch(innerContext);
					innerContext->set_leave(true);
					return RQ_NOTIFICATION_CONTINUE;
				}
				else {
					CountIisAgentClassPage(pHttpContext, innerContext);
					
					if (pProvider->GetHeadersBeingSent())
					{
						//remove the transfer-encoding header before sending it to pagespeed,
						//as we will decode it.
						HTTP_KNOWN_HEADER transfer_encoding
							= pHttpContext->GetResponse()->GetRawHttpResponse()->Headers.KnownHeaders[HttpHeaderTransferEncoding];

						HTTP_KNOWN_HEADER content_encoding
							= pHttpContext->GetResponse()->GetRawHttpResponse()->Headers.KnownHeaders[HttpHeaderContentEncoding];

						if (pHttpContext->GetResponse()->GetHeader("X-Page-Speed"))
						{
							log(pHttpContext, "OnSendResponse ---  content is already rewritten, don't rewrite");
							DropUnstartedBaseFetch(innerContext);
							innerContext->set_leave(true);
							return RQ_NOTIFICATION_CONTINUE;
						}
						USHORT http_status = pHttpContext->GetResponse()->GetRawHttpResponse()->StatusCode;
						if (http_status != 200)
						{
							log(pHttpContext, "OnSendResponse ---  http response status code <> 200, don't rewrite");
							DropUnstartedBaseFetch(innerContext);
							innerContext->set_leave(true);
							return RQ_NOTIFICATION_CONTINUE;
						}

						if (content_encoding.pRawValue != nullptr && content_encoding.RawValueLength > 0)
						{
							GoogleString encoding;
							GzipInflater* inflater =
								NewContentEncodingInflater(content_encoding, &encoding);

							if (inflater == nullptr)
							{
								log(pHttpContext, "OnSendResponse ---  unknown encoding %s", encoding.c_str());
								if (daemon_html_wanted) {
									StartDaemonHtmlCapture(pHttpContext, innerContext, options,
										daemon_html_origin, /*inflated=*/false,
										/*unreadable_coding=*/true);
								}
								DropUnstartedBaseFetch(innerContext);
								
								innerContext->set_leave(true);
								return RQ_NOTIFICATION_CONTINUE;
							}
							else
							{
								log(pHttpContext, "adding inflater for [%s], and removing content encoding header", encoding.c_str());
								inflater->Init();
								inflater->set_max_inflated_bytes(GzipInflater::kMaxInflatedHtmlBytes);
								request_context->set_inflater(inflater);
								pHttpContext->GetResponse()->DeleteHeader("Content-Encoding");
							}
						}

						if (transfer_encoding.pRawValue != nullptr || transfer_encoding.RawValueLength > 0)
						{
							innerContext->set_chunked(true);
							pHttpContext->GetResponse()->DeleteHeader("Transfer-Encoding");
						}
						request_context->base_fetch()->PopulateResponseHeaders(pHttpContext, request_context->base_fetch()->response_headers());
					}
				}

				net_instaweb::RewriteDriver* driver;
				bool page_callback_added = false;
				std::unique_ptr<ProxyFetchPropertyCallbackCollector>
					property_callback(
					ProxyFetchFactory::InitiatePropertyCacheLookup(
					false /* is_resource_fetch */,
					*innerContext->gurl(),
					innerContext->server_context(),
					options,
					innerContext->base_fetch()));


				if (custom_options.get() == nullptr)
				{
					driver = innerContext->server_context()->NewRewriteDriver(ctx);
				}
				else
				{
					// NewCustomRewriteDriver takes ownership of custom_options.
					driver = innerContext->server_context()->NewCustomRewriteDriver(custom_options.release(), ctx);
				}
				IisModuleBaseFetch* bf = (IisModuleBaseFetch*)innerContext->base_fetch();
				driver->SetRequestHeaders(*innerContext->base_fetch()->request_headers());
				// The HTML driver is not stored on the inner context (unlike
				// the classic in-place driver), so CollectHeaders cannot read
				// the flag from there: hand it the resolved options' value.
				bf->set_modify_cache_headers(driver->options()->modify_caching_headers());
#ifdef IISPEEDHASFLUSH
				bf->set_flush_html(driver->options()->flush_html());
#endif
				ProxyFetch* f = innerContext->server_context()->fetch_factory()->CreateNewProxyFetch(
					innerContext->gurl()->Spec().as_string(), innerContext->base_fetch(), driver,
					property_callback.release() /* property_callback */,
					nullptr /* original_content_fetch */);

				innerContext->set_proxy_fetch(f);
				// Before the first Write: the rewriter must not touch the shared
				// response headers until CollectHeaders below has copied them.
				html_worker_hold.Arm(f);
				// The rewriter now exists and may produce output on its own
				// threads; this thread keeps the right to touch the response.
				iis_owner.Arm(bf);
				// DaemonHtmlCache: the response is the rewriter's now.  Its body
				// is recorded below as the rewriter reads it, in this send and
				// any later one, always before this module clears the response;
				// the rewritten output is written later and never comes back
				// through this notification.
				if (daemon_html_wanted && pProvider->GetHeadersBeingSent() &&
					pResponseStruct->StatusCode == 200) {
					StartDaemonHtmlCapture(pHttpContext, innerContext, options,
						daemon_html_origin, request_context->inflater() != nullptr,
						/*unreadable_coding=*/false);
				}
				log(pHttpContext, "OnSendResponse ---  proxy fetch set - [%p]", innerContext->proxy_fetch());
				} // if (innerContext->proxy_fetch() == NULL && innerContext->base_fetch() != NULL) 





			log(pHttpContext, "inspect ---  %d chunks", (int)(pResponseStruct->EntityChunkCount));

			for (int c = 0; c < pResponseStruct->EntityChunkCount; c++)
			{
				char * data = nullptr;
				size_t len=0;
				bool unreadable = false;

				HTTP_DATA_CHUNK *currentchunk=pResponseStruct->pEntityChunks+c;
				IisModuleBaseFetch* bf = (IisModuleBaseFetch*) innerContext->base_fetch();
#ifdef IISPEEDHASFLUSH
				if (bf->HasChunk(currentchunk)) {
					continue;
				}
#endif
				log(pHttpContext, "OnSendResponse --- chunk address - [%p]", currentchunk);

				switch (currentchunk->DataChunkType)
				{
				case HttpDataChunkFromMemory:
					data = (char*)currentchunk->FromMemory.pBuffer;
					len = currentchunk->FromMemory.BufferLength;
					break;
				case HttpDataChunkFromFileHandle: {
					// The file can change size between the length lookup and the
					// read, so anything but exactly the looked-up length counts as
					// a failed read. The request buffer size is a DWORD.
					ULONGLONG file_length = 0;
					ULONGLONG file_read = 0;
					bool read_ok = ResolveFileChunkLength(*currentchunk, MAXDWORD, &file_length);
					if (read_ok && file_length > 0)
					{
						data = (char*)pHttpContext->AllocateRequestMemory((DWORD)file_length);
						read_ok = data != nullptr &&
							SUCCEEDED(ReadFileChunkInto(*currentchunk, data, file_length, &file_read)) &&
							file_read == file_length;
					}
					if (read_ok)
					{
						len = (size_t)file_length;
					}
					else
					{
						unreadable = true;
					}
				} break;

				default:
					unreadable = true;
					break;
				}

				if (unreadable)
				{
					innerContext->process_context()->handler()->Message(net_instaweb::kWarning,
						"Could not read a response body chunk of [%s]", innerContext->url());
					if (innerContext->proxy_fetch() == nullptr)
					{
						// Nothing of this response has been consumed: let it go out
						// unchanged.
						if (innerContext->recorder() != nullptr) {
							innerContext->recorder()->Fail();
							innerContext->recorder()->DoneAndSetHeaders(nullptr, false);
							innerContext->set_recorder(nullptr);
						}
						innerContext->set_leave(true);
						return RQ_NOTIFICATION_CONTINUE;
					}
					// The rewriter already holds part of the response, so it can
					// neither go out unchanged nor be completed without a hole.
					// A truncated connection is the honest outcome: a client or
					// cache never takes the incomplete body for the whole one.
					if (innerContext->daemon_html_capture() != nullptr) {
						innerContext->daemon_html_capture()->NoteBodyBroken();
						innerContext->daemon_html_capture()->NoteAborted();
					}
					pHttpContext->GetResponse()->ResetConnection();
					break;
				}

				if (len > 0)
				{
					Dechunker *dechunker = innerContext->get_dechunker(); // dechunker does pass-through when not in chu nk mode
					dechunker->FeedChunk(data, len);
					while (dechunker->ParseNext())
					{
						if (dechunker->HasData())
						{
							size_t datablocklength;
							char *datablock;
							dechunker->GetDataBlock(&datablock, &datablocklength);
							if (datablocklength)
							{
								log(pHttpContext, "send chunk [%p] of %ld bytes into psa", datablock, datablocklength);

								//request_context->base_fetch()->SetLastWrite(GetTickCount());
								GzipInflater* inflater = request_context->inflater();
								if (inflater == nullptr)
								{
									if (innerContext->daemon_html_capture() != nullptr) {
										innerContext->daemon_html_capture()->AddBody(datablock, datablocklength);
									}
									if (innerContext->proxy_fetch() != nullptr) {
										innerContext->proxy_fetch()->Write(StringPiece(datablock, datablocklength), innerContext->process_context()->handler());
									}
									if (innerContext->recorder() != nullptr) {
										innerContext->recorder()->Write(StringPiece(datablock, datablocklength), innerContext->process_context()->handler());
									}
								}
								else
								{
									char buf[net_instaweb::kStackBufferSize];
									inflater->SetInput(datablock, datablocklength);

									while (inflater->HasUnconsumedInput())
									{
										int num_inflated_bytes = inflater->InflateBytes(buf, net_instaweb::kStackBufferSize);
										if (num_inflated_bytes < 0)
										{
											if (innerContext->daemon_html_capture() != nullptr) {
												innerContext->daemon_html_capture()->NoteBodyBroken();
											}
											if (inflater->limit_exceeded())
											{
												innerContext->process_context()->handler()->Message(net_instaweb::kWarning, "Compressed HTML inflates to more than %d bytes", static_cast<int>(GzipInflater::kMaxInflatedHtmlBytes));
											}
											else
											{
												innerContext->process_context()->handler()->Message(net_instaweb::kWarning, "Corrupted inflation");
											}
										}
										else if (num_inflated_bytes > 0)
										{
											if (innerContext->daemon_html_capture() != nullptr) {
												innerContext->daemon_html_capture()->AddBody(buf, num_inflated_bytes);
											}
											if (innerContext->proxy_fetch() != nullptr) {
												innerContext->proxy_fetch()->Write(StringPiece(buf, num_inflated_bytes), innerContext->process_context()->handler());
											}
											if (innerContext->recorder() != nullptr) {
												innerContext->recorder()->Write(StringPiece(buf, num_inflated_bytes), innerContext->process_context()->handler());
											}

										}
									}

								}
							}
								}
							}
#ifdef IISPEEDHASFLUSH
					innerContext->proxy_fetch()->Flush(innerContext->process_context()->handler());
#endif
						}
				else
				{
					log(pHttpContext, "0 length chunk received");
				}
					} //for (int c=0;c<pResponseStruct->EntityChunkCount;c++)


			// More of the response follows, but the recorder has seen enough
			// to know it will not keep it (over its size limit): the rest
			// goes out without this module.
			if (more_data && innerContext->recorder() != nullptr &&
				innerContext->proxy_fetch() == nullptr &&
				!innerContext->recorder()->wants_body()) {
				FinishRecorder(pHttpContext, innerContext);
				innerContext->set_leave(true);
			}

			if (!more_data && innerContext->recorder() != nullptr)  {
				// The recorder reads but does not take ownership of the
				// headers (in_place_resource_recorder.h), so they live on
				// the stack like the ones offered to ConsiderResponseHeaders
				// above; a heap allocation here leaks per recorded response.
				ResponseHeaders response_headers;
				response_headers.SetDate(innerContext->server_context()->timer()->NowMs());
				IisModuleBaseFetch::PopulateResponseHeaders(pHttpContext, &response_headers);
				GoogleString s;
				StringWriter sw(&s);
				response_headers.WriteAsHttp(&sw, nullptr);
				log(pHttpContext, "IPRO recorded. Final response headers: %s", s.c_str());
				innerContext->recorder()->DoneAndSetHeaders(&response_headers, true);
				innerContext->set_recorder(nullptr);
			}

			if (innerContext->proxy_fetch() != nullptr)
			{
				if (true)
				{
					IisModuleBaseFetch* bf = (IisModuleBaseFetch*)innerContext->base_fetch();
					log(pHttpContext, "Clearing response");
					pHttpResponse->Clear();
					// oschaaf: not sure if this adds any value:
					pResponseStruct->EntityChunkCount=0;
					// Clear() wiped the headers set at the top of this
					// notification; the rewritten response below still
					// deserves the local-only daemon init-status value.
					SetDaemonInitStatusHeaderIfLocal(pHttpContext, innerContext);
#ifdef IISPEEDHASFLUSH
					if (bf->need_flush() ) { 
						log(pHttpContext, "Need flush");
						DWORD bytessent=0;
						bf->SendData(innerContext->process_context()->handler(), true);
						pHttpResponse->Flush(false,true,&bytessent);
						bf->set_need_flush(false);
					}
					else
					{
						log(pHttpContext, "Do not need flush");
					}
#endif
				}
				else
					log(pHttpContext, "Not clearing response");

				// oschaaf: when iis decides to sent the headers, but pagespeed hasn't indicated they are complete yet, 
				// this hack force pulls them, and sends that out. 
				// that is the best we can do. we should probably disable certain filters in this case (move_meta_tags_to_head)
				if (pProvider->GetHeadersBeingSent() && !request_context->base_fetch()->headers_collected())
				{
					log(pHttpContext, "force collect headers");
					if (!html_worker_hold.armed()) {
						// IIS sends the headers in a later send than the one that
						// created the rewriter, so the rewriter may be editing them
						// while they are copied. Not expected; counted so a run
						// can show it never happens.
						innerContext->process_context()->handler()->Message(net_instaweb::kWarning,
							"Response headers of [%s] copied while the rewriter was not held", innerContext->url());
						innerContext->server_context()->NoteHtmlHeadersCollectedUnheld();
					}
					IisModuleBaseFetch* bf = (IisModuleBaseFetch*)innerContext->base_fetch();
					if (true || bf->get_flush_html()) { // if we want to flush, buffering needs to be turned off						
						log(pHttpContext, "OnSendResponse --- disable buffering [%p]", innerContext->proxy_fetch());
						pHttpContext->GetResponse()->DisableBuffering();
					}
					request_context->base_fetch()->CollectHeaders();
				}
				// The headers are in IIS (or, when IIS did not send them in this
				// send, HandleDone copies them after the rewrite): the rewriter
				// may run. Before Done() below, which may free the ProxyFetch.
				html_worker_hold.Release();

				if (!more_data)/*not chunked, seen final chunk*/
				{
					if (innerContext->daemon_html_capture() != nullptr) {
						// An inflated body is whole only when the inflater reached
						// the end of its stream: a truncated gzip body is not.
						GzipInflater* body_inflater = request_context->inflater();
						innerContext->daemon_html_capture()->NoteBodyEnd(
							body_inflater == nullptr || body_inflater->finished());
						// A commit follows when IIS releases the request.
						innerContext->NoteDaemonHtmlBodyEnded();
					}
					log(pHttpContext, "OnSendResponse: call proxy_fetch->Done(), return pending");
					// The hand-off must precede Done(): it reads innerContext's
					// base_fetch, and Done() can synchronously free innerContext.
					// After it only HandleDone touches the response, so this
					// thread gives up its right before Done() (the fetch may be
					// freed by then).
					request_context->base_fetch()->HandOffToCompletion();
					// Done() may free the ProxyFetch: the hold's destructor must not reach it.
					html_worker_hold.Release();
					iis_owner.Release();
					// proxy_fetch()->Done() can synchronously run the request
					// teardown (HandleDone -> IndicateCompletion ->
					// CleanupStoredContext) which deletes innerContext. Clear state
					// first, Done() last, and touch neither innerContext nor
					// request_context afterwards. See iis_proxy_fetch_completion.h.
					FinishProxyFetchAndLeave<IisInnerRequestContext, ProxyFetch>(innerContext);
					return RQ_NOTIFICATION_PENDING;
				}
				else {
					CHECK(!innerContext->leave());
					log(pHttpContext, "expecting more data");
				}
				/*else
				return RQ_NOTIFICATION_PENDING;*/
			} //proxy_fetch != NULL
				} // !innerContext->is_resource() && !innerContext->leave()


		return RQ_NOTIFICATION_CONTINUE;
			}

	REQUEST_NOTIFICATION_STATUS
		IisHttpModule::OnAsyncCompletion(
		IN IHttpContext * pHttpContext,
		IN DWORD dwNotification,
		IN BOOL fPostNotification,
		IN IHttpEventProvider * pProvider,
		IN IHttpCompletionInfo * pCompletionInfo
		)
	{
		// Zero-copy aliased serve (CycloneZeroCopyServe): the per-chunk
		// async flush completions of the resource serve land here (the
		// request is parked in RQ_RESOLVE_REQUEST_CACHE -- hence the
		// notification check, a cheap guard against any spurious completion from a
		// different pipeline stage); route them to the serve driver.  The
		// base fetch is guaranteed alive: the inner request context holds
		// a reference until CleanupStoredContext, which cannot run while a
		// notification/completion is outstanding.
		// This handler keeps the site state until its thread leaves the
		// module.
		ModuleEntry<IisProcessContext> entry;
		if (!entry.entered()) {
			// The module is stopping.  A resource that is being sent in
			// parts cannot be completed: the connection is reset, so no
			// client or cache takes what was sent for the whole resource.
			IisModuleRequestContext* stopped_context =
			    IisModuleRequestContext::GetRequestContext(pHttpContext);
			if (dwNotification == RQ_RESOLVE_REQUEST_CACHE &&
			    stopped_context != nullptr &&
			    stopped_context->GetInnerContext() != nullptr &&
			    stopped_context->base_fetch() != nullptr &&
			    stopped_context->base_fetch()->HasActiveZeroCopyServe() &&
			    pHttpContext->GetResponse() != nullptr) {
				pHttpContext->GetResponse()->ResetConnection();
			}
			return RQ_NOTIFICATION_CONTINUE;
		}
		if (dwNotification == RQ_RESOLVE_REQUEST_CACHE)
		{
			IisModuleRequestContext* request_context =
			    IisModuleRequestContext::GetRequestContext(pHttpContext);
			if (request_context != nullptr &&
			    request_context->GetInnerContext() != nullptr)
			{
				entry.Hold(request_context->GetInnerContext()->process_context());
				IisModuleBaseFetch* bf = request_context->base_fetch();
				if (bf != nullptr && bf->HasActiveZeroCopyServe())
				{
					HRESULT completion_status =
					    (pCompletionInfo != nullptr)
					        ? pCompletionInfo->GetCompletionStatus()
					        : S_OK;
					return bf->OnZeroCopyCompletion(completion_status);
				}
			}
		}
		if (nullptr != pCompletionInfo)
		{
			// Create strings for completion information.
			char szNotification[256] = "";
			char szBytes[256] = "";
			char szStatus[256] = "";

			// Retrieve and format the completion information.
			sprintf_s(szNotification, 255, "Notification: %u",
				dwNotification);
			sprintf_s(szBytes, 255, "Completion Bytes: %u",
				pCompletionInfo->GetCompletionBytes());
			sprintf_s(szStatus, 255, "Completion Status: 0x%08x",
				pCompletionInfo->GetCompletionStatus());
			// Create an array of strings.
			LPCSTR szBuffer[3] = { szNotification, szBytes, szStatus };
			log(pHttpContext, "%s %s %s", szBuffer[0], szBuffer[1], szBuffer[2]);
			
			
			return RQ_NOTIFICATION_CONTINUE;
			//CHECK(false);

			// Write the strings to the Event Viewer.
		}

		// Return processing to the pipeline.
		return RQ_NOTIFICATION_CONTINUE;
	}

	

	/*::ReadFileChunk(HTTP_DATA_CHUNK *chunk, char *buf)
	{
	OutputDebugStringA("ReadFileChunk!");

	OVERLAPPED ovl;
	DWORD dwDataStartOffset;
	ULONGLONG bytesTotal = 0;
	BYTE *	pIoBuffer = NULL;
	HANDLE	hIoEvent = INVALID_HANDLE_VALUE;
	HRESULT hr = S_OK;

	hIoEvent = CreateEvent(NULL,  // security attr
	FALSE, // manual reset
	FALSE, // initial state
	NULL); // name
	if (hIoEvent == NULL)
	{
	hr = HRESULT_FROM_WIN32(GetLastError());
	goto Done;
	}


	DWORD m_dwPageSize = process_context()->page_size();

	ULONGLONG offset = chunk->FromFileHandle.ByteRange.StartingOffset.QuadPart;
	ULONGLONG toreadtotal= chunk->FromFileHandle.ByteRange.Length.QuadPart;


	while(toreadtotal>0)
	{
	DWORD bytesRead = 0;
	DWORD toRead=m_dwPageSize; // get this with
	GetFileInformationByHandleEx(chunk->FromFileHandle.FileHandle
	if (toreadtotal<toRead) toRead=toreadtotal;
	int was_eof = 0;
	ZeroMemory(&ovl, sizeof ovl);
	ovl.hEvent     = hIoEvent;
	ovl.Offset = (DWORD)offset;
	ovl.OffsetHigh = offset >> 32;



	if (!ReadFile(chunk->FromFileHandle.FileHandle,
	buf,
	toRead,
	NULL,
	&ovl))
	{
	DWORD dwErr = GetLastError();


	switch (dwErr)
	{
	case ERROR_IO_PENDING:
	//
	// GetOverlappedResult can return without waiting for the
	// event thus leaving it signalled and causing problems
	// with future use of that event handle, so just wait ourselves
	//
	WaitForSingleObject(ovl.hEvent, INFINITE); // == WAIT_OBJECT_0);

	if (!GetOverlappedResult(
	chunk->FromFileHandle.FileHandle,
	&ovl,
	&bytesRead,
	TRUE))
	{
	dwErr = GetLastError();

	switch(dwErr)
	{
	case ERROR_HANDLE_EOF:
	was_eof = 1;
	break;

	default:
	hr = HRESULT_FROM_WIN32(dwErr);
	goto Done;
	}
	}
	break;

	case ERROR_HANDLE_EOF:
	was_eof = 1;
	break;

	default:
	hr = HRESULT_FROM_WIN32(dwErr);
	goto Done;
	}
	}

	buf+=bytesRead;
	toreadtotal-=bytesRead;
	offset+=bytesRead;

	if(was_eof != 0)
	{
	chunk->FromFileHandle.ByteRange.Length.QuadPart = bytesTotal;
	break;
	}
	}

	Done:

	if(INVALID_HANDLE_VALUE != hIoEvent)
	{
	CloseHandle(hIoEvent);
	}

	return hr;
	}*/



	void IisHttpModule::log(IHttpContext* c, const char * msg, ...)
	{

		if (REDUCE_LOG)
			return;

		int lvl = 0;
		IHttpContext * p = c;
		while (p != p->GetRootContext())
		{
			lvl++;
			p = p->GetParentContext();
		}

		std::string tabs;
		while (lvl > 0) {
			tabs.append("    ");
			--lvl;
		}
		char *m = new char[1024 * 32];
		va_list vl;
		va_start(vl, msg);
		vsnprintf(m, 1024*32, msg, vl);
		va_end(vl);

		module_creator_->message_handler()->Message(net_instaweb::kInfo, "%s[%p]: %s", tabs.c_str(), c, m);
		delete[] m;
	}






	IisModuleRequestContext* IisHttpModule::CreateRequestContext(IHttpContext *pHttpContext, std::string site_root, char *url, int url_len, GoogleUrl *gurl, IisProcessContext** failed_pc, bool* unplugged)
	{
		if (failed_pc != nullptr) {
			*failed_pc = nullptr;
		}
		GoogleString site_app_id = ws2s(pHttpContext->GetApplication()->GetApplicationId());
		GoogleString id;
		int slashes = 0;
		for (size_t i = 0; i < site_app_id.size(); i++) {
			if (site_app_id[i] == '/') {
				slashes++;
				if (slashes > 3) {
					id.push_back('.');
				}
			}
			else {
				if (slashes > 2) {
					id.push_back(site_app_id[i]);
				}
			}
		}

		GoogleString path = FindConfigFile(ws2s(pHttpContext->GetApplication()->GetApplicationPhysicalPath()));
		auto process_context = this->process_context(id, site_root, path);
		if (!process_context) {
			// No process context — module-factory failed to even allocate
			// one. Leave failed_pc null; caller falls back to the generic
			// "startup-failed" page.
			return nullptr;
		}
		if (!process_context->ok()) {
			log(pHttpContext, "process_context->ok() returned false");
			if (failed_pc != nullptr) {
				*failed_pc = process_context;
			}
			return nullptr;
		}

		// The IIS site this request belongs to: its id and its name, as UTF-8.
		IHttpSite* site = pHttpContext->GetSite();
		const uint32_t iis_site_id = site != nullptr ? site->GetSiteId() : 0;
		PCWSTR iis_site_name = site != nullptr ? site->GetSiteName() : nullptr;
		const GoogleString iis_site_name_utf8 =
			iis_site_name != nullptr ? ws2utf8(iis_site_name) : GoogleString();
		auto server_context = process_context->GetServerContext(id, gurl->Host().as_string().c_str(), gurl->EffectiveIntPort(),
			path.c_str(), iis_site_id, iis_site_name_utf8);
		if (server_context == nullptr) {
			log(pHttpContext, "process_context->GetServerContext() returned null");
			// GetServerContext sets init_failure_kind_ on the diagnostic
			// failure paths (PostConfig / cache path); surface that.
			if (failed_pc != nullptr) {
				*failed_pc = process_context;
			}
			return nullptr;
		}
		if (server_context->global_options()->unplugged()) {
			*unplugged = true;
			return nullptr;
		}

		// With RespectXForwardedProto on, X-Forwarded-Proto sets the scheme of
		// the request URL, as on Apache and nginx.  Only the scheme changes.
		PCSTR forwarded_proto = pHttpContext->GetRequest()->GetHeader("X-Forwarded-Proto");
		GoogleString forwarded_url(url);
		const IisForwardedProto forwarded = IisApplyXForwardedProto(
			server_context->global_options()->respect_x_forwarded_proto(),
			forwarded_proto != nullptr ? StringPiece(forwarded_proto) : StringPiece(),
			&forwarded_url);
		if (forwarded == IisForwardedProto::kUnsupported) {
			server_context->message_handler()->Message(kWarning,
				"Unsupported X-Forwarded-Proto: %s for URL %s protocol not changed.",
				forwarded_proto, url);
		} else if (forwarded == IisForwardedProto::kApplied &&
			GoogleUrl(forwarded_url).IsWebValid()) {
			char* forwarded_buffer = (char*)pHttpContext->AllocateRequestMemory(
				static_cast<DWORD>(forwarded_url.size() + 1));
			if (forwarded_buffer != nullptr) {
				memcpy(forwarded_buffer, forwarded_url.c_str(), forwarded_url.size() + 1);
				url = forwarded_buffer;
				url_len = static_cast<int>(forwarded_url.size()) + 1;
				gurl->Reset(forwarded_url);
				log(pHttpContext, "xf-proto processed url [%s]", url);
			}
		}

		bool is_resource = server_context->IsPagespeedResource(*gurl);

		PSOCKADDR_IN addr_in = (PSOCKADDR_IN)pHttpContext->GetRequest()->GetLocalAddress();
		GoogleString ip_address = GetIPString((PSOCKADDR)addr_in);

		// TODO:!!!!! is_resource => kHtml, etc?
		IisModuleRequestContext* ctx = new IisModuleRequestContext(pHttpContext, is_resource, url, url_len, gurl, process_context, server_context,
			(int)ntohs(addr_in->sin_port), ip_address);
		// The request context now owns the process context reference and
		// releases it when the request ends.
		process_context__.Claim();
		return ctx;

	}

}
// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#ifndef IISASYNCURLFETCHER_H
#define IISASYNCURLFETCHER_H
#include "pagespeed/iis/asyncwinhttp.h" 
#include "net/instaweb/http/public/http_response_parser.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/url_async_fetcher.h"
//#include "net/instaweb/http/public/url_pollable_async_fetcher.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"

#include "pagespeed/iis/iis_message_handler.h"

using namespace ASyncWinHTTP;

namespace net_instaweb {

class IisAsyncWorker;

class IisAsyncUrlFetcher: public UrlAsyncFetcher
{
	CRITICAL_SECTION cs;
	std::list<IisAsyncWorker *> asyncworkers;
	bool fetcher_supports_https_;
	bool allow_self_signed_;
public:
	IisAsyncUrlFetcher();
	void StopFetch(IisAsyncWorker *worker);
	~IisAsyncUrlFetcher() override;
	bool SupportsHttps() const override { return fetcher_supports_https_; }
	void Fetch(const GoogleString& url,
	           MessageHandler* message_handler,
	           AsyncFetch* fetch) override;

	// Derive the host string used for the outbound WinHTTP request.
	// Returns explicit_host_header if non-null; otherwise extracts
	// HostAndPort from `url`. Extracted as a static helper so its
	// lifetime contract (returns by value to give the caller a stable
	// std::string) is testable without WinHTTP. See comment in
	// iis_async_url_fetcher.cpp for the dangling-pointer bug this
	// replaces, and iis_async_url_fetcher_test.cc for the regression
	// guard.
	static GoogleString DeriveHost(const char* explicit_host_header,
	                               const GoogleString& url);

	// Since the underlying fetcher is blocking, there can never be
	// any outstanding fetches.
	virtual int Poll(int64 max_wait_ms);

	void set_fetcher_supports_https(bool val) { fetcher_supports_https_ = val; }

	// Applies a FetchHttps directive, parsed as whole comma-separated
	// keywords by the parser every fetcher shares (HttpsFetchOptions), with
	// the meaning the curl fetcher gives them: https URLs are fetched only
	// when "enable" is in effect, and allow_self_signed or
	// allow_unknown_certificate_authority accept self-signed or untrusted
	// certificates while the host name is still verified.
	// allow_certificate_not_yet_valid has no WinHTTP equivalent on its own
	// and is ignored with a warning. An unparsable directive turns https
	// fetching off. Returns false, after logging an error, in that case.
	bool SetHttpsOptions(StringPiece directive, MessageHandler* handler);

	// When set, the WinHTTP fetcher accepts self-signed or untrusted
	// certificates on https fetches; the host name is still verified (off by
	// default).
	bool allow_self_signed() const { return allow_self_signed_; }
	void set_allow_self_signed(bool val) { allow_self_signed_ = val; }

	bool shutting_down_;
	void ShutDown() override;


};


class IisAsyncWorker :public ASyncWinHTTP::WinHTTPEvents
{
	net_instaweb::IisAsyncUrlFetcher *fetcher;
	ASyncWinHTTP::WinHTTP client;
	AsyncFetch *fetch;
	MessageHandler *messagehandler;
	HttpResponseParser *parser;
	std::vector<char> myData;
	GoogleString url_;  // retained so a failed completion can name the URL
	// Content bytes actually delivered to OnData. A completion that reports Ok but
	// delivered nothing is what PSOL classifies as kFetchStatusEmpty, and it costs the
	// parent page five minutes of un-rewritten HTML. Count them so it cannot be silent.
	int64 content_bytes_;
	// Deferred-deletion handshake with IisAsyncUrlFetcher; both flags are
	// only touched under the fetcher's critical section. WinHTTP can
	// complete a request synchronously, so OnCompleted -> StopFetch can run
	// re-entrantly on the SAME thread from inside client.GetUrl() (a
	// CRITICAL_SECTION is reentrant for its owner) — deleting the worker
	// there frees the object GetUrl() is still executing on.
	// StopFetch instead marks the worker deferred; Fetch() performs the
	// delete after GetUrl() has fully returned.
	bool starting_;
	bool deferred_stop_;
public:
	IisAsyncWorker(net_instaweb::IisAsyncUrlFetcher * fetcher, AsyncFetch *fetch, MessageHandler* messagehandler);
	void OnData(const char *data, int length, WinHTTPContentType type) override;// the data
	void OnCompleted(WinHTTPStatus status) override;
	void Cancel();
	// Deferred-deletion handshake; call only under the fetcher's critical
	// section (see the member comment).
	bool starting() const { return starting_; }
	void set_starting(bool val) { starting_ = val; }
	bool deferred_stop() const { return deferred_stop_; }
	void set_deferred_stop(bool val) { deferred_stop_ = val; }
	bool GetUrl(GoogleString url, const char* host)
	{
		CHECK(host != nullptr);
		url_ = url;
		client.SetAllowSelfSigned(fetcher->allow_self_signed());
		bool res = client.GetUrl(std::string(url.c_str()), std::string(host == nullptr ? "" : host));
		messagehandler->Message(kInfo, "Request to [%s] with host header [%s] -> %s", url.c_str(), host, res ? "OK":"Fail");
		return res;
	}
	~IisAsyncWorker();

};

} // namespace net_instaweb


#endif

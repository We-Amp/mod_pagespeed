// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#ifndef IISASYNCURLFETCHER_H
#define IISASYNCURLFETCHER_H
#include "pagespeed/iis/asyncwinhttp.h" 
#include <atomic>
#include <list>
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

// Every fetch is answered with Done() exactly once, on the thread that
// completes it and never while this fetcher holds its lock. A fetch still
// open at ShutDown() is cancelled and answered with Done(false); a fetch
// started after ShutDown() is answered with Done(false) at once.
//
// A worker carries one fetch. It is deleted only after its request's last
// WinHTTP callback has told it the outcome and has finished using it: the
// worker first moves to finished_workers_, and whoever deletes it there waits
// for that callback (the WinHTTP client's destructor does).
class IisAsyncUrlFetcher: public UrlAsyncFetcher
{
	// Guards the two lists and shutting_down_. Not held while a fetch is
	// answered or while waiting for one.
	CRITICAL_SECTION cs;
	// Fetches that have not been answered yet.
	std::list<IisAsyncWorker *> asyncworkers;
	// Answered fetches whose worker is still to be deleted, by the next
	// fetch, the next completion or ShutDown().
	std::list<IisAsyncWorker *> finished_workers_;
	// Signalled while asyncworkers is empty.
	HANDLE idle_event_;
	bool shutting_down_;
	bool fetcher_supports_https_;
	bool allow_self_signed_;
	static void DeleteWorkers(std::list<IisAsyncWorker *> *workers);
public:
	IisAsyncUrlFetcher();
	// Called by a worker as the last step of answering its fetch.
	void FetchFinished(IisAsyncWorker *worker);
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

	// Cancels the open fetches and returns when each has been answered and
	// no thread is at work in this fetcher's workers any more. Not to be
	// called from inside a fetch's Done().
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
	// A request can complete inside its own start, on the thread that is in
	// IisAsyncUrlFetcher::Fetch() and holds the fetcher's lock. Such a
	// completion is only recorded; Fetch() answers the fetch once it has left
	// the lock. starting_thread_ is the id of the thread inside GetUrl(), or 0.
	std::atomic<DWORD> starting_thread_;
	bool completed_in_start_;
	WinHTTPStatus status_in_start_;
public:
	IisAsyncWorker(net_instaweb::IisAsyncUrlFetcher * fetcher, AsyncFetch *fetch, MessageHandler* messagehandler);
	void OnData(const char *data, int length, WinHTTPContentType type) override;// the data
	void OnCompleted(WinHTTPStatus status) override;
	// Asks the request to stop; it is still answered through OnCompleted.
	void Cancel();
	// Answers the fetch and hands this worker to the fetcher for deletion.
	void Complete(WinHTTPStatus status);
	// Around GetUrl() in Fetch(). EndStart returns true when the request
	// completed inside GetUrl(); the caller then calls Complete(*status).
	void BeginStart();
	bool EndStart(WinHTTPStatus *status);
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

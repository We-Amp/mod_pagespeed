// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/iis_async_url_fetcher.h"

#include "pagespeed/iis/iis_message_handler.h"

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/system/https_fetch_options.h"

using namespace ASyncWinHTTP;

namespace net_instaweb {

IisAsyncWorker::IisAsyncWorker(IisAsyncUrlFetcher * fetcher,AsyncFetch *fetch,MessageHandler *messagehandler)
{
	parser=new HttpResponseParser(fetch->response_headers(),fetch,messagehandler);
	client.SetEventHandler(this);
	this->fetch=fetch;
	content_bytes_=0;
	this->fetcher=fetcher;
	this->messagehandler=messagehandler;
	starting_thread_=0;
	completed_in_start_=false;
	status_in_start_=WinHTTPStatus::NotStarted;
}

IisAsyncWorker::~IisAsyncWorker()
{
	// The request's last callback is done with this worker and its client
	// once this returns; nothing of the worker goes before that.
	client.Wait();
	delete parser; 
}

void IisAsyncWorker::OnData(const char *data,int length,WinHTTPContentType type)
{
	if (type==Content) {
		content_bytes_ += length;
	}
	parser->ParseChunk(StringPiece(data,length));
	/*for (int i=0;i<length;i++)
	
		myData.push_back(*data++);*/
	//
	//this->fetch->Write(StringPiece(data,length),messagehandler);
}
void IisAsyncWorker::BeginStart()
{
	starting_thread_.store(GetCurrentThreadId());
}

bool IisAsyncWorker::EndStart(WinHTTPStatus *status)
{
	starting_thread_.store(0);
	*status=status_in_start_;
	return completed_in_start_;
}

void IisAsyncWorker::OnCompleted(WinHTTPStatus status) 
{
	if (starting_thread_.load()==GetCurrentThreadId()) {
		// Completed inside GetUrl(), under the fetcher's lock: Fetch() answers.
		completed_in_start_=true;
		status_in_start_=status;
		return;
	}
	Complete(status);
}

void IisAsyncWorker::Complete(WinHTTPStatus status)
{
	// A failed sub-resource fetch is remembered by PSOL for up to 300s
	// (kRememberFetchFailedTtlSec / kRememberEmptyTtlSec), during which the parent HTML
	// serves un-rewritten. Never let either shape of failure be silent.
	//
	// The empty-body case is the one that hurts: WinHTTP reports Ok, so nothing downstream
	// looks wrong, but PSOL classifies the 0-byte response as kFetchStatusEmpty and caches
	// that failure for five minutes.
	if (status == Cancelled) {
		messagehandler->Message(kInfo, "Native fetch of [%s] cancelled",
		    url_.c_str());
	} else if (status != Ok) {
		messagehandler->Message(kWarning,
		    "Native fetch of [%s] failed: WinHTTP status=%d diag=[%s]",
		    url_.c_str(), (int)status, client.Diag().c_str());
	} else if (content_bytes_ == 0) {
		messagehandler->Message(kWarning,
		    "Native fetch of [%s] returned an empty body (WinHTTP Ok, 0 content bytes); "
		    "PSOL will cache this as a failure. diag=[%s]",
		    url_.c_str(), client.Diag().c_str());
	}
	// The worker can wait in the fetcher's finished list for a while; it
	// keeps nothing of the response for that time.
	delete parser;
	parser=nullptr;
	fetch->Done(status==Ok);
	// Keep this the last statement: once the worker is in the fetcher's
	// finished list another thread may delete it.
	fetcher->FetchFinished(this);
}

void IisAsyncWorker::Cancel()
{
	client.Cancel();
}


IisAsyncUrlFetcher::IisAsyncUrlFetcher():UrlAsyncFetcher(),shutting_down_(false),fetcher_supports_https_(true),allow_self_signed_(false)
{
	InitializeCriticalSection(&cs);
	// Manual reset, signalled: no fetch is open.
	idle_event_=CreateEventA(nullptr,TRUE,TRUE,nullptr);
}

IisAsyncUrlFetcher::~IisAsyncUrlFetcher()
{
	ShutDown();
	CloseHandle(idle_event_);
	DeleteCriticalSection(&cs);
}

void IisAsyncUrlFetcher::DeleteWorkers(std::list<IisAsyncWorker *> *workers)
{
	// Deleting a worker waits until its request's last callback has finished
	// with it, which is at most the return from FetchFinished().
	while (!workers->empty())
	{
		delete workers->front();
		workers->pop_front();
	}
}

// Resolve the host header used for an outbound WinHTTP request.
//
// Preference order: an explicit Host header on the AsyncFetch (e.g. forwarded
// from the client request), otherwise derived from the URL.
//
// CAUTION: previous code wrote
//   host = gurl.HostAndPort().as_string().c_str();
// which returned a pointer into a temporary GoogleString that died at the end
// of the statement, leaving `host` dangling. Reading through it (via `%s` in
// Message() and the std::string ctor in worker->GetUrl()) triggered
// AppVerifier's Heaps provider FIRST_CHANCE_ACCESS_VIOLATION (Sig[8]=0x13)
// on every internal image-rewrite fetch — the page-heap guard page on the
// released allocation raised STATUS_ACCESS_VIOLATION, surfacing as
// `vrfcore.dll 0x80000003` Application Error events on the Windows AppVerif
// runners and intermittent w3wp recycles that broke `test_config_isolation`
// and 8 background image-rewriting tests.
//
// `explicit_host_header` is the const char* returned by
// RequestHeaders::Lookup1(kHost) (NULL when absent). Tested independently
// from Fetch() in iis_async_url_fetcher_test.cc.
GoogleString IisAsyncUrlFetcher::DeriveHost(const char* explicit_host_header,
                                            const GoogleString& url) {
	if (explicit_host_header != nullptr) {
		return GoogleString(explicit_host_header);
	}
	GoogleUrl gurl(url);
	return gurl.HostAndPort().as_string();
}

bool IisAsyncUrlFetcher::SetHttpsOptions(StringPiece directive,
                                         MessageHandler* handler)
{
	uint32 options = 0;
	GoogleString error_message;
	if (!HttpsFetchOptions::Parse(directive, &options, &error_message)) {
		handler->Message(kError, "FetchHttps: %s; HTTPS fetching is disabled",
		                 error_message.c_str());
		fetcher_supports_https_ = false;
		allow_self_signed_ = false;
		return false;
	}
	fetcher_supports_https_ = (options & HttpsFetchOptions::kEnableHttps) != 0;
	allow_self_signed_ =
	    (options & (HttpsFetchOptions::kAllowSelfSigned |
	                HttpsFetchOptions::kAllowUnknownCertificateAuthority)) != 0;
	if ((options & HttpsFetchOptions::kAllowCertificateNotYetValid) != 0 &&
	    !allow_self_signed_) {
		handler->Message(kWarning,
		                 "FetchHttps allow_certificate_not_yet_valid is not "
		                 "supported on IIS and is ignored");
	}
	return true;
}

void IisAsyncUrlFetcher::Fetch(const GoogleString& url,
                     MessageHandler* message_handler,
                     AsyncFetch* fetch)
{
	// Mirrors the curl fetcher: with FetchHttps disabled, https URLs are
	// refused here, whatever the caller checked before scheduling the fetch.
	if (!SupportsHttps() && StringCaseStartsWith(url, "https:")) {
		message_handler->Message(
		    kWarning, "HTTPS fetching is disabled, cannot fetch: %s",
		    url.c_str());
		fetch->Done(false);
		return;
	}
	std::list<IisAsyncWorker *> to_delete;
	EnterCriticalSection(&cs);
	if (this->shutting_down_) {
		LeaveCriticalSection(&cs);
		message_handler->Message(
		    kWarning, "IisAsyncUrlFetcher is shut down, cannot fetch: %s",
		    url.c_str());
		fetch->Done(false);
		return;
	}
	to_delete.swap(finished_workers_);
	IisAsyncWorker *worker = new IisAsyncWorker(this, fetch, message_handler);
	asyncworkers.push_back(worker);
	ResetEvent(idle_event_);

	GoogleString host_storage = DeriveHost(
	    fetch->request_headers()->Lookup1(HttpAttributes::kHost), url);
	const char* host = host_storage.c_str();
	message_handler->Message(kInfo, "Native Fetching of [%s] (host:[%s])", url.c_str(), host);
	// The request starts under the lock, so ShutDown() sees a worker only
	// once its request is under way. WinHTTP can complete a request inside
	// GetUrl(), on this thread; the worker records that and the fetch is
	// answered below, outside the lock. A request that completes on another
	// thread is answered there, and its worker may be deleted as soon as the
	// lock is released: only a worker that completed in its start is used
	// after that, because it stays in asyncworkers until it is answered.
	worker->BeginStart();
	worker->GetUrl(url, host);
	WinHTTPStatus status_in_start;
	bool completed_in_start = worker->EndStart(&status_in_start);
	LeaveCriticalSection(&cs);
	if (completed_in_start) {
		worker->Complete(status_in_start);
	}
	DeleteWorkers(&to_delete);
}

void IisAsyncUrlFetcher::FetchFinished(IisAsyncWorker *worker)
{
	// Earlier finished workers are deleted here, so that at most one waits
	// for the next fetch. The list taken never holds `worker` itself: it is
	// added after the swap. During ShutDown() nothing is deleted here,
	// because ShutDown() still uses the workers it is cancelling.
	std::list<IisAsyncWorker *> to_delete;
	EnterCriticalSection(&cs);
	asyncworkers.remove(worker);
	if (!this->shutting_down_) {
		to_delete.swap(finished_workers_);
	}
	finished_workers_.push_back(worker);
	if (asyncworkers.empty()) {
		SetEvent(idle_event_);
	}
	LeaveCriticalSection(&cs);
	// From here on this fetcher is not used any more: ShutDown() may return
	// and the fetcher be deleted once `worker` has been deleted, and that
	// waits for the caller to return to the WinHTTP client.
	DeleteWorkers(&to_delete);
}

void IisAsyncUrlFetcher::ShutDown()
{
	VLOG(1) << "Shutting down IisAsyncUrlFetcher instance";

	if (WinHTTP::ProcessTerminating()) {
		// The threads that would answer the open fetches are gone, and one
		// may have held this fetcher's lock. Nothing is waited for or
		// deleted; the process takes it all.
		return;
	}

	std::vector<IisAsyncWorker *> to_cancel;
	EnterCriticalSection(&cs);
	this->shutting_down_ = true;
	to_cancel.assign(asyncworkers.begin(), asyncworkers.end());
	LeaveCriticalSection(&cs);

	// From now on no fetch starts and only this function deletes workers, so
	// the workers copied above stay valid although the lock is released. A
	// cancelled request completes through its last callback like any other,
	// which answers the fetch with Done(false) on that thread.
	for (IisAsyncWorker *worker : to_cancel) {
		worker->Cancel();
	}
	WaitForSingleObject(idle_event_, INFINITE);

	std::list<IisAsyncWorker *> to_delete;
	EnterCriticalSection(&cs);
	to_delete.swap(finished_workers_);
	LeaveCriticalSection(&cs);
	DeleteWorkers(&to_delete);
}

int IisAsyncUrlFetcher::Poll(int64 max_wait_ms)
{
	int ret;
	EnterCriticalSection(&cs);
	ret=asyncworkers.size();
	LeaveCriticalSection(&cs);
	return ret;
}

} // namespace net_instaweb

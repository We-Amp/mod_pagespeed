// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#ifndef ASYNCWINHTTP
#define ASYNCWINHTTP
#ifndef _WINSOCKAPI_
#define _WINSOCKAPI_
#endif
#include <Windows.h>
#include <winhttp.h>
#include <atomic>
#include <string>
#include <list>
#include <vector>
#include <iostream>

namespace ASyncWinHTTP
{

enum WinHTTPStatus {NotStarted,Ok,Error,Running,Cancelled,Timeout};
enum WinHTTPContentType {Content,Headers};


// Receives the data and the completion of one request.
//
// OnCompleted is called exactly once for every request GetUrl started, from
// the request's last WinHTTP callback, or from GetUrl itself when the request
// could not start. The client is still in use while OnCompleted runs, so a
// handler must not destroy the client (or itself) from inside it; whoever
// destroys them does so afterwards, and the client's destructor waits until
// that last callback is done with both.
class WinHTTPEvents
{
public:
	virtual void OnData(const char *data,int length,WinHTTPContentType type) // the data
	{
		std::cout << "data " << type << length << std::endl;
	}
	
	virtual void OnCompleted(WinHTTPStatus status) 
	{
		std::cout << "completed" << std::endl;
	}
};

class WinHTTPVectorHandler:public WinHTTPEvents
{
	std::vector<char> myBuffer;
	WinHTTPStatus status;

public:
	WinHTTPVectorHandler():WinHTTPEvents() {status=WinHTTPStatus::NotStarted;}
	void Clear() {myBuffer.clear();status=WinHTTPStatus::NotStarted;}
	void OnData(const char *data,int length,WinHTTPContentType type) override // the data
	{
		if (type==Content)
		{
			for (int c=0;c<length;c++)
				myBuffer.push_back(*data++);
		}
	}
	void OnCompleted(WinHTTPStatus status) override //
	{
		this->status=status;
	}
	WinHTTPStatus GetStatus() {return status;}
	std::vector<char> *GetBuffer() {return &myBuffer;}
};


class WinHTTP
{
	WinHTTPStatus status;
	HANDLE endEvent;
	std::wstring useragent;
	HINTERNET session;
	HINTERNET connectSession;
	HINTERNET requestHandle;
	std::list<std::wstring> headers;
	std::list<std::wstring> headervalues;
	DWORD firstError;
	DWORD dwResult;
	DWORD dwError;

	DWORD _bytes;
	DWORD starttime;
	int resolveTimeout,connectTimeout,sendTimeout,receiveTimeout,totalTimeout;
	char *tempbuf;
	DWORD tempbufSize;
	WinHTTPEvents *eventhandler;
	bool allow_self_signed_;
	// Loopback pinning state (see LoopbackConnectHost / StartRequest):
	// a pinned first attempt that fails before any response data is restarted
	// once against the other loopback family from OnHandleClosing.
	std::string url_;			// as passed to GetUrl; re-cracked per attempt
	std::string host_;			// explicit Host header value ("" = derive)
	bool loopback_pinned_;		// current attempt connects to a pinned loopback address
	bool retry_scheduled_;		// failed pinned attempt: restart when the session closes
	bool retry_attempted_;		// the fallback attempt is running (or finished)
	bool response_data_seen_;	// response data reached this attempt's handler
	// Closing a request. The three handles and the fields below are read and
	// written under handles_lock_, which is never held across a WinHTTP call
	// or a call to the event handler.
	//
	// The handles of an attempt are closed once, and never while the start
	// of the attempt or a callback is making a WinHTTP call with them
	// (handle_users_): a close asked for meanwhile is made by the last of
	// those when it is done. Once the close has begun no such call is made
	// any more. A request completes only through the closing of its
	// handles, so it cannot complete, and this client cannot go away, while
	// handle_users_ is not zero.
	SRWLOCK handles_lock_;
	int handle_users_;
	bool close_started_;		// this attempt's handles are being closed
	bool close_pending_;		// a close waits for handle_users_ to reach zero
	// Set by Cancel() and by the destructor, on any thread; a cancelled
	// request is not retried and completes as Cancelled.
	std::atomic<bool> cancel_requested_;
	// Loopback-fetch diagnostics: per-attempt trail (connect family, failure point,
	// real WinHTTP error codes). Appended only on the request/callback path,
	// read by the owner after completion; surfaces in the failure warning so
	// "WinHTTP status=2" is never the only evidence again.
	std::string diag_;
public:
	const std::string &Diag() const {return diag_;}
	WinHTTP();
	void SetEventHandler(WinHTTPEvents *eventhandler) {this->eventhandler=eventhandler;}
	// Accept self-signed or untrusted certificates on https requests
	// (FetchHttps allow_self_signed / allow_unknown_certificate_authority).
	// The host name is still verified; see RelaxedTlsSecurityFlags.
	void SetAllowSelfSigned(bool v) { allow_self_signed_ = v; }
	// The WINHTTP_OPTION_SECURITY_FLAGS set on an https request when
	// self-signed certificates are allowed. Matches the curl fetcher, which
	// turns off peer (chain) verification but keeps host verification
	// (CURLOPT_SSL_VERIFYHOST 2): the certificate chain, its dates and its
	// usage are not checked, but it must name the requested host, so
	// SECURITY_FLAG_IGNORE_CERT_CN_INVALID is never part of it. Static so the
	// policy is unit-testable (iis_async_url_fetcher_test.cc).
	static DWORD RelaxedTlsSecurityFlags();
	// The connect address handed to WinHttpConnect for `host`.
	// "localhost" (case-insensitive) pins to 127.0.0.1 and retries the IPv6
	// loopback; an explicit ::1/[::1] target retries 127.0.0.1. The IPv6
	// loopback is always returned bracketed ("[::1]") because WinHttpConnect
	// rejects the bare form (ERROR_WINHTTP_INVALID_URL). Returns L"" when the
	// host gets no loopback pinning. Pure and static so the policy is
	// unit-testable without a WinHTTP session (iis_async_url_fetcher_test.cc).
	static std::wstring LoopbackConnectHost(const std::wstring &host,bool retry_attempt);
	void SetUserAgent(std::string useragent);
	void SetUserAgent(std::wstring useragent);

	void AddHeader(std::wstring header,std::wstring value);
	void AddHeader(std::string header,std::string value); 
	void SetResolveTimeout(int ms); 
	void SetConnectTimeout(int ms); 
	void SetSendTimeout(int ms); 
	void SetReceiveTimeout(int ms); 
	void SetTotalTimeout(int ms); 
	int GetTotalTimeout(); 
	int GetResolveTimeout(); 
	int GetConnectTimeout(); 
	int GetSendTimeout();
	int GetReceiveTimeout();

	bool GetUrl(std::string url, std::string host);
	// Returns once no request of this client is in progress: its last
	// callback has told the event handler and no longer uses this client.
	void Wait();
	// Starts closing the current request, if one is open and not closing
	// yet. Does not wait; the request completes through its last callback.
	void CleanUp();
	// Asks the request to stop. May be called from any thread, at any time
	// and more than once. Does not wait: the request still completes through
	// OnCompleted, with status Cancelled.
	virtual void Cancel();
	// Waits like Wait(), after asking a request still in progress to stop.
	~WinHTTP();

	// For the DLL's process detach when the process is terminating: every
	// other thread is gone then, so no request completes any more. From then
	// on Wait() and the destructor do not wait, and a request still open is
	// left to the process.
	static void SetProcessTerminating();
	static bool ProcessTerminating();

	static void WinHttpCallback(
	_In_  HINTERNET hInternet,
  _In_  DWORD_PTR dwContext,
  _In_  DWORD dwInternetStatus,
  _In_  LPVOID lpvStatusInformation,
  _In_  DWORD dwStatusInformationLength);

	
	
protected:
	void SetError(DWORD result,DWORD error);
	// How one connection attempt began. After StartSent and
	// StartFailedClosing the attempt's closing callbacks complete the
	// request, and may already have done so: the caller must not use this
	// client's members any more. After StartFailedWithoutHandles no callback
	// will come and the caller completes the request.
	enum StartResult {StartSent,StartFailedClosing,StartFailedWithoutHandles};
	// One connection attempt for url_/host_ (factored out of GetUrl
	// so OnHandleClosing can restart the request for the loopback fallback).
	StartResult StartRequest();
	// Opens the handles of one attempt and sends the request. Sets
	// *retry_scheduled when a failed send is to be retried.
	StartResult OpenAndSend(bool *retry_scheduled);
	HINTERNET TakeHandleToClose();
	void CloseTaken(HINTERNET handle);
	bool CloseUpward(HINTERNET handle);
	static std::atomic<bool> process_terminating_;
	// Around WinHTTP calls on the request's handles. BeginHandleUse returns
	// false when the handles are closing: the call is then not made.
	// EndHandleUse may close the handles and with that complete the request,
	// so it is the last use of this client in its caller.
	bool BeginHandleUse();
	void EndHandleUse();
	// Declare first in a callback that calls WinHTTP, so that it ends last.
	class HandleUse
	{
		WinHTTP *client_;
		bool ok_;
	public:
		explicit HandleUse(WinHTTP *client):client_(client),ok_(client->BeginHandleUse()) {}
		~HandleUse() {if (ok_) client_->EndHandleUse();}
		bool ok() const {return ok_;}
	};
	// Publishes a handle of the attempt that is starting.
	void SetHandle(HINTERNET *slot,HINTERNET handle);
	// Completes the request: tells the event handler, then releases whoever
	// waits in Wait() or in the destructor. Nothing may use this client after
	// Finish() returns.
	void Finish();
	// True while a failed pinned attempt may still retry the other family.
	bool LoopbackRetryEligible();
	virtual bool TotalTimeValid();
	/*Events */
	virtual void OnHandleClosing(HINTERNET handle);
	virtual void OnHeadersAvailable();	
	virtual void OnIntermediateResponse();
	virtual void OnReceivingResponse();
	virtual void OnRedirect(std::wstring url);
	virtual void OnRequestError(WINHTTP_ASYNC_RESULT *result);
	virtual void OnResponseReceived();
	virtual void OnSecureFailure();
	virtual void OnSendRequestComplete();
	virtual void OnWriteComplete(DWORD length);
	virtual void OnGetProxyForUrlComplete();
	virtual void OnCloseComplete() ;
	virtual void OnShutdownComplete();
	virtual void OnDataAvailable(DWORD bytes);
	virtual void OnHandleCreated(HINTERNET handle);

	virtual void OnResolvingName(std::wstring name);
	virtual void OnNameResolved(std::wstring name);
	virtual void OnConnectingToServer(std::wstring ip);
	virtual void OnConnectedToServer(std::wstring ip);
	virtual void OnSendingRequest(); 
	virtual void OnConnectionClosed(); 
	virtual void OnRequestSent(DWORD bytes);
	virtual void OnReadComplete(char *buffer,DWORD length) ;

};
}
#endif
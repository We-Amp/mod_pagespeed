// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/asyncwinhttp.h"
#include "pagespeed/iis/util.h"

namespace ASyncWinHTTP
{



WinHTTP::WinHTTP()
{
	// TODO(oschaaf): mod_pagespeed is actually defined in 
	// "net/instaweb/public/global_constants.h"
	// This useragent is used in iis_http_module.cpp to check for 
	// subrequests from iispeed, so it can bail out instead of endlessly recurse 
	// in that case.
	// TODO(oschaaf): append version and lastchang string as well
	useragent=L"WinHttp mod_pagespeed ";
	// endEvent is set whenever no WinHTTP handle of this client is open, so
	// Wait(), CleanUp() and the destructor return at once for a client that
	// never started a request, or whose request failed before opening one.
	endEvent=CreateEventA(nullptr,TRUE,TRUE,nullptr);
	session=nullptr;
	requestHandle=nullptr;
	connectSession=nullptr;
	firstError=0;
	tempbuf=nullptr;
	tempbufSize=0;
	resolveTimeout=32000;
	connectTimeout=30000;
	sendTimeout=35000;
	receiveTimeout=30000;
	totalTimeout=75000;
	eventhandler=nullptr;
	status=WinHTTPStatus::NotStarted;
	allow_self_signed_=false;
	loopback_pinned_=false;
	retry_scheduled_=false;
	retry_attempted_=false;
	response_data_seen_=false;
	InitializeSRWLock(&handles_lock_);
	handle_users_=0;
	close_started_=false;
	close_pending_=false;
	cancel_requested_=false;
}
void WinHTTP::SetUserAgent(std::string useragent)
{
	SetUserAgent(s2ws(useragent));
}
void WinHTTP::SetUserAgent(std::wstring useragent)
{
	this->useragent=useragent;
}
void WinHTTP::AddHeader(std::wstring header,std::wstring value) {headers.push_back(header);headervalues.push_back(value);}
void WinHTTP::AddHeader(std::string header,std::string value) {AddHeader(s2ws(header),s2ws(value));}
void WinHTTP::SetResolveTimeout(int ms) {resolveTimeout=ms;}
void WinHTTP::SetConnectTimeout(int ms) {connectTimeout=ms;}
void WinHTTP::SetSendTimeout(int ms) {sendTimeout=ms;}
void WinHTTP::SetReceiveTimeout(int ms) {receiveTimeout=ms;}
void WinHTTP::SetTotalTimeout(int ms) {totalTimeout=ms;}
int WinHTTP::GetTotalTimeout() {return totalTimeout;}
int WinHTTP::GetResolveTimeout() {return resolveTimeout;}
int WinHTTP::GetConnectTimeout() {return connectTimeout;}
int WinHTTP::GetSendTimeout() {return sendTimeout;}
int WinHTTP::GetReceiveTimeout() {return receiveTimeout;}

void WinHTTP::SetError(DWORD result,DWORD error) {dwResult=result;dwError=error;status=WinHTTPStatus::Error;}
void WinHTTP::Finish()
{
	// Every handle is closed, so no read still owns the buffer. A finished
	// client can stay around for a while; it does not keep the buffer.
	delete [] tempbuf;
	tempbuf=nullptr;
	tempbufSize=0;
	WinHTTPEvents *handler=eventhandler;
	WinHTTPStatus final_status=cancel_requested_.load()?WinHTTPStatus::Cancelled:status;
	if (handler)
		handler->OnCompleted(final_status);
	// Keep this the last use of the client: Wait() and the destructor return
	// as soon as the event is set, and the client may be gone right after.
	SetEvent(endEvent);
}
bool WinHTTP::TotalTimeValid()
{
	if ((GetTickCount()-starttime)>totalTimeout)

	{
		//std::cout << "total timeout" << std::endl;
		diag_+="|total_timeout elapsed_ms="+std::to_string((unsigned long)(GetTickCount()-starttime));
		status=WinHTTPStatus::Timeout;
		CleanUp();
		return false;
	}
	return true;
}
/*Events */
void WinHTTP::OnHandleClosing(HINTERNET handle) {
	// The handles close in a cascade: request, connection, session. The
	// closing of the session is the last callback of an attempt.
	HINTERNET next=nullptr;
	bool last=false;
	AcquireSRWLockExclusive(&handles_lock_);
	if (handle==requestHandle)
	{
		requestHandle=nullptr;
		next=connectSession;
	}
	else if (handle==connectSession)
	{
		connectSession=nullptr;
		next=session;
	}
	else if (handle==session)
	{
		session=nullptr;
		last=true;
	}
	else
	{
		// Not a handle this attempt still waits for.
		ReleaseSRWLockExclusive(&handles_lock_);
		return;
	}
	ReleaseSRWLockExclusive(&handles_lock_);
	if (!last && CloseUpward(next))
		return; // the closing callback of that handle goes on
	// Every handle of this attempt has reported its closing, or cannot be
	// closed and so will not report it.
	if (retry_scheduled_ && !cancel_requested_.load())
	{
		// The pinned loopback attempt failed before any response
		// data and every handle is now gone -- restart the request once
		// against the other loopback family. endEvent stays unset until
		// that attempt completes, keeping Wait() semantics intact.
		retry_scheduled_=false;
		retry_attempted_=true;
		if (StartRequest()!=StartFailedWithoutHandles)
			return; // the retry's own closing callbacks complete the request
		diag_+="|retry_start_fail";
		status=WinHTTPStatus::Error;
	}
	retry_scheduled_=false;
	Finish();
}

		
void WinHTTP::OnHeadersAvailable()
{
	if (!TotalTimeValid()) return;
	HandleUse use(this);
	if (!use.ok()) return;
	// Headers arrived, so the pinned connect address worked; from here on a
	// loopback retry would re-deliver response data downstream.
	if (!response_data_seen_) diag_+="|hdrs";
	response_data_seen_=true;
		
	DWORD dwSize=0;
	if (!WinHttpQueryHeaders( requestHandle, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                            WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                            &dwSize, WINHTTP_NO_HEADER_INDEX))
	{
		DWORD err=GetLastError();
		if (err!=ERROR_INSUFFICIENT_BUFFER)
		{
			diag_+="|qhdrs_size_fail="+std::to_string((unsigned long)err);
			SetError(1012,0);
			CleanUp();
			return;
			//EventHandlerCompleted();
		}
		
		
	}
	WCHAR * lpOutBuffer = new WCHAR[(dwSize+4)/sizeof(WCHAR)];

        // Now, use WinHttpQueryHeaders to retrieve the header.
        if (!WinHttpQueryHeaders( requestHandle,
                                    WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                    WINHTTP_HEADER_NAME_BY_INDEX,
                                    lpOutBuffer, &dwSize,
                                    WINHTTP_NO_HEADER_INDEX))
		{
			diag_+="|qhdrs_read_fail="+std::to_string((unsigned long)GetLastError());
			delete [] lpOutBuffer;
			SetError(1002,0);
			CleanUp();
			//EventHandlerCompleted();

			return;
		}
	std::string headers=ws2s(lpOutBuffer) ;



	// Security: removed OutputDebugStringA that leaked response headers

	//std::cout << headers << std::endl ;
	if (eventhandler) 
		eventhandler->OnData(headers.c_str(),strlen(headers.c_str()),Headers);
	delete [] lpOutBuffer;

	// Async session: the available-byte count arrives via
	// WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE, so lpdwNumberOfBytesAvailable must be
	// NULL -- WinHTTP does not write it, and would race the callback if it did.
	if (!WinHttpQueryDataAvailable(requestHandle,nullptr))
	{
		diag_+="|qda_hdrs_fail="+std::to_string((unsigned long)GetLastError());
		SetError(1014,GetLastError());
		CleanUp();
	}
}	
void WinHTTP::OnIntermediateResponse() {}
void WinHTTP::OnReadComplete(char *buffer,DWORD length) 
{
	if (!TotalTimeValid()) return;
	// This is the data path for an async handle: `buffer` is the buffer handed to
	// WinHttpReadData and `length` is how much of it WinHTTP actually filled.
	if (length==0)
	{
		// End of the response body.
		status=WinHTTPStatus::Ok;
		CleanUp();
		return;
	}
	if (eventhandler) eventhandler->OnData(buffer,length,Content);
	HandleUse use(this);
	if (!use.ok()) return;
	if (!WinHttpQueryDataAvailable(requestHandle,nullptr))
	{
		diag_+="|qda_read_fail="+std::to_string((unsigned long)GetLastError());
		SetError(1014,GetLastError());
		CleanUp();
	}
}
void WinHTTP::OnReceivingResponse() {
	if (!TotalTimeValid()) return;
	std::cout<<"Receiving response"<<std::endl;
}
void WinHTTP::OnRedirect(std::wstring url) 
{
	if (!TotalTimeValid()) return;
	std::cout<<"redirect"<<ws2s(url)<<std::endl;
}
void WinHTTP::OnRequestError(WINHTTP_ASYNC_RESULT *result)
{
	status=WinHTTPStatus::Error;
	dwError=result->dwError;
	dwResult=result->dwResult;
	// A pinned loopback attempt that failed before any response
	// data (typically ERROR_WINHTTP_CANNOT_CONNECT when only the other
	// loopback family is listening) is retried once; OnHandleClosing
	// restarts it after the close cascade below releases the handles.
	if (LoopbackRetryEligible())
		retry_scheduled_=true;
	diag_+="|async_err api="+std::to_string((unsigned long)result->dwResult)
		+" err="+std::to_string((unsigned long)result->dwError)
		+(retry_scheduled_?"+retry_sched":"");
	CleanUp();
}
void WinHTTP::OnResponseReceived() 
{
	if (!TotalTimeValid()) return;
	//std::cout<<"response received"<<std::endl;
}
void WinHTTP::OnSecureFailure() 
{
	if (!TotalTimeValid()) return;
}
void WinHTTP::OnSendRequestComplete()
{
	if (!TotalTimeValid()) return;
	// WinHttpReceiveResponse belongs HERE, after the async
	// WinHttpSendRequest completes (SENDREQUEST_COMPLETE). It used to be
	// driven from OnRequestSent (REQUEST_SENT, an informational
	// notification that fires while the send operation is still active
	// inside WinHTTP), overlapping the receive pipeline with the live send
	// op -- a race that Cuzz collapses into a spurious request abort:
	// REQUEST_ERROR api=API_SEND_REQUEST err=12017 OPERATION_CANCELLED
	// after headers already arrived, with no handle closed by this class
	// (every CleanUp path was instrumented and silent).
	HandleUse use(this);
	if (!use.ok()) return;
	if (!WinHttpReceiveResponse(requestHandle,nullptr))
	{
		diag_+="|recvresp_fail="+std::to_string((unsigned long)GetLastError());
		dwResult=1000;
		status=WinHTTPStatus::Error;
		CleanUp();
	}
}
void WinHTTP::OnWriteComplete(DWORD length) 
{
	if (!TotalTimeValid()) return;
	//std::cout << "write complete"<<std::endl;
}
void WinHTTP::OnGetProxyForUrlComplete() {}
void WinHTTP::OnCloseComplete() 
{
	if (!TotalTimeValid()) return;
	//std::cout << "close complete" <<std::endl; 
}
void WinHTTP::OnShutdownComplete() 
{
	//std::cout << "shutdown"<<std::endl;
}
void WinHTTP::OnDataAvailable(DWORD bytes) 
{
	if (bytes==0)
	{
		status=WinHTTPStatus::Ok;
		CleanUp();
		//std::cout << "async after close" << std::endl;
		return;
	}
	if (!TotalTimeValid()) return;
	// WINHTTP_FLAG_ASYNC: WinHttpReadData completes asynchronously. The buffer must
	// outlive this call and stay untouched until WINHTTP_CALLBACK_STATUS_READ_COMPLETE
	// (-> OnReadComplete) reports the real byte count; lpdwNumberOfBytesRead is never
	// filled in and must be NULL. Reading it, and freeing the buffer here, handed PSOL
	// an empty (or garbage) response body whenever the read did not complete inline.
	HandleUse use(this);
	if (!use.ok()) return;
	if (tempbufSize < bytes)
	{
		delete [] tempbuf;
		tempbuf = new char[bytes];
		tempbufSize = bytes;
	}
	if (!WinHttpReadData(requestHandle,(LPVOID) tempbuf,bytes,nullptr))
	{
		diag_+="|readdata_fail="+std::to_string((unsigned long)GetLastError());
		SetError(1013,GetLastError());
		CleanUp();
	}
		
}
void WinHTTP::OnHandleCreated(HINTERNET handle) 
{
	//std::cout << "handle created" << handle << std::endl;
}

void WinHTTP::OnResolvingName(std::wstring name) {/*std::cout << "resolving name " << ws2s(name) << std::endl;*/}
void WinHTTP::OnNameResolved(std::wstring name) {/*std::cout << "name resolved" << ws2s(name) << std::endl;*/}
void WinHTTP::OnConnectingToServer(std::wstring ip) {/*std::cout << "connecting to server " << ws2s(ip) << std::endl;*/}
void WinHTTP::OnConnectedToServer(std::wstring ip) {/*std::cout << "connected to server " << ws2s(ip) << std::endl;*/}
void WinHTTP::OnSendingRequest() {/*std::cout << "sending request " << std::endl;*/}
void WinHTTP::OnConnectionClosed() {/*std::cout << "connection closed" << std::endl;*/}
	

void WinHTTP::OnRequestSent(DWORD bytes) {
	// Informational only (bytes reached the wire). WinHttpReceiveResponse
	// moved to OnSendRequestComplete -- see the note there.
	if (!TotalTimeValid()) return;
}


void CALLBACK WinHttpCallback(_In_  HINTERNET hInternet,
  _In_  DWORD_PTR dwContext,
  _In_  DWORD dwInternetStatus,
  _In_  LPVOID lpvStatusInformation,
  _In_  DWORD dwStatusInformationLength)
{
	WinHTTP::WinHttpCallback(hInternet,dwContext,dwInternetStatus,lpvStatusInformation,dwStatusInformationLength);
}


void WinHTTP::WinHttpCallback(
	_In_  HINTERNET hInternet,
  _In_  DWORD_PTR dwContext,
  _In_  DWORD dwInternetStatus,
  _In_  LPVOID lpvStatusInformation,
  _In_  DWORD dwStatusInformationLength)
{
	WinHTTP *cb=(WinHTTP *) dwContext;
	switch(dwInternetStatus)
	{
	case WINHTTP_CALLBACK_STATUS_CONNECTION_CLOSED:
		cb->OnConnectionClosed();
		break;
	case WINHTTP_CALLBACK_STATUS_RESPONSE_RECEIVED:
		cb->OnResponseReceived();
		break;
	case WINHTTP_CALLBACK_STATUS_RECEIVING_RESPONSE:
		cb->OnReceivingResponse();
		return;
	case WINHTTP_CALLBACK_STATUS_RESOLVING_NAME:
		cb->OnResolvingName((LPCWSTR) lpvStatusInformation);
		return;
	case WINHTTP_CALLBACK_STATUS_NAME_RESOLVED:
		cb->OnNameResolved((LPCWSTR) lpvStatusInformation);
		return;
	case WINHTTP_CALLBACK_STATUS_CONNECTING_TO_SERVER:
		cb->OnConnectingToServer((LPCWSTR) lpvStatusInformation);
		return;
	case WINHTTP_CALLBACK_STATUS_CONNECTED_TO_SERVER:
		cb->OnConnectedToServer((LPCWSTR) lpvStatusInformation);
		return;
	case WINHTTP_CALLBACK_STATUS_SENDING_REQUEST:
		cb->OnSendingRequest();
		return;
	case WINHTTP_CALLBACK_STATUS_REQUEST_SENT:
		cb->OnRequestSent(*((DWORD*)lpvStatusInformation));
		return;
	case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
		{
			DWORD bytes=*(DWORD*) lpvStatusInformation;
			cb->OnDataAvailable(bytes);
			return;
		}
	case WINHTTP_CALLBACK_STATUS_HANDLE_CREATED:
		{
			HINTERNET handle=*(HINTERNET *) lpvStatusInformation;
			cb->OnHandleCreated(handle);
			return;
		}
	case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
		{
			HINTERNET handle=*(HINTERNET *) lpvStatusInformation;
			cb->OnHandleClosing(handle);
			return;
		}
	case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
		{
			cb->OnHeadersAvailable();
			return;
		}
	case WINHTTP_CALLBACK_STATUS_INTERMEDIATE_RESPONSE:
		{
			cb->OnIntermediateResponse();
			return;
		}
	case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
		{
			char *buffer=(char*)lpvStatusInformation;		
			cb->OnReadComplete(buffer,dwStatusInformationLength);
			return;
		}
	case WINHTTP_CALLBACK_STATUS_REDIRECT:
		{
			cb->OnRedirect((LPWSTR) lpvStatusInformation);
			return;
		}
	case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
		cb->OnRequestError((WINHTTP_ASYNC_RESULT *) lpvStatusInformation);
		return;
	case WINHTTP_CALLBACK_STATUS_SECURE_FAILURE:
		cb->OnSecureFailure();
		return;
	case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
		cb->OnSendRequestComplete();
		return;
	case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
		cb->OnWriteComplete(*((DWORD *) lpvStatusInformation));
		return;
	case WINHTTP_CALLBACK_STATUS_CLOSING_CONNECTION:

		return;
	default:
		// should not happen
		return;
	}
}

DWORD WinHTTP::RelaxedTlsSecurityFlags()
{
	// Not SECURITY_FLAG_IGNORE_CERT_CN_INVALID: the certificate must still
	// name the requested host.
	return SECURITY_FLAG_IGNORE_UNKNOWN_CA |
		SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
		SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
}

std::wstring WinHTTP::LoopbackConnectHost(const std::wstring &host,bool retry_attempt)
{
	// The IPv6 loopback is always returned in BRACKETED form: WinHttpConnect
	// rejects an unbracketed "::1" synchronously with
	// ERROR_WINHTTP_INVALID_URL (12005), and a synchronous connect failure
	// tears the session down before the retry plumbing can engage, so every
	// [::1]-target fetch would fail outright (WinHttpCrackUrl itself keeps
	// the brackets in the host component it returns).
	if (_wcsicmp(host.c_str(),L"localhost")==0)
		return retry_attempt ? L"[::1]" : L"127.0.0.1";
	if (host==L"::1" || host==L"[::1]")
		return retry_attempt ? L"127.0.0.1" : L"[::1]";
	return L"";
}

bool WinHTTP::LoopbackRetryEligible()
{
	return loopback_pinned_ && !retry_attempted_ && !response_data_seen_;
}

bool WinHTTP::GetUrl(std::string url, std::string host)
{
	url_=url;
	host_=host;
	retry_scheduled_=false;
	retry_attempted_=false;
	ResetEvent(endEvent);
	StartResult result=StartRequest();
	if (result==StartSent)
		return true;
	if (result==StartFailedWithoutHandles)
	{
		// No handle was opened, so no closing callback will finish this
		// request: finish it here, once.
		status=WinHTTPStatus::Error;
		Finish();
	}
	return false;
}

void WinHTTP::SetHandle(HINTERNET *slot,HINTERNET handle)
{
	AcquireSRWLockExclusive(&handles_lock_);
	*slot=handle;
	ReleaseSRWLockExclusive(&handles_lock_);
}

WinHTTP::StartResult WinHTTP::StartRequest()
{
	// The start counts as a user of the handles it opens: a close asked for
	// meanwhile, by a callback or by Cancel(), is made at the end, once.
	AcquireSRWLockExclusive(&handles_lock_);
	++handle_users_;
	close_started_=false;
	close_pending_=false;
	ReleaseSRWLockExclusive(&handles_lock_);

	bool retrying=false;
	StartResult result=OpenAndSend(&retrying);

	// Cancel() sets its flag before it takes the lock to look at the
	// handles, and the flag is read here under the lock after the handles
	// were published, so one of the two closes a request that was cancelled
	// while it started.
	AcquireSRWLockExclusive(&handles_lock_);
	if (result==StartFailedClosing || cancel_requested_.load())
		close_pending_=true;
	ReleaseSRWLockExclusive(&handles_lock_);
	// May close the handles and complete the request, so no member is used
	// from here on.
	EndHandleUse();
	return (result==StartSent || retrying) ? StartSent : result;
}

WinHTTP::StartResult WinHTTP::OpenAndSend(bool *retry_scheduled)
{
	status=WinHTTPStatus::Running;
	starttime=GetTickCount();
	response_data_seen_=false;
	URL_COMPONENTS urlComp;
	ZeroMemory(&urlComp, sizeof(urlComp));
	urlComp.dwStructSize = sizeof(urlComp);
	urlComp.dwSchemeLength    = (DWORD)-1;
	urlComp.dwHostNameLength  = (DWORD)-1;
	urlComp.dwUrlPathLength   = (DWORD)-1;
	urlComp.dwExtraInfoLength = (DWORD)-1;
	
	std::wstring wUrl=s2ws(url_);
	
	if (!WinHttpCrackUrl(wUrl.c_str(),wcslen(wUrl.c_str()),0,&urlComp))
	{
		diag_+="|crackurl_fail="+std::to_string((unsigned long)GetLastError());
		return StartFailedWithoutHandles;
	}
	std::wstring server=std::wstring(urlComp.lpszHostName,urlComp.dwHostNameLength);
	int port=urlComp.nPort;
	std::wstring urlpath=std::wstring(urlComp.lpszUrlPath,urlComp.dwUrlPathLength)
		+
		std::wstring(urlComp.lpszExtraInfo,urlComp.dwExtraInfoLength)
		;

	// WinHTTP hands "localhost" to the OS resolver, which can prefer
	// the IPv6 loopback while the origin site only answers on IPv4; the async
	// connect then fails and PSOL remembers the fetch failure for minutes, so
	// rewrites of local sub-resources never converge. Pin the connect address
	// for loopback hosts and retry the other loopback family once on failure
	// (OnRequestError / OnHandleClosing). Only the address handed to
	// WinHttpConnect changes; the Host request header keeps naming the
	// original authority.
	std::wstring connectHost=LoopbackConnectHost(server,retry_attempted_);
	loopback_pinned_=(connectHost!=L"");
	if (!loopback_pinned_)
		connectHost=server;
	diag_+=(retry_attempted_?"|retry(":"|first(")+ws2s(connectHost)+")";
	std::string hostHeader=host_;
	if (loopback_pinned_ && hostHeader=="" && connectHost!=server)
	{
		// Without an explicit Host header WinHTTP derives Host from the
		// WinHttpConnect server name -- now the pinned address. Preserve the
		// URL's own authority instead.
		std::string authority=ws2s(server);
		// WinHttpCrackUrl keeps the brackets of an IPv6 literal, so only wrap
		// a bare colon-hex address (never double-bracket).
		if (authority.find(':')!=std::string::npos && authority[0]!='[')
			authority="["+authority+"]";
		int defaultPort=(urlComp.nScheme==INTERNET_SCHEME_HTTPS)?INTERNET_DEFAULT_HTTPS_PORT:INTERNET_DEFAULT_HTTP_PORT;
		if (port!=defaultPort)
			authority+=":"+std::to_string(port);
		hostHeader=authority;
	}

	
	WinHTTP *thisptr=this;
	SetHandle(&session,WinHttpOpen(useragent.c_str(),WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,WINHTTP_FLAG_ASYNC));
	WinHttpSetTimeouts(session,resolveTimeout,connectTimeout,sendTimeout,receiveTimeout);
	if (session)
	{
		DWORD setting=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
		WinHttpSetOption(session,WINHTTP_OPTION_REDIRECT_POLICY,&setting,sizeof(setting));
		
		// The request completes through the callback that reports the
		// closing of the session. A session that cannot report to this
		// client is closed here, before any callback is set, and counts as
		// never opened.
		if (!WinHttpSetOption(session,WINHTTP_OPTION_CONTEXT_VALUE,&thisptr,sizeof(thisptr)) ||
			WinHttpSetStatusCallback(session, (WINHTTP_STATUS_CALLBACK) ASyncWinHTTP::WinHttpCallback,WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS|WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,0)==WINHTTP_INVALID_STATUS_CALLBACK)
		{
			diag_+="|callback_fail="+std::to_string((unsigned long)GetLastError());
			WinHttpCloseHandle(session);
			SetHandle(&session,nullptr);
			return StartFailedWithoutHandles;
		}

		// Security: removed OutputDebugStringW that leaked connection details


		SetHandle(&connectSession,WinHttpConnect(session,connectHost.c_str(),port,0));
		if (connectSession)
		{
			// Use TLS for https URLs. WinHttpCrackUrl populated urlComp.nScheme;
			// without WINHTTP_FLAG_SECURE the request goes out as cleartext on
			// the TLS port and the fetch fails -- so the module could not fetch
			// any https-origin sub-resource (loopback or remote) before this
			// flag was wired through.
			DWORD requestFlags=WINHTTP_FLAG_REFRESH;
			if (urlComp.nScheme==INTERNET_SCHEME_HTTPS)
			{
				requestFlags|=WINHTTP_FLAG_SECURE;
			}
			SetHandle(&requestHandle,WinHttpOpenRequest(connectSession,L"GET",urlpath.c_str(),nullptr,nullptr,nullptr,requestFlags));
			if (hostHeader != "") {
				std::wstring w_host = s2ws(hostHeader);
				w_host = L"Host: " + w_host;
				WinHttpAddRequestHeaders(requestHandle, w_host.c_str(), (ULONG)-1L, WINHTTP_ADDREQ_FLAG_REPLACE | WINHTTP_ADDREQ_FLAG_ADD);

			}
			if (requestHandle)
			{
				// When configured (FetchHttps allow_self_signed), accept
				// self-signed or untrusted certificates on https requests --
				// mirrors the curl-based system fetcher on nginx/Apache. The
				// host name is still verified. Off by default, so production
				// https origins are validated normally.
				if (allow_self_signed_ && (requestFlags & WINHTTP_FLAG_SECURE))
				{
					DWORD secFlags = RelaxedTlsSecurityFlags();
					WinHttpSetOption(requestHandle, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
				}
				std::list<std::wstring>::iterator itheaders=headers.begin();
				std::list<std::wstring>::iterator itvalues=headervalues.begin();
				while(itheaders!=headers.end())
				{
					std::wstring header=(*itheaders+L": ")+*itvalues;
					bool ok = WinHttpAddRequestHeaders(requestHandle, header.c_str(), (ULONG)-1L, WINHTTP_ADDREQ_FLAG_REPLACE | WINHTTP_ADDREQ_FLAG_ADD);
					itheaders++;
					itvalues++;
				}
				bool result=WinHttpSendRequest(requestHandle,WINHTTP_NO_ADDITIONAL_HEADERS,0,nullptr,0,0,(DWORD_PTR) this);
				if (!result)
				{
					firstError=GetLastError();
					// Schedule the loopback fallback before the handles are
					// closed -- the close cascade may run inline and consult
					// the flag.
					bool retrying=LoopbackRetryEligible();
					if (retrying)
						retry_scheduled_=true;
					*retry_scheduled=retrying;
					diag_+="|send_fail="+std::to_string((unsigned long)firstError)
						+(retrying?"+retry_sched":"");
					return StartFailedClosing;
				}
				return StartSent;

			}
			else
			{
				firstError=GetLastError();
				diag_+="|openreq_fail="+std::to_string((unsigned long)firstError);
				return StartFailedClosing;
			}
		}
		else
		{
			firstError=GetLastError();
			diag_+="|connect_fail="+std::to_string((unsigned long)firstError);
			return StartFailedClosing;
		}
	}
	else
	{
		diag_+="|open_fail="+std::to_string((unsigned long)GetLastError());
		return StartFailedWithoutHandles;
	}

}
// The handles of an attempt are closed once, top down: closing the request
// closes the connection and then the session from their closing callbacks
// (OnHandleClosing). Returns the handle to start with, or nullptr when there
// is none or the close has already begun. Call with handles_lock_ held.
HINTERNET WinHTTP::TakeHandleToClose()
{
	if (close_started_)
		return nullptr;
	HINTERNET handle=requestHandle ? requestHandle : (connectSession ? connectSession : session);
	if (handle)
		close_started_=true;
	return handle;
}

// Closes a handle TakeHandleToClose() returned. The request cannot complete
// before that close is made, so the client is still there on entry; it may
// be gone when WinHttpCloseHandle returns success.
void WinHTTP::CloseTaken(HINTERNET handle)
{
	CloseUpward(handle);
}

// Closes `handle`, or the first of its parents that can be closed. Returns
// true when a handle was closed, so that its closing callback will come.
bool WinHTTP::CloseUpward(HINTERNET handle)
{
	while (handle && !WinHttpCloseHandle(handle))
	{
		// This handle will not report its closing: go on with its parent.
		// It stays open, so it must not report anything to this client
		// later either.
		WinHttpSetStatusCallback(handle,nullptr,WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,0);
		AcquireSRWLockExclusive(&handles_lock_);
		if (handle==requestHandle)
		{
			requestHandle=nullptr;
			handle=connectSession;
		}
		else if (handle==connectSession)
		{
			connectSession=nullptr;
			handle=session;
		}
		else
		{
			session=nullptr;
			handle=nullptr;
		}
		ReleaseSRWLockExclusive(&handles_lock_);
	}
	return handle!=nullptr;
}

bool WinHTTP::BeginHandleUse()
{
	AcquireSRWLockExclusive(&handles_lock_);
	bool ok=!close_started_ && !close_pending_;
	if (ok)
		++handle_users_;
	ReleaseSRWLockExclusive(&handles_lock_);
	return ok;
}

void WinHTTP::EndHandleUse()
{
	HINTERNET handle=nullptr;
	AcquireSRWLockExclusive(&handles_lock_);
	if (--handle_users_==0 && close_pending_)
		handle=TakeHandleToClose();
	ReleaseSRWLockExclusive(&handles_lock_);
	// Without a handle to close this client may already be gone here.
	if (handle)
		CloseTaken(handle);
}

void WinHTTP::CleanUp()
{
	HINTERNET handle=nullptr;
	AcquireSRWLockExclusive(&handles_lock_);
	if (handle_users_>0)
		close_pending_=true;
	else
		handle=TakeHandleToClose();
	ReleaseSRWLockExclusive(&handles_lock_);
	// Without a handle to close this client may already be gone here.
	if (handle)
		CloseTaken(handle);
}

void WinHTTP::Cancel()
{
	cancel_requested_.store(true);
	CleanUp();
}

std::atomic<bool> WinHTTP::process_terminating_(false);

void WinHTTP::SetProcessTerminating()
{
	process_terminating_.store(true);
}

bool WinHTTP::ProcessTerminating()
{
	return process_terminating_.load();
}

void WinHTTP::Wait()
{
	// When the process is terminating its other threads are gone, and with
	// them the callback this would wait for.
	WaitForSingleObject(endEvent,ProcessTerminating() ? 0 : INFINITE);
}


WinHTTP::~WinHTTP()
{
	if (ProcessTerminating())
		return; // nothing completes any more; the process takes the rest
	Cancel();
	// The last callback of a request sets endEvent as its last use of this
	// client, so after this wait no thread is still at work in it.
	WaitForSingleObject(endEvent,INFINITE);
	CloseHandle(endEvent);
	// Only safe after the endEvent wait: a cancelled in-flight WinHttpReadData may
	// still own this buffer.
	delete [] tempbuf;
	tempbuf=nullptr;
	tempbufSize=0;
	
}





}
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

// DLL entry point and IIS RegisterModule for PageSpeed IIS module.
// Merges IISpeed's iisps.cpp initialization into 1.1's dll_main.cc: the IIS
// port adopted IISpeed's production-hardened module code, so the two process
// entry points became one.

#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <httpserv.h>

#include "base/logging.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "net/instaweb/rewriter/public/process_context.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/system/system_thread_system.h"
#include "pagespeed/iis/asyncwinhttp.h"
#include "pagespeed/iis/iis_message_handler.h"
#include "pagespeed/iis/iis_rewrite_driver_factory.h"
#include "pagespeed/iis/iis_rewrite_options.h"
#include "pagespeed/iis/iis_module_factory.h"
#include "pagespeed/iis/iis_daemon_html_capture.h"
#include "pagespeed/iis/iis_daemon_html_serve.h"
#include "pagespeed/iis/iis_inplace_url_agreement.h"
#include "pagespeed/iis/iis_local_request.h"
#include "pagespeed/iis/iis_server_context.h"
#include "pagespeed/iis/iis_final_view_module.h"
#include "pagespeed/iis/iis_registration.h"
#include "pagespeed/iis/iis_configuration.h"
#include "pagespeed/iis/iis_global_constants.h"
#include "pagespeed/iis/iis_self_fetch.h"
#include "pagespeed/iis/log_message_handler.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <google/protobuf/stubs/common.h>

// Release BoringSSL's process-wide TLS slot on DLL unload.
// Defined by the boringssl_dll_unload_tls_cleanup.patch we apply to @boringssl.
extern "C" void CRYPTO_thread_local_cleanup(void);

// ASan runtime configuration for IIS testing.
// Embedded in the DLL so IIS worker processes pick up these options
// automatically without requiring environment variable configuration.
#if defined(__SANITIZE_ADDRESS__) || \
    (defined(__has_feature) && __has_feature(address_sanitizer))
extern "C" const char* __asan_default_options() {
  // log_path must be quoted: the ASan flag parser splits on ':', so a bare
  // drive-letter colon aborts the runtime at init ("expected '='", exit 1) —
  // under IIS that is a silent w3wp crash-loop with no dump and no log.
  return "halt_on_error=0"
         ":log_path='C:\\pagespeed_asan'"
         ":detect_leaks=0";
}
#endif

// ---------------------------------------------------------------------------
// Global state (formerly in IISpeed's iisps.cpp)
// ---------------------------------------------------------------------------
namespace net_instaweb {

HMODULE currentModule = nullptr;
std::string modulePath;
std::string moduleFilename;
IisMessageHandler* message_handler = nullptr;
ConfigFactory* cf = nullptr;
// Backing thread system + timer for `message_handler`. Held in globals so
// DLL_PROCESS_DETACH can free them: SystemMessageHandler owns its mutex (via
// unique_ptr) but NOT its Timer (its dtor is empty), and nothing owned the
// thread system — so every app-pool recycle leaked both and tripped
// AppVerifier's Leak provider (stop 0x900) at FreeLibrary/unload.
ThreadSystem* dll_thread_system = nullptr;
Timer* dll_timer = nullptr;
// The image's two registrations (iis_registration.h).
IisRegistrations registrations;

}  // namespace net_instaweb


// ---------------------------------------------------------------------------
// MyGlobalModule — runs before any request module: preserves the pristine URL
// before other modules modify it, and makes the module's own fetches present
// as a remote client to IIS address restrictions
// ---------------------------------------------------------------------------
namespace net_instaweb {

class MyGlobalModule : public CGlobalModule {
 public:
  MyGlobalModule() {}
  ~MyGlobalModule() {}

  GLOBAL_NOTIFICATION_STATUS
  OnGlobalPreBeginRequest(IN IPreBeginRequestProvider* pProvider) override {
    UNREFERENCED_PARAMETER(pProvider);
    auto rq = pProvider->GetHttpContext()->GetRequest();

    // The module fetches its own site's resources from this server, from
    // loopback or the address the original request arrived on.  Without
    // this, an IP and Domain Restrictions rule admitting that address would
    // admit the fetch whoever the original client was, and the optimized
    // copy of a restricted resource would reach that client.  So a request
    // with the module's fetch marker from this server is given the client
    // address 224.0.0.0 here, before IpRestrictionModule and every other
    // request module (and the request log) read it.  See iis_self_fetch.h.
    HTTP_REQUEST* raw = rq->GetRawHttpRequest();
    PCSTR user_agent = rq->GetHeader(HttpHeaderUserAgent);
    if (raw != nullptr && user_agent != nullptr &&
        IisIsSelfFetch(StringPiece(user_agent),
                       rq->GetRemoteAddress(), rq->GetLocalAddress())) {
      SOCKADDR* remote = rq->GetRemoteAddress();
      IisRelabelSelfFetch(raw->Address.pRemoteAddress);
      if (remote != raw->Address.pRemoteAddress) {
        IisRelabelSelfFetch(remote);
      }
    }

    // When the request arrived, for the HTML cache's capture: an entry's
    // insert time is never later than the moment the origin was asked.
    // Written over whatever is there, so no earlier stage, and no client,
    // sets it.
    if (dll_timer != nullptr) {
      const std::wstring start = std::to_wstring(dll_timer->NowMs());
      pProvider->GetHttpContext()->GetRootContext()->SetServerVariable(
          kIisRequestStartVariable, start.c_str());
    }

    // Whether the request, as the client sent it, carries reverse-proxy
    // forwarding headers: the admin-style pages' local-request rule judges
    // on this, not on X-Original-URL that an inbound URL Rewrite rule adds
    // later in this request (iis_local_request.h).  Written over whatever is
    // there, like the start time above.
    {
      const bool forwarded = IisHasForwardingHeaders(
          [rq](const char* name) { return rq->GetHeader(name) != nullptr; });
      const char* record = IisArrivalForwardingRecord(forwarded);
      const std::wstring wide_record(record, record + strlen(record));
      pProvider->GetHttpContext()->GetRootContext()->SetServerVariable(
          kIisArrivalForwardingVariable, wide_record.c_str());
    }

    PCWSTR tmpx = nullptr;
    DWORD len;
    // Set X-PRISTINE-URL before any other module can modify the URL.
    pProvider->GetHttpContext()->GetRootContext()->GetServerVariable(
        "X-PRISTINE-URL", &tmpx, &len);
    if (tmpx == nullptr) {
      auto url = rq->GetRawHttpRequest()->CookedUrl.pFullUrl;
      pProvider->GetHttpContext()->GetRootContext()->SetServerVariable(
          "X-PRISTINE-URL", url);
      // Beside it, the decoded path IIS routes this request on, taken from
      // the same request: in-place optimization compares the module's
      // reading of the URL above with it (see IisInPlaceUrlAgrees).
      const HTTP_COOKED_URL& cooked = rq->GetRawHttpRequest()->CookedUrl;
      if (cooked.pAbsPath != nullptr) {
        const std::wstring path(cooked.pAbsPath,
                                cooked.AbsPathLength / sizeof(WCHAR));
        pProvider->GetHttpContext()->GetRootContext()->SetServerVariable(
            "X-PRISTINE-PATH", path.c_str());
        // And the decoded query of the same request (with its '?', empty
        // without one): in-place optimization records a response only while
        // IIS still executes the request under this path and query.  Kept
        // behind a one-character prefix, so a request without a query is
        // never read back as one whose query was not kept.
        std::wstring query(1, net_instaweb::kIisPristineQueryPrefix);
        if (cooked.pQueryString != nullptr) {
          query.append(cooked.pQueryString,
                       cooked.QueryStringLength / sizeof(WCHAR));
        }
        pProvider->GetHttpContext()->GetRootContext()->SetServerVariable(
            "X-PRISTINE-QUERY", query.c_str());
      }
      // And the request target as the client sent it, before an inbound
      // rewrite can replace it: the HTML cache keys a page on it.  The raw
      // target is bytes; each one is kept as one wide character.
      const HTTP_REQUEST* raw = rq->GetRawHttpRequest();
      if (raw->pRawUrl != nullptr && raw->RawUrlLength > 0) {
        const std::wstring target =
            net_instaweb::IisWidenRawTarget(raw->pRawUrl, raw->RawUrlLength);
        pProvider->GetHttpContext()->GetRootContext()->SetServerVariable(
            net_instaweb::kIisPristineTargetVariable, target.c_str());
      }
    }
    return GL_NOTIFICATION_CONTINUE;
  }

  VOID Terminate() override {
    delete this;
  }
};

}  // namespace net_instaweb


// ---------------------------------------------------------------------------
// DllMain — process attach/detach initialization
// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE hModule,
                      DWORD ul_reason_for_call,
                      LPVOID lpReserved) {
  switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH: {
      DisableThreadLibraryCalls(hModule);

      net_instaweb::HtmlKeywords::Init();

      net_instaweb::IisProcessContext::PSOL_PROCESS_CONTEXT =
          new net_instaweb::ProcessContext();


      // Create thread system and message handler.
      // SystemThreadSystem uses WinThreadSystem on Windows -- the native
      // Windows threading primitives adopted from IISpeed.
      // Keep the thread system + timer in globals so DLL_PROCESS_DETACH can free
      // them (message_handler owns only the mutex). See dll_thread_system above.
      net_instaweb::dll_thread_system = new net_instaweb::SystemThreadSystem();
      net_instaweb::dll_timer = net_instaweb::dll_thread_system->NewTimer();
      net_instaweb::message_handler = new net_instaweb::IisMessageHandler(
          net_instaweb::dll_timer, net_instaweb::dll_thread_system->NewMutex());

      net_instaweb::log_message_handler::Install(net_instaweb::message_handler);
      net_instaweb::IisRewriteDriverFactory::Initialize();
      net_instaweb::IisRewriteOptions::Initialize();
      net_instaweb::currentModule = hModule;
      break;
    }

    case DLL_PROCESS_DETACH:
      if (lpReserved != nullptr) {
        // The process is terminating and every other thread is gone: a fetch
        // that is still open can no longer complete, so nothing below may
        // wait for one.
        ASyncWinHTTP::WinHTTP::SetProcessTerminating();
      }
      delete net_instaweb::cf;
      net_instaweb::cf = nullptr;

      net_instaweb::IisRewriteOptions::Terminate();
      net_instaweb::IisRewriteDriverFactory::Terminate();

      // Counterpart of the DLL_PROCESS_ATTACH allocation above. Before this
      // delete, every IIS app-pool recycle leaked the ProcessContext and
      // tripped AppVerifier's Leak provider with Sig[8]=0x900 (ALLOCATION).
      // Must run before ShutdownProtobufLibrary so ~ProcessContext can still
      // touch protobuf state during its own teardown.
      delete net_instaweb::IisProcessContext::PSOL_PROCESS_CONTEXT;
      net_instaweb::IisProcessContext::PSOL_PROCESS_CONTEXT = nullptr;

      google::protobuf::ShutdownProtobufLibrary();
      net_instaweb::HtmlKeywords::ShutDown();

      // Route any further LOG() to stderr (the IIS counterpart of
      // Apache's pagespeed_child_exit shutdown ordering). Placed here, not at the top
      // of DETACH, so teardown diagnostics above keep flowing through the
      // sink while the message handler is still alive. What this closes:
      // the handler is deleted next, and this DLL's static destructors run
      // after DllMain returns — on the FreeLibrary detach (lpReserved ==
      // NULL) a straggler thread that survived app-pool drain must not LOG()
      // into either. On process-termination detach (lpReserved != NULL) the
      // OS has already terminated every other thread, so the flag only
      // guards teardown code below.
      pagespeed_logging::ShutDownLogging();
      if (lpReserved == nullptr) {
        // Unregister IisLogSink and null its global_message_handler BEFORE
        // deleting the handler it dereferences. Deinstall() previously had
        // no caller, so the sink kept a dangling handler pointer after
        // this delete. RemoveLogSink serializes with in-flight SendToSinks
        // under g_sinks_mutex, so this is safe against live threads.
        //
        // Skipped on process termination: threads were killed at arbitrary
        // points and one could have died holding g_sinks_mutex — taking it
        // here could hang DllMain. With the flag set, nothing reaches the
        // sink, so the dangling pointer below is unreachable anyway.
        net_instaweb::log_message_handler::Deinstall();
      }
      delete net_instaweb::message_handler;
      net_instaweb::message_handler = nullptr;

      // Free the thread system + timer created for message_handler. The handler
      // is already gone (it owned only the mutex, via unique_ptr), so the timer
      // and thread system now have no live users. Delete the timer before the
      // thread system that minted it.
      delete net_instaweb::dll_timer;
      net_instaweb::dll_timer = nullptr;
      delete net_instaweb::dll_thread_system;
      net_instaweb::dll_thread_system = nullptr;

      // Release BoringSSL's process-wide TLS slot. Must come
      // after any code path that could still touch BoringSSL thread locals.
      CRYPTO_thread_local_cleanup();
      break;

    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
      break;
  }
  return TRUE;
}

// ---------------------------------------------------------------------------
// RegisterModule — IIS calls this to register the HTTP module
// ---------------------------------------------------------------------------
extern "C" __declspec(dllexport) HRESULT __stdcall RegisterModule(
    DWORD dwServerVersion,
    IHttpModuleRegistrationInfo* pModuleInfo,
    IHttpServer* pGlobalInfo) {
  UNREFERENCED_PARAMETER(dwServerVersion);

  // IIS calls this once for each <globalModules> entry that names this
  // image: the main one and the final-view one, in either order.  The
  // process-wide setup runs once, and only the main registration sets the
  // module id every per-request module context is kept under.
  const net_instaweb::IisRegistrationKind kind =
      net_instaweb::IisRegistrationKindForName(pModuleInfo->GetName());
  if (!net_instaweb::registrations.NoteRegistered(kind,
                                                  pModuleInfo->GetId())) {
    // The configuration lists the same kind of entry twice: a second main
    // registration would replace the first one's module id.
    return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
  }

  if (net_instaweb::registrations.BeginProcessSetup()) {
    char mypath[MAX_PATH];
    GetModuleFileNameA(net_instaweb::currentModule, mypath, MAX_PATH);
    net_instaweb::moduleFilename = std::string(mypath);

    char* lastslash = strrchr(mypath, '\\');
    if (lastslash) lastslash[1] = 0;
    net_instaweb::modulePath = std::string(mypath);

    // Initialize the empty data chunk used for zero-length responses.
    emptydatachunk.DataChunkType = HttpDataChunkFromMemory;
    emptydatachunk.FromMemory.BufferLength = 0;
    emptydatachunk.FromMemory.pBuffer = const_cast<char*>(emptystring);

    net_instaweb::cf = new ConfigFactory();
  }

  // The server interface is the same for both registrations: kept for the
  // admin manager (a site's bindings).
  net_instaweb::SetIisHttpServer(pGlobalInfo);

  HRESULT hr = S_OK;
  if (kind == net_instaweb::IisRegistrationKind::kFinalView) {
    // Its send notification, at PRIORITY_ALIAS_FIRST: IIS runs it after its
    // header stages (customHeaders) and dynamic compression, the last point
    // a module sees the response before it goes out.  It reads that view,
    // and sends a Markdown answer the main registration kept for it with
    // exactly its own header set (iis_final_view_module.h).  Its
    // begin-request notification only marks the request, so the main
    // registration keeps such an answer only where this send will run.
    // IIS gives both entries of one image the same module id, so this
    // registration keeps no module context of its own.
    hr = pModuleInfo->SetRequestNotifications(
        new net_instaweb::IisFinalViewModuleFactory(),
        RQ_BEGIN_REQUEST | RQ_SEND_RESPONSE, 0);
    if (FAILED(hr)) return hr;
    return pModuleInfo->SetPriorityForRequestNotification(
        RQ_SEND_RESPONSE, PRIORITY_ALIAS_FIRST);
  }

  // Register global module for preserving pristine URLs.
  auto pGlobalModule = new net_instaweb::MyGlobalModule();
  hr = pModuleInfo->SetGlobalNotifications(
      pGlobalModule, GL_PRE_BEGIN_REQUEST);
  if (FAILED(hr)) return hr;

  hr = pModuleInfo->SetPriorityForGlobalNotification(
      GL_PRE_BEGIN_REQUEST, PRIORITY_ALIAS_FIRST);
  if (FAILED(hr)) return hr;

  // Register the HTTP module factory. The request is taken up at
  // RQ_RESOLVE_REQUEST_CACHE, the stage IIS runs after authentication and
  // authorization, so every IIS access rule has refused or admitted the
  // request before this module serves anything for it, including from its
  // cache.
  net_instaweb::IisModuleFactory::set_module_id(pModuleInfo->GetId());
  hr = pModuleInfo->SetRequestNotifications(
      new net_instaweb::IisModuleFactory(
          net_instaweb::modulePath,
          pGlobalInfo->GetAppPoolName(),
          net_instaweb::message_handler),
      RQ_BEGIN_REQUEST | RQ_SEND_RESPONSE | RQ_RESOLVE_REQUEST_CACHE,
      0);
  if (FAILED(hr)) return hr;

  // The begin-request notification carries one step only, and no serving:
  // removing an entity tag this module minted from the request's
  // conditionals, first, before any other module's handler or a forward sees
  // them (IisHttpModule::OnBeginRequest).
  hr = pModuleInfo->SetPriorityForRequestNotification(
      RQ_BEGIN_REQUEST, PRIORITY_ALIAS_FIRST);
  if (FAILED(hr)) return hr;

  hr = pModuleInfo->SetPriorityForRequestNotification(
      RQ_SEND_RESPONSE, PRIORITY_ALIAS_LAST);
  if (FAILED(hr)) return hr;

  hr = pModuleInfo->SetPriorityForRequestNotification(
      RQ_RESOLVE_REQUEST_CACHE, PRIORITY_ALIAS_FIRST);
  if (FAILED(hr)) return hr;

  return hr;
}

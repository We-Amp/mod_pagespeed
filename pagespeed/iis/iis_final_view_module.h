// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The final-view registration of the module image (iis_registration.h).
//
// IIS runs this module's send notification at PRIORITY_ALIAS_FIRST, after
// ProtocolSupportModule has written the site's customHeaders and after
// dynamic compression: the latest point a module sees the response headers
// before they go out, and the only one that sees them as the client will.
// The main registration's send runs well before those stages, so it cannot.
//
// For DaemonHtmlCache it does three things there:
//
//   * for an HTML response the module records, it reads that view for the
//     HTML cache engine and changes nothing;
//   * for a Markdown answer the main registration kept for it
//     (serve-variants, iis_daemon_html_serve.h), it replaces the empty
//     placeholder the main registration left with that answer and its
//     exact header set, removing every other line IIS and other modules
//     added, and only while the response is still that untouched
//     placeholder.  A placeholder that something else wrote into, or an
//     answer that cannot be completed, becomes a plain 500, in the server's
//     log too;
//   * at the send that ends the main request's response, it takes the HTML
//     cache latency sample (IisRecordDaemonHtmlLatencyAtSend), the
//     response being complete there.
//
// It also takes the begin-request notification, for one step: it marks the
// request (kIisFinalViewMarkVariable).  The main registration leaves a
// placeholder only for a request that carries the mark, so a placeholder is
// never left where this registration does not run.
//
// What it reads of the main registration's state it reads only through the
// main registration's own module context (IisModuleRequestContext, keyed by
// the main registration's module id), never through a header or a server
// variable.  The one thing it tells the main registration, the mark above,
// is a server variable only this registration sets; no request header maps
// to its name.  Its send can run on the thread that resumes
// a request the rewriter held, inside that thread's IndicateCompletion, so it
// reads nothing a thread set earlier for itself and takes no lock of its own
// (the latency sample's histogram takes its own mutex, a leaf held only
// inside its Add, as every statistic's is).  (A
// Markdown answer is never held: it is finalised on the thread that made
// it.)
//
// IIS gives both entries of one image the same module id, so this
// registration has no module context of its own: everything it shares with
// the main registration is the main registration's context.

#ifndef PAGESPEED_IIS_IIS_FINAL_VIEW_MODULE_H_
#define PAGESPEED_IIS_IIS_FINAL_VIEW_MODULE_H_

// clang-format off
#include <windows.h>
#include <sal.h>
#include <httpserv.h>
// clang-format on

#include "pagespeed/system/daemon_html_engine.h"

namespace net_instaweb {

// Every header line of an IIS response, known headers in their table order
// and then the unknown ones, as copies.
DaemonHtmlHeaderLines IisResponseHeaderLines(const HTTP_RESPONSE& response);

class IisFinalViewModule : public CHttpModule {
 public:
  IisFinalViewModule() = default;

  REQUEST_NOTIFICATION_STATUS OnBeginRequest(
      IN IHttpContext* pHttpContext,
      IN IHttpEventProvider* pProvider) override;

  REQUEST_NOTIFICATION_STATUS OnSendResponse(
      IN IHttpContext* pHttpContext,
      IN ISendResponseProvider* pProvider) override;

  // Allocated in request memory; IIS frees it with the request.
  VOID Dispose() override { this->~IisFinalViewModule(); }

 private:
  IisFinalViewModule(const IisFinalViewModule&) = delete;
  IisFinalViewModule& operator=(const IisFinalViewModule&) = delete;
};

class IisFinalViewModuleFactory : public IHttpModuleFactory {
 public:
  IisFinalViewModuleFactory() = default;
  HRESULT GetHttpModule(OUT CHttpModule** ppModule,
                        IN IModuleAllocator* pAllocator) override;
  void Terminate() override { delete this; }
};

}  // namespace net_instaweb

#endif  // PAGESPEED_IIS_IIS_FINAL_VIEW_MODULE_H_

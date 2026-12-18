// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/iis/iis_final_view_module.h"

#include <cstring>
#include <memory>
#include <new>

#include "pagespeed/iis/iis_daemon_html_capture.h"
#include "pagespeed/iis/iis_daemon_html_serve.h"
#include "pagespeed/iis/iis_global_constants.h"
#include "pagespeed/iis/iis_misc.h"
#include "pagespeed/iis/iis_module_factory.h"
#include "pagespeed/iis/iis_module_request_context.h"
#include "pagespeed/iis/iis_request_context.h"
#include "pagespeed/iis/iis_server_context.h"

namespace net_instaweb {

namespace {

// Replaces the pending error response with the Markdown answer the main
// registration kept (iis_daemon_html_serve.h).  Runs at the first send that
// carries the headers, on the thread that made the answer.
void FinalizeIisMarkdownAnswer(IHttpContext* http_context,
                               IisInnerRequestContext* inner) {
  std::unique_ptr<IisMarkdownAnswer> answer = inner->take_markdown_answer();
  IHttpResponse* response = http_context->GetResponse();
  HTTP_RESPONSE* raw =
      response == nullptr ? nullptr : response->GetRawHttpResponse();
  if (answer == nullptr || raw == nullptr) return;
  USHORT status = 0;
  USHORT substatus = 0;
  response->GetStatus(&status, &substatus);
  const IisMarkdownFinalPlan plan =
      PlanIisMarkdownFinal(status, substatus, raw->EntityChunkCount,
                           IisResponseHeaderLines(*raw), *answer);
  IisServerContext* server_context = inner->server_context();
  if (plan.transport_conflict) {
    DaemonHtmlEngine* engine = server_context->daemon_html_engine_if_built();
    if (engine != nullptr) engine->NoteTransportConflict();
  }
  if (!plan.finalize) {
    // Another module replaced the response (a custom error page) or encoded
    // it: it goes out as that stage made it, and the site answers later
    // Markdown requests with their HTML.
    server_context->NoteDaemonHtmlMarkdownNotFinalized(
        plan.transport_conflict
            ? "a compressor encoded the response the module left for it"
            : "another module, such as a custom error page, replaced the "
              "response first");
    return;
  }
  // The body first, before the response changes: a failure leaves the
  // pending error.
  char* body = nullptr;
  HTTP_DATA_CHUNK* chunk = nullptr;
  if (!answer->body.empty()) {
    const DWORD size = static_cast<DWORD>(answer->body.size());
    body = static_cast<char*>(http_context->AllocateRequestMemory(size));
    chunk = static_cast<HTTP_DATA_CHUNK*>(
        http_context->AllocateRequestMemory(sizeof(HTTP_DATA_CHUNK)));
    if (body == nullptr || chunk == nullptr) return;
    memcpy(body, answer->body.data(), size);
    memset(chunk, 0, sizeof(*chunk));
    chunk->DataChunkType = HttpDataChunkFromMemory;
    chunk->FromMemory.pBuffer = body;
    chunk->FromMemory.BufferLength = size;
  }
  bool ok = true;
  for (const GoogleString& name : plan.remove) {
    ok = ok && SUCCEEDED(response->DeleteHeader(name.c_str()));
  }
  ok = ok && SUCCEEDED(response->SetStatus(
                 static_cast<USHORT>(answer->status),
                 answer->status == 304 ? "Not Modified" : "OK", 0, S_OK,
                 nullptr, TRUE));
  for (const auto& [name, value] : answer->headers) {
    ok = ok && SUCCEEDED(response->SetHeader(
                   name.c_str(), value.c_str(),
                   static_cast<USHORT>(value.size()), TRUE));
  }
  if (!ok) {
    // A header that could not be removed or set: never a Markdown answer
    // with the wrong header set.
    response->Clear();
    response->SetStatus(500, "Internal Server Error", 0, S_OK, nullptr, TRUE);
    return;
  }
  if (chunk != nullptr) {
    raw->pEntityChunks = chunk;
    raw->EntityChunkCount = 1;
  }
  DisarmResponseCaches(response);
}

// The HTML cache latency sample of the request's response
// (IisRecordDaemonHtmlLatencyAtSend), at this send when it ends the
// response.
void RecordIisDaemonHtmlLatency(IHttpContext* http_context,
                                ISendResponseProvider* provider,
                                IisInnerRequestContext* inner) {
  IisServerContext* server_context = inner->server_context();
  IHttpConnection* connection = http_context->GetConnection();
  IisRecordDaemonHtmlLatencyAtSend(
      inner->agent_class_slot(),
      server_context == nullptr
          ? nullptr
          : server_context->daemon_html_latency_histograms(),
      http_context->GetParentContext() == nullptr,
      (provider->GetFlags() & HTTP_SEND_RESPONSE_FLAG_MORE_DATA) != 0,
      connection != nullptr && connection->IsConnected());
}

// Drops the repeats of a token in the response's Vary line.  Touches the
// response only when there is a repeat.
void DeduplicateVaryHeader(IHttpContext* http_context) {
  IHttpResponse* response = http_context->GetResponse();
  if (response == nullptr) return;
  USHORT length = 0;
  PCSTR vary = response->GetHeader(HttpHeaderVary, &length);
  if (vary == nullptr || length == 0) return;
  const GoogleString current(vary, length);
  const GoogleString deduplicated = IisVaryWithoutDuplicates(current);
  if (deduplicated == current) return;
  response->SetHeader(HttpHeaderVary, deduplicated.c_str(),
                      static_cast<USHORT>(deduplicated.size()), TRUE);
}

}  // namespace

DaemonHtmlHeaderLines IisResponseHeaderLines(const HTTP_RESPONSE& response) {
  DaemonHtmlHeaderLines lines;
  for (int i = 0; i < HttpHeaderResponseMaximum; ++i) {
    const HTTP_KNOWN_HEADER& known = response.Headers.KnownHeaders[i];
    if (known.pRawValue != nullptr && known.RawValueLength > 0) {
      lines.emplace_back(HTTP_HEADER_ID_STRINGS_RESPONSE[i],
                         GoogleString(known.pRawValue, known.RawValueLength));
    }
  }
  if (response.Headers.pUnknownHeaders != nullptr) {
    for (USHORT i = 0; i < response.Headers.UnknownHeaderCount; ++i) {
      const HTTP_UNKNOWN_HEADER& unknown = response.Headers.pUnknownHeaders[i];
      if (unknown.pName == nullptr || unknown.NameLength == 0) continue;
      lines.emplace_back(
          GoogleString(unknown.pName, unknown.NameLength),
          unknown.pRawValue == nullptr
              ? GoogleString()
              : GoogleString(unknown.pRawValue, unknown.RawValueLength));
    }
  }
  return lines;
}

REQUEST_NOTIFICATION_STATUS IisFinalViewModule::OnSendResponse(
    IN IHttpContext* pHttpContext, IN ISendResponseProvider* pProvider) {
  // Only the main registration's own context says whether this response is
  // one the module records.  Without the main entry (it was removed while
  // this one stayed) there is no such context to read.
  if (IisModuleFactory::module_id() == nullptr) return RQ_NOTIFICATION_CONTINUE;
  IisModuleRequestContext* request_context =
      IisModuleRequestContext::GetRequestContext(pHttpContext);
  if (request_context == nullptr) return RQ_NOTIFICATION_CONTINUE;
  IisInnerRequestContext* inner = request_context->GetInnerContext();
  if (inner == nullptr) return RQ_NOTIFICATION_CONTINUE;
  // This entry runs for the site: it can send a Markdown answer.
  inner->server_context()->NoteDaemonHtmlFinalViewSeen();
  // Dynamic compression has run by now and may have appended a token the
  // module wrote already (Accept-Encoding): one of each goes out.
  if (pProvider->GetHeadersBeingSent()) {
    DeduplicateVaryHeader(pHttpContext);
  }
  // A Markdown answer the main registration kept for this send.
  if (inner->markdown_answer_pending()) {
    if (pProvider->GetHeadersBeingSent()) {
      FinalizeIisMarkdownAnswer(pHttpContext, inner);
    }
    RecordIisDaemonHtmlLatency(pHttpContext, pProvider, inner);
    return RQ_NOTIFICATION_CONTINUE;
  }
  // The response is complete at its last send: the capture below only reads
  // it.
  RecordIisDaemonHtmlLatency(pHttpContext, pProvider, inner);
  IisDaemonHtmlCapture* capture = inner->daemon_html_capture();
  if (capture == nullptr) return RQ_NOTIFICATION_CONTINUE;

  // The headers go out with the first send that carries them; later sends
  // carry none.
  if (pProvider->GetHeadersBeingSent() && capture->needs_final_view()) {
    IHttpResponse* response = pHttpContext->GetResponse();
    const HTTP_RESPONSE* raw =
        response == nullptr ? nullptr : response->GetRawHttpResponse();
    if (raw != nullptr) {
      capture->NoteFinalView(raw->StatusCode, IisResponseHeaderLines(*raw));
    }
  }
  IHttpConnection* connection = pHttpContext->GetConnection();
  if (connection == nullptr || !connection->IsConnected()) {
    capture->NoteAborted();
  }
  return RQ_NOTIFICATION_CONTINUE;
}

HRESULT IisFinalViewModuleFactory::GetHttpModule(
    OUT CHttpModule** ppModule, IN IModuleAllocator* pAllocator) {
  if (ppModule == nullptr || pAllocator == nullptr) return E_INVALIDARG;
  void* memory = pAllocator->AllocateMemory(sizeof(IisFinalViewModule));
  if (memory == nullptr) return HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
  *ppModule = new (memory) IisFinalViewModule();
  return S_OK;
}

}  // namespace net_instaweb

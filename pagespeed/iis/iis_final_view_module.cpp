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

// An answer that cannot go out as it was made: the client gets a plain
// error, the request's log record is corrected when it is ready
// (CorrectIisMarkdownLogRecord), and the site answers later Markdown
// requests with their HTML.  Never an empty success, and never a Markdown
// answer with a header set that is not its own.
void FailIisMarkdownAnswer(IHttpResponse* response,
                           IisInnerRequestContext* inner, const char* why) {
  response->Clear();
  if (FAILED(response->SetStatus(kIisMarkdownFailedStatus,
                                 "Internal Server Error", 0, S_OK, nullptr,
                                 TRUE))) {
    // The cleared response is a success again and must not go out as one:
    // the status is written straight into the response, and where even
    // that cannot be done the connection is closed.
    HTTP_RESPONSE* raw = response->GetRawHttpResponse();
    if (raw != nullptr) {
      raw->StatusCode = static_cast<USHORT>(kIisMarkdownFailedStatus);
    } else {
      response->ResetConnection();
    }
  }
  DisarmResponseCaches(response);
  inner->set_markdown_answer_failed();
  inner->server_context()->NoteDaemonHtmlMarkdownNotFinalized(why);
}

// Replaces the placeholder with the Markdown answer the main registration
// kept (iis_daemon_html_serve.h).  Runs at the first send that carries the
// headers, on the thread that made the answer.
void FinalizeIisMarkdownAnswer(IHttpContext* http_context,
                               ISendResponseProvider* provider,
                               IisInnerRequestContext* inner) {
  std::unique_ptr<IisMarkdownAnswer> answer = inner->take_markdown_answer();
  IHttpResponse* response = http_context->GetResponse();
  HTTP_RESPONSE* raw =
      response == nullptr ? nullptr : response->GetRawHttpResponse();
  if (answer == nullptr || response == nullptr) return;
  if (raw == nullptr) {
    FailIisMarkdownAnswer(response, inner, "the response could not be read");
    return;
  }
  USHORT status = 0;
  USHORT substatus = 0;
  response->GetStatus(&status, &substatus);
  const IisMarkdownFinalPlan plan = PlanIisMarkdownFinal(
      status, raw->EntityChunkCount,
      (provider->GetFlags() & HTTP_SEND_RESPONSE_FLAG_MORE_DATA) != 0,
      IisResponseHeaderLines(*raw), *answer);
  IisServerContext* server_context = inner->server_context();
  if (plan.transport_conflict) {
    DaemonHtmlEngine* engine = server_context->daemon_html_engine_if_built();
    if (engine != nullptr) engine->NoteTransportConflict();
  }
  if (plan.fail) {
    // The placeholder's status is still there, but it is not the
    // placeholder any more.
    FailIisMarkdownAnswer(
        response, inner,
        plan.transport_conflict
            ? "a compressor encoded the response the module left for it"
            : "another module wrote into the response the module left for it");
    return;
  }
  if (!plan.finalize) {
    // Another module answered the request with a status of its own (a
    // redirect, an error page): it goes out as that module made it, and the
    // site answers later Markdown requests with their HTML.
    server_context->NoteDaemonHtmlMarkdownNotFinalized(
        "another module answered the request with a status of its own");
    return;
  }
  // The body first, before the response changes.
  char* body = nullptr;
  HTTP_DATA_CHUNK* chunk = nullptr;
  if (!answer->body.empty()) {
    const DWORD size = static_cast<DWORD>(answer->body.size());
    body = static_cast<char*>(http_context->AllocateRequestMemory(size));
    chunk = static_cast<HTTP_DATA_CHUNK*>(
        http_context->AllocateRequestMemory(sizeof(HTTP_DATA_CHUNK)));
    if (body == nullptr || chunk == nullptr) {
      FailIisMarkdownAnswer(response, inner,
                            "no memory for the answer's body");
      return;
    }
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
    FailIisMarkdownAnswer(response, inner,
                          "a header of the answer could not be set");
    return;
  }
  if (chunk != nullptr) {
    raw->pEntityChunks = chunk;
    raw->EntityChunkCount = 1;
  }
  DisarmResponseCaches(response);
}

// IIS filled the request's log record with the placeholder's status before
// this send ran.  For an answer that failed (FailIisMarkdownAnswer) the
// record is given the status the client got, at the first send that has the
// record ready; when no such send comes, the record stays as it was filled.
void CorrectIisMarkdownLogRecord(ISendResponseProvider* provider,
                                 IisInnerRequestContext* inner) {
  if (!inner->markdown_answer_failed() || !provider->GetReadyToLogData()) {
    return;
  }
  auto* data = provider->GetLogData();
  if (data == nullptr) return;
  HTTP_LOG_FIELDS_DATA* fields =
      static_cast<HTTP_LOG_FIELDS_DATA*>(static_cast<void*>(data));
  if (fields->Base.Type != HttpLogDataTypeFields) return;
  fields->ProtocolStatus = static_cast<USHORT>(kIisMarkdownFailedStatus);
  fields->SubStatus = 0;
  if (SUCCEEDED(provider->SetLogData(data))) {
    inner->set_markdown_answer_failure_logged();
  }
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

REQUEST_NOTIFICATION_STATUS IisFinalViewModule::OnBeginRequest(
    IN IHttpContext* pHttpContext, IN IHttpEventProvider* pProvider) {
  UNREFERENCED_PARAMETER(pProvider);
  // This entry runs for the request, so its send will: the main
  // registration keeps a Markdown answer for that send only for a request
  // that carries this mark (iis_daemon_html_serve.h).  The mark is the
  // request's own number, on the root request, where the main registration
  // reads it.
  IHttpContext* root = pHttpContext->GetRootContext();
  IHttpRequest* request = root == nullptr ? nullptr : root->GetRequest();
  const HTTP_REQUEST* raw =
      request == nullptr ? nullptr : request->GetRawHttpRequest();
  if (raw != nullptr) {
    root->SetServerVariable(kIisFinalViewMarkVariable,
                            IisFinalViewMark(raw->RequestId).c_str());
  }
  return RQ_NOTIFICATION_CONTINUE;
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
  // Dynamic compression has run by now and may have appended a token the
  // module wrote already (Accept-Encoding): one of each goes out.
  if (pProvider->GetHeadersBeingSent()) {
    DeduplicateVaryHeader(pHttpContext);
  }
  // A Markdown answer the main registration kept for this send, or one
  // that failed at an earlier send of this response.
  if (inner->markdown_answer_pending() || inner->markdown_answer_failed()) {
    if (inner->markdown_answer_pending() && pProvider->GetHeadersBeingSent()) {
      FinalizeIisMarkdownAnswer(pHttpContext, pProvider, inner);
    }
    CorrectIisMarkdownLogRecord(pProvider, inner);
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

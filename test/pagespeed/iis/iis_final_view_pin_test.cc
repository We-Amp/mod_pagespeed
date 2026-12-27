// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The final-view registration and the HTML cache capture on IIS, pinned by
// reading the port source as data (the registration and the notifications
// sit behind the IIS runtime headers), the idiom of
// iis_request_stage_pin_test.cc.  What is pinned:
//
//   * RegisterModule tells the two registrations apart by name, runs the
//     process-wide setup once, and sets the module id every per-request
//     context is kept under from the main registration only;
//   * the final-view registration has a send notification, at
//     PRIORITY_ALIAS_FIRST, and a begin-request notification that only
//     marks the request, and keeps no module context of its own (IIS
//     gives both entries of one image the same module id); its send
//     reaches the request's state only through the main registration's
//     module context, completes nothing and takes no lock, and changes the
//     response only to finalise a Markdown answer the main registration
//     kept, after the plan says the response is still the placeholder, or
//     to replace a placeholder that cannot be finalised with an error;
//   * the main registration never writes a Markdown answer itself, leaves
//     a placeholder that is no error and that no cache may store, and
//     leaves none for a request the final-view entry did not mark or on a
//     site where an answer could not be sent before;
//   * the capture's body is fed only from the main registration's send,
//     before that send clears the response for the rewriter, so the
//     module's rewritten output can never be recorded.
//
// The behaviour itself is checked on a real IIS by the rig acceptance
// script under test/system/iis/html_report/.

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// Reads a port source file and removes every whitespace byte.
GoogleString ReadStrippedSource(const GoogleString& file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = RunfilePath(StrCat("pagespeed/iis/", file_name));
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  CHECK(!source.empty()) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

// The body of the function whose definition starts with `signature`, braces
// included, or an empty string.
GoogleString FunctionBody(const GoogleString& text,
                          const GoogleString& signature) {
  const size_t at = text.find(signature);
  if (at == GoogleString::npos) {
    return "";
  }
  const size_t open = text.find('{', at);
  int depth = 0;
  for (size_t i = open; i < text.size(); ++i) {
    if (text[i] == '{') {
      ++depth;
    } else if (text[i] == '}' && --depth == 0) {
      return text.substr(open, i + 1 - open);
    }
  }
  return "";
}

int CountOf(const GoogleString& text, const GoogleString& token) {
  int count = 0;
  for (size_t at = text.find(token); at != GoogleString::npos;
       at = text.find(token, at + 1)) {
    ++count;
  }
  return count;
}

// Member calls the final-view handler may make: reads of the request's
// state and of the response, and the capture's own notes.
const char* const kCallsAllowedInFinalView[] = {
    "GetInnerContext",  "daemon_html_capture", "GetHeadersBeingSent",
    "needs_final_view", "GetResponse",         "GetRawHttpResponse",
    "NoteFinalView",    "GetConnection",       "IsConnected",
    "NoteAborted",      "markdown_answer_pending",
    "markdown_answer_failed",
};

class IisFinalViewPinTest : public testing::Test {};

TEST_F(IisFinalViewPinTest, RegisterModuleKeepsTheMainIdToTheMainEntry) {
  const GoogleString dll = ReadStrippedSource("dll_main.cc");
  const GoogleString registration =
      FunctionBody(dll, "HRESULT__stdcallRegisterModule(");
  ASSERT_FALSE(registration.empty())
      << "RegisterModule was not found; this pin needs updating";

  const size_t kind_at =
      registration.find("IisRegistrationKindForName(pModuleInfo->GetName())");
  const size_t noted_at = registration.find("registrations.NoteRegistered(");
  const size_t setup_at =
      registration.find("registrations.BeginProcessSetup()");
  const size_t final_at =
      registration.find("kind==net_instaweb::IisRegistrationKind::kFinalView");
  ASSERT_NE(GoogleString::npos, kind_at);
  ASSERT_NE(GoogleString::npos, noted_at);
  ASSERT_NE(GoogleString::npos, setup_at);
  ASSERT_NE(GoogleString::npos, final_at);
  EXPECT_LT(kind_at, noted_at);
  EXPECT_LT(noted_at, setup_at);
  EXPECT_LT(setup_at, final_at);

  // The process-wide setup is made once, inside the once-only branch.
  EXPECT_EQ(1, CountOf(dll, "newConfigFactory()"));
  const size_t config_at = registration.find("newConfigFactory()");
  EXPECT_LT(setup_at, config_at);
  EXPECT_LT(config_at, final_at);

  // The final-view branch returns before the main registration's work.
  const GoogleString final_branch =
      FunctionBody(registration.substr(final_at),
                   "kind==net_instaweb::IisRegistrationKind::kFinalView");
  ASSERT_FALSE(final_branch.empty());
  // This pin said "its send and nothing else".  The rule is another one
  // now: the registration also takes begin-request, to mark the request, so
  // the main registration leaves a placeholder only where this send runs.
  EXPECT_NE(
      GoogleString::npos,
      final_branch.find("SetRequestNotifications(newnet_instaweb::"
                        "IisFinalViewModuleFactory(),"
                        "RQ_BEGIN_REQUEST|RQ_SEND_RESPONSE,0)"))
      << "the final-view registration takes more than its send and its "
         "begin-request, or lost one of them";
  EXPECT_NE(GoogleString::npos,
            final_branch.find("SetPriorityForRequestNotification("
                              "RQ_SEND_RESPONSE,PRIORITY_ALIAS_FIRST)"))
      << "the final-view send no longer runs after IIS's header stages";
  EXPECT_EQ(CountOf(final_branch, "RQ_SEND_RESPONSE") +
                CountOf(final_branch, "RQ_BEGIN_REQUEST"),
            CountOf(final_branch, "RQ_"))
      << "the final-view branch names another notification";
  EXPECT_EQ(1, CountOf(final_branch, "RQ_BEGIN_REQUEST"));
  for (const char* name : {"set_module_id", "SetGlobalNotifications",
                           "IisModuleFactory(", "RQ_RESOLVE_REQUEST_CACHE",
                           "GetId()"}) {
    EXPECT_EQ(GoogleString::npos, final_branch.find(name))
        << "the final-view branch names " << name;
  }

  // Only the main path, after the final-view branch, sets the module id
  // the per-request contexts are kept under, and registers the global
  // notification.
  EXPECT_EQ(1, CountOf(dll, "set_module_id("));
  const size_t id_at = registration.find("set_module_id(pModuleInfo->GetId())");
  ASSERT_NE(GoogleString::npos, id_at);
  EXPECT_LT(final_at + final_branch.size(), id_at);
  const size_t global_at = registration.find("SetGlobalNotifications(");
  ASSERT_NE(GoogleString::npos, global_at);
  EXPECT_LT(final_at + final_branch.size(), global_at);
}

TEST_F(IisFinalViewPinTest, TheFinalViewModuleOnlyReadsAtItsSend) {
  const GoogleString header = ReadStrippedSource("iis_final_view_module.h");
  EXPECT_NE(GoogleString::npos, header.find("OnSendResponse("));
  EXPECT_NE(GoogleString::npos, header.find("OnBeginRequest("));
  // This pin counted one handler.  There are two now: the send, and the
  // begin-request that marks the request (pinned below).
  EXPECT_EQ(2, CountOf(header, "REQUEST_NOTIFICATION_STATUSOn"))
      << "the final-view module handles a notification besides its send "
         "and its begin-request";
  EXPECT_EQ(GoogleString::npos, header.find("OnAsyncCompletion("));

  const GoogleString cc = ReadStrippedSource("iis_final_view_module.cpp");
  const GoogleString send =
      FunctionBody(cc, "IisFinalViewModule::OnSendResponse(");
  ASSERT_FALSE(send.empty())
      << "IisFinalViewModule::OnSendResponse was not found; this pin needs "
         "updating";
  // The request's state comes from the main registration's module context
  // and from nowhere else.
  EXPECT_EQ(1, CountOf(send,
                       "IisModuleRequestContext::GetRequestContext("
                       "pHttpContext)"));
  for (const char* name :
       {"GetServerVariable", "GetHeader(", "GetModuleContext",
        "SetModuleContext", "thread_local", "Tls", "Lock",
        "EnterCriticalSection", "mutex"}) {
    EXPECT_EQ(GoogleString::npos, send.find(name))
        << "the final-view send names " << name;
  }
  EXPECT_EQ(GoogleString::npos, cc.find("thread_local"));
  // It never takes a module context slot: the slot is the main
  // registration's (both entries share one module id).
  EXPECT_EQ(GoogleString::npos, cc.find("SetModuleContext"));
  EXPECT_EQ(GoogleString::npos, cc.find("GetModuleContext("));
  // The one writer it calls, for a pending Markdown answer only, at the
  // first send that carries the headers.
  EXPECT_EQ(1, CountOf(send, "FinalizeIisMarkdownAnswer("));
  EXPECT_NE(GoogleString::npos,
            send.find("if(inner->markdown_answer_pending()&&"
                      "pProvider->GetHeadersBeingSent()){"
                      "FinalizeIisMarkdownAnswer(pHttpContext,pProvider,"
                      "inner);}"));
  // The log record of a failed answer is corrected after that, at every
  // send of such a response until one has the record ready.
  const size_t log_at = send.find("CorrectIisMarkdownLogRecord(pProvider,inner);");
  ASSERT_NE(GoogleString::npos, log_at);
  EXPECT_LT(send.find("FinalizeIisMarkdownAnswer("), log_at);
  const size_t pending_at = send.find("inner->markdown_answer_pending()");
  const size_t finalize_at = send.find("FinalizeIisMarkdownAnswer(");
  const size_t capture_at = send.find("daemon_html_capture()");
  ASSERT_NE(GoogleString::npos, pending_at);
  ASSERT_NE(GoogleString::npos, capture_at);
  EXPECT_LT(pending_at, finalize_at);
  EXPECT_LT(finalize_at, capture_at);
  // It continues the pipeline, always.
  EXPECT_EQ(CountOf(send, "return"),
            CountOf(send, "returnRQ_NOTIFICATION_CONTINUE;"));
  // Every member call is on the allowed list: nothing is set, deleted,
  // written, cleared or completed.
  for (size_t at = send.find("->"); at != GoogleString::npos;
       at = send.find("->", at + 2)) {
    const size_t open = send.find('(', at);
    ASSERT_NE(GoogleString::npos, open);
    GoogleString name = send.substr(at + 2, open - at - 2);
    size_t ident = 0;
    while (ident < name.size() &&
           (isalnum(static_cast<unsigned char>(name[ident])) ||
            name[ident] == '_')) {
      ++ident;
    }
    if (ident < name.size()) {
      // A field, not a call: only read, and only the status.
      EXPECT_EQ("StatusCode", name.substr(0, ident));
      EXPECT_NE('=', name[ident]) << "the final-view send writes ->" << name;
      continue;
    }
    bool allowed = false;
    for (const char* call : kCallsAllowedInFinalView) {
      allowed = allowed || name == call;
    }
    EXPECT_TRUE(allowed) << "the final-view send calls ->" << name;
  }
}

TEST_F(IisFinalViewPinTest, AMarkdownAnswerIsFinalisedOnlyAfterThePlanSaysSo) {
  const GoogleString cc = ReadStrippedSource("iis_final_view_module.cpp");
  const GoogleString finalize =
      FunctionBody(cc, "voidFinalizeIisMarkdownAnswer(");
  ASSERT_FALSE(finalize.empty())
      << "FinalizeIisMarkdownAnswer was not found; this pin needs updating";
  // The answer is taken once, the plan is made from the response as it is,
  // and nothing is written before the plan says the response is still the
  // placeholder.
  const size_t take_at = finalize.find("inner->take_markdown_answer()");
  const size_t plan_at = finalize.find("PlanIisMarkdownFinal(");
  const size_t fail_at = finalize.find("if(plan.fail){");
  const size_t refuse_at = finalize.find("if(!plan.finalize){");
  ASSERT_NE(GoogleString::npos, take_at);
  ASSERT_NE(GoogleString::npos, plan_at);
  ASSERT_NE(GoogleString::npos, fail_at);
  ASSERT_NE(GoogleString::npos, refuse_at);
  EXPECT_LT(take_at, plan_at);
  EXPECT_LT(plan_at, fail_at);
  EXPECT_LT(fail_at, refuse_at);
  // Every header call is checked.
  EXPECT_EQ(0, CountOf(finalize, ";response->DeleteHeader("));
  EXPECT_EQ(0, CountOf(finalize, ";response->SetHeader("));

  // This pin said "a refused answer writes nothing", which left the error
  // placeholder to go out.  The placeholder is a success now, so the rule
  // has two halves.  A response that still has the placeholder's status
  // but is not the placeholder becomes an error, through the one function
  // that does that, and nothing else is written for it.
  const GoogleString failed =
      FunctionBody(finalize.substr(fail_at), "if(plan.fail){");
  ASSERT_FALSE(failed.empty());
  EXPECT_NE(GoogleString::npos,
            failed.find("FailIisMarkdownAnswer(response,inner,"));
  EXPECT_NE(GoogleString::npos, failed.find("return;}"));
  // A response another module gave its own status is still left exactly as
  // it is, and the site is latched: it answers later Markdown requests
  // with their HTML.
  const GoogleString refused =
      FunctionBody(finalize.substr(refuse_at), "if(!plan.finalize){");
  ASSERT_FALSE(refused.empty());
  EXPECT_NE(GoogleString::npos,
            refused.find("server_context->NoteDaemonHtmlMarkdownNotFinalized("));
  EXPECT_NE(GoogleString::npos, refused.find("return;}"));
  for (const char* write : {"DeleteHeader(", "SetStatus(", "SetHeader(",
                            "pEntityChunks", "Clear("}) {
    const size_t at = finalize.find(write);
    if (at != GoogleString::npos) {
      EXPECT_LT(refuse_at + refused.size(), at)
          << write << " before the plan allowed it";
    }
    EXPECT_EQ(GoogleString::npos, refused.find(write))
        << "a response with another module's status is written to: " << write;
    EXPECT_EQ(GoogleString::npos, failed.find(write))
        << "a failed answer is written outside FailIisMarkdownAnswer: "
        << write;
  }
  EXPECT_EQ(GoogleString::npos, refused.find("FailIisMarkdownAnswer("));

  // No path that gives the answer up leaves the placeholder: each return
  // after the answer was taken, but the last, follows a failure or the
  // other module's status.  (Four failures: the response cannot be read,
  // the plan says so, no memory for the body, a header call failed.)
  EXPECT_EQ(4, CountOf(finalize, "FailIisMarkdownAnswer("));
  EXPECT_EQ(6, CountOf(finalize, "return;"));
  EXPECT_EQ(5, CountOf(finalize, ");return;}"));
  EXPECT_NE(GoogleString::npos,
            finalize.find("if(answer==nullptr||response==nullptr)return;"));
  // The answer's body is attached only after every header call succeeded.
  const size_t ok_at = finalize.find("if(!ok){");
  ASSERT_NE(GoogleString::npos, ok_at);
  EXPECT_LT(ok_at, finalize.find("raw->pEntityChunks=chunk;"));

  // What a failure does: the response is cleared to a plain error, the
  // request is noted for its log record, and the site is latched.
  const GoogleString fail =
      FunctionBody(cc, "voidFailIisMarkdownAnswer(");
  ASSERT_FALSE(fail.empty());
  const size_t clear_at = fail.find("response->Clear();");
  // The status call is never unchecked: a cleared response is a success
  // again.  When the error status cannot be set it is written straight
  // into the response, and without a response to write to the connection
  // is closed.  Never an empty success.
  const size_t status_at = fail.find(
      "if(FAILED(response->SetStatus(kIisMarkdownFailedStatus,");
  ASSERT_NE(GoogleString::npos, clear_at);
  ASSERT_NE(GoogleString::npos, status_at);
  EXPECT_LT(clear_at, status_at);
  EXPECT_EQ(1, CountOf(fail, "SetStatus("));
  EXPECT_EQ(0, CountOf(fail, ";response->SetStatus("));
  const GoogleString unset = FunctionBody(
      fail.substr(status_at),
      "if(FAILED(response->SetStatus(kIisMarkdownFailedStatus,");
  ASSERT_FALSE(unset.empty());
  EXPECT_NE(GoogleString::npos,
            unset.find("if(raw!=nullptr){raw->StatusCode=static_cast<USHORT>("
                       "kIisMarkdownFailedStatus);}else{"
                       "response->ResetConnection();}"));
  // The plan is told whether a body follows in later sends.
  EXPECT_NE(GoogleString::npos,
            finalize.find("(provider->GetFlags()&"
                          "HTTP_SEND_RESPONSE_FLAG_MORE_DATA)!=0,"));
  EXPECT_NE(GoogleString::npos, fail.find("inner->set_markdown_answer_failed();"));
  EXPECT_NE(GoogleString::npos,
            fail.find("server_context()->NoteDaemonHtmlMarkdownNotFinalized("));
  EXPECT_EQ(GoogleString::npos, fail.find("SetHeader("));
  EXPECT_EQ(GoogleString::npos, fail.find("pEntityChunks"));

  // The log record: only for a failed answer, only when IIS has the record
  // ready, and it is given the status the client got.
  const GoogleString log =
      FunctionBody(cc, "voidCorrectIisMarkdownLogRecord(");
  ASSERT_FALSE(log.empty());
  const size_t guard_at = log.find(
      "if(!inner->markdown_answer_failed()||!provider->GetReadyToLogData()){"
      "return;}");
  ASSERT_NE(GoogleString::npos, guard_at);
  EXPECT_LT(guard_at, log.find("GetLogData()"));
  EXPECT_LT(guard_at, log.find("SetLogData("));
  EXPECT_NE(GoogleString::npos,
            log.find("fields->ProtocolStatus=static_cast<USHORT>("
                     "kIisMarkdownFailedStatus);"));
  EXPECT_NE(GoogleString::npos, log.find("fields->SubStatus=0;"));
  // Nowhere else is a log record touched.
  EXPECT_EQ(1, CountOf(cc, "SetLogData("));
  EXPECT_EQ(1, CountOf(cc, "SetStatus(kIisMarkdownFailedStatus,"));

  // It never completes the request or writes through IIS's own write path.
  for (const char* name : {"IndicateCompletion", "WriteEntityChunk", "Flush(",
                           "thread_local", "Lock", "mutex"}) {
    EXPECT_EQ(GoogleString::npos, finalize.find(name)) << name;
  }
}

TEST_F(IisFinalViewPinTest, TheMainRegistrationKeepsTheAnswerForTheFinalView) {
  const GoogleString cc = ReadStrippedSource("iis_http_module.cpp");
  const GoogleString serve =
      FunctionBody(cc, "staticboolServeIisMarkdownAnswer(");
  ASSERT_FALSE(serve.empty())
      << "ServeIisMarkdownAnswer was not found; this pin needs updating";
  // This pin asked for the final view to have been seen running on the
  // site before.  The rule is stricter now: the final-view entry must have
  // marked this very request, because a placeholder that nothing replaces
  // would go out as an empty success.
  const size_t seen_at = serve.find("!IisFinalViewMarkedRequest(http_context)");
  ASSERT_NE(GoogleString::npos, seen_at);
  EXPECT_EQ(1, CountOf(cc, "IisFinalViewMarkedRequest(http_context)"));
  const GoogleString marked =
      FunctionBody(cc, "staticboolIisFinalViewMarkedRequest(");
  ASSERT_FALSE(marked.empty());
  // The mark is read from the root request and compared with that
  // request's own number; a request whose number cannot be read has none.
  EXPECT_NE(GoogleString::npos,
            marked.find("root->GetServerVariable(kIisFinalViewMarkVariable,"
                        "&mark,&mark_length)"));
  EXPECT_NE(GoogleString::npos,
            marked.find("IisFinalViewMarked(mark,mark_length,raw->RequestId)"));
  EXPECT_NE(GoogleString::npos, marked.find("if(raw==nullptr){returnfalse;}"));
  // Only the final-view registration sets the variable.
  EXPECT_EQ(GoogleString::npos, cc.find("SetServerVariable(kIisFinalViewMark"));
  for (const char* file : {"dll_main.cc", "iis_request_context.cpp",
                           "iis_server_context.cpp",
                           "iis_module_base_fetch.cpp"}) {
    EXPECT_EQ(GoogleString::npos,
              ReadStrippedSource(file).find("kIisFinalViewMarkVariable"))
        << file;
  }
  const size_t missing_at =
      serve.find("server_context->daemon_html_final_view_missing()");
  const size_t serve_at = serve.find("engine->Serve(");
  ASSERT_NE(GoogleString::npos, missing_at);
  ASSERT_NE(GoogleString::npos, serve_at);
  EXPECT_LT(seen_at, serve_at)
      << "a Markdown answer can be made for a request the final view did "
         "not mark";
  EXPECT_LT(missing_at, serve_at)
      << "a Markdown answer can be made where the final view was missing";
  // An answer no final-view send took is noted when the request ends.
  const GoogleString inner = ReadStrippedSource("iis_request_context.cpp");
  const size_t kept_at = inner.find("if(markdown_answer_!=nullptr){");
  ASSERT_NE(GoogleString::npos, kept_at);
  EXPECT_NE(GoogleString::npos,
            FunctionBody(inner.substr(kept_at), "if(markdown_answer_!=nullptr){")
                .find("server_context_->NoteDaemonHtmlMarkdownNotFinalized("));

  const GoogleString emit = FunctionBody(
      cc, "boolClearAndEmitAllowlisted(constDaemonHtmlServeResult&result,"
          "boolhead)override{");
  ASSERT_FALSE(emit.empty());
  // This pin asked for the pending error status.  The placeholder now has
  // the answer's own status (IIS records the status it sees here), set once
  // and from the one function that never gives an error.
  EXPECT_NE(GoogleString::npos,
            emit.find("constintplaceholder=IisMarkdownPlaceholderStatus("
                      "*answer);if(placeholder==0)returnfalse;"));
  EXPECT_EQ(1, CountOf(emit, "SetStatus("));
  EXPECT_NE(GoogleString::npos,
            emit.find("SetStatus(static_cast<USHORT>(placeholder),"));
  EXPECT_NE(GoogleString::npos, emit.find("DisarmResponseCaches(response)"));
  EXPECT_NE(GoogleString::npos, emit.find("inner_->set_markdown_answer("));
  // This pin forbade every header here.  The placeholder's own two lines
  // are set now (no-store, Vary: Accept), from the list the unit test
  // checks, and nothing of the answer: none of its lines, no body.
  EXPECT_EQ(1, CountOf(emit, "SetHeader("));
  const size_t lines_at =
      emit.find("for(constauto&line:IisMarkdownPlaceholderLines()){");
  ASSERT_NE(GoogleString::npos, lines_at);
  EXPECT_LT(lines_at, emit.find("SetHeader("));
  EXPECT_NE(GoogleString::npos,
            emit.find("SetHeader(line.first.c_str(),line.second.c_str(),"));
  // A placeholder that could not be made whole is not left, and no answer
  // is kept for it.
  const size_t placed_at = emit.find("if(!placed){response->Clear();returnfalse;}");
  ASSERT_NE(GoogleString::npos, placed_at);
  EXPECT_LT(emit.find("SetHeader("), placed_at);
  EXPECT_LT(placed_at, emit.find("inner_->set_markdown_answer("));
  for (const char* name : {"WriteResponseMessage", "WriteEntityChunk",
                           "Flush(", "pEntityChunks"}) {
    EXPECT_EQ(GoogleString::npos, emit.find(name))
        << "the main registration sends part of the answer itself: " << name;
  }
}

TEST_F(IisFinalViewPinTest, TheFinalViewMarksTheRequestWhenItBegins) {
  const GoogleString cc = ReadStrippedSource("iis_final_view_module.cpp");
  const GoogleString begin =
      FunctionBody(cc, "IisFinalViewModule::OnBeginRequest(");
  ASSERT_FALSE(begin.empty())
      << "IisFinalViewModule::OnBeginRequest was not found; this pin needs "
         "updating";
  // The mark is this request's own number, set on the root request.
  EXPECT_NE(GoogleString::npos,
            begin.find("root->SetServerVariable(kIisFinalViewMarkVariable,"
                       "IisFinalViewMark(raw->RequestId).c_str());"));
  EXPECT_EQ(1, CountOf(cc, "SetServerVariable("));
  // It does nothing else: it reads no header or variable, touches no
  // response and no module context, and always continues.
  for (const char* name :
       {"GetServerVariable", "GetHeader(", "GetResponse", "GetModuleContext",
        "SetModuleContext", "GetRequestContext", "SetStatus", "Lock",
        "mutex"}) {
    EXPECT_EQ(GoogleString::npos, begin.find(name))
        << "the final-view begin-request names " << name;
  }
  EXPECT_EQ(CountOf(begin, "return"),
            CountOf(begin, "returnRQ_NOTIFICATION_CONTINUE;"));
}

TEST_F(IisFinalViewPinTest, ARequestWithoutItsPristineTargetNeverAgrees) {
  const GoogleString cc = ReadStrippedSource("iis_http_module.cpp");
  const GoogleString facts = FunctionBody(cc, "staticvoidBuildIisDaemonHtmlFacts(");
  ASSERT_FALSE(facts.empty());
  EXPECT_NE(GoogleString::npos, facts.find("facts->url_agreed=pristine_read&&"));
  const GoogleString dll = ReadStrippedSource("dll_main.cc");
  EXPECT_NE(GoogleString::npos,
            dll.find("IisWidenRawTarget(raw->pRawUrl,raw->RawUrlLength)"));
}

TEST_F(IisFinalViewPinTest, TheEngineReadsThePurgeFileAsItIsNow) {
  // A worker process polls the purge file only at the purge poll interval:
  // the engine's purge source is the IIS one, which also reads the file as
  // it is on disk now (another process's purge).
  const GoogleString cc = ReadStrippedSource("iis_server_context.cpp");
  const size_t iis_at = cc.find("daemon_html_purge_source_.reset(newIisDaemonHtmlPurgeSource(");
  const size_t deps_at = cc.find("deps.purge_source=daemon_html_purge_source_.get();");
  ASSERT_NE(GoogleString::npos, iis_at);
  ASSERT_NE(GoogleString::npos, deps_at);
  EXPECT_LT(iis_at, deps_at);
}

TEST_F(IisFinalViewPinTest, TheBodyIsRecordedOnlyBeforeTheResponseIsCleared) {
  const GoogleString cc = ReadStrippedSource("iis_http_module.cpp");
  const GoogleString send = FunctionBody(cc, "IisHttpModule::OnSendResponse(");
  ASSERT_FALSE(send.empty());
  const size_t clear_at = send.find("pHttpResponse->Clear();");
  ASSERT_NE(GoogleString::npos, clear_at);
  EXPECT_EQ(1, CountOf(send, "pHttpResponse->Clear();"));
  // Both feeds (as read, and after the inflater) sit where the rewriter is
  // fed, before the clear.
  EXPECT_EQ(2, CountOf(cc, "daemon_html_capture()->AddBody("));
  EXPECT_EQ(2, CountOf(send, "daemon_html_capture()->AddBody("));
  for (size_t at = send.find("daemon_html_capture()->AddBody(");
       at != GoogleString::npos;
       at = send.find("daemon_html_capture()->AddBody(", at + 1)) {
    EXPECT_LT(at, clear_at);
  }
  // The capture starts only once the rewriter has the response.  The one
  // other call, ahead of it, is for a response in a coding the module cannot
  // read, which is only counted.
  const size_t unreadable_at = send.find("if(inflater==nullptr)");
  const size_t counted_at = send.find("StartDaemonHtmlCapture(pHttpContext,");
  const size_t start_at = send.rfind("StartDaemonHtmlCapture(pHttpContext,");
  ASSERT_NE(GoogleString::npos, unreadable_at);
  ASSERT_NE(GoogleString::npos, start_at);
  EXPECT_LT(unreadable_at, counted_at);
  EXPECT_LT(counted_at, send.find("DropUnstartedBaseFetch(", unreadable_at));
  EXPECT_LT(send.find("innerContext->set_proxy_fetch(f);"), start_at);
  EXPECT_EQ(3, CountOf(cc, "StartDaemonHtmlCapture("));

  // Nothing else feeds it: not the base fetch that writes the rewritten
  // output, not the final-view registration.
  for (const char* file :
       {"iis_module_base_fetch.cpp", "iis_final_view_module.cpp",
        "iis_request_context.cpp"}) {
    EXPECT_EQ(GoogleString::npos, ReadStrippedSource(file).find("AddBody("))
        << file << " feeds the capture's body";
  }

  // The module view is taken once, at the end of the module's own header
  // edits.
  const GoogleString fetch = ReadStrippedSource("iis_module_base_fetch.cpp");
  const GoogleString collect =
      FunctionBody(fetch, "intIisModuleBaseFetch::CollectHeaders()");
  ASSERT_FALSE(collect.empty());
  EXPECT_EQ(1, CountOf(fetch, "NoteDaemonHtmlModuleView("));
  EXPECT_EQ(1, CountOf(collect, "ctx_->NoteDaemonHtmlModuleView(r);"));
}

}  // namespace
}  // namespace net_instaweb

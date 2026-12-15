// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The notifications the IIS port's in-place serve sends the optimizer
// worker, pinned where they are wired.
//
// Two serve outcomes ask the worker for something.  An age-expired variant
// falls through to the origin, and the request is recorded again; that
// record's own notification would be skipped by the worker as already
// processed, so the fall-through first sends the origin-refreshed sentinel,
// which makes the worker drop the URL's stale variants and rebuild them.  A
// fallback hit is served, records nothing, and asks the worker once for the
// variant the client's capabilities name.  A stored original served for a
// URL whose optimized copy has gone missing, or that has no variant at all,
// is also served and records nothing, so it asks the worker once to write
// the copy again, held to about once per URL per window by the process's
// heal limiter.  What each notification carries
// (the sentinel mask, the request's URL, the counters it moves, when it is
// suppressed) is decided by the shared helpers and tested in
// daemon_serve_arm_test.cc.  What is pinned here is the WIRING inside
// ServeFromIisDaemonSubstrate, which sits behind the IIS runtime headers:
// each helper is called on its own outcome only, with the request the reader
// decided on and the request's own configuration, the sentinel goes out
// before the request is recorded again, and the outcomes that must not
// notify do not.  The Apache port's daemon_seam_test.cc pins its own serve
// seam the same way.
//
// A source pin catches a deleted, moved or duplicated call site, which is
// the realistic regression; it does not catch a call that runs and does
// nothing.  The needles are matched on the source with all whitespace
// removed, so reformatting does not break them; comments are not stripped.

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

const char kRefreshNotify[] = "DaemonServeOriginRefreshedNotify(";
const char kFallbackRenotify[] = "DaemonServeFallbackRenotify(";
const char kLostCopyNotify[] = "DaemonServeLostCopyNotify(";

GoogleString ReadStrippedSource(const GoogleString& file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = RunfilePath(StrCat("pagespeed/iis/", file_name));
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

class IisDaemonServeNotifyPinTest : public testing::Test {
 protected:
  void SetUp() override {
    source_ = ReadStrippedSource("iis_http_module.cpp");
    const size_t fn = source_.find("staticboolServeFromIisDaemonSubstrate(");
    ASSERT_NE(GoogleString::npos, fn)
        << "the daemon serve seam has been renamed; this pin needs updating";
    const size_t end = source_.find("staticvoidFreeUnstoredRequestState(", fn);
    ASSERT_NE(GoogleString::npos, end)
        << "the function after the daemon serve seam moved; this pin needs "
           "updating";
    body_ = source_.substr(fn, end - fn);

    // The fall-through branch: from its test to its return to the plain
    // path, which is the branch's only return.
    fallthrough_ =
        body_.find("if(decision.verdict==DaemonServeVerdict::kFallThrough){");
    ASSERT_NE(GoogleString::npos, fallthrough_)
        << "the serve seam no longer has a fall-through branch";
    fallthrough_end_ = body_.find("returnfalse;}", fallthrough_);
    ASSERT_NE(GoogleString::npos, fallthrough_end_);
    branch_ = body_.substr(fallthrough_, fallthrough_end_ - fallthrough_);

    // The served path's counters: everything before them has not served.
    served_ = body_.find("RecordDaemonServeCounters(stats,decision,sent);");
    ASSERT_NE(GoogleString::npos, served_)
        << "the served path no longer records its counters; this pin needs "
           "updating";
    ASSERT_LT(fallthrough_end_, served_);
  }

  GoogleString source_;
  GoogleString body_;
  GoogleString branch_;
  size_t fallthrough_ = GoogleString::npos;
  size_t fallthrough_end_ = GoogleString::npos;
  size_t served_ = GoogleString::npos;
};

TEST_F(IisDaemonServeNotifyPinTest,
       TheNotificationsNameTheRequestTheReaderSaw) {
  // The URL a notification names is the serve request's: the one built from
  // the request's own URL and handed to the reader.  A second request built
  // for the notification could name another URL than the decision was taken
  // for.
  const size_t built = body_.find(
      "BuildDaemonServeRequest(http_context,*request_context->gurl(),site,&"
      "serve_request);");
  ASSERT_NE(GoogleString::npos, built)
      << "the serve request is no longer built from the request's URL";
  const size_t decided = body_.find("reader->Serve(serve_request,");
  ASSERT_NE(GoogleString::npos, decided);
  EXPECT_LT(built, decided);
  EXPECT_LT(decided, fallthrough_);
  EXPECT_EQ(1, CountSubstring(body_, "DaemonServeRequestserve_request;"))
      << "more than one serve request in the seam";
}

TEST_F(IisDaemonServeNotifyPinTest, AnAgeExpiredFallThroughSendsTheSentinel) {
  const size_t gate =
      branch_.find("if(decision.stale_variant_expired_by_age){");
  ASSERT_NE(GoogleString::npos, gate)
      << "the sentinel is no longer conditioned on the expiry marker; an "
         "age-expired variant would be declined on every request while the "
         "worker skips the re-record's notification";
  const size_t context = branch_.find(
      "OptionContext::Compute(*options,&option_context,&option_signature)=="
      "OptionContextStatus::kOk",
      gate);
  ASSERT_NE(GoogleString::npos, context)
      << "the sentinel would go out without naming the request's "
         "configuration";
  const size_t notify = branch_.find(
      "DaemonServeOriginRefreshedNotify(*adapter->abi(),adapter->socket_path("
      "),serve_request,decision,option_context,option_signature,stats->ipro_"
      "daemon_refresh_notified(),stats->ipro_daemon_refresh_notify_failed());",
      context);
  ASSERT_NE(GoogleString::npos, notify)
      << "an age-expired variant fall-through no longer sends the "
         "origin-refreshed sentinel for the decided request, under its own "
         "configuration and counted on the refresh counters";
  EXPECT_LT(gate, context);
  EXPECT_LT(context, notify);
}

TEST_F(IisDaemonServeNotifyPinTest, TheSentinelIsSentOnTheFallThroughOnly) {
  // Not when the worker process has no handle on the volume, not on the
  // served path, not when the body cannot be copied: the sentinel drops the
  // URL's stored variants, so it is sent for the one decline it heals.
  EXPECT_EQ(1, CountSubstring(body_, kRefreshNotify));
  EXPECT_EQ(1, CountSubstring(branch_, kRefreshNotify));
  EXPECT_EQ(1, CountSubstring(source_, kRefreshNotify))
      << "the origin-refreshed sentinel has more than one call site; a "
         "second one would send it again per fall-through";
  for (const char* name : {"iis_daemon_serve.cc", "iis_daemon_record.cc",
                           "iis_daemon_html_serve.cc"}) {
    EXPECT_EQ(GoogleString::npos, ReadStrippedSource(name).find(kRefreshNotify))
        << name << " sends the origin-refreshed sentinel";
  }
}

TEST_F(IisDaemonServeNotifyPinTest, TheSentinelGoesOutBeforeTheReRecord) {
  // The fall-through returns to the handler, which only then builds the
  // recorder for the origin response; a served request finishes before any
  // recorder exists.  So the sentinel precedes the record it heals, and a
  // served request is never recorded.
  const size_t notify = body_.find(kRefreshNotify);
  ASSERT_NE(GoogleString::npos, notify);
  EXPECT_LT(notify, fallthrough_end_)
      << "the fall-through returns to the handler before the sentinel";
  const size_t serve = source_.find(
      "ServeFromIisDaemonSubstrate(pHttpContext,innerContext,"
      "options)){");
  ASSERT_NE(GoogleString::npos, serve)
      << "the handler no longer tries to serve from the daemon's cache";
  const size_t finish =
      source_.find("returnRQ_NOTIFICATION_FINISH_REQUEST;", serve);
  const size_t record = source_.find("MakeDaemonIproRecorderIfReady(", serve);
  ASSERT_NE(GoogleString::npos, finish);
  ASSERT_NE(GoogleString::npos, record);
  EXPECT_LT(finish, record)
      << "a request the daemon served goes on to be recorded";
  EXPECT_EQ(1, CountSubstring(source_,
                              "ServeFromIisDaemonSubstrate("
                              "pHttpContext,"))
      << "the serve seam has more than one caller";
  EXPECT_EQ(1, CountSubstring(source_, "MakeDaemonIproRecorderIfReady("))
      << "the daemon recorder is built in more than one place";
  // The record request is built after the serve seam declined.
  const size_t record_request =
      source_.find("BuildDaemonRecordRequest(", serve);
  ASSERT_NE(GoogleString::npos, record_request);
  EXPECT_LT(finish, record_request);
}

TEST_F(IisDaemonServeNotifyPinTest, AFallbackHitIsAskedForOnceAfterTheServe) {
  const size_t gate = body_.find("if(decision.fallback_hit){", served_);
  ASSERT_NE(GoogleString::npos, gate)
      << "the re-notify is no longer conditioned on the fallback detection, "
         "or no longer follows the serve";
  const size_t renotify = body_.find(
      "DaemonServeFallbackRenotify(*adapter->abi(),adapter->socket_path(),"
      "serve_request,decision,option_context,option_signature,stats->ipro_"
      "daemon_fallback_notified(),stats->ipro_daemon_fallback_notify_failed("
      "));",
      gate);
  ASSERT_NE(GoogleString::npos, renotify)
      << "a fallback hit no longer asks the worker for the client's variant, "
         "for the decided request and counted on the fallback counters";
  const size_t context = body_.find("OptionContext::Compute(", gate);
  ASSERT_NE(GoogleString::npos, context);
  EXPECT_LT(context, renotify)
      << "the re-notify would go out without naming the request's "
         "configuration";
  EXPECT_EQ(1, CountSubstring(body_, kFallbackRenotify));
  EXPECT_EQ(1, CountSubstring(source_, kFallbackRenotify))
      << "the fallback re-notify has more than one call site";
  EXPECT_EQ(GoogleString::npos, branch_.find(kFallbackRenotify))
      << "a fall-through sends the fallback re-notify";
}

TEST_F(IisDaemonServeNotifyPinTest, TheDeclinesBeforeTheServeNotifyNothing) {
  // The missing-volume decline (before the fall-through branch) and the
  // request-memory decline (between the branch and the served path) send
  // nothing: the request goes to the origin and is recorded, and the
  // record's own notification is the right ask.
  const GoogleString before = body_.substr(0, fallthrough_);
  const GoogleString between =
      body_.substr(fallthrough_end_, served_ - fallthrough_end_);
  for (const GoogleString* part : {&before, &between}) {
    EXPECT_EQ(GoogleString::npos, part->find(kRefreshNotify)) << *part;
    EXPECT_EQ(GoogleString::npos, part->find(kFallbackRenotify)) << *part;
    EXPECT_EQ(GoogleString::npos, part->find(kLostCopyNotify)) << *part;
    EXPECT_EQ(GoogleString::npos, part->find("NotifyWorker(")) << *part;
  }
  // One configuration computed per notification, and only for them.
  EXPECT_EQ(3, CountSubstring(body_, "OptionContext::Compute("))
      << "the refresh, fallback and lost-copy notifications each name the "
         "request's configuration exactly once";
}

TEST_F(IisDaemonServeNotifyPinTest, TheReaderLooksForALostCopyUnderALimiter) {
  // Without a limiter the arm never flags a lost copy or an original-only
  // entry, and the ask below would never fire.  The limiter is the process's
  // own, shared with the HTML engine, set before the reader decides.
  const GoogleString set_limiter =
      "reader->set_heal_notify_limiter(ProcessDaemonHealNotifyLimiter());";
  const size_t limiter = body_.find(set_limiter);
  ASSERT_NE(GoogleString::npos, limiter)
      << "the serve reader has no heal limiter; a lost optimized copy is "
         "served as the original until it expires, and never asked for";
  const size_t decided = body_.find("reader->Serve(serve_request,");
  ASSERT_NE(GoogleString::npos, decided);
  EXPECT_LT(limiter, decided);
  EXPECT_EQ(1, CountSubstring(body_, set_limiter));
}

TEST_F(IisDaemonServeNotifyPinTest, ALostCopyIsAskedForOnceAfterTheServe) {
  const size_t gate = body_.find(
      "if(decision.lost_optimized_copy||decision.renotify_original_only){",
      served_);
  ASSERT_NE(GoogleString::npos, gate)
      << "the lost-copy ask is no longer conditioned on the arm's detection "
         "(a lost optimized copy or an original-only entry), or no longer "
         "follows the serve";
  const size_t context = body_.find(
      "OptionContext::Compute(*options,&option_context,&option_signature)=="
      "OptionContextStatus::kOk",
      gate);
  ASSERT_NE(GoogleString::npos, context)
      << "the lost-copy ask would go out without naming the request's "
         "configuration";
  const size_t notify = body_.find(
      "DaemonServeLostCopyNotify(*adapter->abi(),adapter->socket_path(),"
      "serve_request,decision,option_context,option_signature,stats->ipro_"
      "daemon_heal_notified(),stats->ipro_daemon_heal_notify_failed());",
      context);
  ASSERT_NE(GoogleString::npos, notify)
      << "a lost optimized copy is no longer asked for, for the decided "
         "request and counted on the heal counters";
  EXPECT_LT(gate, context);
  EXPECT_LT(context, notify);
  EXPECT_EQ(1, CountSubstring(body_, kLostCopyNotify));
  EXPECT_EQ(1, CountSubstring(source_, kLostCopyNotify))
      << "the lost-copy ask has more than one call site";
  EXPECT_EQ(GoogleString::npos, branch_.find(kLostCopyNotify))
      << "a fall-through sends the lost-copy ask";
  for (const char* name : {"iis_daemon_serve.cc", "iis_daemon_record.cc",
                           "iis_daemon_html_serve.cc"}) {
    EXPECT_EQ(GoogleString::npos,
              ReadStrippedSource(name).find(kLostCopyNotify))
        << name << " sends the lost-copy ask";
  }
}

}  // namespace
}  // namespace net_instaweb

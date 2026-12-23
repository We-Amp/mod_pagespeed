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

// Where the daemon adapter meets Apache.
//
// The adapter's own behaviour is unit-tested next to the adapter; what cannot
// be reached from there is the WIRING -- that post-config actually runs the
// startup check and actually refuses the start, and that the in-place handler
// actually asks the gate instead of building a recorder itself. Both are two
// lines in files that need a live httpd to execute, so both are pinned by
// reading the source, the same idiom the post-config thread-count call-site
// test already uses.
//
// A source pin is weaker than an execution pin and is written knowing that:
// it catches the deletion or bypass of a call site, which is the realistic
// regression, and it does not catch a call site that runs and does nothing.
// The behavioural half is covered where the behaviour lives.

#include <algorithm>
#include <cctype>
#include <map>
#include <regex>
#include <set>
#include <string>

#include "pagespeed/apache/apache_config.h"
#include "pagespeed/apache/apache_directive_table.h"
#include "pagespeed/apache/instaweb_handler.h"
#include "pagespeed/apache/streaming_pagespeed_resource_fetch.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

namespace {

GoogleString ReadSource(const GoogleString& relative_path) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = StrCat(GTestSrcDir(), "/", relative_path);
  EXPECT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  return source;
}

class DaemonSeamTest : public testing::Test {};

TEST_F(DaemonSeamTest, PostConfigRunsTheStartupCheckAndCanRefuseTheStart) {
  const GoogleString source = ReadSource("pagespeed/apache/mod_instaweb.cc");

  const size_t post_config = source.find("int pagespeed_post_config(");
  ASSERT_NE(GoogleString::npos, post_config)
      << "the post-config hook has been renamed; this pin needs updating";

  const size_t call = source.find("RunDaemonStartupCheck(", post_config);
  ASSERT_NE(GoogleString::npos, call)
      << "post-config no longer resolves daemon health, so the serving path "
         "would have to probe per request";

  // The refusal has to be wired to the hook's failure return, or a sizing
  // divergence is detected and then ignored.
  const GoogleString tail = source.substr(call, 200);
  EXPECT_NE(GoogleString::npos, tail.find("HTTP_INTERNAL_SERVER_ERROR"))
      << "the startup check's verdict is not connected to the start";
}

TEST_F(DaemonSeamTest, TheOptionsTestHandlerChecksForAQueryBeforeReadingIt) {
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");

  const size_t handler = source.find(
      "strcmp(request->handler, kGenerateResponseWithOptionsHandler)");
  ASSERT_NE(GoogleString::npos, handler)
      << "the options test handler has been renamed; this pin needs updating";
  const size_t first_read =
      source.find("strstr(request->parsed_uri.query", handler);
  ASSERT_NE(GoogleString::npos, first_read);
  // A request without a query string has a null query pointer.
  const size_t guard = source.find("parsed_uri.query != nullptr", handler);
  ASSERT_NE(GoogleString::npos, guard)
      << "the query is read without checking that the request has one";
  EXPECT_LT(guard, first_read);
}

TEST_F(DaemonSeamTest, TheInPlaceHandlerAsksTheGate) {
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");

  const size_t handler = source.find("InstawebHandler::HandleAsInPlace()");
  ASSERT_NE(GoogleString::npos, handler)
      << "the in-place seam has been renamed; this pin needs updating";

  EXPECT_NE(GoogleString::npos, source.find("IproDispositionFor(", handler))
      << "the in-place seam no longer consults the substrate disposition";
  EXPECT_NE(GoogleString::npos,
            source.find("MakeIproRecorderIfClassic(", handler))
      << "the in-place seam no longer builds its recorder through the gate";
  EXPECT_NE(GoogleString::npos,
            source.find("MakeDaemonIproRecorderIfReady(", handler))
      << "the in-place seam no longer records into the daemon's cache on the "
         "daemon substrate, so nothing would ever be optimized there";
  EXPECT_NE(GoogleString::npos,
            source.find("ServeFromDaemonSubstrate()", handler))
      << "the in-place seam no longer tries to SERVE from the daemon's cache, "
         "so the substrate would record for ever and hand nothing back";
}

TEST_F(DaemonSeamTest, TheInPlaceFilterWalksTheBodyThroughTheTestedWalk) {
  // The walk that stops reading buckets once the recorder no longer wants
  // the body is unit-tested against real APR buckets; this pins that the
  // recording filter is the one that uses it, rather than a loop of its own.
  const GoogleString source = ReadSource("pagespeed/apache/mod_instaweb.cc");
  const size_t filter = source.find("apr_status_t instaweb_in_place_filter(");
  ASSERT_NE(GoogleString::npos, filter)
      << "the in-place recording filter has been renamed; this pin needs "
         "updating";
  const size_t end = source.find("\n}\n", filter);
  ASSERT_NE(GoogleString::npos, end);
  const GoogleString body = source.substr(filter, end - filter);
  EXPECT_NE(GoogleString::npos, body.find("FeedBrigadeToInPlaceRecorder("))
      << "the recording filter no longer feeds the body through the walk";
  EXPECT_EQ(GoogleString::npos, body.find("apr_bucket_read("))
      << "the recording filter reads buckets itself again";
}

TEST_F(DaemonSeamTest, ASubrequestTakesNoInPlacePath) {
  // An httpd subrequest, such as a mod_include include, reaches this seam
  // with the INCLUDING page's URL (MakeRequestUrl chases request->main), so
  // every in-place path would run a second time under that URL: the serves
  // would answer the included resource from the page's entry, and a miss
  // would attach the recorder to the subrequest, whose pool Apache destroys
  // while the protocol filter chain it shares with the main request still
  // points at the recorder's filter, freeing it twice over.  The HTML output
  // filter already declines subrequests; the in-place seam needs the same
  // rule.  The decision needs a live httpd to execute, so the wiring is
  // pinned in the source, this file's idiom: the guard exists, and it stands
  // before each of the four in-place paths, so a subrequest neither serves
  // nor records on either substrate.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t handler = source.find("bool InstawebHandler::HandleAsInPlace()");
  ASSERT_NE(GoogleString::npos, handler)
      << "the in-place seam has been renamed; this pin needs updating";

  const size_t guard = source.find("request_->main != nullptr", handler);
  ASSERT_NE(GoogleString::npos, guard)
      << "the in-place seam no longer skips httpd subrequests, so a "
         "server-side include runs in-place optimization under the "
         "including page's URL";

  // The daemon arm: no serve attempt, no recorder attached.
  const size_t daemon_serve =
      source.find("ServeFromDaemonSubstrate()", handler);
  ASSERT_NE(GoogleString::npos, daemon_serve);
  const size_t daemon_record =
      source.find("MakeDaemonIproRecorderIfReady(", handler);
  ASSERT_NE(GoogleString::npos, daemon_record);
  EXPECT_LT(guard, daemon_serve)
      << "the subrequest guard runs after the daemon serve attempt";
  EXPECT_LT(guard, daemon_record)
      << "the subrequest guard runs after a daemon recorder is attached";

  // The classic arm: no serve attempt, no recorder attached.
  const size_t classic_serve = source.find("FetchInPlaceResource(", handler);
  ASSERT_NE(GoogleString::npos, classic_serve);
  const size_t classic_record =
      source.find("MakeIproRecorderIfClassic(", handler);
  ASSERT_NE(GoogleString::npos, classic_record);
  EXPECT_LT(guard, classic_serve)
      << "the subrequest guard runs after the classic serve attempt";
  EXPECT_LT(guard, classic_record)
      << "the subrequest guard runs after a classic recorder is attached";
}

TEST_F(DaemonSeamTest, BothArmsReadOneClientsHeadersThroughOneReader) {
  // The mask a request SELECTS with has to be the mask a recording of that
  // same request would NOTIFY at.  Two independent readings of one client's
  // headers would let the arms disagree about what the client can decode, and
  // the disagreement would be invisible -- each arm would look correct on its
  // own, and no behavioural assertion could reach it.  So the sharing is the
  // pin: exactly one function reads those four headers, and both builders
  // call it.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  EXPECT_NE(GoogleString::npos, source.find("void InstawebHandler::"
                                            "CapabilityHeaders("))
      << "the shared capability-header reader has been renamed or removed";

  const size_t record =
      source.find("InstawebHandler::BuildDaemonRecordRequest");
  const size_t serve = source.find("InstawebHandler::BuildDaemonServeRequest");
  ASSERT_NE(GoogleString::npos, record);
  ASSERT_NE(GoogleString::npos, serve);
  EXPECT_NE(GoogleString::npos, source.find("CapabilityHeaders(", record))
      << "the record side no longer reads the capability headers through the "
         "shared reader";
  EXPECT_NE(GoogleString::npos, source.find("CapabilityHeaders(", serve))
      << "the serve side no longer reads the capability headers through the "
         "shared reader";

  // And neither builder may go back to reading them itself.  Scoped to the
  // two builders rather than the file, because CapabilityHeaders itself is
  // where those accessors legitimately live.
  const size_t after_serve = source.find("\n}", serve);
  ASSERT_NE(GoogleString::npos, after_serve);
  const GoogleString builders = source.substr(record, after_serve - record);
  EXPECT_EQ(GoogleString::npos,
            builders.find("RequestHeader(HttpAttributes::kAcceptEncoding)"))
      << "a builder reads a capability header directly again; the two arms "
         "can now disagree about one client's capabilities";

  // The density hint is one of those headers: the reader takes it, and both
  // builders hand it on.  Drop any link and the response's Vary names a
  // header the selection no longer reads.
  const size_t reader = source.find("void InstawebHandler::CapabilityHeaders(");
  ASSERT_NE(GoogleString::npos, reader);
  const size_t reader_end = source.find("\n}", reader);
  ASSERT_NE(GoogleString::npos, reader_end);
  EXPECT_NE(GoogleString::npos,
            source.substr(reader, reader_end - reader)
                .find("*sec_ch_dpr = RequestHeader(\"Sec-CH-DPR\");"))
      << "the shared reader no longer reads Sec-CH-DPR";
  EXPECT_NE(GoogleString::npos,
            builders.find("sec_ch_dpr.CopyToString(&request->sec_ch_dpr);"))
      << "the record request no longer carries Sec-CH-DPR";
  // Scoped to the serve builder and spelled as its own call, whitespace
  // stripped: the record builder's copy also ends in "&request->sec_ch_dpr);".
  GoogleString serve_body = source.substr(serve, after_serve - serve);
  serve_body.erase(std::remove_if(serve_body.begin(), serve_body.end(),
                                  [](char c) { return isspace(c) != 0; }),
                   serve_body.end());
  EXPECT_NE(GoogleString::npos,
            serve_body.find("&request->accept_encoding,&request->sec_ch_dpr);"))
      << "the serve request no longer carries Sec-CH-DPR";
}

TEST_F(DaemonSeamTest, BothArmsKeyTheHostWithItsPort) {
  // The peer composes the shared cache's key from the scheme, the host
  // value and the path, and it keeps any port other than 80 or 443 in the
  // host half.  Two sites that share a host name and differ only in port
  // are different sites, so the host half both arms hand on must carry the
  // port -- HostAndPort, which keeps a non-default port and drops only the
  // scheme-default one, never the portless spelling, which erases the port
  // and lets each site serve the other's resources out of the shared cache
  // (http://example.com/ versus http://example.com:8080/).  The VALUE is
  // pinned where it can execute, in GoogleUrlTest.TestHostAndPort; what is
  // pinned here is that both builders build it with the port-keeping
  // spelling.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");

  const size_t record =
      source.find("InstawebHandler::BuildDaemonRecordRequest");
  const size_t serve = source.find("InstawebHandler::BuildDaemonServeRequest");
  ASSERT_NE(GoogleString::npos, record)
      << "the record builder has been renamed; this pin needs updating";
  ASSERT_NE(GoogleString::npos, serve)
      << "the serve builder has been renamed; this pin needs updating";
  const size_t record_end = source.find("\n}", record);
  const size_t serve_end = source.find("\n}", serve);
  ASSERT_NE(GoogleString::npos, record_end)
      << "the record builder's block does not close";
  ASSERT_NE(GoogleString::npos, serve_end)
      << "the serve builder's block does not close";

  EXPECT_NE(GoogleString::npos,
            source.substr(record, record_end - record)
                .find("stripped_gurl_.HostAndPort().CopyToString("
                      "&request->hostname);"))
      << "the record key's host half no longer carries the port";
  EXPECT_NE(GoogleString::npos,
            source.substr(serve, serve_end - serve)
                .find("stripped_gurl_.HostAndPort().CopyToString("
                      "&daemon_serve_host_);"))
      << "the serve key's host half no longer carries the port";

  // Neither builder may go back to the portless spelling.  Scoped to the
  // two builders rather than the file, because the portless reader is the
  // right one for the serve-stats host attribution and other non-key reads.
  const GoogleString builders = source.substr(record, serve_end - record);
  EXPECT_EQ(GoogleString::npos, builders.find(".Host().CopyToString("))
      << "a builder erases the port from the key's host half again; two "
         "sites on one host name but different ports would share every "
         "cache entry";
}

TEST_F(DaemonSeamTest, TheDaemonSubstrateServesBeforeItRecords) {
  // Order, not merely presence. A request the shared cache can answer has
  // nothing to record, and recording it anyway re-stores an original the
  // daemon already holds -- once per request, per process, for every hot URL
  // on the server. The two calls are one argument apart in the source and no
  // unit test can reach the ordering, so it is pinned here.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t branch =
      source.find("if (disposition == IproDisposition::kDaemonSubstrate)");
  ASSERT_NE(GoogleString::npos, branch);
  const size_t serve = source.find("ServeFromDaemonSubstrate()", branch);
  const size_t record = source.find("MakeDaemonIproRecorderIfReady(", branch);
  ASSERT_NE(GoogleString::npos, serve);
  ASSERT_NE(GoogleString::npos, record);
  EXPECT_LT(serve, record)
      << "the daemon substrate records before it tries to serve";
}

TEST_F(DaemonSeamTest, AFallbackHitIsAnsweredWithOneWorkerRenotify) {
  // A fallback hit is SERVED, and a serve records nothing -- so without a
  // re-notify nothing would ever ask the worker for the variant the client's
  // mask names, and the family would never converge on the viewport, density
  // or Save-Data axes.  The behavioural half -- exactly one NotifyWorker,
  // carrying the raw client mask, suppressed by the durable original's
  // kPsFlagOriginVariesAccept bit and by an unnameable option context -- is
  // covered where the behaviour lives (daemon_serve_arm_test.cc).  What is
  // pinned here is the WIRING: the seam consults the arm's detection, calls
  // the arm's helper after the successful serve, names the request's
  // configuration, and counts the send.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find(
      "bool InstawebHandler::"
      "ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve)
      << "the daemon serve seam has been renamed; this pin needs updating";
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);

  const size_t served = body.find("RecordDaemonServeCounters(");
  ASSERT_NE(GoogleString::npos, served);
  EXPECT_NE(GoogleString::npos, body.find("decision.fallback_hit"))
      << "the re-notify is no longer conditioned on the arm's fallback "
         "detection";
  const size_t renotify = body.find("DaemonServeFallbackRenotify(");
  EXPECT_NE(GoogleString::npos, renotify)
      << "a fallback hit no longer asks the worker for the client's variant; "
         "the family cannot converge on the viewport, density or Save-Data "
         "axes";
  EXPECT_LT(served, renotify)
      << "the re-notify must follow the successful serve, not precede it";
  EXPECT_NE(GoogleString::npos, body.find("OptionContext::Compute"))
      << "the re-notify would go out without naming the request's "
         "configuration, so the worker would process it under the default "
         "context";
  EXPECT_NE(GoogleString::npos, body.find("ipro_daemon_fallback_notified"))
      << "the re-notify is no longer counted; the rollout gate has nothing "
         "to observe";
  EXPECT_NE(GoogleString::npos, body.find("ipro_daemon_fallback_notify_failed"))
      << "a failed re-notify send is silent; a dead notify socket is "
         "indistinguishable from a quiet converged family at rollout";

  // EXACTLY ONE send site in the whole port: a second call added next door
  // would double the asks per fallback hit, and no behavioural test could
  // see it from here.
  EXPECT_EQ(1, CountSubstring(source, "DaemonServeFallbackRenotify("))
      << "the fallback re-notify has more than one call site";
}

TEST_F(DaemonSeamTest, ALostOptimizedCopyIsAskedForOnceAfterTheServe) {
  // A stylesheet or script whose optimized copy has gone missing is served
  // as its stored original, and that serve records nothing and notifies
  // nothing -- so without this ask the URL stays unoptimized until its
  // stored original expires.  The behaviour (what counts as a loss, the
  // per-URL window, what the notification carries) is covered where it
  // lives, in daemon_serve_arm_test.cc.  What is pinned here is the WIRING:
  // the seam opts the reader in BEFORE the serve, asks AFTER the response
  // has been served and counted, names the request's configuration, and
  // counts the send.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find(
      "bool InstawebHandler::"
      "ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve)
      << "the daemon serve seam has been renamed; this pin needs updating";
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);

  const size_t opt_in = body.find(
      "reader->set_heal_notify_limiter(ProcessDaemonHealNotifyLimiter());");
  ASSERT_NE(GoogleString::npos, opt_in)
      << "the reader is never given the limiter, so a lost copy is never "
         "recognised on this port";
  const size_t decided = body.find("reader->Serve(");
  ASSERT_NE(GoogleString::npos, decided);
  EXPECT_LT(opt_in, decided)
      << "the limiter must be set before the serve it applies to";

  const size_t served = body.find("RecordDaemonServeCounters(");
  ASSERT_NE(GoogleString::npos, served);
  const size_t gate = body.find(
      "if (decision.lost_optimized_copy || decision.renotify_original_only) "
      "{");
  ASSERT_NE(GoogleString::npos, gate)
      << "the ask is no longer conditioned on the arm's detection";
  const size_t ask = body.find("DaemonServeLostCopyNotify(");
  ASSERT_NE(GoogleString::npos, ask)
      << "a lost optimized copy is no longer asked for";
  EXPECT_LT(served, gate) << "the ask must follow the serve, not precede it";
  EXPECT_LT(gate, ask) << "the ask is not inside its gate";
  EXPECT_NE(GoogleString::npos, body.find("ipro_daemon_heal_notified"))
      << "the ask is no longer counted";
  EXPECT_NE(GoogleString::npos, body.find("ipro_daemon_heal_notify_failed"))
      << "a failed ask is silent";
  // The notification is computed under the request's own configuration:
  // one context computation per notification site in this function.
  EXPECT_EQ(3, CountSubstring(body, "OptionContext::Compute("))
      << "the refresh, fallback and lost-copy notifications each name the "
         "request's configuration exactly once";

  // EXACTLY ONE send site in the whole port.
  EXPECT_EQ(1, CountSubstring(source, "DaemonServeLostCopyNotify("))
      << "the lost-copy notification has more than one call site";
}

TEST_F(DaemonSeamTest, AnAgeExpiredFallThroughSendsTheOriginRefreshSentinel) {
  // An age-expired VARIANT fall-through is the one decline the worker cannot
  // heal from the plain path: the re-record's notification is dedup-skipped
  // as already processed, so the URL re-fetches from the origin on every
  // request, for ever.  The heal is the origin-refreshed sentinel.
  // The behavioural half -- exactly one NotifyWorker carrying the sentinel
  // mask, fire and forget, suppressed on an unflagged fall-through or an
  // unnameable option context, send outcomes moving the counter pair -- is
  // covered where the behaviour lives (daemon_serve_arm_test.cc).  What is
  // pinned here is the WIRING: the fall-through branch consults the arm's
  // marker, calls the arm's helper before returning to the plain path,
  // names the request's configuration, and counts the send.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find(
      "bool InstawebHandler::"
      "ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve)
      << "the daemon serve seam has been renamed; this pin needs updating";
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);

  // The fall-through branch, and nothing past it: the sentinel is the
  // fall-through's business, not the serve's.
  const size_t fallthrough =
      body.find("decision.verdict == DaemonServeVerdict::kFallThrough");
  ASSERT_NE(GoogleString::npos, fallthrough);
  const size_t branch_end = body.find("return false;", fallthrough);
  ASSERT_NE(GoogleString::npos, branch_end);
  const GoogleString branch =
      body.substr(fallthrough, branch_end - fallthrough);

  EXPECT_NE(GoogleString::npos,
            branch.find("decision.stale_variant_expired_by_age"))
      << "the sentinel is no longer conditioned on the arm's expiry marker; "
         "without it every age-expired variant fall-through is a permanent "
         "origin-serving regression the counters call routine";
  const size_t notify = branch.find("DaemonServeOriginRefreshedNotify(");
  EXPECT_NE(GoogleString::npos, notify)
      << "an age-expired variant fall-through no longer sends the "
         "origin-refreshed sentinel; the worker's dedup swallows the "
         "re-record's plain notification and the URL never reconverges";
  EXPECT_NE(GoogleString::npos, branch.find("OptionContext::Compute"))
      << "the sentinel would go out without naming the request's "
         "configuration, so the worker would process it under the default "
         "context";
  EXPECT_NE(GoogleString::npos, branch.find("ipro_daemon_refresh_notified"))
      << "the sentinel is no longer counted; the rollout gate has nothing "
         "to observe";
  EXPECT_NE(GoogleString::npos,
            branch.find("ipro_daemon_refresh_notify_failed"))
      << "a failed sentinel send is silent; a dead notify socket is "
         "indistinguishable from a substrate with nothing to heal";

  // EXACTLY ONE send site in the whole port, for the same reason as the
  // re-notify: a second call would double the asks per flagged fall-through,
  // and no behavioural test could see it from here.
  EXPECT_EQ(1, CountSubstring(source, "DaemonServeOriginRefreshedNotify("))
      << "the origin-refreshed sentinel has more than one call site";
}

TEST_F(DaemonSeamTest, AnOptimizedSubstrateServeRecordsItsHit) {
  // In the module-serves topology the daemon only WRITES alternates and never
  // answers a request, so its serve_savings counters can move only if the
  // module records the serve.  The behavioural half -- the values
  // the peer's recorder is handed, and the absent-file treatment -- is covered
  // where the behaviour lives (daemon_serve_arm_test.cc).  What is pinned here
  // is the WIRING: the record call sits on the 200 leg of the substrate serve
  // (a 304 serves no body and counts no hit), after the response has gone out,
  // gated on the same three facts the peer's own front ends gate on.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find(
      "bool InstawebHandler::"
      "ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve)
      << "the daemon serve seam has been renamed; this pin needs updating";
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);

  // The 200 leg, and nothing past it: the 304 leg emits no body and must
  // record no hit.
  const size_t sent = body.find(
      "send_out_headers_and_body(request_, response_headers, body, "
      "encoded_body);");
  ASSERT_NE(GoogleString::npos, sent);
  const GoogleString leg = body.substr(sent);

  EXPECT_NE(GoogleString::npos,
            leg.find("decision.serve_class == kPsServeClassOptimized"))
      << "the hit is no longer gated on the arm's optimized classification; "
         "origin-byte serves would be counted as optimized ones";
  EXPECT_NE(GoogleString::npos, leg.find("decision.worker_processed"))
      << "the hit is no longer gated on the worker-processed bit; serves of "
         "entries the optimizer never produced would be counted as savings";
  EXPECT_NE(GoogleString::npos, leg.find("decision.origin_content_length > 0"))
      << "the hit is no longer gated on a recorded origin length; the saving "
         "would be measured against an origin size the entry does not have";
  const size_t record = leg.find("RecordDaemonServeHit(decision)");
  EXPECT_NE(GoogleString::npos, record)
      << "the substrate's 200 leg no longer records the serve hit, so in the "
         "module-serves topology the daemon's serve_savings counters stay "
         "permanently zero";
  // A HEAD is answered on the 200 leg too, without a body.
  const size_t head_gate = leg.find("request_->header_only == 0 &&");
  EXPECT_NE(GoogleString::npos, head_gate)
      << "a HEAD would be recorded as a hit with the full body size";
  EXPECT_LT(head_gate, record);

  // EXACTLY ONE record site in the whole port, for the same reason as the
  // re-notify and the sentinel: a second call would double-count every serve,
  // and no behavioural test could see it from here.  Counted on the call's own
  // spelling, which the helper's definition does not share.
  EXPECT_EQ(1, CountSubstring(source, "RecordDaemonServeHit(decision)"))
      << "the serve-hit recorder has more than one call site";
}

TEST_F(DaemonSeamTest, TheServeHitNamesAHostTheVirtualHostVouchesFor) {
  // The optimizer attributes each recorded serve to the host the module
  // names.  That name is one this virtual host's configuration lists --
  // VouchedServeHost over the request's own server record -- never the
  // request's Host value on its own; the lookup keeps using the request's
  // host.  The rule is unit-tested in serve_host_names_test.cc and
  // apache_host_names_test.cc; which recorder is called is pinned in
  // daemon_serve_arm_test.cc.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t fn = source.find("void InstawebHandler::RecordDaemonServeHit(");
  ASSERT_NE(GoogleString::npos, fn)
      << "the serve-hit recorder has been renamed; this pin needs updating";
  const size_t fn_end = source.find("\n}\n", fn);
  ASSERT_NE(GoogleString::npos, fn_end);
  GoogleString body;
  for (const char c : source.substr(fn, fn_end - fn)) {
    if (!isspace(static_cast<unsigned char>(c))) body.push_back(c);
  }
  EXPECT_NE(GoogleString::npos,
            body.find("GoogleStringhost=VouchedServeHost(stripped_gurl_."
                      "Host(),ApacheConfiguredHostNames(request_->server,"
                      "server_context_->apache_factory()->main_server(),"
                      "server_context_->apache_factory()->"
                      "stated_server_names()));"))
      << "the recorded serve hit no longer names a host the virtual host's "
         "configuration vouches for";
  // Both recorders (with and without the encoded origin size) pass that host.
  size_t host_calls = 0;
  for (size_t at = body.find("decision.stored_mask,host);");
       at != GoogleString::npos;
       at = body.find("decision.stored_mask,host);", at + 1)) {
    ++host_calls;
  }
  EXPECT_EQ(2u, host_calls)
      << "both recorders (with and without the split) must pass the host";
  EXPECT_EQ(GoogleString::npos,
            body.find("decision.stored_mask,daemon_serve_host_)"))
      << "the recorded serve hit names the request's own host again";
}

TEST_F(DaemonSeamTest, ThePerHostAdminConsoleIsGivenItsOwnServeHost) {
  // A per-host console sees only the row of the optimizer's serve savings
  // that its own site records serves under -- the same derivation as the
  // serve hit above.  The whole-server call passes none.
  GoogleString flat;
  for (const char c : ReadSource("pagespeed/apache/instaweb_handler.cc")) {
    if (!isspace(static_cast<unsigned char>(c))) flat.push_back(c);
  }
  const size_t call =
      flat.find("server_context->AdminPage(false/*notglobal*/,");
  ASSERT_NE(GoogleString::npos, call)
      << "the per-host admin call has been reshaped; this pin needs updating";
  const size_t end = flat.find(";", call);
  ASSERT_NE(GoogleString::npos, end);
  EXPECT_NE(GoogleString::npos,
            flat.substr(call, end - call)
                .find("admin_fetch,request_body,VouchedServeHost(instaweb_"
                      "handler.stripped_gurl().Host(),ApacheConfiguredHostNames("
                      "request->server,server_context->apache_factory()->"
                      "main_server(),server_context->apache_factory()->"
                      "stated_server_names())),ApacheAdminRequestIsLocal("
                      "request))"))
      << "the per-host admin console is not given its own serve host and "
         "whether the request is local";
}

TEST_F(DaemonSeamTest, StatedServerNamesAreReadOnceFromTheConfiguration) {
  // Whether a record's configuration states its ServerName is read from
  // httpd's parsed configuration once, after the configuration is read and
  // before anything is served, and kept on the factory; the serving and
  // admin paths only look records up.  The global tree is read in exactly
  // one place.
  GoogleString flat;
  for (const char c : ReadSource("pagespeed/apache/mod_instaweb.cc")) {
    if (!isspace(static_cast<unsigned char>(c))) flat.push_back(c);
  }
  const size_t post_config = flat.find("intpagespeed_post_config(");
  ASSERT_NE(GoogleString::npos, post_config)
      << "the post-config hook has been renamed; this pin needs updating";
  const size_t set = flat.find(
      "factory->set_stated_server_names(ApacheStatedServerNamesFromTree("
      "ap_conftree,server_list));");
  EXPECT_NE(GoogleString::npos, set)
      << "the stated ServerNames are not computed from the configuration";
  EXPECT_LT(post_config, set) << "they are not computed in the post-config "
                                 "hook";
  EXPECT_EQ(1, CountSubstring(flat, "ap_conftree"))
      << "the global configuration tree is read in more than one place";
  for (const char* other :
       {"pagespeed/apache/instaweb_handler.cc",
        "pagespeed/apache/apache_server_context.cc",
        "pagespeed/apache/apache_rewrite_driver_factory.cc"}) {
    EXPECT_EQ(0, CountSubstring(ReadSource(other), "ap_conftree")) << other;
  }
}

TEST_F(DaemonSeamTest, TheServeHitRecordsTheServedEntrysOwnClass) {
  // Which content classes serve_savings can move for on this port is
  // decided by what gets served, not by this seam: the recorder is handed
  // the decision's own class, and the gate in front of it names no class.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");

  const size_t helper = source.find(
      "void InstawebHandler::RecordDaemonServeHit(");
  ASSERT_NE(GoogleString::npos, helper)
      << "the serve-hit helper has been renamed; this pin needs updating";
  const size_t helper_end = source.find("\n}\n", helper);
  ASSERT_NE(GoogleString::npos, helper_end);
  const GoogleString helper_body = source.substr(helper, helper_end - helper);
  EXPECT_NE(GoogleString::npos, helper_body.find("decision.ps_content_type"))
      << "the recorder no longer receives the served entry's own class";

  const size_t serve = source.find(
      "bool InstawebHandler::ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t sent = source.find(
      "send_out_headers_and_body(request_, response_headers, body, "
      "encoded_body);",
      serve);
  ASSERT_NE(GoogleString::npos, sent);
  const size_t record = source.find("RecordDaemonServeHit(decision)", sent);
  ASSERT_NE(GoogleString::npos, record);
  const GoogleString gate = source.substr(sent, record - sent);
  EXPECT_EQ(GoogleString::npos, gate.find("ps_content_type"))
      << "the serve-hit gate now filters by content class; a served entry's "
         "class could then go unrecorded";
}

TEST_F(DaemonSeamTest, TheDaemonSubstrateDoesNotRewriteCachingHeaders) {
  // The substrate's whole safety claim is that it records and changes nothing
  // about the response. The filter that shortens a response's downstream
  // lifetime would falsify that -- it exists to cover a classic in-place
  // serve, which is not happening here -- and whether it is attached is one
  // argument at one call site that no unit test can reach.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");

  const size_t daemon_branch = source.find("MakeDaemonIproRecorderIfReady(");
  ASSERT_NE(GoogleString::npos, daemon_branch);
  const size_t attach = source.find("AttachInPlaceRecorder(", daemon_branch);
  ASSERT_NE(GoogleString::npos, attach)
      << "the daemon branch no longer attaches a recorder at all";
  EXPECT_NE(GoogleString::npos,
            source.substr(attach, 120).find("false /* rewrite_caching_headers"))
      << "the daemon substrate attaches the header-rewriting filter, so an "
         "`s-maxage` is bolted on downstream of a `Cache-Control` the peer "
         "already built from the origin state it stored -- a second, "
         "disagreeing answer to the freshness question, applied to every "
         "response the substrate serves correctly";

  // And the classic path still does, because there it is load-bearing.
  const size_t classic = source.find("MakeIproRecorderIfClassic(");
  ASSERT_NE(GoogleString::npos, classic);
  const size_t classic_attach = source.find("AttachInPlaceRecorder(", classic);
  ASSERT_NE(GoogleString::npos, classic_attach);
  EXPECT_NE(GoogleString::npos, source.substr(classic_attach, 120)
                                    .find("true /* rewrite_caching_headers"))
      << "the classic path stopped rewriting caching headers; that is a "
         "behaviour change to the shipped path, not to the new one";
}

TEST_F(DaemonSeamTest, TheSubstrateStatesVaryOnceForBothLegsOfTheResponse) {
  // The two legs of a substrate response -- the 200 and the 304 that
  // revalidates it -- used to compose `Vary` independently and disagreed on
  // the wire: the 200 carried the encoding token the compressor stamps on it
  // and the 304 carried none, so a cache updating its stored header fields
  // from the 304 (RFC 9111 4.3.4) was told the response varies on a NARROWER
  // set than the one it had keyed on. The fix is structural -- ONE
  // composition, ABOVE the branch that splits the legs -- and its whole
  // strength is the position of two lines that no unit test can execute.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");

  const size_t serve =
      source.find("bool InstawebHandler::ServeFromDaemonSubstrate(");
  ASSERT_NE(GoogleString::npos, serve);

  // EXACTLY ONE composition and EXACTLY ONE emission: a second of either is
  // how the two legs came to disagree in the first place.
  EXPECT_EQ(1, CountSubstring(source, "ServeVaryFieldValue("))
      << "the substrate composes `Vary` in more than one place";
  EXPECT_EQ(1, CountSubstring(source.substr(serve),
                              "response_headers.Add(HttpAttributes::kVary"))
      << "the substrate emits `Vary` from more than one place";

  // And the composition is ABOVE the leg split. Below it, one leg gets a
  // field the other does not, which is the defect restated.
  const size_t compose = source.find("ServeVaryFieldValue(", serve);
  const size_t split = source.find("if (decision.not_modified) {", serve);
  ASSERT_NE(GoogleString::npos, compose);
  ASSERT_NE(GoogleString::npos, split);
  EXPECT_LT(compose, split)
      << "`Vary` is composed inside one leg of the response, so the other "
         "leg cannot carry the same field";

  // A call site can also run and do nothing, and a scan for a leg token is
  // a BLACKLIST: it catches one spelling of the condition, in one span.
  // Five separate reconstructions of the defect passed the scanned-window
  // form of this case -- the leg hoisted into a renamed local above the
  // window, spelled as a status-code comparison, spelled off the request's
  // own status, folded into the predicate argument, and folded into the
  // media-type line one line above the window's start. So the wiring is
  // pinned as a WHITELIST instead: the exact text of the whole path, from
  // the media-type selection through the emission. Anything inserted
  // anywhere along it changes the text. The pin is brittle against
  // reformatting, and that failure is LOUD, which is the safe direction.
  // What it still cannot see: the whole span wrapped, unreindented, in a
  // leg condition -- that shape preserves the text and is left to the
  // format gate, which does not tolerate an unindented block.
  const GoogleString kWiring =
      "  const char* compressor_media_type =\n"
      "      ServeCompressorMediaType(decision, request_->content_type);\n"
      "  const GoogleString vary = ServeVaryFieldValue(\n"
      "      decision, StreamingPagespeedResourceFetch::"
      "IsCompressibleContentType(\n"
      "                    compressor_media_type));\n"
      "  if (!vary.empty()) {\n"
      "    response_headers.Add(HttpAttributes::kVary, vary);\n"
      "  }\n";
  EXPECT_EQ(1, CountSubstring(source, kWiring))
      << "the wiring from the media-type selection to the `Vary` emission is "
         "not the pinned text -- a condition, a substitution, or a reformat "
         "has been introduced along the one path both legs share";
  EXPECT_NE(GoogleString::npos, source.find(kWiring, serve))
      << "the pinned wiring is not inside ServeFromDaemonSubstrate";

  // And the decision cannot be edited on its way there either.
  EXPECT_NE(GoogleString::npos,
            source.find("const DaemonServeDecision decision =", serve))
      << "the substrate's decision is mutable, so a leg field can be "
         "rewritten before the `Vary` composition reads it";
}

TEST_F(DaemonSeamTest, TheCompressorSelectionChangesWhetherItIsAttached) {
  // The arm's own case pins WHICH string the selection returns; this one
  // pins that the difference MATTERS -- that the two sides fall on opposite
  // sides of the predicate the seam feeds the answer to, which is the whole
  // reason the selection exists. It lives here because the predicate is the
  // Apache port's.
  DaemonServeDecision decision;
  decision.content_type = "image/avif";

  // A converted image is not handed to the compressor; the stylesheet the
  // URL maps to would have been. Reading the inherited type here would state
  // the encoding axis for a response the compressor never sees.
  EXPECT_FALSE(StreamingPagespeedResourceFetch::IsCompressibleContentType(
      ServeCompressorMediaType(decision, "text/css")));
  EXPECT_TRUE(
      StreamingPagespeedResourceFetch::IsCompressibleContentType("text/css"));

  // And the other direction: the decision's type IS handed to the
  // compressor where the URL's is not.
  decision.content_type = "text/css";
  EXPECT_TRUE(StreamingPagespeedResourceFetch::IsCompressibleContentType(
      ServeCompressorMediaType(decision, "image/png")));
  EXPECT_FALSE(
      StreamingPagespeedResourceFetch::IsCompressibleContentType("image/png"));
}

TEST_F(DaemonSeamTest, TheDaemonSubstrateDeclinesHeadRequests) {
  // A HEAD has no body to record. The classic path guards on the same thing;
  // without it the daemon branch buffers nothing and then stores an empty
  // body as the resource's durable original.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t daemon_branch =
      source.find("if (disposition == IproDisposition::kDaemonSubstrate)");
  ASSERT_NE(GoogleString::npos, daemon_branch);
  const size_t build = source.find("BuildDaemonRecordRequest(", daemon_branch);
  ASSERT_NE(GoogleString::npos, build);
  const GoogleString between =
      source.substr(daemon_branch, build - daemon_branch);
  EXPECT_NE(GoogleString::npos, between.find("request_->header_only"))
      << "the daemon branch records HEAD requests";
}

TEST_F(DaemonSeamTest, EverySubstrateOutcomeIsCounted) {
  // The two daemon counters are documented as PARTITIONING this substrate's
  // eligible requests, and a partition with a hole is worse than no claim: a
  // process that reached the substrate branch and could not open the volume
  // used to return before either counter moved, so a dead volume was
  // indistinguishable from no traffic at all, and the peer's skew serve-class
  // was unreachable from production while a unit test covered it.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find(
      "bool InstawebHandler::"
      "ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t null_reader = source.find("if (reader == nullptr)", serve);
  ASSERT_NE(GoogleString::npos, null_reader)
      << "the null-reader early exit has moved; this pin needs updating";
  // Bounded by the branch's own closing brace rather than by a byte count: a
  // fixed window silently shrinks as the comment above the code grows, and a
  // pin that stops covering the line it is about fails for the wrong reason
  // (this one did, at 700 bytes, against a 728-byte offset).
  const size_t branch_end = source.find("\n  }", null_reader);
  ASSERT_NE(GoogleString::npos, branch_end);
  const GoogleString branch =
      source.substr(null_reader, branch_end - null_reader);
  EXPECT_NE(GoogleString::npos, branch.find("kPsServeClassOriginalSkew"))
      << "a substrate that could not be opened records no serve class, so the "
         "peer's partition silently loses those responses";
  EXPECT_NE(GoogleString::npos, branch.find("ipro_daemon_fallthrough"))
      << "a substrate that could not be opened moves neither counter, so the "
         "documented sum of served + fell-through is false";
}

TEST_F(DaemonSeamTest, TheSharedStatisticsGetAStartTimeOnce) {
  const GoogleString source = ReadSource(
      "pagespeed/system/system_rewrite_driver_factory.cc");
  const size_t set_call =
      source.find("GetUpDownCounter(RewriteStats::kProcessStartMs)");
  ASSERT_NE(GoogleString::npos, set_call)
      << "the statistics start-time gauge is no longer set where the shared "
         "segment is created";
  const size_t init_true = source.find("stats->Init(true, message_handler())");
  ASSERT_NE(GoogleString::npos, init_true);
  EXPECT_LT(init_true, set_call)
      << "the gauge must be set after the segment exists, still in the root "
         "process, before any child attaches";
  const size_t second_set = source.find(
      "GetUpDownCounter(RewriteStats::kProcessStartMs)", set_call + 1);
  EXPECT_EQ(GoogleString::npos, second_set)
      << "the gauge has more than one writer site";
}

// The sizes of an optimized response are counted by the shared rule from
// what this port tells it: the method, whether the whole body went out, its
// size, a Range header and the User-Agent.
TEST_F(DaemonSeamTest, TheServeLegReportsWhatWasSentForTheSizes) {
  const GoogleString raw = ReadSource("pagespeed/apache/instaweb_handler.cc");
  GoogleString source;
  for (char c : raw) {
    if (c != ' ' && c != '\n' && c != '\t') source.push_back(c);
  }
  EXPECT_NE(GoogleString::npos,
            source.find("sent.get_request=request_->method_number==M_GET&&"
                        "request_->header_only==0;"))
      << "the size statistics no longer know the request's method";
  EXPECT_NE(
      GoogleString::npos,
      source.find("sent.body_sent=sent.get_request&&!decision.not_modified;"))
      << "a 304 or a HEAD would be counted as a body sent";
  EXPECT_NE(GoogleString::npos,
            source.find("sent.body_size=decision.body.size();"));
  EXPECT_NE(
      GoogleString::npos,
      source.find("sent.range_request=!RequestHeader(\"Range\").empty();"))
      << "a Range request would be counted with the whole body's size";
  EXPECT_NE(GoogleString::npos,
            source.find("sent.user_agent=serve_request.user_agent;"))
      << "the module's own fetches would be counted as a visitor's";
  EXPECT_NE(GoogleString::npos,
            source.find("RecordDaemonServeCounters(server_context_->"
                        "rewrite_stats(),decision,sent);"));
  // Only the shared rule moves the size variables.
  EXPECT_EQ(GoogleString::npos, source.find("_original_bytes()->Add("));
  EXPECT_EQ(GoogleString::npos, source.find("_optimized_bytes()->Add("));
}

TEST_F(DaemonSeamTest, TheServeLegMovesThePerClassSplit) {
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find("InstawebHandler::ServeFromDaemonSubstrate");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);

  // The shared serve-counting rule moves the total and its per-class split
  // together; the seam must not count the total by hand beside it.
  const size_t served = body.find("RecordDaemonServeCounters(");
  ASSERT_NE(GoogleString::npos, served)
      << "the serve counters no longer move on the serve leg";

  // Nothing in the port increments either total directly: a hand-counted
  // request beside the shared rule would count the same answered request
  // twice, and the partition's documented sum would silently over-report.
  EXPECT_EQ(GoogleString::npos, source.find("ipro_daemon_served()->Add("))
      << "the optimizer-served total moves outside RecordDaemonServeCounters";
  EXPECT_EQ(GoogleString::npos,
            source.find("ipro_daemon_served_original()->Add("))
      << "the originals total moves outside RecordDaemonServeCounters";

  // The record side hands the recorder the counters it moves per class.
  const size_t record = source.find("MakeDaemonIproRecorderIfReady(");
  ASSERT_NE(GoogleString::npos, record);
  const GoogleString call = source.substr(record, 400);
  EXPECT_NE(GoogleString::npos, call.find("rewrite_stats()"))
      << "the recorder no longer receives the shared counters, so the "
         "fall-through split has stopped moving";
}

TEST_F(DaemonSeamTest, TheApachePortConstructsNoDaemonRecorderOutsideTheGate) {
  // The daemon-side recorder gets the same single-owner treatment as the
  // classic one, and for the same reason: "not constructed" is the contract,
  // and a construction site added next door would satisfy every behavioural
  // test while quietly buffering a response body per request on a server
  // whose daemon is not usable.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  const GoogleString dir = StrCat(GTestSrcDir(), "/pagespeed/apache");

  StringVector files;
  ASSERT_TRUE(file_system.ListContents(dir, &files, &handler)) << dir;

  int scanned = 0;
  for (const GoogleString& path : files) {
    if (!StringCaseEndsWith(path, ".cc")) {
      continue;
    }
    GoogleString source;
    ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
    ++scanned;
    EXPECT_EQ(GoogleString::npos, source.find("new DaemonIproRecorder"))
        << path
        << " constructs a daemon recorder directly, bypassing the gate that "
           "is supposed to be the only construction site";
    // The serve arm gets the same single-owner treatment, and needs it for a
    // sharper reason than the recorder: a reader built without the health
    // check would classify every request as a cold cache and quietly count
    // the whole substrate as a miss.
    EXPECT_EQ(GoogleString::npos, source.find("new DaemonServeReader"))
        << path
        << " constructs a daemon serve reader directly, bypassing the gate "
           "that is supposed to be the only construction site";
  }
  EXPECT_GT(scanned, 10) << "only " << scanned
                         << " Apache source files were scanned; the listing "
                            "looks wrong, so this pin proved nothing";
}

TEST_F(DaemonSeamTest, TheApachePortConstructsNoRecorderOutsideTheGate) {
  // The gate is only the single owner of recorder construction if nothing in
  // this port builds one directly, so this reads EVERY .cc in the port rather
  // than the one file the seam happens to live in today -- a construction site
  // added next door is exactly the regression worth catching, and a one-file
  // check would have called that green.
  //
  // Scoped to the Apache port on purpose: the other ports keep their own
  // construction sites until their own substrate change lands, and this pin
  // must not silently claim otherwise.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  const GoogleString dir = StrCat(GTestSrcDir(), "/pagespeed/apache");

  StringVector files;
  ASSERT_TRUE(file_system.ListContents(dir, &files, &handler)) << dir;

  int scanned = 0;
  for (const GoogleString& path : files) {
    if (!StringCaseEndsWith(path, ".cc")) {
      continue;
    }
    GoogleString source;
    ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
    ++scanned;
    EXPECT_EQ(GoogleString::npos, source.find("new InPlaceResourceRecorder"))
        << path
        << " constructs a recorder directly, bypassing the gate that is "
           "supposed to be the only construction site";
  }
  // Fail closed: a listing that silently returned nothing would make every
  // assertion above vacuous.
  EXPECT_GT(scanned, 10) << "only " << scanned
                         << " Apache source files were scanned; the listing "
                            "looks wrong, so this pin proved nothing";
}

TEST_F(DaemonSeamTest, AnAlreadyCodedBodyIsNotHandedToTheCompressor) {
  // The compressor is attached to a 200 of a compressible type, exactly as
  // before -- unless the body already carries a content coding: a stored
  // compressed copy compressed again is bytes no client decodes.
  EXPECT_TRUE(InstawebHandler::AttachesCompressor(HttpStatus::kOK, "text/css",
                                                  false));
  EXPECT_TRUE(InstawebHandler::AttachesCompressor(
      HttpStatus::kOK, "application/javascript", false));
  EXPECT_FALSE(InstawebHandler::AttachesCompressor(HttpStatus::kOK,
                                                   "text/css", true));
  EXPECT_FALSE(InstawebHandler::AttachesCompressor(
      HttpStatus::kOK, "application/javascript", true));
  EXPECT_FALSE(InstawebHandler::AttachesCompressor(HttpStatus::kOK,
                                                   "image/svg+xml", true));
  // And the two old exclusions stand.
  EXPECT_FALSE(InstawebHandler::AttachesCompressor(HttpStatus::kNotModified,
                                                   "text/css", false));
  EXPECT_FALSE(InstawebHandler::AttachesCompressor(HttpStatus::kOK,
                                                   "image/png", false));
  EXPECT_FALSE(
      InstawebHandler::AttachesCompressor(HttpStatus::kOK, nullptr, false));
}

TEST_F(DaemonSeamTest, AStoredCodedCopyIsLabelledWithItsOwnCoding) {
  // The behavioural half -- which coding a decision names, read off the
  // stored entry -- is pinned where it is decided
  // (daemon_serve_arm_test.cc).  What is pinned here is that the seam emits
  // exactly that and nothing else: the label comes from the decision, it is
  // on the 200 leg only, no request header names it, and the same fact
  // keeps the compressor off the body.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve =
      source.find("bool InstawebHandler::ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);

  EXPECT_NE(GoogleString::npos,
            body.find("const bool encoded_body = "
                      "!decision.content_encoding.empty();"))
      << "the coded-body flag is no longer the decision's own";

  // EXACTLY ONE label, from the decision, inside the 200-only block.
  EXPECT_EQ(1, CountSubstring(body, "HttpAttributes::kContentEncoding"))
      << "the substrate states Content-Encoding in more than one place";
  const size_t label =
      body.find("response_headers.Add(HttpAttributes::kContentEncoding,");
  ASSERT_NE(GoogleString::npos, label);
  EXPECT_NE(GoogleString::npos, body.find("decision.content_encoding);", label))
      << "the Content-Encoding value is not the decision's";
  const size_t two_hundred = body.find("if (!decision.not_modified) {");
  const size_t caching = body.find("response_headers.ComputeCaching();");
  ASSERT_NE(GoogleString::npos, two_hundred);
  ASSERT_NE(GoogleString::npos, caching);
  EXPECT_LT(two_hundred, label)
      << "Content-Encoding is stated outside the 200-only block";
  EXPECT_LT(label, caching)
      << "Content-Encoding is stated outside the 200-only block";
  // The coding is never read off the request in the serving function.
  EXPECT_EQ(GoogleString::npos, body.find("kAcceptEncoding"))
      << "the serving function reads the request's Accept-Encoding itself";

  // The send tells the compressor gate the body is coded, from one call.
  EXPECT_EQ(1, CountSubstring(body,
                              "send_out_headers_and_body(request_, "
                              "response_headers, body, encoded_body);"));

  // And the gate is the predicate, the only place DEFLATE is attached.
  const size_t sender =
      source.find("void InstawebHandler::send_out_headers_and_body(");
  ASSERT_NE(GoogleString::npos, sender);
  const size_t sender_end = source.find("\n}\n", sender);
  ASSERT_NE(GoogleString::npos, sender_end);
  const GoogleString sender_body = source.substr(sender, sender_end - sender);
  EXPECT_NE(GoogleString::npos, sender_body.find("AttachesCompressor("))
      << "the compressor is attached without asking the predicate";
  EXPECT_EQ(1, CountSubstring(sender_body, "ap_add_output_filter(\"DEFLATE\""));
  EXPECT_EQ(1, CountSubstring(source, "ap_add_output_filter(\"DEFLATE\""))
      << "a second DEFLATE attach site bypasses the predicate";
}

TEST_F(DaemonSeamTest, TheReaderTakesTheHostsStoredEncodingsSwitch) {
  // The operator's directive reaches the arm through exactly one call,
  // made before the selection, from this request's configuration.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve =
      source.find("bool InstawebHandler::ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);
  const size_t set = body.find("reader->set_serve_stored_encodings(");
  ASSERT_NE(GoogleString::npos, set)
      << "the directive never reaches the serve arm";
  EXPECT_NE(GoogleString::npos,
            body.find("options_->daemon_serve_stored_encodings()", set))
      << "the switch is not taken from this request's configuration";
  const size_t selection = body.find("reader->Serve(");
  ASSERT_NE(GoogleString::npos, selection);
  EXPECT_LT(set, selection) << "the switch is set after the selection";
  EXPECT_EQ(1, CountSubstring(source, "set_serve_stored_encodings("));
}

TEST_F(DaemonSeamTest, TheReaderTakesTheDirectorysIgnoredClientDirectives) {
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve =
      source.find("bool InstawebHandler::ServeFromDaemonSubstrate()");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t fn_end = source.find("\n}\n", serve);
  ASSERT_NE(GoogleString::npos, fn_end);
  const GoogleString body = source.substr(serve, fn_end - serve);
  const size_t set = body.find("reader->set_ignored_client_directives(");
  ASSERT_NE(GoogleString::npos, set)
      << "the directive never reaches the serve arm";
  EXPECT_NE(GoogleString::npos,
            body.find("options_->ignored_client_directives()", set))
      << "the switch is not taken from this request's configuration";
  const size_t selection = body.find("reader->Serve(");
  ASSERT_NE(GoogleString::npos, selection);
  EXPECT_LT(set, selection) << "the switch is set after the selection";
  EXPECT_EQ(1, CountSubstring(source, "set_ignored_client_directives("));
}

TEST_F(DaemonSeamTest, TheServeBuilderHandsOverTheRawReloadHeaders) {
  // The forced-reload decision lives in the arm, once, for every port.
  const GoogleString source =
      ReadSource("pagespeed/apache/instaweb_handler.cc");
  const size_t serve = source.find("InstawebHandler::BuildDaemonServeRequest");
  ASSERT_NE(GoogleString::npos, serve);
  const size_t end = source.find("\n}", serve);
  ASSERT_NE(GoogleString::npos, end);
  const GoogleString body = source.substr(serve, end - serve);
  EXPECT_EQ(GoogleString::npos, body.find("\"no-cache\""))
      << "the forced-reload decision is back in the port";
  EXPECT_NE(GoogleString::npos,
            body.find("request->cache_control = RequestHeader("
                      "HttpAttributes::kCacheControl);"));
  EXPECT_NE(GoogleString::npos,
            body.find("request->pragma = RequestHeader("
                      "HttpAttributes::kPragma);"));
  // Origin and the browser's word on it: the arm decides over both.
  EXPECT_NE(GoogleString::npos,
            body.find("request->origin = RequestHeader("
                      "HttpAttributes::kOrigin);"));
  EXPECT_NE(GoogleString::npos,
            body.find("request->sec_fetch_site = "
                      "RequestHeader(HttpAttributes::kSecFetchSite);"));
}

// Issue #627: every virtual host naming the same socket and volume shares one
// adapter, so a child holds one handle on the volume -- and runs one set of
// the storage layer's background threads -- however many virtual hosts use
// it.  An adapter built per virtual host brings back idle CPU that grows with
// the number of sites.
TEST_F(DaemonSeamTest, VirtualHostsShareOneAdapterPerVolume) {
  const auto flatten = [](const GoogleString& source) {
    GoogleString flat;
    for (const char c : source) {
      if (!isspace(static_cast<unsigned char>(c))) flat.push_back(c);
    }
    return flat;
  };
  const GoogleString cc =
      flatten(ReadSource("pagespeed/apache/apache_server_context.cc"));
  const size_t check = cc.find(
      "boolApacheServerContext::RunDaemonStartupCheck(DaemonAdapterPool*pool)"
      "{");
  ASSERT_NE(GoogleString::npos, check)
      << "the startup check was renamed; this pin needs updating";
  EXPECT_NE(GoogleString::npos, cc.find("pool->GetOrCheck(", check))
      << "the server context must take its adapter from the pool";
  EXPECT_EQ(GoogleString::npos, cc.find("make_unique<DaemonAdapter>"))
      << "a per-virtual-host adapter opens one volume handle per host";
  EXPECT_EQ(GoogleString::npos, cc.find("StartupCheck()==", check))
      << "the pool runs the check once per pair; the context reuses it";
  // A shared adapter keeps the handler of the first host that asked for its
  // pair.  That moves no message only while every host logs through the
  // factory's one handler; a per-host handler would need its own design.
  EXPECT_EQ(1, CountSubstring(cc, "set_message_handler("));
  EXPECT_NE(GoogleString::npos,
            cc.find("set_message_handler(apache_factory_->message_handler());"))
      << "virtual hosts no longer share the factory's message handler";
  // Shared means the handle is too: closing it would close it for every host.
  EXPECT_EQ(0, CountSubstring(cc, "CloseRecordCache("));

  // One pool per post-config pass, so a graceful restart or re-read checks
  // its configuration afresh rather than reusing an earlier verdict.
  const GoogleString mod =
      flatten(ReadSource("pagespeed/apache/mod_instaweb.cc"));
  const size_t post_config = mod.find("intpagespeed_post_config(");
  ASSERT_NE(GoogleString::npos, post_config)
      << "the post-config hook has been renamed; this pin needs updating";
  const size_t pool =
      mod.find("DaemonAdapterPooldaemon_adapter_pool;", post_config);
  ASSERT_NE(GoogleString::npos, pool)
      << "post-config no longer builds its own adapter pool";
  const size_t use =
      mod.find("RunDaemonStartupCheck(&daemon_adapter_pool)", post_config);
  ASSERT_NE(GoogleString::npos, use)
      << "the startup check is not given the pass's pool";
  EXPECT_LT(pool, use);
  EXPECT_EQ(1, CountSubstring(mod, "DaemonAdapterPooldaemon_adapter_pool;"))
      << "an adapter pool that outlives the pass would carry verdicts over";
  EXPECT_EQ(0, CountSubstring(mod, "CloseRecordCache("));
}

// A directive that is both in the hand-written command table and produced by
// the generated loop (any option with help text) is registered twice with
// Apache, so a deprecated one printed its warning twice.  Each name must come
// from exactly one of the two.
TEST_F(DaemonSeamTest, NoDirectiveIsRegisteredByBothCommandTables) {
  // The hand-written table is the one mod_instaweb.cc builds its command_rec
  // array from (apache_directive_table.h).
  using namespace apache_directive;  // NOLINT(build/namespaces)
  std::set<std::string> hand_written;
#define PAGESPEED_SEAM_NAME(kind, name, help) hand_written.insert(name);
  PAGESPEED_APACHE_DIRECTIVE_TABLE(PAGESPEED_SEAM_NAME)
#undef PAGESPEED_SEAM_NAME
  ASSERT_GT(hand_written.size(), 10u) << "the table is unexpectedly small";

  // Refcounted, so safe next to other tests in this binary that do the same.
  ApacheConfig::Initialize();
  {
    ApacheConfig config("seam_duplicate_check", nullptr);
    for (const RewriteOptions::OptionBase* option : config.all_options()) {
      if (option->help_text() == nullptr) {
        continue;
      }
      const std::string name = StrCat("ModPagespeed", option->option_name());
      EXPECT_EQ(0u, hand_written.count(name))
          << name << " is in the hand-written table and also registered from "
          << "the option's help text; Apache would register it twice";
    }
    const RewriteOptions::Properties* deprecated =
        RewriteOptions::deprecated_properties();
    ASSERT_NE(nullptr, deprecated);
    for (int i = 0, n = deprecated->size(); i < n; ++i) {
      const std::string name =
          StrCat("ModPagespeed", deprecated->property(i)->option_name());
      EXPECT_EQ(0u, hand_written.count(name))
          << name << " is in the hand-written table and also a deprecated "
          << "property; Apache would register it twice";
    }
  }
  ApacheConfig::Terminate();
}

// A path rule inside <ModPagespeedIf> would hold only for that branch's
// requests, leaving the path cacheable on the other: the directive is
// refused there (at every nesting depth, since the walk recurses), with an
// error naming where to write it.
TEST_F(DaemonSeamTest, PolicyRuleIsRefusedInsideModPagespeedIf) {
  EXPECT_STREQ(apache_directive::kConditionalPolicyError,
               apache_directive::ConditionalDirectiveRefusal(
                   "ModPagespeedDaemonHtmlCachePolicy"));
  EXPECT_STREQ(apache_directive::kConditionalPolicyError,
               apache_directive::ConditionalDirectiveRefusal(
                   "modpagespeeddaemonhtmlcachepolicy"));
  EXPECT_EQ(nullptr, apache_directive::ConditionalDirectiveRefusal(
                         "ModPagespeedEnableFilters"));
  EXPECT_EQ(nullptr, apache_directive::ConditionalDirectiveRefusal(
                         "ModPagespeedDaemonHtmlCacheServeScope"));

  const GoogleString mod = ReadSource("pagespeed/apache/mod_instaweb.cc");
  const size_t walk = mod.find("static const char* ProcessParsedScope(");
  ASSERT_NE(GoogleString::npos, walk)
      << "the <ModPagespeedIf> walk has been renamed; this pin needs updating";
  const size_t loop = mod.find("for (ap_directive_t* cur = root;", walk);
  const size_t refusal =
      mod.find("ConditionalDirectiveRefusal(directive)", walk);
  const size_t recurse = mod.find("ProcessParsedScope(server_context", loop);
  ASSERT_NE(GoogleString::npos, loop);
  ASSERT_NE(GoogleString::npos, refusal)
      << "the <ModPagespeedIf> walk no longer refuses path rules";
  ASSERT_NE(GoogleString::npos, recurse);
  EXPECT_LT(loop, refusal);
  EXPECT_LT(refusal, recurse);
}

}  // namespace
}  // namespace net_instaweb

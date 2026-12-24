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

// The daemon-side in-place recorder, driven the way a server drives it.
//
// The gate's rules are asserted next door, over a struct. This suite asserts
// the SEAM: that a real ResponseHeaders is turned into that struct correctly,
// that the checks which happen before the gate happen at all, and that the
// object survives its own lifecycle. Every one of those is a place where a
// rule can be perfectly implemented and still never run.
//
// Nothing is mocked below the recorder. The peer is the real client library
// bound through the real loader against the real stand-in, the headers are
// real ResponseHeaders with ComputeCaching() called on them, and the
// lifecycle is the one the server's output filters drive -- including the
// self-delete, which is why the outcome is read from a sink the test owns
// rather than from the object.

#include "pagespeed/system/daemon_ipro_recorder.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/option_context.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_purge_check.h"
#include "pagespeed/system/daemon_record_arm.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/http/unknown_headers_field.h"
#include "test/pagespeed/system/recording_daemon_abi.h"

namespace net_instaweb {

namespace {

const char kBody[] = "body{color:red}";
// The first ten bytes of a gzip stream: what the gzip magic-byte backstop
// sniffs for, and meaningless as CSS. Embedded NULs, so it is never handed
// anywhere as a NUL-terminated string.
const char kGzipBody[] = "\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03";
// The site of the block that admitted the request, sha256("site-test").
const char kSite[] =
    "2007f4b98af3e43f6c81272c8606ea77a35978dd7a5c0ee623f15036edac5831";

class DaemonIproRecorderTest : public testing::Test {
 public:
  DaemonIproRecorderTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(new NullMutex, 1000 * Timer::kSecondMs) {
    RewriteOptions::Initialize();
  }
  ~DaemonIproRecorderTest() override { RewriteOptions::Terminate(); }

 protected:
  void SetUp() override {
    log_path_ = StrCat(GTestTempDir(), "/daemon_recorder_calls.log");
    remove(log_path_.c_str());
    setenv("PS_STUB_LOG", log_path_.c_str(), 1);

    GoogleString error;
    abi_.reset(LoadDaemonAbi(
        StrCat(GTestSrcDir(), "/test/pagespeed/system/libdaemon_stub.so"),
        &error));
    ASSERT_TRUE(abi_ != nullptr) << error;

    RewriteOptions options(thread_system_.get());
    ASSERT_EQ(OptionContextStatus::kOk,
              OptionContext::Compute(options, &request_.option_context,
                                     &request_.option_signature));
    request_.url = "/a/style.css";
    request_.hostname = "example.com";
    request_.scheme = "http";
    request_.site = kSite;
    request_.accept = "text/css,*/*";
    request_.user_agent = "Mozilla/5.0";
    request_.accept_encoding = "gzip";
    // The ordinary case: no cookie, no authorization.
    request_.request_properties =
        RequestHeaders::Properties(false, false, false);
  }

  void TearDown() override { unsetenv("PS_STUB_LOG"); }

  GoogleString CallLog() const {
    FILE* f = fopen(log_path_.c_str(), "r");
    if (f == nullptr) {
      return GoogleString();
    }
    GoogleString out;
    char buffer[4096];
    size_t n = 0;
    while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) {
      out.append(buffer, n);
    }
    fclose(f);
    return out;
  }

  // A response every check accepts, so each case can vary exactly one thing.
  void MakeOkHeaders(ResponseHeaders* headers) {
    headers->set_major_version(1);
    headers->set_minor_version(1);
    headers->SetStatusAndReason(HttpStatus::kOK);
    headers->Add(HttpAttributes::kContentType, "text/css");
    headers->Add(HttpAttributes::kCacheControl, "max-age=600, public");
    headers->Add(HttpAttributes::kEtag, "\"abc\"");
    headers->SetDate(timer_.NowMs());
    headers->ComputeCaching();
  }

  // Builds a recorder, streams `body` through it, and hands it the final
  // headers -- which destroys it. Returns what it did.
  //
  // `cache` is a non-null token: the recorder passes it straight to the peer
  // and the stand-in does not dereference it, so this exercises the real
  // call path without a real volume.
  DaemonRecordOutcome Run(ResponseHeaders* headers, StringPiece body,
                          bool entire_response_received = true,
                          const HttpOptions* http_options = nullptr,
                          ResponseHeaders* preliminary = nullptr,
                          const char* saved_cache_control = nullptr,
                          RewriteStats* stats = nullptr) {
    HttpOptions defaults = kDefaultHttpOptionsForTests;
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        http_options == nullptr ? defaults : *http_options, &timer_, handler_,
        stats);
    recorder->set_outcome_sink_for_testing(&outcome);
    if (origin_headers_ != nullptr) {
      recorder->SetOriginHeaders(
          std::make_unique<ResponseHeaders>(*origin_headers_));
    }
    if (preliminary != nullptr) {
      recorder->ConsiderResponseHeaders(IproRecorder::kPreliminaryHeaders,
                                        preliminary);
    }
    if (saved_cache_control != nullptr) {
      recorder->SaveCacheControl(saved_cache_control);
    }
    if (origin_caching_ != nullptr) {
      recorder->SetOriginCachingHeaders(*origin_caching_);
    }
    recorder->Write(body, nullptr);
    recorder->DoneAndSetHeaders(headers, entire_response_received);
    return outcome;
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  std::unique_ptr<DaemonAbi> abi_;
  DaemonRecordRequest request_;
  GoogleString log_path_;
  int cache_token_ = 0;
  // When set, handed to each recorder Run builds as the origin's caching
  // headers.  Borrowed.
  const ResponseHeaders* origin_caching_ = nullptr;
  // When set, handed to each recorder as every header of the origin. Borrowed.
  const ResponseHeaders* origin_headers_ = nullptr;
  MessageHandler* handler_ = nullptr;
};

// --- the ordinary path ------------------------------------------------------

TEST_F(DaemonIproRecorderTest, RecordsAndNotifiesAnEligibleResponse) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);

  EXPECT_TRUE(outcome.done);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kStoreAndNotify, outcome.verdict);
  EXPECT_TRUE(outcome.stored);
  EXPECT_TRUE(outcome.notified);

  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("alternate_id=12")) << log;
  EXPECT_NE(GoogleString::npos,
            log.find(StrCat("bytes=",
                            IntegerToString(static_cast<int>(strlen(kBody))))))
      << log;
  EXPECT_NE(GoogleString::npos, log.find("etag=\"abc\"")) << log;
  EXPECT_NE(GoogleString::npos, log.find("notify ")) << log;
}

TEST_F(DaemonIproRecorderTest, TheRecorderDeletesItself) {
  const int64 before = DaemonIproRecorder::num_constructed();
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  Run(&headers, kBody);
  // Construction is counted, which is what the seam pins are written against.
  // That the object is GONE is what the leak checker asserts on every run of
  // this suite; this is the half that can be stated here.
  EXPECT_EQ(before + 1, DaemonIproRecorder::num_constructed());
}

// --- BLOCKER 1's regression: the joined Vary must outlive the join ---------

TEST_F(DaemonIproRecorderTest, RepeatedVaryLinesAreJoinedAndSurviveTheCall) {
  // Two `Vary: Accept-Encoding` lines are an ordinary result of two modules
  // each adding one. Joined they are 30 bytes -- past any small-string buffer
  // -- so a joined value held only for the duration of the assignment is read
  // after it is freed. Both axes are allowed, so a CORRECT implementation
  // stores; an implementation that reads freed storage produces whatever was
  // in it, which is why this asserts the outcome rather than the bytes.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kStoreAndNotify, outcome.verdict);
  EXPECT_TRUE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, AVaryTheSharedKeyCannotSeparateIsRefused) {
  // A second line carrying another axis refuses the whole response even
  // though the first line is fine; the module refuses it before the peer is
  // asked. Asking per line would have admitted it.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  headers.Add(HttpAttributes::kVary, "X-Tenant");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
}

// --- BLOCKER 2's regression: the status gate -------------------------------

TEST_F(DaemonIproRecorderTest, ARedirectIsNeverRecordedAsTheOriginal) {
  // A 301 is a CACHEABLE resource status in this module, so without an
  // explicit 200 check it reaches the gate, passes every rule there -- none
  // of which is about status -- and its body is stored as the durable
  // ORIGINAL for the resource's URL, with no Location anywhere in the entry.
  // The serving side would then hand that out as the resource.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.SetStatusAndReason(HttpStatus::kMovedPermanently);
  headers.Add(HttpAttributes::kLocation, "http://example.com/b/style.css");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, "");
  EXPECT_FALSE(outcome.gate_ran)
      << "a redirect reached the record gate; the status check is missing";
  EXPECT_FALSE(outcome.stored);
  EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
}

TEST_F(DaemonIproRecorderTest, AnErrorStatusIsNeverRecorded) {
  for (int status : {HttpStatus::kNotFound, HttpStatus::kInternalServerError}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.SetStatusAndReason(static_cast<HttpStatus::Code>(status));
    headers.ComputeCaching();
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_FALSE(outcome.gate_ran) << status;
    EXPECT_FALSE(outcome.stored) << status;
  }
}

TEST_F(DaemonIproRecorderTest, ATransientNonTwoHundredIsNeverRecorded) {
  // 304 and 206 are not errors and are not the resource either.
  for (int status : {304, 206}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.SetStatusAndReason(static_cast<HttpStatus::Code>(status));
    headers.ComputeCaching();
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_FALSE(outcome.gate_ran) << status;
    EXPECT_FALSE(outcome.stored) << status;
  }
}

// --- BLOCKER 3's regression: authorization ---------------------------------

TEST_F(DaemonIproRecorderTest, AnAuthorizedRequestIsNotPutInTheSharedCache) {
  // The cache is shared across every virtual host on the server. A response
  // to a request that carried Authorization may only go in it if the origin
  // said `public`; anything less and the next user's request can reach it.
  //
  // This is exactly the case a default-constructed properties value gets
  // wrong: it assumes no authorization, which is the permissive answer.
  request_.request_properties =
      RequestHeaders::Properties(false, false, true /* auth */);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);  // max-age=600, public
  headers.Replace(HttpAttributes::kCacheControl, "max-age=300");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_FALSE(outcome.gate_ran)
      << "an authenticated request's response reached the record gate";
  EXPECT_FALSE(outcome.stored);
  EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
}

TEST_F(DaemonIproRecorderTest, AnAuthorizedRequestMarkedPublicIsRecorded) {
  // The other half, so the case above is a rule and not a blanket refusal.
  request_.request_properties = RequestHeaders::Properties(false, false, true);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_TRUE(outcome.stored);
}

// --- a cookie on the request: handed over only when the origin allows -----

TEST_F(DaemonIproRecorderTest, ACookieRequestsUnmarkedResponseIsNotHandedOver) {
  // The response the server produced for a visitor whose request carried a
  // cookie may be that visitor's own.  A stylesheet with only the implicit
  // lifetime is not marked shareable, so it never reaches the peer.
  for (const RequestHeaders::Properties& cookie :
       {RequestHeaders::Properties(true, false, false),
        RequestHeaders::Properties(false, true, false)}) {
    request_.request_properties = cookie;
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.RemoveAll(HttpAttributes::kCacheControl);
    headers.ComputeCaching();
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_FALSE(outcome.gate_ran);
    EXPECT_FALSE(outcome.stored);
    EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
  }

  // The same response for a request without a cookie gets past this module.
  request_.request_properties = RequestHeaders::Properties(false, false, false);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.RemoveAll(HttpAttributes::kCacheControl);
  headers.ComputeCaching();
  EXPECT_TRUE(Run(&headers, kBody).gate_ran);
}

TEST_F(DaemonIproRecorderTest, ACookieRequestsMarkedResponseIsHandedOver) {
  // The control: a response the origin marked shareable is handed over for a
  // cookie-bearing request as for any other.
  request_.request_properties = RequestHeaders::Properties(true, false, false);
  for (const char* cache_control :
       {"max-age=600, public", "max-age=600, s-maxage=600"}) {
    SCOPED_TRACE(cache_control);
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Replace(HttpAttributes::kCacheControl, cache_control);
    headers.ComputeCaching();
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_TRUE(outcome.gate_ran);
    EXPECT_TRUE(outcome.stored);
  }
}

TEST_F(DaemonIproRecorderTest, StoreDecisionUsesTheSavedCacheControl) {
  // Judged without the in-place s-maxage: a response with only the implicit
  // lifetime, to a request with a cookie, is not handed over.
  request_.request_properties = RequestHeaders::Properties(true, false, false);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Replace(HttpAttributes::kCacheControl, "s-maxage=10");
  headers.ComputeCaching();
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, "");
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, AResponseThatSetsACookieIsNotHandedOver) {
  // A response that sets a cookie is not handed over, however it is marked.
  request_.request_properties = RequestHeaders::Properties(false, false, false);
  for (const char* name :
       {HttpAttributes::kSetCookie, HttpAttributes::kSetCookie2}) {
    SCOPED_TRACE(name);
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Replace(HttpAttributes::kCacheControl, "max-age=600, public");
    headers.Add(name, "session=1");
    headers.ComputeCaching();
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_FALSE(outcome.gate_ran);
    EXPECT_FALSE(outcome.stored);
    EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
  }
}

// --- the recorded response is one client's: Vary beyond encoding refuses --

TEST_F(DaemonIproRecorderTest, AVaryBeyondEncodingIsRefusedBeforeThePeer) {
  // The recorder captures the response the server produced for one client's
  // request, with that client's Accept, Origin and User-Agent, and the peer
  // keeps one original per URL.  So a response that varies on any request
  // header but Accept-Encoding is refused module-side, whatever RespectVary
  // says -- including the axes the peer itself would accept.
  HttpOptions respect = kDefaultHttpOptionsForTests;
  respect.respect_vary = true;
  for (const HttpOptions* options :
       {static_cast<const HttpOptions*>(nullptr),
        static_cast<const HttpOptions*>(&respect)}) {
    for (const char* vary : {"Accept", "User-Agent", "Save-Data", "Origin",
                             "Accept-Language", "accept"}) {
      SCOPED_TRACE(StrCat(vary, options == nullptr ? " default" : " respect"));
      ResponseHeaders headers;
      MakeOkHeaders(&headers);
      headers.Add(HttpAttributes::kVary, vary);
      headers.ComputeCaching();
      const DaemonRecordOutcome outcome = Run(&headers, kBody, true, options);
      EXPECT_FALSE(outcome.gate_ran);
      EXPECT_FALSE(outcome.stored);
    }
  }
}

TEST_F(DaemonIproRecorderTest, TheModuleIsStricterOnSomeAxesAndThatIsFine) {
  // The other direction of strictest-of-both, stated so the rule does not
  // read as "the peer always decides". On these the module refuses first and
  // the peer is never consulted.
  for (const char* vary : {"*", "Cookie"}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Add(HttpAttributes::kVary, vary);
    headers.ComputeCaching();
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_FALSE(outcome.gate_ran) << vary;
    EXPECT_FALSE(outcome.stored) << vary;
  }
}

TEST_F(DaemonIproRecorderTest, ARepeatedVaryIsClassifiedAsOneListHereToo) {
  // The join is load-bearing for the refusal: `Accept` arriving on its own
  // line, after an `Accept-Encoding` line, still varies on the request.  A
  // per-line classification that stopped at the first line would store it.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAccept);
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, AnOrdinaryResponseReachesThePeerUnmarked) {
  // The other direction, on the same path: the marker is not something this
  // module puts on everything it records.  Without this the two cases above
  // would pass equally well against an implementation that stamps
  // unconditionally, which is the same wrong answer with the opposite sign --
  // it would tell the optimizer to leave every recorded original alone.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find(" flags=0")) << log;
}

// --- rule 6: the header set the seam actually hands the gate ---------------

TEST_F(DaemonIproRecorderTest, AnUnreproducibleHeaderReachesThePeerMarked) {
  // The end of the seam for the rule-6 stamp, and the half the gate's own
  // suite cannot cover: the gate is handed a header LIST, and nothing else in
  // the tree checks that the list a real ResponseHeaders produces is the whole
  // response.  A seam that gathered only the headers it already had names for
  // would pass every gate test and mark nothing.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add("X-Custom", "1");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  ASSERT_TRUE(outcome.gate_ran);
  EXPECT_TRUE(outcome.stored);
  // STORED AND NOTIFIED, marked: the bit is a statement, not a refusal.
  EXPECT_TRUE(outcome.notified);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find(" flags=8")) << log;
}

TEST_F(DaemonIproRecorderTest, TheOrdinaryResponseTheSeamBuildsIsNotMarked) {
  // The non-vacuity half, and it is not decoration: `MakeOkHeaders` produces a
  // `Date` line, and `Date` is stamped per response by whatever serves the
  // request rather than reproduced from an entry.  Without the ignore set the
  // rule marks EVERY response -- in-place optimization off, everywhere, for a
  // rule about custom headers.  This case is what stands between that and a
  // silent, total regression.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find(" flags=0")) << log;
}

TEST_F(DaemonIproRecorderTest, ARewrittenCacheControlDoesNotMoveTheRuleSix) {
  // The one header the seam can hand the gate that the ORIGIN did not send is
  // a `Cache-Control` the serving path rewrote -- the case SaveCacheControl
  // exists for.  It must not move this verdict, and it cannot: the field is in
  // the reproducible set whatever its value.  Pinned because "the list is the
  // final headers, not the origin's" is the kind of detail that turns into a
  // marked-everything regression the first time someone attaches a header
  // filter to this substrate.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, "max-age=300");
  ASSERT_TRUE(outcome.stored);
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=0")) << CallLog();
}

TEST_F(DaemonIproRecorderTest, AFinalizedDefaultResponseIsNotMarked) {
  // THE REALISTIC CASE, at the seam rather than at the predicate.  What
  // reaches the gate here is what the SERVER finalized, and on a default
  // deployment a static resource carries rather more than the three fields a
  // synthetic fixture uses.  `Accept-Ranges` in particular rides on
  // essentially every one of them: if it marked, the substrate would be off
  // for every resource on every server, and every other test in this file
  // would still pass.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kServer, "Apache/2.4.58 (Ubuntu)");
  headers.Add("Accept-Ranges", "bytes");
  headers.Add(HttpAttributes::kLastModified, "Sun, 09 Aug 2026 12:00:00 GMT");
  headers.Add(HttpAttributes::kExpires, "Mon, 10 Aug 2026 00:10:00 GMT");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  ASSERT_TRUE(outcome.gate_ran);
  ASSERT_TRUE(outcome.stored);
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=0")) << CallLog();
}

TEST_F(DaemonIproRecorderTest, AnOriginBehindAProxyIsNotMarked) {
  // `Age` is the other name that would take a whole class of deployment to
  // zero: every response through a caching proxy or CDN carries one, and it is
  // superseded on the way out rather than lost -- this substrate computes its
  // own `Age` from the entry on every serve.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kAge, "312");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  ASSERT_TRUE(outcome.gate_ran);
  ASSERT_TRUE(outcome.stored);
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=0")) << CallLog();
}

TEST_F(DaemonIproRecorderTest, ASiteWideConfiguredHeaderIsMarkedAtTheSeamToo) {
  // The false positive, at the seam: a site-wide directive's header is
  // indistinguishable here from an origin header for this URL alone, so it
  // marks. Pinned so the cost of the coarse reading is visible where the
  // finalized-headers fact is established rather than only where the predicate
  // is declared.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add("Strict-Transport-Security", "max-age=31536000");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  ASSERT_TRUE(outcome.gate_ran);
  EXPECT_TRUE(outcome.stored);
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=8")) << CallLog();
}

TEST_F(DaemonIproRecorderTest, AHeaderTheOriginDidNotSendIsNotMarked) {
  ResponseHeaders origin;
  MakeOkHeaders(&origin);
  origin_headers_ = &origin;
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add("Strict-Transport-Security", "max-age=31536000");
  headers.ComputeCaching();
  ASSERT_TRUE(Run(&headers, kBody).stored);
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=0")) << CallLog();
}

TEST_F(DaemonIproRecorderTest, AnIncompleteOriginListMarks) {
  ResponseHeaders origin;
  MakeOkHeaders(&origin);
  origin.MarkHeadersOverflowed();
  origin_headers_ = &origin;
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add("Strict-Transport-Security", "max-age=31536000");
  headers.ComputeCaching();
  ASSERT_TRUE(Run(&headers, kBody).stored);
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=8")) << CallLog();
}

TEST_F(DaemonIproRecorderTest, AHeaderOfTheOriginMarksAndIsReportedOnce) {
  DaemonIproRecorder::ClearReportedHeadersForTesting();
  MockMessageHandler handler(new NullMutex);
  handler_ = &handler;
  auto run = [this](StringPiece name, bool with_origin) {
    ResponseHeaders origin;
    MakeOkHeaders(&origin);
    origin.Add(name, "1");
    origin_headers_ = with_origin ? &origin : nullptr;
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Add(name, "1");
    headers.ComputeCaching();
    EXPECT_TRUE(Run(&headers, kBody).stored);
    origin_headers_ = nullptr;
  };
  // A seam that cannot tell whose header it is reports nothing.
  run("X-Own", false);
  EXPECT_EQ(0, handler.MessagesOfType(kWarning));
  run("X-Own", true);
  run("x-own", true);
  EXPECT_EQ(1, handler.MessagesOfType(kWarning));
  EXPECT_NE(GoogleString::npos, CallLog().find(" flags=8")) << CallLog();
  EXPECT_EQ(GoogleString::npos, CallLog().find(" flags=0")) << CallLog();
  for (int i = 0; i < 2 * DaemonIproRecorder::kMaxReportedHeaders; ++i) {
    run(StrCat("X-Own-", IntegerToString(i)), true);
  }
  EXPECT_EQ(DaemonIproRecorder::kMaxReportedHeaders,
            handler.MessagesOfType(kWarning));
  DaemonIproRecorder::ClearReportedHeadersForTesting();
}

// --- the rest of the seam ---------------------------------------------------

TEST_F(DaemonIproRecorderTest, TheOriginsCacheControlIsRecordedNotOurs) {
  // The serving path may rewrite Cache-Control before the final headers are
  // seen. SaveCacheControl is how the ORIGIN's value reaches the recorder,
  // and recording the rewritten one would file our own answer as the
  // origin's.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Replace(HttpAttributes::kCacheControl,
                  "max-age=600, public, s-maxage=10");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, "max-age=600, public");
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("max_age=600")) << log;
  EXPECT_NE(GoogleString::npos, log.find("s_maxage=0")) << log;
}

// --- the stricter of the origin's and the server's caching headers ---------
//
// The seam hands the recorder the caching headers as the origin sent them;
// the final headers carry the server's.  Storing needs both to allow it, for
// the shorter of the two lifetimes.

class DaemonIproRecorderOriginCachingTest : public DaemonIproRecorderTest {
 protected:
  // Final headers whose caching fields the server set: Cache-Control
  // `server_cache_control` (`max-age=3600` by default) and an Expires an
  // hour out, whatever the origin said.
  void MakeDirectiveHeaders(ResponseHeaders* headers,
                            StringPiece server_cache_control = "max-age=3600") {
    MakeOkHeaders(headers);
    headers->SetDateAndCaching(timer_.NowMs(), 3600 * Timer::kSecondMs);
    headers->Replace(HttpAttributes::kCacheControl, server_cache_control);
    headers->ComputeCaching();
  }

  DaemonRecordOutcome RunWithOrigin(
      StringPiece origin_cache_control,
      StringPiece server_cache_control = "max-age=3600") {
    ResponseHeaders origin;
    origin.Add(HttpAttributes::kCacheControl, origin_cache_control);
    origin_caching_ = &origin;
    ResponseHeaders headers;
    MakeDirectiveHeaders(&headers, server_cache_control);
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    origin_caching_ = nullptr;
    return outcome;
  }
};

TEST_F(DaemonIproRecorderOriginCachingTest,
       ThePremiseTheDirectiveAloneIsStored) {
  // Without the origin's headers the final ones decide alone: the server's
  // field is all there is, and it allows storing.
  ResponseHeaders headers;
  MakeDirectiveHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.stored);
  EXPECT_NE(GoogleString::npos, CallLog().find("max_age=3600")) << CallLog();
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AnOriginPrivateResponseIsNotStored) {
  const DaemonRecordOutcome outcome = RunWithOrigin("private, max-age=600");
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  EXPECT_EQ(GoogleString::npos, CallLog().find("notify ")) << CallLog();
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AnOriginNoStoreResponseIsNotStored) {
  const DaemonRecordOutcome outcome = RunWithOrigin("no-store");
  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AnOriginPublicResponseIsStoredWithTheOriginsLifetime) {
  const DaemonRecordOutcome outcome = RunWithOrigin("public, max-age=600");
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("max_age=600")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("max_age=3600")) << log;
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AnOriginThatStatesNoCachingLeavesTheDirective) {
  // A static file states nothing about caching: the directive overrides
  // nothing, and it is the only lifetime there is.
  ResponseHeaders origin;
  origin.Add(HttpAttributes::kContentType, "text/css");
  origin_caching_ = &origin;
  ResponseHeaders headers;
  MakeDirectiveHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  origin_caching_ = nullptr;
  ASSERT_TRUE(outcome.stored);
  EXPECT_NE(GoogleString::npos, CallLog().find("max_age=3600")) << CallLog();
}

TEST_F(DaemonIproRecorderOriginCachingTest, TheOriginsHeadersOutrankASavedOne) {
  // A seam may save a Cache-Control it read after the directive acted.
  ResponseHeaders origin;
  origin.Add(HttpAttributes::kCacheControl, "private, max-age=600");
  origin_caching_ = &origin;
  ResponseHeaders headers;
  MakeDirectiveHeaders(&headers);
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, "max-age=3600");
  origin_caching_ = nullptr;
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       ACookieOnlyTheOriginSetStillRefuses) {
  // Also when only the origin's headers set the cookie.
  ResponseHeaders origin;
  origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
  origin.Add(HttpAttributes::kSetCookie, "session=1");
  origin_caching_ = &origin;
  ResponseHeaders headers;
  MakeDirectiveHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  origin_caching_ = nullptr;
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderOriginCachingTest, AVaryOnlyTheOriginSentStillCounts) {
  // The final headers' Vary is merged, never dropped, and the origin's is
  // added to it: a Vary: Cookie the server did not pass on still refuses.
  ResponseHeaders origin;
  origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
  origin.Add(HttpAttributes::kVary, "Cookie");
  origin_caching_ = &origin;
  ResponseHeaders headers;
  MakeDirectiveHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  origin_caching_ = nullptr;
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AServerNoStoreRefusesAnOriginPublicResponse) {
  const DaemonRecordOutcome outcome =
      RunWithOrigin("public, max-age=600", "no-store");
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  EXPECT_EQ(GoogleString::npos, CallLog().find("notify ")) << CallLog();
}

TEST_F(DaemonIproRecorderOriginCachingTest, TheShorterLifetimeIsStored) {
  const DaemonRecordOutcome outcome =
      RunWithOrigin("public, max-age=600", "max-age=60");
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("max_age=60 ")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("max_age=600 ")) << log;
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AServerLifetimeClampsAnOriginThatStatesNone) {
  // A storable origin with no lifetime would get the implicit one.
  const DaemonRecordOutcome outcome = RunWithOrigin("public", "max-age=60");
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("max_age=60 ")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("max_age=300 ")) << log;
}

TEST_F(DaemonIproRecorderOriginCachingTest,
       AnUnreadableServerLifetimeStillLimitsTheOrigins) {
  // A server lifetime that cannot be read still counts as the server's
  // statement, and it allows no lifetime at all: the origin's is not stored.
  ResponseHeaders origin;
  origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
  origin_caching_ = &origin;
  ResponseHeaders headers;
  MakeDirectiveHeaders(&headers);
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, "x-ext; max-age=60");
  origin_caching_ = nullptr;
  EXPECT_FALSE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_EQ(GoogleString::npos, log.find("max_age=")) << log;
}

TEST_F(DaemonIproRecorderTest, AnEncodedBodyIsNotTheOriginal) {
  // Decided from the PRELIMINARY headers, before the body is buffered: what
  // arrives after an upstream has encoded it is the encoded form, and storing
  // that as "the bytes the origin sent" is false in the one field the class
  // is about.
  ResponseHeaders preliminary;
  MakeOkHeaders(&preliminary);
  preliminary.Add(HttpAttributes::kContentEncoding, "gzip");
  preliminary.ComputeCaching();

  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, &preliminary);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, AStackedContentCodingIsNotTheOriginal) {
  // The same decision over a coding stated as a LIST: in one value, or one
  // coding per header line.  A repeated field is one list, and reading only
  // its first line -- or, as a single-value lookup does, none of them -- lets
  // a body in a coding the sniff below cannot catch through as the original.
  struct Case {
    std::vector<GoogleString> codings;
  } const cases[] = {
      {{"gzip, br"}},
      {{"gzip", "br"}},
      {{"br", "gzip"}},
      {{"identity", "br"}},
  };
  for (const Case& c : cases) {
    ResponseHeaders preliminary;
    MakeOkHeaders(&preliminary);
    for (const GoogleString& coding : c.codings) {
      preliminary.Add(HttpAttributes::kContentEncoding, coding);
    }
    preliminary.ComputeCaching();

    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    const DaemonRecordOutcome outcome =
        Run(&headers, kBody, true, nullptr, &preliminary);
    EXPECT_FALSE(outcome.gate_ran)
        << "Content-Encoding: " << JoinCollection(c.codings, " / ");
    EXPECT_FALSE(outcome.stored)
        << "Content-Encoding: " << JoinCollection(c.codings, " / ");
  }
}

TEST_F(DaemonIproRecorderTest,
       AStackedCodingOnHeadersTheCaptureNeverSawStillRefuses) {
  // The finalized-headers half of the same rule: a seam that never showed
  // preliminary headers hands the gate the finalized Content-Encoding, and a
  // coding stated one per header line must reach it as the whole list.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kContentEncoding, "gzip");
  headers.Add(HttpAttributes::kContentEncoding, "br");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
  EXPECT_STREQ(daemon_record_reason::kContentEncoded, outcome.reason);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, ACompressorAddedEncodingIsNotOnTheRecord) {
  // THE mod_deflate/mod_brotli SHAPE: the capture runs before the server's
  // compressor, so the preliminary headers carry no Content-Encoding while
  // the finalized ones do, with the compressor's `Vary: Accept-Encoding`
  // beside it.  The captured bytes are the origin's own uncompressed form, so
  // the record must carry no encoding: the gate refuses one as
  // content-encoded, which before the fix is exactly what happened to every
  // stylesheet and script a browser requested.
  ResponseHeaders preliminary;
  MakeOkHeaders(&preliminary);
  preliminary.ComputeCaching();

  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kContentEncoding, "gzip");
  headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, &preliminary);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kStoreAndNotify, outcome.verdict);
  EXPECT_TRUE(outcome.stored);
  EXPECT_TRUE(outcome.notified);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("write_original")) << log;
  // flags 0 alone: the entry is neither marked not-reproducible over the
  // compressor's header (bit 8; a marked entry is declined on every serve)
  // nor stated to vary on Accept (bit 4).
  EXPECT_NE(GoogleString::npos, log.find(" flags=0")) << log;
}

TEST_F(DaemonIproRecorderTest,
       AnEncodingOnHeadersTheCaptureNeverSawStillRefuses) {
  // The other half, so the case above is a rule and not a blanket drop: a
  // seam that never showed preliminary headers (the IIS shape, where the
  // headers are complete when the recorder first sees them) has no capture
  // encoding to compare against, so the finalized Content-Encoding stands and
  // the gate refuses rather than store encoded bytes as the original.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kContentEncoding, "gzip");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
  EXPECT_STREQ(daemon_record_reason::kContentEncoded, outcome.reason);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, AGzipBodyCapturedAsIdentityIsRefused) {
  // THE BLIND-SPOT SHAPE the capture-time headers alone cannot always close:
  // an origin that compressed its own output (a PHP or FastCGI script, a
  // pre-compressed file) can reach the capture with headers that state no
  // encoding -- the finalized Content-Encoding appears only later -- so the
  // gzip bytes would be buffered, stored as the identity original and served
  // as plain CSS. The same sniff the classic recorder makes of the body
  // refuses them here; brotli has no magic bytes and rides on the
  // capture-time headers instead, which is why the seams state the origin's
  // coding there rather than trusting this backstop alone.
  ResponseHeaders preliminary;
  MakeOkHeaders(&preliminary);
  preliminary.ComputeCaching();

  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Add(HttpAttributes::kContentEncoding, "gzip");
  headers.ComputeCaching();

  const DaemonRecordOutcome outcome =
      Run(&headers, StringPiece(kGzipBody, sizeof(kGzipBody) - 1), true,
          nullptr, &preliminary);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
  EXPECT_STREQ(daemon_record_reason::kContentEncoded, outcome.reason);
  EXPECT_FALSE(outcome.stored);
  EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
}

// brotli -q 11 of ".a { color: red }\n" repeated 20 times.
const unsigned char kBrotliBody[] = {0x1f, 0x67, 0x01, 0xf8, 0x1d, 0x87, 0xb1, 0xb3, 0xa5, 0x53, 0xca, 0x5f, 0x39, 0x32, 0x52, 0x0d, 0xe2, 0xa2, 0x23, 0xb7, 0xf6, 0xfa, 0x5a, 0x21, 0x8c, 0xac, 0x4c, 0xad, 0xc2, 0x5b, 0x85, 0x30, 0x85, 0xc4, 0x20, 0xe6, 0x27, 0x00};
// The same of ".x{color:red}", which brotli stores uncompressed.
const unsigned char kShortBrotliBody[] = {0x0f, 0x06, 0x80, 0x2e, 0x78, 0x7b, 0x63, 0x6f, 0x6c, 0x6f, 0x72, 0x3a, 0x72, 0x65, 0x64, 0x7d, 0x03};
// zstd -19 of the first.
const unsigned char kZstdBody[] = {0x28, 0xb5, 0x2f, 0xfd, 0x04, 0x68, 0xcd, 0x00, 0x00, 0x90, 0x2e, 0x61, 0x20, 0x7b, 0x20, 0x63, 0x6f, 0x6c, 0x6f, 0x72, 0x3a, 0x20, 0x72, 0x65, 0x64, 0x20, 0x7d, 0x0a, 0x01, 0x00, 0xa6, 0x4a, 0x9d, 0x61, 0x83, 0x15, 0x2c, 0x82};

template <size_t N>
StringPiece Bytes(const unsigned char (&bytes)[N]) {
  return StringPiece(reinterpret_cast<const char*>(bytes), N);
}

// A header rule can state the coding of a compressed file after the recorder
// has seen the headers: on Apache only the final headers have it, on IIS none
// that the recorder sees.  Neither body may be stored as the plain original.
TEST_F(DaemonIproRecorderTest, ACompressedBodyIsRefusedWhateverTheHeadersSay) {
  const struct {
    const char* coding;
    StringPiece body;
  } kCases[] = {{"br", Bytes(kBrotliBody)},
                {"br", Bytes(kShortBrotliBody)},
                {"zstd", Bytes(kZstdBody)},
                {"gzip", StringPiece(kGzipBody, sizeof(kGzipBody) - 1)}};
  for (const auto& c : kCases) {
    for (const char* type :
         {"text/css", "application/javascript", "image/svg+xml", "image/png"}) {
      for (bool preliminary_seen : {true, false}) {
        SCOPED_TRACE(StrCat(c.coding, " ", type,
                            preliminary_seen ? " Apache" : " IIS"));
        ResponseHeaders preliminary;
        MakeOkHeaders(&preliminary);
        preliminary.Replace(HttpAttributes::kContentType, type);
        preliminary.ComputeCaching();
        ResponseHeaders headers;
        headers.CopyFrom(preliminary);
        if (preliminary_seen) {
          headers.Add(HttpAttributes::kContentEncoding, c.coding);
          headers.ComputeCaching();
        }
        const DaemonRecordOutcome outcome =
            Run(&headers, c.body, true, nullptr,
                preliminary_seen ? &preliminary : nullptr);
        EXPECT_FALSE(outcome.stored);
        EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
        EXPECT_STREQ(daemon_record_reason::kContentEncoded, outcome.reason);
      }
    }
  }
  EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
}

TEST_F(DaemonIproRecorderTest, AFileNamedAsCompressedIsNotRecorded) {
  for (const char* url : {"/a/style.css.br", "/a/style.css.gz?v=1",
                          "/a/STYLE.CSS.ZST"}) {
    SCOPED_TRACE(url);
    request_.url = url;
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_FALSE(outcome.stored);
    EXPECT_STREQ(daemon_record_reason::kContentEncoded, outcome.reason);
  }
  for (const char* url : {"/a.br/style.css", "/a/style.br.css"}) {
    SCOPED_TRACE(url);
    request_.url = url;
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    EXPECT_TRUE(Run(&headers, kBody).stored);
  }
}

// Text in another character set, a script with a raw control character, and
// binary files, compressed by the server or not, are still recorded.
TEST_F(DaemonIproRecorderTest, OrdinaryBodiesAreStillRecorded) {
  const struct {
    const char* type;
    StringPiece body;
  } kCases[] = {
      {"text/css", "/* caf\xe9 */ a{b:c}"},
      {"text/css", "/* \x93quote\x94 */ a{b:c}"},
      {"text/css", StringPiece("\xff\xfe"
                               "a\0{\0}\0\xe9\0",
                               10)},
      {"application/javascript", "var x=\"\x01\""},
      {"image/png", "\x89PNG\r\n\x1a\n\xff\x01"},
      {"image/x-icon", StringPiece("\0\0\1\0\xff\x02", 6)},
      {"font/woff2", StringPiece("wOF2\0\1\0\0\xff", 9)}};
  for (const auto& c : kCases) {
    for (const char* coding : {"", "br"}) {
      SCOPED_TRACE(StrCat(c.type, " ", coding));
      ResponseHeaders preliminary;
      MakeOkHeaders(&preliminary);
      preliminary.Replace(HttpAttributes::kContentType, c.type);
      preliminary.ComputeCaching();
      ResponseHeaders headers;
      headers.CopyFrom(preliminary);
      if (*coding != '\0') {
        headers.Add(HttpAttributes::kContentEncoding, coding);
        headers.ComputeCaching();
      }
      EXPECT_TRUE(Run(&headers, c.body, true, nullptr, &preliminary).stored);
    }
  }
}

TEST_F(DaemonIproRecorderTest, ATruncatedResponseIsNotRecorded) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, false /* entire_response_received */);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, TheCapIsAppliedWhileTheBodyAccumulates) {
  // Not to a finished buffer: the point of a cap is not to hold 16 MB in
  // order to discover it was 16 MB. Written as many chunks so that the
  // decision has to be taken at the byte that crosses, and the buffer is
  // released rather than grown afterwards.
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  DaemonRecordOutcome outcome;
  HttpOptions defaults = kDefaultHttpOptionsForTests;
  DaemonIproRecorder* recorder =
      new DaemonIproRecorder(abi_.get(), &cache_token_, "/tmp/socket", request_,
                             defaults, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  const GoogleString chunk(1024 * 1024, 'x');
  for (int i = 0; i < 17; ++i) {
    EXPECT_TRUE(recorder->Write(chunk, nullptr));
  }
  recorder->DoneAndSetHeaders(&headers, true);

  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
  EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
}

TEST_F(DaemonIproRecorderTest, ARequestWithNoUsableContextStoresButIsSilent) {
  request_.option_context.clear();
  request_.option_signature.clear();
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_EQ(DaemonRecordVerdict::kStoreOnly, outcome.verdict);
  EXPECT_STREQ(daemon_record_reason::kNoOptionContext, outcome.reason);
  EXPECT_TRUE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  EXPECT_EQ(GoogleString::npos, CallLog().find("notify "));
}

TEST_F(DaemonIproRecorderTest, WithoutACacheTheGateIsNeverEvenConsulted) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  DaemonRecordOutcome outcome;
  HttpOptions defaults = kDefaultHttpOptionsForTests;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      abi_.get(), nullptr, "/tmp/socket", request_, defaults, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->Write(kBody, nullptr);
  recorder->DoneAndSetHeaders(&headers, true);
  EXPECT_TRUE(outcome.done);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_EQ(GoogleString::npos, CallLog().find("write_original"));
}

// --- the per-class fall-through split ---------------------------------------

TEST_F(DaemonIproRecorderTest, ARecordedFallthroughCountsItsContentClass) {
  // A recorded response is a daemon fall-through that came back from the
  // origin; the class is known for the first time here, from the origin's
  // own Content-Type.
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), &timer_);

  ResponseHeaders headers;
  MakeOkHeaders(&headers);  // Content-Type: text/css
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, nullptr, &rewrite_stats);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_fallthrough_css")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_fallthrough_js")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_fallthrough_image")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_served_css")->Get());
}

TEST_F(DaemonIproRecorderTest, AnImageFallthroughCountsItsContentClass) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), &timer_);

  ResponseHeaders headers;
  headers.set_major_version(1);
  headers.set_minor_version(1);
  headers.SetStatusAndReason(HttpStatus::kOK);
  headers.Add(HttpAttributes::kContentType, "image/png");
  headers.Add(HttpAttributes::kCacheControl, "max-age=600, public");
  headers.Add(HttpAttributes::kEtag, "\"abc\"");
  headers.SetDate(timer_.NowMs());
  headers.ComputeCaching();
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, nullptr, &rewrite_stats);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_fallthrough_image")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_fallthrough_css")->Get());
}

// --- HTML is never recorded -------

TEST_F(DaemonIproRecorderTest, HtmlIsNeverRecorded) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Replace(HttpAttributes::kContentType, "text/html");
  headers.ComputeCaching();
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
  EXPECT_STREQ(daemon_record_reason::kHtmlClassicChain, outcome.reason);
  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  const GoogleString log = CallLog();
  EXPECT_EQ(GoogleString::npos, log.find("write_original")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("notify ")) << log;
}

// HTML is decided from the headers: the body that follows -- for HTML, the
// rewritten page on its way to the client -- is never held in memory.
TEST_F(DaemonIproRecorderTest, HtmlIsDecidedAtTheHeadersAndNeverBuffered) {
  for (IproRecorder::HeadersKind kind :
       {IproRecorder::kPreliminaryHeaders, IproRecorder::kFullHeaders}) {
    remove(log_path_.c_str());
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Replace(HttpAttributes::kContentType, "text/html; charset=utf-8");
    headers.ComputeCaching();
    ResponseHeaders at_headers;
    at_headers.CopyFrom(headers);

    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->set_outcome_sink_for_testing(&outcome);
    recorder->ConsiderResponseHeaders(kind, &at_headers);
    recorder->Write("<html><body>", nullptr);
    recorder->Write("rewritten page</body></html>", nullptr);
    EXPECT_EQ(0u, recorder->buffered_bytes_for_testing()) << kind;
    EXPECT_FALSE(recorder->failed()) << kind;
    recorder->DoneAndSetHeaders(&headers, true);

    EXPECT_TRUE(outcome.done) << kind;
    EXPECT_FALSE(outcome.gate_ran) << kind;
    EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict) << kind;
    EXPECT_STREQ(daemon_record_reason::kHtmlClassicChain, outcome.reason)
        << kind;
    EXPECT_EQ(0u, outcome.notify_mask) << kind;
    EXPECT_FALSE(outcome.stored) << kind;
    EXPECT_FALSE(outcome.notified) << kind;
    const GoogleString log = CallLog();
    EXPECT_EQ(GoogleString::npos, log.find("write_original")) << log;
    EXPECT_EQ(GoogleString::npos, log.find("notify ")) << log;
  }
}

// Bytes already held when the headers turn out to be HTML are released.
TEST_F(DaemonIproRecorderTest, HtmlSeenAfterSomeBodyReleasesIt) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Replace(HttpAttributes::kContentType, "application/xhtml+xml");
  headers.ComputeCaching();
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder =
      new DaemonIproRecorder(abi_.get(), &cache_token_, "/tmp/socket", request_,
                             kDefaultHttpOptionsForTests, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->Write("<html>", nullptr);
  EXPECT_EQ(6u, recorder->buffered_bytes_for_testing());
  recorder->ConsiderResponseHeaders(IproRecorder::kFullHeaders, &headers);
  EXPECT_EQ(0u, recorder->buffered_bytes_for_testing());
  recorder->DoneAndSetHeaders(&headers, true);
  EXPECT_STREQ(daemon_record_reason::kHtmlClassicChain, outcome.reason);
  EXPECT_FALSE(outcome.stored);
}

// A resource is buffered exactly as before, whichever headers kind the seam
// offers, and recorded.
// Fail closed: headers that first said HTML decide the record even when the
// final headers name a resource type.  Nothing was buffered, so recording on
// the final type would store an empty or partial body as the original.
TEST_F(DaemonIproRecorderTest,
       HtmlAtTheHeadersStaysRefusedIfTheFinalTypeIsCss) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);  // Content-Type: text/css
  ResponseHeaders preliminary;
  preliminary.CopyFrom(headers);
  preliminary.Replace(HttpAttributes::kContentType, "text/html");
  preliminary.ComputeCaching();
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, &preliminary);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
  EXPECT_STREQ(daemon_record_reason::kHtmlClassicChain, outcome.reason);
  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  const GoogleString log = CallLog();
  EXPECT_EQ(GoogleString::npos, log.find("write_original")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("notify ")) << log;
}

TEST_F(DaemonIproRecorderTest, AResourceIsStillBufferedFromTheHeaders) {
  for (IproRecorder::HeadersKind kind :
       {IproRecorder::kPreliminaryHeaders, IproRecorder::kFullHeaders}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    ResponseHeaders at_headers;
    at_headers.CopyFrom(headers);
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->set_outcome_sink_for_testing(&outcome);
    recorder->ConsiderResponseHeaders(kind, &at_headers);
    recorder->Write(kBody, nullptr);
    EXPECT_EQ(sizeof(kBody) - 1, recorder->buffered_bytes_for_testing())
        << kind;
    recorder->DoneAndSetHeaders(&headers, true);
    EXPECT_TRUE(outcome.gate_ran) << kind;
    EXPECT_TRUE(outcome.stored) << kind;
    EXPECT_TRUE(outcome.notified) << kind;
  }
}

// wants_body() is what the seams read to stop per-byte work.  True for a
// resource the whole way through; false, without failing, for HTML from the
// headers and for a body past the cap; false for a failed recording.
TEST_F(DaemonIproRecorderTest, WantsTheBodyOnlyWhileItMayStillRecord) {
  {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    ResponseHeaders at_headers;
    at_headers.CopyFrom(headers);
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->set_outcome_sink_for_testing(&outcome);
    EXPECT_TRUE(recorder->wants_body());
    recorder->ConsiderResponseHeaders(IproRecorder::kPreliminaryHeaders,
                                      &at_headers);
    EXPECT_TRUE(recorder->wants_body());
    recorder->Write(kBody, nullptr);
    EXPECT_TRUE(recorder->wants_body());
    recorder->DoneAndSetHeaders(&headers, true);
    EXPECT_TRUE(outcome.stored);
  }
  for (IproRecorder::HeadersKind kind :
       {IproRecorder::kPreliminaryHeaders, IproRecorder::kFullHeaders}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Replace(HttpAttributes::kContentType, "text/html");
    headers.ComputeCaching();
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->set_outcome_sink_for_testing(&outcome);
    recorder->ConsiderResponseHeaders(kind, &headers);
    EXPECT_FALSE(recorder->wants_body()) << kind;
    EXPECT_FALSE(recorder->failed()) << kind;
    // Sticky: a later offer of other headers does not bring it back.
    ResponseHeaders css;
    MakeOkHeaders(&css);
    recorder->ConsiderResponseHeaders(kind, &css);
    EXPECT_FALSE(recorder->wants_body()) << kind;
    // Finished early and as incomplete, as a seam that stops feeding it
    // does: the outcome is the same as at the end of a whole body.
    recorder->DoneAndSetHeaders(&headers, false);
    EXPECT_STREQ(daemon_record_reason::kHtmlClassicChain, outcome.reason)
        << kind;
    EXPECT_FALSE(outcome.stored) << kind;
  }
  {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    // Exactly the cap is still kept; the byte past it is not.
    recorder->Write(GoogleString(kDaemonOriginalContentCapBytes, 'x'), nullptr);
    EXPECT_TRUE(recorder->wants_body());
    recorder->Write("x", nullptr);
    EXPECT_FALSE(recorder->wants_body());
    EXPECT_FALSE(recorder->failed());
    EXPECT_EQ(0u, recorder->buffered_bytes_for_testing());
    recorder->DoneAndSetHeaders(&headers, true);
  }
  {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Add(HttpAttributes::kContentEncoding, "gzip");
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->ConsiderResponseHeaders(IproRecorder::kPreliminaryHeaders,
                                      &headers);
    EXPECT_TRUE(recorder->failed());
    EXPECT_FALSE(recorder->wants_body());
    recorder->DoneAndSetHeaders(&headers, true);
  }
  {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->Fail();
    EXPECT_FALSE(recorder->wants_body());
    recorder->DoneAndSetHeaders(&headers, true);
  }
}

// A stated length over the cap is refused at the headers, before a seam
// reads any of the body; a stated length of exactly the cap is not.
TEST_F(DaemonIproRecorderTest, AStatedLengthOverTheCapIsRefusedAtTheHeaders) {
  for (IproRecorder::HeadersKind kind :
       {IproRecorder::kPreliminaryHeaders, IproRecorder::kFullHeaders}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.SetContentLength(kDaemonOriginalContentCapBytes + 1);
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->set_outcome_sink_for_testing(&outcome);
    EXPECT_TRUE(recorder->wants_body()) << kind;
    recorder->ConsiderResponseHeaders(kind, &headers);
    EXPECT_FALSE(recorder->wants_body()) << kind;
    EXPECT_FALSE(recorder->failed()) << kind;
    // Nothing offered afterwards is kept.
    recorder->Write(kBody, nullptr);
    EXPECT_EQ(0u, recorder->buffered_bytes_for_testing()) << kind;
    recorder->DoneAndSetHeaders(&headers, false);
    EXPECT_TRUE(outcome.done) << kind;
    EXPECT_FALSE(outcome.stored) << kind;
  }
  for (IproRecorder::HeadersKind kind :
       {IproRecorder::kPreliminaryHeaders, IproRecorder::kFullHeaders}) {
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.SetContentLength(kDaemonOriginalContentCapBytes);
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        abi_.get(), &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->ConsiderResponseHeaders(kind, &headers);
    EXPECT_TRUE(recorder->wants_body()) << kind;
    recorder->DoneAndSetHeaders(&headers, false);
  }
}

// The site is still judged first for HTML, and still counted.
TEST_F(DaemonIproRecorderTest, HtmlWithoutASiteIsStillCountedAsSuch) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), &timer_);
  request_.site = "";
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Replace(HttpAttributes::kContentType, "text/html");
  headers.ComputeCaching();
  ResponseHeaders preliminary;
  preliminary.CopyFrom(headers);
  const DaemonRecordOutcome outcome =
      Run(&headers, "<html></html>", true, nullptr, &preliminary, nullptr,
          &rewrite_stats);
  EXPECT_STREQ(daemon_record_reason::kNoSiteId, outcome.reason);
  EXPECT_EQ(1, rewrite_stats.daemon_record_declined_no_site()->Get());
  EXPECT_FALSE(outcome.stored);
}

TEST_F(DaemonIproRecorderTest, AStylesheetIsStillRecorded) {
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody);
  EXPECT_TRUE(outcome.stored);
  EXPECT_TRUE(outcome.notified);
}

TEST_F(DaemonIproRecorderTest, AResponseThatBreaksBeforeTheGateCountsNothing) {
  // A private response breaks out of DoneAndSetHeaders before the class is
  // classified; its fall-through stays only in the serve-time total.
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), &timer_);

  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  headers.Replace(HttpAttributes::kCacheControl, "max-age=600, private");
  headers.ComputeCaching();
  const DaemonRecordOutcome outcome =
      Run(&headers, kBody, true, nullptr, nullptr, nullptr, &rewrite_stats);
  EXPECT_FALSE(outcome.gate_ran);
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_fallthrough_css")->Get());
}

// --- the site ---------------------------------------------------------------

TEST_F(DaemonIproRecorderTest, ARequestWithoutASiteIsRecordedNowhere) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), &timer_);
  for (const char* site :
       {"", "not-a-site", "site:896d7b6145f1c83a9a4528fb99321bf8",
        "2007F4B98AF3E43F6C81272C8606EA77A35978DD7A5C0EE623F15036EDAC5831"}) {
    request_.site = site;
    RecordingDaemonAbi recording(abi_.get());
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        &recording, &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr, &rewrite_stats);
    recorder->set_outcome_sink_for_testing(&outcome);
    recorder->Write(kBody, nullptr);
    recorder->DoneAndSetHeaders(&headers, true);
    EXPECT_TRUE(outcome.done) << site;
    EXPECT_FALSE(outcome.gate_ran) << site;
    EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict) << site;
    EXPECT_STREQ(daemon_record_reason::kNoSiteId, outcome.reason) << site;
    EXPECT_FALSE(outcome.stored) << site;
    EXPECT_FALSE(outcome.notified) << site;
    EXPECT_EQ(0, recording.calls()) << site;
  }
  EXPECT_EQ(4, rewrite_stats.daemon_record_declined_no_site()->Get());
  EXPECT_EQ(GoogleString(), CallLog());
}

// The same, with headers offered first as every seam does: the only call
// that reaches the peer is the pure content-type classifier, made at the
// headers; nothing is written or sent.
TEST_F(DaemonIproRecorderTest,
       ARequestWithoutASiteOfferedHeadersOnlyClassifiesTheType) {
  request_.site = "";
  for (const char* content_type : {"text/css", "text/html"}) {
    RecordingDaemonAbi recording(abi_.get());
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    headers.Replace(HttpAttributes::kContentType, content_type);
    headers.ComputeCaching();
    ResponseHeaders preliminary;
    preliminary.CopyFrom(headers);
    DaemonRecordOutcome outcome;
    DaemonIproRecorder* recorder = new DaemonIproRecorder(
        &recording, &cache_token_, "/tmp/socket", request_,
        kDefaultHttpOptionsForTests, &timer_, nullptr);
    recorder->set_outcome_sink_for_testing(&outcome);
    recorder->ConsiderResponseHeaders(IproRecorder::kPreliminaryHeaders,
                                      &preliminary);
    EXPECT_EQ(1, recording.calls()) << content_type;
    recorder->Write(kBody, nullptr);
    recorder->DoneAndSetHeaders(&headers, true);
    EXPECT_FALSE(outcome.gate_ran) << content_type;
    EXPECT_STREQ(daemon_record_reason::kNoSiteId, outcome.reason)
        << content_type;
    EXPECT_FALSE(outcome.stored) << content_type;
    EXPECT_FALSE(outcome.notified) << content_type;
    EXPECT_EQ(1, recording.calls()) << content_type;
    EXPECT_TRUE(recording.notifies().empty()) << content_type;
  }
  EXPECT_EQ(GoogleString(), CallLog());
}

TEST_F(DaemonIproRecorderTest, TheWriteAndTheNotificationAreInTheSite) {
  RecordingDaemonAbi recording(abi_.get());
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      &recording, &cache_token_, "/tmp/socket", request_,
      kDefaultHttpOptionsForTests, &timer_, nullptr, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->Write(kBody, nullptr);
  recorder->DoneAndSetHeaders(&headers, true);
  ASSERT_TRUE(outcome.stored);
  ASSERT_TRUE(outcome.notified);
  ASSERT_EQ(1u, recording.sites().size());
  EXPECT_EQ(kSite, recording.sites()[0]);
  ASSERT_EQ(1u, recording.notifies().size());
  EXPECT_EQ(kSite, recording.notifies()[0].site);
  EXPECT_EQ(kPsNotifyFlagFromModule, recording.notifies()[0].notify_flags);
  EXPECT_EQ(0, recording.notifies()[0].agent_request);
}

// --- a cross-origin CORS request is not recorded ----------------------------

TEST_F(DaemonIproRecorderTest, AResponseToACorsRequestIsNotRecorded) {
  // The server's answer to a request carrying Origin is made for that
  // origin: an echoed Access-Control-Allow-Origin, or a "*" the origin sends
  // only to such requests, would replace the clean durable original with one
  // marked not reproducible, and every other request for the URL would then
  // be declined.  The serve arm never answers such a request, so it is not
  // recorded either, whatever its CORS headers say.
  request_.has_origin = true;
  for (const char* allow : {"", "*", "https://www.example.com"}) {
    SCOPED_TRACE(allow);
    remove(log_path_.c_str());
    ResponseHeaders headers;
    MakeOkHeaders(&headers);
    if (*allow != '\0') {
      headers.Add(HttpAttributes::kAccessControlAllowOrigin, allow);
      headers.ComputeCaching();
    }
    const DaemonRecordOutcome outcome = Run(&headers, kBody);
    EXPECT_TRUE(outcome.done);
    EXPECT_FALSE(outcome.gate_ran);
    EXPECT_EQ(DaemonRecordVerdict::kRefuse, outcome.verdict);
    EXPECT_STREQ(daemon_record_reason::kCorsRequest, outcome.reason);
    EXPECT_FALSE(outcome.stored);
    EXPECT_FALSE(outcome.notified);
    EXPECT_EQ(GoogleString(), CallLog());
  }
}

TEST_F(DaemonIproRecorderTest, AResponseToACorsRequestIsRecordedWithGuardOff) {
  request_.has_origin = true;
  HttpOptions guard_off = kDefaultHttpOptionsForTests;
  guard_off.ipro_cors_guard = false;
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  const DaemonRecordOutcome outcome = Run(&headers, kBody, true, &guard_off);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(DaemonRecordVerdict::kStoreAndNotify, outcome.verdict);
  EXPECT_TRUE(outcome.stored);
}

// --- a headers-message field this build does not know ----------------------

// The stored headers are a serialized message, and a newer release may add a
// field to it.  Headers read back from such an
// entry carry the field as bytes this build does not interpret.  What is
// handed to the peer is built from the named attributes one by one, so the
// field cannot travel with it: the peer is told exactly what it is told for
// the same headers without the field.
TEST_F(DaemonIproRecorderTest, AnUnknownHeadersFieldNeverReachesThePeer) {
  ResponseHeaders plain;
  MakeOkHeaders(&plain);
  const DaemonRecordOutcome plain_outcome = Run(&plain, kBody);
  ASSERT_TRUE(plain_outcome.stored);
  const GoogleString plain_log = CallLog();
  ASSERT_FALSE(plain_log.empty());
  remove(log_path_.c_str());

  ResponseHeaders with_field;
  MakeOkHeaders(&with_field);
  AttachUnknownField(&with_field);
  // The headers do carry it.
  ASSERT_TRUE(CarriesUnknownField(&with_field));

  const DaemonRecordOutcome outcome = Run(&with_field, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(plain_outcome.verdict, outcome.verdict);
  EXPECT_TRUE(outcome.stored);
  EXPECT_TRUE(outcome.notified);

  const GoogleString log = CallLog();
  EXPECT_EQ(GoogleString::npos, log.find(kUnknownHeadersFieldPayload)) << log;
  EXPECT_EQ(plain_log, log);
}

// The same for the size record, the field this build does define: headers
// that carry it produce exactly the calls that headers without it produce.
TEST_F(DaemonIproRecorderTest, TheSizeRecordNeverReachesThePeer) {
  ResponseHeaders plain;
  MakeOkHeaders(&plain);
  const DaemonRecordOutcome plain_outcome = Run(&plain, kBody);
  ASSERT_TRUE(plain_outcome.stored);
  const GoogleString plain_log = CallLog();
  ASSERT_FALSE(plain_log.empty());
  remove(log_path_.c_str());

  ResponseHeaders with_record;
  MakeOkHeaders(&with_record);
  AttachSizeRecord(&with_record);
  ASSERT_TRUE(CarriesSizeRecord(with_record));

  const DaemonRecordOutcome outcome = Run(&with_record, kBody);
  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_EQ(plain_outcome.verdict, outcome.verdict);
  EXPECT_TRUE(outcome.stored);
  EXPECT_TRUE(outcome.notified);
  EXPECT_EQ(plain_log, CallLog());
}

// The stored original is stamped from the start of its request, not from the
// end of its response: a response that takes 30 s to arrive is stored with
// the stamp its request started at.
TEST_F(DaemonIproRecorderTest, TheStoredOriginalCarriesTheRequestStart) {
  request_.request_start_ms = 990 * Timer::kSecondMs;
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      abi_.get(), &cache_token_, "/tmp/socket", request_,
      kDefaultHttpOptionsForTests, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->Write(kBody, nullptr);
  timer_.AdvanceMs(30 * Timer::kSecondMs);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  recorder->DoneAndSetHeaders(&headers, true);
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("cache_inserted_at=990 ")) << log;
}

// A seam that did not give the start stamps from the recorder's construction,
// which is still before the slow response arrived.
TEST_F(DaemonIproRecorderTest, NoRequestStartStampsFromConstruction) {
  ASSERT_EQ(0, request_.request_start_ms);
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      abi_.get(), &cache_token_, "/tmp/socket", request_,
      kDefaultHttpOptionsForTests, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->Write(kBody, nullptr);
  timer_.AdvanceMs(30 * Timer::kSecondMs);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  recorder->DoneAndSetHeaders(&headers, true);
  ASSERT_TRUE(outcome.stored);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("cache_inserted_at=1000 ")) << log;
}

// A purge check that covers every stamp at or before `purge_s`, from its
// `from_call`th question on (counted from 1).
class FakePurgeCheck : public DaemonPurgeCheck {
 public:
  bool Covers(StringPiece site, StringPiece scheme, StringPiece host_and_port,
              StringPiece path_and_query, uint32 stamp_s) override {
    ++calls;
    asked_site = GoogleString(site);
    asked = StrCat(scheme, "://", host_and_port, path_and_query);
    return calls >= from_call && purge_s >= 0 && stamp_s <= purge_s;
  }
  int64 purge_s = -1;
  int from_call = 1;
  int calls = 0;
  GoogleString asked;
  GoogleString asked_site;
};

// Counts the removals the recorder makes, and passes them on.
class RemoveCountingAbi : public RecordingDaemonAbi {
 public:
  explicit RemoveCountingAbi(const DaemonAbi* inner)
      : RecordingDaemonAbi(inner) {}
  int CacheRemoveSite(void* cache, const char* url, const char* host,
                      const char* scheme, const char* site) const override {
    removals.push_back(StrCat(scheme, " ", host, " ", url, " ", site));
    return RecordingDaemonAbi::CacheRemoveSite(cache, url, host, scheme, site);
  }
  mutable std::vector<GoogleString> removals;
};

// A purge noted after the request started and before its response ended:
// nothing is stored and the optimizer is not asked.
TEST_F(DaemonIproRecorderTest, APurgeWhileTheResponseIsInFlightStoresNothing) {
  request_.request_start_ms = 1000 * Timer::kSecondMs;
  FakePurgeCheck check;
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      abi_.get(), &cache_token_, "/tmp/socket", request_,
      kDefaultHttpOptionsForTests, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->set_purge_fence(&check);
  recorder->Write(kBody, nullptr);
  timer_.AdvanceMs(5 * Timer::kSecondMs);
  check.purge_s = 1003;
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  recorder->DoneAndSetHeaders(&headers, true);

  EXPECT_TRUE(outcome.gate_ran);
  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  EXPECT_STREQ(daemon_record_reason::kPurged, outcome.reason);
  EXPECT_EQ(1, check.calls);
  EXPECT_EQ("http://example.com/a/style.css", check.asked);
  EXPECT_EQ(kSite, check.asked_site);
  const GoogleString log = CallLog();
  EXPECT_EQ(GoogleString::npos, log.find("write_original")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("notify ")) << log;
}

// A purge noted while the entry was written: the entry is removed again, and
// the optimizer is not asked.
TEST_F(DaemonIproRecorderTest, APurgeDuringTheWriteRemovesTheEntry) {
  FakePurgeCheck check;
  check.purge_s = 1000;
  check.from_call = 2;
  RemoveCountingAbi abi(abi_.get());
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      &abi, &cache_token_, "/tmp/socket", request_, kDefaultHttpOptionsForTests,
      &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->set_purge_fence(&check);
  recorder->Write(kBody, nullptr);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  recorder->DoneAndSetHeaders(&headers, true);

  EXPECT_FALSE(outcome.stored);
  EXPECT_FALSE(outcome.notified);
  EXPECT_STREQ(daemon_record_reason::kPurged, outcome.reason);
  EXPECT_EQ(2, check.calls);
  ASSERT_EQ(1u, abi.removals.size());
  EXPECT_EQ(StrCat("http example.com /a/style.css ", kSite), abi.removals[0]);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("write_original")) << log;
  EXPECT_EQ(GoogleString::npos, log.find("notify ")) << log;
}

// A purge older than the request leaves the response stored and asked for.
TEST_F(DaemonIproRecorderTest, AnOlderPurgeStoresAndNotifies) {
  FakePurgeCheck check;
  check.purge_s = 999;
  DaemonRecordOutcome outcome;
  DaemonIproRecorder* recorder = new DaemonIproRecorder(
      abi_.get(), &cache_token_, "/tmp/socket", request_,
      kDefaultHttpOptionsForTests, &timer_, nullptr);
  recorder->set_outcome_sink_for_testing(&outcome);
  recorder->set_purge_fence(&check);
  recorder->Write(kBody, nullptr);
  ResponseHeaders headers;
  MakeOkHeaders(&headers);
  recorder->DoneAndSetHeaders(&headers, true);
  EXPECT_TRUE(outcome.stored);
  EXPECT_TRUE(outcome.notified);
  EXPECT_EQ(2, check.calls);
}

}  // namespace

}  // namespace net_instaweb

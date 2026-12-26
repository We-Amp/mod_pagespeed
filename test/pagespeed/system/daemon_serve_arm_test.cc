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

// The serve arm: which stored entry this module hands back for one request,
// and the response state that goes with it.
//
// THE PEER IS NOT MOCKED IN PROCESS, for the same reason the record arm's
// suite says so: every case binds the REAL client library through the REAL
// loader, against a shared object that reproduces the peer's published
// behaviour -- including the one behaviour this arm exists to work around.
// The stand-in's `read_best` skips the durable-originals class exactly as the
// peer's does, and its selector copies the peer's scoring arithmetic (the
// peer's deterministic tie-break is not modelled -- no case here scores a
// positive tie).
//
// THE SCORER PLAYS BOTH GENERATIONS OF THE PEER'S FORMAT DISQUALIFY AND BOTH
// ARE EXERCISED HERE, which is what changed when the peer landed its own format
// disqualify and made this module's disqualify defense in depth. The DEFAULT is
// the older scorer, deliberately: a stand-in that always disqualified would
// make the arm's own disqualify unreachable and every assertion over it green
// by construction. `PS_STUB_FORMAT_DISQUALIFY` switches to the current one, and
// the cases that set it pin what a real family now does -- an incompatible
// variant scores 0, the selection returns nothing rather than something
// undecodable, and the arm reaches the durable original by id. That shape is
// unobservable on the parity rig at this pin precisely because nothing there
// can any longer hand the module a format the request did not advertise.

#include "pagespeed/system/daemon_serve_arm.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

#include "net/instaweb/rewriter/public/option_context.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_file_purge_fence.h"
#include "pagespeed/system/daemon_purge_check.h"
#include "pagespeed/system/daemon_record_arm.h"
#include "pagespeed/system/siphash.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/fake_daemon_volume.h"
#include "test/pagespeed/system/recording_daemon_abi.h"

namespace net_instaweb {

namespace {

const char kUrl[] = "/a/photo.png";
const char kHost[] = "example.com";
const char kScheme[] = "http";
// The site of the block that admitted the request: the digest of its
// server-scope fragment, here sha256("site-test").
const char kSite[] =
    "2007f4b98af3e43f6c81272c8606ea77a35978dd7a5c0ee623f15036edac5831";

// The two requests every selection case is written against.  Both are
// desktop / 1x / identity; only the advertised image format differs, which
// is the axis the arm's disqualify is about.
const char kUaDesktop[] =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/126.0 Safari/537.36";

// Capability masks, in the peer's numbering: bits 0-1 format, 2-3 viewport,
// 4 density, 5 Save-Data, 6-7 encoding.  0x08 is desktop/original/identity.
constexpr uint32_t kMaskOriginalDesktop = 0x08;
constexpr uint32_t kMaskWebpDesktop = 0x09;
constexpr uint32_t kMaskAvifDesktop = 0x0A;

// A stylesheet URL, for the cases about the stored compressed copies: the
// optimizer writes those for stylesheets, scripts and SVG images.
const char kCssUrl[] = "/a/site.css";

class DaemonServeArmTest : public testing::Test {
 public:
  DaemonServeArmTest() : thread_system_(Platform::CreateThreadSystem()) {
    RewriteOptions::Initialize();
  }
  ~DaemonServeArmTest() override { RewriteOptions::Terminate(); }

 protected:
  void SetUp() override {
    log_path_ = StrCat(GTestTempDir(), "/daemon_serve_stub_calls.log");
    remove(log_path_.c_str());
    setenv("PS_STUB_LOG", log_path_.c_str(), 1);
    unsetenv("PS_STUB_ALTERNATES");
    unsetenv("PS_STUB_ORIGIN_ETAG");
    unsetenv("PS_STUB_ORIGIN_HASH_BYTE");
    unsetenv("PS_STUB_SERVE_STATS_ABSENT");
    unsetenv("PS_STUB_FORMAT_DISQUALIFY");
    unsetenv("PS_STUB_CLASSIFY_VIEWPORT");
    unsetenv("PS_STUB_NOTIFY_FAIL");
    unsetenv("PS_STUB_BODY_MAGIC");
    unsetenv("PS_STUB_ORIGIN_CCFLAGS");
    unsetenv("PS_STUB_ORIGIN_CONTENT_LENGTH");
    unsetenv("PS_STUB_GZIP_ISIZE");
    unsetenv("PS_STUB_READ_ALT_STATUS");
    setenv("PS_STUB_INSERTED_AT", "1000", 1);
    setenv("PS_STUB_ORIGIN_MAXAGE", "600", 1);
    setenv("PS_STUB_ORIGIN_CT", "image/png", 1);
    setenv("PS_STUB_READ_CONTENT_TYPE", "3", 1);  // image

    GoogleString error;
    abi_.reset(LoadDaemonAbi(
        StrCat(GTestSrcDir(), "/test/pagespeed/system/libdaemon_stub.so"),
        &error));
    ASSERT_TRUE(abi_ != nullptr) << error;
    ASSERT_EQ(kPsOk, abi_->CacheAttach(nullptr, 0, &cache_));

    // The context an unmodified configuration renders, computed once by this
    // module's own producer so the re-notify cases carry a context that is
    // genuinely valid rather than a literal that could drift from one.
    RewriteOptions options(thread_system_.get());
    ASSERT_EQ(OptionContextStatus::kOk,
              OptionContext::Compute(options, &default_context_,
                                     &default_signature_));
  }

  void TearDown() override {
    unsetenv("PS_STUB_LOG");
    unsetenv("PS_STUB_ALTERNATES");
    unsetenv("PS_STUB_ORIGIN_ETAG");
    unsetenv("PS_STUB_ORIGIN_HASH_BYTE");
    unsetenv("PS_STUB_ORIGIN_MAXAGE");
    unsetenv("PS_STUB_ORIGIN_CT");
    unsetenv("PS_STUB_READ_CONTENT_TYPE");
    unsetenv("PS_STUB_INSERTED_AT");
    unsetenv("PS_STUB_SERVE_STATS_ABSENT");
    unsetenv("PS_STUB_FORMAT_DISQUALIFY");
    unsetenv("PS_STUB_CLASSIFY_VIEWPORT");
    unsetenv("PS_STUB_NOTIFY_FAIL");
    unsetenv("PS_STUB_BODY_MAGIC");
    unsetenv("PS_STUB_ORIGIN_CCFLAGS");
    unsetenv("PS_STUB_ORIGIN_CONTENT_LENGTH");
    unsetenv("PS_STUB_GZIP_ISIZE");
    unsetenv("PS_STUB_READ_ALT_STATUS");
    unsetenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE");
    unsetenv("PS_STUB_FRESHNESS_VERDICT");
  }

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

  void SetAlternates(const char* spec) {
    setenv("PS_STUB_ALTERNATES", spec, 1);
  }

  DaemonServeRequest Request(StringPiece accept) const {
    DaemonServeRequest request;
    request.url = kUrl;
    request.hostname = kHost;
    request.scheme = kScheme;
    request.site = kSite;
    request.accept = accept;
    request.user_agent = kUaDesktop;
    request.accept_encoding = "identity";
    return request;
  }

  // A stylesheet request from a desktop browser that sends the given
  // Accept-Encoding.  `Accept` carries */*, as a browser's stylesheet fetch
  // does, so the stand-in classifies the image-format field as webp -- a
  // field the arm ignores for a stylesheet.
  DaemonServeRequest CssRequest(StringPiece accept_encoding) const {
    DaemonServeRequest request;
    request.url = kCssUrl;
    request.hostname = kHost;
    request.scheme = kScheme;
    request.site = kSite;
    request.accept = "text/css,*/*;q=0.1";
    request.user_agent = kUaDesktop;
    request.accept_encoding = accept_encoding;
    return request;
  }

  // A stylesheet family as the worker writes it: the identity copy (0x08),
  // its gzip (0x48) and brotli (0x88) siblings -- same capability vector,
  // the coding in bits 6-7 -- and the durable original (0x0c).  The
  // stand-in's bodies are 16 + id bytes: 24, 88 and 152.
  void UseStylesheetFamily() {
    setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // kPsContentCss
    setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
    // A stamped source binding, as the worker writes for every variant it
    // optimizes, so the family's serves carry a real tier-1 validator.
    // The uniform 0x01 byte makes every tag's identity field
    // 0101010101010101; the identity-free residual has its own case
    // (AnIdentityFreeServeCarriesNoValidatorAtAll).
    setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
    SetAlternates("08:00:1,48:00:1,88:00:1,0c:00:0");
  }

  // The rig's own sniff, reproduced here so a case can assert the PAIR --
  // the format on the wire and the media type emitted for it -- against a
  // reading of the bytes that is not the code under test.
  static GoogleString SniffFormat(StringPiece body) {
    if (body.starts_with(StringPiece("\x89PNG\r\n\x1a\n", 8))) return "png";
    if (body.starts_with(StringPiece("\xff\xd8\xff", 3))) return "jpeg";
    if (body.starts_with("GIF87a") || body.starts_with("GIF89a")) return "gif";
    if (body.size() >= 12 && body.starts_with("RIFF") &&
        body.substr(8, 4) == "WEBP") {
      return "webp";
    }
    if (body.size() >= 12 && body.substr(4, 4) == "ftyp" &&
        (body.substr(8, 4) == "avif" || body.substr(8, 4) == "avis")) {
      return "avif";
    }
    return "none";
  }

  DaemonServeDecision Serve(const DaemonServeRequest& request) {
    DaemonServeReader reader(abi_.get(), cache_);
    return reader.Serve(request, 1100 /* now_seconds */);
  }

  // The same call with the reader KEPT ALIVE, for the cases that read the
  // served BYTES.
  //
  // `decision.body` borrows from the read result the reader holds, and the
  // helper above destroys the reader on the way out -- so its decision
  // carries a length that is still right and a pointer that is not. Every
  // case that predates this one asks only whether the body is empty or how
  // long it is, which survives that; a case that looks at the bytes needs
  // the owner to outlive the decision, exactly as the header says.
  DaemonServeDecision ServeHoldingBytes(
      const DaemonServeRequest& request,
      std::unique_ptr<DaemonServeReader>* reader) {
    *reader = std::make_unique<DaemonServeReader>(abi_.get(), cache_);
    return (*reader)->Serve(request, 1100 /* now_seconds */);
  }

  // The same call through a reader whose switch for the stored compressed
  // copies is ON, as a seam sets it from its port's directive.
  DaemonServeDecision ServeEncoded(const DaemonServeRequest& request) {
    DaemonServeReader reader(abi_.get(), cache_);
    reader.set_serve_stored_encodings(true);
    return reader.Serve(request, 1100 /* now_seconds */);
  }

  // The same call through a reader whose switch for honouring a client's
  // reload headers is ON, as a seam sets it from its port's directive.
  DaemonServeDecision ServeHonouringReloads(const DaemonServeRequest& request) {
    DaemonServeReader reader(abi_.get(), cache_);
    reader.set_ignored_client_directives(0);
    return reader.Serve(request, 1100 /* now_seconds */);
  }

  // A stylesheet entry as it looks after its optimized copy went missing, or
  // after the optimizer judged it already minimal -- the two have the same
  // alternates: the gzip (0x48) and brotli (0x88) copies and the durable
  // original (0x0c), no identity copy (0x08).  What tells them apart is what
  // the gzip copy says it compresses (`gzip_isize`) against the original's
  // length the optimizer recorded (`origin_length`).
  void UseStylesheetWithoutAnIdentityCopy(const char* origin_length,
                                          const char* gzip_isize) {
    setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // kPsContentCss
    setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
    SetAlternates("48:00:1,88:00:1,0c:00:0");
    setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", origin_length, 1);
    setenv("PS_STUB_GZIP_ISIZE", gzip_isize, 1);
  }

  // The serve a port that opted in performs: the reader is given a limiter.
  DaemonServeDecision ServeWithLimiter(const DaemonServeRequest& request,
                                       DaemonHealNotifyLimiter* limiter,
                                       int64 now_seconds = 1100) {
    DaemonServeReader reader(abi_.get(), cache_);
    reader.set_heal_notify_limiter(limiter);
    return reader.Serve(request, now_seconds);
  }

  // How often the stand-in handed back the gzip copy (id 0x48 = 72): the
  // probe's read, and nothing else in these cases, selects it.
  int GzipCopyReads() const {
    return CountSubstring(CallLog(), "selected=72 ");
  }

  // The re-notify the Apache seam issues after a served fallback hit, with
  // this fixture's valid option context.  Everything the stand-in was asked
  // is in the call log, so the cases assert on sends rather than on returns
  // alone.
  bool Renotify(const DaemonServeRequest& request,
                const DaemonServeDecision& decision) {
    return RenotifyCounted(request, decision, nullptr, nullptr);
  }

  // The same call with the seam's two counters attached, so the counter
  // cases can assert which one moved.
  bool RenotifyCounted(const DaemonServeRequest& request,
                       const DaemonServeDecision& decision, Variable* notified,
                       Variable* notify_failed) {
    return DaemonServeFallbackRenotify(
        *abi_, "/tmp/ps-worker.sock", request, decision, default_context_,
        default_signature_, notified, notify_failed);
  }

  // The origin-refreshed sentinel the Apache seam issues on an age-expired
  // variant fall-through, with this fixture's valid option context, and the
  // same assert-on-sends arrangement as the re-notify pair above.
  bool RefreshNotifyCounted(const DaemonServeRequest& request,
                            const DaemonServeDecision& decision,
                            Variable* notified, Variable* notify_failed) {
    return DaemonServeOriginRefreshedNotify(
        *abi_, "/tmp/ps-worker.sock", request, decision, default_context_,
        default_signature_, notified, notify_failed);
  }

  int NotifyCount() const {
    return CountSubstring(CallLog(), "notify socket=");
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  std::unique_ptr<DaemonAbi> abi_;
  void* cache_ = nullptr;
  GoogleString log_path_;
  GoogleString default_context_;
  GoogleString default_signature_;
};

// ---------------------------------------------------------------------------
// The pure half: no peer, no cache.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, FormatDisqualifyIsExactOrOriginal) {
  // The predicate itself, independent of any peer generation: exact format or
  // the ORIGINAL fallback is servable and nothing else is.  It is the answer
  // the ABI does not export, which is why the module carries it whether or
  // not the peer's scorer happens to agree today.
  EXPECT_TRUE(ServeFormatIsAdvertised(kMaskWebpDesktop, kMaskWebpDesktop));
  EXPECT_TRUE(ServeFormatIsAdvertised(kMaskWebpDesktop, kMaskOriginalDesktop));
  EXPECT_FALSE(ServeFormatIsAdvertised(kMaskWebpDesktop, kMaskAvifDesktop));
  EXPECT_FALSE(ServeFormatIsAdvertised(kMaskAvifDesktop, kMaskWebpDesktop));
  EXPECT_TRUE(ServeFormatIsAdvertised(kMaskAvifDesktop, kMaskAvifDesktop));
  // kSvg is refused for every client, because no request can advertise it.
  EXPECT_FALSE(ServeFormatIsAdvertised(kMaskWebpDesktop, 0x0B));
  EXPECT_FALSE(ServeFormatIsAdvertised(0x0B, 0x0B));
}

TEST_F(DaemonServeArmTest, OnlyIdentityEncodingIsServable) {
  EXPECT_TRUE(ServeEncodingIsServable(kMaskOriginalDesktop));
  EXPECT_FALSE(ServeEncodingIsServable(kMaskOriginalDesktop | 0x40));  // gzip
  EXPECT_FALSE(ServeEncodingIsServable(kMaskOriginalDesktop | 0x80));  // br
}

// ServeVaryFieldValueOnBothLegs, the composition for a port whose
// compressor's eligibility cannot be read from the arm.  Every case asserts
// the same value on the 200 and the 304 leg: that the two legs can never
// disagree is the whole point of the function.
TEST_F(DaemonServeArmTest, BothLegsVaryIsTheFullSetForACompressibleType) {
  DaemonServeDecision decision;
  decision.emit_vary_accept = true;
  decision.not_modified = false;
  EXPECT_EQ("Accept, Accept-Encoding",
            ServeVaryFieldValueOnBothLegs(decision, true));
  decision.not_modified = true;
  EXPECT_EQ("Accept, Accept-Encoding",
            ServeVaryFieldValueOnBothLegs(decision, true));
}

TEST_F(DaemonServeArmTest, BothLegsVaryIsTheEncodingAloneWithoutTheAcceptAxis) {
  DaemonServeDecision decision;
  decision.emit_vary_accept = false;
  decision.not_modified = false;
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValueOnBothLegs(decision, true));
  decision.not_modified = true;
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValueOnBothLegs(decision, true));
}

TEST_F(DaemonServeArmTest,
       BothLegsVaryIsTheAcceptAxisAloneForAnUncompressible) {
  DaemonServeDecision decision;
  decision.emit_vary_accept = true;
  decision.not_modified = false;
  EXPECT_EQ("Accept", ServeVaryFieldValueOnBothLegs(decision, false));
  decision.not_modified = true;
  EXPECT_EQ("Accept", ServeVaryFieldValueOnBothLegs(decision, false));
}

TEST_F(DaemonServeArmTest, BothLegsVaryIsEmptyWhenNeitherAxisApplies) {
  DaemonServeDecision decision;
  decision.emit_vary_accept = false;
  decision.not_modified = false;
  EXPECT_EQ("", ServeVaryFieldValueOnBothLegs(decision, false));
  decision.not_modified = true;
  EXPECT_EQ("", ServeVaryFieldValueOnBothLegs(decision, false));
}

// The selection tokens, per flag combination: an image selection names the
// peer's whole image-selection list, which already starts with `Accept`.
TEST_F(DaemonServeArmTest, SelectionTokensNameEveryHeaderTheSelectionRead) {
  DaemonServeDecision decision;
  EXPECT_EQ("", ServeVarySelectionTokens(decision));
  decision.emit_vary_accept = true;
  EXPECT_EQ("Accept", ServeVarySelectionTokens(decision));
  decision.vary_image_selection = true;
  EXPECT_EQ(kPsImageSelectionVary, ServeVarySelectionTokens(decision));
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
            ServeVarySelectionTokens(decision));
}

// `Origin` joins whatever the selection read, before the encoding axis, on
// every composition and on both legs.
TEST_F(DaemonServeArmTest, ASameOriginAnswerNamesOriginInEveryVary) {
  DaemonServeDecision decision;
  decision.vary_origin = true;
  EXPECT_EQ("Origin", ServeVarySelectionTokens(decision));
  for (bool not_modified : {false, true}) {
    decision.not_modified = not_modified;
    EXPECT_EQ("Origin", ServeVaryFieldValueOnBothLegs(decision, false));
    EXPECT_EQ("Origin, Accept-Encoding",
              ServeVaryFieldValueOnBothLegs(decision, true));
  }
  decision.not_modified = false;
  EXPECT_EQ("Origin", ServeVaryFieldValue(decision, true));
  decision.content_encoding = "br";
  EXPECT_EQ("Origin, Accept-Encoding", ServeVaryFieldValue(decision, true));
  decision.emit_vary_accept = true;
  EXPECT_EQ("Accept, Origin", ServeVarySelectionTokens(decision));
  decision.vary_image_selection = true;
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR, Origin",
            ServeVarySelectionTokens(decision));
}

// The density hint, by the peer's rule: 1.5 and up is 2x, any other number is
// 1x, and anything unparseable leaves the classifier's answer alone.
TEST_F(DaemonServeArmTest, TheDensityHintFollowsThePeersRule) {
  const uint32_t k1x = 0x09;  // webp, desktop, 1x
  const uint32_t k2x = 0x19;  // webp, desktop, 2x
  for (const char* high : {"2", "1.5", "3.0", " 2 ", "1.75", "10"}) {
    EXPECT_EQ(k2x, ApplySecChDprHint(k1x, high)) << high;
  }
  for (const char* low : {"1", "1.0", "1.25", "0.5", ".9", "1."}) {
    EXPECT_EQ(k1x, ApplySecChDprHint(k2x, low)) << low;
  }
  for (const char* none : {"", "  ", "2x", "auto", "1,5", "-2", "."}) {
    EXPECT_EQ(k1x, ApplySecChDprHint(k1x, none)) << none;
    EXPECT_EQ(k2x, ApplySecChDprHint(k2x, none)) << none;
  }
  // No other field moves.
  EXPECT_EQ(0xEFu | 0x10u, ApplySecChDprHint(0xEF, "2"));
  EXPECT_EQ(0xEFu, ApplySecChDprHint(0xFF, "1"));
}

TEST_F(DaemonServeArmTest, BothCompositionsCarryTheDeviceAxesOnBothLegs) {
  DaemonServeDecision decision;
  decision.emit_vary_accept = true;
  decision.vary_image_selection = true;
  decision.body = "0123456789";
  for (bool not_modified : {false, true}) {
    decision.not_modified = not_modified;
    EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
              ServeVaryFieldValue(decision, false))
        << not_modified;
    EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
              ServeVaryFieldValueOnBothLegs(decision, false))
        << not_modified;
    EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR, Accept-Encoding",
              ServeVaryFieldValueOnBothLegs(decision, true))
        << not_modified;
  }
  // A stored coded copy states the encoding axis too, after the device axes.
  decision.not_modified = false;
  decision.content_encoding = "br";
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR, Accept-Encoding",
            ServeVaryFieldValue(decision, false));
}

TEST_F(DaemonServeArmTest, MaskHelpersMatchThePeersLayout) {
  EXPECT_EQ(kPsImageFormatAvif, ServeImageFormat(kMaskAvifDesktop));
  EXPECT_EQ(kPsImageFormatOriginal, ServeImageFormat(kMaskOriginalDesktop));
  EXPECT_EQ(kPsImageFormatWebp, ServeImageFormat(kMaskWebpDesktop));
  EXPECT_EQ(kPsTransferEncodingIdentity,
            ServeTransferEncoding(kMaskOriginalDesktop));
  EXPECT_EQ(2u, ServeTransferEncoding(kMaskOriginalDesktop | 0x80));
  // THE ID IS THE MASK'S LOW BYTE, and nothing above it: the peer derives the
  // stored mask back from the id, so a helper that let a high bit through
  // would name an alternate the peer cannot have written.
  EXPECT_EQ(0x0Au, ServeAlternateIdForMask(0x1230Au));
}

TEST_F(DaemonServeArmTest, TheSentinelSpaceIsTheReservedViewport) {
  // The peer's own alternate-id namespace, pinned as a predicate: every id
  // whose viewport field carries the reserved value 3 is a sentinel, and no
  // capability vector ever is.  This is the invariant the by-id retry's guard
  // rests on, stated where the layout is stated rather than only inside the
  // guard.
  EXPECT_TRUE(ServeAlternateIdIsSentinel(0x0C));  // the originals class
  EXPECT_TRUE(ServeAlternateIdIsSentinel(0x1C));  // early hints
  EXPECT_TRUE(ServeAlternateIdIsSentinel(0x5C));  // browser profile
  EXPECT_TRUE(ServeAlternateIdIsSentinel(0x0D));  // any viewport-3 id
  EXPECT_TRUE(ServeAlternateIdIsSentinel(0xFC));
  EXPECT_FALSE(ServeAlternateIdIsSentinel(0x00));  // mobile / original
  EXPECT_FALSE(ServeAlternateIdIsSentinel(0x08));  // desktop, canonical
  EXPECT_FALSE(ServeAlternateIdIsSentinel(0x09));  // webp
  EXPECT_FALSE(ServeAlternateIdIsSentinel(0x0B));  // svg -- still a vector
  EXPECT_FALSE(ServeAlternateIdIsSentinel(0x10));  // mobile 2x
  EXPECT_FALSE(ServeAlternateIdIsSentinel(0xFB));  // everything but viewport
}

TEST_F(DaemonServeArmTest, TheMediaTypeIsReadOffTheBytes) {
  const GoogleString png("\x89PNG\r\n\x1a\n....", 12);
  const GoogleString jpeg("\xff\xd8\xff\xe0 jfif", 9);
  const GoogleString gif87("GIF87a....", 10);
  const GoogleString gif89("GIF89a....", 10);
  const GoogleString webp("RIFF\x20\x00\x00\x00WEBPVP8 ", 16);
  const GoogleString avif(GoogleString("\x00\x00\x00\x20", 4) + "ftypavif....");
  const GoogleString avis(GoogleString("\x00\x00\x00\x20", 4) + "ftypavis....");

  EXPECT_EQ("image/png", ServeMediaTypeForServedBytes(kPsContentImage, png));
  EXPECT_EQ("image/jpeg", ServeMediaTypeForServedBytes(kPsContentImage, jpeg));
  EXPECT_EQ("image/gif", ServeMediaTypeForServedBytes(kPsContentImage, gif87));
  EXPECT_EQ("image/gif", ServeMediaTypeForServedBytes(kPsContentImage, gif89));
  EXPECT_EQ("image/webp", ServeMediaTypeForServedBytes(kPsContentImage, webp));
  EXPECT_EQ("image/avif", ServeMediaTypeForServedBytes(kPsContentImage, avif));
  // The animated-sequence brand is the same media type.
  EXPECT_EQ("image/avif", ServeMediaTypeForServedBytes(kPsContentImage, avis));

  // A format this module cannot name: the origin's field is the only source
  // and the caller keeps it.
  EXPECT_TRUE(
      ServeMediaTypeForServedBytes(kPsContentImage, "<svg xmlns=").empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentImage, "\x00\x00\x01\x00")
                  .empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentImage, "").empty());

  // A TRUNCATED MAGIC IS NOT A MATCH, and this is the case a length-free
  // comparison reads off the end for: every prefix below is a proper prefix
  // of a signature the rule names.
  EXPECT_TRUE(
      ServeMediaTypeForServedBytes(kPsContentImage, StringPiece(png.data(), 7))
          .empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentImage, "GIF8").empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentImage,
                                           StringPiece(webp.data(), 11))
                  .empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentImage,
                                           StringPiece(avif.data(), 11))
                  .empty());

  // AND THE CLASS GATE, which is not the sniff saying no: these bytes ARE a
  // format the sniff names, and a stylesheet or a script that happens to
  // start with them is still not an image.
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentCss, png).empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentJs, webp).empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentOther, avif).empty());
  EXPECT_TRUE(ServeMediaTypeForServedBytes(kPsContentHtml, gif89).empty());
}

TEST_F(DaemonServeArmTest, DerivedETagIsWeakAndPerRepresentation) {
  const GoogleString webp =
      ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "\"origin\"", 1234, 100);
  const GoogleString avif =
      ServeDerivedETag(kMaskAvifDesktop, 0, nullptr, "\"origin\"", 1234, 100);
  EXPECT_TRUE(StringCaseStartsWith(webp, "W/\"ps-"));
  // Two encodings of one source are different representations.
  EXPECT_NE(webp, avif);
  // The flag byte separates an entry stored with the origin-negotiates
  // marker from one stored without it: the two are served under different
  // cache keying, so they must not validate against each other.
  EXPECT_NE(webp, ServeDerivedETag(kMaskWebpDesktop, kPsFlagOriginVariesAccept,
                                   nullptr, "\"origin\"", 1234, 100));
  // A source revision moves it; the served length moves it.
  EXPECT_NE(webp, ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "\"other\"",
                                   1234, 100));
  EXPECT_NE(webp, ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "\"origin\"",
                                   1234, 101));
}

TEST_F(DaemonServeArmTest, DerivedETagLeadsWithTheStampedSourceBinding) {
  // Tier 1: the stamped source binding outranks the origin's own
  // validators -- the stamp names the source the variant was derived from,
  // which is what a re-optimization changes.  The four-field shape is
  // pinned byte for byte: the optimizer's front end emits the same tag for
  // the same entry, and the two must not disagree on the wire.
  const uint8_t hash[32] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
  const GoogleString tag =
      ServeDerivedETag(kMaskWebpDesktop, 0, hash, "\"origin\"", 1234, 100);
  EXPECT_EQ("W/\"ps-0000000900-0123456789abcdef-0000000000000064\"", tag);
  EXPECT_EQ(3, CountSubstring(tag, "-"));
  // The identity field is the binding's first 8 bytes, big-endian, so a
  // different source is a different tag.
  const uint8_t other[32] = {0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10};
  EXPECT_NE(tag, ServeDerivedETag(kMaskWebpDesktop, 0, other, "\"origin\"",
                                  1234, 100));
}

TEST_F(DaemonServeArmTest, DerivedETagIsEmptyWithoutIdentity) {
  // No source binding, no origin ETag and no Last-Modified: no tag at all.
  // The old answer was the identity-free `W/"ps-<mask><flags>-<length>"`,
  // whose only content signal was the length, so an entry re-optimized to a
  // same-length body kept answering 304 for bytes that had changed.  A
  // length is not a validator, so none is minted.
  EXPECT_TRUE(
      ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "", 0, 100).empty());
  // Either origin validator on its own is an identity, and keeps the
  // four-field tag: an ETag alone, a Last-Modified alone.
  const GoogleString by_etag =
      ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "\"o\"", 0, 100);
  const GoogleString by_lm =
      ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "", 1, 100);
  EXPECT_EQ(3, CountSubstring(by_etag, "-"));
  EXPECT_EQ(3, CountSubstring(by_lm, "-"));
}

TEST_F(DaemonServeArmTest, ConditionalIsMatchedOnTheDerivedPlaneOnly) {
  const GoogleString derived =
      ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "\"origin\"", 1234, 100);
  EXPECT_TRUE(ServeDerivedValidatorMatches(derived, derived));
  // Weak comparison: the client may echo it without the weakness marker.
  GoogleString unmarked = derived;
  GlobalReplaceSubstring("W/", "", &unmarked);
  EXPECT_TRUE(ServeDerivedValidatorMatches(unmarked, derived));
  // A list, with ours in it.
  EXPECT_TRUE(
      ServeDerivedValidatorMatches(StrCat("\"other\", ", derived), derived));
  // THE ORIGIN PLANE IS NEVER CROSSED: a client holding the origin's own tag
  // holds a validator for a representation this arm did not issue.
  EXPECT_FALSE(ServeDerivedValidatorMatches("\"origin\"", derived));
  // `*` as the whole field is satisfied by any representation being served
  // (RFC 9110 13.1.2): it names no validator, so it crosses no plane.
  EXPECT_TRUE(ServeDerivedValidatorMatches("*", derived));
  EXPECT_TRUE(ServeDerivedValidatorMatches(" * ", derived));
  EXPECT_FALSE(ServeDerivedValidatorMatches("", derived));
}

TEST_F(DaemonServeArmTest, OriginPlaneETagIsAlwaysAWellFormedWeakTag) {
  // Three spellings of one weak tag: strong, weak, and the lower-case
  // weakness marker RFC 9110 does not define (it spells it
  // case-sensitively) all name the same emitted tag.
  EXPECT_EQ("W/\"abc123\"", ServeOriginPlaneETag("\"abc123\""));
  EXPECT_EQ("W/\"abc123\"", ServeOriginPlaneETag("W/\"abc123\""));
  EXPECT_EQ("W/\"abc123\"", ServeOriginPlaneETag("w/\"abc123\""));
  // Not an entity-tag at all: no validator, never a minted one.  The
  // quotes are part of the tag, so quoting `abc123` would invent a
  // validator the origin would not confirm for its own bytes; a half, a
  // twice-quoted or a spaced-out tag is not one either (etagc is VCHAR
  // except DQUOTE, plus obs-text).
  EXPECT_EQ("", ServeOriginPlaneETag(""));
  EXPECT_EQ("", ServeOriginPlaneETag("abc123"));
  EXPECT_EQ("", ServeOriginPlaneETag("W/abc123"));
  EXPECT_EQ("", ServeOriginPlaneETag("\"abc123"));
  EXPECT_EQ("", ServeOriginPlaneETag("abc123\""));
  EXPECT_EQ("", ServeOriginPlaneETag("\"a\"b\""));
  EXPECT_EQ("", ServeOriginPlaneETag("\"a b\""));
}

// ---------------------------------------------------------------------------
// Selection, against the real loader and the real stand-in.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, ServesTheFormatExactVariant) {
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp,*/*"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  EXPECT_EQ(kPsServeClassOptimized, decision.serve_class);
  EXPECT_TRUE(decision.worker_processed);
  EXPECT_FALSE(decision.body.empty());
}

TEST_F(DaemonServeArmTest, RefusesAVariantTheRequestDidNotAdvertise) {
  // ONLY an AVIF variant exists and the client advertised WebP.  Against the
  // PRE-FIX peer -- which is what this stand-in plays by default -- the
  // selection returns the AVIF one, because it scores 200, and the arm must not
  // emit it. This is the peer's old scorer bug not being inherited, and it is
  // the case the peer's own later fix has since removed at the source; the
  // module's refusal is kept and exercised here because a scorer is not
  // published contract and a by-id read never goes through one.
  //
  // The original is there for the first read and gone at the second, so the
  // refusal is what the decision reports.
  SetAlternates("0a:00:1,0c:00:0");
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,-", 1);
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNoCompatibleVariant, decision.reason);
  EXPECT_EQ(kPsServeClassOriginalPending, decision.serve_class);
  // And the peer really did offer it, so the refusal is the module's.
  EXPECT_TRUE(CallLog().find("read_best") != GoogleString::npos);
  EXPECT_TRUE(CallLog().find("selected=10") != GoogleString::npos);
}

TEST_F(DaemonServeArmTest,
       TheOriginalFormatVariantIsPreferredWithNoSecondRead) {
  // The arithmetic the refusal rests on, exercised rather than asserted in a
  // comment: an ORIGINAL-format variant at the request's own normalized id
  // scores 300 -- every axis but format matches by construction -- and beats
  // the incompatible AVIF variant's 200 inside the PEER's selection.  So the
  // compatible entry is returned by the first read and there is no second
  // one; a "recovery" read here would be unreachable code.
  SetAlternates("0a:00:1,08:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x08, decision.alternate_id);
  // EXACTLY ONE by-id read, and it is the rule-6 probe of the originals
  // sentinel (id 12) rather than a recovery read for a variant.  Stated as a
  // count plus an id: the probe is unconditional now, so "no by-id read at
  // all" stopped being the way to say "no recovery read happened".
  EXPECT_EQ(1, CountSubstring(CallLog(), "read_alternate"));
  EXPECT_TRUE(CallLog().find("read_alternate url=/a/photo.png id=12") !=
              GoogleString::npos);
}

TEST_F(DaemonServeArmTest, TheCostOfTheRefusalIsAFallThroughAndIsNamed) {
  // The case the refusal DOES cost, pinned so it is a measured property
  // rather than a claim.  The client asks as webp/desktop/1x/identity (mask
  // 0x09).  0x0A is AVIF and matches every OTHER axis, so the peer scores it
  // 200 with no format penalty at all; 0x34 is ORIGINAL format but misses on
  // viewport, density and Save-Data, so it scores 160.  The peer hands back
  // the AVIF one, this arm refuses it, and the request gets the original (or,
  // when that is gone at the second read, falls through) although a servable
  // optimized entry existed.  Recovering it from here would need a
  // module-side re-selection over the whole alternate set.
  //
  // Both stored variants are IDENTITY on purpose: a pre-compressed one would
  // be refused a step earlier, by the encoding floor, and the case would then
  // prove something about that floor instead of about the format axis.
  SetAlternates("0a:00:1,34:00:1,0c:00:0");
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal,
            Serve(Request("image/webp")).verdict);
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,-", 1);
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNoCompatibleVariant, decision.reason);

  // AND THE COST IS GONE AT THE CURRENT PEER, asserted rather than promised.
  // Same family, same request, the peer's own format disqualify in place: the
  // AVIF variant scores 0 instead of 200, so the ORIGINAL-format one at 160
  // is what the selection returns and the serve happens.
  setenv("PS_STUB_FORMAT_DISQUALIFY", "1", 1);
  unsetenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE");
  const DaemonServeDecision fixed = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, fixed.verdict);
  EXPECT_EQ(0x34, fixed.alternate_id);
}

TEST_F(DaemonServeArmTest, ARealBrowserGetsTheOptimizedIdentityVariant) {
  // THE DEFECT THIS PINS WAS INVISIBLE TO EVERY IDENTITY-ONLY TEST, which is
  // why it is written against a real browser's header rather than a
  // convenient one.  `Accept-Encoding: gzip, deflate, br` is what a browser
  // sends; the peer's classifier returns a BROTLI mask; the peer's scorer
  // then prefers the stored brotli variant (exact encoding match, +60) over
  // its identity sibling (identity fallback, +5). An arm that refuses
  // pre-compressed bytes without normalizing the encoding axis first
  // therefore refuses the ONLY thing it was offered and serves the
  // unoptimized durable original -- to every real client, while the
  // fall-through counter never moves because a serve did happen.
  //
  // With the selection mask normalized, the peer hard-disqualifies the
  // brotli variant itself and hands back the identity sibling.
  SetAlternates("89:00:1,09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.accept_encoding = "gzip, deflate, br";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  EXPECT_TRUE(decision.worker_processed);
  // The classifier's own answer is still reported; only the mask the read was
  // taken at is normalized.
  EXPECT_EQ(2u, ServeTransferEncoding(decision.client_mask));
  EXPECT_EQ(kPsTransferEncodingIdentity,
            ServeTransferEncoding(decision.selection_mask));
}

TEST_F(DaemonServeArmTest, EncodingNormalizationLeavesEveryOtherAxisAlone) {
  EXPECT_EQ(0x09u, ServeMaskWithIdentityEncoding(0x89u));
  EXPECT_EQ(0x09u, ServeMaskWithIdentityEncoding(0x49u));
  EXPECT_EQ(0x09u, ServeMaskWithIdentityEncoding(0x09u));
  EXPECT_EQ(0x3Au, ServeMaskWithIdentityEncoding(0xBAu));
  EXPECT_EQ(0x08u, ServeMaskWithOriginalFormat(0x0Au));
  EXPECT_EQ(0x48u, ServeMaskWithOriginalFormat(0x4Au));
}

TEST_F(DaemonServeArmTest, AnSvgVariantDoesNotHideItsServableSiblings) {
  // THE ARITHMETIC THE RETRY EXISTS FOR.  The peer scores a stored SVG
  // variant +1200 REGARDLESS of the client's format, plus the viewport,
  // density and Save-Data bonuses unconditionally -- about 1400 -- so on a
  // vectorized URL it outranks the WebP sibling sitting right beside it.  A
  // refusal with no recovery would make every optimized variant of that URL
  // unreachable and serve the durable original instead.  0x0B is the SVG
  // variant; 0x09 is the WebP one this client can actually use.
  SetAlternates("0b:00:1,09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  // The peer really did offer the SVG one, so the recovery is the module's.
  EXPECT_TRUE(CallLog().find("selected=11") != GoogleString::npos);
  EXPECT_TRUE(CallLog().find("read_alternate url=/a/photo.png id=9") !=
              GoogleString::npos);
}

TEST_F(DaemonServeArmTest, TheSecondRetryFindsTheOriginalFormatSibling) {
  // Same regime, one rung down: the SVG variant outranks everything and the
  // client's own format is not stored, so the first retry misses and the
  // format-normalized id is what is left.
  SetAlternates("0b:00:1,08:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x08, decision.alternate_id);
}

TEST_F(DaemonServeArmTest, FallsThroughOnAPreCompressedVariant) {
  // A family with NOTHING BUT pre-compressed variants beside its original --
  // no identity sibling -- which is the only shape left that can reach the
  // encoding floor now that the selection mask is normalized.  The realistic
  // shape, where an identity sibling does exist, is
  // ARealBrowserGetsTheOptimizedIdentityVariant above; this case used to
  // stand in for it and could not, because a family with one brotli entry is
  // not what a worker builds.
  //
  // The peer scores 0x88 against an identity-normalized client mask as a
  // mismatched non-identity encoding, i.e. a hard disqualify, so nothing is
  // selected at all.  The original is gone at its second read, so the arm
  // falls through with no entry rather than with a refusal.  Either way it
  // does not emit bytes it cannot label -- and the floor stays in the code
  // because a by-id read bypasses the peer's scoring entirely.
  SetAlternates("88:00:1,0c:00:0");
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,-", 1);
  DaemonServeRequest request = Request("image/webp");
  request.accept_encoding = "br";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_TRUE(decision.body.empty());
}

TEST_F(DaemonServeArmTest, ReadsTheDurableOriginalByIdWhenNoVariantFits) {
  // THE TRAP.  Only the durable original exists.  `read_best` cannot return
  // it -- the peer's selector skips the class unconditionally -- so an arm
  // built on the selector alone would report a cold cache.  The by-id read
  // is what finds it.
  SetAlternates("0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_EQ(kPsSentinelOriginal, decision.alternate_id);
  EXPECT_STREQ(daemon_serve_reason::kDurableOriginal, decision.reason);
  // ORIGIN BYTES, not an optimized serve.
  EXPECT_EQ(kPsServeClassOriginalPending, decision.serve_class);
  EXPECT_FALSE(decision.worker_processed);
  const GoogleString log = CallLog();
  EXPECT_TRUE(log.find("read_alternate url=/a/photo.png id=12") !=
              GoogleString::npos);
}

TEST_F(DaemonServeArmTest,
       ADurableOriginalCarriesTheOriginsValidatorNotADerivedOne) {
  // ORIGIN BYTES, ORIGIN VALIDATOR.  The durable-original serve used to
  // carry the derived `W/"ps-` tag: a label that on every other response
  // means optimizer output, stamped on bytes the optimizer did not produce,
  // and the one thing that made a down optimizer read as healthy in the
  // module's own statistics.  The origin's tag, weakly, is what the server
  // would send with no daemon at all.
  setenv("PS_STUB_ORIGIN_ETAG", "\"origin-tag\"", 1);
  SetAlternates("0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_EQ("W/\"origin-tag\"", decision.etag);
  EXPECT_FALSE(StringCaseStartsWith(decision.etag, "W/\"ps-"));

  // A client holding the ORIGIN's validator -- strong or weak, the
  // comparison is weak on both planes -- gets its 304.
  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = "\"origin-tag\"";
  const DaemonServeDecision revalidated = Serve(conditional);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, revalidated.verdict);
  EXPECT_TRUE(revalidated.not_modified);

  // No origin ETag: no validator.  The origin's `Last-Modified` is emitted
  // on this serve and `If-Modified-Since` answers over it (pinned below),
  // so the response still has a conditional -- just not a minted one.
  unsetenv("PS_STUB_ORIGIN_ETAG");
  const DaemonServeDecision bare = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, bare.verdict);
  EXPECT_EQ("", bare.etag);

  // A MALFORMED origin tag is dropped, not repaired into one: a lower-case
  // `w/` names the same weak tag and is normalised, but an unquoted value
  // is no entity-tag, and the response carries no ETag at all rather than
  // an invalid header or a minted validator.
  setenv("PS_STUB_ORIGIN_ETAG", "w/\"origin-tag\"", 1);
  const DaemonServeDecision lower = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, lower.verdict);
  EXPECT_EQ("W/\"origin-tag\"", lower.etag);
  setenv("PS_STUB_ORIGIN_ETAG", "unquoted", 1);
  const DaemonServeDecision malformed = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, malformed.verdict);
  EXPECT_EQ("", malformed.etag);
}

TEST_F(DaemonServeArmTest,
       AnOriginalsValidatorNeverRevalidatesTheOptimizedVariant) {
  // The other half of the split planes.  A client that holds the ORIGINAL's
  // validator and meets a family that has since gained a variant must be
  // handed the variant, not told its origin bytes are current: the two tags
  // never match, weak comparison included, so the answer is a 200 with the
  // variant and its derived tag.
  setenv("PS_STUB_ORIGIN_ETAG", "\"origin-tag\"", 1);
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  ASSERT_EQ("W/\"origin-tag\"", original.etag);

  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = original.etag;
  const DaemonServeDecision variant = Serve(conditional);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, variant.verdict);
  EXPECT_FALSE(variant.not_modified);
  EXPECT_TRUE(StringCaseStartsWith(variant.etag, "W/\"ps-"));
}

TEST_F(DaemonServeArmTest, AnIdentityFreeServeCarriesNoValidatorAtAll) {
  // THE RESIDUAL THE OLD FALLBACK EXISTED FOR: an entry recorded with no
  // source binding and no origin validator.  Its derived tag used to be
  // minted from the mask, the flags and the length alone, and a client
  // holding it was answered 304 -- even after a re-optimization to a
  // same-length body, which is bytes that tag never described.  The serve
  // now carries no ETag, and the client still holding the old legacy tag
  // is handed the full response, never a 304.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ("", decision.etag);

  // The tag this entry used to emit: mask 0x09, flags 0, and the stand-in
  // body's length, 16 + id 9.
  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = "W/\"ps-0000000900-0000000000000019\"";
  const DaemonServeDecision revalidated = Serve(conditional);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, revalidated.verdict);
  EXPECT_FALSE(revalidated.not_modified);
  EXPECT_EQ("", revalidated.etag);
}

TEST_F(DaemonServeArmTest, TheCurrentPeerSelectsNothingAndTheOriginalIsById) {
  // THE SHAPE A REAL FAMILY NOW PRESENTS, pinned here because it is exactly
  // what stops being observable elsewhere.  A durable original with WebP and
  // AVIF variants beside it, asked for by a client that advertised no image
  // format at all: the originals class is skipped by the selector and both
  // variants are hard-disqualified by the current peer, so the selection
  // returns NOTHING and the arm goes straight to the by-id read.
  //
  // Both generations of the format disqualify are driven, and the served
  // answer is the same
  // either way -- which is the whole content of "defense in depth" and the
  // reason a seeded defect in the module's disqualify can no longer be caught
  // by watching what gets served.  What differs is the ROUTE, and that is
  // what the call log is asserted on.
  SetAlternates("09:00:1,0a:00:1,0c:00:0");

  // The pre-fix peer: something incompatible is handed over, the module
  // refuses it, both by-id retries miss, and the original is reached.
  const DaemonServeDecision inherited = Serve(Request("text/html"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, inherited.verdict);
  EXPECT_EQ(kPsSentinelOriginal, inherited.alternate_id);
  EXPECT_TRUE(CallLog().find("read_best") != GoogleString::npos);
  EXPECT_TRUE(CallLog().find("selected=") != GoogleString::npos);

  // The current peer: nothing is selected at all, so the module's disqualify
  // is never reached and the same entry is served for a different reason.
  remove(log_path_.c_str());
  setenv("PS_STUB_FORMAT_DISQUALIFY", "1", 1);
  const DaemonServeDecision fixed = Serve(Request("text/html"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, fixed.verdict);
  EXPECT_EQ(kPsSentinelOriginal, fixed.alternate_id);
  EXPECT_STREQ(daemon_serve_reason::kDurableOriginal, fixed.reason);
  EXPECT_EQ(kPsServeClassOriginalPending, fixed.serve_class);
  // The selection was taken and came back empty -- the stand-in logs a
  // read_best only when it selected something.
  EXPECT_TRUE(CallLog().find("read_best") == GoogleString::npos);
  EXPECT_TRUE(CallLog().find("read_alternate url=/a/photo.png id=12") !=
              GoogleString::npos);
}

TEST_F(DaemonServeArmTest, AReservedViewportNeverNamesTheOriginalAsAVariant) {
  // THE SENTINEL GUARD, exercised on the one input it exists for.  A
  // selection mask whose viewport field carries the RESERVED value 3 is a
  // shape no classifier produces today -- which is exactly why it needs a
  // guard rather than an assumption, the #747 review round having shown that
  // "unreachable by a peer invariant" is reasoning that can be wrong.  With
  // such a mask the by-id retry's format-normalized candidate lands on 0x0C,
  // the durable original's id, and WITHOUT the guard the original is served
  // as kServeOptimized -- the negotiated `Vary: Accept`, the optimized serve
  // class, origin bytes wearing a variant's clothes.
  //
  // The stand-in is steered to the defect shape on purpose
  // (PS_STUB_CLASSIFY_VIEWPORT), and the family is the SVG regime that makes
  // the retry fire at all: the vector variant outranks everything the client
  // can use, the format refusal branch runs, and the retry is where an
  // unguarded id would have been named.  With the guard the retry names
  // NOTHING (both candidates share the viewport field), and the request
  // reaches the durable original only through the origin-mode read that
  // names it honestly.
  setenv("PS_STUB_CLASSIFY_VIEWPORT", "3", 1);
  SetAlternates("0b:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_EQ(kPsSentinelOriginal, decision.alternate_id);
  EXPECT_STREQ(daemon_serve_reason::kDurableOriginal, decision.reason);
  EXPECT_EQ(kPsServeClassOriginalPending, decision.serve_class);
  EXPECT_FALSE(decision.vary_accept_negotiated);
  // Variants exist but none is selectable for this request: the original is
  // still an answer to a negotiable URL and carries the image-selection Vary.
  EXPECT_TRUE(decision.vary_image_selection);
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
            ServeVaryFieldValue(decision, false));
  EXPECT_FALSE(decision.original_only_family);
  // The selection really did hand back the SVG variant (score 1400) and the
  // refusal branch really did run -- the retry is on the path taken.
  const GoogleString log = CallLog();
  EXPECT_TRUE(log.find("read_best") != GoogleString::npos);
  EXPECT_TRUE(log.find("selected=11") != GoogleString::npos);
  // AND THE RETRY NAMED NOTHING: no read at the request's own id 13, and the
  // only id-12 reads are the rule-6 probe and the origin-mode serve -- two
  // exactly, pinned so a third reader cannot slip in unnoticed.
  EXPECT_TRUE(log.find("id=13") == GoogleString::npos);
  EXPECT_EQ(2, CountSubstring(log, "read_alternate url=/a/photo.png id=12"));
}

TEST_F(DaemonServeArmTest, ColdKeyIsDistinguishedFromAnUnusableEntry) {
  SetAlternates("");
  const DaemonServeDecision cold = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, cold.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNoEntry, cold.reason);
  EXPECT_EQ(kPsServeClassOriginalCold, cold.serve_class);

  SetAlternates("0a:00:1,0c:00:0");
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,-", 1);
  const DaemonServeDecision pending = Serve(Request("image/webp"));
  EXPECT_EQ(kPsServeClassOriginalPending, pending.serve_class);
}

// ---------------------------------------------------------------------------
// HTML: the daemon serves none on the 1.1 ports; the classic chain rewrites it.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, AnHtmlVariantIsAlwaysDeclined) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "0", 1);  // kPsContentHtml
  setenv("PS_STUB_ORIGIN_CT", "text/html", 1);
  SetAlternates("08:00:1,0c:00:0");
  DaemonServeRequest request = Request("text/html,*/*");
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kHtmlClassicChain, decision.reason);
  // The entry exists and is refused on purpose: the declined class, not cold.
  EXPECT_EQ(kPsServeClassOriginalDeclined, decision.serve_class);
  EXPECT_FALSE(decision.selected);
  EXPECT_TRUE(decision.body.empty());
}

TEST_F(DaemonServeArmTest, ADurableHtmlOriginalIsAlwaysDeclined) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "0", 1);
  setenv("PS_STUB_ORIGIN_CT", "text/html", 1);
  SetAlternates("0c:00:0");
  DaemonServeRequest request = Request("text/html,*/*");
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kHtmlClassicChain, decision.reason);
  EXPECT_EQ(kPsServeClassOriginalDeclined, decision.serve_class);
  EXPECT_FALSE(decision.selected);
  EXPECT_TRUE(decision.body.empty());
}

// The daemon arms send the worker nothing for HTML: an HTML entry, even one
// whose age has run out, is declined, and none of the three serve-side
// notifications goes out for that decision.
TEST_F(DaemonServeArmTest, AnHtmlEntrySendsNoNotification) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "0", 1);  // kPsContentHtml
  setenv("PS_STUB_ORIGIN_CT", "text/html", 1);
  setenv("PS_STUB_INSERTED_AT", "1", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("text/html,*/*");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  ASSERT_STREQ(daemon_serve_reason::kHtmlClassicChain, decision.reason);

  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_FALSE(RefreshNotifyCounted(request, decision, nullptr, nullptr));
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         decision, default_context_,
                                         default_signature_, nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount()) << CallLog();
}

TEST_F(DaemonServeArmTest, AStylesheetIsStillServed) {
  UseStylesheetFamily();
  DaemonServeRequest request = CssRequest("identity");
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOptimizedVariant, decision.reason);
  EXPECT_TRUE(decision.selected);
}

// ---------------------------------------------------------------------------
// D6.4 rule 6: the origin sent a header no serve from the entry can put back.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, AMarkedOriginalDeclinesTheWholeSubstrate) {
  // The optimized variant is PRESENT, servable, and exactly what the client
  // asked for -- and it is declined, because serving it is what would drop the
  // origin's other headers.  A check that only guarded the ORIGINAL serve
  // would leave this the loudest hole in the rule: every optimized URL is
  // served with the header missing and nothing anywhere errors.
  SetAlternates("09:00:1,0c:08:0");
  const DaemonServeDecision decision = Serve(Request("image/webp,*/*"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               decision.reason);
  // DECLINED, not cold and not pending: the entry exists and is being refused
  // on purpose, and the peer publishes a class for exactly that.
  EXPECT_EQ(kPsServeClassOriginalDeclined, decision.serve_class);
  EXPECT_TRUE(decision.body.empty());
  EXPECT_FALSE(decision.selected);
}

TEST_F(DaemonServeArmTest, TheMarkedOriginalIsDeclinedToo) {
  SetAlternates("0c:08:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               decision.reason);
}

// ---------------------------------------------------------------------------
// A cross-origin CORS request: nothing served from here carries the
// Access-Control-Allow-Origin it needs.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, ACorsRequestFallsThroughPastACleanEntry) {
  // The origin sends Access-Control-Allow-Origin only to a request carrying
  // Origin, so the durable original, recorded from one without it, is clean
  // and its optimized variant is servable.  A web font or a crossorigin
  // script asks with Origin, and serving it this copy would hand the
  // browser a response without the header it needs.
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp,*/*");
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, Serve(request).verdict);

  request.origin = "https://www.example.com";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kCorsRequest, decision.reason);
  EXPECT_EQ(kPsServeClassOriginalDeclined, decision.serve_class);
  EXPECT_TRUE(decision.body.empty());
  EXPECT_FALSE(decision.selected);
}

TEST_F(DaemonServeArmTest, ACorsRequestIsNotGivenTheDurableOriginalEither) {
  SetAlternates("0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, Serve(request).verdict);

  request.origin = "null";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kCorsRequest, decision.reason);
  EXPECT_TRUE(decision.body.empty());
}

TEST_F(DaemonServeArmTest, ACorsRequestIsServedWithTheGuardOff) {
  // InPlaceCorsGuard off: the arm serves as it did before the guard.
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp,*/*");
  request.origin = "https://www.example.com";
  DaemonServeReader reader(abi_.get(), cache_);
  reader.set_cors_guard(false);
  const DaemonServeDecision decision = reader.Serve(request, 1100);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOptimizedVariant, decision.reason);
}

// ---------------------------------------------------------------------------
// A request to the page's own origin that carries Origin: module scripts, web
// fonts and crossorigin elements in browsers that send it there too.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, SameOriginNeedsTheBrowsersWordAndAnEqualOrigin) {
  const struct {
    const char* scheme;
    const char* host;
    const char* origin;
    const char* sec_fetch_site;
    bool same;
  } kCases[] = {
      {"https", "a.com", "https://a.com", "same-origin", true},
      {"http", "a.com", "http://a.com", "same-origin", true},
      {"https", "a.com:8443", "https://a.com:8443", "same-origin", true},
      {"https", "a.com:443", "https://a.com", "same-origin", true},
      {"https", "a.com", "https://a.com:443", "same-origin", true},
      {"http", "a.com:80", "http://a.com", "same-origin", true},
      {"https", "A.com", "https://a.COM", "same-origin", true},
      {"http", "[::1]:8080", "http://[::1]:8080", "same-origin", true},
      // Another origin, whatever the browser's field says.
      {"https", "a.com", "https://a.com:8443", "same-origin", false},
      {"https", "a.com:8443", "https://a.com", "same-origin", false},
      {"https", "a.com", "https://a.com:80", "same-origin", false},
      {"http", "a.com", "http://a.com:443", "same-origin", false},
      {"https", "a.com", "http://a.com", "same-origin", false},
      {"http", "a.com", "https://a.com", "same-origin", false},
      {"https", "a.com", "https://www.a.com", "same-origin", false},
      {"https", "a.com", "https://a.com.evil.com", "same-origin", false},
      // Not one serialized origin.
      {"https", "a.com", "null", "same-origin", false},
      {"https", "a.com", "", "same-origin", false},
      {"https", "a.com", "https://", "same-origin", false},
      {"https", "", "https://", "same-origin", false},
      {"https", "a.com", "a.com", "same-origin", false},
      {"https", "a.com", "https://a.com/", "same-origin", false},
      {"https", "a.com", "https://a.com:443/", "same-origin", false},
      {"https", "a.com", "https://u@a.com", "same-origin", false},
      {"https", "a.com", "https://a.com, https://a.com", "same-origin", false},
      {"ftp", "a.com", "ftp://a.com", "same-origin", false},
      // Equal, but the browser does not say so: a CDN that rewrites Host, a
      // browser without the field, a repeated field.
      {"https", "a.com", "https://a.com", "cross-site", false},
      {"https", "a.com", "https://a.com", "same-site", false},
      {"https", "a.com", "https://a.com", "none", false},
      {"https", "a.com", "https://a.com", "", false},
      {"https", "a.com", "https://a.com", "Same-Origin", false},
      {"https", "a.com", "https://a.com", "same-origin, same-origin", false},
      {"https", "a.com", "https://a.com", "same-origin, cross-site", false},
  };
  for (const auto& c : kCases) {
    EXPECT_EQ(c.same, RequestIsSameOrigin(c.scheme, c.host, c.origin,
                                          c.sec_fetch_site))
        << c.scheme << " " << c.host << " | " << c.origin << " | "
        << c.sec_fetch_site;
  }
}

TEST_F(DaemonServeArmTest, ASameOriginRequestIsServedAndVariesOnOrigin) {
  // A stamped source binding, so the entry has a validator.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp,*/*");
  const DaemonServeDecision plain = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, plain.verdict);
  EXPECT_FALSE(plain.vary_origin);
  ASSERT_FALSE(plain.etag.empty());
  const GoogleString plain_vary = ServeVarySelectionTokens(plain);
  const GoogleString plain_etag = plain.etag;

  const GoogleString origin = StrCat(kScheme, "://", kHost);
  request.origin = origin;
  request.sec_fetch_site = "same-origin";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOptimizedVariant, decision.reason);
  EXPECT_EQ(StrCat(plain_vary, ", Origin"), ServeVarySelectionTokens(decision));
  EXPECT_EQ(plain_etag, decision.etag);

  // The 304 for it says the same.
  request.if_none_match = plain_etag;
  const DaemonServeDecision revalidated = Serve(request);
  EXPECT_TRUE(revalidated.not_modified);
  EXPECT_EQ(StrCat(plain_vary, ", Origin"),
            ServeVarySelectionTokens(revalidated));
}

TEST_F(DaemonServeArmTest, ASameOriginRequestIsGivenTheDurableOriginalToo) {
  SetAlternates("0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  const GoogleString origin = StrCat(kScheme, "://", kHost);
  request.origin = origin;
  request.sec_fetch_site = "same-origin";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_TRUE(decision.vary_origin);
}

TEST_F(DaemonServeArmTest, EveryAnswerCanSayThatItVariesOnOrigin) {
  for (bool original_only : {false, true}) {
    SetAlternates("09:00:1,0c:00:0");
    const DaemonServeRequest request = Request("image/webp");
    const GoogleString plain = ServeVarySelectionTokens(Serve(request));
    DaemonServeReader reader(abi_.get(), cache_);
    reader.set_original_only(original_only);
    reader.set_vary_on_origin(true);
    const DaemonServeDecision decision = reader.Serve(request, 1100);
    EXPECT_EQ(original_only ? DaemonServeVerdict::kServeOriginal
                            : DaemonServeVerdict::kServeOptimized,
              decision.verdict);
    EXPECT_THAT(ServeVarySelectionTokens(decision),
                ::testing::EndsWith("Origin"));
    EXPECT_THAT(plain, ::testing::Not(::testing::HasSubstr("Origin")));
  }
}

TEST_F(DaemonServeArmTest, AnEqualOriginAloneIsStillACorsRequest) {
  // A CDN at its own name that fetches with the site's Host and passes the
  // page's Origin on: equal here, two origins in the browser.
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  const GoogleString origin = StrCat(kScheme, "://", kHost);
  request.origin = origin;
  for (const char* site : {"", "cross-site", "same-site"}) {
    request.sec_fetch_site = site;
    const DaemonServeDecision decision = Serve(request);
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict) << site;
    EXPECT_STREQ(daemon_serve_reason::kCorsRequest, decision.reason) << site;
    EXPECT_FALSE(decision.vary_origin) << site;
  }
}

TEST_F(DaemonServeArmTest, AMarkedOriginalDeclinesASameOriginRequestFirst) {
  // The origin sends other headers with this file; no request gets the copy.
  SetAlternates("09:00:1,0c:08:0");
  DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision plain = Serve(request);
  ASSERT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               plain.reason);
  const GoogleString origin = StrCat(kScheme, "://", kHost);
  request.origin = origin;
  request.sec_fetch_site = "same-origin";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               decision.reason);
}

TEST_F(DaemonServeArmTest, WithTheGuardOffASameOriginAnswerIsAsBefore) {
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  const GoogleString origin = StrCat(kScheme, "://", kHost);
  request.origin = origin;
  request.sec_fetch_site = "same-origin";
  DaemonServeReader reader(abi_.get(), cache_);
  reader.set_cors_guard(false);
  const DaemonServeDecision decision = reader.Serve(request, 1100);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.vary_origin);
}

TEST_F(DaemonServeArmTest, ASameOriginRequestAsksForNoOriginRefresh) {
  // The refresh drops the stored variants on the premise that this request
  // records the file again.  A request carrying Origin is never recorded, so
  // each one would drop and rebuild them for nothing.
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  ASSERT_TRUE(Serve(request).stale_variant_expired_by_age);
  const GoogleString origin = StrCat(kScheme, "://", kHost);
  request.origin = origin;
  request.sec_fetch_site = "same-origin";
  const DaemonServeDecision decision = Serve(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_FALSE(decision.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, TheFlagIsReadOffTheByIdOriginalAndNowhereElse) {
  // THE STRUCTURAL FALSE ALL-CLEAR THIS PINS.  The bit lives only on the entry
  // the writer stamped; the optimizer builds its variants with a clear flags
  // byte whatever the original says.  So a marked ORIGINAL beside a variant
  // that carries the bit's value zero -- which is every variant there has ever
  // been -- must still decline, and an arm that took the reading from the
  // selection result would serve every marked URL for ever without a single
  // failing assertion anywhere.
  SetAlternates("09:00:1,0a:00:1,0c:08:0");
  EXPECT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               Serve(Request("image/webp,*/*")).reason);
  // And the read really was the by-id one on the originals sentinel, taken
  // BEFORE any selection: read off the peer's own call log rather than
  // inferred from the verdict.
  const GoogleString log = CallLog();
  const size_t by_id = log.find("read_alternate url=/a/photo.png id=12");
  ASSERT_NE(GoogleString::npos, by_id) << log;
  const size_t best = log.find("read_best");
  EXPECT_TRUE(best == GoogleString::npos || by_id < best) << log;
}

TEST_F(DaemonServeArmTest, AProbeErrorDeclinesTheWholeSubstrate) {
  // THE HOLE THIS CLOSES.  The probe can fail in ways that are neither an
  // answer nor an absence -- busy while the original is re-recorded, an
  // I/O error, a corrupted entry, a closed volume -- and on every one of
  // them the flags byte it reports is zero, which is "no restrictions".
  // Serving on that is the variant leg of a marked URL going out without
  // the origin's other headers and without its `Vary: Accept`, with a full
  // lifetime: the response rule 6 exists to prevent, delivered by the
  // error path.  So every status but found and not-found declines, and the
  // variant below is present, servable and exactly what the client asked
  // for -- the same shape the marked-original case pins, one failure mode
  // further out.
  const int kErrIo = 2, kErrCorrupted = 3, kErrBusy = 6, kErrClosed = 7;
  for (const int status : {kErrIo, kErrCorrupted, kErrBusy, kErrClosed}) {
    SCOPED_TRACE(status);
    SetAlternates("09:00:1,0c:00:0");  // variant beside an UNMARKED original
    char value[8];
    snprintf(value, sizeof(value), "%d", status);
    setenv("PS_STUB_READ_ALT_STATUS", value, 1);
    const DaemonServeDecision decision = Serve(Request("image/webp,*/*"));
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
    EXPECT_STREQ(daemon_serve_reason::kReadFailed, decision.reason);
    // PENDING, not cold and not declined: the entry was not absent and was
    // not refused on purpose, the volume could not answer.  Collapsing the
    // three would report an I/O fault on the volume as an empty cache.
    EXPECT_EQ(kPsServeClassOriginalPending, decision.serve_class);
    EXPECT_FALSE(decision.selected);
    EXPECT_TRUE(decision.body.empty());
    // NOTHING WAS SELECTED: the decline is before the variant is ever
    // considered, which is what "restrictions unknown" requires.  A check
    // placed after the selection would have to un-serve the variant it had
    // already chosen; this one never chooses.
    EXPECT_EQ(GoogleString::npos, CallLog().find("read_best"));
  }
  unsetenv("PS_STUB_READ_ALT_STATUS");
}

TEST_F(DaemonServeArmTest, AnUnmarkedOriginalChangesNothing) {
  // The other half of the discrimination, and the one a "decline everything"
  // implementation would fail: the same family with a CLEAR flags byte is
  // served exactly as before -- the optimized variant, by the ordinary route.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp,*/*"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  EXPECT_STREQ(daemon_serve_reason::kOptimizedVariant, decision.reason);
}

TEST_F(DaemonServeArmTest, OtherFlagBitsOnTheOriginalAreNotThisOne) {
  // The flags byte carries more than one statement and the module sets two of
  // them.  A check that tested the byte for non-zero rather than for the bit
  // would decline every `Accept`-negotiating origin as well -- a whole class
  // of resource silently losing in-place optimization, for a rule that says
  // nothing about it.
  //
  // 0x04 ALONE IS THE ORDINARY STATE for that class, not a contrived one: an
  // origin that negotiates on `Accept` earns the Vary-Accept marker and does
  // NOT earn rule 6's, because `Accept` is a handled `Vary` axis -- the serve
  // arm puts the header back from this very marker.  So this case is what the
  // record arm actually writes for such an origin.
  //
  // WHAT THIS TEST IS AND IS NOT ABOUT: it asserts that the 0x04 marker does
  // not trip rule 6's decline.  It is NOT the assertion that clause (ii)
  // emits `Vary: Accept` -- this fixture is an image, so clause (i) would
  // reach the same emission by a different route, which is exactly why the
  // clause-(ii) tests use a non-image entry.  The origin-declared field is
  // asserted here anyway, since it is the field this marker feeds and it
  // costs one line to say which of the two is being read.
  SetAlternates("09:00:1,0c:04:0");  // 0x04 is the Vary-Accept marker
  const DaemonServeDecision decision = Serve(Request("image/webp,*/*"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_TRUE(decision.vary_accept_origin_declared);
  // ... and the two bits together still decline, on the one that says so.
  SetAlternates("09:00:1,0c:0c:0");
  EXPECT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               Serve(Request("image/webp,*/*")).reason);
}

TEST_F(DaemonServeArmTest, TheRuleSixReasonIsNotTheColdOne) {
  // 6b's whole content: a fall-through for rule 6 and a fall-through for a
  // cold key are different facts about the substrate, and only a distinct
  // reason keeps the partition able to say which happened.  Under one shared
  // `no-entry` a substrate working exactly as ruled is indistinguishable from
  // an empty cache.
  SetAlternates("0c:08:0");
  const DaemonServeDecision marked = Serve(Request("image/webp"));
  SetAlternates("");
  const DaemonServeDecision cold = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, marked.verdict);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, cold.verdict);
  EXPECT_STRNE(marked.reason, cold.reason);
  EXPECT_STREQ(daemon_serve_reason::kNoEntry, cold.reason);
  EXPECT_NE(marked.serve_class, cold.serve_class);
}

TEST_F(DaemonServeArmTest, RefusesUrlsNeitherArmCanNameAnEntryWith) {
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest query = Request("image/webp");
  query.url = "/a/photo.png?v=2";
  EXPECT_STREQ(daemon_serve_reason::kUrlNotKeySafe, Serve(query).reason);

  DaemonServeRequest rewritten = Request("image/webp");
  rewritten.url = "/a/photo.png.pagespeed.ic.0.png";
  EXPECT_STREQ(daemon_serve_reason::kRewrittenUrlShape,
               Serve(rewritten).reason);
}

// ---------------------------------------------------------------------------
// The response state.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, VaryAccentIsEmittedForEitherReasonAndKeptDistinct) {
  // (i) THIS ARM negotiated: an image variant chosen from the client's
  //     Accept.
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeDecision negotiated = Serve(Request("image/webp"));
  EXPECT_TRUE(negotiated.emit_vary_accept);
  EXPECT_TRUE(negotiated.vary_accept_negotiated);
  EXPECT_FALSE(negotiated.vary_accept_origin_declared);

  // (ii) the ORIGIN negotiates on Accept itself.  A durable original, so no
  //      variant selection happened and clause (i) is false -- which is what
  //      makes the two distinguishable rather than one boolean.
  SetAlternates("0c:04:0");
  DaemonServeDecision origin_declared = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, origin_declared.verdict);
  EXPECT_TRUE(origin_declared.emit_vary_accept);
  EXPECT_FALSE(origin_declared.vary_accept_negotiated);
  EXPECT_TRUE(origin_declared.vary_accept_origin_declared);

  // Neither: a non-image entry cannot have been format-negotiated, because
  // the peer's variants for one carry the original format by construction.
  // The durable original here is UNMARKED, which is what makes this the
  // negative case rather than the defect below.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  SetAlternates("08:00:1,0c:00:0");
  DaemonServeDecision css = Serve(Request("text/css,*/*"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, css.verdict);
  EXPECT_FALSE(css.emit_vary_accept);
  EXPECT_FALSE(css.vary_accept_origin_declared);
}

TEST_F(DaemonServeArmTest, ANegotiatedImageServeOwesTheDeviceAxes) {
  // The bytes of a negotiated image serve depend on the device class and
  // Save-Data the classifier read from `User-Agent` and `Save-Data`, so a
  // shared cache keyed on `Accept` alone hands one client's variant to
  // another.  Owed on the exact match, on a FALLBACK hit (a variant written
  // for another class, served under the same URL), and on the 304.
  // A stamped source binding gives the serves a tier-1 validator, without
  // which the 304 leg below could not happen at all.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision exact = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, exact.verdict);
  EXPECT_FALSE(exact.fallback_hit);
  EXPECT_TRUE(exact.vary_image_selection);

  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = exact.etag;
  const DaemonServeDecision revalidated = Serve(conditional);
  ASSERT_TRUE(revalidated.not_modified);
  EXPECT_TRUE(revalidated.vary_image_selection);

  SetAlternates("29:00:1,0c:00:0");
  const DaemonServeDecision fallback = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, fallback.verdict);
  ASSERT_TRUE(fallback.fallback_hit);
  EXPECT_TRUE(fallback.vary_image_selection);
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
            ServeVaryFieldValue(fallback, false));

  // Owed on an image answered with its durable original too, even when the
  // origin itself negotiates on Accept: the statement follows the URL.  Not
  // owed on a stylesheet variant, which is stored at one device class.
  SetAlternates("0c:04:0");
  const DaemonServeDecision original = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  EXPECT_TRUE(original.vary_image_selection);
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
            ServeVaryFieldValue(original, false));

  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeDecision css = Serve(Request("text/css,*/*"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, css.verdict);
  EXPECT_FALSE(css.vary_image_selection);
}

TEST_F(DaemonServeArmTest,
       AnImageOriginalWithAnEmptyFamilyCarriesTheImageVary) {
  // Nothing but the durable original: no variant exists yet.  An AVIF-
  // advertising request answered with the original states the same Vary as
  // one answered with a variant, so a shared cache cannot pin the original.
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(Request("image/avif"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  EXPECT_TRUE(original.vary_image_selection);
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
            ServeVaryFieldValue(original, false));
  EXPECT_EQ("Accept, Save-Data, User-Agent, Sec-CH-DPR",
            ServeVaryFieldValueOnBothLegs(original, false));

  // The set is the one a variant carries.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision variant = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, variant.verdict);
  EXPECT_EQ(ServeVaryFieldValue(variant, false),
            ServeVaryFieldValue(original, false));
}

TEST_F(DaemonServeArmTest, AStylesheetOriginalStillCarriesNoImageVary) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(CssRequest("identity"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  EXPECT_FALSE(original.vary_image_selection);
  EXPECT_FALSE(original.emit_vary_accept);
  EXPECT_EQ("", ServeVaryFieldValue(original, false));
}

TEST_F(DaemonServeArmTest, TheSelectionTakesTheDensityHint) {
  // A desktop browser on a high-density display that says so in Sec-CH-DPR
  // selects the 2x variant, as the peer's own front end would.
  SetAlternates("09:00:1,19:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  EXPECT_EQ(0x09, Serve(request).alternate_id);
  request.sec_ch_dpr = "2";
  const DaemonServeDecision hinted = Serve(request);
  EXPECT_EQ(0x19u, hinted.client_mask);
  EXPECT_EQ(0x19, hinted.alternate_id);
  EXPECT_FALSE(hinted.fallback_hit);
}

TEST_F(DaemonServeArmTest, ClauseTwoSurvivesServingAnOptimizedVariant) {
  // THE CASE CLAUSE (ii) IS ACTUALLY FOR, and the one a durable-original test
  // cannot reach.  A NON-IMAGE resource whose origin negotiates on `Accept`:
  // clause (i) is image-gated and false, so clause (ii) is the only thing that
  // can emit the header -- and once the optimizer has produced a variant, the
  // entry being SERVED is that variant, whose flags byte is clear by
  // construction.  Read the marker off the served entry and the origin's
  // `Vary: Accept` disappears from every optimized response, silently, for
  // exactly the class the record arm admits BECAUSE this clause reproduces it.
  //
  // So the marker is read off the DURABLE ORIGINAL, by id, on both paths.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  SetAlternates("08:00:1,0c:04:0");
  const DaemonServeDecision decision = Serve(Request("text/css,*/*"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x08, decision.alternate_id);
  // The VARIANT's own byte is clear -- stated so the test is visibly about
  // where the answer came from rather than about the answer alone.
  EXPECT_EQ(0, decision.stored_flags & kPsFlagOriginVariesAccept);
  EXPECT_TRUE(decision.vary_accept_origin_declared);
  EXPECT_FALSE(decision.vary_accept_negotiated);
  EXPECT_TRUE(decision.emit_vary_accept);
}

TEST_F(DaemonServeArmTest, ClauseTwoOnAnImageVariantIsNotJustClauseOne) {
  // The same read, on the path where clause (i) would have masked it: an
  // IMAGE whose origin also negotiates on `Accept`.  Both clauses are true
  // here and `emit_vary_accept` cannot tell them apart, so the two are
  // asserted separately -- which is the whole reason the decision carries
  // them as two fields rather than one boolean.
  SetAlternates("09:00:1,0c:04:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0, decision.stored_flags & kPsFlagOriginVariesAccept);
  EXPECT_TRUE(decision.vary_accept_negotiated);
  EXPECT_TRUE(decision.vary_accept_origin_declared);
  EXPECT_TRUE(decision.emit_vary_accept);
}

TEST_F(DaemonServeArmTest, ClauseTwoIsNotReadOffTheServedVariant) {
  // The variant carries 0x04 and its original does not.  Not a shape the peer
  // produces, which is what separates the two reads: the origin's statement is
  // the original's byte, so the answer is false.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  SetAlternates("08:04:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("text/css,*/*"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.vary_accept_origin_declared);
  EXPECT_FALSE(decision.emit_vary_accept);
}

TEST_F(DaemonServeArmTest, AVariantWithoutItsOriginalIsNotServed) {
  // What the origin said about the URL is on the original alone, so without
  // it nothing stored is served, whatever the class.  Cold, as for a key with
  // nothing under it: the request goes out and records the original again.
  struct Case {
    const char* content_type;
    const char* accept;
    const char* alternates;
  } const kCases[] = {
      {"3", "image/webp,*/*", "09:00:1,0a:00:1"},
      {"1", "text/css,*/*;q=0.1", "08:00:1,48:00:1,88:00:1"},
      {"2", "*/*", "08:00:1,48:00:1,88:00:1"},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.alternates);
    setenv("PS_STUB_READ_CONTENT_TYPE", c.content_type, 1);
    SetAlternates(c.alternates);
    for (const bool encoded : {false, true}) {
      DaemonServeRequest request = Request(c.accept);
      request.accept_encoding = "gzip, deflate, br";
      const DaemonServeDecision decision =
          encoded ? ServeEncoded(request) : Serve(request);
      EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
      EXPECT_STREQ(daemon_serve_reason::kNoEntry, decision.reason);
      EXPECT_EQ(kPsServeClassOriginalCold, decision.serve_class);
      EXPECT_FALSE(decision.selected);
      EXPECT_TRUE(decision.body.empty());
    }
  }
}

TEST_F(DaemonServeArmTest, AnOriginalMissingForOneReadStopsThatServeOnly) {
  // An unmarked URL: served, one ordinary answer while the original is away,
  // then served again.
  SetAlternates("09:00:1,0c:00:0");
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,-,00", 1);
  const DaemonServeRequest request = Request("image/webp,*/*");
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, Serve(request).verdict);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, Serve(request).verdict);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, Serve(request).verdict);
}

// The stand-in's table with the peer's replacement order: opening a write
// removes the stored original, and only a close that succeeds stores the new
// one.  The optimized variant is there throughout.
class ReplacingOriginalAbi : public RecordingDaemonAbi {
 public:
  explicit ReplacingOriginalAbi(const DaemonAbi* inner)
      : RecordingDaemonAbi(inner) {
    setenv("PS_STUB_ALTERNATES", "09:00:1", 1);
  }
  int CacheWriteOriginalSite(void* cache, const char* url, const char* host,
                             const char* scheme, const char* site,
                             const PsWriteParams* params,
                             void** out) const override {
    flags_ = params->flags;
    setenv("PS_STUB_ALTERNATES", "09:00:1", 1);
    return RecordingDaemonAbi::CacheWriteOriginalSite(cache, url, host, scheme,
                                                      site, params, out);
  }
  int WriteClose(void* h) const override {
    const int rc = RecordingDaemonAbi::WriteClose(h);
    if (close_rc_ != kPsOk) return close_rc_;
    if (rc == kPsOk) {
      char table[32];
      snprintf(table, sizeof(table), "09:00:1,0c:%02x:0", flags_);
      setenv("PS_STUB_ALTERNATES", table, 1);
    }
    return rc;
  }
  void set_close_rc(int rc) { close_rc_ = rc; }

 private:
  mutable unsigned flags_ = 0;
  int close_rc_ = kPsOk;
};

TEST_F(DaemonServeArmTest, NothingIsServedWhileTheOriginalIsBeingReplaced) {
  // The writer the recorder uses, with a request at every step of the write:
  // no thread and no wait.
  const int kErrNoSpace = 4;
  for (const bool origin_header : {false, true}) {
    SCOPED_TRACE(origin_header);
    ReplacingOriginalAbi abi(abi_.get());
    DaemonRecordInput input;
    input.url = kUrl;
    input.hostname = kHost;
    input.scheme = kScheme;
    input.site = kSite;
    input.content_type = "image/png";
    input.cache_control_lines.push_back("public, max-age=600");
    input.content_length = 11;
    input.accept = "image/webp,*/*";
    input.user_agent = kUaDesktop;
    input.accept_encoding = "identity";
    input.response_headers = {{"Content-Type", "image/png"},
                              {"Cache-Control", "public, max-age=600"}};
    if (origin_header) {
      input.response_headers.push_back({"X-Origin-Header", "1"});
    }
    const DaemonRecordDecision record =
        EvaluateDaemonRecordGate(abi, input, 1000);
    ASSERT_NE(DaemonRecordVerdict::kRefuse, record.verdict) << record.reason;
    ASSERT_EQ(origin_header,
              (record.params.flags & kPsFlagOriginHeadersNotReproducible) != 0);

    const auto serve = [&] {
      DaemonServeReader reader(&abi, cache_);
      return reader.Serve(Request("image/webp,*/*"), 1100).verdict;
    };
    // With its original stored: optimized, or declined for the origin's
    // header.
    const DaemonServeVerdict stored = origin_header
                                          ? DaemonServeVerdict::kFallThrough
                                          : DaemonServeVerdict::kServeOptimized;
    const auto store = [&](int close_rc, bool abandon) {
      abi.set_close_rc(close_rc);
      DaemonRecordWriter writer(&abi, cache_);
      ASSERT_EQ(kPsOk, writer.Begin(input, record));
      EXPECT_EQ(DaemonServeVerdict::kFallThrough, serve());
      ASSERT_EQ(kPsOk, writer.Append("hello world", 11));
      EXPECT_EQ(DaemonServeVerdict::kFallThrough, serve());
      if (abandon) {
        writer.Abandon();
      } else {
        EXPECT_EQ(close_rc, writer.Commit());
      }
    };

    store(kPsOk, false);
    EXPECT_EQ(stored, serve());
    store(kPsOk, false);  // again, over a stored one
    EXPECT_EQ(stored, serve());

    // A write that failed or was dropped leaves no original: the ordinary
    // path, for as long as it takes, until the next one succeeds.
    store(kErrNoSpace, false);
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, serve());
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, serve());
    store(kPsOk, true);
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, serve());
    store(kPsOk, false);
    EXPECT_EQ(stored, serve());
  }
}

TEST_F(DaemonServeArmTest, TheMediaTypeAndTheServedBytesAgree) {
  // THE PAIR IS THE ASSERTION, and it is stated as one because the two
  // halves used to be independently correct and add up to a wrong response:
  // an AVIF variant, selected from an `Accept` that advertised AVIF, stamped
  // with `Vary: Accept` -- and emitted with the origin's `image/png`.  A
  // client decodes by the media type, so the response failed in the consumer
  // past every check this path makes, and a shared cache stored the
  // mislabelling with it.
  setenv("PS_STUB_ORIGIN_CT", "image/png", 1);
  setenv("PS_STUB_BODY_MAGIC", "0000002066747970617669660000", 1);  // ftypavif
  SetAlternates("0a:00:1,0c:00:0");
  std::unique_ptr<DaemonServeReader> avif_reader;
  const DaemonServeDecision avif =
      ServeHoldingBytes(Request("image/avif,image/webp"), &avif_reader);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, avif.verdict);
  EXPECT_EQ("avif", SniffFormat(avif.body));
  EXPECT_EQ("image/avif", avif.content_type);

  setenv("PS_STUB_BODY_MAGIC", "5249464620000000574542505650382000", 1);
  SetAlternates("09:00:1,0c:00:0");
  std::unique_ptr<DaemonServeReader> webp_reader;
  const DaemonServeDecision webp =
      ServeHoldingBytes(Request("image/webp"), &webp_reader);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, webp.verdict);
  EXPECT_EQ("webp", SniffFormat(webp.body));
  EXPECT_EQ("image/webp", webp.content_type);
}

TEST_F(DaemonServeArmTest,
       AConvertedSlotHoldingUnconvertedBytesIsNotRelabelled) {
  // THE CASE THAT MAKES THE MASK THE WRONG SOURCE, and it is not
  // hypothetical: seven corpus units are exactly this.  The peer fills a
  // CONVERTED-format slot with the ORIGINAL bytes when the conversion does
  // not pay for itself -- an animated GIF among them -- so an entry sitting
  // at the AVIF id can hold GIF.  A rule that read the id's format field
  // would label these `image/avif`, which is the same defect this whole
  // rule exists to close, in the opposite direction, on responses that were
  // correct before it.
  setenv("PS_STUB_ORIGIN_CT", "image/gif", 1);
  setenv("PS_STUB_BODY_MAGIC", "474946383961", 1);  // GIF89a
  SetAlternates("0a:00:1,0c:00:0");
  std::unique_ptr<DaemonServeReader> reader;
  const DaemonServeDecision decision =
      ServeHoldingBytes(Request("image/avif,image/webp"), &reader);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  // The entry really is at the AVIF id -- so this is the disagreement, not
  // its absence.
  EXPECT_EQ(kPsImageFormatAvif, ServeImageFormat(decision.stored_mask));
  EXPECT_EQ("gif", SniffFormat(decision.body));
  EXPECT_EQ("image/gif", decision.content_type);
}

TEST_F(DaemonServeArmTest, AnUnconvertedServeStillCarriesTheOriginsOwnField) {
  // The other half of the rule, and the reason it is not "always derive".
  // A format the sniff does not name has exactly one source -- the origin's
  // field -- and a rule that answered anyway would relabel every SVG, every
  // ICO and every format added after this list was written.
  setenv("PS_STUB_ORIGIN_CT", "image/svg+xml", 1);
  setenv("PS_STUB_BODY_MAGIC", "3c7376672078", 1);  // "<svg x"
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  EXPECT_EQ("image/svg+xml", original.content_type);

  // And a same-format re-encode, where the origin's field and the bytes
  // already agree and the rule has nothing to change.
  setenv("PS_STUB_ORIGIN_CT", "image/jpeg", 1);
  setenv("PS_STUB_BODY_MAGIC", "ffd8ffe0", 1);
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeDecision reencode = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, reencode.verdict);
  EXPECT_EQ(kPsImageFormatOriginal, ServeImageFormat(reencode.stored_mask));
  EXPECT_EQ("image/jpeg", reencode.content_type);
}

TEST_F(DaemonServeArmTest, ANonImageVariantIsNeverRelabelled) {
  // The class gate, exercised where it is discriminating rather than where
  // it is free: this stylesheet's stored bytes begin with a PNG signature,
  // so the sniff alone would answer `image/png` for it.  A css unit cannot
  // become an image because of what its first eight bytes happen to be.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  setenv("PS_STUB_BODY_MAGIC", "89504e470d0a1a0a", 1);
  SetAlternates("08:00:1,0c:00:0");
  std::unique_ptr<DaemonServeReader> reader;
  const DaemonServeDecision decision =
      ServeHoldingBytes(Request("text/css,*/*"), &reader);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ("png", SniffFormat(decision.body));
  EXPECT_EQ("text/css", decision.content_type);
}

// ---------------------------------------------------------------------------
// `Vary`, composed once for both legs of the response.
// ---------------------------------------------------------------------------

namespace {

// A decision carrying only the fields the `Vary` composition reads.  Built
// by hand rather than served, because the property under test is about the
// two LEGS of one response and a reader hands back one leg at a time.
//
// `body` is the caller's and outlives the decision, which borrows it -- the
// same ownership the real decision has.
DaemonServeDecision VaryDecision(bool emit_vary_accept, bool not_modified,
                                 const GoogleString& body) {
  DaemonServeDecision decision;
  decision.emit_vary_accept = emit_vary_accept;
  decision.not_modified = not_modified;
  decision.body = StringPiece(body);
  return decision;
}

}  // namespace

TEST_F(DaemonServeArmTest, TheTwoLegsOfOneResponseStateTheSameVary) {
  // THE DEFECT, STATED AS THE PROPERTY IT BROKE.  A 200 went out with
  // `Vary: Accept, Accept-Encoding` -- `Accept` from this arm, the encoding
  // token from the compressor the seam hands the body to -- and the 304 that
  // revalidated the very same entry seconds later went out with
  // `Vary: Accept`.  A cache updates its stored header fields from a 304
  // (RFC 9111 4.3.4), so it was told the response varies on a NARROWER set
  // than the one it had keyed on.
  //
  // The 200's set is what this arm composes PLUS what the compressor stamps;
  // the 304's is what this arm composes alone.  The two must be equal.
  const GoogleString big(kServeCompressorPassThroughBytes + 1, 'a');

  const GoogleString two_hundred =
      ServeVaryFieldValue(VaryDecision(true, false, big), true);
  const GoogleString not_modified =
      ServeVaryFieldValue(VaryDecision(true, true, big), true);
  // The 200 leg leaves the encoding token to the compressor and says so by
  // not carrying it; the 304 leg is the only emitter left and carries it.
  EXPECT_EQ("Accept", two_hundred);
  EXPECT_EQ("Accept, Accept-Encoding", not_modified);
  EXPECT_EQ(StrCat(two_hundred, ", Accept-Encoding"), not_modified);
}

TEST_F(DaemonServeArmTest, TheEncodingTokenTracksTheCompressorsOwnDecision) {
  // The compressor passes a response through uncompressed when it can
  // already see the body is smaller than what compressing it would add, and
  // it takes that shortcut BEFORE the line that states the axis -- so a
  // small 200 carries no `Vary: Accept-Encoding` at all.  A 304 leg that
  // stated the axis unconditionally would then disagree with its own 200 in
  // the OTHER direction, which is the same defect with the sign flipped.
  const GoogleString over(kServeCompressorPassThroughBytes + 1, 'a');
  const GoogleString at(kServeCompressorPassThroughBytes, 'a');
  const GoogleString empty;

  EXPECT_EQ("Accept-Encoding",
            ServeVaryFieldValue(VaryDecision(false, true, over), true));
  EXPECT_EQ("", ServeVaryFieldValue(VaryDecision(false, true, at), true));

  // A media type the seam does not hand to the compressor -- every image --
  // has no encoding axis on either leg.
  EXPECT_EQ("", ServeVaryFieldValue(VaryDecision(false, true, over), false));
  EXPECT_EQ("Accept",
            ServeVaryFieldValue(VaryDecision(true, true, over), false));

  // And a response that varies on nothing says nothing, on either leg.
  EXPECT_EQ("", ServeVaryFieldValue(VaryDecision(false, false, over), true));
  EXPECT_EQ("", ServeVaryFieldValue(VaryDecision(false, true, empty), true));
}

TEST_F(DaemonServeArmTest, TheCompressorFloorIsTheCompressorsOwnArithmetic) {
  // THE CONSTANT ITSELF, ABSOLUTELY, and not a case that computes its inputs
  // from it: every other case here builds a body at
  // `kServeCompressorPassThroughBytes` plus or minus one, so the pair moves
  // WITH the constant and any value at all satisfies them. A mirrored number
  // whose only test is written in terms of itself is not mirrored, it is
  // copied and unchecked.
  //
  // The arithmetic is the compressor's, at the line where it decides a
  // response is too small to be worth compressing: the gzip header it would
  // prepend (10), the gzip trailer it would append (8), and the 50 bytes it
  // budgets for the `Content-Encoding` and `Vary` fields and the validator
  // suffix that go with them. It compresses when the body is LARGER than
  // that sum, so the largest body it passes through is the sum itself.
  static_assert(kServeCompressorPassThroughBytes == 10 + 8 + 50,
                "the compressor's small-response arithmetic moved");
  EXPECT_EQ(68u, kServeCompressorPassThroughBytes);

  // AND THE BOUNDARY IN LITERALS, on both sides, so the pair is a statement
  // about 68 and 69 rather than about whatever the constant happens to say.
  const GoogleString at_the_floor(68, 'a');
  const GoogleString over_the_floor(69, 'a');
  EXPECT_EQ("",
            ServeVaryFieldValue(VaryDecision(false, true, at_the_floor), true));
  EXPECT_EQ(
      "Accept-Encoding",
      ServeVaryFieldValue(VaryDecision(false, true, over_the_floor), true));
}

TEST_F(DaemonServeArmTest, TheCompressorIsAskedAboutTheTypeGoingOut) {
  // THE TWO SIDES OF THE SELECTION ARE NOT INTERCHANGEABLE, and the case is
  // built on a pair that falls on OPPOSITE sides of the question the caller
  // asks with the answer -- whether the serving layer hands this response to
  // its compressor at all. A stylesheet is handed to it; a converted image
  // is not. So collapsing the selection to the request's inherited type does
  // not merely name a different string, it states the encoding axis for a
  // response the compressor never sees, or omits it for one it does.
  DaemonServeDecision decision;

  // The substrate's own case: the URL maps to one type, the bytes going out
  // are another, and the decision's is the one that will be written and
  // therefore the one the compressor is given.
  decision.content_type = "image/avif";
  EXPECT_STREQ("image/avif", ServeCompressorMediaType(decision, "text/css"));

  // And the other direction, so the case is about the SELECTION rather than
  // about images.
  decision.content_type = "text/css";
  EXPECT_STREQ("text/css", ServeCompressorMediaType(decision, "image/png"));

  // No decision type is the one case where the inherited type is the right
  // answer: nothing writes a `Content-Type`, so the compressor really does
  // see the one the request came in with.
  decision.content_type.clear();
  EXPECT_STREQ("image/png", ServeCompressorMediaType(decision, "image/png"));

  // Null is an ordinary value on that side and is passed through, because
  // the predicate downstream answers false for it and that is the correct
  // answer for a response with no media type at all.
  EXPECT_EQ(nullptr, ServeCompressorMediaType(decision, nullptr));
}

TEST_F(DaemonServeArmTest, A304StillCarriesTheRepresentationItRevalidates) {
  // THE FACT THE 304 LEG'S ANSWER RESTS ON, pinned because it is a silent
  // dependency: the encoding token is composed against the LENGTH of the
  // representation, and on a 304 that length is only knowable because the
  // decision still carries the entry's bytes.  Clear the body on a
  // not-modified decision as an "it is not sent anyway" tidy-up and the 304
  // silently stops declaring the axis for every representation, with no
  // test between that change and the wire.
  // A stamped source binding, so the conditional leg revalidates a real
  // tier-1 tag rather than being unable to match one at all.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision first = Serve(Request("image/webp"));
  ASSERT_FALSE(first.body.empty());

  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = first.etag;
  const DaemonServeDecision second = Serve(conditional);
  ASSERT_TRUE(second.not_modified);
  EXPECT_EQ(first.body.size(), second.body.size());
}

TEST_F(DaemonServeArmTest, CacheControlComesFromTheStoredOriginState) {
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  // The directive ORDER is the real library's, which the stand-in was
  // corrected to match: pinning the stand-in's own spelling would have been a
  // test of the harness rather than of the emitter.
  EXPECT_EQ("must-revalidate, max-age=600", decision.cache_control);
  // SWR IS NEVER SYNTHESIZED.  The peer's SAFE mode cannot produce one, and
  // this arm asks for no other mode.
  EXPECT_TRUE(decision.cache_control.find("stale-while-revalidate") ==
              GoogleString::npos);
}

TEST_F(DaemonServeArmTest, AnImageForAnotherDeviceGetsAShortLifetime) {
  // 0x29 carries Save-Data, this client sends none: the bytes were made for
  // another client, and a shared cache must not keep them for the full 600.
  // The origin's tag gives the entry an identity, so a validator is minted.
  setenv("PS_STUB_ORIGIN_ETAG", "\"v1\"", 1);
  SetAlternates("29:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_TRUE(decision.fallback_hit);
  EXPECT_EQ("must-revalidate, max-age=60", decision.cache_control);
  EXPECT_TRUE(decision.device_fallback_lifetime);
  // The age is reported as it is, not reset for the shorter lifetime.
  EXPECT_EQ(100u, decision.age_seconds);

  // A revalidation is told the same lifetime, or a cache would refresh its
  // stored copy to the long one (RFC 9111 4.3.4).
  const GoogleString etag = decision.etag;
  ASSERT_FALSE(etag.empty());
  request.if_none_match = etag;
  const DaemonServeDecision revalidated = Serve(request);
  EXPECT_TRUE(revalidated.not_modified);
  EXPECT_EQ("must-revalidate, max-age=60", revalidated.cache_control);
}

TEST_F(DaemonServeArmTest, AnImagesOwnVariantKeepsItsLifetime) {
  // Pins the other side of the cap.  Once the client's own variant is the one
  // selected the full lifetime returns, so the shortening ends by itself.
  SetAlternates("29:00:1,09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(0x09, decision.alternate_id);
  EXPECT_FALSE(decision.fallback_hit);
  EXPECT_EQ("must-revalidate, max-age=600", decision.cache_control);
  // Not marked, so a port leaves whatever its server made of the field alone.
  EXPECT_FALSE(decision.device_fallback_lifetime);
}

TEST_F(DaemonServeArmTest, AFallbackOnTheFormatAxisKeepsItsLifetime) {
  // Same device, other format: the same picture, and a format that is never
  // produced would otherwise shorten the lifetime for good.
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(0x08, decision.alternate_id);
  ASSERT_TRUE(decision.fallback_hit);
  EXPECT_EQ("must-revalidate, max-age=600", decision.cache_control);
  EXPECT_FALSE(decision.device_fallback_lifetime);
}

TEST_F(DaemonServeArmTest, AStylesheetForAnotherDeviceKeepsItsLifetime) {
  // A stylesheet is not resolution-bound; the cap is for images.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // kPsContentCss
  SetAlternates("28:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_TRUE(decision.fallback_hit);
  EXPECT_EQ("must-revalidate, max-age=600", decision.cache_control);
  EXPECT_FALSE(decision.device_fallback_lifetime);
}

TEST_F(DaemonServeArmTest, OnlyAFreshVerdictServesTheStoredCopy) {
  // FAIL CLOSED.  The entry below is fresh by every stored field; only the
  // verdict the peer hands back varies.  FRESH (0) is the one verdict that
  // positively allows reuse.  Everything else falls through to the origin:
  // the retired stale-serve value (1), the peer's serve-with-no-cache
  // verdict (2), the revalidate verdict (3), and values no peer this module
  // was built against returns (4, 99) -- an unrecognised verdict is not a
  // licence to serve.
  SetAlternates("09:00:1,0c:00:0");
  setenv("PS_STUB_FRESHNESS_VERDICT", "0", 1);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized,
            Serve(Request("image/webp")).verdict);
  for (const char* verdict : {"1", "2", "3", "4", "99"}) {
    setenv("PS_STUB_FRESHNESS_VERDICT", verdict, 1);
    const DaemonServeDecision decision = Serve(Request("image/webp"));
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict) << verdict;
    EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason)
        << verdict;
    EXPECT_TRUE(decision.body.empty()) << verdict;
    EXPECT_FALSE(decision.selected) << verdict;
    // The entry is not age-expired, so no verdict marks it for a refresh.
    EXPECT_FALSE(decision.stale_variant_expired_by_age) << verdict;
  }

  // AGED OUT, the marker is still earned only by the revalidate verdict: a
  // verdict that is not one, known or not, never marks the variant set for
  // the origin-refresh purge, however old the entry is.
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  for (const char* verdict : {"2", "99"}) {
    setenv("PS_STUB_FRESHNESS_VERDICT", verdict, 1);
    const DaemonServeDecision decision = Serve(Request("image/webp"));
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict) << verdict;
    EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason)
        << verdict;
    EXPECT_FALSE(decision.stale_variant_expired_by_age) << verdict;
  }
}

TEST_F(DaemonServeArmTest, AStoredNoStoreOrSharedPrivateEntryIsNotServed) {
  // The peer's own answer for an entry that should never have been stored
  // in a shared cache -- `no-store`, or `private` -- is SERVE_NO_CACHE, and
  // this arm does not serve on it.  No forced verdict here: the stored flags
  // alone take the entry to the origin, young as it is, and it is not an
  // age expiry.
  //   0x0208 = header present + private
  //   0x0204 = header present + no-store
  SetAlternates("09:00:1,0c:00:0");
  for (const char* flags : {"520", "516"}) {
    setenv("PS_STUB_ORIGIN_CCFLAGS", flags, 1);
    const DaemonServeDecision decision = Serve(Request("image/webp"));
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict) << flags;
    EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason)
        << flags;
    EXPECT_TRUE(decision.body.empty()) << flags;
    EXPECT_FALSE(decision.stale_variant_expired_by_age) << flags;
  }
}

TEST_F(DaemonServeArmTest, AFarFutureInsertTimeIsTreatedAsExpired) {
  // The peer's age clamp: an insert stamp more than 60 s ahead of the clock
  // is corrupt and reads as the maximum age -- stale, and an age expiry --
  // while one within 60 s is clock skew and reads as age 0.
  SetAlternates("09:00:1,0c:00:0");
  setenv("PS_STUB_INSERTED_AT", "1160", 1);  // now is 1100: 60 s ahead
  const DaemonServeDecision skewed = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, skewed.verdict);
  EXPECT_EQ(0u, skewed.age_seconds);

  setenv("PS_STUB_INSERTED_AT", "1161", 1);  // 61 s ahead
  const DaemonServeDecision corrupt = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, corrupt.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, corrupt.reason);
  EXPECT_TRUE(corrupt.body.empty());
  EXPECT_TRUE(corrupt.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, AnOriginNoCacheEntryIsNeverServedWhileFresh) {
  // THE PEER'S 1.18 RULE: `no-cache` means "revalidate before each use",
  // bare or qualified alike, so a stored entry carrying it is not served
  // however young it is (inserted at 1000, now 1100, max-age 600).  The
  // qualified case is the one without the verified bit -- every entry
  // written before 1.18, and any `no-cache` that names more than
  // Set-Cookie -- and it stays blanket too.
  //   0x2201 = header present + no-cache + bare
  //   0x1201 = header present + no-cache + qualified (not verified)
  //   0x3201 = both forms on the line
  SetAlternates("09:00:1,0c:00:0");
  for (const char* flags : {"8705", "4609", "12801"}) {
    setenv("PS_STUB_ORIGIN_CCFLAGS", flags, 1);
    const DaemonServeDecision decision = Serve(Request("image/webp"));
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict) << flags;
    EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason)
        << flags;
    EXPECT_TRUE(decision.body.empty()) << flags;
    EXPECT_FALSE(decision.stale_variant_expired_by_age) << flags;
  }
}

TEST_F(DaemonServeArmTest, ASetCookieOnlyNoCacheIsServedOnItsLifetime) {
  // The one `no-cache` that is not blanket: qualified, verified to name only
  // Set-Cookie (a field no cache hit carries), bare clear.  It is judged on
  // its lifetime like any other entry, and the directive is not relayed --
  // relaying it as a plain `no-cache` would forbid downstream reuse the
  // origin allowed.
  //   0x9201 = header present + no-cache + qualified + verified
  setenv("PS_STUB_ORIGIN_CCFLAGS", "37377", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision fresh = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, fresh.verdict);
  EXPECT_EQ("must-revalidate, max-age=600", fresh.cache_control);

  // Aged out, it falls through like any other entry -- and, unlike a blanket
  // `no-cache`, that IS an age-based expiry of the selected variant.
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  const DaemonServeDecision stale = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, stale.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, stale.reason);
  EXPECT_TRUE(stale.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, AStaleEntryFallsThroughInsteadOfBeingServed) {
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_TRUE(decision.body.empty());
}

TEST_F(DaemonServeArmTest, AnEntryExactlyAtItsLifetimeFallsThrough) {
  // THE BOUNDARY, on both sides.  A response is fresh only while its age is
  // BELOW its lifetime (RFC 9111 section 4.2, and the peer's evaluator):
  // one second short of max-age=600 is served, exactly 600 is not -- and
  // that one is a genuine age-based expiry of the selected variant.
  SetAlternates("09:00:1,0c:00:0");
  setenv("PS_STUB_INSERTED_AT", "501", 1);  // now is 1100: age 599
  const DaemonServeDecision young = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, young.verdict);
  EXPECT_EQ(599u, young.age_seconds);

  setenv("PS_STUB_INSERTED_AT", "500", 1);  // now is 1100: age 600
  const DaemonServeDecision at_lifetime = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, at_lifetime.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, at_lifetime.reason);
  EXPECT_TRUE(at_lifetime.body.empty());
  EXPECT_TRUE(at_lifetime.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, ANonStatedLifetimeIsServedOnTheTypeDefault) {
  // THE PEER'S REAL ARITHMETIC, which this suite used to assume was the
  // opposite.  An entry whose stored state records neither a lifetime nor
  // a `Cache-Control` line is served on the peer evaluator's content-type
  // default -- 3600 s for an image, 300 s for a stylesheet or script --
  // and the emitted `Cache-Control` relays that default downstream.  The
  // stand-in used to model zero-lifetime as refused, which is what let an
  // `Expires`-only origin be stored as silence: nothing here disagreed.
  // The record arm now derives that lifetime (see the record suite), so
  // the state below is the residual one -- an entry recorded before that,
  // or by a caller that stated no lifetime at all -- and it is served,
  // which is exactly why the derivation has to happen at record time.
  setenv("PS_STUB_ORIGIN_MAXAGE", "0", 1);
  setenv("PS_STUB_ORIGIN_CCFLAGS", "0", 1);  // no lifetime was stated
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision image = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, image.verdict);
  EXPECT_EQ("must-revalidate, max-age=3600", image.cache_control);

  UseStylesheetFamily();
  const DaemonServeDecision css = Serve(CssRequest("identity"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, css.verdict);
  EXPECT_EQ("must-revalidate, max-age=300", css.cache_control);
  unsetenv("PS_STUB_ORIGIN_CCFLAGS");
  setenv("PS_STUB_ORIGIN_MAXAGE", "600", 1);
}

TEST_F(DaemonServeArmTest, AnExpiresDerivedLifetimeGovernsTheServe) {
  // What the record gate now stamps for an origin that stated its lifetime
  // only through `Expires`: the derived max-age with the header-present
  // bit, so the evaluator takes the origin's lifetime rather than its
  // content-type default.  Ten minutes of `Expires` is ten minutes of
  // serving, not 3600 of it.
  setenv("PS_STUB_ORIGIN_MAXAGE", "600", 1);
  setenv("PS_STUB_ORIGIN_CCFLAGS", "512", 1);  // 0x0200: lifetime stated
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ("must-revalidate, max-age=600", decision.cache_control);
  unsetenv("PS_STUB_ORIGIN_CCFLAGS");
}

TEST_F(DaemonServeArmTest, AnExpiredExpiresEntryIsNotServedFresh) {
  // `Expires` in the past: the gate stores 0 with the lifetime-stated bit,
  // the same stored state an explicit `max-age=0` produces -- not freshly
  // cacheable, refused at serve, and the request falls through to the
  // origin, which is the revalidation.  Without the bit this entry would
  // be served on the image default instead; see the test above it.
  setenv("PS_STUB_ORIGIN_MAXAGE", "0", 1);
  setenv("PS_STUB_ORIGIN_CCFLAGS", "512", 1);  // 0x0200: lifetime stated
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_TRUE(decision.body.empty());
  unsetenv("PS_STUB_ORIGIN_CCFLAGS");
  setenv("PS_STUB_ORIGIN_MAXAGE", "600", 1);
}

TEST_F(DaemonServeArmTest, AClientForcedReloadFallsThrough) {
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.cache_control = "no-cache";
  EXPECT_EQ(DaemonServeVerdict::kFallThrough,
            ServeHonouringReloads(request).verdict);
}

TEST_F(DaemonServeArmTest, AClientReloadIsServedFromTheCopyUnlessHonoured) {
  // The switch is OFF by default: a reload is a request like any other.
  SetAlternates("09:00:1,0c:00:0");
  for (const char* cache_control : {"no-cache", "max-age=0"}) {
    DaemonServeRequest request = Request("image/webp");
    request.cache_control = cache_control;
    const DaemonServeDecision served = Serve(request);
    EXPECT_EQ(DaemonServeVerdict::kServeOptimized, served.verdict)
        << cache_control;
    EXPECT_TRUE(served.client_reload_ignored) << cache_control;
    EXPECT_FALSE(ServeHonouringReloads(request).client_reload_ignored);
    EXPECT_EQ(DaemonServeVerdict::kFallThrough,
              ServeHonouringReloads(request).verdict)
        << cache_control;
  }
  DaemonServeRequest pragma = Request("image/webp");
  pragma.pragma = "no-cache";
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, Serve(pragma).verdict);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough,
            ServeHonouringReloads(pragma).verdict);
  EXPECT_FALSE(Serve(Request("image/webp")).client_reload_ignored);
  // Honoured, an ordinary request still gets the copy.
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized,
            ServeHonouringReloads(Request("image/webp")).verdict);
}

TEST_F(DaemonServeArmTest, AnAgeExpiredVariantIsMarkedForTheOriginRefresh) {
  // THE DEFECT, at the one point the arm can still see it.  The stored
  // variant's stamped cache_inserted_at / origin_max_age make it older than
  // its effective lifetime at request time, so the arm declines it on
  // freshness -- and because the expiry is genuinely age-based, the decision
  // carries the marker the seam answers with the origin-refreshed sentinel.
  // Without the sentinel the worker's processed-set dedup answers every
  // later plain notification "already processed, skipping", and the URL
  // re-fetches from the origin on every request, for ever.
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_TRUE(decision.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, AFreshVariantIsServedAndMarkedForNothing) {
  // The steady state: served, and the marker stays clear.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, AClientForcedReloadIsNotAnExpiry) {
  // THE FIRST ABI GUARANTEE, pinned where the arm relies on it.  A forced
  // reload reaches the SAME revalidate verdict, but the peer's evaluator
  // reports expired_by_age = false: the client demanded revalidation, which
  // says nothing about whether the stored variants are outdated.  Ungated,
  // any anonymous client could purge a URL's entire optimized variant set
  // with a plain reload (Cache-Control: max-age=0) -- the abuse case the
  // peer added the distinction for.
  //
  // THE ENTRY IS ALREADY AGE-EXPIRED, and that is what makes the case
  // discriminating: inserted at 1, requested at 1100, max-age 600, so
  // is_stale is set and ONLY the evaluator's force-revalidate clause keeps
  // expired_by_age clear.  On a fresh entry the flag would be clear either
  // way and the pin would be vacuous -- a stand-in missing that clause would
  // stay green.
  setenv("PS_STUB_INSERTED_AT", "1", 1);
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.cache_control = "no-cache";
  const DaemonServeDecision decision = ServeHonouringReloads(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_FALSE(decision.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, AnOriginNoCacheEntryIsNotAnExpiry) {
  // THE SECOND ABI GUARANTEE, and the discriminating half of the pin: the
  // entry here IS age-expired (inserted at 1, now 1100, max-age 600), so
  // what keeps the marker clear is the no-cache half of the peer's rule and
  // nothing else.  Origin no-cache content is permanently "stale" by
  // definition -- every use revalidates -- and counting that as expiry
  // would churn the worker's purge -> re-optimize cycle on every request
  // for a very common CMS default.  The stand-in is taught the peer's exact
  // rule (expired_by_age = !no_cache && age >= lifetime) for this case.
  //
  // 0x2201 = Cache-Control header present (0x0200) + bare no-cache (0x2000)
  // + the no-cache bit itself (0x0001), which is the combination the peer's
  // parser stamps for a bare `no-cache` line.
  setenv("PS_STUB_INSERTED_AT", "1", 1);
  setenv("PS_STUB_ORIGIN_CCFLAGS", "8705", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_FALSE(decision.stale_variant_expired_by_age);
  // PS_STUB_ORIGIN_CCFLAGS is cleared by TearDown, so a fatal failure above
  // cannot leak the flags into a later test.
}

TEST_F(DaemonServeArmTest, AnAgeExpiredOriginalIsNotMarkedForTheRefresh) {
  // negotiated == false: the durable original's own freshness decline never
  // carries the marker, however age-expired it is.  The sentinel exists to
  // purge a stale VARIANT set; an original-only entry has none, and its
  // fall-through converges by the ordinary record -> notify path -- the
  // same one a cold key takes.
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  SetAlternates("0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNeedsRevalidation, decision.reason);
  EXPECT_FALSE(decision.stale_variant_expired_by_age);
}

TEST_F(DaemonServeArmTest, ConditionalOnTheDerivedTagYields304) {
  // The entry's identity is its origin validator (tier 2): the derived tag
  // below is minted from it, which is also what makes the closing check
  // discriminating -- the tag the origin itself would send must not
  // validate the plane that was derived from it.
  setenv("PS_STUB_ORIGIN_ETAG", "\"origin-tag\"", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision first = Serve(Request("image/webp"));
  ASSERT_FALSE(first.etag.empty());

  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = first.etag;
  const DaemonServeDecision second = Serve(conditional);
  EXPECT_TRUE(second.not_modified);
  // The serve still HAPPENED and still has its class: a 304 is a serve.
  EXPECT_EQ(kPsServeClassOptimized, second.serve_class);

  // The origin's own tag does not validate the derived plane.
  DaemonServeRequest cross = Request("image/webp");
  cross.if_none_match = "\"origin-tag\"";
  EXPECT_FALSE(Serve(cross).not_modified);
}

TEST_F(DaemonServeArmTest, EveryHitReportsHowOldTheEntryIs) {
  // `Age` is not optional and it is not cosmetic.  What goes out carries the
  // entry's full remaining lifetime, so a cache downstream told
  // `max-age=600` and not told the response is already 100 seconds old keeps
  // it for 700.  The value was being computed by the peer's freshness
  // evaluator and discarded.
  setenv("PS_STUB_INSERTED_AT", "1000", 1);  // now is 1100
  SetAlternates("09:00:1,0c:00:0");
  EXPECT_EQ(100u, Serve(Request("image/webp")).age_seconds);
  setenv("PS_STUB_INSERTED_AT", "1090", 1);
  EXPECT_EQ(10u, Serve(Request("image/webp")).age_seconds);
}

TEST_F(DaemonServeArmTest, IfModifiedSinceIsHonouredOnTheOriginPlaneOnly) {
  setenv("PS_STUB_ORIGIN_LM", "1000000000", 1);  // 2001-09-09T01:46:40Z
  const char kAtTheStamp[] = "Sun, 09 Sep 2001 01:46:40 GMT";
  const char kBeforeIt[] = "Sat, 08 Sep 2001 01:46:40 GMT";

  // A DURABLE-ORIGINAL serve is the one response this arm puts the origin's
  // own `Last-Modified` on, so it is the one response an `If-Modified-Since`
  // can be answered over.
  SetAlternates("0c:00:0");
  DaemonServeRequest fresh_enough = Request("image/webp");
  fresh_enough.if_modified_since = kAtTheStamp;
  const DaemonServeDecision matched = Serve(fresh_enough);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, matched.verdict);
  EXPECT_TRUE(matched.not_modified);

  DaemonServeRequest older = Request("image/webp");
  older.if_modified_since = kBeforeIt;
  EXPECT_FALSE(Serve(older).not_modified);

  // An unparseable date is IGNORED, which means serving -- never a 304 over
  // a validator we could not read.
  DaemonServeRequest nonsense = Request("image/webp");
  nonsense.if_modified_since = "not a date";
  EXPECT_FALSE(Serve(nonsense).not_modified);

  // AND NOT ON AN OPTIMIZED VARIANT.  That response carries no
  // `Last-Modified` -- it is not the representation the origin's validator
  // describes -- so answering 304 to a conditional over it would validate
  // bytes the client has never seen.
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest on_a_variant = Request("image/webp");
  on_a_variant.if_modified_since = kAtTheStamp;
  const DaemonServeDecision variant = Serve(on_a_variant);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, variant.verdict);
  EXPECT_FALSE(variant.not_modified);
  unsetenv("PS_STUB_ORIGIN_LM");
}

TEST_F(DaemonServeArmTest, IfNoneMatchParsesQuotedTagsContainingCommas) {
  const GoogleString comma_tag = "W/\"v1,gz\"";
  // etagc includes the comma: a quoted tag with one inside is ONE member.
  EXPECT_TRUE(ServeDerivedValidatorMatches("\"v1,gz\"", comma_tag));
  EXPECT_TRUE(ServeDerivedValidatorMatches("\"a\", W/\"v1,gz\"", comma_tag));
  EXPECT_TRUE(ServeDerivedValidatorMatches("\"x,y\", \"v1,gz\"", comma_tag));
  // Neither half of the tag is the tag.
  EXPECT_FALSE(ServeDerivedValidatorMatches("\"v1\"", comma_tag));
  EXPECT_FALSE(ServeDerivedValidatorMatches("\"gz\"", comma_tag));
  EXPECT_FALSE(ServeDerivedValidatorMatches("\"v1\"", "W/\"v1,gz\""));
  // A member that is not a well-formed entity-tag never matches.
  EXPECT_FALSE(ServeDerivedValidatorMatches("\"v1,gz", comma_tag));
  EXPECT_FALSE(ServeDerivedValidatorMatches("v1,gz", comma_tag));
  const GoogleString derived =
      ServeDerivedETag(kMaskWebpDesktop, 0, nullptr, "\"origin\"", 1234, 100);
  GoogleString unquoted = derived;
  GlobalReplaceSubstring("W/", "", &unquoted);
  GlobalReplaceSubstring("\"", "", &unquoted);
  EXPECT_FALSE(ServeDerivedValidatorMatches(unquoted, derived));
  // ... and does not spoil its neighbours.
  EXPECT_TRUE(ServeDerivedValidatorMatches(
      StrCat("junk, \"a\", ", derived, ", \"b"), derived));
  // `*` counts only as the whole field value; inside a list it is ignored.
  EXPECT_FALSE(ServeDerivedValidatorMatches("\"a\", *", derived));
  EXPECT_TRUE(ServeDerivedValidatorMatches("*", derived));
  EXPECT_TRUE(ServeDerivedValidatorMatches("*", ""));
}

TEST_F(DaemonServeArmTest, AnOriginTagWithACommaRevalidatesItsOwnEcho) {
  setenv("PS_STUB_ORIGIN_ETAG", "\"v1,gz\"", 1);
  SetAlternates("0c:00:0");
  const DaemonServeDecision first = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, first.verdict);
  EXPECT_EQ("W/\"v1,gz\"", first.etag);
  EXPECT_FALSE(first.not_modified);

  DaemonServeRequest echo = Request("image/webp");
  echo.if_none_match = first.etag;
  const DaemonServeDecision second = Serve(echo);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, second.verdict);
  EXPECT_TRUE(second.not_modified);
}

TEST_F(DaemonServeArmTest,
       IfNoneMatchStarIsAnswered304WhenARepresentationIsServed) {
  DaemonServeRequest star = Request("image/webp");
  star.if_none_match = "*";

  // A tier-1 variant.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision variant = Serve(star);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, variant.verdict);
  EXPECT_TRUE(variant.not_modified);

  // A durable original.
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(star);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  EXPECT_TRUE(original.not_modified);

  // A variant that carries no origin identity at all.
  unsetenv("PS_STUB_ORIGIN_HASH_BYTE");
  unsetenv("PS_STUB_ORIGIN_ETAG");
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision plain = Serve(star);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, plain.verdict);
  EXPECT_TRUE(plain.not_modified);

  // Nothing to serve: no 304, because there is no representation.
  SetAlternates("");
  const DaemonServeDecision cold = Serve(star);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, cold.verdict);
  EXPECT_FALSE(cold.not_modified);
}

TEST_F(DaemonServeArmTest, IfModifiedSinceIsIgnoredWhenIfNoneMatchIsPresent) {
  setenv("PS_STUB_ORIGIN_LM", "1000000000", 1);  // 2001-09-09T01:46:40Z
  setenv("PS_STUB_ORIGIN_ETAG", "\"new\"", 1);
  const char kAtTheStamp[] = "Sun, 09 Sep 2001 01:46:40 GMT";
  const char kBeforeIt[] = "Sat, 08 Sep 2001 01:46:40 GMT";
  SetAlternates("0c:00:0");

  // The tag says "changed"; the date must not overrule it.
  DaemonServeRequest changed = Request("image/webp");
  changed.if_none_match = "\"old\"";
  changed.if_modified_since = kAtTheStamp;
  const DaemonServeDecision stale_client = Serve(changed);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, stale_client.verdict);
  EXPECT_FALSE(stale_client.not_modified);

  // The tag matches: the tag decides, whatever the date says.
  DaemonServeRequest matched = Request("image/webp");
  matched.if_none_match = "\"new\"";
  matched.if_modified_since = kBeforeIt;
  EXPECT_TRUE(Serve(matched).not_modified);

  // Without an If-None-Match the date still answers.
  DaemonServeRequest date_only = Request("image/webp");
  date_only.if_modified_since = kAtTheStamp;
  EXPECT_TRUE(Serve(date_only).not_modified);
  unsetenv("PS_STUB_ORIGIN_LM");
}

TEST_F(DaemonServeArmTest,
       ServeRequestForcesRevalidationReadsDirectivesNotSubstrings) {
  // Directives that force a reload.
  EXPECT_TRUE(ServeRequestForcesRevalidation("no-cache", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("No-Cache", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("max-age=60, no-cache", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("no-store,no-cache", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("max-age=0", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("MAX-AGE=0", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("max-age=\"0\"", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("max-age=00", ""));
  EXPECT_TRUE(ServeRequestForcesRevalidation("max-age = 0", ""));
  // Pragma counts only without a Cache-Control field.
  EXPECT_TRUE(ServeRequestForcesRevalidation("", "no-cache"));
  EXPECT_TRUE(ServeRequestForcesRevalidation("", "No-Cache"));
  // Not directives: a longer token, a different directive, an argument.
  EXPECT_FALSE(ServeRequestForcesRevalidation("no-cache-x", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("x-no-cache", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("max-age=1", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("max-age=0x", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("max-age=", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("min-fresh=0", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("max-stale", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("max-age=60", "no-cache"));
  EXPECT_FALSE(ServeRequestForcesRevalidation("", ""));
  EXPECT_FALSE(ServeRequestForcesRevalidation("", "no-cache-x"));
}

TEST_F(DaemonServeArmTest, TheDurableOriginalIsServedOnItsOwnFlags) {
  SetAlternates("0c:00:0");
  // The original is re-recorded with the not-reproducible bit between the
  // probe and the serving read: declined, on the served entry's own byte.
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,08", 1);
  const DaemonServeDecision marked = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, marked.verdict);
  EXPECT_STREQ(daemon_serve_reason::kOriginHeadersNotReproducible,
               marked.reason);
  EXPECT_EQ(kPsServeClassOriginalDeclined, marked.serve_class);
  EXPECT_TRUE(marked.body.empty());
  EXPECT_EQ(2,
            CountSubstring(CallLog(), "read_alternate url=/a/photo.png id=12"));

  // Varies-Accept appears on the re-recorded copy: the served copy says so.
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "00,04", 1);
  const DaemonServeDecision gained = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, gained.verdict);
  EXPECT_TRUE(gained.emit_vary_accept);
  EXPECT_TRUE(gained.vary_accept_origin_declared);

  // ... and disappears from it: the served copy is the truth in both
  // directions.
  setenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE", "04,00", 1);
  const DaemonServeDecision lost = Serve(Request("image/webp"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, lost.verdict);
  EXPECT_FALSE(lost.emit_vary_accept);
  EXPECT_FALSE(lost.vary_accept_origin_declared);
  unsetenv("PS_STUB_ORIGINAL_FLAGS_SEQUENCE");
}

TEST_F(DaemonServeArmTest, ADeadSubstrateIsSkewRatherThanCold) {
  DaemonServeReader reader(abi_.get(), nullptr /* cache */);
  const DaemonServeDecision decision =
      reader.Serve(Request("image/webp"), 1100);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kSubstrateUnavailable, decision.reason);
  EXPECT_EQ(kPsServeClassOriginalSkew, decision.serve_class);
}

// ---------------------------------------------------------------------------
// The invariant obligation booked against the option-context ruling: the
// capability-mask chain reads REQUEST HEADERS and nothing else.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, TheCapabilityMaskIsAFunctionOfRequestHeadersAlone) {
  // A stamped source binding, so the serves carry a validator and the
  // equality pinned at the end compares two real tags, not two empty ones.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
  SetAlternates("08:00:1,09:00:1,0a:00:1,0c:00:0");

  // Two requests that differ only in `Accept` must classify differently and
  // select differently.
  const DaemonServeDecision webp = Serve(Request("image/webp"));
  const DaemonServeDecision avif = Serve(Request("image/avif,image/webp,*/*"));
  EXPECT_NE(webp.client_mask, avif.client_mask);
  EXPECT_EQ(0x09, webp.alternate_id);
  EXPECT_EQ(0x0A, avif.alternate_id);

  // AND NOTHING ELSE MOVES IT.  A resolved configuration is built and
  // deliberately never offered to the arm -- DaemonServeRequest has no field
  // that could carry one, which is the property being pinned: an option
  // context or signature reaching selection would make the entry a function
  // of server configuration, which the shared cache's key cannot express.
  // The pin is structural rather than behavioural on purpose; a value-based
  // one could only ever assert that a knob nobody wired changed nothing.
  RewriteOptions options(thread_system_.get());
  options.set_image_recompress_quality(42);
  const DaemonServeDecision after = Serve(Request("image/webp"));
  EXPECT_EQ(webp.client_mask, after.client_mask);
  EXPECT_EQ(webp.alternate_id, after.alternate_id);
  ASSERT_FALSE(webp.etag.empty());
  EXPECT_EQ(webp.etag, after.etag);
}

// ---------------------------------------------------------------------------
// Serve-class accounting.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, EveryServeClassIsRecordedExactlyOnce) {
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.Record(kPsServeClassOptimized);
  stats.Record(kPsServeClassOriginalCold);
  const GoogleString log = CallLog();
  EXPECT_TRUE(log.find("serve_class class=1 flags=0") != GoogleString::npos);
  EXPECT_TRUE(log.find("serve_class class=2 flags=0") != GoogleString::npos);
  // Back pressure is observe-only: the suppressed-notify flag is never set,
  // because this arm has no cooldown of its own to report on that channel.
  EXPECT_TRUE(log.find("flags=1") == GoogleString::npos);
}

TEST_F(DaemonServeArmTest, AnAbsentServeStatsFileIsNotAnError) {
  setenv("PS_STUB_SERVE_STATS_ABSENT", "1", 1);
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.Record(kPsServeClassOptimized);
  EXPECT_FALSE(stats.open());
  EXPECT_TRUE(CallLog().find("serve_class") == GoogleString::npos);
}

// ---------------------------------------------------------------------------
// Serve-hit accounting.  In the module-serves topology the daemon never
// answers a request -- it only writes alternates -- so its serve_savings
// counters can move only if the serving side records the hit.
// The gate (optimized class, worker-produced entry, recorded origin length)
// lives in the Apache seam and is pinned there; what is pinned HERE is the
// arm half: the decision carries the three facts the gate reads, and the
// recorder hands the peer exactly the bytes and the mask it was given.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, AnOptimizedServeDecisionCarriesTheHitGateInputs) {
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4096", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(kPsServeClassOptimized, decision.serve_class);
  EXPECT_TRUE(decision.worker_processed);
  EXPECT_EQ(4096u, decision.origin_content_length);
  EXPECT_EQ(kPsContentImage, decision.ps_content_type);
  EXPECT_EQ(kMaskWebpDesktop, decision.stored_mask);
}

TEST_F(DaemonServeArmTest, AnUnrecordedOriginLengthStaysZeroOnTheDecision) {
  // The default: the entry records no origin length.  Zero is "not recorded",
  // never "the origin sent nothing" -- the seam's gate declines it.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_TRUE(decision.worker_processed);
  EXPECT_EQ(0u, decision.origin_content_length);
}

TEST_F(DaemonServeArmTest, ANotWorkerProcessedEntryIsMarkedAsSuch) {
  SetAlternates("09:00:0,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.worker_processed);
}

TEST_F(DaemonServeArmTest, AServeHitIsRecordedWithItsBytesAndMask) {
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.RecordHit(kPsContentImage, 4096, 1024, kMaskWebpDesktop);
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos,
            log.find("serve_hit type=3 original=4096 optimized=1024 mask=9"));
}

TEST_F(DaemonServeArmTest, AServeHitIsNotRecordedWhileTheFileIsAbsent) {
  setenv("PS_STUB_SERVE_STATS_ABSENT", "1", 1);
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.RecordHit(kPsContentImage, 4096, 1024, kMaskWebpDesktop);
  EXPECT_FALSE(stats.open());
  EXPECT_EQ(GoogleString::npos, CallLog().find("serve_hit"));
}

TEST_F(DaemonServeArmTest, AServeHitCarriesItsHostWhenTheOptimizerTakesOne) {
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.RecordHit(kPsContentImage, 4096, 1024, kMaskWebpDesktop,
                  "www.example.test");
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos,
            log.find("serve_hit_host type=3 original=4096 optimized=1024 "
                     "mask=9 host=www.example.test"));
  // One record per serve: the host-less recorder is not called as well.
  EXPECT_EQ(GoogleString::npos, log.find("serve_hit type=3"));
}

TEST_F(DaemonServeArmTest,
       AServeHitCarriesTheEncodedOriginSizeWhenTheEntryHasOne) {
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4096", 1);
  setenv("PS_STUB_ENCODED_ORIGIN_LENGTH", "1500", 1);
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("text/css"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_TRUE(decision.encoded_origin_known);
  EXPECT_EQ(1500u, decision.encoded_origin_length);

  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.RecordHitSplit(kPsContentCss, decision.origin_content_length,
                       decision.encoded_origin_length, 1200, 0x08,
                       "www.example.test");
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos,
            log.find("serve_hit_split type=1 original=4096 encoded=1500 "
                     "optimized=1200 mask=8 host=www.example.test"));
  // One record per serve.
  EXPECT_EQ(GoogleString::npos, log.find("serve_hit_host"));
  EXPECT_EQ(GoogleString::npos, log.find("serve_hit type="));
  unsetenv("PS_STUB_ENCODED_ORIGIN_LENGTH");
}

TEST_F(DaemonServeArmTest, AnEntryWithoutAnEncodedOriginSizeIsNotMarkedKnown) {
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4096", 1);
  unsetenv("PS_STUB_ENCODED_ORIGIN_LENGTH");
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeDecision decision = Serve(Request("text/css"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.encoded_origin_known);
  EXPECT_EQ(0u, decision.encoded_origin_length);
}

TEST_F(DaemonServeArmTest,
       AnOptimizerWithoutTheSplitRecorderStillRecordsTheHit) {
  GoogleString error;
  std::unique_ptr<DaemonAbi> older(LoadDaemonAbi(
      StrCat(GTestSrcDir(),
             "/test/pagespeed/system/libdaemon_stub_no_generation.so"),
      &error));
  ASSERT_TRUE(older != nullptr) << error;
  setenv("PS_STUB_ENCODED_ORIGIN_LENGTH", "1500", 1);
  uint64_t encoded = 0;
  EXPECT_FALSE(older->ReadEncodedOriginLength(nullptr, &encoded));
  DaemonServeStats stats(older.get(), "/run/parity/cache");
  stats.RecordHitSplit(kPsContentCss, 4096, 1500, 1200, 0x08,
                       "www.example.test");
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos,
            log.find("serve_hit type=1 original=4096 optimized=1200 mask=8"));
  EXPECT_EQ(GoogleString::npos, log.find("serve_hit_split"));
  unsetenv("PS_STUB_ENCODED_ORIGIN_LENGTH");
}

TEST_F(DaemonServeArmTest, AServeHitWithoutAHostUsesTheHostlessRecorder) {
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.RecordHit(kPsContentImage, 4096, 1024, kMaskWebpDesktop, "");
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos,
            log.find("serve_hit type=3 original=4096 optimized=1024 mask=9"));
  EXPECT_EQ(GoogleString::npos, log.find("serve_hit_host"));
}

TEST_F(DaemonServeArmTest,
       AnOptimizerWithoutTheHostRecorderStillRecordsTheHit) {
  // An optimizer package from before per-host serve savings: the entry point
  // is absent, the library still loads, and the hit is recorded as before.
  GoogleString error;
  std::unique_ptr<DaemonAbi> older(LoadDaemonAbi(
      StrCat(GTestSrcDir(),
             "/test/pagespeed/system/libdaemon_stub_no_generation.so"),
      &error));
  ASSERT_TRUE(older != nullptr) << error;
  DaemonServeStats stats(older.get(), "/run/parity/cache");
  stats.RecordHit(kPsContentImage, 4096, 1024, kMaskWebpDesktop,
                  "www.example.test");
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos,
            log.find("serve_hit type=3 original=4096 optimized=1024 mask=9"));
  EXPECT_EQ(GoogleString::npos, log.find("serve_hit_host"));
}

TEST_F(DaemonServeArmTest, EveryServedContentClassIsRecordedAsItself) {
  // Every served class is recorded as itself: an optimized, worker-produced
  // entry of ANY class is served, and its hit is recorded under the entry's
  // own class.  Pinned for the classes the daemon serves (CSS, JS, images;
  // HTML is declined by design), through the same decision fields every port
  // hands the recorder.
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4096", 1);
  SetAlternates("08:00:1,0c:00:0");
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  const int kClasses[] = {kPsContentCss, kPsContentJs, kPsContentImage};
  for (const int content_class : kClasses) {
    SCOPED_TRACE(content_class);
    setenv("PS_STUB_READ_CONTENT_TYPE", IntegerToString(content_class).c_str(),
           1);
    const DaemonServeDecision decision = Serve(Request("*/*"));
    ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
    EXPECT_EQ(kPsServeClassOptimized, decision.serve_class);
    EXPECT_TRUE(decision.worker_processed);
    EXPECT_EQ(4096u, decision.origin_content_length);
    EXPECT_EQ(content_class, decision.ps_content_type);
    stats.RecordHit(decision.ps_content_type, decision.origin_content_length,
                    decision.body.size(), decision.stored_mask);
    EXPECT_NE(
        GoogleString::npos,
        CallLog().find(StrCat("serve_hit type=", IntegerToString(content_class),
                              " original=4096")));
  }
}

// ---------------------------------------------------------------------------
// The fallback re-notify.  A fallback hit is SERVED, and a serve records
// nothing -- so the serve itself is the only signal that can ask the worker
// for the variant the client's mask names.  One notification per fallback
// hit, fire and forget, carrying the raw client mask; suppressed by the
// durable original's kPsFlagOriginVariesAccept bit and by an unnameable
// option context.  The seam that calls this is pinned in
// test/pagespeed/apache/daemon_seam_test.cc.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest,
       AFallbackHitIsServedAndRenotifiesOnceWithTheClientMask) {
  // 0x29 is webp/desktop/1x/identity WITH Save-Data; this client sent no
  // Save-Data header, so its mask is 0x09 and the stored variant is a
  // fallback on the Save-Data axis.  The serve happens -- the variant is one
  // this client can decode, merely not the one its mask names -- and the
  // decision says so.
  SetAlternates("29:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x29, decision.alternate_id);
  EXPECT_TRUE(decision.fallback_hit);
  EXPECT_EQ(0x09u, decision.client_mask);

  const int before = NotifyCount();
  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_fallback_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_fallback_notify_failed");
  EXPECT_TRUE(RenotifyCounted(request, decision, notified, failed));
  // EXACTLY ONE notification, carrying the client mask the family should
  // converge on.  Matched on the notify line's own shape -- a bare "mask=9"
  // would also match the read_best line the selection already logged.
  EXPECT_EQ(before + 1, NotifyCount());
  EXPECT_NE(GoogleString::npos, CallLog().find("content_type=3 mask=9 "));
  // And the SEND moved the success counter and only it.
  EXPECT_EQ(1, notified->Get());
  EXPECT_EQ(0, failed->Get());
}

TEST_F(DaemonServeArmTest, AFailedSendMovesTheFailureCounterOnly) {
  // The send is fire-and-forget, but it is not SILENT.  A failed delivery
  // moves the failure counter and only it, so at rollout a dead notify
  // socket reads as the failure counter climbing while the success one stays
  // flat -- distinguishable from a quiet converged family (both flat) and
  // from a suppression (both flat BY DESIGN, asserted in the gate cases
  // above).  The stand-in logs the attempt before failing it, so "attempted
  // and failed" is asserted rather than "never asked".
  setenv("PS_STUB_NOTIFY_FAIL", "1", 1);
  SetAlternates("29:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_TRUE(decision.fallback_hit);

  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_fallback_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_fallback_notify_failed");
  const int before = NotifyCount();
  EXPECT_FALSE(RenotifyCounted(request, decision, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  EXPECT_EQ(0, notified->Get());
  EXPECT_EQ(1, failed->Get());
}

TEST_F(DaemonServeArmTest, AnExactMatchServeDoesNotRenotify) {
  // The steady state of a converged family: the stored variant IS the one
  // this client's mask names, so there is nothing to ask for.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.fallback_hit);

  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, AStylesheetServeIsNotAFallbackForTheFormatAxis) {
  // A stylesheet variant is stored with the image-format field at original,
  // because format is meaningless for it, while a browser's selection mask
  // carries an image format.  Comparing that field for non-image content
  // would class every stylesheet serve as a permanent mismatch and re-notify
  // the worker for ever; the encoding axis was normalized away for exactly
  // this reason, and the format axis for a stylesheet is the same non-fact.
  // So the fallback comparison excludes the image-format field when the
  // served entry is not an image.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // kPsContentCss
  SetAlternates("08:00:1,0c:00:0");

  // A webp client and an avif client: both differ from the stored original
  // format alone, and neither is a fallback.
  for (const char* accept : {"image/webp,*/*", "image/avif,image/webp,*/*"}) {
    const DaemonServeRequest request = Request(accept);
    const DaemonServeDecision decision = Serve(request);
    ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
    // Stated so the case is visibly discriminating: the stored and
    // selection masks differ, on the format field, and that difference is
    // not a fallback for a stylesheet.
    ASSERT_NE(decision.stored_mask, decision.selection_mask);
    EXPECT_FALSE(decision.fallback_hit) << accept;

    SimpleStats stats(thread_system_.get());
    Variable* notified = stats.AddVariable("ipro_daemon_fallback_notified");
    Variable* failed = stats.AddVariable("ipro_daemon_fallback_notify_failed");
    const int before = NotifyCount();
    EXPECT_FALSE(RenotifyCounted(request, decision, notified, failed));
    EXPECT_EQ(before, NotifyCount()) << accept;
    EXPECT_EQ(0, notified->Get()) << accept;
    EXPECT_EQ(0, failed->Get()) << accept;
  }
}

TEST_F(DaemonServeArmTest, AScriptServeIsNotAFallbackForTheFormatAxis) {
  // The same rule for a script: the stored variant's format field is
  // original, the client's carries webp, and that alone is not a fallback.
  setenv("PS_STUB_READ_CONTENT_TYPE", "2", 1);  // kPsContentJs
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp,*/*");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_NE(decision.stored_mask, decision.selection_mask);
  EXPECT_FALSE(decision.fallback_hit);

  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest,
       AStylesheetFallbackOnTheSaveDataAxisStillRenotifies) {
  // THE OTHER AXES ARE STILL IN THE COMPARISON, for a stylesheet exactly as
  // for an image: the convergence the re-notify exists for is viewport,
  // density and Save-Data.  The stored variant is a stylesheet's own shape
  // -- original format -- WITH Save-Data (0x28), and this client sent none
  // (0x09): with the format field out of the comparison the ONLY difference
  // left is Save-Data, so this case fails if the comparison ever drops that
  // axis too.  The serve IS a fallback and one re-notify goes out.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // kPsContentCss
  SetAlternates("28:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x28, decision.alternate_id);
  EXPECT_TRUE(decision.fallback_hit);
  EXPECT_EQ(0x09u, decision.client_mask);

  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_fallback_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_fallback_notify_failed");
  const int before = NotifyCount();
  EXPECT_TRUE(RenotifyCounted(request, decision, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  EXPECT_EQ(1, notified->Get());
  EXPECT_EQ(0, failed->Get());
}

// The image half of the rule -- a stored original-format IMAGE served to a
// webp client IS a fallback and re-notifies -- is already pinned by
// AnOriginalFormatFallbackRenotifiesForTheClientsFormat below, whose content
// class is the stub's image default; this change must not disturb it.

TEST_F(DaemonServeArmTest, TheEncodingAxisIsNotAFallback) {
  // THE COMPARISON IS AGAINST THE SELECTION MASK, and this case is what pins
  // it.  A real browser advertises brotli, so the classifier's answer (0x89)
  // differs from the identity variant this arm serves (0x09) on the
  // transfer-encoding axis -- permanently, for every browser, BY DESIGN: the
  // arm normalized that axis away before selecting.  Compared against
  // `client_mask` the predicate would fire on every optimized serve and the
  // re-notify would be permanent per-request traffic; compared against the
  // mask the read was taken at, there is no fallback here and nothing to ask.
  SetAlternates("89:00:1,09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.accept_encoding = "gzip, deflate, br";
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  // Stated so the case is visibly discriminating: under a comparison against
  // `client_mask` this decision WOULD be a fallback hit.
  EXPECT_NE(decision.stored_mask, decision.client_mask);
  EXPECT_FALSE(decision.fallback_hit);

  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, TheRenotifySendsTheRawClientMask) {
  // The mask the worker is asked to build for is the classifier's own answer,
  // encoding bits included -- the value the record arm notifies at and the
  // peer's own front end sends.  The worker normalizes it for dedup, so
  // sending the arm's identity-normalized selection mask would only hide what
  // the client advertised.
  SetAlternates("29:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.accept_encoding = "gzip, deflate, br";
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_TRUE(decision.fallback_hit);
  ASSERT_EQ(0x89u, decision.client_mask);

  EXPECT_TRUE(Renotify(request, decision));
  EXPECT_NE(GoogleString::npos,
            CallLog().find("content_type=3 mask=137 "));  // 0x89
}

TEST_F(DaemonServeArmTest, TheZeroFourGateSuppressesTheRenotify) {
  // The SAME fallback hit as the first case, but the durable original carries
  // kPsFlagOriginVariesAccept: at the current pin such a URL never acquires a
  // variant family, so every re-notify would ask for work the worker will
  // never do -- permanent per-request notify traffic.  The detection still
  // fires; it is the NOTIFY that is suppressed, off the byte the rule-6
  // probe already read.
  SetAlternates("29:00:1,0c:04:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_TRUE(decision.fallback_hit);
  EXPECT_TRUE(decision.vary_accept_origin_declared);

  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, AnUnnameableContextSkipsTheNotify) {
  // A request whose configuration cannot be stated as a value asks for
  // nothing, mirroring the record gate's kNoOptionContext outcome: the
  // notification would be processed under the DEFAULT context, which is the
  // outcome the context exists to prevent.
  SetAlternates("29:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_TRUE(decision.fallback_hit);

  const int before = NotifyCount();
  EXPECT_FALSE(DaemonServeFallbackRenotify(*abi_, "/tmp/ps-worker.sock",
                                           request, decision, StringPiece(),
                                           StringPiece(), nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, TheSvgRegimeProducesNoFallbackRenotify) {
  // THE INHERITED CARVE-OUT, shown unreachable rather than asserted present.
  // The peer's front end suppresses its re-notify for a stored SVG variant
  // because SVG is derived from nothing a client sends and therefore
  // mismatches EVERY raster client permanently.  On this arm the SVG variant
  // is refused (ServeFormatIsAdvertised) and the client's own sibling is
  // recovered by exact id, so the served mask IS the client's own and there
  // is nothing to re-notify: the permanent-mismatch loop has no serve to hang
  // on.  Any FUTURE peer variant class that is permanently client-unmatchable
  // must be re-evaluated against this case.
  SetAlternates("0b:00:1,09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  EXPECT_FALSE(decision.fallback_hit);

  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest,
       AnOriginalFormatFallbackRenotifiesForTheClientsFormat) {
  // The second retry's serve: an SVG variant outranked everything, the
  // client's own format is not stored, and the ORIGINAL-format sibling at the
  // client's other axes is what was recovered -- a fallback on the format
  // axis alone.  That is a fallback hit like any other and it re-notifies;
  // the loop self-terminates because once the client's format sibling exists
  // the selection returns it (an exact format scores 1000 against the
  // original-format variant's 100) and the masks compare equal.
  SetAlternates("0b:00:1,08:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x08, decision.alternate_id);
  EXPECT_TRUE(decision.fallback_hit);

  EXPECT_TRUE(Renotify(request, decision));
  EXPECT_NE(GoogleString::npos, CallLog().find("content_type=3 mask=9 "));
}

// ---------------------------------------------------------------------------
// The origin-refreshed sentinel: the seam's answer to an age-expired variant
// fall-through.  The flag cases above pin WHEN the decision carries
// the marker; these pin what the helper does with it -- one fire-and-forget
// notification carrying the sentinel mask, with the same send-outcome
// accounting as the fallback re-notify.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest,
       AnAgeExpiredFallThroughSendsOneOriginRefreshedSentinel) {
  // EXACTLY ONE notification, carrying the sentinel mask the worker reads by
  // name, and the SEND moving the success counter and only it.  The worker
  // answers by purging the stale variant set, clearing the dedup entry and
  // rebuilding inline -- the heal the plain re-record notification cannot
  // reach, because the processed set swallows it.
  setenv("PS_STUB_INSERTED_AT", "1", 1);  // now is 1100, max-age 600
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  ASSERT_TRUE(decision.stale_variant_expired_by_age);

  const int before = NotifyCount();
  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_refresh_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_refresh_notify_failed");
  EXPECT_TRUE(RefreshNotifyCounted(request, decision, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  // 4294967292 is 0xFFFFFFFC, kOriginRefreshedSentinel.  Matched on the
  // notify line's own shape, with the trailing space, so a mask field in
  // some other line cannot satisfy it.
  EXPECT_NE(GoogleString::npos, CallLog().find("mask=4294967292 "));
  EXPECT_EQ(1, notified->Get());
  EXPECT_EQ(0, failed->Get());
}

TEST_F(DaemonServeArmTest, AFailedRefreshNotifyMovesTheFailureCounterOnly) {
  // Fire-and-forget is not SILENT, on the same terms as the fallback pair:
  // attempted-and-failed moves the failure counter and only it, so a dead
  // notify socket reads as the failure counter climbing rather than as a
  // substrate with nothing to heal.  The stand-in logs the attempt before
  // failing it, so "attempted" is asserted rather than "never asked".
  setenv("PS_STUB_NOTIFY_FAIL", "1", 1);
  setenv("PS_STUB_INSERTED_AT", "1", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  ASSERT_TRUE(decision.stale_variant_expired_by_age);

  const int before = NotifyCount();
  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_refresh_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_refresh_notify_failed");
  EXPECT_FALSE(RefreshNotifyCounted(request, decision, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  EXPECT_EQ(0, notified->Get());
  EXPECT_EQ(1, failed->Get());
}

TEST_F(DaemonServeArmTest, AnUnflaggedFallThroughSendsNoRefreshNotify) {
  // SAME VERDICT, NO EXPIRY -- a client forced reload -- and no sentinel:
  // the variants are not known to be outdated, so there is nothing to
  // purge, and the re-record's plain notification is the right ask.  A
  // suppression moves NEITHER counter, which is what keeps the pair
  // readable at rollout.
  //
  // The entry is ALREADY AGE-EXPIRED (inserted at 1, requested at 1100,
  // max-age 600), so is_stale is set and only the evaluator's
  // force-revalidate clause keeps the marker -- and therefore the sentinel
  // -- off.  On a fresh entry this case would pass with the clause deleted.
  setenv("PS_STUB_INSERTED_AT", "1", 1);
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.cache_control = "no-cache";
  const DaemonServeDecision decision = ServeHonouringReloads(request);
  ASSERT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  ASSERT_FALSE(decision.stale_variant_expired_by_age);

  const int before = NotifyCount();
  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_refresh_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_refresh_notify_failed");
  EXPECT_FALSE(RefreshNotifyCounted(request, decision, notified, failed));
  EXPECT_EQ(before, NotifyCount());
  EXPECT_EQ(0, notified->Get());
  EXPECT_EQ(0, failed->Get());
}

TEST_F(DaemonServeArmTest, AServedFallbackHitSendsNoRefreshNotify) {
  // The OTHER decision that can carry worker-bound traffic: a served
  // fallback hit re-notifies for the family's convergence, but it is not a
  // fall-through and it must not purge -- the stored variants are fresh.
  SetAlternates("29:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_TRUE(decision.fallback_hit);

  const int before = NotifyCount();
  EXPECT_FALSE(RefreshNotifyCounted(request, decision, nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, AnUnnameableContextSkipsTheRefreshNotify) {
  // Both halves or neither, mirroring the record gate's kNoOptionContext
  // outcome: a notification with no context would be processed under the
  // DEFAULT one, which is the outcome the context exists to prevent -- and
  // a purge under the wrong context is worse than no purge, because the
  // next age-expired fall-through asks again anyway.
  setenv("PS_STUB_INSERTED_AT", "1", 1);
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  ASSERT_TRUE(decision.stale_variant_expired_by_age);

  const int before = NotifyCount();
  EXPECT_FALSE(DaemonServeOriginRefreshedNotify(
      *abi_, "/tmp/ps-worker.sock", request, decision, StringPiece(),
      StringPiece(), nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount());
}

// ---------------------------------------------------------------------------
// Concurrency.  The header claims Record is thread-safe ("the open happens
// once per object however many threads race for it") and that one reader
// serves one request -- which is the Apache seam's shape, many worker
// threads each with their own reader over one cache handle and one loaded
// library.  No test here ever spawned a thread, so the TSan CI legs were
// vacuous for the mutex: these are the shipped equivalents of the review
// probes that ran clean under --config=clang-tsan without landing.
// ---------------------------------------------------------------------------
TEST_F(DaemonServeArmTest, RecordIsSafeUnderConcurrentCalls) {
  // 8 threads x 200 records, the review probe's shape.  The discriminating
  // power is two-layered: under TSan, a Record without its mutex reports the
  // race here, a racy second open included.  Without TSan, the counts below
  // catch a DROPPED RECORD and nothing else: against this stub a double-open
  // is invisible -- every open hands back the same placeholder and close is
  // a no-op, so both records still log -- and the leaked-handle direction of
  // that race is visible only to TSan or against the real peer, never in
  // this log.
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  constexpr int kThreads = 8;
  constexpr int kRecords = 200;
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&stats] {
      for (int i = 0; i < kRecords; ++i) {
        // The three classes THESE probes exercise: 1, 2 and 4 in the
        // peer's numbering (optimized, original-cold, original-pending).
        // Declined (8) and skew (16) are landable too -- a response can be
        // refused on reproducibility or served over a dead substrate -- and
        // are exercised elsewhere in this file.
        stats.Record((i % 3 == 2) ? 4 : (i % 3) + 1);
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT_TRUE(stats.open());
  const GoogleString log = CallLog();
  // Every record landed: 1600 serve_class lines, with the exact per-class
  // counts the loop produces (67/67/66 per thread).
  EXPECT_EQ(kThreads * kRecords, CountSubstring(log, "serve_class class="));
  EXPECT_EQ(kThreads * 67, CountSubstring(log, "serve_class class=1"));
  EXPECT_EQ(kThreads * 67, CountSubstring(log, "serve_class class=2"));
  EXPECT_EQ(kThreads * 66, CountSubstring(log, "serve_class class=4"));
}

TEST_F(DaemonServeArmTest, ConcurrentServeProbesStayIndependent) {
  // 8 threads x 50 serve probes, one reader per request over the shared
  // cache handle, each serve recorded through ONE shared DaemonServeStats --
  // the seam's exact shape.  Every probe must come back the same decision a
  // single-threaded serve produces: the verdict, the variant, and the body
  // length the stand-in derives from the id.
  SetAlternates("09:00:1,0c:00:0");
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  constexpr int kThreads = 8;
  constexpr int kProbes = 50;
  std::atomic<int> mismatches(0);
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([this, &stats, &mismatches] {
      for (int i = 0; i < kProbes; ++i) {
        DaemonServeReader reader(abi_.get(), cache_);
        const DaemonServeDecision decision =
            reader.Serve(Request("image/webp"), 1100);
        if (decision.verdict != DaemonServeVerdict::kServeOptimized ||
            decision.alternate_id != 0x09 ||
            decision.body.size() != 16u + 0x09) {
          ++mismatches;
        }
        stats.Record(decision.serve_class);
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT_EQ(0, mismatches.load());
  // Every response was classified and recorded exactly once.
  EXPECT_EQ(kThreads * kProbes,
            CountSubstring(CallLog(), "serve_class class=1"));
}

// --- per-class split helpers -------------------------------------------------

TEST_F(DaemonServeArmTest, TheServedClassSplitMovesOnlyKnownClasses) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), nullptr);

  RecordDaemonServedClass(&rewrite_stats, kPsContentCss);
  RecordDaemonServedClass(&rewrite_stats, kPsContentImage);
  RecordDaemonServedClass(&rewrite_stats, kPsContentOther);
  // html has no split counter; the caller's total covers it.
  RecordDaemonServedClass(&rewrite_stats, kPsContentHtml);
  // A null stats pointer (a seam without shared statistics) is a no-op.
  RecordDaemonServedClass(nullptr, kPsContentCss);

  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served_css")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_served_js")->Get());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served_image")->Get());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served_other")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_fallthrough_css")->Get());
}

TEST_F(DaemonServeArmTest, ADurableOriginalServeIsNotCountedAsOptimizerServed) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), nullptr);

  // Only the durable original exists: the arm answers with the ORIGIN's
  // bytes, and the optimizer-served counter must not claim them.  The
  // partition counts them separately so that an optimizer producing no
  // variants -- down, or still working on the URL -- reads as exactly that.
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  RecordDaemonServeCounters(&rewrite_stats, original, DaemonServeSent());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_served")->Get());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_served_image")->Get());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served_original")->Get());

  // A variant answer moves the optimizer-served total and its per-class
  // split, and leaves the original counter where it was.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeDecision variant = Serve(Request("image/webp"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, variant.verdict);
  RecordDaemonServeCounters(&rewrite_stats, variant, DaemonServeSent());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served")->Get());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served_image")->Get());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_served_original")->Get());

  // A null stats pointer (a seam without shared statistics) is a no-op.
  RecordDaemonServeCounters(nullptr, variant, DaemonServeSent());
}

// ---------------------------------------------------------------------------
// Today's serve for a client that accepts compression, pinned BEFORE the
// stored compressed copies became servable.  A reader that is not told
// otherwise must keep producing exactly this -- the selection, the reads it
// takes, the bytes, the validator, the freshness and the `Vary` of both
// legs -- whatever the client's Accept-Encoding says.  This is the property
// the directive's default rests on, and its rollback.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, ACompressionCapableClientGetsTodaysIdentityServe) {
  UseStylesheetFamily();
  for (const char* accept_encoding :
       {"gzip, deflate, br", "br", "gzip", "identity", ""}) {
    SCOPED_TRACE(accept_encoding);
    remove(log_path_.c_str());
    const DaemonServeDecision decision = Serve(CssRequest(accept_encoding));
    EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
    EXPECT_STREQ(daemon_serve_reason::kOptimizedVariant, decision.reason);
    EXPECT_EQ(kPsServeClassOptimized, decision.serve_class);
    // The read is taken at identity whatever was advertised...
    EXPECT_EQ(0x09u, decision.selection_mask);
    // ...so the identity copy is what is served, never a sibling.
    EXPECT_EQ(0x08, decision.alternate_id);
    EXPECT_EQ(0x08u, decision.stored_mask);
    EXPECT_EQ(24u, decision.body.size());
    EXPECT_EQ("text/css", decision.content_type);
    // Tier 1: the stamped binding's identity field, then the copy's own
    // capability field and the length.
    EXPECT_EQ("W/\"ps-0000000800-0101010101010101-0000000000000018\"",
              decision.etag);
    EXPECT_EQ("must-revalidate, max-age=600", decision.cache_control);
    EXPECT_EQ(100u, decision.age_seconds);
    EXPECT_FALSE(decision.not_modified);
    EXPECT_FALSE(decision.fallback_hit);
    EXPECT_FALSE(decision.emit_vary_accept);
    // Apache's per-leg composition says nothing on the 200 (the compressor
    // states the axis there); nginx's both-legs one states it.
    EXPECT_EQ("", ServeVaryFieldValue(decision, true));
    EXPECT_EQ("Accept-Encoding", ServeVaryFieldValueOnBothLegs(decision, true));
    // The exact reads: the rule-6 probe of the original, then one selection
    // at the identity mask.  No by-id read of a coded sibling.
    EXPECT_EQ(
        "read_alternate url=/a/site.css id=12\n"
        "read_best url=/a/site.css mask=9 selected=8 score=300\n",
        CallLog());
  }

  // And the revalidation of that copy, by the same client.
  DaemonServeRequest conditional = CssRequest("gzip, deflate, br");
  conditional.if_none_match =
      "W/\"ps-0000000800-0101010101010101-0000000000000018\"";
  const DaemonServeDecision revalidated = Serve(conditional);
  EXPECT_TRUE(revalidated.not_modified);
  EXPECT_EQ(0x08, revalidated.alternate_id);
  // 24 bytes is under the compressor's pass-through floor, so the 304 leg
  // states no encoding axis on Apache, and the both-legs one still does.
  EXPECT_EQ("", ServeVaryFieldValue(revalidated, true));
  EXPECT_EQ("Accept-Encoding",
            ServeVaryFieldValueOnBothLegs(revalidated, true));
}

// ---------------------------------------------------------------------------
// The stored compressed copies.  The optimizer writes a gzip and a brotli
// sibling next to each optimized stylesheet, script and SVG image; a reader
// whose switch is on may hand one out, to a client that listed that coding,
// labelled with the coding read off the entry.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, TheCodingIsReadOffTheStoredMask) {
  EXPECT_EQ(1u, kPsTransferEncodingGzip);
  EXPECT_EQ(2u, kPsTransferEncodingBrotli);
  EXPECT_EQ("", ServeContentEncodingToken(0x08));
  EXPECT_EQ("gzip", ServeContentEncodingToken(0x48));
  EXPECT_EQ("br", ServeContentEncodingToken(0x88));
  // Only bits 6-7 count; every other axis is irrelevant to the label.
  EXPECT_EQ("br", ServeContentEncodingToken(0xBB));
  EXPECT_EQ("gzip", ServeContentEncodingToken(0x7F));
  // The reserved value names no coding.
  EXPECT_EQ("", ServeContentEncodingToken(0xC8));
}

TEST_F(DaemonServeArmTest, OnlyACodingListedByNameWithAWeightCounts) {
  struct {
    const char* header;
    const char* coding;
    bool advertised;
  } cases[] = {
      {"gzip, deflate, br", "br", true},
      {"gzip, deflate, br", "gzip", true},
      {"gzip, deflate, br, zstd", "br", true},
      {"BR", "br", true},
      {"Gzip", "gzip", true},
      {" br ; q=0.5 ", "br", true},
      {"br;q=1", "br", true},
      {"br;Q=1.000", "br", true},
      {"br;q=0.001", "br", true},
      {"gzip;q=0.8, br;q=0.9", "gzip", true},
      {"br;level=5", "br", true},
      {"", "br", false},
      {"identity", "br", false},
      {"gzip", "br", false},
      {"br;q=0", "br", false},
      {"br;q=0.0", "br", false},
      {"br;q=0.000", "br", false},
      {"br;q=0;level=5", "br", false},
      {"br;q=00", "br", false},
      {"br;q=1.5", "br", false},
      {"br;q=0.0001", "br", false},
      {"br;q=", "br", false},
      {"br;q=-1", "br", false},
      {"br;q= 1", "br", false},
      {"br;q =0", "br", false},
      {"br;q =1", "br", false},
      {"br; Q =0", "br", false},
      {"br; Q =1", "br", false},
      {"br;q\t=0", "br", false},
      {"br;q", "br", false},
      {"br; q ", "br", false},
      {"br;q=abc", "br", false},
      {"br;q=1x", "br", false},
      {"br, br;q=0", "br", false},
      {"*", "br", false},
      {"*;q=1", "gzip", false},
      {"x-brotli", "br", false},
      {"brotli", "br", false},
      {"x-gzip", "gzip", false},
      {"gzip", "", false},
  };
  for (const auto& c : cases) {
    EXPECT_EQ(c.advertised, ServeAcceptEncodingAdvertises(c.header, c.coding))
        << "Accept-Encoding: \"" << c.header << "\", coding \"" << c.coding
        << "\"";
  }
}

TEST_F(DaemonServeArmTest,
       TheSelectionKeepsTheClientsCodingOnlyWhenOnAndListed) {
  // Off: identity whatever the client said -- today's selection.
  EXPECT_EQ(0x09u, ServeSelectionMask(0x89, "gzip, deflate, br", false));
  EXPECT_EQ(0x09u, ServeSelectionMask(0x49, "gzip", false));
  // On: the classifier's coding, when the header lists it plainly.
  EXPECT_EQ(0x89u, ServeSelectionMask(0x89, "gzip, deflate, br", true));
  EXPECT_EQ(0x49u, ServeSelectionMask(0x49, "gzip", true));
  EXPECT_EQ(0x09u, ServeSelectionMask(0x09, "identity", true));
  // On, and the classifier answered a coding the header does not plainly
  // list: identity.  A classifier that reads `br;q=0;level=5` or `*` as
  // brotli does not get to decide what this module labels.
  EXPECT_EQ(0x09u, ServeSelectionMask(0x89, "br;q=0;level=5", true));
  EXPECT_EQ(0x09u, ServeSelectionMask(0x89, "*", true));
  EXPECT_EQ(0x09u, ServeSelectionMask(0x89, "gzip", true));
  EXPECT_EQ(0x09u, ServeSelectionMask(0x49, "br", true));
  // The reserved coding is never kept.
  EXPECT_EQ(0x09u, ServeSelectionMask(0xC9, "gzip, br", true));
  // Every other axis is the classifier's, untouched, either way.
  EXPECT_EQ(0xBAu, ServeSelectionMask(0xBA, "br", true));
  EXPECT_EQ(0x3Au, ServeSelectionMask(0xBA, "br", false));
}

TEST_F(DaemonServeArmTest,
       ACodedCopyIsServableOnlyWhenOnListedAndForItsClasses) {
  // Identity is servable to everyone, switch or not -- the floor.
  EXPECT_TRUE(ServeEncodingIsServable(0x08, 0x09, kPsContentCss, false));
  EXPECT_TRUE(ServeEncodingIsServable(0x08, 0x89, kPsContentHtml, true));
  // Off: no coded copy, for anyone.
  EXPECT_FALSE(ServeEncodingIsServable(0x88, 0x89, kPsContentCss, false));
  // On: exactly the coding the selection kept, for a stylesheet, a script
  // or an image -- an image only from the original-format slot, where an
  // SVG URL's coded copies sit.
  EXPECT_TRUE(ServeEncodingIsServable(0x88, 0x89, kPsContentCss, true));
  EXPECT_TRUE(ServeEncodingIsServable(0x48, 0x49, kPsContentJs, true));
  EXPECT_TRUE(ServeEncodingIsServable(0x88, 0x89, kPsContentImage, true));
  // A coded image in a converted-format slot (WebP, AVIF, kSvg): never.
  // The served media type is corrected by sniffing the body, which cannot
  // see through a content coding.
  EXPECT_FALSE(ServeEncodingIsServable(0x89, 0x89, kPsContentImage, true));
  EXPECT_FALSE(ServeEncodingIsServable(0x8A, 0x8A, kPsContentImage, true));
  EXPECT_FALSE(ServeEncodingIsServable(0x8B, 0x89, kPsContentImage, true));
  // The slot rule is the image class's alone.
  EXPECT_TRUE(ServeEncodingIsServable(0x89, 0x89, kPsContentCss, true));
  // Any other coding: never.
  EXPECT_FALSE(ServeEncodingIsServable(0x48, 0x89, kPsContentCss, true));
  EXPECT_FALSE(ServeEncodingIsServable(0x88, 0x49, kPsContentCss, true));
  EXPECT_FALSE(ServeEncodingIsServable(0x88, 0x09, kPsContentCss, true));
  // HTML and unclassified content stay uncoded.
  EXPECT_FALSE(ServeEncodingIsServable(0x88, 0x89, kPsContentHtml, true));
  EXPECT_FALSE(ServeEncodingIsServable(0x88, 0x89, kPsContentOther, true));
  // The reserved coding is never servable.
  EXPECT_FALSE(ServeEncodingIsServable(0xC8, 0xC9, kPsContentCss, true));
  EXPECT_TRUE(ServeEncodedContentClass(kPsContentCss));
  EXPECT_TRUE(ServeEncodedContentClass(kPsContentJs));
  EXPECT_TRUE(ServeEncodedContentClass(kPsContentImage));
  EXPECT_FALSE(ServeEncodedContentClass(kPsContentHtml));
  EXPECT_FALSE(ServeEncodedContentClass(kPsContentOther));
  EXPECT_FALSE(ServeEncodedContentClass(99));
}

TEST_F(DaemonServeArmTest, OnABrotliClientGetsTheStoredBrotliCopy) {
  UseStylesheetFamily();
  const DaemonServeRequest request = CssRequest("gzip, deflate, br");
  const DaemonServeDecision decision = ServeEncoded(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(kPsServeClassOptimized, decision.serve_class);
  EXPECT_EQ(0x89u, decision.selection_mask);
  EXPECT_EQ(0x88, decision.alternate_id);
  EXPECT_EQ(0x88u, decision.stored_mask);
  EXPECT_EQ("br", decision.content_encoding);
  EXPECT_EQ(152u, decision.body.size());
  // The client's own mask is the classifier's answer, unmoved by the switch.
  const DaemonServeDecision off = Serve(request);
  EXPECT_EQ(off.client_mask, decision.client_mask);
  // A served coded copy is exact on every axis that matters: no re-notify.
  EXPECT_FALSE(decision.fallback_hit);
  // The validator is per coding: the brotli copy's own capability field
  // and length -- the identity field is the shared source binding, which
  // is exactly what must NOT change between the siblings -- and never the
  // suffix the server's compressor appends to tags of the responses it
  // compresses.
  EXPECT_EQ("W/\"ps-0000008800-0101010101010101-0000000000000098\"",
            decision.etag);
  ASSERT_FALSE(off.etag.empty());
  EXPECT_NE(off.etag, decision.etag);
  EXPECT_FALSE(strings::EndsWith(decision.etag, "-gzip\""));
}

TEST_F(DaemonServeArmTest, OnAGzipOnlyClientGetsTheStoredGzipCopy) {
  UseStylesheetFamily();
  const DaemonServeDecision decision = ServeEncoded(CssRequest("gzip"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x48, decision.alternate_id);
  EXPECT_EQ("gzip", decision.content_encoding);
  EXPECT_EQ(88u, decision.body.size());
  EXPECT_EQ("W/\"ps-0000004800-0101010101010101-0000000000000058\"",
            decision.etag);
}

TEST_F(DaemonServeArmTest, OnWithoutACodedCopyTheIdentityCopyIsServedAsToday) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // kPsContentCss
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  // The same stamped binding as UseStylesheetFamily, so the identity copy's
  // serve carries the tier-1 validator.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);
  SetAlternates("08:00:1,0c:00:0");
  const DaemonServeRequest request = CssRequest("gzip, deflate, br");
  const DaemonServeDecision decision = ServeEncoded(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x08, decision.alternate_id);
  EXPECT_TRUE(decision.content_encoding.empty());
  EXPECT_EQ("W/\"ps-0000000800-0101010101010101-0000000000000018\"",
            decision.etag);
  // NOT a fallback.  The selection kept brotli and the stored copy is
  // identity, but the worker writes the coded siblings of every variant
  // itself: asking it for one on every request would be permanent traffic
  // for nothing.
  EXPECT_NE(decision.stored_mask, decision.selection_mask);
  EXPECT_FALSE(decision.fallback_hit);
  const int before = NotifyCount();
  EXPECT_FALSE(Renotify(request, decision));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, AClientThatDidNotListTheCodingIsNeverServedIt) {
  UseStylesheetFamily();
  // The stand-in's classifier finds `br` by substring, so it answers
  // brotli for every one of these -- and none of them lists `br` by name
  // with a weight above zero.  The coding on the wire is never the
  // classifier's call alone.
  for (const char* accept_encoding :
       {"br;q=0", "br;q=0;level=5", "br;q=00", "br;q=0.0001", "x-brotli",
        "brotli, gzip;q=0"}) {
    SCOPED_TRACE(accept_encoding);
    const DaemonServeDecision decision =
        ServeEncoded(CssRequest(accept_encoding));
    ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
    ASSERT_EQ(kPsTransferEncodingBrotli,
              ServeTransferEncoding(decision.client_mask));
    EXPECT_EQ(kPsTransferEncodingIdentity,
              ServeTransferEncoding(decision.selection_mask));
    EXPECT_EQ(0x08, decision.alternate_id);
    EXPECT_TRUE(decision.content_encoding.empty());
  }
}

TEST_F(DaemonServeArmTest, AReaderServesUncodedCopiesUnlessTold) {
  UseStylesheetFamily();
  const DaemonServeDecision off = Serve(CssRequest("gzip, deflate, br"));
  EXPECT_EQ(0x08, off.alternate_id);
  EXPECT_TRUE(off.content_encoding.empty());
  // The durable original is origin bytes: never labelled, switch or not.
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = ServeEncoded(CssRequest("br"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  EXPECT_TRUE(original.content_encoding.empty());
}

TEST_F(DaemonServeArmTest,
       AnHtmlEntryFallsThroughEvenWhenStoredEncodingsAreOn) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "0", 1);  // kPsContentHtml
  setenv("PS_STUB_ORIGIN_CT", "text/html", 1);
  SetAlternates("08:00:1,88:00:1,0c:00:0");
  DaemonServeRequest request = CssRequest("gzip, deflate, br");
  request.url = "/a/page.html";
  request.accept = "text/html";
  const DaemonServeDecision decision = ServeEncoded(request);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kHtmlClassicChain, decision.reason);
  EXPECT_FALSE(decision.selected);
  EXPECT_TRUE(decision.body.empty());
}

TEST_F(DaemonServeArmTest, TheByIdRetryStillReachesTheUncodedSiblingWhenOn) {
  // The vectorized-URL regime with the switch on: a brotli SVG variant
  // outranks everything and is refused on its format; the client's format
  // exists only as the uncoded copy.  The retry asks for the client's
  // coding first and then for identity, so the variant is still served
  // rather than lost to the durable original.
  SetAlternates("8b:00:1,09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.accept_encoding = "gzip, deflate, br";
  const DaemonServeDecision decision = ServeEncoded(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  EXPECT_TRUE(decision.content_encoding.empty());
  const GoogleString log = CallLog();
  EXPECT_NE(GoogleString::npos, log.find("selected=139"));
  EXPECT_NE(GoogleString::npos,
            log.find("read_alternate url=/a/photo.png id=137 miss"));
  EXPECT_NE(GoogleString::npos,
            log.find("read_alternate url=/a/photo.png id=136 miss"));
  EXPECT_NE(GoogleString::npos,
            log.find("read_alternate url=/a/photo.png id=9\n"));
}

TEST_F(DaemonServeArmTest, ACodedCopyInAConvertedFormatSlotIsNeverServed) {
  // A brotli copy in the WebP slot outranks its uncoded sibling for a
  // brotli client.  It is refused: the served media type is corrected by
  // sniffing the body, which cannot see through a content coding, so WebP
  // bytes would go out under the origin's image/png.  The uncoded WebP copy
  // is served instead, unlabelled.
  SetAlternates("89:00:1,09:00:1,0c:00:0");
  DaemonServeRequest request = Request("image/webp");
  request.accept_encoding = "gzip, deflate, br";
  const DaemonServeDecision decision = ServeEncoded(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_EQ(0x09, decision.alternate_id);
  EXPECT_EQ(0x09u, decision.stored_mask);
  EXPECT_TRUE(decision.content_encoding.empty());
  EXPECT_FALSE(decision.fallback_hit);
  const GoogleString log = CallLog();
  // The peer did offer the coded copy; the refusal is this arm's.
  EXPECT_NE(GoogleString::npos, log.find("selected=137"));
  EXPECT_NE(GoogleString::npos,
            log.find("read_alternate url=/a/photo.png id=9\n"));
}

TEST_F(DaemonServeArmTest, ACodedServeVariesOnAcceptEncodingOnBothLegs) {
  const GoogleString small(10, 'a');
  const GoogleString big(kServeCompressorPassThroughBytes + 1, 'a');
  // No compressor ever sees a coded body, so the arm is the only emitter of
  // the encoding axis -- on the 200 and the 304 alike, whatever the length
  // and whether or not the media type is one the server compresses.
  DaemonServeDecision decision = VaryDecision(false, false, small);
  decision.content_encoding = kServeContentEncodingBrotli;
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(decision, false));
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(decision, true));
  decision.not_modified = true;
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(decision, false));
  decision.emit_vary_accept = true;
  EXPECT_EQ("Accept, Accept-Encoding", ServeVaryFieldValue(decision, false));
  EXPECT_EQ("Accept, Accept-Encoding",
            ServeVaryFieldValueOnBothLegs(decision, false));
  decision.not_modified = false;
  EXPECT_EQ("Accept, Accept-Encoding",
            ServeVaryFieldValueOnBothLegs(decision, false));
  // Stated once, even where the compressor rule would state it as well.
  DaemonServeDecision both = VaryDecision(false, true, big);
  both.content_encoding = kServeContentEncodingGzip;
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(both, true));
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValueOnBothLegs(both, true));
}

TEST_F(DaemonServeArmTest, TheBrotliCopysTagRevalidatesOnlyTheBrotliCopy) {
  UseStylesheetFamily();
  const DaemonServeDecision first =
      ServeEncoded(CssRequest("gzip, deflate, br"));
  ASSERT_EQ("br", first.content_encoding);
  // The copy carries the tier-1 validator, so the distinctness legs below
  // name different representations rather than comparing nothing.
  ASSERT_FALSE(first.etag.empty());

  DaemonServeRequest again = CssRequest("gzip, deflate, br");
  again.if_none_match = first.etag;
  const DaemonServeDecision revalidated = ServeEncoded(again);
  EXPECT_TRUE(revalidated.not_modified);
  EXPECT_EQ(kPsServeClassOptimized, revalidated.serve_class);
  // The 304 knows which copy it revalidates, so its `Vary` is its 200's.
  EXPECT_EQ("br", revalidated.content_encoding);
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(revalidated, true));

  // The same tag from a client that is now served the gzip copy names a
  // different representation...
  DaemonServeRequest gzip_only = CssRequest("gzip");
  gzip_only.if_none_match = first.etag;
  EXPECT_FALSE(ServeEncoded(gzip_only).not_modified);
  // ...and so it does once the switch is off and the uncoded copy goes out.
  DaemonServeRequest off = CssRequest("gzip, deflate, br");
  off.if_none_match = first.etag;
  EXPECT_FALSE(Serve(off).not_modified);
}

// Archived request: https://github.com/apache/incubator-pagespeed-mod/issues/1148
// ("Support Brotli as an encoding scheme when client has Accept-Encoding").
// With stored encodings on, an optimized script is sent to a client that
// lists br as the stored brotli copy, to a gzip-only client as the stored
// gzip copy, and to a client that lists neither uncoded; each coded serve
// varies on Accept-Encoding and carries a validator of its own. The
// stylesheet cases above cover the same for CSS.
TEST_F(DaemonServeArmTest, AScriptIsServedAsTheStoredBrotliCopyWhenAsked) {
  UseStylesheetFamily();
  setenv("PS_STUB_READ_CONTENT_TYPE", "2", 1);  // kPsContentJs
  setenv("PS_STUB_ORIGIN_CT", "text/javascript", 1);
  auto script_request = [this](StringPiece accept_encoding) {
    DaemonServeRequest request = CssRequest(accept_encoding);
    request.url = "/a/app.js";
    request.accept = "*/*";
    return request;
  };

  const DaemonServeDecision br =
      ServeEncoded(script_request("gzip, deflate, br"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, br.verdict);
  EXPECT_EQ(kPsContentJs, br.ps_content_type);
  EXPECT_EQ(0x88, br.alternate_id);
  EXPECT_EQ("br", br.content_encoding);
  EXPECT_EQ(152u, br.body.size());
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(br, true));

  const DaemonServeDecision gzip = ServeEncoded(script_request("gzip"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, gzip.verdict);
  EXPECT_EQ(0x48, gzip.alternate_id);
  EXPECT_EQ("gzip", gzip.content_encoding);
  EXPECT_EQ(88u, gzip.body.size());
  EXPECT_EQ("Accept-Encoding", ServeVaryFieldValue(gzip, true));

  const DaemonServeDecision identity = ServeEncoded(script_request("identity"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, identity.verdict);
  EXPECT_EQ(0x08, identity.alternate_id);
  EXPECT_TRUE(identity.content_encoding.empty());
  EXPECT_EQ(24u, identity.body.size());

  // One validator per representation.
  ASSERT_FALSE(br.etag.empty());
  ASSERT_FALSE(gzip.etag.empty());
  ASSERT_FALSE(identity.etag.empty());
  EXPECT_NE(br.etag, gzip.etag);
  EXPECT_NE(br.etag, identity.etag);
  EXPECT_NE(gzip.etag, identity.etag);

  // Off by default: with the switch off the brotli client gets the
  // uncoded copy, as before.
  const DaemonServeDecision off = Serve(script_request("gzip, deflate, br"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, off.verdict);
  EXPECT_EQ(0x08, off.alternate_id);
  EXPECT_TRUE(off.content_encoding.empty());
}

TEST_F(DaemonServeArmTest, ACodedServeIsRecordedAtTheBytesSent) {
  // The accounting every port performs, end to end: the hit is recorded
  // with the bytes that go on the wire -- the coded copy's -- against the
  // uncompressed original, under the coded copy's own mask, which is what
  // the optimizer splits its per-coding rows on.
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4096", 1);
  UseStylesheetFamily();
  const DaemonServeDecision decision = ServeEncoded(CssRequest("br"));
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_TRUE(decision.worker_processed);
  DaemonServeStats stats(abi_.get(), "/run/parity/cache");
  stats.RecordHit(decision.ps_content_type, decision.origin_content_length,
                  decision.body.size(), decision.stored_mask);
  EXPECT_NE(GoogleString::npos,
            CallLog().find("serve_hit type=1 original=4096 optimized=152 "
                           "mask=88"));
}

}  // namespace

// ---------------------------------------------------------------------------
// A lost optimized copy: recognised, limited, and asked for.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, AStoredOriginalBesideCopiesOfASmallerCopyIsALoss) {
  // The original is 4307 bytes; the gzip copy compresses 3899: it is the
  // gzip of an optimized copy, and that copy is not in the entry.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_STREQ(daemon_serve_reason::kDurableOriginal, decision.reason);
  EXPECT_EQ(kPsServeClassOriginalPending, decision.serve_class);
  EXPECT_TRUE(decision.lost_optimized_copy);
  EXPECT_EQ(1, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, CompressedCopiesOfTheOriginalItselfAreNotALoss) {
  // Already minimal: the gzip copy compresses the original, all 4307 bytes
  // of it.  Nothing was ever due, and nothing is asked for.
  UseStylesheetWithoutAnIdentityCopy("4307", "4307");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest, AnOriginalWithNoOptimizerCopiesIsNotALoss) {
  // Not optimized yet, or not optimizable: the entry is the original alone.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4307", 1);
  setenv("PS_STUB_GZIP_ISIZE", "3899", 1);
  SetAlternates("0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest, WithoutAGzipCopyTheArmDoesNotGuess) {
  // Only the brotli copy is there (an optimizer run without gzip).  A brotli
  // stream does not say what it compresses, so the arm cannot tell a loss
  // from a verdict and reports none.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4307", 1);
  setenv("PS_STUB_GZIP_ISIZE", "3899", 1);
  SetAlternates("88:00:1,0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest,
       ACompressedCopyTheOptimizerDidNotWriteIsNotEvidence) {
  // A gzip-coded entry that is not marked as the optimizer's own output
  // says nothing about what the optimizer did with this URL.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4307", 1);
  setenv("PS_STUB_GZIP_ISIZE", "3899", 1);
  SetAlternates("48:00:0,0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest, ACopyWithNoRecordedOriginalLengthIsNotEvidence) {
  // Without the original's length there is nothing to compare with.
  UseStylesheetWithoutAnIdentityCopy("0", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest, AnImageIsNeverAskedFor) {
  // An image's variants can be absent for many reasons the entry does not
  // show; the arm asks for stylesheets and scripts only, and does not even
  // look for an image.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  setenv("PS_STUB_READ_CONTENT_TYPE", "3", 1);  // kPsContentImage
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
  EXPECT_EQ(0, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AScriptIsAskedForLikeAStylesheet) {
  UseStylesheetWithoutAnIdentityCopy("45000", "21000");
  setenv("PS_STUB_READ_CONTENT_TYPE", "2", 1);  // kPsContentJs
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_TRUE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest, AnAcceptNegotiatingOriginIsNeverAskedFor) {
  // The durable original carries the origin-negotiates-on-Accept mark: the
  // optimizer never derives copies for such a URL, so there is nothing to
  // ask for, whatever else the entry holds.
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4307", 1);
  setenv("PS_STUB_GZIP_ISIZE", "3899", 1);
  SetAlternates("48:00:1,88:00:1,0c:04:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  ASSERT_TRUE(decision.vary_accept_origin_declared);
  EXPECT_FALSE(decision.lost_optimized_copy);
  EXPECT_EQ(0, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AReaderWithoutALimiterNeverProbes) {
  // The default, and every port that has not opted in: no extra read, no
  // flag, exactly the serve it always was.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  const DaemonServeDecision decision = Serve(CssRequest("identity"));
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
  EXPECT_EQ(0, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AnOptimizedServeIsNeverALoss) {
  // The whole family is there: the identity copy is served and nothing is
  // looked for.
  UseStylesheetFamily();
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "4307", 1);
  setenv("PS_STUB_GZIP_ISIZE", "3899", 1);
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
  EXPECT_EQ(0, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, TheProbeLeavesTheServedBytesAlone) {
  // The served body borrows from the read the reader holds.  The probe is a
  // second read of another entry; it must not release or replace the first.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  DaemonServeReader reader(abi_.get(), cache_);
  reader.set_heal_notify_limiter(&limiter);
  const DaemonServeDecision decision =
      reader.Serve(CssRequest("identity"), 1100 /* now_seconds */);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  ASSERT_TRUE(decision.lost_optimized_copy);
  // The durable original's body in the stand-in: 16 + 0x0c bytes of 'a'.
  ASSERT_EQ(28u, decision.body.size());
  EXPECT_EQ(GoogleString(28, 'a'), decision.body.as_string());
  EXPECT_EQ(kPsSentinelOriginal, decision.alternate_id);
}

TEST_F(DaemonServeArmTest, TheSecondServeInsideTheWindowIsNotProbed) {
  // One look per URL per window, however many requests arrive.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  EXPECT_TRUE(ServeWithLimiter(request, &limiter, 1100).lost_optimized_copy);
  EXPECT_EQ(1, GzipCopyReads());
  EXPECT_FALSE(ServeWithLimiter(request, &limiter, 1105).lost_optimized_copy);
  EXPECT_FALSE(ServeWithLimiter(request, &limiter, 1109).lost_optimized_copy);
  EXPECT_EQ(1, GzipCopyReads()) << "a serve inside the window read again";
  EXPECT_TRUE(ServeWithLimiter(request, &limiter, 1110).lost_optimized_copy);
  EXPECT_EQ(2, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AnAlreadyMinimalStylesheetCostsOneLookPerWindow) {
  // The legitimate case is looked at once per window too, and never asked
  // for: the window is taken by the look, not by the answer.
  UseStylesheetWithoutAnIdentityCopy("4307", "4307");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  for (int64 now = 1100; now < 1110; ++now) {
    EXPECT_FALSE(ServeWithLimiter(request, &limiter, now).lost_optimized_copy);
  }
  EXPECT_EQ(1, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AFloodOfOtherUrlsDoesNotHideALostOne) {
  // Thousands of other stylesheets are served as their stored originals in
  // the same window -- here already minimal ones, which are looked at and
  // found whole.  The one URL that did lose its copy is still recognised.
  DaemonHealNotifyLimiter limiter(1);
  UseStylesheetWithoutAnIdentityCopy("4307", "4307");
  GoogleString url;
  for (int i = 0; i < 3000; ++i) {
    url = StrCat("/flood/s", IntegerToString(i), ".css");
    DaemonServeRequest request = CssRequest("identity");
    request.url = url;
    ASSERT_FALSE(ServeWithLimiter(request, &limiter, 1100).lost_optimized_copy)
        << url;
  }
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  EXPECT_TRUE(ServeWithLimiter(CssRequest("identity"), &limiter, 1100)
                  .lost_optimized_copy)
      << "a busy server kept a lost stylesheet from being asked for";
}

TEST_F(DaemonServeArmTest, ALostCopyIsAnsweredWithOneOrdinaryNotification) {
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  const DaemonServeDecision decision = ServeWithLimiter(request, &limiter);
  ASSERT_TRUE(decision.lost_optimized_copy);

  const int before = NotifyCount();
  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_heal_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_heal_notify_failed");
  EXPECT_TRUE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                        decision, default_context_,
                                        default_signature_, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  // The stylesheet's own class and the client's raw mask -- a capability
  // vector the classifier produced, never a reserved value.
  EXPECT_NE(
      GoogleString::npos,
      CallLog().find(StrCat("url=", kCssUrl, " host=", kHost,
                            " scheme=", kScheme, " content_type=1 mask=",
                            static_cast<uint64>(decision.client_mask), " ")));
  EXPECT_EQ(1, notified->Get());
  EXPECT_EQ(0, failed->Get());
}

TEST_F(DaemonServeArmTest, AFailedHealSendMovesTheFailureCounterOnly) {
  setenv("PS_STUB_NOTIFY_FAIL", "1", 1);
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  const DaemonServeDecision decision = ServeWithLimiter(request, &limiter);
  ASSERT_TRUE(decision.lost_optimized_copy);

  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_heal_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_heal_notify_failed");
  const int before = NotifyCount();
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         decision, default_context_,
                                         default_signature_, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  EXPECT_EQ(0, notified->Get());
  EXPECT_EQ(1, failed->Get());
}

TEST_F(DaemonServeArmTest, NothingIsAskedForWithoutTheFlagOrTheContext) {
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  const DaemonServeDecision lost = ServeWithLimiter(request, &limiter);
  ASSERT_TRUE(lost.lost_optimized_copy);
  const int before = NotifyCount();

  // A decision that does not carry the flag asks for nothing.
  DaemonServeDecision plain = lost;
  plain.lost_optimized_copy = false;
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         plain, default_context_,
                                         default_signature_, nullptr, nullptr));
  // Nor does a flag on anything but a durable-original serve.
  DaemonServeDecision wrong_verdict = lost;
  wrong_verdict.verdict = DaemonServeVerdict::kServeOptimized;
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         wrong_verdict, default_context_,
                                         default_signature_, nullptr, nullptr));
  // Both halves of the option context, or nothing.
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         lost, "", default_signature_, nullptr,
                                         nullptr));
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         lost, default_context_, "", nullptr,
                                         nullptr));
  EXPECT_EQ(before, NotifyCount());
}

// ---------------------------------------------------------------------------
// An original recorded while the worker was down: asked for again.
// ---------------------------------------------------------------------------

TEST_F(DaemonServeArmTest, AnOriginalOnlyFamilyIsReNotifiedOncePerWindow) {
  SetAlternates("0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = Request("image/webp");

  const DaemonServeDecision first = ServeWithLimiter(request, &limiter, 1100);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, first.verdict);
  EXPECT_TRUE(first.original_only_family);
  EXPECT_TRUE(first.renotify_original_only);
  EXPECT_FALSE(first.lost_optimized_copy);

  // A hot URL: the state is still reported, the ask is not repeated.
  const DaemonServeDecision hot = ServeWithLimiter(request, &limiter, 1101);
  EXPECT_TRUE(hot.original_only_family);
  EXPECT_FALSE(hot.renotify_original_only);

  // The next window asks again.
  const DaemonServeDecision later = ServeWithLimiter(
      request, &limiter, 1100 + DaemonHealNotifyLimiter::kIntervalSeconds);
  EXPECT_TRUE(later.renotify_original_only);
}

TEST_F(DaemonServeArmTest, TheReNotificationIsSentAndCounted) {
  SetAlternates("0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision decision = ServeWithLimiter(request, &limiter);
  ASSERT_TRUE(decision.renotify_original_only);

  SimpleStats stats(thread_system_.get());
  Variable* notified = stats.AddVariable("ipro_daemon_heal_notified");
  Variable* failed = stats.AddVariable("ipro_daemon_heal_notify_failed");
  const int before = NotifyCount();
  EXPECT_TRUE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                        decision, default_context_,
                                        default_signature_, notified, failed));
  EXPECT_EQ(before + 1, NotifyCount());
  EXPECT_NE(
      GoogleString::npos,
      CallLog().find(StrCat("url=", kUrl, " host=", kHost, " scheme=", kScheme,
                            " content_type=3 mask=",
                            static_cast<uint64>(decision.client_mask), " ")));
  EXPECT_EQ(1, notified->Get());
  EXPECT_EQ(0, failed->Get());

  // A failed send moves the failure counter only.
  setenv("PS_STUB_NOTIFY_FAIL", "1", 1);
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         decision, default_context_,
                                         default_signature_, notified, failed));
  EXPECT_EQ(1, notified->Get());
  EXPECT_EQ(1, failed->Get());
}

TEST_F(DaemonServeArmTest, ASuppressedReNotificationSendsNothing) {
  SetAlternates("0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = Request("image/webp");
  ServeWithLimiter(request, &limiter, 1100);
  const DaemonServeDecision hot = ServeWithLimiter(request, &limiter, 1101);
  ASSERT_FALSE(hot.renotify_original_only);
  const int before = NotifyCount();
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         hot, default_context_,
                                         default_signature_, nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, ReNotificationNeedsALimiterAndTheOptionContext) {
  SetAlternates("0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  // A reader with no limiter reports the state and never asks.
  const DaemonServeDecision unlimited = Serve(request);
  EXPECT_TRUE(unlimited.original_only_family);
  EXPECT_FALSE(unlimited.renotify_original_only);

  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision = ServeWithLimiter(request, &limiter);
  ASSERT_TRUE(decision.renotify_original_only);
  const int before = NotifyCount();
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         decision, "", default_signature_,
                                         nullptr, nullptr));
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         decision, default_context_, "",
                                         nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, AnOriginOfferingAcceptIsNeverReNotified) {
  SetAlternates("0c:04:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(Request("image/webp"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_TRUE(decision.original_only_family);
  EXPECT_FALSE(decision.renotify_original_only);
}

TEST_F(DaemonServeArmTest, VariantsThatAreNotSelectableAreNotAnEmptyFamily) {
  // The vectorised family: a variant exists but is refused for this request,
  // so the request is answered with the original.  The family is not empty,
  // and nobody is asked for work that has been done.
  setenv("PS_STUB_CLASSIFY_VIEWPORT", "3", 1);
  SetAlternates("0b:00:1,0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(Request("image/webp"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.original_only_family);
  EXPECT_FALSE(decision.renotify_original_only);
}

TEST_F(DaemonServeArmTest, AVariantServeIsNeverAnOriginalOnlyFamily) {
  SetAlternates("09:00:1,0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(Request("image/webp"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  EXPECT_FALSE(decision.original_only_family);
  EXPECT_FALSE(decision.renotify_original_only);
}

TEST_F(DaemonServeArmTest, ALostCopyKeepsItsOwnAskAndIsNotAnEmptyFamily) {
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_TRUE(decision.lost_optimized_copy);
  EXPECT_FALSE(decision.original_only_family);
  EXPECT_FALSE(decision.renotify_original_only);
}

TEST_F(DaemonServeArmTest, AnAlreadyMinimalStylesheetIsNotOriginalOnly) {
  // Gzip copies of the original only, no identity copy: the worker has
  // finished with the URL.  Nothing is flagged and the ask limiter is never
  // entered, so a hot minimal stylesheet costs the worker nothing.
  UseStylesheetWithoutAnIdentityCopy("4307", "4307");
  DaemonHealNotifyLimiter limiter(1);
  const int before = NotifyCount();
  for (int64 now = 1100;
       now < 1100 + 5 * DaemonHealNotifyLimiter::kIntervalSeconds;
       now += DaemonHealNotifyLimiter::kIntervalSeconds) {
    const DaemonServeDecision decision =
        ServeWithLimiter(CssRequest("identity"), &limiter, now);
    ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
    EXPECT_FALSE(decision.original_only_family);
    EXPECT_FALSE(decision.renotify_original_only);
    EXPECT_FALSE(decision.lost_optimized_copy);
  }
  EXPECT_EQ(before, NotifyCount());
}

TEST_F(DaemonServeArmTest, AStylesheetOriginalOnlyFamilyIsReNotifiedToo) {
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  SetAlternates("0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_TRUE(decision.original_only_family);
  EXPECT_TRUE(decision.renotify_original_only);
}

TEST_F(DaemonServeArmTest, ANoTransformOriginalIsNeverAskedFor) {
  setenv("PS_STUB_ORIGIN_CCFLAGS",
         IntegerToString(kPsCcOriginNoTransform).c_str(), 1);
  DaemonHealNotifyLimiter limiter(1);
  // An image, a stylesheet with no copy at all, and one that looks as if its
  // optimized copy went missing: each of them is asked for without the
  // directive (the cases above).
  SetAlternates("0c:00:0");
  const DaemonServeDecision image =
      ServeWithLimiter(Request("image/webp"), &limiter);
  setenv("PS_STUB_READ_CONTENT_TYPE", "1", 1);  // css
  setenv("PS_STUB_ORIGIN_CT", "text/css", 1);
  const DaemonServeDecision css =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter second_limiter(1);
  const DaemonServeDecision lost =
      ServeWithLimiter(CssRequest("identity"), &second_limiter);
  for (const DaemonServeDecision* decision : {&image, &css, &lost}) {
    ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision->verdict);
    EXPECT_FALSE(decision->renotify_original_only);
    EXPECT_FALSE(decision->lost_optimized_copy);
    EXPECT_FALSE(decision->original_only_family);
  }
}

TEST_F(DaemonServeArmTest, ANoTransformOriginalIsServedInsteadOfItsVariants) {
  UseStylesheetFamily();
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized,
            Serve(CssRequest("identity")).verdict);
  setenv("PS_STUB_ORIGIN_CCFLAGS",
         IntegerToString(kPsCcOriginNoTransform).c_str(), 1);
  const DaemonServeDecision plain = Serve(CssRequest("identity"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, plain.verdict);
  EXPECT_EQ(kPsSentinelOriginal, plain.alternate_id);
  const DaemonServeDecision coded = ServeEncoded(CssRequest("gzip, br"));
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, coded.verdict);
  EXPECT_EQ(kPsSentinelOriginal, coded.alternate_id);
}

// A file that a page names with an integrity hash.
TEST_F(DaemonServeArmTest, AnOriginalOnlyReaderSendsAndAsksForNoVariant) {
  UseStylesheetFamily();
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized,
            Serve(CssRequest("identity")).verdict);
  DaemonServeReader reader(abi_.get(), cache_);
  reader.set_original_only(true);
  reader.set_serve_stored_encodings(true);
  for (const char* encoding : {"identity", "gzip, br"}) {
    const DaemonServeDecision decision =
        reader.Serve(CssRequest(encoding), 1100 /* now_seconds */);
    EXPECT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
    EXPECT_EQ(kPsSentinelOriginal, decision.alternate_id);
  }

  // And a file without variants is not asked for.
  SetAlternates("0c:00:0");
  DaemonHealNotifyLimiter limiter(1);
  ASSERT_TRUE(ServeWithLimiter(CssRequest("identity"), &limiter)
                  .renotify_original_only);
  DaemonHealNotifyLimiter second_limiter(1);
  reader.set_heal_notify_limiter(&second_limiter);
  const DaemonServeDecision alone =
      reader.Serve(CssRequest("identity"), 1100 /* now_seconds */);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal, alone.verdict);
  EXPECT_FALSE(alone.renotify_original_only);
  EXPECT_FALSE(alone.original_only_family);
}

TEST_F(DaemonServeArmTest, TheOriginalOnlyStateIsCounted) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), nullptr);

  SetAlternates("0c:00:0");
  const DaemonServeDecision only = Serve(Request("image/webp"));
  ASSERT_TRUE(only.original_only_family);
  RecordDaemonServeCounters(&rewrite_stats, only, DaemonServeSent());
  RecordDaemonServeCounters(&rewrite_stats, only, DaemonServeSent());
  EXPECT_EQ(2, stats.GetVariable("ipro_daemon_served_original")->Get());
  EXPECT_EQ(2, stats.GetVariable("ipro_daemon_served_original_only")->Get());

  // A variant serve moves neither.
  SetAlternates("09:00:1,0c:00:0");
  RecordDaemonServeCounters(&rewrite_stats, Serve(Request("image/webp")),
                            DaemonServeSent());
  EXPECT_EQ(2, stats.GetVariable("ipro_daemon_served_original_only")->Get());
}

// ---------------------------------------------------------------------------
// The limiter on its own.
// ---------------------------------------------------------------------------

TEST(DaemonHealNotifyLimiterTest, OneLookAndOneAskPerUrlPerWindow) {
  DaemonHealNotifyLimiter limiter(1);
  EXPECT_TRUE(limiter.ShouldLook("http://a.test/x.css", 100));
  EXPECT_FALSE(limiter.ShouldLook("http://a.test/x.css", 100));
  EXPECT_FALSE(limiter.ShouldLook("http://a.test/x.css", 109));
  EXPECT_TRUE(limiter.ShouldLook("http://a.test/x.css", 110));
  EXPECT_FALSE(limiter.ShouldLook("http://a.test/x.css", 119));
  // The two questions are independent: a look does not use up the ask.
  EXPECT_TRUE(limiter.AdmitAsk("http://a.test/x.css", 110));
  EXPECT_FALSE(limiter.AdmitAsk("http://a.test/x.css", 119));
  EXPECT_TRUE(limiter.AdmitAsk("http://a.test/x.css", 120));
}

TEST(DaemonHealNotifyLimiterTest, AFloodOfOtherUrlsNeverRefusesAUrl) {
  // The whole server's stylesheets and scripts pass through ShouldLook --
  // not yet optimized, already minimal, or a visitor cycling query strings.
  // However many there are, a URL that is asked about is never refused
  // because of them: at worst its slot was taken over and it is looked at
  // again.
  DaemonHealNotifyLimiter limiter(1);
  for (int i = 0; i < 100000; ++i) {
    limiter.ShouldLook(StrCat("http://flood.test/s.css?v=", IntegerToString(i)),
                       100);
  }
  EXPECT_TRUE(limiter.ShouldLook("http://a.test/lost.css", 100));
  // Nothing but lost URLs ever enters the ask table, so the flood above
  // cannot have touched it.
  EXPECT_TRUE(limiter.AdmitAsk("http://a.test/lost.css", 100));
  EXPECT_FALSE(limiter.AdmitAsk("http://a.test/lost.css", 105));
  // A second flood while the window is live: the URL may be looked at again
  // (its look slot was reused), and is still asked for at most once.
  for (int i = 0; i < 100000; ++i) {
    limiter.ShouldLook(StrCat("http://flood.test/t.css?v=", IntegerToString(i)),
                       105);
  }
  EXPECT_FALSE(limiter.AdmitAsk("http://a.test/lost.css", 106));
  EXPECT_TRUE(limiter.AdmitAsk("http://a.test/lost.css", 110));
}

TEST(DaemonHealNotifyLimiterTest, ItsMemoryIsFixed) {
  // Two tables of kSlots small entries and nothing that grows: no URL text
  // is stored, however long the URL.
  EXPECT_LE(sizeof(DaemonHealNotifyLimiter), static_cast<size_t>(64 * 1024));
  DaemonHealNotifyLimiter limiter(1);
  const GoogleString long_url =
      StrCat("http://a.test/", GoogleString(8000, 'x'), ".css");
  EXPECT_TRUE(limiter.ShouldLook(long_url, 100));
  EXPECT_FALSE(limiter.ShouldLook(long_url, 101));
}

TEST(DaemonHealNotifyLimiterTest, ManyLostUrlsEvictButNeverBlock) {
  // More lost URLs than slots: every one of them is admitted when it comes
  // (it takes its slot over), and none is refused for the others' sake.
  DaemonHealNotifyLimiter limiter(1);
  int admitted = 0;
  const int kUrls = 4 * static_cast<int>(DaemonHealNotifyLimiter::kSlots);
  for (int i = 0; i < kUrls; ++i) {
    if (limiter.AdmitAsk(StrCat("http://a.test/", IntegerToString(i), ".css"),
                         100)) {
      ++admitted;
    }
  }
  EXPECT_EQ(kUrls, admitted);
}

TEST(DaemonHealNotifyLimiterTest, AClockThatStepsBackAdmits) {
  DaemonHealNotifyLimiter limiter(1);
  EXPECT_TRUE(limiter.AdmitAsk("http://a.test/x.css", 5000));
  // The clock was set back by an hour: the URL must not be silenced for it.
  EXPECT_TRUE(limiter.AdmitAsk("http://a.test/x.css", 1400));
  EXPECT_FALSE(limiter.AdmitAsk("http://a.test/x.css", 1405));
}

TEST(DaemonHealNotifyLimiterTest, ConcurrentCallersGetExactlyOneAdmission) {
  DaemonHealNotifyLimiter limiter(1);
  std::atomic<int> admitted{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&limiter, &admitted] {
      for (int i = 0; i < 200; ++i) {
        if (limiter.AdmitAsk("http://a.test/x.css", 100)) {
          admitted.fetch_add(1);
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT_EQ(1, admitted.load());
}

TEST(DaemonHealNotifyLimiterTest, DifferentKeysPlaceUrlsDifferently) {
  // Where a URL sits in the tables depends on the limiter's key.  Fill two
  // limiters with different keys beyond what they hold: which URLs each one
  // has dropped by then differs.  (That the placement cannot be worked out
  // without the key is the keyed hash's property, not something a count
  // can show; see the two cases below.)
  DaemonHealNotifyLimiter one(1);
  DaemonHealNotifyLimiter two(2);
  std::vector<GoogleString> urls;
  for (int i = 0; i < 3000; ++i) {
    urls.push_back(StrCat("http://a.test/", IntegerToString(i), ".css"));
    one.AdmitAsk(urls.back(), 100);
    two.AdmitAsk(urls.back(), 100);
  }
  int differences = 0;
  for (const GoogleString& url : urls) {
    if (one.AdmitAsk(url, 101) != two.AdmitAsk(url, 101)) {
      ++differences;
    }
  }
  EXPECT_GT(differences, 0);
}

TEST(DaemonHealNotifyLimiterTest, TheKeyedHashMatchesItsPublishedVectors) {
  // SipHash-2-4, 64-bit result: the reference test vectors.  Key bytes
  // 00..0f, input the bytes 00, 01, 02, ... of each length from 0 to 63.
  static const uint64_t kVectors[64] = {
      0x726fdb47dd0e0e31ULL, 0x74f839c593dc67fdULL, 0x0d6c8009d9a94f5aULL,
      0x85676696d7fb7e2dULL, 0xcf2794e0277187b7ULL, 0x18765564cd99a68dULL,
      0xcbc9466e58fee3ceULL, 0xab0200f58b01d137ULL, 0x93f5f5799a932462ULL,
      0x9e0082df0ba9e4b0ULL, 0x7a5dbbc594ddb9f3ULL, 0xf4b32f46226bada7ULL,
      0x751e8fbc860ee5fbULL, 0x14ea5627c0843d90ULL, 0xf723ca908e7af2eeULL,
      0xa129ca6149be45e5ULL, 0x3f2acc7f57c29bdbULL, 0x699ae9f52cbe4794ULL,
      0x4bc1b3f0968dd39cULL, 0xbb6dc91da77961bdULL, 0xbed65cf21aa2ee98ULL,
      0xd0f2cbb02e3b67c7ULL, 0x93536795e3a33e88ULL, 0xa80c038ccd5ccec8ULL,
      0xb8ad50c6f649af94ULL, 0xbce192de8a85b8eaULL, 0x17d835b85bbb15f3ULL,
      0x2f2e6163076bcfadULL, 0xde4daaaca71dc9a5ULL, 0xa6a2506687956571ULL,
      0xad87a3535c49ef28ULL, 0x32d892fad841c342ULL, 0x7127512f72f27cceULL,
      0xa7f32346f95978e3ULL, 0x12e0b01abb051238ULL, 0x15e034d40fa197aeULL,
      0x314dffbe0815a3b4ULL, 0x027990f029623981ULL, 0xcadcd4e59ef40c4dULL,
      0x9abfd8766a33735cULL, 0x0e3ea96b5304a7d0ULL, 0xad0c42d6fc585992ULL,
      0x187306c89bc215a9ULL, 0xd4a60abcf3792b95ULL, 0xf935451de4f21df2ULL,
      0xa9538f0419755787ULL, 0xdb9acddff56ca510ULL, 0xd06c98cd5c0975ebULL,
      0xe612a3cb9ecba951ULL, 0xc766e62cfcadaf96ULL, 0xee64435a9752fe72ULL,
      0xa192d576b245165aULL, 0x0a8787bf8ecb74b2ULL, 0x81b3e73d20b49b6fULL,
      0x7fa8220ba3b2eceaULL, 0x245731c13ca42499ULL, 0xb78dbfaf3a8d83bdULL,
      0xea1ad565322a1a0bULL, 0x60e61c23a3795013ULL, 0x6606d7e446282b93ULL,
      0x6ca4ecb15c5f91e1ULL, 0x9f626da15c9625f3ULL, 0xe51b38608ef25f57ULL,
      0x958a324ceb064572ULL};
  const uint64_t kKey0 = 0x0706050403020100ULL;
  const uint64_t kKey1 = 0x0f0e0d0c0b0a0908ULL;
  char input[64];
  for (int i = 0; i < 64; ++i) {
    input[i] = static_cast<char>(i);
  }
  for (size_t length = 0; length < 64; ++length) {
    SipHash24 whole(kKey0, kKey1);
    whole.Update(input, length);
    EXPECT_EQ(kVectors[length], whole.Finish()) << "length " << length;
    // The same bytes in two pieces, split at every place.
    for (size_t split = 0; split <= length; split += 3) {
      SipHash24 pieces(kKey0, kKey1);
      pieces.Update(input, split);
      pieces.Update(input + split, length - split);
      EXPECT_EQ(kVectors[length], pieces.Finish())
          << "length " << length << " split at " << split;
    }
  }
}

// A plain hash with a seed mixed in, as a limiter might naively use: 64-bit
// FNV-1a started from (offset basis XOR seed).  Kept here only to show what
// the keyed hash is for.
uint64_t SeededFnv1aForComparison(uint64_t seed, StringPiece text) {
  uint64_t hash = 14695981039346656037ULL ^ seed;
  for (char i : text) {
    hash ^= static_cast<unsigned char>(i);
    hash *= 1099511628211ULL;
  }
  return hash;
}

// Builds two different 12-letter path segments that a seeded FNV-1a maps to
// the same value whenever its running state has the low byte `low_byte` on
// entry -- whatever the other 56 bits are.  Each step of FNV-1a changes the
// state by (a small number decided by the low byte) times a power of the
// multiplier; kSteps is a short solution of "those differences sum to zero
// modulo 2^64", and the search below finds letters that realise it.
bool BuildSeedIndependentCollision(unsigned char low_byte, size_t step,
                                   unsigned char low_a, unsigned char low_b,
                                   GoogleString* a, GoogleString* b) {
  static const int kSteps[12] = {-1,  -8, 2,   4,   10, 6,
                                 -14, -2, -18, -13, 15, -17};
  static const char kLetters[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  if (step == 0) {
    low_a = low_byte;
    low_b = low_byte;
  }
  if (step == 12) {
    return true;
  }
  for (const char* x = kLetters; *x != '\0'; ++x) {
    const int change_a = static_cast<int>(low_a ^ *x) - static_cast<int>(low_a);
    for (const char* y = kLetters; *y != '\0'; ++y) {
      const int change_b =
          static_cast<int>(low_b ^ *y) - static_cast<int>(low_b);
      if (change_a - change_b != kSteps[step]) {
        continue;
      }
      a->push_back(*x);
      b->push_back(*y);
      // The multiplier's low byte is 0xb3.
      if (BuildSeedIndependentCollision(
              low_byte, step + 1,
              static_cast<unsigned char>((low_a ^ *x) * 0xb3),
              static_cast<unsigned char>((low_b ^ *y) * 0xb3), a, b)) {
        return true;
      }
      a->pop_back();
      b->pop_back();
    }
  }
  return false;
}

TEST(DaemonHealNotifyLimiterTest, UrlsBuiltToCollideWithoutTheKeyDoNot) {
  // URLs are chosen by whoever sends the request.  With a plain seeded hash,
  // pairs of URLs can be built that share a hash for EVERY seed with a given
  // low byte -- 256 pairs cover every seed -- and a visitor asking for one
  // of a pair would keep the limiter from ever looking at the other.  The
  // limiter's hash is keyed: the same pairs are two URLs to it.
  const GoogleString prefix = "http://a.test/";
  for (int seed_low = 0; seed_low < 256; ++seed_low) {
    // The low byte of the plain hash's state after the common prefix.
    const unsigned char low_byte = static_cast<unsigned char>(
        SeededFnv1aForComparison(static_cast<uint64_t>(seed_low), prefix));
    GoogleString a, b;
    ASSERT_TRUE(BuildSeedIndependentCollision(low_byte, 0, 0, 0, &a, &b))
        << seed_low;
    ASSERT_NE(a, b);
    const GoogleString url_a = StrCat(prefix, a, ".css");
    const GoogleString url_b = StrCat(prefix, b, ".css");
    // The construction is real: the plain hash collides, whatever the rest
    // of the seed.
    for (uint64_t seed_high :
         {0ULL, 0x0123456789abcdULL, 0xffffffffffffffULL}) {
      const uint64_t seed = (seed_high << 8) | static_cast<uint64_t>(seed_low);
      ASSERT_EQ(SeededFnv1aForComparison(seed, url_a),
                SeededFnv1aForComparison(seed, url_b))
          << url_a << " " << url_b;
    }
    // The limiter keeps them apart, under a key whose low byte is the one
    // the pair was built for.
    DaemonHealNotifyLimiter limiter(static_cast<uint64>(seed_low));
    EXPECT_NE(limiter.UrlKey(kSite, "http", "a.test", StrCat("/", a, ".css")),
              limiter.UrlKey(kSite, "http", "a.test", StrCat("/", b, ".css")))
        << url_a << " " << url_b;
    EXPECT_TRUE(limiter.ShouldLook(url_a, 100));
    EXPECT_TRUE(limiter.ShouldLook(url_b, 100))
        << url_b << " was taken for " << url_a;
    EXPECT_TRUE(limiter.AdmitAsk(url_a, 100));
    EXPECT_TRUE(limiter.AdmitAsk(url_b, 100))
        << url_b << " was taken for " << url_a;
  }
}

TEST(DaemonHealNotifyLimiterTest, TheUrlKeyIsTheCacheEntrysNotTheSpellings) {
  // One cache entry, however the request spelled its host: the cache key
  // lowercases the host, drops one trailing dot and drops a default port.
  // The limiter must count those spellings as one URL, or each of them buys
  // another look and another ask.
  DaemonHealNotifyLimiter limiter(1);
  const uint64 key = limiter.UrlKey(kSite, "http", "a.test", "/x.css");
  EXPECT_EQ(key, limiter.UrlKey(kSite, "http", "a.test.", "/x.css"));
  EXPECT_EQ(key, limiter.UrlKey(kSite, "http", "A.Test", "/x.css"));
  EXPECT_EQ(key, limiter.UrlKey(kSite, "http", "a.test:80", "/x.css"));
  EXPECT_EQ(key, limiter.UrlKey(kSite, "http", "A.TEST.:443", "/x.css"));
  // What IS another entry stays another URL.
  EXPECT_NE(key, limiter.UrlKey(kSite, "https", "a.test", "/x.css"));
  EXPECT_NE(key, limiter.UrlKey(kSite, "http", "a.test:8080", "/x.css"));
  EXPECT_NE(key, limiter.UrlKey(kSite, "http", "a.test", "/X.css"));
  EXPECT_NE(limiter.UrlKey(kSite, "http", "[::1]:8080", "/x.css"),
            limiter.UrlKey(kSite, "http", "[::1]", "/x.css"));
  EXPECT_EQ(limiter.UrlKey(kSite, "http", "[::1]:80", "/x.css"),
            limiter.UrlKey(kSite, "http", "[::1]", "/x.css"));
  // The text form and the pieces name the same URL.
  const GoogleString text = StrCat(kSite, "\nhttp://a.test/x.css");
  EXPECT_TRUE(limiter.ShouldLook(text, 100));
  EXPECT_FALSE(limiter.ShouldLookKey(key, 101));
  EXPECT_TRUE(limiter.AdmitAskKey(key, 100));
  EXPECT_FALSE(limiter.AdmitAsk(text, 101));
}

TEST(DaemonHealNotifyLimiterTest, TwoUrlsThatMeetDoNotEvictEachOther) {
  // Each URL has two places it can sit in.  Two hundred lost URLs at once
  // -- far more than a server is expected to have -- and all but a handful
  // are still remembered a second later, so they are not asked for again
  // inside their window.
  DaemonHealNotifyLimiter limiter(1);
  std::vector<GoogleString> urls;
  for (int i = 0; i < 200; ++i) {
    urls.push_back(StrCat("http://a.test/lost", IntegerToString(i), ".css"));
    ASSERT_TRUE(limiter.AdmitAsk(urls.back(), 100));
  }
  int asked_again = 0;
  for (const GoogleString& url : urls) {
    if (limiter.AdmitAsk(url, 101)) {
      ++asked_again;
    }
  }
  EXPECT_LE(asked_again, 8);
}

TEST_F(DaemonServeArmTest, ALookRepeatedInsideTheWindowDoesNotAskAgain) {
  // The look memo sees every stylesheet and script the server has, so a
  // lost URL's entry in it can be pushed out long before its window ends.
  // The URL is then looked at again -- and must NOT be asked for again:
  // the ask has its own table, which only lost URLs enter.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  EXPECT_TRUE(ServeWithLimiter(request, &limiter, 1100).lost_optimized_copy);
  EXPECT_EQ(1, GzipCopyReads());

  // A second later the rest of the site passes through the look memo.
  for (int i = 0; i < 20000; ++i) {
    limiter.ShouldLook(
        StrCat("http://example.com/other/", IntegerToString(i), ".css"), 1101);
  }
  EXPECT_FALSE(ServeWithLimiter(request, &limiter, 1102).lost_optimized_copy)
      << "a second ask inside the window";
  EXPECT_EQ(2, GzipCopyReads())
      << "the look memo still held the URL; this case proved nothing";

  // Both windows over (the second look was at 1102): asked for again.
  EXPECT_TRUE(ServeWithLimiter(request, &limiter, 1112).lost_optimized_copy);
  EXPECT_EQ(3, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AHostSpelledAnotherWayIsTheSameUrlToTheLimiter) {
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  DaemonServeRequest request = CssRequest("identity");
  EXPECT_TRUE(ServeWithLimiter(request, &limiter, 1100).lost_optimized_copy);
  EXPECT_EQ(1, GzipCopyReads());
  for (const char* host : {"example.com.", "EXAMPLE.com", "example.com:80"}) {
    request.hostname = host;
    EXPECT_FALSE(ServeWithLimiter(request, &limiter, 1101).lost_optimized_copy)
        << host;
  }
  EXPECT_EQ(1, GzipCopyReads()) << "another spelling bought another look";
}

TEST_F(DaemonServeArmTest, AGzipCopyOfSomethingLargerIsNotALoss) {
  // Only "compresses LESS than the original" says an optimized copy was
  // made.  A copy that says it compresses more is not that, and not asked
  // for.
  UseStylesheetWithoutAnIdentityCopy("4307", "5000");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
  EXPECT_EQ(1, GzipCopyReads());
}

TEST_F(DaemonServeArmTest, AnOriginalLengthTooLargeToRecordIsNotEvidence) {
  // The largest recordable value stands for "4 GiB or more": the length is
  // not known, so nothing can be compared with it.
  UseStylesheetWithoutAnIdentityCopy("4294967295", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeDecision decision =
      ServeWithLimiter(CssRequest("identity"), &limiter);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, decision.verdict);
  EXPECT_FALSE(decision.lost_optimized_copy);
}

TEST_F(DaemonServeArmTest, TheNotifyItselfRefusesAnAcceptNegotiatingOrigin) {
  // The detection never flags such a URL; the send checks again, so a
  // decision that reached it some other way still asks for nothing.
  UseStylesheetWithoutAnIdentityCopy("4307", "3899");
  DaemonHealNotifyLimiter limiter(1);
  const DaemonServeRequest request = CssRequest("identity");
  DaemonServeDecision decision = ServeWithLimiter(request, &limiter);
  ASSERT_TRUE(decision.lost_optimized_copy);
  decision.vary_accept_origin_declared = true;
  const int before = NotifyCount();
  EXPECT_FALSE(DaemonServeLostCopyNotify(*abi_, "/tmp/ps-worker.sock", request,
                                         decision, default_context_,
                                         default_signature_, nullptr, nullptr));
  EXPECT_EQ(before, NotifyCount());
}

TEST(DaemonHealNotifyLimiterTest, TheProcessLimiterIsOneObject) {
  EXPECT_TRUE(ProcessDaemonHealNotifyLimiter() != nullptr);
  EXPECT_EQ(ProcessDaemonHealNotifyLimiter(), ProcessDaemonHealNotifyLimiter());
}

// ---------------------------------------------------------------------------
// The site: every read is in the keyspace of the block that admitted the
// request, and a request without one reads nothing.
// ---------------------------------------------------------------------------

// Another site's id, sha256("other-site").
const char kOtherSite[] =
    "aa0942729434a062e91650377ed9ccf92bd3d92dc590bbb9b3ee5210ddcd4542";

TEST_F(DaemonServeArmTest, ARequestWithoutASiteMakesNoCallAtAll) {
  UseStylesheetFamily();
  for (const char* site :
       {"", "abc",
        "2007F4B98AF3E43F6C81272C8606EA77A35978DD7A5C0EE623F15036EDAC5831",
        "2007f4b98af3e43f6c81272c8606ea77a35978dd7a5c0ee623f15036edac583",
        "site:896d7b6145f1c83a9a4528fb99321bf8"}) {
    RecordingDaemonAbi recording(abi_.get());
    DaemonHealNotifyLimiter limiter(1);
    DaemonServeReader reader(&recording, cache_);
    reader.set_heal_notify_limiter(&limiter);
    DaemonServeRequest request = CssRequest("identity");
    request.site = site;
    const DaemonServeDecision decision = reader.Serve(request, 1100);
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict) << site;
    EXPECT_STREQ(daemon_serve_reason::kNoSiteId, decision.reason) << site;
    EXPECT_EQ(0, recording.calls()) << site;
    EXPECT_EQ(GoogleString(), CallLog()) << site;
  }
}

TEST_F(DaemonServeArmTest, ADeclinedRequestMovesItsOwnCounter) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  MockTimer timer(new NullMutex, 0);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), &timer);
  UseStylesheetFamily();
  DaemonServeRequest request = CssRequest("identity");
  request.site = "";
  RecordDaemonServeCounters(&rewrite_stats, Serve(request), DaemonServeSent());
  EXPECT_EQ(1, rewrite_stats.daemon_serve_declined_no_site()->Get());
  request.site = kSite;
  RecordDaemonServeCounters(&rewrite_stats, Serve(request), DaemonServeSent());
  EXPECT_EQ(1, rewrite_stats.daemon_serve_declined_no_site()->Get());
}

TEST_F(DaemonServeArmTest, EveryReadIsMadeInTheRequestsSite) {
  UseStylesheetFamily();
  RecordingDaemonAbi recording(abi_.get());
  DaemonHealNotifyLimiter limiter(1);
  DaemonServeReader reader(&recording, cache_);
  reader.set_heal_notify_limiter(&limiter);
  const DaemonServeDecision decision =
      reader.Serve(CssRequest("identity"), 1100);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, decision.verdict);
  ASSERT_FALSE(recording.sites().empty());
  for (const GoogleString& site : recording.sites()) {
    EXPECT_EQ(kSite, site);
  }
}

TEST_F(DaemonServeArmTest, AnotherSitesEntriesAreNotServed) {
  // The stand-in's entries belong to one site; a request admitted by
  // another block reads its own keyspace and finds nothing there.
  UseStylesheetFamily();
  setenv("PS_STUB_SITE", kOtherSite, 1);
  const DaemonServeDecision other = Serve(CssRequest("identity"));
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, other.verdict);
  EXPECT_STREQ(daemon_serve_reason::kNoEntry, other.reason);
  setenv("PS_STUB_SITE", kSite, 1);
  const DaemonServeDecision own = Serve(CssRequest("identity"));
  unsetenv("PS_STUB_SITE");
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, own.verdict);
}

TEST_F(DaemonServeArmTest, TheThreeNotificationsNameTheSiteAndNothingElse) {
  DaemonServeRequest request = CssRequest("identity");
  DaemonServeDecision decision;
  decision.ps_content_type = kPsContentCss;
  decision.client_mask = 0x09;
  RecordingDaemonAbi recording(abi_.get());

  decision.verdict = DaemonServeVerdict::kServeOptimized;
  decision.fallback_hit = true;
  EXPECT_TRUE(DaemonServeFallbackRenotify(
      recording, "/tmp/ps-worker.sock", request, decision, default_context_,
      default_signature_, nullptr, nullptr));
  decision = DaemonServeDecision();
  decision.ps_content_type = kPsContentCss;
  decision.verdict = DaemonServeVerdict::kFallThrough;
  decision.stale_variant_expired_by_age = true;
  EXPECT_TRUE(DaemonServeOriginRefreshedNotify(
      recording, "/tmp/ps-worker.sock", request, decision, default_context_,
      default_signature_, nullptr, nullptr));
  decision = DaemonServeDecision();
  decision.ps_content_type = kPsContentCss;
  decision.verdict = DaemonServeVerdict::kServeOriginal;
  decision.lost_optimized_copy = true;
  EXPECT_TRUE(DaemonServeLostCopyNotify(recording, "/tmp/ps-worker.sock",
                                        request, decision, default_context_,
                                        default_signature_, nullptr, nullptr));

  ASSERT_EQ(3u, recording.notifies().size());
  for (const RecordedNotify& n : recording.notifies()) {
    EXPECT_EQ(kSite, n.site);
    EXPECT_EQ(kPsNotifyFlagFromModule, n.notify_flags);
    EXPECT_EQ(0, n.agent_request);
    EXPECT_EQ(sizeof(PsNotifyParams), n.struct_size);
  }

  // Without a site, none of the three is sent.
  request.site = "";
  recording.Reset();
  decision = DaemonServeDecision();
  decision.ps_content_type = kPsContentCss;
  decision.verdict = DaemonServeVerdict::kServeOptimized;
  decision.fallback_hit = true;
  EXPECT_FALSE(DaemonServeFallbackRenotify(
      recording, "/tmp/ps-worker.sock", request, decision, default_context_,
      default_signature_, nullptr, nullptr));
  decision = DaemonServeDecision();
  decision.ps_content_type = kPsContentCss;
  decision.verdict = DaemonServeVerdict::kFallThrough;
  decision.stale_variant_expired_by_age = true;
  EXPECT_FALSE(DaemonServeOriginRefreshedNotify(
      recording, "/tmp/ps-worker.sock", request, decision, default_context_,
      default_signature_, nullptr, nullptr));
  decision = DaemonServeDecision();
  decision.ps_content_type = kPsContentCss;
  decision.verdict = DaemonServeVerdict::kServeOriginal;
  decision.lost_optimized_copy = true;
  EXPECT_FALSE(DaemonServeLostCopyNotify(recording, "/tmp/ps-worker.sock",
                                         request, decision, default_context_,
                                         default_signature_, nullptr, nullptr));
  EXPECT_TRUE(recording.notifies().empty());
}

// ---------------------------------------------------------------------------
// The sizes of optimized responses answered from the optimizer's cache.
// Decisions are built by hand: the rule reads the decision and what the port
// did with it, nothing else.
// ---------------------------------------------------------------------------

class DaemonServedSizesTest : public testing::Test {
 protected:
  DaemonServedSizesTest()
      : thread_system_(Platform::CreateThreadSystem()),
        stats_(thread_system_.get()) {
    RewriteStats::InitStats(&stats_);
    rewrite_stats_ = std::make_unique<RewriteStats>(
        false, &stats_, thread_system_.get(), nullptr);
  }

  // An optimized serve of an entry the optimizer produced from 1000 origin
  // bytes, sent uncompressed.
  static DaemonServeDecision Optimized(int ps_content_type) {
    DaemonServeDecision decision;
    decision.verdict = DaemonServeVerdict::kServeOptimized;
    decision.reason = daemon_serve_reason::kOptimizedVariant;
    decision.serve_class = kPsServeClassOptimized;
    decision.selected = true;
    decision.worker_processed = true;
    decision.origin_content_length = 1000;
    decision.ps_content_type = ps_content_type;
    return decision;
  }

  // A GET from a browser answered with a whole body of 400 bytes.
  static DaemonServeSent Sent() {
    DaemonServeSent sent;
    sent.get_request = true;
    sent.body_sent = true;
    sent.body_size = 400;
    sent.user_agent = "Mozilla/5.0 (X11; Linux x86_64)";
    return sent;
  }

  int64 Value(const char* name) { return stats_.GetVariable(name)->Get(); }

  // The sum over the six size variables, for "nothing moved".
  int64 AllSizes() {
    return Value("ipro_daemon_served_image_original_bytes") +
           Value("ipro_daemon_served_image_optimized_bytes") +
           Value("ipro_daemon_served_css_original_bytes") +
           Value("ipro_daemon_served_css_optimized_bytes") +
           Value("ipro_daemon_served_js_original_bytes") +
           Value("ipro_daemon_served_js_optimized_bytes");
  }

  void Record(const DaemonServeDecision& decision,
              const DaemonServeSent& sent) {
    RecordDaemonServeCounters(rewrite_stats_.get(), decision, sent);
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats stats_;
  std::unique_ptr<RewriteStats> rewrite_stats_;
};

TEST_F(DaemonServedSizesTest, AnImageAddsItsOriginAndItsBody) {
  Record(Optimized(kPsContentImage), Sent());
  EXPECT_EQ(1000, Value("ipro_daemon_served_image_original_bytes"));
  EXPECT_EQ(400, Value("ipro_daemon_served_image_optimized_bytes"));
  EXPECT_EQ(1400, AllSizes());
  // The serve itself is counted as before.
  EXPECT_EQ(1, Value("ipro_daemon_served"));
  EXPECT_EQ(1, Value("ipro_daemon_served_image"));
}

TEST_F(DaemonServedSizesTest, AStylesheetAddsItsOriginAndItsBody) {
  Record(Optimized(kPsContentCss), Sent());
  EXPECT_EQ(1000, Value("ipro_daemon_served_css_original_bytes"));
  EXPECT_EQ(400, Value("ipro_daemon_served_css_optimized_bytes"));
  EXPECT_EQ(1400, AllSizes());
}

TEST_F(DaemonServedSizesTest, AScriptAddsItsOriginAndItsBody) {
  Record(Optimized(kPsContentJs), Sent());
  EXPECT_EQ(1000, Value("ipro_daemon_served_js_original_bytes"));
  EXPECT_EQ(400, Value("ipro_daemon_served_js_optimized_bytes"));
  EXPECT_EQ(1400, AllSizes());
}

TEST_F(DaemonServedSizesTest, ServesAddUp) {
  for (int i = 0; i < 3; ++i) {
    Record(Optimized(kPsContentImage), Sent());
  }
  EXPECT_EQ(3000, Value("ipro_daemon_served_image_original_bytes"));
  EXPECT_EQ(1200, Value("ipro_daemon_served_image_optimized_bytes"));
}

TEST_F(DaemonServedSizesTest, TheModulesOwnSizeVariablesDoNotMove) {
  Record(Optimized(kPsContentImage), Sent());
  Record(Optimized(kPsContentCss), Sent());
  Record(Optimized(kPsContentJs), Sent());
  EXPECT_EQ(0, Value("image_served_original_bytes"));
  EXPECT_EQ(0, Value("image_served_optimized_bytes"));
  EXPECT_EQ(0, Value("css_served_original_bytes"));
  EXPECT_EQ(0, Value("css_served_optimized_bytes"));
  EXPECT_EQ(0, Value("javascript_served_original_bytes"));
  EXPECT_EQ(0, Value("javascript_served_optimized_bytes"));
}

TEST_F(DaemonServedSizesTest, ABodyLargerThanItsOriginIsCountedAsItIs) {
  DaemonServeSent sent = Sent();
  sent.body_size = 1500;
  Record(Optimized(kPsContentImage), sent);
  EXPECT_EQ(1000, Value("ipro_daemon_served_image_original_bytes"));
  EXPECT_EQ(1500, Value("ipro_daemon_served_image_optimized_bytes"));
}

TEST_F(DaemonServedSizesTest, AnOriginLengthAboveTwoGigabytesIsNotNegative) {
  DaemonServeDecision decision = Optimized(kPsContentImage);
  decision.origin_content_length = 0xF0000000u;
  Record(decision, Sent());
  EXPECT_EQ(int64{0xF0000000},
            Value("ipro_daemon_served_image_original_bytes"));
}

// --- what is not counted: the request --------------------------------------

TEST_F(DaemonServedSizesTest, AHeadIsNotCounted) {
  DaemonServeSent sent = Sent();
  sent.get_request = false;
  sent.body_sent = false;
  Record(Optimized(kPsContentImage), sent);
  EXPECT_EQ(0, AllSizes());
  // It is still an answered request.
  EXPECT_EQ(1, Value("ipro_daemon_served_image"));
}

TEST_F(DaemonServedSizesTest, ARequestThatIsNotAGetIsNotCounted) {
  DaemonServeSent sent = Sent();
  sent.get_request = false;
  Record(Optimized(kPsContentImage), sent);
  EXPECT_EQ(0, AllSizes());
}

TEST_F(DaemonServedSizesTest, ANotModifiedAnswerIsNotCounted) {
  DaemonServeDecision decision = Optimized(kPsContentImage);
  decision.not_modified = true;
  DaemonServeSent sent = Sent();
  sent.body_sent = false;
  Record(decision, sent);
  EXPECT_EQ(0, AllSizes());
  EXPECT_EQ(1, Value("ipro_daemon_served_image"));
}

TEST_F(DaemonServedSizesTest, ARangeRequestIsNotCounted) {
  DaemonServeSent sent = Sent();
  sent.range_request = true;
  Record(Optimized(kPsContentImage), sent);
  EXPECT_EQ(0, AllSizes());
}

TEST_F(DaemonServedSizesTest, TheModulesOwnFetchIsNotCounted) {
  DaemonServeSent sent = Sent();
  sent.user_agent = "Mozilla/5.0 (mod_pagespeed/2.10.0-0)";
  Record(Optimized(kPsContentCss), sent);
  EXPECT_EQ(0, AllSizes());
}

TEST_F(DaemonServedSizesTest, ADefaultSentCountsNoSizes) {
  Record(Optimized(kPsContentImage), DaemonServeSent());
  EXPECT_EQ(0, AllSizes());
  EXPECT_EQ(1, Value("ipro_daemon_served_image"));
}

// --- what is not counted: the entry ----------------------------------------

TEST_F(DaemonServedSizesTest, AStoredOriginalIsNotCounted) {
  DaemonServeDecision decision = Optimized(kPsContentImage);
  decision.verdict = DaemonServeVerdict::kServeOriginal;
  decision.serve_class = kPsServeClassOriginalCold;
  Record(decision, Sent());
  EXPECT_EQ(0, AllSizes());
  EXPECT_EQ(1, Value("ipro_daemon_served_original"));
}

// The per-type split of stored-original serves adds up to its total, a 304
// and a HEAD count as they do in the total, and an optimized serve moves
// none of it.
TEST_F(DaemonServedSizesTest, StoredOriginalServesSplitByType) {
  auto original = [](int ps_content_type) {
    DaemonServeDecision decision = Optimized(ps_content_type);
    decision.verdict = DaemonServeVerdict::kServeOriginal;
    decision.serve_class = kPsServeClassOriginalPending;
    return decision;
  };
  auto split_sum = [this]() {
    return Value("ipro_daemon_served_original_css") +
           Value("ipro_daemon_served_original_js") +
           Value("ipro_daemon_served_original_image") +
           Value("ipro_daemon_served_original_other");
  };
  Record(original(kPsContentCss), Sent());
  Record(original(kPsContentJs), Sent());
  Record(original(kPsContentImage), Sent());
  Record(original(kPsContentOther), Sent());
  // A class with no counter of its own counts as other.
  Record(original(kPsContentHtml), Sent());
  EXPECT_EQ(1, Value("ipro_daemon_served_original_css"));
  EXPECT_EQ(1, Value("ipro_daemon_served_original_js"));
  EXPECT_EQ(1, Value("ipro_daemon_served_original_image"));
  EXPECT_EQ(2, Value("ipro_daemon_served_original_other"));
  EXPECT_EQ(5, Value("ipro_daemon_served_original"));
  EXPECT_EQ(split_sum(), Value("ipro_daemon_served_original"));

  // A 304: counted in the total, so in the split too.
  DaemonServeDecision not_modified = original(kPsContentImage);
  not_modified.not_modified = true;
  DaemonServeSent no_body = Sent();
  no_body.body_sent = false;
  Record(not_modified, no_body);
  EXPECT_EQ(2, Value("ipro_daemon_served_original_image"));
  // A HEAD: likewise.
  DaemonServeSent head = Sent();
  head.get_request = false;
  head.body_sent = false;
  Record(original(kPsContentCss), head);
  EXPECT_EQ(2, Value("ipro_daemon_served_original_css"));
  EXPECT_EQ(7, Value("ipro_daemon_served_original"));
  EXPECT_EQ(split_sum(), Value("ipro_daemon_served_original"));

  // An optimized serve moves neither the total nor its split.
  Record(Optimized(kPsContentCss), Sent());
  EXPECT_EQ(7, Value("ipro_daemon_served_original"));
  EXPECT_EQ(split_sum(), Value("ipro_daemon_served_original"));
}

TEST_F(DaemonServedSizesTest, AnEntryTheOptimizerDidNotProduceIsNotCounted) {
  DaemonServeDecision decision = Optimized(kPsContentImage);
  decision.worker_processed = false;
  Record(decision, Sent());
  EXPECT_EQ(0, AllSizes());
}

TEST_F(DaemonServedSizesTest, AnEntryWithoutAnOriginLengthIsNotCounted) {
  DaemonServeDecision decision = Optimized(kPsContentImage);
  decision.origin_content_length = 0;
  Record(decision, Sent());
  EXPECT_EQ(0, AllSizes());
}

TEST_F(DaemonServedSizesTest, AnotherTypeIsNotCounted) {
  Record(Optimized(kPsContentOther), Sent());
  Record(Optimized(kPsContentHtml), Sent());
  EXPECT_EQ(0, AllSizes());
  EXPECT_EQ(1, Value("ipro_daemon_served_other"));
}

// --- like with like ----------------------------------------------------------

// A stored compressed copy is measured against the origin in that same
// compression, when the entry says what that comes to.
TEST_F(DaemonServedSizesTest,
       ACompressedCopyIsMeasuredAgainstTheCompressedOrigin) {
  DaemonServeDecision decision = Optimized(kPsContentCss);
  decision.content_encoding = "gzip";
  decision.encoded_origin_known = true;
  decision.encoded_origin_length = 300;
  DaemonServeSent sent = Sent();
  sent.body_size = 120;
  Record(decision, sent);
  EXPECT_EQ(300, Value("ipro_daemon_served_css_original_bytes"));
  EXPECT_EQ(120, Value("ipro_daemon_served_css_optimized_bytes"));
}

// Without it nothing is counted: against the uncompressed origin the
// compression would be shown as a saving of the optimization.
TEST_F(DaemonServedSizesTest, ACompressedCopyWithoutThatSizeIsNotCounted) {
  DaemonServeDecision decision = Optimized(kPsContentJs);
  decision.content_encoding = "br";
  DaemonServeSent sent = Sent();
  sent.body_size = 120;
  Record(decision, sent);
  EXPECT_EQ(0, AllSizes());
  EXPECT_EQ(1, Value("ipro_daemon_served_js"));
}

// The entry can state that size as 0, which means "not recorded" as it does
// for the origin's length.
TEST_F(DaemonServedSizesTest, ACompressedCopyWithAZeroSizeIsNotCounted) {
  DaemonServeDecision decision = Optimized(kPsContentCss);
  decision.content_encoding = "gzip";
  decision.encoded_origin_known = true;
  decision.encoded_origin_length = 0;
  DaemonServeSent sent = Sent();
  sent.body_size = 120;
  Record(decision, sent);
  EXPECT_EQ(0, AllSizes());
  EXPECT_EQ(1, Value("ipro_daemon_served_css"));
}

// A variant made for another device is an optimized response all the same.
TEST_F(DaemonServedSizesTest, AFallbackHitIsCounted) {
  DaemonServeDecision decision = Optimized(kPsContentImage);
  decision.fallback_hit = true;
  decision.device_fallback_lifetime = true;
  Record(decision, Sent());
  EXPECT_EQ(1000, Value("ipro_daemon_served_image_original_bytes"));
  EXPECT_EQ(400, Value("ipro_daemon_served_image_optimized_bytes"));
}

// A body sent uncompressed is measured against the uncompressed origin, also
// when the entry states the origin's size in an encoding.
TEST_F(DaemonServedSizesTest, AnUncompressedBodyIgnoresTheEncodedOriginSize) {
  DaemonServeDecision decision = Optimized(kPsContentCss);
  decision.encoded_origin_known = true;
  decision.encoded_origin_length = 300;
  Record(decision, Sent());
  EXPECT_EQ(1000, Value("ipro_daemon_served_css_original_bytes"));
  EXPECT_EQ(400, Value("ipro_daemon_served_css_optimized_bytes"));
}

// --- decisions the reader made ----------------------------------------------

// What a port reports for a decision, the way the three ports compute it: a
// GET, the whole body unless the answer is a 304, the decision's own body.
DaemonServeSent SentAsAPortDoes(const DaemonServeRequest& request,
                                const DaemonServeDecision& decision) {
  DaemonServeSent sent;
  sent.get_request = true;
  sent.body_sent = !decision.not_modified;
  sent.body_size = decision.body.size();
  sent.user_agent = request.user_agent;
  return sent;
}

TEST_F(DaemonServeArmTest, TheSizesOfARealServeAreItsOriginAndItsBody) {
  SimpleStats stats(thread_system_.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system_.get(), nullptr);
  setenv("PS_STUB_ORIGIN_CONTENT_LENGTH", "5000", 1);
  // A stamped source binding gives the serves a validator, without which the
  // 304 below could not happen.
  setenv("PS_STUB_ORIGIN_HASH_BYTE", "01", 1);

  // The client's own variant.
  SetAlternates("09:00:1,0c:00:0");
  const DaemonServeRequest request = Request("image/webp");
  const DaemonServeDecision exact = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, exact.verdict);
  ASSERT_TRUE(exact.worker_processed);
  ASSERT_FALSE(exact.fallback_hit);
  ASSERT_EQ(5000u, exact.origin_content_length);
  ASSERT_FALSE(exact.body.empty());
  const int64 exact_size = static_cast<int64>(exact.body.size());
  RecordDaemonServeCounters(&rewrite_stats, exact,
                            SentAsAPortDoes(request, exact));
  EXPECT_EQ(
      5000,
      stats.GetVariable("ipro_daemon_served_image_original_bytes")->Get());
  EXPECT_EQ(
      exact_size,
      stats.GetVariable("ipro_daemon_served_image_optimized_bytes")->Get());

  // The 304 for it: answered, no body, no sizes.
  DaemonServeRequest conditional = Request("image/webp");
  conditional.if_none_match = exact.etag;
  const DaemonServeDecision revalidated = Serve(conditional);
  ASSERT_TRUE(revalidated.not_modified);
  RecordDaemonServeCounters(&rewrite_stats, revalidated,
                            SentAsAPortDoes(conditional, revalidated));
  EXPECT_EQ(2, stats.GetVariable("ipro_daemon_served_image")->Get());
  EXPECT_EQ(
      5000,
      stats.GetVariable("ipro_daemon_served_image_original_bytes")->Get());

  // A variant made for another device, served for want of the client's own.
  SetAlternates("29:00:1,0c:00:0");
  const DaemonServeDecision fallback = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOptimized, fallback.verdict);
  ASSERT_TRUE(fallback.fallback_hit);
  const int64 fallback_size = static_cast<int64>(fallback.body.size());
  RecordDaemonServeCounters(&rewrite_stats, fallback,
                            SentAsAPortDoes(request, fallback));
  EXPECT_EQ(
      10000,
      stats.GetVariable("ipro_daemon_served_image_original_bytes")->Get());
  EXPECT_EQ(
      exact_size + fallback_size,
      stats.GetVariable("ipro_daemon_served_image_optimized_bytes")->Get());

  // The stored original: origin bytes, no sizes.
  SetAlternates("0c:00:0");
  const DaemonServeDecision original = Serve(request);
  ASSERT_EQ(DaemonServeVerdict::kServeOriginal, original.verdict);
  RecordDaemonServeCounters(&rewrite_stats, original,
                            SentAsAPortDoes(request, original));
  EXPECT_EQ(
      10000,
      stats.GetVariable("ipro_daemon_served_image_original_bytes")->Get());
  unsetenv("PS_STUB_ORIGIN_CONTENT_LENGTH");
}

TEST(DaemonHealNotifyLimiterTest, TheSameUrlInTwoSitesIsTwoKeys) {
  DaemonHealNotifyLimiter limiter(1);
  EXPECT_NE(limiter.UrlKey(kSite, "http", "a.test", "/x.css"),
            limiter.UrlKey(kOtherSite, "http", "a.test", "/x.css"));
  EXPECT_EQ(limiter.UrlKey(kSite, "http", "a.test", "/x.css"),
            limiter.UrlKey(kSite, "http", "A.test:80", "/x.css"));
}

// ---------------------------------------------------------------------------
// An admin purge: an entry stored at or before it is not served, an optimized
// copy and the durable original alike, and one stored a second later is.
// ---------------------------------------------------------------------------

class DaemonServePurgeFenceTest : public DaemonServeArmTest {
 protected:
  DaemonServePurgeFenceTest()
      : timer_(new NullMutex, 1100 * Timer::kSecondMs),
        fence_(MakeDeps(), nullptr) {
    // The site's purge time read once, as the first request of the site
    // has it read: none written yet.
    ReadPurgeTime();
  }

  // The purge time beside the volume comes from epochs_.
  DaemonFilePurgeFence::Deps MakeDeps() {
    DaemonFilePurgeFence::Deps deps;
    deps.abi = &epochs_;
    deps.cache_source = [this]() -> void* { return &volume_token_; };
    deps.sites = {kSite};
    deps.timer = &timer_;
    return deps;
  }

  // A request for the site, and the read it makes due an interval later.
  void ReadPurgeTime() {
    fence_.Covers(kSite, "http", "warm.test", "/", 0);
    fence_.Refresh();
    timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  }

  // A purge of everything, as another server process wrote it beside the
  // volume, read in by this one.
  void SetPurgeTime(uint64 purge_s) {
    epochs_.CacheWriteSitePurgeEpoch(nullptr, kSite, purge_s);
    ReadPurgeTime();
  }

  DaemonServeDecision ServeFenced(const DaemonServeRequest& request,
                                  DaemonPurgeCheck* fence) {
    DaemonServeReader reader(abi_.get(), cache_);
    reader.set_purge_fence(fence);
    return reader.Serve(request, 1100 /* now_seconds */);
  }

  void ExpectPurged(const DaemonServeDecision& decision) {
    EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
    EXPECT_STREQ(daemon_serve_reason::kPurged, decision.reason);
    EXPECT_EQ(kPsServeClassOriginalPending, decision.serve_class);
    EXPECT_FALSE(decision.selected);
    EXPECT_TRUE(decision.body.empty());
    EXPECT_FALSE(decision.stale_variant_expired_by_age);
  }

  MockTimer timer_;
  FakeDaemonVolume epochs_;
  int volume_token_ = 0;
  DaemonFilePurgeFence fence_;
};

TEST_F(DaemonServePurgeFenceTest,
       AVariantStoredAtOrBeforeAUrlPurgeFallsThrough) {
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  // Half a second after the stamp of the stored entries (1000 s), spelled as
  // an operator may type it: the key is normalised as the entry's is.
  fence_.NoteUrlPurge("http://EXAMPLE.com:80/a/photo.png",
                      1000 * Timer::kSecondMs + 500);
  ExpectPurged(ServeFenced(Request("image/webp,*/*"), &fence_));

  // Stored a second later: served.
  setenv("PS_STUB_INSERTED_AT", "1001", 1);
  const DaemonServeDecision later =
      ServeFenced(Request("image/webp,*/*"), &fence_);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, later.verdict);
  EXPECT_FALSE(later.body.empty());
}

TEST_F(DaemonServePurgeFenceTest,
       AnOriginalStoredAtOrBeforeAUrlPurgeFallsThrough) {
  SetAlternates("0c:00:0");
  fence_.NoteUrlPurge("http://example.com/a/photo.png",
                      1000 * Timer::kSecondMs);
  ExpectPurged(ServeFenced(Request("image/webp"), &fence_));

  setenv("PS_STUB_INSERTED_AT", "1001", 1);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal,
            ServeFenced(Request("image/webp"), &fence_).verdict);
}

TEST_F(DaemonServePurgeFenceTest,
       AVariantWithNoOriginalAndAnOldStampFallsThrough) {
  // The optimizer wrote a copy after the purge removed the URL; the copy
  // carries the stamp of the original it was built from.
  SetAlternates("09:00:1,0a:00:1");
  fence_.NoteUrlPurge("http://example.com/a/photo.png",
                      1000 * Timer::kSecondMs);
  const DaemonServeDecision decision =
      ServeFenced(Request("image/webp,*/*"), &fence_);
  EXPECT_EQ(DaemonServeVerdict::kFallThrough, decision.verdict);
  EXPECT_EQ(kPsServeClassOriginalCold, decision.serve_class);
  EXPECT_TRUE(decision.body.empty());
}

TEST_F(DaemonServePurgeFenceTest, APurgeOfEverythingCoversBothAndOnlyTheOlder) {
  fence_.NoteGlobalPurge(1000 * Timer::kSecondMs + 500);
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  ExpectPurged(ServeFenced(Request("image/webp,*/*"), &fence_));
  SetAlternates("0c:00:0");
  ExpectPurged(ServeFenced(Request("image/webp"), &fence_));
  setenv("PS_STUB_INSERTED_AT", "1001", 1);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal,
            ServeFenced(Request("image/webp"), &fence_).verdict);
}

TEST_F(DaemonServePurgeFenceTest, APurgeOfAnotherUrlOrHostCoversNothing) {
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  fence_.NoteUrlPurge("http://example.com/a/other.png",
                      1000 * Timer::kSecondMs);
  fence_.NoteUrlPurge("http://example.com:8080/a/photo.png",
                      1000 * Timer::kSecondMs);
  fence_.NoteUrlPurge("https://example.com/a/photo.png",
                      1000 * Timer::kSecondMs);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized,
            ServeFenced(Request("image/webp,*/*"), &fence_).verdict);
}

// The purge time beside the volume, for a variant and for an original: an
// entry stored at it or before it falls through, one stored a second later
// is served.
TEST_F(DaemonServePurgeFenceTest, ThePurgeTimeCoversAVariantAtOrBelowIt) {
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  SetPurgeTime(1000);
  setenv("PS_STUB_INSERTED_AT", "999", 1);
  ExpectPurged(ServeFenced(Request("image/webp,*/*"), &fence_));
  setenv("PS_STUB_INSERTED_AT", "1000", 1);
  ExpectPurged(ServeFenced(Request("image/webp,*/*"), &fence_));
  setenv("PS_STUB_INSERTED_AT", "1001", 1);
  const DaemonServeDecision later =
      ServeFenced(Request("image/webp,*/*"), &fence_);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized, later.verdict);
  EXPECT_FALSE(later.body.empty());
}

TEST_F(DaemonServePurgeFenceTest, ThePurgeTimeCoversAnOriginalAtOrBelowIt) {
  SetAlternates("0c:00:0");
  SetPurgeTime(1000);
  setenv("PS_STUB_INSERTED_AT", "999", 1);
  ExpectPurged(ServeFenced(Request("image/webp"), &fence_));
  setenv("PS_STUB_INSERTED_AT", "1000", 1);
  ExpectPurged(ServeFenced(Request("image/webp"), &fence_));
  setenv("PS_STUB_INSERTED_AT", "1001", 1);
  EXPECT_EQ(DaemonServeVerdict::kServeOriginal,
            ServeFenced(Request("image/webp"), &fence_).verdict);
}

// Until the site's purge time has been read once, nothing of it is served.
TEST_F(DaemonServePurgeFenceTest, AnUnreadPurgeTimeServesNothing) {
  DaemonFilePurgeFence unread(MakeDeps(), nullptr);
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  ExpectPurged(ServeFenced(Request("image/webp,*/*"), &unread));
  unread.Refresh();
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized,
            ServeFenced(Request("image/webp,*/*"), &unread).verdict);
}

// A fall-through for a purge is counted as such.
TEST_F(DaemonServePurgeFenceTest, APurgedFallThroughIsCounted) {
  std::unique_ptr<ThreadSystem> thread_system(Platform::CreateThreadSystem());
  SimpleStats stats(thread_system.get());
  RewriteStats::InitStats(&stats);
  RewriteStats rewrite_stats(false, &stats, thread_system.get(), nullptr);
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  const DaemonServeDecision served =
      ServeFenced(Request("image/webp,*/*"), &fence_);
  RecordDaemonServeCounters(&rewrite_stats, served, DaemonServeSent());
  EXPECT_EQ(0, stats.GetVariable("ipro_daemon_fallthrough_purged")->Get());
  fence_.NoteGlobalPurge(1000 * Timer::kSecondMs);
  const DaemonServeDecision purged =
      ServeFenced(Request("image/webp,*/*"), &fence_);
  ExpectPurged(purged);
  RecordDaemonServeCounters(&rewrite_stats, purged, DaemonServeSent());
  EXPECT_EQ(1, stats.GetVariable("ipro_daemon_fallthrough_purged")->Get());
}

TEST_F(DaemonServePurgeFenceTest, NoFenceServesAsBefore) {
  SetAlternates("09:00:1,0a:00:1,0c:00:0");
  fence_.NoteUrlPurge("http://example.com/a/photo.png",
                      1000 * Timer::kSecondMs);
  EXPECT_EQ(DaemonServeVerdict::kServeOptimized,
            ServeFenced(Request("image/webp,*/*"), nullptr).verdict);
}

// What a fence costs a serve: the same library calls as a serve without one,
// and one question to the fence.
class CountingPurgeCheck : public DaemonPurgeCheck {
 public:
  bool Covers(StringPiece, StringPiece, StringPiece, StringPiece,
              uint32) override {
    ++calls;
    return false;
  }
  int calls = 0;
};

TEST_F(DaemonServePurgeFenceTest, AFenceAddsNoLibraryCallAndOneQuestion) {
  for (const char* alternates : {"09:00:1,0a:00:1,0c:00:0", "0c:00:0"}) {
    SetAlternates(alternates);
    RecordingDaemonAbi without(abi_.get());
    DaemonServeReader plain(&without, cache_);
    const DaemonServeDecision a = plain.Serve(Request("image/webp,*/*"), 1100);

    RecordingDaemonAbi with(abi_.get());
    CountingPurgeCheck check;
    DaemonServeReader fenced(&with, cache_);
    fenced.set_purge_fence(&check);
    const DaemonServeDecision b = fenced.Serve(Request("image/webp,*/*"), 1100);

    EXPECT_EQ(a.verdict, b.verdict) << alternates;
    EXPECT_EQ(without.calls(), with.calls()) << alternates;
    EXPECT_EQ(1, check.calls) << alternates;
  }
}

// Reported, not asserted: the time one million fence questions take with a
// URL purge, a global purge and the purge-set lookup in place.
TEST_F(DaemonServePurgeFenceTest, TimeOfAMillionQuestions) {
  fence_.NoteUrlPurge("http://example.com/a/other.png",
                      1000 * Timer::kSecondMs);
  fence_.NoteGlobalPurge(900 * Timer::kSecondMs);
  constexpr int kQuestions = 1000 * 1000;
  int covered = 0;
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kQuestions; ++i) {
    covered +=
        fence_.Covers(kSite, "http", "example.com", "/a/photo.png", 1000) ? 1
                                                                          : 0;
  }
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_EQ(0, covered);
  const double ns = std::chrono::duration<double, std::nano>(elapsed).count();
  printf("PURGE_FENCE_TIMING: %d Covers calls in %.1f ms, %.0f ns each\n",
         kQuestions, ns / 1e6, ns / kQuestions);
}

}  // namespace net_instaweb

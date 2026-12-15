// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The Web Bot Auth conformance suite: signed and unsigned requests, each
// with the verdict every port must give for it
// (test/pagespeed/kernel/webbotauth/testdata/wba_conformance.json).
//
// A port's adapter test loads the suite, builds its own native request from
// each vector (method, authority, wire path and the header lines in wire
// order), classifies it through the service of a WbaConformanceHarness and
// checks the outcome with ExpectWbaConformance(). The same vectors then give
// the same verdict on every port.

#ifndef TEST_PAGESPEED_SYSTEM_WEBBOTAUTH_CONFORMANCE_H_
#define TEST_PAGESPEED_SYSTEM_WEBBOTAUTH_CONFORMANCE_H_

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/system/webbotauth_service.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

struct WbaConformanceVector {
  GoogleString name;
  GoogleString method;
  // The authority the request named, as received (WbaRequest::authority).
  GoogleString authority;
  // Where the request carried it, for a port's adapter test to build its
  // native request: "host" (the Host header line among `headers`),
  // "h2-authority" (an HTTP/2 ":authority" a server turns into a Host line,
  // not among `headers`), "h3-authority" (an HTTP/3 ":authority" a server
  // keeps apart from the header lines, not among `headers`) or
  // "absolute-form" (the request target; `headers` may name another Host).
  GoogleString authority_source = "host";
  GoogleString wire_path;
  // Every header line, in wire order: (name, value).
  std::vector<std::pair<GoogleString, GoogleString>> headers;
  // The expected verdict token, the expected label (the verdict token, or
  // "<name>, ed25519-verified"), and whether the material is another
  // scheme's signature.
  GoogleString verdict;
  GoogleString label;
  bool other_signature = false;
  // The expected reason (WbaOutcome::reason): which check decided, so a
  // failing vector fails for the cause it was written for.
  GoogleString reason;
};

struct WbaConformanceSuite {
  // The clock the vectors were signed for.
  int64_t now_unix_sec = 0;
  // The local key file and the verified-bot names the service is configured
  // with.
  GoogleString jwks;
  GoogleString verified_bots;
  std::vector<WbaConformanceVector> vectors;
};

// Loads the suite from the test's runfiles. On failure returns false and
// says why in *error.
bool LoadWbaConformanceSuite(WbaConformanceSuite* suite, GoogleString* error);

// A WebBotAuthService configured the way the suite expects: its key file in
// memory, its verified-bot names, and the clock the vectors were signed for.
class WbaConformanceHarness {
 public:
  explicit WbaConformanceHarness(const WbaConformanceSuite& suite);
  ~WbaConformanceHarness();

  const WebBotAuthService& service() const { return *service_; }

 private:
  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  MemFileSystem file_system_;
  NullMessageHandler handler_;
  std::unique_ptr<WebBotAuthService> service_;
};

// Checks one outcome against its vector.
void ExpectWbaConformance(const WbaConformanceVector& vector,
                          const webbotauth::WbaOutcome& outcome);

}  // namespace net_instaweb

#endif  // TEST_PAGESPEED_SYSTEM_WEBBOTAUTH_CONFORMANCE_H_

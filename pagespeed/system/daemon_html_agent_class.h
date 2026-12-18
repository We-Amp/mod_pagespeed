// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The agent class of a request, for the HTML cache serve scope.
//
//   1  a signed agent: the Web Bot Auth verifier (nginx only) found a valid
//      signature (signed-agent or verified-bot);
//   2  reserved (published address ranges); never produced;
//   3  the User-Agent carries a product token of the known-agent table
//      (pagespeed/kernel/http/known_agent_table.h), or, with
//      WebBotAuthAcceptUnknownSigners on, the request carries complete
//      signature material from a signer no configured key source knows.
//      Both are claims: class 3 never stands for a proven identity;
//   0  anything else (unknown).
//
// A port computes the class once per client request and keeps it where an
// internal redirect does not clear it (DaemonHtmlAgentClassSlot): in its
// first request hook when the HTML cache engine reads it, otherwise when the
// response turns out to be an HTML page.  When the verifier is on but has no
// verdict for the request at that point, or its verdict is a failed
// signature, the class is the User-Agent's own, and that is counted.
//
// The counters count HTML page responses (a 200 of an HTML type), once per
// client request, on every server where AgentClassCounters is on (the
// default), whatever DaemonHtmlCache says.  The server context holds the set
// (SystemServerContext::agent_class_counters()); each port counts in one
// helper, where it already handles an HTML response.
//
// The class is a claim the client makes, except for 1, and it only widens
// or narrows which requests the serve scope considers; it is not a security
// boundary and selects no action.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_AGENT_CLASS_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_AGENT_CLASS_H_

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_latency.h"

namespace net_instaweb {

class KnownAgentMatcher;
class Statistics;
class Variable;

constexpr int kDaemonHtmlAgentClassUnknown = 0;
constexpr int kDaemonHtmlAgentClassSigned = 1;
constexpr int kDaemonHtmlAgentClassPublishedRange = 2;  // never produced
constexpr int kDaemonHtmlAgentClassToken = 3;

// The counters (registered by RewriteStats::InitStats with the engine's).
// c1, c3 and c4 partition the counted HTML page responses; c1_not_ready and
// signature_failed are parts of c3 and c4.
extern const char kDaemonHtmlAgentClassC1[];
extern const char kDaemonHtmlAgentClassC3[];
extern const char kDaemonHtmlAgentClassC4[];
extern const char kDaemonHtmlAgentClassC1NotReady[];
extern const char kDaemonHtmlAgentClassSignatureFailed[];

// What the signature verifier says about the request when the class is
// computed.
enum class DaemonHtmlAgentSignature {
  kNone,      // verifier off, or no web-bot-auth signature on the request
  kNotReady,  // verifier on, no verdict yet for this request
  kVerified,  // signed-agent or verified-bot
  kFailed,    // signature material present but not valid
  // Complete signature material from a signer no configured key source
  // knows, accepted by WebBotAuthAcceptUnknownSigners. Nothing was verified:
  // the class is the claim-based 3, never 1.
  kUnverified,
};

struct DaemonHtmlAgentClass {
  int agent_class = kDaemonHtmlAgentClassUnknown;
  bool c1_not_ready = false;
  bool signature_failed = false;
};

// Pure.  `matcher` null means the compiled-in table.
DaemonHtmlAgentClass ClassifyDaemonHtmlAgent(
    StringPiece user_agent, DaemonHtmlAgentSignature signature,
    const KnownAgentMatcher* matcher = nullptr);

// The counters, resolved once (the server context holds one set,
// SystemServerContext::agent_class_counters()), so counting a page is one or
// two plain increments with no name lookup.  Null statistics, or a name that is not
// registered, leaves that counter null and uncounted.
struct DaemonHtmlAgentClassCounters {
  explicit DaemonHtmlAgentClassCounters(Statistics* statistics);
  Variable* c1 = nullptr;
  Variable* c3 = nullptr;
  Variable* c4 = nullptr;
  Variable* c1_not_ready = nullptr;
  Variable* signature_failed = nullptr;
};

// Adds one request to the counters.  `counters` may be null.
void CountDaemonHtmlAgentClass(const DaemonHtmlAgentClass& result,
                               const DaemonHtmlAgentClassCounters* counters);

// The once-per-request record a port keeps with the client request.
class DaemonHtmlAgentClassSlot {
 public:
  bool resolved() const { return resolved_; }
  // Whether the request has been counted.
  bool counted() const { return counted_; }
  // The class; 0 until resolved.
  int agent_class() const { return result_.agent_class; }

  // On the first call, classifies and keeps the result; every later call
  // returns the kept class and classifies nothing.  Counts nothing.
  int Resolve(StringPiece user_agent, DaemonHtmlAgentSignature signature);

  // Counts the kept result once, for the request's HTML page response: the
  // first call on a resolved slot with non-null `counters` counts, and every
  // later call counts nothing.  An unresolved slot counts nothing.
  void CountOnce(const DaemonHtmlAgentClassCounters* counters);

  // The HTML cache latency histograms (daemon_html_latency.h).  The port's
  // first request hook stamps the start; the first stamp is kept, so an
  // internal redirect's second pass keeps the client request's.
  void StampLatencyStart(int64 start_us) {
    if (latency_start_us_ == 0) latency_start_us_ = start_us;
  }
  int64 latency_start_us() const { return latency_start_us_; }
  // What the HTML cache did with the request; kUncached until the port
  // stores the outcome of its lookup.
  void set_latency_outcome(DaemonHtmlLatencyOutcome outcome) {
    latency_outcome_ = outcome;
  }
  DaemonHtmlLatencyOutcome latency_outcome() const { return latency_outcome_; }

  // Records the response's interval, start to `end_us`, once: only for a
  // request CountOnce counted, so the histograms hold exactly the counted
  // population.  Every later call records nothing, also after a first call
  // that dropped its sample (no start, a clock that went backwards).
  // Returns whether it recorded.
  bool RecordLatencyOnce(const DaemonHtmlLatencyHistograms* histograms,
                         int64 end_us);

 private:
  bool resolved_ = false;
  bool counted_ = false;
  bool latency_recorded_ = false;
  DaemonHtmlLatencyOutcome latency_outcome_ =
      DaemonHtmlLatencyOutcome::kUncached;
  int64 latency_start_us_ = 0;
  DaemonHtmlAgentClass result_;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_AGENT_CLASS_H_

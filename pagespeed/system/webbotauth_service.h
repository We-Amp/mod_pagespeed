// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Web Bot Auth (RFC 9421) for a server, independent of the server type: the
// part of signature checking that needs a server (key sources, the verified
// bot names, a clock, the caches, statistics and the opt-in counter) on top
// of the request-free verifier in pagespeed/kernel/webbotauth.
//
// A port hands the service a view of the client request (WbaRequest) and
// gets a WbaOutcome back. Classify() is synchronous and cache-only: it never
// fetches, so it is safe on any request thread. Record() is the one writer
// of the opt-in counter and of the Web Bot Auth statistics; a port calls it
// once per client request. The verdict is observe-only: it never grants or
// refuses anything.
//
// Only kSignedAgent and kVerifiedBot are proven identities
// (SignatureVerified()). With WebBotAuthAcceptUnknownSigners on, a signer no
// configured key source knows is kUnknownSigner, labelled "unverified", and
// served like an agent whose User-Agent names it (agent class 3); anyone can
// attach signature headers, so nothing that needs a proven identity may
// accept it.
//
// A server context builds one service at child init, and only when its
// factory SupportsWebBotAuth() and WebBotAuth is on.

#ifndef PAGESPEED_SYSTEM_WEBBOTAUTH_SERVICE_H_
#define PAGESPEED_SYSTEM_WEBBOTAUTH_SERVICE_H_

#include <cstdint>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "pagespeed/kernel/webbotauth/file_key_directory_cache.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/static_key_directory.h"
#include "pagespeed/system/daemon_html_agent_class.h"

namespace net_instaweb {

class CacheInterface;
class FileSystem;
class MessageHandler;
class ResponseHeaders;
class Statistics;
class Timer;

namespace webbotauth {

struct WebBotAuthCounterStats;

// The request's header lines, as the port holds them. One implementation per
// port; the view is lent for one call only.
class HeaderView {
 public:
  virtual ~HeaderView() = default;
  // True when any line of header `name` (ASCII case-insensitive) has a
  // non-empty value. Looks at every line, so an empty first line cannot hide
  // a second one, and must not allocate: it runs for every request.
  virtual bool HasNonEmpty(StringPiece name) const = 0;
  // Appends the value of every line of header `name`, in wire order, as the
  // raw bytes the client sent.
  virtual void Collect(StringPiece name,
                       std::vector<StringPiece>* out) const = 0;
};

// The client request, as the port received it. Every byte is lent for the
// duration of one call.
struct WbaRequest {
  StringPiece method;
  // The authority the request named, exactly as received: the request
  // line's authority for an absolute-form target, else the Host header or
  // the HTTP/2 and HTTP/3 ":authority". The service normalises it into
  // "@authority" (webbotauth::NormalizeAuthority). Empty when the request
  // named none, and then a signed request is kUnknown ("no-authority"); one
  // that does not parse is kUnknown too ("bad-authority").
  StringPiece authority;
  // The request-target path as sent on the wire, not decoded or merged.
  // A query, if present, is dropped here.
  StringPiece wire_path;
  const HeaderView* headers = nullptr;
};

// What the service says about one request.
struct WbaOutcome {
  Verdict verdict = Verdict::kHuman;
  // The registered name, for kVerifiedBot.
  GoogleString bot_name;
  // The string the per-signer counter is keyed on (see ClassifyVerified).
  GoogleString counter_key;
  // Signature material with no web-bot-auth member: classified as kHuman
  // and counted separately.
  bool other_signature = false;
  // Complete, current signature material whose keyid names no key in any
  // configured key source, and whose Signature-Agent does not name one of
  // the configured key directories. Set whatever
  // WebBotAuthAcceptUnknownSigners says (the verdict is kUnknownSigner with
  // it on, kUnknown with it off), so these requests are always counted.
  bool unknown_signer = false;
  // For an unknown signer: the host its Signature-Agent claims
  // (webbotauth::ClaimedSignatureAgentHost), empty without one; and whether
  // the field named a host that can be counted. Never proven.
  GoogleString claimed_host;
  bool claimed_host_ok = true;
  // Time spent verifying, in microseconds; zero when nothing was verified.
  uint64_t verify_us = 0;
  // Why the verdict is what it is: "no-signature", "no-authority" and
  // "bad-authority" from the service, else the verifier's reason
  // ("verified", "key-not-found", "stale-or-future-signature", ...).
  // Diagnostic only, never a trust assertion.
  GoogleString reason = "no-signature";
};

// A key provider over an operator-local JWKS file that loads the file on
// the first key lookup, through `cache`, and keeps it for the rest of the
// request. The verifier asks for a key only after the signature material
// parsed and passed the profile and freshness checks, so material that
// fails earlier never costs a file read.
class LazyFileKeyDirectory : public KeyDirectoryProvider {
 public:
  // None of the pointers are owned; `path` must outlive this object.
  LazyFileKeyDirectory(FileKeyDirectoryCache* cache, FileSystem* file_system,
                       Timer* timer, MessageHandler* handler,
                       const GoogleString& path);

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

 private:
  FileKeyDirectoryCache* const cache_;
  FileSystem* const file_system_;
  Timer* const timer_;
  MessageHandler* const handler_;
  const GoogleString& path_;
  std::shared_ptr<StaticKeyDirectory> directory_;
};

}  // namespace webbotauth

// The WebBotAuth* settings the service reads.
struct WebBotAuthServiceConfig {
  bool telemetry = false;
  // WebBotAuthAcceptUnknownSigners.
  bool accept_unknown_signers = false;
  GoogleString verified_bots;
  GoogleString key_directory_file;
  // One or more fetched key directories (webbotauth::ParseKeyDirectoryList).
  GoogleString key_directory_url;
  GoogleString key_directory_allowlist;
  // The source name of a single fetched directory; empty names each
  // directory by its URL's host.
  GoogleString directory_host;
};

class WebBotAuthService {
 public:
  // Statistics written when WebBotAuthTelemetry is on.
  static const char kVerifiedSignedRequests[];
  static const char kOtherSignatureRequests[];
  static const char kUnknownSignerRequests[];
  // Appended to a verified bot's name in its label (see Label()).
  static const char kVerifiedBotSuffix[];

  // None of the pointers are owned. `metadata_cache` is the cache the key
  // warmer fills; null when there is none. `statistics` may be null.
  WebBotAuthService(const WebBotAuthServiceConfig& config,
                    FileSystem* file_system, Timer* timer,
                    MessageHandler* handler, CacheInterface* metadata_cache,
                    Statistics* statistics);
  WebBotAuthService(const WebBotAuthService&) = delete;
  WebBotAuthService& operator=(const WebBotAuthService&) = delete;
  ~WebBotAuthService();

  // Registers the statistics Record() writes. Only a port that supports Web
  // Bot Auth calls it.
  static void InitStats(Statistics* statistics);

  // The opt-in counter store of this process, mapped once before workers
  // start; null when none is mapped, and then Record() does not count there.
  static void SetCounterStore(webbotauth::WebBotAuthCounterStats* store);
  static webbotauth::WebBotAuthCounterStats* counter_store();

  // What MapCounterFile() does with the mapping a new one replaces.
  enum class ReplacedCounterMapping {
    // Unmapped: for a process that serves no requests itself.
    kUnmap,
    // Left mapped: for a process that may be counting a request through it.
    kLeaveMapped,
  };
  // Maps the opt-in counter file at `path` as the counter store of this
  // process, before workers start. A later configuration pass with the same
  // path keeps the mapping, with its counts; one with another path maps
  // that file instead, so the counter follows the configuration. Returns
  // false when the file cannot be mapped: no store is set then and nothing
  // is counted. An empty path changes nothing and returns true. Not
  // thread-safe: call it only while the configuration is being read.
  static bool MapCounterFile(const GoogleString& path,
                             ReplacedCounterMapping replaced);

  // The cache of operator-local key files every reader in the process
  // shares, so each file is read once per change.
  static webbotauth::FileKeyDirectoryCache* key_file_cache();

  // The names of the key sources a feature is configured with: "file" when
  // its local key file is set, then, when its fetched directories are
  // configured (URLs and allowlist), the source name of each directory on
  // the allowlist, in list order: `host` for a single directory when set,
  // else each URL's host. A list that does not parse adds no source. When
  // two directories publish one keyid with different keys, the key of the
  // first listed is used.
  static std::vector<GoogleString> ConfiguredKeySources(
      const GoogleString& file, const GoogleString& url,
      const GoogleString& allowlist, const GoogleString& host);

  // The source names of the fetched key directories, as above without the
  // local file: what Classify() reads from the metadata cache.
  static std::vector<GoogleString> FetchedKeySources(
      const GoogleString& url, const GoogleString& allowlist,
      const GoogleString& host);

  // The verdict for one request. Thread-safe, synchronous, never fetches.
  // Unsigned requests return before any allocation.
  webbotauth::WbaOutcome Classify(const webbotauth::WbaRequest& request) const;

  // Counts one client request's outcome: the opt-in counter store always,
  // the statistics when WebBotAuthTelemetry is on. Call once per client
  // request, never for an internal redirect or a subrequest.
  void Record(const webbotauth::WbaOutcome& outcome) const;

  // The verdict as one token: the verdict token, or "<name>, ed25519-verified"
  // for a verified bot.
  static GoogleString Label(const webbotauth::WbaOutcome& outcome);

  // True only for a signature verified with a key a configured source holds
  // (kSignedAgent, kVerifiedBot). The one test for anything that needs a
  // proven identity, such as WebBotAuthBotDetection.
  static bool SignatureVerified(webbotauth::Verdict verdict);

  // What a verdict means for the request's agent class
  // (daemon_html_agent_class.h): none when Web Bot Auth is off, not ready
  // when it is on and there is no verdict for the request yet, or the keys
  // of the directory its Signature-Agent names are not cached yet; verified
  // only for SignatureVerified(); unverified (class 3) for an accepted
  // unknown signer.
  static DaemonHtmlAgentSignature AgentSignature(
      bool enabled, const webbotauth::Verdict* verdict);

  const webbotauth::VerifiedBotRegistry& registry() const { return registry_; }

  // The opt-in counter's endpoint (experimental), the same path and document
  // on every port. Served for GET and HEAD when WebBotAuthPublicCounter is
  // public or private; the document reflects no request data.
  static const char kCounterPath[];
  static bool CounterEndpointOn(StringPiece mode);

  // Reads the bearer token that unlocks the exact document from
  // PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN, once per serving process, never
  // from configuration. The value is never logged.
  static void ReadCounterToken();

  // The response for the counter endpoint under `mode`, given the request's
  // Authorization value: the exact document for the right bearer token, else
  // the coarse document in public mode. Returns false to hide the endpoint
  // (private mode without the token; off), and the port then answers as for
  // any path it does not serve. `registry` names the registered signers.
  static bool CounterResponse(StringPiece mode, StringPiece authorization,
                              const webbotauth::VerifiedBotRegistry& registry,
                              int64_t now_ms, ResponseHeaders* headers,
                              GoogleString* body);

  // The admin console's breakdown of the counter by signer, as one JSON
  // object. It reads the counter whatever its publication mode says. The
  // counter counts for the whole server, which the answer states as
  // "scope":"server"; the caller gives `exact` on the whole-server console
  // only.  The exact answer gives "since", the day the counter file started
  // counting ("YYYY-MM-DD", UTC, as the counter's exact document writes it);
  // like the counter's coarse document, the coarse answer leaves it out.
  //
  // `exact` (admin access restricted) gives exact counts, each verified
  // signer's keyid, and the hosts unknown signers claim. Otherwise, as in
  // the counter's coarse document, every count is a coarse tier, a verified
  // signer is listed only under a name the operator configured (a
  // registered name or the key directory its key came from), and claimed
  // hosts, which the requester chooses, are left out. The requests of a
  // signer not named that way are counted in "other_verified", so read next
  // to the counter's public document the two can show that some unnamed
  // signer was verified (never how many, nor which).
  //
  // `service` names the signers: its registry and the fetched key
  // directories, which resolve a signer counted by keyid hash to its keyid
  // and directory, otherwise it is shown by that hash. The directory is the
  // one that lists the keyid now: a keyid that moved to another directory
  // shows its earlier counts under the new one. Null when Web Bot Auth is
  // off for the server; signers are then listed by keyid hash (exact) or
  // not at all.
  static GoogleString SignerBreakdownJson(bool exact,
                                          const WebBotAuthService* service);

 private:
  const WebBotAuthServiceConfig config_;
  FileSystem* const file_system_;
  Timer* const timer_;
  MessageHandler* const handler_;
  CacheInterface* const metadata_cache_;
  Statistics* const statistics_;
  // The source names of the fetched key directories, fixed for the life of
  // the service.
  const std::vector<GoogleString> fetched_sources_;
  // Their keys, as the metadata cache holds them; null without fetched
  // directories or without a metadata cache.
  std::unique_ptr<webbotauth::KeyDirectoryIndex> fetched_index_;
  // The hosts of the fetched key directories' URLs and their source names,
  // lower-cased: a Signature-Agent naming one of them is ours, not an
  // unknown signer.
  std::vector<GoogleString> directory_hosts_;
  webbotauth::VerifiedBotRegistry registry_;

  // Classify()'s answer for complete signature material whose keyid no key
  // source holds.
  void ClassifyKeyNotHeld(const webbotauth::HeaderView& headers,
                          webbotauth::WbaOutcome* outcome) const;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_WEBBOTAUTH_SERVICE_H_

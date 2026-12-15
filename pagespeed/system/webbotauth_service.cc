// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/webbotauth_service.h"

#include <atomic>
#include <chrono>
#include <string_view>

#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/webbotauth/authority.h"
#include "pagespeed/kernel/webbotauth/verifier.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"

namespace net_instaweb {

const char WebBotAuthService::kVerifiedSignedRequests[] =
    "web_bot_auth_verified_signed_requests";
// Signature material that is NOT web-bot-auth (parseable Signature-Input but
// no member tagged "web-bot-auth" -- e.g. a CDN or other RFC 9421 signing
// scheme). Such requests are classified as if unsigned (the verdict is
// "human", never "unknown"); this counter keeps them visible instead of
// silently ignored. Bare or unparseable signature material (e.g. draft-cavage
// `Signature` headers from fediverse or webhook signers) cannot be attributed
// to any scheme, so it fails closed to "unknown" and is counted only in the
// opt-in counter's invalid bucket.
const char WebBotAuthService::kOtherSignatureRequests[] =
    "web_bot_auth_other_signature_requests";
const char WebBotAuthService::kVerifiedBotSuffix[] = ", ed25519-verified";

namespace {

// Maximum size of a local JWKS key-directory file.
const int64_t kMaxKeyDirectoryFileBytes = int64_t{256} * 1024;

std::atomic<webbotauth::WebBotAuthCounterStats*> g_counter_store{nullptr};

// The ", "-join of every line of `name` (RFC 9110: repeated list-typed field
// lines mean their comma-join). RFC 9421 section 4.1 has an intermediary add
// its signature as a SEPARATE Signature-Input/Signature line, so parsing only
// the first line would hide a bot's tagged signature behind a CDN's line or
// split a label from its signature bytes. Allocates: signed requests only.
GoogleString JoinLines(const webbotauth::HeaderView& headers,
                       StringPiece name) {
  std::vector<StringPiece> lines;
  headers.Collect(name, &lines);
  GoogleString joined;
  for (StringPiece line : lines) {
    if (!joined.empty()) joined += ", ";
    StrAppend(&joined, line);
  }
  return joined;
}

// Adds every line of header `name` as an RFC 9421 field component named
// `canonical_name`, raw wire bytes, in wire order.
void CollectFields(const webbotauth::HeaderView& headers, StringPiece name,
                   StringPiece canonical_name,
                   std::vector<webbotauth::HeaderField>* out) {
  std::vector<StringPiece> lines;
  headers.Collect(name, &lines);
  for (StringPiece line : lines) {
    webbotauth::HeaderField field;
    field.name = canonical_name;
    field.value = line;
    out->push_back(field);
  }
}

}  // namespace

namespace webbotauth {

LazyFileKeyDirectory::LazyFileKeyDirectory(FileKeyDirectoryCache* cache,
                                           FileSystem* file_system,
                                           Timer* timer,
                                           MessageHandler* handler,
                                           const GoogleString& path)
    : cache_(cache),
      file_system_(file_system),
      timer_(timer),
      handler_(handler),
      path_(path) {}

KeyLookupResult LazyFileKeyDirectory::GetKey(StringPiece host,
                                             StringPiece keyid,
                                             int64_t now_unix_sec) {
  if (directory_ == nullptr) {
    // An empty or unreadable file gives an empty directory, so kNotFound and
    // the verdict kUnknown: the honest answer when no key is available. The
    // path comes only from operator config, never from the request.
    //
    // The recheck interval is an elapsed-time comparison, so it reads the
    // monotonic clock: a backwards wall-clock step would otherwise freeze it.
    directory_ =
        cache_->Get(file_system_, timer_->NowMonotonicMs(), path_, handler_);
  }
  return directory_->GetKey(host, keyid, now_unix_sec);
}

}  // namespace webbotauth

WebBotAuthService::WebBotAuthService(const WebBotAuthServiceConfig& config,
                                     FileSystem* file_system, Timer* timer,
                                     MessageHandler* handler,
                                     CacheInterface* metadata_cache,
                                     Statistics* statistics)
    : config_(config),
      file_system_(file_system),
      timer_(timer),
      handler_(handler),
      metadata_cache_(metadata_cache),
      statistics_(statistics) {
  // With more than one key source a name is applied only to the key or the
  // source its entry is bound to (see ClassifyVerified). The configuration is
  // fixed for the life of the service, so this is parsed once.
  webbotauth::ParseVerifiedBotMap(
      config_.verified_bots,
      ConfiguredKeySources(
          config_.key_directory_file, config_.key_directory_url,
          config_.key_directory_allowlist, config_.directory_host),
      &registry_, /*diagnostics=*/nullptr);
}

WebBotAuthService::~WebBotAuthService() = default;

void WebBotAuthService::InitStats(Statistics* statistics) {
  statistics->AddVariable(kVerifiedSignedRequests);
  statistics->AddVariable(kOtherSignatureRequests);
}

void WebBotAuthService::SetCounterStore(
    webbotauth::WebBotAuthCounterStats* store) {
  g_counter_store.store(store, std::memory_order_release);
}

webbotauth::WebBotAuthCounterStats* WebBotAuthService::counter_store() {
  return g_counter_store.load(std::memory_order_acquire);
}

webbotauth::FileKeyDirectoryCache* WebBotAuthService::key_file_cache() {
  static webbotauth::FileKeyDirectoryCache* const cache =
      new webbotauth::FileKeyDirectoryCache(kMaxKeyDirectoryFileBytes);
  return cache;
}

std::vector<GoogleString> WebBotAuthService::ConfiguredKeySources(
    const GoogleString& file, const GoogleString& url,
    const GoogleString& allowlist, const GoogleString& host) {
  std::vector<GoogleString> sources;
  if (!file.empty()) {
    sources.push_back(webbotauth::kKeySourceFile);
  }
  if (!url.empty() && !allowlist.empty() && !host.empty()) {
    sources.push_back(host);
  }
  return sources;
}

webbotauth::WbaOutcome WebBotAuthService::Classify(
    const webbotauth::WbaRequest& request) const {
  using webbotauth::Verdict;
  webbotauth::WbaOutcome outcome;
  if (request.headers == nullptr) {
    return outcome;
  }
  const webbotauth::HeaderView& headers = *request.headers;
  // No signature material at all: human. A bare Signature header without
  // Signature-Input goes on to the verifier and fails closed to unknown.
  if (!headers.HasNonEmpty("Signature-Input") &&
      !headers.HasNonEmpty("Signature")) {
    return outcome;
  }

  // No authority to bind "@authority" against. No legitimate signer signs
  // "@authority" for a request that carries none: fail closed.
  if (request.authority.empty()) {
    outcome.verdict = Verdict::kUnknown;
    outcome.reason = "no-authority";
    return outcome;
  }
  // "@authority" as RFC 9421 section 2.2.3 defines it, the same on every
  // port: lower-case host, default ports dropped, any other port kept.
  GoogleString authority;
  if (!webbotauth::NormalizeAuthority(request.authority, &authority)) {
    outcome.verdict = Verdict::kUnknown;
    outcome.reason = "bad-authority";
    return outcome;
  }

  const GoogleString sig_input_joined = JoinLines(headers, "Signature-Input");
  const GoogleString sig_joined = JoinLines(headers, "Signature");

  std::vector<StringPiece> user_agents;
  headers.Collect("User-Agent", &user_agents);

  // RFC 9421 binds "@path" to the wire request-target path without its
  // query: a signer covering "@path" signs the bytes it sent.
  StringPiece wire_path = request.wire_path;
  const StringPiece::size_type query_pos = wire_path.find('?');
  if (query_pos != StringPiece::npos) {
    wire_path = wire_path.substr(0, query_pos);
  }

  webbotauth::RequestView req;
  req.method = request.method;
  req.authority = authority;
  req.path = wire_path;
  req.signature_input = sig_input_joined;
  req.signature = sig_joined;
  req.user_agent = user_agents.empty() ? StringPiece() : user_agents.front();
  // The fields a signature may cover, every line, raw wire bytes. The Web Bot
  // Auth profile covers ("@authority" "signature-agent"). Signature-Agent
  // takes part in the signature base only: it never selects a key directory,
  // whose hosts stay operator-configured.
  CollectFields(headers, "Signature-Agent", "signature-agent", &req.fields);
  CollectFields(headers, "User-Agent", "user-agent", &req.fields);

  // The operator-local key file, read on the first key lookup only.
  webbotauth::LazyFileKeyDirectory local_provider(
      key_file_cache(), file_system_, timer_, handler_,
      config_.key_directory_file);

  // With a fetched key directory configured, keys are also read cache-only
  // from the cache the background warmer fills; this read never fetches.
  // Precedence: a keyid that names a key in the local file (by kid or
  // thumbprint), then the fetched directory, then the local file's single
  // key without a kid (see LocalFirstKeyDirectoryProvider).
  webbotauth::KeyDirectoryProvider* provider = &local_provider;
  webbotauth::CachedKeyDirectoryProvider cache_only(
      nullptr, metadata_cache_, /*realm=*/"wba", /*read_through=*/false);
  webbotauth::LocalFirstKeyDirectoryProvider layered(
      config_.key_directory_file.empty() ? nullptr : &local_provider,
      &cache_only);
  if (!config_.key_directory_url.empty() &&
      !config_.key_directory_allowlist.empty() &&
      !config_.directory_host.empty() && metadata_cache_ != nullptr) {
    // The cache key is (directory host, keyid); the warmer writes under the
    // same operator-configured host.
    req.directory_host = config_.directory_host;
    provider = &layered;
  }

  const int64_t now_unix_sec = timer_->NowMs() / Timer::kSecondMs;
  const auto verify_t0 = std::chrono::steady_clock::now();
  webbotauth::VerifyResult result =
      webbotauth::VerifyAndClassify(req, provider, registry_, now_unix_sec);
  outcome.verify_us = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - verify_t0)
          .count());
  outcome.verdict = result.verdict;
  outcome.counter_key = std::move(result.counter_key);
  outcome.bot_name = std::move(result.bot_name);
  outcome.reason = std::move(result.reason);
  // Matched on the verifier's reason, not on kHuman alone, so a future kHuman
  // path in the verifier cannot miscount (see the classifier.h note).
  outcome.other_signature = result.verdict == Verdict::kHuman &&
                            outcome.reason == "no-web-bot-auth-signature";
  return outcome;
}

void WebBotAuthService::Record(const webbotauth::WbaOutcome& outcome) const {
  using webbotauth::Verdict;
  const bool verified = outcome.verdict == Verdict::kSignedAgent ||
                        outcome.verdict == Verdict::kVerifiedBot;
  // The opt-in counter counts whenever Web Bot Auth is on, whatever
  // WebBotAuthTelemetry and the counter's publication mode say. It counts
  // every verified keyid, keyed on the classifier's counter key, so a count
  // joins a registered name only for requests that name was applied to.
  webbotauth::WebBotAuthCounterStats* store = counter_store();
  if (store != nullptr) {
    if (verified) {
      webbotauth::RecordWebBotAuthSigned(store, true);
      webbotauth::RecordWebBotAuthVerifiedSigner(
          store,
          std::string_view(outcome.counter_key.data(),
                           outcome.counter_key.size()),
          outcome.verify_us);
    } else if (outcome.verdict == Verdict::kUnknown) {
      // Signature material that failed closed: the invalid bucket.
      webbotauth::RecordWebBotAuthSigned(store, false);
    } else if (outcome.other_signature) {
      webbotauth::RecordWebBotAuthOtherSignature(store);
    }
  }

  if (config_.telemetry && statistics_ != nullptr) {
    const char* name = nullptr;
    if (verified) {
      name = kVerifiedSignedRequests;
    } else if (outcome.other_signature) {
      name = kOtherSignatureRequests;
    }
    if (name != nullptr) {
      Variable* v = statistics_->GetVariable(name);
      if (v != nullptr) {
        v->Add(1);
      }
    }
  }
}

GoogleString WebBotAuthService::Label(const webbotauth::WbaOutcome& outcome) {
  if (outcome.verdict == webbotauth::Verdict::kVerifiedBot) {
    return StrCat(outcome.bot_name, kVerifiedBotSuffix);
  }
  return webbotauth::VerdictToken(outcome.verdict);
}

DaemonHtmlAgentSignature WebBotAuthService::AgentSignature(
    bool enabled, const webbotauth::Verdict* verdict) {
  if (!enabled) return DaemonHtmlAgentSignature::kNone;
  if (verdict == nullptr) return DaemonHtmlAgentSignature::kNotReady;
  switch (*verdict) {
    case webbotauth::Verdict::kSignedAgent:
    case webbotauth::Verdict::kVerifiedBot:
      return DaemonHtmlAgentSignature::kVerified;
    case webbotauth::Verdict::kUnknown:
      return DaemonHtmlAgentSignature::kFailed;
    case webbotauth::Verdict::kHuman:
      break;
  }
  return DaemonHtmlAgentSignature::kNone;
}

}  // namespace net_instaweb

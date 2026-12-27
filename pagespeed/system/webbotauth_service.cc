// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/webbotauth_service.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/webbotauth/authority.h"
#include "pagespeed/kernel/webbotauth/key_directory_list.h"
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
// Requests with the unknown-signer outcome (see WbaOutcome::unknown_signer),
// whatever WebBotAuthAcceptUnknownSigners says.
const char WebBotAuthService::kUnknownSignerRequests[] =
    "web_bot_auth_unknown_signer";
const char WebBotAuthService::kVerifiedBotSuffix[] = ", ed25519-verified";
const char WebBotAuthService::kCounterPath[] =
    "/.well-known/webbotauth-counter";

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

// The opt-in counter's document (experimental), the same on every port.

// The SECRET bearer token gating the EXACT counter document. Read ONCE from the
// environment (PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN) at child or worker init -- NEVER via
// a config directive (pagespeed config is world-readable). Empty = no token
// configured (the exact doc is then unreachable; only the coarse/404 surfaces
// exist). NEVER logged, echoed, or exposed on any surface.
GoogleString g_wba_counter_token;

// JSON-escape operator-controlled free text (signer names, keyids): escape the
// two structural characters (" and \), ALSO escape < and > (as </>)
// so a `</script>` in an operator name can never break out of a <script> block
// if this doc is ever embedded in HTML (stored-XSS defense -- names are operator
// free text), DROP control characters entirely, and cap the input length on a
// UTF-8 codepoint boundary (a mid-multibyte cut would emit invalid JSON a
// malicious operator could weaponize as denial-of-parsing downstream). Non-ASCII
// bytes otherwise pass through unchanged (valid UTF-8 in a JSON string needs no
// escaping).
std::string CounterJsonEscape(std::string_view in, size_t max_len) {
  size_t n = in.size() > max_len ? max_len : in.size();
  if (n < in.size()) {
    while (n > 0 && (static_cast<unsigned char>(in[n]) & 0xC0) == 0x80) {
      --n;
    }
  }
  std::string out;
  out.reserve(n + 8);
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == '"') {
      out += "\\\"";
    } else if (c == '\\') {
      out += "\\\\";
    } else if (c == '<') {
      out += "\\u003c";
    } else if (c == '>') {
      out += "\\u003e";
    } else if (c < 0x20 || c == 0x7f) {
      continue;  // drop control chars (incl. CR/LF/TAB)
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

// Render a 16-byte boot identity as a canonical RFC-4122 UUID string.
std::string CounterFormatUuid(const uint8_t id[16]) {
  static const char* kHex = "0123456789abcdef";
  std::string s;
  s.reserve(36);
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
    s += kHex[(id[i] >> 4) & 0x0F];
    s += kHex[id[i] & 0x0F];
  }
  return s;
}

// 64-bit hash -> 16 lowercase hex chars (reproducible identifier for a verified
// signer whose keyid is not in the operator registry -- the engine stores only
// the unsalted FNV-1a-64 of the keyid, never the raw keyid).
std::string CounterFormatHashHex(uint64_t h) {
  static const char* kHex = "0123456789abcdef";
  std::string s;
  s.reserve(16);
  for (int shift = 60; shift >= 0; shift -= 4) {
    s += kHex[(h >> shift) & 0x0F];
  }
  return s;
}

// Days since the Unix epoch -> "YYYY-MM-DD" (UTC, Hinnant civil-from-days).
std::string CounterFormatSince(uint64_t unix_day) {
  int64_t z = static_cast<int64_t>(unix_day) + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  uint64_t doe = static_cast<uint64_t>(z - era * 146097);
  uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = static_cast<int64_t>(yoe) + era * 400;
  uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  uint64_t mp = (5 * doy + 2) / 153;
  uint64_t d = doy - (153 * mp + 2) / 5 + 1;
  uint64_t m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04lld-%02llu-%02llu",
                static_cast<long long>(y), static_cast<unsigned long long>(m),
                static_cast<unsigned long long>(d));
  return std::string(buf);
}

// Coarse count tier (~2 significant figures) for the public/unauthenticated
// doc. Fixed, monotone buckets -- the exact cumulative value is never exposed to
// an unauthenticated caller.
const char* CounterCoarseTier(uint64_t n) {
  if (n == 0) return "0";
  if (n < 100) return "1-99";
  if (n < 1000) return "100-999";
  if (n < 10000) return "1k-10k";
  if (n < 100000) return "10k-100k";
  if (n < 1000000) return "100k-1M";
  return "1M+";
}

inline uint64_t CounterLoad(uint64_t& f) {
  return std::atomic_ref<uint64_t>(f).load(std::memory_order_relaxed);
}

// Build the counter doc. `exact` selects the token-gated EXACT doc vs the public
// COARSE doc. The two docs differ deliberately, to minimise fingerprinting on
// the unauthenticated surface:
//   EXACT : {since, boot_id, raw totals, by_signer:[{kid,name?,count}] for
//            EVERY verified signer (registered + hash-only), other_verified_bots}
//   COARSE: {tiered totals, by_signer:[{name,count-tier}] for REGISTERED signers
//            ONLY, other_verified_bots tier} -- no `since` (instance-age
//            fingerprint), no boot_id, no hash-only entries, no exact distinct-
//            signer count, no raw cumulative.
// Verify latency is NEVER on either doc (first-party statistics only). The doc
// is byte-compatible with ModPageSpeed 2.0's identical schema.
std::string BuildCounterDoc(bool exact,
                            const webbotauth::VerifiedBotRegistry& registry) {
  webbotauth::WebBotAuthCounterStats* s =
      g_counter_store.load(std::memory_order_acquire);

  uint64_t verified = 0, invalid = 0, other = 0, other_bots = 0, since_day = 0;
  uint64_t unknown = 0, unknown_no_host = 0, unknown_other_hosts = 0;
  uint8_t boot[16] = {0};
  struct Sig {
    uint64_t hash;
    uint64_t count;
  };
  std::vector<Sig> sigs;
  struct ClaimedHost {
    std::string host;
    uint64_t count;
  };
  std::vector<ClaimedHost> claimed_hosts;
  if (s != nullptr) {
    verified = CounterLoad(s->verified_total);
    invalid = CounterLoad(s->invalid_total);
    other = CounterLoad(s->other_total);
    other_bots = CounterLoad(s->other_verified_bots);
    since_day = s->counting_since_unix_day;  // instance identity, set at create
    std::memcpy(boot, s->boot_id, sizeof(boot));
    for (auto& slot : s->signers) {
      uint64_t h = CounterLoad(slot.kid_hash);
      if (h != 0) sigs.push_back({h, CounterLoad(slot.count)});
    }
    unknown = CounterLoad(s->unknown_signer_total);
    unknown_no_host = CounterLoad(s->unknown_signer_no_claimed_host);
    unknown_other_hosts = CounterLoad(s->unknown_signer_other_hosts);
    // A slot whose writer has not published its host yet, or that a new
    // host is taking over, is skipped.
    for (auto& claimed : webbotauth::ReadClaimedHosts(s)) {
      claimed_hosts.push_back({std::move(claimed.first), claimed.second});
    }
  }

  std::string doc;
  doc.reserve(256);
  doc += "{";
  bool first_field = true;
  auto sep = [&]() {
    if (!first_field) doc += ",";
    first_field = false;
  };
  if (exact) {
    // `since` and `boot_id` are exact-doc only (both instance fingerprints).
    sep();
    doc += "\"since\":\"";
    doc += CounterFormatSince(since_day);
    doc += "\"";
    sep();
    doc += "\"boot_id\":\"";
    doc += CounterFormatUuid(boot);
    doc += "\"";
  }
  auto count_field = [&](const char* key, uint64_t n) {
    sep();
    doc += "\"";
    doc += key;
    doc += "\":";
    if (exact) {
      doc += std::to_string(n);
    } else {
      doc += "\"";
      doc += CounterCoarseTier(n);
      doc += "\"";
    }
  };
  count_field("verified_total", verified);
  count_field("invalid_total", invalid);
  count_field("other_total", other);
  sep();
  doc += "\"by_signer\":[";
  bool first_sig = true;
  for (const auto& sig : sigs) {
    std::string kid, name;
    registry.ForEach([&](StringPiece k, StringPiece nm) {
      if (webbotauth::HashWebBotAuthKeyid(
              std::string_view(k.data(), k.size())) == sig.hash) {
        kid.assign(k.data(), k.size());
        name.assign(nm.data(), nm.size());
      }
    });
    const bool registered = !kid.empty();
    if (!exact && !registered) {
      // COARSE doc lists REGISTERED signers only (drop hash-only entries; do not
      // reveal the exact distinct-signer count).
      continue;
    }
    if (!registered) {
      // EXACT doc: verified signer not in the operator registry -- identify by
      // the reproducible (unsalted FNV-1a-64) keyid hash.
      kid = "hash:" + CounterFormatHashHex(sig.hash);
    }
    if (!first_sig) doc += ",";
    first_sig = false;
    doc += "{";
    if (exact) {
      doc += "\"kid\":\"";
      doc += CounterJsonEscape(kid, 128);
      doc += "\"";
      if (!name.empty()) {
        doc += ",\"name\":\"";
        doc += CounterJsonEscape(name, 64);
        doc += "\"";
      }
      doc += ",\"count\":";
      doc += std::to_string(sig.count);
    } else {
      // COARSE: name -> tier only (no kid/hash, no raw count).
      doc += "\"name\":\"";
      doc += CounterJsonEscape(name, 64);
      doc += "\",\"count\":\"";
      doc += CounterCoarseTier(sig.count);
      doc += "\"";
    }
    doc += "}";
  }
  doc += "]";
  count_field("other_verified_bots", other_bots);
  // Signers no configured key source knows. Appended after the fields the
  // document has always had. The hosts are what each request's
  // Signature-Agent claims, unproven and chosen by the requester, so they
  // are in the exact document only.
  count_field("unknown_signer_total", unknown);
  if (exact) {
    count_field("unknown_signer_no_claimed_host", unknown_no_host);
    sep();
    doc += "\"unknown_signer_claimed_hosts\":[";
    bool first_host = true;
    for (const ClaimedHost& claimed : claimed_hosts) {
      if (!first_host) doc += ",";
      first_host = false;
      doc += "{\"claimed_host\":\"";
      doc += CounterJsonEscape(
          claimed.host, webbotauth::WebBotAuthCounterStats::kClaimedHostBytes);
      doc += "\",\"count\":";
      doc += std::to_string(claimed.count);
      doc += "}";
    }
    doc += "]";
    count_field("unknown_signer_other_hosts", unknown_other_hosts);
  }
  doc += "}";
  return doc;
}

std::mutex g_counter_render_mutex;
struct CounterRenderCache {
  std::string body;
  time_t rendered_at = 0;
};
// One entry per document asked for in the last second, by CounterRenderKey.
std::map<std::string, CounterRenderCache> g_counter_render_cache;

// What a document depends on besides the counter itself: its kind and the
// registered signers, which each virtual host configures for itself.
std::string CounterRenderKey(bool exact,
                             const webbotauth::VerifiedBotRegistry& registry) {
  std::string key(exact ? "exact" : "coarse");
  registry.ForEach([&key](StringPiece key_spec, StringPiece bot_name) {
    for (StringPiece text : {key_spec, bot_name}) {
      key += ' ';
      key += std::to_string(text.size());
      key += ':';
      key.append(text.data(), text.size());
    }
  });
  return key;
}

// Render the requested doc into a short-lived cache under a lock, then copy it
// out. Bounds render cost under load; the returned copy is what the caller
// emits, so the served bytes outlive this lock.
void RenderCounterDoc(bool exact,
                      const webbotauth::VerifiedBotRegistry& registry,
                      time_t now, std::string* out) {
  const std::string key = CounterRenderKey(exact, registry);
  std::lock_guard<std::mutex> lk(g_counter_render_mutex);
  // Drop what is due, so that the cache holds no more than was asked for in
  // the last second.
  std::erase_if(g_counter_render_cache, [now](const auto& entry) {
    return now - entry.second.rendered_at >= 1;
  });
  const auto [it, inserted] = g_counter_render_cache.try_emplace(key);
  if (inserted) {
    it->second.body = BuildCounterDoc(exact, registry);
    it->second.rendered_at = now;
  }
  *out = it->second.body;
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
      statistics_(statistics),
      fetched_sources_(FetchedKeySources(config.key_directory_url,
                                         config.key_directory_allowlist,
                                         config.directory_host)) {
  // The fetched directories' keys, indexed from their manifests: read here
  // once, at child init, and again as Classify() finds them due.
  // A non-blocking cache is never read; nothing is found in it, as before.
  if (!fetched_sources_.empty() && metadata_cache_ != nullptr) {
    fetched_index_ = std::make_unique<webbotauth::KeyDirectoryIndex>(
        metadata_cache_, /*realm=*/"wba", fetched_sources_);
    fetched_index_->Reread(timer_->NowMs() / Timer::kSecondMs);
  }
  // The configured directories' hosts: their source names, and, when a
  // directory host renames a single directory, its URL's host too.
  for (const std::vector<GoogleString>& names :
       {fetched_sources_,
        FetchedKeySources(config.key_directory_url,
                          config.key_directory_allowlist, "")}) {
    for (const GoogleString& name : names) {
      GoogleString host = name;
      LowerString(&host);
      directory_hosts_.push_back(std::move(host));
    }
  }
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
  statistics->AddVariable(kUnknownSignerRequests);
}

void WebBotAuthService::SetCounterStore(
    webbotauth::WebBotAuthCounterStats* store) {
  g_counter_store.store(store, std::memory_order_release);
}

webbotauth::WebBotAuthCounterStats* WebBotAuthService::counter_store() {
  return g_counter_store.load(std::memory_order_acquire);
}

bool WebBotAuthService::MapCounterFile(const GoogleString& path,
                                       ReplacedCounterMapping replaced) {
  // The path the current mapping is of. A configuration pass with the same
  // path keeps it; one with another path (a reload that changed it) maps
  // the new file. Processes of the earlier generation keep their own copy
  // of the old mapping.
  static GoogleString* const mapped_path = new GoogleString;
  webbotauth::WebBotAuthCounterStats* old = counter_store();
  if (path.empty() || (old != nullptr && path == *mapped_path)) {
    return true;
  }
  webbotauth::WebBotAuthCounterStats* store =
      webbotauth::OpenOrCreateWebBotAuthCounter(
          std::string(path.data(), path.size()));
  SetCounterStore(store);
  *mapped_path = store == nullptr ? GoogleString() : path;
  if (old != nullptr && replaced == ReplacedCounterMapping::kUnmap) {
    webbotauth::CloseWebBotAuthCounter(old);
  }
  return store != nullptr;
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
  for (GoogleString& source : FetchedKeySources(url, allowlist, host)) {
    sources.push_back(std::move(source));
  }
  return sources;
}

std::vector<GoogleString> WebBotAuthService::FetchedKeySources(
    const GoogleString& url, const GoogleString& allowlist,
    const GoogleString& host) {
  std::vector<GoogleString> sources;
  std::vector<webbotauth::KeyDirectoryEntry> directories;
  GoogleString error;
  if (url.empty() || allowlist.empty() ||
      !webbotauth::ParseKeyDirectoryList(url, host, &directories, &error)) {
    return sources;
  }
  // Only directories the warmers fetch: a URL off the allowlist names no
  // key source, as its keys are never cached here.
  const std::set<GoogleString> allowed =
      webbotauth::ParseKeyDirectoryAllowlist(allowlist);
  for (const webbotauth::KeyDirectoryEntry& directory : directories) {
    if (webbotauth::IsAllowlistedHttpsUrl(directory.url, allowed)) {
      sources.push_back(directory.source);
    }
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

  // With fetched key directories configured, keys are also looked up in the
  // index of what the background warmers cached in the blocking metadata
  // cache; the lookup never fetches and reads no cache entry (the index
  // re-reads the directories' manifests on its own schedule). The
  // directories are merged in list order (see KeyDirectoryIndex).
  // Precedence: a keyid that names a key in the local file (by kid or
  // thumbprint), then the fetched directories, then the local file's single
  // key without a kid (see LocalFirstKeyDirectoryProvider).
  webbotauth::KeyDirectoryProvider* provider = &local_provider;
  webbotauth::LocalFirstKeyDirectoryProvider layered(
      config_.key_directory_file.empty() ? nullptr : &local_provider,
      fetched_index_.get());
  if (fetched_index_ != nullptr) {
    // The source names, not this host, select the cache entries; it is
    // only passed along.
    req.directory_host = fetched_sources_.front();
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
  if (result.key_not_held) {
    ClassifyKeyNotHeld(headers, &outcome);
  }
  return outcome;
}

void WebBotAuthService::ClassifyKeyNotHeld(
    const webbotauth::HeaderView& headers,
    webbotauth::WbaOutcome* outcome) const {
  using webbotauth::Verdict;
  // No key source holds the keyid; nothing is fetched to find it. The
  // Signature-Agent host is only a claim: it never selects a key source.
  std::vector<StringPiece> agents;
  headers.Collect("Signature-Agent", &agents);
  GoogleString host;
  bool host_ok = true;
  if (!agents.empty()) {
    host_ok = webbotauth::ClaimedSignatureAgentHost(agents.front(), &host);
    if (!host_ok) host.clear();
  }
  if (host_ok && !host.empty()) {
    for (const GoogleString& directory_host : directory_hosts_) {
      if (host == directory_host) {
        // One of our own directories, whose keys are not cached (yet): the
        // warmers will have them. Neither an unknown signer nor accepted.
        if (config_.accept_unknown_signers) {
          outcome->verdict = Verdict::kKeyNotReady;
        }
        return;
      }
    }
  }
  outcome->unknown_signer = true;
  outcome->claimed_host = std::move(host);
  outcome->claimed_host_ok = host_ok;
  if (config_.accept_unknown_signers) {
    outcome->verdict = Verdict::kUnknownSigner;
    outcome->reason = "signed-unknown-signer";
  }
}

void WebBotAuthService::Record(const webbotauth::WbaOutcome& outcome) const {
  using webbotauth::Verdict;
  const bool verified = SignatureVerified(outcome.verdict);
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
    } else if (outcome.verdict != Verdict::kHuman) {
      // Signature material that did not verify: the invalid bucket. An
      // unknown signer is counted there too, accepted or not, and also on
      // its own under the host it claims.
      webbotauth::RecordWebBotAuthSigned(store, false);
      if (outcome.unknown_signer) {
        webbotauth::RecordWebBotAuthUnknownSigner(
            store,
            std::string_view(outcome.claimed_host.data(),
                             outcome.claimed_host.size()),
            outcome.claimed_host_ok);
      }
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
    } else if (outcome.unknown_signer) {
      name = kUnknownSignerRequests;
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

bool WebBotAuthService::SignatureVerified(webbotauth::Verdict verdict) {
  return verdict == webbotauth::Verdict::kSignedAgent ||
         verdict == webbotauth::Verdict::kVerifiedBot;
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
    case webbotauth::Verdict::kUnknownSigner:
      // Served like a known agent by claim (class 3), never as verified.
      return DaemonHtmlAgentSignature::kUnverified;
    case webbotauth::Verdict::kKeyNotReady:
      // A configured directory whose keys are not cached yet: as if the
      // verifier had no verdict.
      return DaemonHtmlAgentSignature::kNotReady;
    case webbotauth::Verdict::kHuman:
      break;
  }
  return DaemonHtmlAgentSignature::kNone;
}

bool WebBotAuthService::CounterEndpointOn(StringPiece mode) {
  return mode == "public" || mode == "private";
}

void WebBotAuthService::ReadCounterToken() {
  // Log PRESENCE only -- never the value.
  const char* tok = getenv("PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN");
  if (tok != nullptr && tok[0] != '\0') {
    g_wba_counter_token = tok;
  }
}

GoogleString WebBotAuthService::SignerBreakdownJson(
    bool exact, const WebBotAuthService* service) {
  webbotauth::WebBotAuthCounterStats* s =
      g_counter_store.load(std::memory_order_acquire);

  // What names a counted signer. The counter keeps only the hash of each
  // signer's counter key (the classifier's: a registry key spec, a keyid, or
  // "<source>\n<keyid>" for a key the registry names under another source).
  struct Signer {
    GoogleString name;       // registered name, if any
    GoogleString directory;  // fetched key directory the key came from
    GoogleString keyid;
  };
  std::map<uint64_t, Signer> known;
  if (service != nullptr) {
    const int64_t now_sec = service->timer_->NowMs() / Timer::kSecondMs;
    // Keyids in the fetched directories: the first-listed directory that
    // holds a keyid is the one its key is taken from.
    if (service->fetched_index_ != nullptr) {
      service->fetched_index_->ForEachKeyid(
          now_sec, [&known](StringPiece keyid, StringPiece source) {
            Signer signer;
            // Lower-cased, as a directory named by a registry entry is, so
            // one directory never shows under two spellings.
            source.CopyToString(&signer.directory);
            LowerString(&signer.directory);
            keyid.CopyToString(&signer.keyid);
            const GoogleString bare(keyid.data(), keyid.size());
            known.emplace(webbotauth::HashWebBotAuthKeyid(bare), signer);
            const GoogleString apart = StrCat(source, "\n", keyid);
            known.emplace(webbotauth::HashWebBotAuthKeyid(apart), signer);
          });
    }
    // Registered names win over a bare keyid.
    const WebBotAuthServiceConfig& config = service->config_;
    const std::vector<GoogleString> sources = ConfiguredKeySources(
        config.key_directory_file, config.key_directory_url,
        config.key_directory_allowlist, config.directory_host);
    service->registry_.ForEach([&](StringPiece spec, StringPiece name) {
      const GoogleString spec_str(spec.data(), spec.size());
      Signer& signer = known[webbotauth::HashWebBotAuthKeyid(spec_str)];
      name.CopyToString(&signer.name);
      StringPiece keyid = spec;
      StringPiece source;
      if (webbotauth::SplitKeySourceQualifier(spec, sources, &keyid, &source)) {
        signer.directory.clear();
        if (!webbotauth::SameKeySource(source, webbotauth::kKeySourceFile)) {
          source.CopyToString(&signer.directory);
          LowerString(&signer.directory);
        }
      }
      keyid.CopyToString(&signer.keyid);
    });
  }

  auto count = [exact](uint64_t n) -> GoogleString {
    if (exact) return Integer64ToString(static_cast<int64>(n));
    return StrCat("\"", CounterCoarseTier(n), "\"");
  };
  auto quoted = [](StringPiece text, size_t max_len) -> GoogleString {
    return StrCat(
        "\"",
        CounterJsonEscape(std::string_view(text.data(), text.size()), max_len),
        "\"");
  };

  if (s == nullptr) {
    return StrCat("{\"counting\":false,\"exact\":", exact ? "true" : "false",
                  ",\"scope\":\"server\"}");
  }
  uint64_t other_verified = CounterLoad(s->other_verified_bots);
  // One row per counter slot (one keyid) when exact. Coarse, one row per
  // label: a signer with several keys (rotated, or registered under one
  // name) is one row with one tier, so the page never shows how many
  // distinct keys were seen.
  struct Row {
    GoogleString label;  // escaped and cut to its final length
    GoogleString name;
    GoogleString directory;
    GoogleString key;
    uint64_t count = 0;
  };
  std::vector<Row> rows;
  for (auto& slot : s->signers) {
    const uint64_t hash = CounterLoad(slot.kid_hash);
    if (hash == 0) continue;
    const uint64_t n = CounterLoad(slot.count);
    auto it = known.find(hash);
    const Signer* signer = it == known.end() ? nullptr : &it->second;
    const bool named = signer != nullptr &&
                       (!signer->name.empty() || !signer->directory.empty());
    if (!exact && !named) {
      // The coarse breakdown names no signer the operator did not
      // configure; its requests are counted with the overflow.
      other_verified += n;
      continue;
    }
    Row row;
    if (signer != nullptr) {
      row.name = signer->name;
      row.directory = signer->directory;
    }
    row.key = signer != nullptr && !signer->keyid.empty()
                  ? signer->keyid
                  : StrCat("hash:", CounterFormatHashHex(hash));
    // The label is cut and escaped as it is shown (a name to the length of
    // the name field) before rows are merged on it, so two labels that read
    // the same on the page are one row.
    auto shown = [](const GoogleString& text, size_t max_len) {
      return GoogleString(CounterJsonEscape(text, max_len));
    };
    if (!row.name.empty()) {
      row.label = shown(row.name, 64);
    } else if (!row.directory.empty()) {
      row.label = shown(row.directory, 128);
    } else {
      row.label = shown(row.key, 128);
    }
    row.count = n;
    if (!exact) {
      auto same = std::find_if(rows.begin(), rows.end(), [&row](const Row& r) {
        return r.label == row.label;
      });
      if (same != rows.end()) {
        same->count += n;
        // A name whose keys come from more than one directory names none.
        if (same->directory != row.directory) same->directory.clear();
        continue;
      }
    }
    rows.push_back(std::move(row));
  }
  GoogleString rows_json;
  for (const Row& row : rows) {
    if (!rows_json.empty()) rows_json += ",";
    StrAppend(&rows_json, "{\"signer\":\"", row.label, "\"");
    if (!row.name.empty()) {
      StrAppend(&rows_json, ",\"name\":", quoted(row.name, 64));
    }
    if (!row.directory.empty()) {
      StrAppend(&rows_json, ",\"directory\":", quoted(row.directory, 128));
    }
    if (exact) StrAppend(&rows_json, ",\"key\":", quoted(row.key, 128));
    StrAppend(&rows_json, ",\"count\":", count(row.count), "}");
  }

  // The day the counter file started counting, as the counter's exact
  // document writes it, on the exact answer only: like that document's
  // coarse form, the coarse answer leaves out the instance's age.
  GoogleString json =
      StrCat("{\"counting\":true,\"exact\":", exact ? "true" : "false",
             ",\"scope\":\"server\"");
  if (exact) {
    StrAppend(&json, ",\"since\":\"",
              CounterFormatSince(s->counting_since_unix_day), "\"");
  }
  StrAppend(&json,
            ",\"verified_total\":", count(CounterLoad(s->verified_total)),
            ",\"signers\":[", rows_json,
            "],\"other_verified\":", count(other_verified));
  StrAppend(&json, ",\"unknown_signer_total\":",
            count(CounterLoad(s->unknown_signer_total)));
  if (exact) {
    GoogleString hosts;
    for (const auto& claimed : webbotauth::ReadClaimedHosts(s)) {
      if (!hosts.empty()) hosts += ",";
      StrAppend(&hosts, "{\"claimed_host\":",
                quoted(claimed.first,
                       webbotauth::WebBotAuthCounterStats::kClaimedHostBytes),
                ",\"count\":", count(claimed.second), "}");
    }
    StrAppend(&json, ",\"unknown_signers\":[", hosts,
              "],\"unknown_signer_other_hosts\":",
              count(CounterLoad(s->unknown_signer_other_hosts)),
              ",\"unknown_signer_no_claimed_host\":",
              count(CounterLoad(s->unknown_signer_no_claimed_host)));
  }
  json += "}";
  return json;
}

bool WebBotAuthService::CounterResponse(
    StringPiece mode, StringPiece authorization,
    const webbotauth::VerifiedBotRegistry& registry, int64_t now_ms,
    ResponseHeaders* headers, GoogleString* body) {
  const bool public_mode = (mode == "public");
  const bool private_mode = (mode == "private");
  if (!public_mode && !private_mode) {
    // off / unknown: hide (the router should not have reached us, but fail
    // safe).
    return false;
  }

  // Inline bearer-token check against the env-configured secret. The "Bearer "
  // prefix and the length are non-secret (early-exit is fine), but the token
  // bytes are compared in constant time to avoid a timing oracle on the secret.
  bool token_ok = false;
  if (!g_wba_counter_token.empty() && !authorization.empty()) {
    std::string_view av(authorization.data(), authorization.size());
    static constexpr std::string_view kBearer = "Bearer ";
    const size_t tok_len = g_wba_counter_token.size();
    if (av.size() == kBearer.size() + tok_len &&
        av.substr(0, kBearer.size()) == kBearer) {
      const char* a = av.data() + kBearer.size();
      const char* b = g_wba_counter_token.data();
      unsigned char diff = 0;
      for (size_t i = 0; i < tok_len; ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
      }
      token_ok = (diff == 0);
    }
  }

  bool exact;
  if (token_ok) {
    exact = true;  // valid token (any non-off mode) -> exact doc
  } else if (public_mode) {
    exact = false;  // public + no/invalid token -> coarse doc
  } else {
    // private + no/invalid token -> hide (the caller declines -> normal 404).
    return false;
  }

  RenderCounterDoc(exact, registry,
                   static_cast<time_t>(now_ms / Timer::kSecondMs), body);

  headers->SetStatusAndReason(HttpStatus::kOK);
  headers->set_major_version(1);
  headers->set_minor_version(1);
  headers->Add(HttpAttributes::kContentType, "application/json");
  // Never let a browser sniff this JSON as HTML (stored-XSS defense in depth).
  headers->Add("X-Content-Type-Options", "nosniff");
  if (exact) {
    headers->Add(HttpAttributes::kCacheControl, "no-store");
  } else {
    headers->Add(HttpAttributes::kCacheControl, "public, max-age=300");
  }
  // Vary: Authorization on BOTH docs. The response CONTENT depends on the token
  // (present -> exact, absent -> coarse/404), so a shared cache must key on
  // Authorization either way -- defense-in-depth against a nonconformant CDN
  // that would ignore no-store on the exact response.
  headers->Add(HttpAttributes::kVary, "Authorization");
  headers->SetDate(now_ms);
  return true;
}

}  // namespace net_instaweb

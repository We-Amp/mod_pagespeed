// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Verdict enum and the static operator-curated keyid -> bot-name map used to
// promote a cryptographically-valid signed agent to "verified bot". The map is
// intentionally empty by default and is populated by the operator; nothing is
// hardcoded as trusted.
//
// A name in the map belongs to one key. When keys can come from more than one
// key source (the local key file and a fetched directory), a keyid alone does
// not say which key is meant, so a name is applied only when the entry is
// bound to the key that verified the signature: the entry's keyid is that
// key's RFC 7638 thumbprint, or the entry names the key source the key came
// from. With a single key source every entry is bound to that source. See
// ClassifyVerified.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_CLASSIFIER_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_CLASSIFIER_H_

#include <cstddef>
#include <map>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace webbotauth {

enum class Verdict {
  // No web-bot-auth signature material: either the request carries no
  // Signature-Input/Signature headers at all, or it carries parseable
  // signature material with NO member tagged "web-bot-auth" (some other
  // signing scheme -- classified exactly as if unsigned, never invalid).
  // LOAD-BEARING INVARIANT (the nginx wiring depends on it): after the
  // wiring's no-material short-circuit, kHuman is reachable ONLY via the
  // untagged/other-tag path -- do not add other kHuman returns to
  // VerifyAndClassify without revisiting the wiring's label/counter logic.
  // (Upstreamed from the optimizer.)
  kHuman,
  kSignedAgent,  // valid Ed25519 signature; no verified-bot map entry is
                 //   bound to the key that verified it
  kVerifiedBot,  // valid signature AND a verified-bot map entry is bound to
                 //   the key that verified it
  kUnknown,      // any failure: malformed, unsupported, bad sig, fetch/SSRF
                 //   refusal, expired, etc. NEVER throws.
  // The two below are produced only by the server's service, and only with
  // WebBotAuthAcceptUnknownSigners on; with it off those requests stay
  // kUnknown. Neither is a valid signature: nothing that needs a proven
  // identity may treat them as kSignedAgent or kVerifiedBot.
  kUnknownSigner,  // well-formed, fresh signature material whose keyid names
                   //   no key in any configured key source (nothing fetched)
  kKeyNotReady,    // as kUnknownSigner, but Signature-Agent names one of the
                   //   configured key directories: its keys are not (yet)
                   //   cached
};

// Stable short token for logging / nginx variable surfacing.
const char* VerdictToken(Verdict v);

// Operator-curated verified-bot registry: keyid -> human-readable bot name,
// optionally qualified with the key source the keyid is looked up in.
// Default-empty. Injectable so the unit test can register a test keyid without
// touching global state across tests.
class VerifiedBotRegistry {
 public:
  VerifiedBotRegistry() = default;

  // Register a keyid as a verified bot (operator config), with no key source
  // named. Such an entry applies when the keyid is the thumbprint of the key
  // that verified, or when a single key source is configured.
  void Register(StringPiece keyid, StringPiece bot_name);

  // Register a keyid as a verified bot for keys from `source` only (a key
  // source name: kKeySourceFile or a directory host).
  void RegisterForSource(StringPiece keyid, StringPiece source,
                         StringPiece bot_name);

  // How many key sources the configuration has. Unless it is exactly one, an
  // unqualified entry applies by thumbprint only (see ClassifyVerified).
  // Default 1.
  void set_key_source_count(size_t n) { key_source_count_ = n; }
  size_t key_source_count() const { return key_source_count_; }

  // Returns true and sets *bot_name if an unqualified entry exists for the
  // keyid. Says nothing about whether the entry applies to a given key.
  bool Lookup(StringPiece keyid, GoogleString* bot_name) const;

  // Returns true and sets *bot_name and *entry_spec (the entry's key spec,
  // "keyid@source" as registered) if an entry exists for the keyid qualified
  // with `source`.
  bool LookupForSource(StringPiece keyid, StringPiece source,
                       GoogleString* bot_name, GoogleString* entry_spec) const;

  // True if any entry, qualified or not, is registered for the keyid.
  bool HasKeyid(StringPiece keyid) const;

  // True when `text` reads as the key spec ("keyid@source") of a qualified
  // entry.
  bool IsQualifiedKeySpec(StringPiece text) const;

  // Iterate every registered (key spec, bot_name) pair: the keyid for an
  // unqualified entry, "keyid@source" for a qualified one. Used by the opt-in
  // counter endpoint to join operator-assigned names against the per-signer
  // slots by the hash of the key spec (see ClassifyVerified's counter key).
  // Read-only; unqualified entries first, each group in map order.
  template <typename Fn>
  void ForEach(Fn&& fn) const {
    for (const auto& entry : map_) {
      fn(StringPiece(entry.first), StringPiece(entry.second));
    }
    for (const auto& entry : qualified_) {
      fn(StringPiece(entry.second.spec), StringPiece(entry.second.bot_name));
    }
  }

  bool empty() const { return map_.empty() && qualified_.empty(); }

 private:
  struct QualifiedEntry {
    GoogleString spec;  // "keyid@source", the source as the operator wrote it
    GoogleString bot_name;
  };
  std::map<GoogleString, GoogleString> map_;  // keyid -> bot name
  // (keyid, lower-cased source) -> entry.
  std::map<std::pair<GoogleString, GoogleString>, QualifiedEntry> qualified_;
  size_t key_source_count_ = 1;
};

// What ParseVerifiedBotMap found that the operator should hear about when the
// configuration is loaded. Each list holds key specs as written (for
// `malformed`, the whole entry).
struct VerifiedBotMapDiagnostics {
  // Entries that are not "keyid=name" (no "=", empty keyid, empty name, or
  // only "@source" for a keyid); skipped.
  std::vector<GoogleString> malformed;
  // Unqualified entries whose keyid is not in thumbprint form while more than
  // one key source is configured. They are registered, but apply to no key
  // until the entry uses the key's thumbprint or names a source.
  std::vector<GoogleString> needs_source;
  // Entries read as "keyid@source" while more than one key source is
  // configured. A keyid that itself ends in "@<source>" is then no longer
  // matched as written; it is written "keyid@source@source".
  std::vector<GoogleString> read_as_qualified;
  // Entries qualified with a source name that more than one configured key
  // source has. The name cannot say which source is meant; skipped.
  std::vector<GoogleString> shared_source;
  // Entries that end in "@file" although no local key file is configured:
  // the whole text is read as the keyid.
  std::vector<GoogleString> file_suffix_without_file;
};

// Fills `registry` from the operator's verified-bot map,
//
//   map   = entry *( "," entry )
//   entry = keyid [ "@" source ] "=" name
//
// given the names of the configured key sources. Entries and their parts are
// trimmed of surrounding space, tab, CR and LF; an entry without "=", with an
// empty keyid or with an empty name is skipped. The text after the LAST "@"
// of the part before "=" is a source qualifier only when it names one of
// `sources` (ASCII case-insensitive); otherwise that whole part is the keyid.
// With exactly one key source such an entry is ALSO registered unqualified
// under its whole text, so a keyid that ends in "@<that source>" keeps
// matching as written. The registry's key source count is set to
// sources.size(). `diagnostics` may be null.
void ParseVerifiedBotMap(StringPiece spec,
                         const std::vector<GoogleString>& sources,
                         VerifiedBotRegistry* registry,
                         VerifiedBotMapDiagnostics* diagnostics);

// Given a successful signature verification for `keyid` with the key
// `raw_key_32` that came from key source `key_source` (may be empty when the
// provider names none; `other_sources`, may be null, lists further sources
// that hold the same key), classify as kVerifiedBot when a registry entry is
// bound to that key, else kSignedAgent:
//
//   1. an entry qualified with a source applies only to a key from that
//      source (and to no key from another source, however many sources are
//      configured);
//   2. an unqualified entry applies when the keyid is the RFC 7638 thumbprint
//      of the key that verified, computed here from the key bytes, or when
//      the registry has exactly one key source.
//
// *counter_key_out (may be null) receives the string the per-signer counter
// is keyed on, chosen so that a count can be joined to a registry name only
// when that name was applied: the matched entry's key spec for a verified
// bot; the keyid for a signer the registry does not mention; and
// "<key_source>\n<keyid>" for a signer whose keyid is in the registry, or
// reads as the key spec of a qualified entry, but whose key no entry is
// bound to (a line feed cannot occur in a keyid or in a key spec, so this
// never equals a registry key spec).
Verdict ClassifyVerified(StringPiece keyid, StringPiece key_source,
                         const std::vector<GoogleString>* other_sources,
                         StringPiece raw_key_32,
                         const VerifiedBotRegistry& registry,
                         GoogleString* bot_name_out,
                         GoogleString* counter_key_out);

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_CLASSIFIER_H_

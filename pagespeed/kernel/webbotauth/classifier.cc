// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/classifier.h"

#include <utility>
#include <vector>

#include "pagespeed/kernel/webbotauth/jwks.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"

namespace net_instaweb {
namespace webbotauth {

const char* VerdictToken(Verdict v) {
  switch (v) {
    case Verdict::kHuman:
      return "human";
    case Verdict::kSignedAgent:
      return "signed-agent";
    case Verdict::kVerifiedBot:
      return "verified-bot";
    case Verdict::kUnknown:
      return "unknown";
    case Verdict::kUnknownSigner:
      return "unverified";
    case Verdict::kKeyNotReady:
      return "key-not-ready";
  }
  return "unknown";
}

namespace {

GoogleString LowerSource(StringPiece source) {
  GoogleString lower(source.data(), source.size());
  LowerString(&lower);
  return lower;
}

}  // namespace

void VerifiedBotRegistry::Register(StringPiece keyid, StringPiece bot_name) {
  map_[GoogleString(keyid.data(), keyid.size())] =
      GoogleString(bot_name.data(), bot_name.size());
}

void VerifiedBotRegistry::RegisterForSource(StringPiece keyid,
                                            StringPiece source,
                                            StringPiece bot_name) {
  QualifiedEntry entry;
  entry.spec = StrCat(keyid, "@", source);
  entry.bot_name.assign(bot_name.data(), bot_name.size());
  qualified_[std::make_pair(GoogleString(keyid.data(), keyid.size()),
                            LowerSource(source))] = std::move(entry);
}

bool VerifiedBotRegistry::Lookup(StringPiece keyid,
                                 GoogleString* bot_name) const {
  auto it = map_.find(GoogleString(keyid.data(), keyid.size()));
  if (it == map_.end()) return false;
  if (bot_name != nullptr) *bot_name = it->second;
  return true;
}

bool VerifiedBotRegistry::LookupForSource(StringPiece keyid, StringPiece source,
                                          GoogleString* bot_name,
                                          GoogleString* entry_spec) const {
  if (source.empty()) return false;
  auto it = qualified_.find(std::make_pair(
      GoogleString(keyid.data(), keyid.size()), LowerSource(source)));
  if (it == qualified_.end()) return false;
  if (bot_name != nullptr) *bot_name = it->second.bot_name;
  if (entry_spec != nullptr) *entry_spec = it->second.spec;
  return true;
}

bool VerifiedBotRegistry::HasKeyid(StringPiece keyid) const {
  const GoogleString key(keyid.data(), keyid.size());
  if (map_.find(key) != map_.end()) return true;
  auto it = qualified_.lower_bound(std::make_pair(key, GoogleString()));
  return it != qualified_.end() && it->first.first == key;
}

bool VerifiedBotRegistry::IsQualifiedKeySpec(StringPiece text) const {
  const StringPiece::size_type at = text.rfind('@');
  if (at == StringPiece::npos) return false;
  const StringPiece keyid = text.substr(0, at);
  return qualified_.find(std::make_pair(
             GoogleString(keyid.data(), keyid.size()),
             LowerSource(text.substr(at + 1)))) != qualified_.end();
}

namespace {

// The whitespace trimmed around map entries and their parts: space, tab, CR
// and LF, the same set in every implementation of this map.
StringPiece TrimMapWhitespace(StringPiece s) {
  auto is_ws = [](char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  while (!s.empty() && is_ws(s.front())) s.remove_prefix(1);
  while (!s.empty() && is_ws(s.back())) s.remove_suffix(1);
  return s;
}

void Report(std::vector<GoogleString>* list, StringPiece text) {
  list->push_back(GoogleString(text.data(), text.size()));
}

}  // namespace

void ParseVerifiedBotMap(StringPiece spec,
                         const std::vector<GoogleString>& sources,
                         VerifiedBotRegistry* registry,
                         VerifiedBotMapDiagnostics* diagnostics) {
  VerifiedBotMapDiagnostics unused;
  VerifiedBotMapDiagnostics* diag =
      diagnostics != nullptr ? diagnostics : &unused;
  registry->set_key_source_count(sources.size());
  StringPieceVector pairs;
  SplitStringPieceToVector(spec, ",", &pairs, true /* omit_empty */);
  for (StringPiece raw_pair : pairs) {
    const StringPiece pair = TrimMapWhitespace(raw_pair);
    if (pair.empty()) continue;
    const StringPiece::size_type eq = pair.find('=');
    StringPiece key_spec, name;
    if (eq != StringPiece::npos) {
      key_spec = TrimMapWhitespace(pair.substr(0, eq));
      name = TrimMapWhitespace(pair.substr(eq + 1));
    }
    if (key_spec.empty() || name.empty()) {
      Report(&diag->malformed, pair);
      continue;
    }
    StringPiece keyid, source;
    if (SplitKeySourceQualifier(key_spec, sources, &keyid, &source)) {
      if (keyid.empty()) {
        Report(&diag->malformed, pair);
        continue;
      }
      if (IsSharedKeySourceName(sources, source)) {
        Report(&diag->shared_source, key_spec);
        continue;
      }
      registry->RegisterForSource(keyid, source, name);
      if (sources.size() == 1) {
        // One key source: the text can only have meant that source's key
        // either way, so it also keeps matching a keyid written like it.
        registry->Register(key_spec, name);
      } else {
        Report(&diag->read_as_qualified, key_spec);
      }
      continue;
    }
    registry->Register(key_spec, name);
    const StringPiece::size_type at = key_spec.rfind('@');
    if (at != StringPiece::npos &&
        SameKeySource(key_spec.substr(at + 1), kKeySourceFile)) {
      Report(&diag->file_suffix_without_file, key_spec);
    }
    if (sources.size() > 1 && !IsJwkThumbprintShaped(key_spec)) {
      Report(&diag->needs_source, key_spec);
    }
  }
}

Verdict ClassifyVerified(StringPiece keyid, StringPiece key_source,
                         const std::vector<GoogleString>* other_sources,
                         StringPiece raw_key_32,
                         const VerifiedBotRegistry& registry,
                         GoogleString* bot_name_out,
                         GoogleString* counter_key_out) {
  GoogleString bot_name;
  GoogleString entry_spec;
  // 1. An entry that names a key source the key came from: the source that
  //    answered, or another source that holds the same key.
  bool qualified =
      registry.LookupForSource(keyid, key_source, &bot_name, &entry_spec);
  if (!qualified && other_sources != nullptr) {
    for (const GoogleString& other : *other_sources) {
      if (registry.LookupForSource(keyid, other, &bot_name, &entry_spec)) {
        qualified = true;
        break;
      }
    }
  }
  if (qualified) {
    if (bot_name_out != nullptr) *bot_name_out = bot_name;
    if (counter_key_out != nullptr) *counter_key_out = entry_spec;
    return Verdict::kVerifiedBot;
  }
  // 2. An unqualified entry: with one key source it can only mean that
  //    source's key. Otherwise the keyid has to identify the key itself,
  //    which only the key's own thumbprint does (a `kid` is whatever the
  //    source that published it chose).
  if (registry.Lookup(keyid, &bot_name)) {
    bool bound = registry.key_source_count() == 1;
    if (!bound && IsJwkThumbprintShaped(keyid)) {
      bound = keyid == StringPiece(Ed25519KeyThumbprint(raw_key_32));
    }
    if (bound) {
      if (bot_name_out != nullptr) *bot_name_out = bot_name;
      if (counter_key_out != nullptr) {
        counter_key_out->assign(keyid.data(), keyid.size());
      }
      return Verdict::kVerifiedBot;
    }
  }
  if (counter_key_out != nullptr) {
    if (registry.HasKeyid(keyid) || registry.IsQualifiedKeySpec(keyid)) {
      // The keyid is in the registry, or reads like one of its qualified
      // key specs, but no entry is bound to this key. Count the signer apart
      // from the registry's names.
      *counter_key_out = StrCat(key_source, "\n", keyid);
    } else {
      counter_key_out->assign(keyid.data(), keyid.size());
    }
  }
  return Verdict::kSignedAgent;
}

}  // namespace webbotauth
}  // namespace net_instaweb

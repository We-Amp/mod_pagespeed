// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "net/instaweb/rewriter/public/integrity_pins.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/integrity_pin_table.h"

namespace net_instaweb {

const char IntegrityPins::kPinsAdded[] = "integrity_pins_added";
const char IntegrityPins::kPinsNoRoom[] = "integrity_pins_no_room";
const char IntegrityPins::kServedPinned[] = "integrity_originals_served_pinned";
const char IntegrityPins::kServedFullBucket[] =
    "integrity_originals_served_full_bucket";
const char IntegrityPins::kServedWildcard[] =
    "integrity_originals_served_wildcard";
const char IntegrityPins::kFullBuckets[] = "integrity_full_buckets";
const char IntegrityPins::kWildcards[] = "integrity_wildcards_active";
const char IntegrityPins::kPinsOverBudget[] = "integrity_pins_over_budget";
const char IntegrityPins::kServedOverBudget[] =
    "integrity_originals_served_over_budget";
const char IntegrityPins::kServedOtherOrigin[] =
    "integrity_originals_served_other_origin";
const char IntegrityPins::kBudgets[] = "integrity_budgets_in_use";
const char IntegrityPins::kOverBudget[] = "integrity_over_budget_active";

namespace {

const char kEverythingMessage[] =
    "This page names too many files with an integrity hash, or in a way that "
    "is not understood: all CSS and JavaScript of this server is served as "
    "the origin sends it";

// What the bytes 0x80 to 0x9f mean in windows-1252, which is also what
// browsers read for iso-8859-1 and for a numeric reference in that range.
constexpr uint32 kWindows1252[32] = {
    0x20ac, 0x81,   0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8d,   0x017d, 0x8f,
    0x90,   0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x9d,   0x017e, 0x0178};

void AppendUtf8(uint32 code, GoogleString* out) {
  if (code >= 0x80 && code < 0xa0) {
    code = kWindows1252[code - 0x80];
  }
  if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) {
    code = 0xfffd;
  }
  if (code < 0x80) {
    out->push_back(static_cast<char>(code));
  } else if (code < 0x800) {
    out->push_back(static_cast<char>(0xc0 | (code >> 6)));
    out->push_back(static_cast<char>(0x80 | (code & 0x3f)));
  } else if (code < 0x10000) {
    out->push_back(static_cast<char>(0xe0 | (code >> 12)));
    out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
    out->push_back(static_cast<char>(0x80 | (code & 0x3f)));
  } else {
    out->push_back(static_cast<char>(0xf0 | (code >> 18)));
    out->push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
    out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
    out->push_back(static_cast<char>(0x80 | (code & 0x3f)));
  }
}

bool IsAlnum(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
         (c >= 'A' && c <= 'Z');
}

int DigitValue(char c, bool hex) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (hex && c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (hex && c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// Decodes the character reference at the start of `text`, which is an '&', as
// in an attribute value. Returns the bytes used, 0 when it is plain text.
// `*known` turns false when browsers may know a name that we do not.
size_t DecodeReference(StringPiece text, GoogleString* utf8, bool* known) {
  size_t end = 1;
  if (text.size() > 2 && text[1] == '#') {
    const bool hex = text[2] == 'x' || text[2] == 'X';
    end = hex ? 3 : 2;
    const size_t digits = end;
    uint32 code = 0;
    for (; end < text.size() && DigitValue(text[end], hex) >= 0; ++end) {
      if (code <= 0x10ffff) {
        code = code * (hex ? 16 : 10) + DigitValue(text[end], hex);
      }
    }
    if (end == digits) {
      return 0;
    }
    AppendUtf8(code, utf8);
  } else {
    while (end < text.size() && IsAlnum(text[end])) {
      ++end;
    }
    const bool terminated = end < text.size() && text[end] == ';';
    if (end == 1 || (!terminated && end < text.size() && text[end] == '=')) {
      return 0;
    }
    const StringPiece reference = text.substr(0, end + (terminated ? 1 : 0));
    GoogleString buffer;
    bool error = false;
    const StringPiece decoded =
        HtmlKeywords::Unescape(reference, &buffer, &error);
    if (error || decoded.size() != 1) {
      *known = *known && !terminated && !error;
      return 0;
    }
    AppendUtf8(static_cast<unsigned char>(decoded[0]), utf8);
  }
  return end < text.size() && text[end] == ';' ? end + 1 : end;
}

// Whether `parameters`, what follows the URL in a Link header, has a hash.
bool HasIntegrityParameter(StringPiece parameters) {
  bool quoted = false;
  size_t start = 0;
  for (size_t i = 0; i <= parameters.size(); ++i) {
    if (i < parameters.size() && parameters[i] == '"') {
      quoted = !quoted;
    }
    if (i < parameters.size() && (quoted || parameters[i] != ';')) {
      continue;
    }
    StringPiece parameter = parameters.substr(start, i - start);
    start = i + 1;
    const size_t equals = parameter.find('=');
    if (equals == StringPiece::npos) {
      continue;
    }
    StringPiece name = parameter.substr(0, equals);
    TrimWhitespace(&name);
    if (StringCaseEqual(name, "integrity")) {
      return true;
    }
  }
  return false;
}

// Whether an import map is small enough for the JSON reader, which needs stack
// for each level and much more memory than text for each value. A map with a
// real hash for each name is far below both limits.
bool FitsJsonReader(StringPiece json) {
  constexpr int kMaxDepth = 100;
  constexpr int kMaxValues = 65536;
  int depth = 0;
  int values = 1;  // At most: one more after each bracket and comma.
  bool quoted = false;
  for (size_t i = 0; i < json.size(); ++i) {
    const char c = json[i];
    if (quoted) {
      if (c == '\\') {
        ++i;
      } else if (c == '"') {
        quoted = false;
      }
    } else if (c == '"') {
      quoted = true;
    } else if (c == '{' || c == '[') {
      ++depth;
      ++values;
    } else if (c == '}' || c == ']') {
      --depth;
    } else if (c == ',') {
      ++values;
    }
    if (depth > kMaxDepth || values > kMaxValues) {
      return false;
    }
  }
  return true;
}

}  // namespace

void IntegrityPinTables::UpdateGauges(int64 now_ms, Statistics* statistics) {
  int64 last = last_update_ms_.load(std::memory_order_relaxed);
  if ((last != 0 && now_ms >= last && now_ms - last < Timer::kMinuteMs) ||
      !last_update_ms_.compare_exchange_strong(last, now_ms)) {
    return;
  }
  int full_buckets = 0;
  int wildcards = 0;
  int budgets = 0;
  int over_budget = 0;
  for (const IntegrityPinTable* table : tables_) {
    const IntegrityPinTable::Usage usage = table->GetUsage(now_ms);
    full_buckets += usage.full_buckets;
    wildcards += usage.wildcards;
    budgets += usage.budgets;
    over_budget += usage.over_budget;
  }
  statistics->GetUpDownCounter(IntegrityPins::kFullBuckets)->Set(full_buckets);
  statistics->GetUpDownCounter(IntegrityPins::kWildcards)->Set(wildcards);
  statistics->GetUpDownCounter(IntegrityPins::kBudgets)->Set(budgets);
  statistics->GetUpDownCounter(IntegrityPins::kOverBudget)->Set(over_budget);
}

void IntegrityPins::InitStats(Statistics* statistics) {
  statistics->AddVariable(kPinsAdded);
  statistics->AddVariable(kPinsNoRoom);
  statistics->AddVariable(kServedPinned);
  statistics->AddVariable(kServedFullBucket);
  statistics->AddVariable(kServedWildcard);
  statistics->AddVariable(kPinsOverBudget);
  statistics->AddVariable(kServedOverBudget);
  statistics->AddVariable(kServedOtherOrigin);
  statistics->AddGlobalUpDownCounter(kFullBuckets);
  statistics->AddGlobalUpDownCounter(kWildcards);
  statistics->AddGlobalUpDownCounter(kBudgets);
  statistics->AddGlobalUpDownCounter(kOverBudget);
}

IntegrityPins::IntegrityPins(StringPiece server, StringPiece log_name,
                             IntegrityPinTable* table,
                             IntegrityPinTables* tables, Timer* timer,
                             Statistics* statistics,
                             Statistics* global_statistics,
                             MessageHandler* handler)
    : log_name_(log_name),
      server_owner_(StrCat("server ", server)),
      table_(table),
      tables_(tables),
      timer_(timer),
      global_statistics_(global_statistics),
      handler_(handler),
      pins_added_(statistics->GetVariable(kPinsAdded)),
      pins_no_room_(statistics->GetVariable(kPinsNoRoom)),
      served_pinned_(statistics->GetVariable(kServedPinned)),
      served_full_bucket_(statistics->GetVariable(kServedFullBucket)),
      served_wildcard_(statistics->GetVariable(kServedWildcard)),
      pins_over_budget_(statistics->GetVariable(kPinsOverBudget)),
      served_over_budget_(statistics->GetVariable(kServedOverBudget)),
      served_other_origin_(statistics->GetVariable(kServedOtherOrigin)) {}

GoogleString IntegrityPins::Name(const GoogleUrl& url) {
  // Percent-encoding is undone, so that it does not matter who encoded what.
  // Two different URLs that become equal this way are both pinned.
  GoogleString name = GoogleUrl::UnescapeIgnorePlus(url.PathSansQuery());
  StringPieceVector parameters;
  SplitStringPieceToVector(url.Query(), "&", &parameters, false);
  char separator = '?';
  for (StringPiece parameter : parameters) {
    // The module's own parameters are gone when the file is looked up.
    if (parameter.empty() || RewriteQuery::MightBeCustomOption(
                                 parameter.substr(0, parameter.find('=')))) {
      continue;
    }
    name.push_back(separator);
    name.append(GoogleUrl::UnescapeIgnorePlus(parameter));
    separator = '&';
  }
  return name;
}

namespace {

GoogleString HostOwner(const GoogleUrl& url) {
  GoogleString host(url.Host());
  LowerString(&host);
  return StrCat("host ", host);
}

bool IsNamedAsImage(const GoogleUrl& url) {
  const ContentType* type = NameExtensionToContentType(url.LeafSansQuery());
  return type != nullptr && type->IsImage();
}

}  // namespace

void IntegrityPins::NoteFullBucket(int64 now_ms) {
  if (table_->ClaimFullBucketLog(now_ms)) {
    handler_->Message(
        kWarning,
        "The table of files that pages name with an integrity hash is full in "
        "%d of its %d parts. Files that belong in these parts are served as "
        "the origin sends them, until two days after the last new name. This "
        "message comes once a day while that lasts.",
        table_->GetUsage(now_ms).full_buckets, IntegrityPinTable::kBuckets);
  }
}

void IntegrityPins::NoteWildcard(int64 now_ms) {
  switch (table_->ClaimWildcardLog(server_owner_, now_ms)) {
    case IntegrityPinTable::LogClaim::kNone:
      break;
    case IntegrityPinTable::LogClaim::kServer:
      handler_->Message(
          kWarning,
          "%s: CSS and JavaScript are served as the origin sends them, "
          "because a page of this server names more than %d new files with "
          "an integrity hash, has an import map of more than %d bytes, or "
          "writes such a name in a way that is not understood. This ends %d "
          "days after the last such page. Fewer names in one page or a "
          "smaller import map avoid it. This message comes once a day while "
          "it lasts.",
          log_name_.c_str(), IntegrityPageScanner::kMaxNewPinsPerPage,
          static_cast<int>(IntegrityPageScanner::kMaxImportMapBytes),
          IntegrityPinTable::kWildcardDays);
      break;
    case IntegrityPinTable::LogClaim::kAllServers:
      handler_->Message(
          kWarning,
          "CSS and JavaScript of ALL servers that share the cache directory "
          "of %s are served as the origin sends them, because more than %d of "
          "these servers have a page that names too many files with an "
          "integrity hash, or in a way that is not understood. This ends %d "
          "days after the last such page. Fewer servers in one cache "
          "directory avoid it. This message comes once a day while it lasts.",
          log_name_.c_str(), IntegrityPinTable::kMaxWildcards,
          IntegrityPinTable::kWildcardDays);
      break;
  }
}

void IntegrityPins::NoteRefused(const GoogleUrl& url, bool other_host,
                                bool shared_budget, int64 now_ms) {
  pins_over_budget_->Add(1);
  if (IsNamedAsImage(url)) {
    table_->NoteRefusedImage(server_owner_, now_ms);
  }
  switch (table_->ClaimOverBudgetLog(server_owner_, now_ms)) {
    case IntegrityPinTable::LogClaim::kNone:
      break;
    case IntegrityPinTable::LogClaim::kServer:
      if (shared_budget) {
        handler_->Message(
            kWarning,
            "%s: CSS and JavaScript are served as the origin sends them until "
            "the end of tomorrow. More than %d servers of its cache directory "
            "name files with an integrity hash today, and the servers above "
            "that number, of which this is one, have together reached the "
            "limit of %d for one day. Fewer servers in one cache directory "
            "avoid it. This message comes once a day while it lasts.",
            log_name_.c_str(), IntegrityPinTable::kMaxServers,
            IntegrityPinTable::kMaxPlacesPerDay);
      } else {
        handler_->Message(
            kWarning,
            "%s: CSS and JavaScript are served as the origin sends them until "
            "the end of tomorrow, because pages of this server name more than "
            "%d files with an integrity hash in one day (a file of another "
            "host counts twice). Other servers keep their own limit. Fewer "
            "such names, or names that change less often, avoid it. This "
            "message comes once a day while it lasts.",
            log_name_.c_str(), IntegrityPinTable::kMaxPlacesPerDay);
      }
      break;
    case IntegrityPinTable::LogClaim::kAllServers:
      handler_->Message(
          kWarning,
          "CSS and JavaScript of ALL servers that share the cache directory "
          "of %s are served as the origin sends them until the end of "
          "tomorrow, because more than %d of these servers name too many "
          "files with an integrity hash. Fewer servers in one cache directory "
          "avoid it. This message comes once a day while it lasts.",
          log_name_.c_str(), IntegrityPinTable::kMaxServers);
      break;
  }
  if (other_host && table_->ClaimForeignNameLog(now_ms)) {
    handler_->Message(
        kWarning,
        "%s: a page of this server names a file of another host with an "
        "integrity hash, and the server is past its limit for such names. "
        "Until the end of tomorrow all servers that share its cache directory "
        "serve files as the origin sends them when a page of another origin "
        "asks for them. This message comes once a day while it lasts, for the "
        "first such server.",
        log_name_.c_str());
  }
}

bool IntegrityPins::Pin(const GoogleUrl& url, bool any_server) {
  const int64 now_ms = timer_->NowMs();
  const GoogleString name = Name(url);
  bool is_new = false;
  auto pin = [&](const GoogleString& owner) {
    const IntegrityPinTable::PinResult result =
        table_->Pin(owner, name, server_owner_, now_ms);
    switch (result) {
      case IntegrityPinTable::PinResult::kKnown:
        return;
      case IntegrityPinTable::PinResult::kAdded:
        pins_added_->Add(1);
        break;
      case IntegrityPinTable::PinResult::kNoRoom:
        pins_no_room_->Add(1);
        NoteFullBucket(now_ms);
        break;
      case IntegrityPinTable::PinResult::kOverBudget:
      case IntegrityPinTable::PinResult::kOverSharedBudget:
        NoteRefused(url, owner != server_owner_,
                    result == IntegrityPinTable::PinResult::kOverSharedBudget,
                    now_ms);
        return;
    }
    is_new = true;
  };
  pin(server_owner_);
  if (any_server) {
    pin(HostOwner(url));
  }
  if (tables_ != nullptr) {
    tables_->UpdateGauges(now_ms, global_statistics_);
  }
  return is_new;
}

void IntegrityPins::PinEverything() {
  table_->PinEverything(server_owner_, timer_->NowMs());
}

bool IntegrityPins::MustServeOriginal(const GoogleUrl& url, StringPiece origin,
                                      StringPiece sec_fetch_site,
                                      bool* vary_on_origin) {
  *vary_on_origin = false;
  if (!url.IsWebValid()) {
    return false;
  }
  const int64 now_ms = timer_->NowMs();
  if (tables_ != nullptr) {
    tables_->UpdateGauges(now_ms, global_statistics_);
  }
  // Most sites name no file with a hash: they do not pay for the lookups.
  if (table_->IsUnused()) {
    return false;
  }
  // Browsers check the hash of a file of another origin only when they ask for
  // it with an Origin header.
  *vary_on_origin = table_->WasForeignNameRefused(now_ms);
  const GoogleString name = Name(url);
  const IntegrityPinTable::Answer by_server =
      table_->Lookup(server_owner_, name, now_ms);
  const IntegrityPinTable::Answer by_host =
      table_->Lookup(HostOwner(url), name, now_ms);
  if (by_server == IntegrityPinTable::Answer::kPinned ||
      by_host == IntegrityPinTable::Answer::kPinned) {
    served_pinned_->Add(1);
    return true;
  }
  const bool image = IsNamedAsImage(url);
  if (!image && table_->IsEverythingPinned(server_owner_, now_ms)) {
    served_wildcard_->Add(1);
    NoteWildcard(now_ms);
    return true;
  }
  if (table_->IsOverBudget(server_owner_, image, now_ms)) {
    served_over_budget_->Add(1);
    return true;
  }
  if (*vary_on_origin && !origin.empty() &&
      !RequestIsSameOrigin(url.Scheme(), url.HostAndPort(), origin,
                           sec_fetch_site)) {
    served_other_origin_->Add(1);
    return true;
  }
  if (by_server == IntegrityPinTable::Answer::kFullBucket ||
      by_host == IntegrityPinTable::Answer::kFullBucket) {
    served_full_bucket_->Add(1);
    NoteFullBucket(now_ms);
    return true;
  }
  return false;
}

bool IntegrityPageScanner::ReadUrl(StringPiece value, bool html,
                                   StringPiece charset,
                                   std::vector<GoogleString>* urls) {
  bool known = true;
  bool other_bytes = false;
  GoogleString as_written, as_windows_1252;
  for (size_t i = 0; i < value.size();) {
    if (html && value[i] == '&') {
      GoogleString decoded;
      const size_t used = DecodeReference(value.substr(i), &decoded, &known);
      if (used > 0) {
        as_written.append(decoded);
        as_windows_1252.append(decoded);
        i += used;
        continue;
      }
    }
    const unsigned char byte = static_cast<unsigned char>(value[i++]);
    as_written.push_back(static_cast<char>(byte));
    AppendUtf8(byte, &as_windows_1252);
    other_bytes = other_bytes || byte >= 0x80;
  }
  urls->push_back(as_written);
  if (other_bytes && !StringCaseEqual(charset, "utf-8") &&
      !StringCaseEqual(charset, "utf8")) {
    // Browsers send a path as UTF-8 whatever the page is written in, and a
    // query in the page's own encoding.
    urls->push_back(as_windows_1252);
    known =
        known && (charset.empty() || StringCaseEqual(charset, "iso-8859-1") ||
                  StringCaseEqual(charset, "latin1") ||
                  StringCaseEqual(charset, "us-ascii") ||
                  StringCaseEqual(charset, "windows-1252"));
  }
  return known;
}

void IntegrityPageScanner::StartDocument() {
  pins_ = driver_->server_context()->integrity_pins();
  bases_.clear();
  new_pins_ = 0;
  everything_ = false;
  in_import_map_ = false;
  import_map_.clear();
  if (pins_ == nullptr || !driver_->google_url().IsWebValid()) {
    pins_ = nullptr;
    return;
  }
  const ResponseHeaders* headers = driver_->response_headers();
  ConstStringStarVector values;
  if (headers != nullptr && headers->Lookup(HttpAttributes::kLink, &values)) {
    for (const GoogleString* value : values) {
      ScanLinkHeader(*value);
    }
  }
}

// <url>; parameters, <url>; parameters, ...
void IntegrityPageScanner::ScanLinkHeader(StringPiece value) {
  while (true) {
    const size_t open = value.find('<');
    if (open == StringPiece::npos) {
      return;
    }
    const size_t close = value.find('>', open);
    if (close == StringPiece::npos) {
      return;
    }
    size_t end = close + 1;
    for (bool quoted = false;
         end < value.size() && (quoted || value[end] != ','); ++end) {
      if (value[end] == '"') {
        quoted = !quoted;
      }
    }
    if (HasIntegrityParameter(value.substr(close + 1, end - close - 1))) {
      PinValue(value.substr(open + 1, close - open - 1), false /* html */,
               nullptr);
    }
    value.remove_prefix(end);
  }
}

void IntegrityPageScanner::StartElement(HtmlElement* element) {
  if (pins_ == nullptr) {
    return;
  }
  const HtmlElement::Attribute* url = nullptr;
  switch (element->keyword()) {
    case HtmlName::kBase:
      url = element->FindAttribute(HtmlName::kHref);
      if (url != nullptr && url->escaped_value() != nullptr) {
        NoteBase(url->escaped_value());
      }
      return;
    case HtmlName::kLink:
      url = element->FindAttribute(HtmlName::kHref);
      break;
    case HtmlName::kScript: {
      url = element->FindAttribute(HtmlName::kSrc);
      const char* type = element->AttributeValue(HtmlName::kType);
      if (type != nullptr) {
        StringPiece trimmed(type);
        TrimWhitespace(&trimmed);
        in_import_map_ = StringCaseEqual(trimmed, "importmap");
        import_map_.clear();
      }
      break;
    }
    default:
      return;
  }
  if (url == nullptr || url->escaped_value() == nullptr) {
    return;
  }
  for (const HtmlElement::Attribute& attribute : element->attributes()) {
    // An empty value asks for no check.
    if (StringCaseEqual(attribute.name_str(), "integrity") &&
        attribute.escaped_value() != nullptr &&
        !OnlyWhitespace(attribute.escaped_value())) {
      PinValue(url->escaped_value(), true /* html */, element);
      return;
    }
  }
}

void IntegrityPageScanner::Characters(const HtmlCharactersNode& characters) {
  if (in_import_map_ && import_map_.size() <= kMaxImportMapBytes) {
    StrAppend(&import_map_, characters.contents());
  }
}

void IntegrityPageScanner::EndElement(HtmlElement* element) {
  if (in_import_map_ && element->keyword() == HtmlName::kScript) {
    ScanImportMap(element);
    in_import_map_ = false;
    import_map_.clear();
  }
}

void IntegrityPageScanner::ScanImportMap(HtmlNode* node) {
  if (import_map_.size() > kMaxImportMapBytes) {
    PinEverything(node);
    return;
  }
  // The name can also be written with \u escapes.
  if (import_map_.find("integrity") == GoogleString::npos &&
      import_map_.find("\\u") == GoogleString::npos) {
    return;
  }
  if (!FitsJsonReader(import_map_)) {
    PinEverything(node);
    return;
  }
  Json::CharReaderBuilder builder;
  Json::CharReaderBuilder::strictMode(&builder.settings_);
  builder["rejectDupKeys"] = false;  // Browsers take the last one.
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  Json::Value map;
  GoogleString errors;
  // Browsers ignore a map that is not valid JSON.
  if (!reader->parse(import_map_.data(),
                     import_map_.data() + import_map_.size(), &map, &errors) ||
      !map.isObject() || !map.isMember("integrity") ||
      !map["integrity"].isObject()) {
    return;
  }
  const Json::Value& hashes = map["integrity"];
  for (const GoogleString& name : hashes.getMemberNames()) {
    PinValue(name, false /* html */, node);
  }
}

void IntegrityPageScanner::NoteBase(StringPiece escaped_href) {
  std::vector<GoogleString> hrefs;
  if (!ReadUrl(escaped_href, true /* html */, driver_->containing_charset(),
               &hrefs)) {
    PinEverything(nullptr);
  }
  for (const GoogleString& href : hrefs) {
    GoogleUrl base(driver_->google_url(), href);
    if (!base.IsWebValid()) {
      continue;
    }
    const GoogleString spec(base.Spec());
    if (std::find(bases_.begin(), bases_.end(), spec) == bases_.end()) {
      bases_.push_back(spec);
    }
  }
  if (bases_.size() > 8) {
    bases_.resize(8);
    PinEverything(nullptr);
  }
}

void IntegrityPageScanner::PinValue(StringPiece value, bool html,
                                    HtmlNode* node) {
  if (everything_) {
    return;
  }
  std::vector<GoogleString> urls;
  if (!ReadUrl(value, html, driver_->containing_charset(), &urls)) {
    PinEverything(node);
  }
  const GoogleUrl& page = driver_->google_url();
  // With one <base>, and no doubt about it, that is the base. Else any of
  // them may be, or the page's own URL.
  const bool base_known = bases_.size() == 1 &&
                          !driver_->other_base_problem() &&
                          driver_->base_url().IsWebValid() &&
                          driver_->base_url().Spec() == bases_[0];
  std::vector<GoogleString> bases = bases_;
  if (!base_known) {
    bases.push_back(GoogleString(page.Spec()));
  }
  for (const GoogleString& base : bases) {
    const GoogleUrl base_url(base);
    for (const GoogleString& relative : urls) {
      const GoogleUrl url(base_url, relative);
      if (url.IsWebValid() && pins_->Pin(url, url.Origin() != page.Origin()) &&
          ++new_pins_ > kMaxNewPinsPerPage) {
        PinEverything(node);
        return;
      }
    }
  }
}

void IntegrityPageScanner::PinEverything(HtmlNode* node) {
  if (everything_) {
    return;
  }
  everything_ = true;
  pins_->PinEverything();
  if (node != nullptr) {
    driver_->InsertDebugComment(kEverythingMessage, node);
  }
}

}  // namespace net_instaweb

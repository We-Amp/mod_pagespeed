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

#include "pagespeed/system/daemon_serve_arm.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/served_savings.h"
#include "pagespeed/kernel/base/atomic_int32.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/time_util.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/system/daemon_adapter.h"
#include "pagespeed/system/daemon_health.h"
#include "pagespeed/system/daemon_notify_params.h"
#include "pagespeed/system/daemon_record_arm.h"
#include "pagespeed/system/siphash.h"
#include "pagespeed/system/site_cache_fragment.h"

namespace net_instaweb {

namespace {

// Monotonic count of constructed readers; see DaemonServeReadersConstructed.
AtomicInt32 g_serve_readers_constructed(0);

// The optimizer's own content-identity mixer, reproduced so the derived tag
// is byte-identical to the one its front stage emits for the same entry.
// FNV-1a, 64-bit, with a separator between the two origin validators so that
// an absent ETag plus a timestamp can never alias an ETag whose raw bytes
// happen to spell that timestamp.
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;
constexpr uint8_t kFnvDomainSeparator = 0x1F;

// Bytes of the stamped source binding the identity is taken from, and the
// full length of that binding.  The high 8 bytes are used, big-endian, which
// is the optimizer's choice and not a free one.
constexpr size_t kOriginHashBytes = 32;
constexpr size_t kIdentityBytes = 8;

uint64_t FnvMix(uint64_t hash, uint8_t byte) {
  hash ^= byte;
  hash *= kFnvPrime;
  return hash;
}

// The identity discriminator, or false when the entry carries no identity
// signal at all and no validator may be minted.
bool ContentIdentity64(const uint8_t* origin_html_hash, StringPiece origin_etag,
                       uint32_t origin_last_modified, uint64_t* out) {
  // Tier 1: the stamped source binding.  All-zero is the reserved "not
  // bound" value, never a real hash output.
  if (origin_html_hash != nullptr) {
    bool all_zero = true;
    for (size_t i = 0; i < kOriginHashBytes; ++i) {
      if (origin_html_hash[i] != 0) {
        all_zero = false;
        break;
      }
    }
    if (!all_zero) {
      uint64_t value = 0;
      for (size_t i = 0; i < kIdentityBytes; ++i) {
        value = (value << 8) | static_cast<uint64_t>(origin_html_hash[i]);
      }
      *out = value;
      return true;
    }
  }

  // Tier 2: the origin's own validators, as stored.
  if (!origin_etag.empty() || origin_last_modified != 0) {
    uint64_t hash = kFnvOffset;
    for (char c : origin_etag) {
      hash = FnvMix(hash, static_cast<uint8_t>(c));
    }
    hash = FnvMix(hash, kFnvDomainSeparator);
    for (int i = 0; i < 4; ++i) {
      hash = FnvMix(
          hash, static_cast<uint8_t>((origin_last_modified >> (8 * i)) & 0xFF));
    }
    *out = hash;
    return true;
  }

  // Tier 3: nothing to discriminate with.
  return false;
}

// Returns `piece` as a NUL-terminated C string in `storage`, or nullptr for
// an empty piece.  Same helper, and the same reason, as the record arm's.
const char* CStrOrNull(StringPiece piece, GoogleString* storage) {
  if (piece.empty()) {
    return nullptr;
  }
  piece.CopyToString(storage);
  return storage->c_str();
}

uint32_t ClampToUint32(int64 value) {
  if (value <= 0) {
    return 0;
  }
  if (value > static_cast<int64>(UINT32_MAX)) {
    return UINT32_MAX;
  }
  return static_cast<uint32_t>(value);
}

// Strips one `W/` prefix and the surrounding quotes from an entity tag,
// leaving the opaque tag.  The weak comparison RFC 9110 requires for GET
// ignores the weakness marker on both sides.
StringPiece OpaqueTag(StringPiece tag) {
  TrimWhitespace(&tag);
  if (tag.size() >= 2 && (tag[0] == 'W' || tag[0] == 'w') && tag[1] == '/') {
    tag.remove_prefix(2);
  }
  if (tag.size() >= 2 && tag[0] == '"' && tag[tag.size() - 1] == '"') {
    tag.remove_prefix(1);
    tag.remove_suffix(1);
  }
  return tag;
}

// An RFC 9110 qvalue: "0" [ "." 0*3DIGIT ] / "1" [ "." 0*3("0") ].  False
// for anything else; `*above_zero` is whether the weight is greater than 0.
bool ParseQValue(StringPiece value, bool* above_zero) {
  if (value.empty() || (value[0] != '0' && value[0] != '1')) {
    return false;
  }
  bool positive = value[0] == '1';
  if (value.size() > 1) {
    if (value[1] != '.' || value.size() > 5) {
      return false;
    }
    for (size_t i = 2; i < value.size(); ++i) {
      const char c = value[i];
      if (c < '0' || c > '9' || (value[0] == '1' && c != '0')) {
        return false;
      }
      if (c != '0') {
        positive = true;
      }
    }
  }
  *above_zero = positive;
  return true;
}

}  // namespace

uint32_t ServeImageFormat(uint32_t mask) {
  return (mask >> kPsMaskImageFormatShift) & kPsMaskImageFormatBits;
}

uint32_t ServeTransferEncoding(uint32_t mask) {
  return (mask >> kPsMaskTransferEncodingShift) & kPsMaskTransferEncodingBits;
}

uint8_t ServeAlternateIdForMask(uint32_t mask) {
  return static_cast<uint8_t>(mask & 0xFFu);
}

bool ServeAlternateIdIsSentinel(uint8_t alternate_id) {
  return ((alternate_id >> kPsMaskViewportShift) & kPsMaskViewportBits) ==
         kPsViewportSentinel;
}

uint32_t ServeMaskWithOriginalFormat(uint32_t mask) {
  return (mask & ~(kPsMaskImageFormatBits << kPsMaskImageFormatShift)) |
         (kPsImageFormatOriginal << kPsMaskImageFormatShift);
}

uint32_t ServeMaskWithIdentityEncoding(uint32_t mask) {
  return (mask &
          ~(kPsMaskTransferEncodingBits << kPsMaskTransferEncodingShift)) |
         (kPsTransferEncodingIdentity << kPsMaskTransferEncodingShift);
}

bool ServeFormatIsAdvertised(uint32_t client_mask, uint32_t stored_mask) {
  const uint32_t stored = ServeImageFormat(stored_mask);
  if (stored == kPsImageFormatOriginal) {
    return true;
  }
  if (stored == kPsImageFormatSvg) {
    // The peer never derives kSvg from a client's headers, so no request can
    // advertise it and there is no mask value this could compare equal to.
    // Refused explicitly rather than left to the equality below, so that a
    // future mask layout in which kSvg IS derivable does not make this
    // silently start serving.
    return false;
  }
  return stored == ServeImageFormat(client_mask);
}

StringPiece ServeMediaTypeForServedBytes(int ps_content_type,
                                         StringPiece body) {
  if (ps_content_type != kPsContentImage) {
    return StringPiece();
  }
  const char* p = body.data();
  const size_t n = body.size();
  if (p == nullptr) {
    return StringPiece();
  }
  if (n >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
    return StringPiece("image/png");
  }
  if (n >= 3 && memcmp(p, "\xff\xd8\xff", 3) == 0) {
    return StringPiece("image/jpeg");
  }
  if (n >= 6 && (memcmp(p, "GIF87a", 6) == 0 || memcmp(p, "GIF89a", 6) == 0)) {
    return StringPiece("image/gif");
  }
  if (n >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0) {
    return StringPiece("image/webp");
  }
  // The ISO base-media `ftyp` box, whose major brand is the format.  `avis`
  // is the animated sequence brand and is the same media type.
  if (n >= 12 && memcmp(p + 4, "ftyp", 4) == 0 &&
      (memcmp(p + 8, "avif", 4) == 0 || memcmp(p + 8, "avis", 4) == 0)) {
    return StringPiece("image/avif");
  }
  // Not a format this module can name.  The origin's field stands, which is
  // the right answer for an SVG, an ICO, or anything else the optimizer
  // stored without converting.
  return StringPiece();
}

bool ServeEncodingIsServable(uint32_t stored_mask) {
  return ServeTransferEncoding(stored_mask) == kPsTransferEncodingIdentity;
}

StringPiece ServeContentEncodingToken(uint32_t stored_mask) {
  switch (ServeTransferEncoding(stored_mask)) {
    case kPsTransferEncodingGzip:
      return StringPiece(kServeContentEncodingGzip);
    case kPsTransferEncodingBrotli:
      return StringPiece(kServeContentEncodingBrotli);
    default:
      return StringPiece();
  }
}

bool ServeAcceptEncodingAdvertises(StringPiece accept_encoding,
                                   StringPiece coding) {
  if (coding.empty()) {
    return false;
  }
  bool advertised = false;
  StringPieceVector elements;
  SplitStringPieceToVector(accept_encoding, ",", &elements,
                           true /* omit_empty_strings */);
  for (StringPiece element : elements) {
    StringPieceVector parts;
    SplitStringPieceToVector(element, ";", &parts,
                             false /* omit_empty_strings */);
    if (parts.empty()) {
      continue;
    }
    StringPiece name = parts[0];
    TrimWhitespace(&name);
    if (!StringCaseEqual(name, coding)) {
      continue;
    }
    for (size_t i = 1; i < parts.size(); ++i) {
      StringPiece parameter = parts[i];
      TrimWhitespace(&parameter);
      // The weight is the parameter NAMED `q`, in either case.  It is found
      // by its name, so a weight written outside the grammar -- whitespace
      // around its `=`, no `=` at all, no value -- is recognised as the
      // weight and then refused as unreadable, never skipped as some other
      // parameter.
      const size_t equals = parameter.find('=');
      const StringPiece raw_name =
          equals == StringPiece::npos ? parameter : parameter.substr(0, equals);
      StringPiece name_of_parameter = raw_name;
      TrimWhitespace(&name_of_parameter);
      if (!StringCaseEqual(name_of_parameter, "q")) {
        // Not the weight.  A coding's other parameters say nothing about
        // whether the client decodes it.
        continue;
      }
      bool above_zero = false;
      if (equals == StringPiece::npos ||
          name_of_parameter.size() != raw_name.size() ||
          !ParseQValue(parameter.substr(equals + 1), &above_zero) ||
          !above_zero) {
        // A refusal, or a weight this module cannot read: either way not a
        // client that said it decodes this coding.
        return false;
      }
    }
    advertised = true;
  }
  return advertised;
}

bool ServeEncodedContentClass(int ps_content_type) {
  return ps_content_type == kPsContentCss || ps_content_type == kPsContentJs ||
         ps_content_type == kPsContentImage;
}

uint32_t ServeSelectionMask(uint32_t client_mask, StringPiece accept_encoding,
                            bool serve_stored_encodings) {
  if (serve_stored_encodings) {
    const uint32_t coding = ServeTransferEncoding(client_mask);
    if ((coding == kPsTransferEncodingGzip &&
         ServeAcceptEncodingAdvertises(accept_encoding,
                                       kServeContentEncodingGzip)) ||
        (coding == kPsTransferEncodingBrotli &&
         ServeAcceptEncodingAdvertises(accept_encoding,
                                       kServeContentEncodingBrotli))) {
      return client_mask;
    }
  }
  return ServeMaskWithIdentityEncoding(client_mask);
}

bool ServeEncodingIsServable(uint32_t stored_mask, uint32_t selection_mask,
                             int ps_content_type, bool serve_stored_encodings) {
  const uint32_t stored = ServeTransferEncoding(stored_mask);
  if (stored == kPsTransferEncodingIdentity) {
    return true;
  }
  if (!serve_stored_encodings) {
    return false;
  }
  if (stored != kPsTransferEncodingGzip &&
      stored != kPsTransferEncodingBrotli) {
    return false;
  }
  // The selection kept a coding only when the request listed it plainly
  // (ServeSelectionMask), so equality here IS "the client advertised it".
  if (stored != ServeTransferEncoding(selection_mask)) {
    return false;
  }
  if (ps_content_type == kPsContentImage &&
      ServeImageFormat(stored_mask) != kPsImageFormatOriginal) {
    // The media-type sniff cannot see through the coding: only the
    // original-format slot's media type is known without it.
    return false;
  }
  return ServeEncodedContentClass(ps_content_type);
}

const char* ServeCompressorMediaType(const DaemonServeDecision& decision,
                                     const char* request_media_type) {
  return decision.content_type.empty() ? request_media_type
                                       : decision.content_type.c_str();
}

bool RequestIsSameOrigin(StringPiece scheme, StringPiece host_and_port,
                         StringPiece origin, StringPiece sec_fetch_site) {
  if (sec_fetch_site != "same-origin") {
    return false;
  }
  StringPiece default_port;
  if (StringCaseEqual(scheme, "https")) {
    default_port = ":443";
  } else if (StringCaseEqual(scheme, "http")) {
    default_port = ":80";
  } else {
    return false;
  }
  if (!StringCaseStartsWith(origin, scheme)) {
    return false;
  }
  origin.remove_prefix(scheme.size());
  if (!origin.starts_with("://")) {
    return false;
  }
  origin.remove_prefix(3);
  // What is left has to be the parsed URL's host and port and nothing more,
  // so a path, user info or a second origin needs no parsing: it differs.
  for (StringPiece* authority : {&origin, &host_and_port}) {
    if (authority->ends_with(default_port)) {
      authority->remove_suffix(default_port.size());
    }
  }
  return !origin.empty() && StringCaseEqual(origin, host_and_port);
}

GoogleString ServeVarySelectionTokens(const DaemonServeDecision& decision) {
  GoogleString value;
  if (decision.vary_image_selection) {
    value = kPsImageSelectionVary;
  } else if (decision.emit_vary_accept) {
    value = HttpAttributes::kAccept;
  }
  if (decision.vary_origin) {
    if (!value.empty()) {
      StrAppend(&value, ", ");
    }
    StrAppend(&value, HttpAttributes::kOrigin);
  }
  return value;
}

GoogleString ServeVaryFieldValue(const DaemonServeDecision& decision,
                                 bool handed_to_compressor) {
  GoogleString value = ServeVarySelectionTokens(decision);
  // A STORED CODED COPY: no compressor ever sees its body, so this arm is
  // the only emitter of the encoding axis, on the 200 and the 304 alike and
  // whatever the length.
  //
  // Otherwise THE 304 LEG ONLY; on the 200 the compressor is the emitter.
  // The predicate is the compressor's own: a media type it is given the body
  // for, and a body big enough that it does not take its pass-through
  // shortcut before stating the axis.
  const bool coded = !decision.content_encoding.empty();
  if (coded || (decision.not_modified && handed_to_compressor &&
                decision.body.size() > kServeCompressorPassThroughBytes)) {
    if (!value.empty()) {
      StrAppend(&value, ", ");
    }
    StrAppend(&value, HttpAttributes::kAcceptEncoding);
  }
  return value;
}

GoogleString ServeVaryFieldValueOnBothLegs(const DaemonServeDecision& decision,
                                           bool compressible_media_type) {
  GoogleString value = ServeVarySelectionTokens(decision);
  // BOTH LEGS, and no size floor: identical input on the 200 and the 304,
  // so the two can never disagree on the wire in either direction.  A
  // stored coded copy states it too, whatever its media type: its body
  // varies on the request's Accept-Encoding by construction.
  if (compressible_media_type || !decision.content_encoding.empty()) {
    if (!value.empty()) {
      StrAppend(&value, ", ");
    }
    StrAppend(&value, HttpAttributes::kAcceptEncoding);
  }
  return value;
}

GoogleString ServeDerivedETag(uint32_t full_mask, uint8_t flags,
                              const uint8_t* origin_html_hash,
                              StringPiece origin_etag,
                              uint32_t origin_last_modified,
                              size_t body_length) {
  uint64_t identity = 0;
  if (!ContentIdentity64(origin_html_hash, origin_etag, origin_last_modified,
                         &identity)) {
    // No identity means no validator, never a 304: a tag minted from the
    // mask, the flags and the length alone would keep confirming a client's
    // copy of bytes that changed, re-optimized to the same length.  An
    // empty tag states no validator, and the conditional falls through to
    // a full response.
    return GoogleString();
  }
  // Sized from the widest form: W/"ps- (6) + mask+flags (10) + '-' +
  // identity (16) + '-' + length (16) + closing quote + NUL.
  char buffer[52];
  const int written =
      snprintf(buffer, sizeof(buffer), "W/\"ps-%08x%02x-%016llx-%016llx\"",
               static_cast<unsigned>(full_mask), static_cast<unsigned>(flags),
               static_cast<unsigned long long>(identity),
               static_cast<unsigned long long>(body_length));
  if (written <= 0 || static_cast<size_t>(written) >= sizeof(buffer)) {
    // Suppressed, never truncated: half a validator is a validator for a
    // representation that does not exist.
    return GoogleString();
  }
  return GoogleString(buffer, static_cast<size_t>(written));
}

GoogleString ServeOriginPlaneETag(StringPiece origin_etag) {
  if (origin_etag.empty()) {
    // No origin validator: the serve says so by emitting none, and
    // Last-Modified remains the one conditional it answers.
    return GoogleString();
  }
  StringPiece tag = origin_etag;
  TrimWhitespace(&tag);
  if (tag.size() >= 2 && (tag[0] == 'W' || tag[0] == 'w') && tag[1] == '/') {
    tag.remove_prefix(2);
  }
  // opaque-tag is a quoted string whose interior is etagc (RFC 9110
  // 8.8.3).  Anything else is not an entity-tag, and the serve says so by
  // emitting none: the quotes are part of the tag, so quoting `abc` would
  // mint a validator the origin would not confirm for its own bytes, and
  // half a tag is a tag for a representation that does not exist.
  if (tag.size() < 2 || tag[0] != '"' || tag[tag.size() - 1] != '"') {
    return GoogleString();
  }
  for (size_t i = 1; i + 1 < tag.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(tag[i]);
    // etagc: VCHAR except DQUOTE, plus obs-text.
    if (c < 0x21 || c == '"' || c == 0x7f) {
      return GoogleString();
    }
  }
  // Always weak on emission: a lower-case `w/` prefix names the same weak
  // tag, so it is normalised, not preserved.
  return StrCat("W/", tag);
}

namespace {

// Splits a comma-separated header list on the commas that are OUTSIDE a
// quoted string.  etagc and quoted-string contents may contain a comma
// (RFC 9110 8.8.3, 5.6.4), so a plain split would cut such a member in half.
// An unterminated quote swallows the rest of the field into one member.
// Members are returned untrimmed; empty ones are kept for the caller to skip.
void SplitOutsideQuotes(StringPiece field, StringPieceVector* members) {
  size_t start = 0;
  bool in_quotes = false;
  for (size_t i = 0; i < field.size(); ++i) {
    const char c = field[i];
    if (c == '"') {
      in_quotes = !in_quotes;
    } else if (c == ',' && !in_quotes) {
      members->push_back(field.substr(start, i - start));
      start = i + 1;
    }
  }
  members->push_back(field.substr(start));
}

// True, with the opaque tag in `*opaque`, for a WELL-FORMED entity-tag
// member: an optional `W/` and a quoted string with no quote inside it.  An
// unquoted or unterminated member is not a tag and never matches.
bool WellFormedEntityTag(StringPiece member, StringPiece* opaque) {
  TrimWhitespace(&member);
  if (member.size() >= 2 && (member[0] == 'W' || member[0] == 'w') &&
      member[1] == '/') {
    member.remove_prefix(2);
  }
  if (member.size() < 2 || member[0] != '"' ||
      member[member.size() - 1] != '"') {
    return false;
  }
  member.remove_prefix(1);
  member.remove_suffix(1);
  if (member.find('"') != StringPiece::npos) {
    return false;
  }
  *opaque = member;
  return true;
}

}  // namespace

bool ServeDerivedValidatorMatches(StringPiece if_none_match,
                                  StringPiece derived) {
  TrimWhitespace(&if_none_match);
  if (if_none_match.empty()) {
    return false;
  }
  // `*` as the whole field: a representation is being served, so the
  // condition is false and the answer is 304 (RFC 9110 13.1.2).  Before the
  // empty-validator return on purpose: an entry that carries no validator is
  // still a current representation.
  if (if_none_match == "*") {
    return true;
  }
  if (derived.empty()) {
    return false;
  }
  const StringPiece want = OpaqueTag(derived);
  if (want.empty()) {
    return false;
  }
  StringPieceVector members;
  SplitOutsideQuotes(if_none_match, &members);
  for (StringPiece member : members) {
    StringPiece opaque;
    if (WellFormedEntityTag(member, &opaque) && opaque == want) {
      return true;
    }
  }
  return false;
}

bool ServeRequestForcesRevalidation(StringPiece cache_control,
                                    StringPiece pragma) {
  return ClientAsksForReload(cache_control, pragma);
}

bool ServeOriginDateIsUnmodified(StringPiece if_modified_since,
                                 uint32_t origin_last_modified) {
  if (if_modified_since.empty() || origin_last_modified == 0) {
    return false;
  }
  int64 client_ms = 0;
  if (!ConvertStringToTime(if_modified_since, &client_ms)) {
    // RFC 9110: an unparseable `If-Modified-Since` is IGNORED, and ignoring
    // it means serving the response.  Never a 304 on a date we could not
    // read.
    return false;
  }
  // The stored stamp has one-second resolution and HTTP dates have no
  // sub-second component, so this is a whole-second comparison on both
  // sides.  Not-modified means the origin's last modification is at or
  // before what the client already has.
  return static_cast<int64>(origin_last_modified) <= client_ms / 1000;
}

DaemonServeReader::DaemonServeReader(const DaemonAbi* abi, void* cache)
    : abi_(abi), cache_(cache) {
  g_serve_readers_constructed.BarrierIncrement(1);
}

DaemonServeReader::~DaemonServeReader() { Release(); }

void DaemonServeReader::Release() {
  if (result_ != nullptr) {
    abi_->ReadFree(result_);
    result_ = nullptr;
  }
}

int DaemonServeReader::ReadBest(const DaemonServeRequest& request,
                                uint32_t mask) {
  Release();
  GoogleString url, hostname, scheme, site;
  request.url.CopyToString(&url);
  request.hostname.CopyToString(&hostname);
  request.scheme.CopyToString(&scheme);
  request.site.CopyToString(&site);
  const int status =
      abi_->CacheReadBestSite(cache_, url.c_str(), hostname.c_str(),
                              scheme.c_str(), site.c_str(), mask, &result_);
  if (status != kPsOk) {
    // The peer does not hand back a result it did not produce; make sure of
    // it rather than inherit the assumption.
    result_ = nullptr;
  }
  return status;
}

int DaemonServeReader::ReadById(const DaemonServeRequest& request,
                                uint8_t alternate_id) {
  Release();
  GoogleString url, hostname, scheme, site;
  request.url.CopyToString(&url);
  request.hostname.CopyToString(&hostname);
  request.scheme.CopyToString(&scheme);
  request.site.CopyToString(&site);
  const int status = abi_->CacheReadAlternateSite(
      cache_, url.c_str(), hostname.c_str(), scheme.c_str(), site.c_str(),
      alternate_id, &result_);
  if (status != kPsOk) {
    result_ = nullptr;
  }
  return status;
}

int DaemonServeReader::ProbeOriginalFlags(const DaemonServeRequest& request,
                                          uint8_t* flags, uint16_t* cc_flags) {
  *flags = 0;
  *cc_flags = 0;
  const int status = ReadById(request, kPsSentinelOriginal);
  if (status == kPsOk) {
    *flags = abi_->ReadFlags(result_);
    *cc_flags = abi_->ReadOriginCcFlags(result_);
  }
  // Released either way.  On the declined path nothing is served; otherwise
  // the selection below replaces the held result anyway, so holding it here
  // would only add a second lifetime rule to one member.  The byte is copied
  // out first precisely so that nothing later needs the result to still be
  // held to answer a question about the ORIGINAL.
  Release();
  return status;
}

int DaemonServeReader::RetryByExactId(const DaemonServeRequest& request,
                                      DaemonServeDecision* decision,
                                      bool uncoded_only) {
  // Two candidates, in preference order, both named from the SELECTION mask
  // so neither can land on a pre-compressed entry:
  //
  //   1. the request's own id -- the variant in the format this client
  //      advertised.  This is what an SVG variant outranked.
  //   2. the format-normalized id -- the original-format variant at this
  //      client's other axes, which an SVG variant also outranks.
  //
  // Each is checked against the same two disqualifies as the selection's
  // result, because a by-id read bypasses the peer's scoring entirely and is
  // therefore the one place an unservable entry could still arrive.
  //
  // AND NEITHER MAY BE A SENTINEL.  The selection read cannot hand one back
  // -- the peer's SELECTOR skips the sentinel space outright and scores a
  // stored sentinel id at zero, which is the guard ReadBest gets for free --
  // but this retry names ids locally and bypasses the selector entirely, so
  // the guard is ours: a selection mask carrying the reserved viewport
  // (bits 2-3 at 3, which no classifier produces today) would fold the
  // format-normalized candidate onto 0x0C, the durable original's id, and
  // the original would be served as kServeOptimized with `Vary: Accept` and
  // the wrong serve class.  Both candidates share the viewport field, so one
  // guard covers both: when it fires the retry names nothing and returns
  // not-found, and the request can still reach the durable original only
  // through the origin-mode read that names it honestly.
  //
  // WITH A CODING KEPT -- the switch on, and the request listing it -- the
  // same two ids follow AT IDENTITY.  A coded sibling at this client's
  // format may simply not exist (the worker writes it after the identity
  // copy, and not at all when its compression level is 0), while the
  // uncoded one is servable to every client: without these two, turning the
  // switch on would lose the variant to the durable original.  With the
  // coding at identity -- every reader whose switch is off -- the list is
  // exactly the two ids above, in that order.
  //
  // With a coding kept, NO ID IS ASKED FOR TWICE (at the original format
  // the first two coincide, and so do the last two), and with
  // `uncoded_only` -- the floor refused the selected coded copy for its
  // CLASS, which every sibling of this URL shares -- no coded id is asked
  // for at all.  An HTML request from a brotli client therefore costs one
  // by-id read, the uncoded copy's, and never more.  That read is new: with
  // the switch off the identity selection returns the uncoded copy
  // directly, while with it on the selection can return the coded HTML
  // sibling, which the floor refuses, so every HTML request from a browser
  // pays this one extra read.  A vectorized image pays up to three.
  uint8_t candidates[4];
  size_t count = 0;
  if (ServeTransferEncoding(decision->selection_mask) ==
      kPsTransferEncodingIdentity) {
    // Today's list, exactly.
    candidates[count++] = ServeAlternateIdForMask(decision->selection_mask);
    candidates[count++] = ServeAlternateIdForMask(
        ServeMaskWithOriginalFormat(decision->selection_mask));
  } else {
    const uint32_t uncoded =
        ServeMaskWithIdentityEncoding(decision->selection_mask);
    const uint32_t masks[] = {
        decision->selection_mask,
        ServeMaskWithOriginalFormat(decision->selection_mask),
        uncoded,
        ServeMaskWithOriginalFormat(uncoded),
    };
    for (uint32_t mask : masks) {
      if (uncoded_only &&
          ServeTransferEncoding(mask) != kPsTransferEncodingIdentity) {
        continue;
      }
      const uint8_t id = ServeAlternateIdForMask(mask);
      bool seen = false;
      for (size_t j = 0; j < count; ++j) {
        seen = seen || candidates[j] == id;
      }
      if (!seen) {
        candidates[count++] = id;
      }
    }
  }
  for (size_t i = 0; i < count; ++i) {
    const uint8_t id = candidates[i];
    if (ServeAlternateIdIsSentinel(id)) {
      continue;
    }
    if (ReadById(request, id) != kPsOk) {
      continue;
    }
    const uint32_t stored_mask = abi_->ReadMask(result_);
    if (ServeEncodingIsServable(stored_mask, decision->selection_mask,
                                abi_->ReadContentType(result_),
                                serve_stored_encodings_) &&
        ServeFormatIsAdvertised(decision->client_mask, stored_mask)) {
      return kPsOk;
    }
    Release();
  }
  return kPsErrNotFound;
}

void DaemonServeReader::Compose(const DaemonServeRequest& request,
                                int64 now_seconds, bool negotiated,
                                uint8_t original_flags,
                                DaemonServeDecision* decision) {
  const uint32_t stored_mask = abi_->ReadMask(result_);
  const uint8_t stored_flags = abi_->ReadFlags(result_);
  const int content_type = abi_->ReadContentType(result_);

  if (content_type == kPsContentHtml) {
    // The daemon serves no HTML on these ports; the classic chain rewrites
    // this document.  The entry exists and is being declined on purpose,
    // which is the peer's original-declined class.
    decision->ps_content_type = content_type;
    decision->verdict = DaemonServeVerdict::kFallThrough;
    decision->reason = daemon_serve_reason::kHtmlClassicChain;
    decision->serve_class = kPsServeClassOriginalDeclined;
    return;
  }

  decision->selected = true;
  decision->stored_mask = stored_mask;
  // The label for the bytes, from the entry, never from the request.
  decision->content_encoding = ServeContentEncodingToken(stored_mask);
  decision->stored_flags = stored_flags;
  decision->alternate_id = ServeAlternateIdForMask(stored_mask);
  decision->worker_processed = abi_->ReadIsWorkerProcessed(result_) != 0;
  decision->origin_content_length = abi_->ReadOriginContentLength(result_);
  decision->encoded_origin_known =
      abi_->ReadEncodedOriginLength(result_, &decision->encoded_origin_length);
  if (!decision->encoded_origin_known) decision->encoded_origin_length = 0;
  decision->ps_content_type = content_type;

  const char* origin_ct = abi_->ReadOriginContentType(result_);
  if (origin_ct != nullptr) {
    decision->content_type.assign(origin_ct);
  }
  decision->origin_last_modified = abi_->ReadOriginLastModified(result_);

  // ---- an admin purge that covers the entry ----------------------------
  // Before the body is read: an entry stored at or before a purge of its URL,
  // or of everything, is not served, whether it is an optimized copy or the
  // durable original.  The optimizer can write a copy after the purge removed
  // the URL, and a copy carries the stamp of the original it was built from,
  // so this is what keeps a purged URL from being served again.  The same
  // fall-through as an entry past its lifetime, without its expiry mark.
  // Read once, here, for this check and for the freshness below: a reader
  // with a fence makes the same library calls as one without.
  const uint32_t inserted_at = abi_->ReadCacheInsertedAt(result_);
  if (purge_fence_ != nullptr &&
      purge_fence_->Covers(request.site, request.scheme, request.hostname,
                           request.url, inserted_at)) {
    decision->verdict = DaemonServeVerdict::kFallThrough;
    decision->reason = daemon_serve_reason::kPurged;
    decision->serve_class = kPsServeClassOriginalPending;
    decision->selected = false;
    decision->content_encoding = StringPiece();
    decision->body = StringPiece();
    decision->stale_variant_expired_by_age = false;
    return;
  }

  const uint8_t* data = nullptr;
  size_t length = 0;
  if (abi_->ReadContent(result_, &data, &length) != kPsOk || data == nullptr) {
    decision->verdict = DaemonServeVerdict::kFallThrough;
    decision->reason = daemon_serve_reason::kReadFailed;
    decision->serve_class = kPsServeClassOriginalPending;
    decision->selected = false;
    decision->content_encoding = StringPiece();
    return;
  }
  decision->body = StringPiece(reinterpret_cast<const char*>(data), length);

  // ---- the emitted media type, which has to describe the BYTES ---------
  //
  // Taken from the served bytes and NOT from the mask's format field: that
  // field names the slot a variant was derived for, and the peer fills a
  // converted-format slot with the ORIGINAL bytes when the conversion does
  // not pay.  See ServeMediaTypeForServedBytes.  Where the bytes are not a
  // format this module can name, the helper says nothing and the origin's
  // field -- assigned above -- stands.
  const StringPiece served_media_type =
      ServeMediaTypeForServedBytes(content_type, decision->body);
  if (!served_media_type.empty()) {
    served_media_type.CopyToString(&decision->content_type);
  }

  // ---- the origin's freshness, answered by the peer -------------------
  PsFreshnessInput freshness_input;
  memset(&freshness_input, 0, sizeof(freshness_input));
  freshness_input.struct_size = sizeof(freshness_input);
  freshness_input.now_seconds = ClampToUint32(now_seconds);
  freshness_input.cache_inserted_at = inserted_at;
  freshness_input.origin_max_age = abi_->ReadOriginMaxAge(result_);
  freshness_input.origin_s_maxage = abi_->ReadOriginSMaxAge(result_);
  freshness_input.content_type = content_type;
  // SHARED, and never the other value.  The volume is written by the
  // optimizer and read by every request that reaches this server, so it is a
  // shared cache by definition -- and shared is also the peer's own zero and
  // its fail-safe direction: a shared cache that believed it was private
  // would ignore `s-maxage` and would reuse an origin's `private` response
  // for the next user.
  freshness_input.cache_scope = kPsCacheScopeShared;
  // The client's reload directives, read by the arm (not by the ports) and
  // only when IgnoreClientDirectives leaves reload-files out.
  ClientDirectiveFacts client;
  client.cache_control = request.cache_control;
  client.pragma = request.pragma;
  const ClientDirectiveVerdict client_verdict =
      DecideClientDirectives(client, ignored_client_directives_);
  freshness_input.force_revalidate = client_verdict.reload ? 1 : 0;
  freshness_input.origin_cc_flags = abi_->ReadOriginCcFlags(result_);

  PsFreshnessResult freshness;
  memset(&freshness, 0, sizeof(freshness));
  freshness.struct_size = sizeof(freshness);
  if (abi_->EvaluateFreshness(&freshness_input, nullptr, &freshness) != kPsOk ||
      freshness.verdict != kPsFreshnessFresh) {
    // Do not serve.  Falling through goes to the origin, which IS the
    // revalidation -- and a failure to evaluate is treated the same way,
    // because an unevaluated entry is one whose lifetime is unknown.
    //
    // FAIL CLOSED: FRESH is the only verdict that positively allows the
    // stored copy to be reused.  Every other value falls through -- the
    // revalidate verdict, the retired stale-serve value, the peer's
    // serve-with-no-cache verdict (an entry the peer found no storable
    // lifetime for: `no-store`, a shared-cache `private`, a silent HTML
    // origin), and any value a newer peer may add.  Serving on an
    // unrecognised verdict would let a verdict this module does not
    // understand reuse bytes nobody confirmed may be reused.
    decision->verdict = DaemonServeVerdict::kFallThrough;
    decision->reason = daemon_serve_reason::kNeedsRevalidation;
    decision->serve_class = kPsServeClassOriginalPending;
    decision->selected = false;
    decision->content_encoding = StringPiece();
    decision->body = StringPiece();
    // GENUINE AGE-BASED EXPIRY OF A SELECTED VARIANT, and only that, is
    // marked for the seam: the verdict alone is not enough, because the same
    // two verdicts are also reached by a client force-revalidate and by
    // origin `no-cache` content, and neither of those means the stored
    // variants are outdated.  The peer's evaluator draws exactly that
    // distinction in `expired_by_age` (guaranteed false on both -- pinned in
    // daemon_serve_arm_test.cc), so the flag is the verdict AND the expiry
    // AND the negotiated path.  A durable-original decline (negotiated ==
    // false) never carries it: an original-only entry has no variant set to
    // purge, and its fall-through converges by the ordinary
    // record -> notify path.  On an evaluation FAILURE the zeroed result
    // keeps the flag clear, which is the safe direction: an entry whose
    // lifetime is unknown is not evidence the variant set is stale.  What
    // the seam does with the flag, and the split-brain it heals, is
    // documented on the field and on DaemonServeOriginRefreshedNotify.
    // Not for a request carrying Origin either: the record arm stores none of
    // those, so the refresh would drop variants that nothing records again.
    decision->stale_variant_expired_by_age =
        negotiated && !decision->vary_origin && freshness.expired_by_age != 0 &&
        (freshness.verdict == kPsFreshnessRevalidate ||
         freshness.verdict == kPsFreshnessStaleServeRetired);
    return;
  }

  decision->client_reload_ignored = client_verdict.reload_ignored;

  // ---- the emitted Cache-Control, built by the peer -------------------
  PsCacheControlInput cc_input;
  memset(&cc_input, 0, sizeof(cc_input));
  cc_input.struct_size = sizeof(cc_input);
  // SAFE, which is what makes SWR synthesis structurally impossible here
  // rather than merely not asked for: the aggressive mode is the only one
  // that may synthesize `stale-while-revalidate`, and a synthesized SWR
  // emitted from an origin authorises downstream staleness the origin never
  // permitted.
  cc_input.mode = kPsCacheModeSafe;
  cc_input.cache_scope = kPsCacheScopeShared;
  cc_input.effective_max_age = freshness.effective_max_age;
  cc_input.origin_max_age = freshness_input.origin_max_age;
  // AN IMAGE MADE FOR ANOTHER DEVICE IS A STAND-IN, not this client's answer,
  // so a cache downstream may not keep it for the entry's whole lifetime: it
  // would go on handing it out long after the client's own variant is written.
  // The bytes are stored under this client's `Vary` key, so `Vary` cannot help.
  // Both fields are capped because the peer emits `origin_max_age` as `max-age`
  // beside `s-maxage` when the origin sent one.  `Age` stays truthful: a cache
  // that honors it treats an old entry's stand-in as stale on arrival, which
  // is the safe direction.  The format axis is left out: the bytes are the
  // same picture, and a format the worker never produces would otherwise
  // shorten the lifetime for every client asking for it.
  if (negotiated && content_type == kPsContentImage &&
      ServeMaskWithOriginalFormat(
          ServeMaskWithIdentityEncoding(decision->stored_mask)) !=
          ServeMaskWithOriginalFormat(
              ServeMaskWithIdentityEncoding(decision->selection_mask))) {
    decision->device_fallback_lifetime = true;
    cc_input.effective_max_age =
        std::min(cc_input.effective_max_age, kServeDeviceFallbackMaxAgeSeconds);
    cc_input.origin_max_age =
        std::min(cc_input.origin_max_age, kServeDeviceFallbackMaxAgeSeconds);
  }
  cc_input.content_type = content_type;
  cc_input.origin_cc_flags = freshness_input.origin_cc_flags;
  cc_input.synthesize_swr = 0;
  // FIDELITY, not storage permission.  An origin that said `no-cache` wants
  // every use revalidated; dropping the directive turns that resource into
  // one freely reusable for the whole of max-age, downstream, with nothing
  // to notice.  The fix-headers filter that would otherwise have shortened
  // the downstream lifetime is deliberately not attached on this substrate,
  // so nothing else is going to put this back.
  cc_input.relay_origin_no_cache = 1;
  // The response IS stored here, so the origin's storage restrictions are
  // not being passed through unstored; forwarding them would tell the next
  // cache in the chain not to keep what this one just kept.
  cc_input.forward_origin_restrictions = 0;

  char cc_buffer[kPsCacheControlBufferBytes];
  size_t cc_length = 0;
  if (abi_->BuildCacheControl(&cc_input, cc_buffer, sizeof(cc_buffer),
                              &cc_length, nullptr) == kPsOk &&
      cc_length > 0 && cc_length <= sizeof(cc_buffer)) {
    decision->cache_control.assign(cc_buffer, cc_length);
  }

  // ---- the response's validator ----------------------------------------
  const char* origin_etag = abi_->ReadOriginEtag(result_);
  const StringPiece origin_etag_text =
      origin_etag == nullptr ? StringPiece() : StringPiece(origin_etag);
  if (!negotiated && decision->content_encoding.empty()) {
    // THE ORIGIN PLANE.  This serve emits the origin's own bytes, so it
    // carries the origin's own validator: a client that first got the
    // response from the origin (a fall-through) now revalidates against it
    // with a 304, and `W/"ps-` again means optimizer output.  Kept off a
    // coded original (defensive: the by-id original is identity today) and
    // off every optimized serve, whose bytes the origin's tag does not
    // describe.
    decision->etag = ServeOriginPlaneETag(origin_etag_text);
  } else {
    decision->etag = ServeDerivedETag(
        stored_mask, stored_flags, abi_->ReadOriginHtmlHash(result_),
        origin_etag_text, decision->origin_last_modified, length);
  }
  decision->age_seconds = freshness.age_seconds;
  decision->not_modified =
      ServeDerivedValidatorMatches(request.if_none_match, decision->etag);
  // The ORIGIN-plane conditional, asked only where this arm is emitting the
  // origin's own `Last-Modified` -- which is the durable-original serve, the
  // one case `negotiated` is false for.  Asking it on an optimized variant
  // would answer 304 over a validator that response does not carry.
  //
  // Ignored whenever the request carries `If-None-Match` (RFC 9110 13.1.3):
  // the tag has already decided, and a date that says "unmodified" must not
  // override a tag that says "changed".
  if (!negotiated && !decision->not_modified && request.if_none_match.empty() &&
      ServeOriginDateIsUnmodified(request.if_modified_since,
                                  decision->origin_last_modified)) {
    decision->not_modified = true;
  }

  // ---- the Vary biconditional -----------------------------------------
  //
  // Clause (i): THIS ARM chose the bytes from the client's `Accept`.  The
  // only field of the capability mask `Accept` moves is the image-format
  // one, and the peer's variants for a non-image entry carry the original
  // format by construction -- so for anything but an image, a different
  // `Accept` could not have produced different bytes.  A durable-original
  // serve is never clause (i): no variant selection happened.
  //
  // Clause (ii): the ORIGIN negotiates on `Accept` itself, recorded on the
  // entry at store time.  Omitting it is the composed-negotiation defect:
  // the stored bytes are whichever representation the FIRST requester's
  // `Accept` elicited, and without the header every cache downstream serves
  // that one copy to every client, under one key.
  //
  // THIS CLAUSE IS WHY `Accept` IS A HANDLED `Vary` AXIS in the record arm's
  // reproducible set, and the two must move together.  The origin's
  // `Vary: Accept` is not dropped by serving from the entry -- it is put back
  // here, off the marker the record arm stored on the DURABLE ORIGINAL, on
  // every serve of the URL and not only on the ones that serve that original.
  // That is what makes the response reproducible on this axis.  Narrow
  // kHandledVaryTokens again and every `Accept`-negotiating origin is marked
  // at record time and declined before this line is ever reached, which would
  // make this clause dead code and the 1.7 stamping obligation pointless.
  decision->vary_accept_negotiated =
      negotiated && content_type == kPsContentImage;
  // The same selection read every header of kPsImageSelectionVary; see the
  // field.
  //
  // THE IMAGE-SELECTION `Vary` FOLLOWS THE URL, NOT THE BYTES SENT.  Every
  // image URL is negotiable: a variant for another client may appear at any
  // time, and a shared cache that stored the original under a key that
  // ignores these headers would keep handing it out after the variants
  // exist.  So an image answered with its durable original -- no variant
  // exists yet, or none is selectable for this request -- states the same
  // set as one answered with a variant.
  decision->vary_image_selection =
      decision->vary_accept_negotiated || content_type == kPsContentImage;
  // OFF THE DURABLE ORIGINAL'S BYTE, NOT THE SERVED ENTRY'S.  This is the
  // origin's statement about the URL, and it lives only on the entry the
  // writer stamped: an optimizer-produced variant carries a clear flags byte
  // by construction.  Reading it from `stored_flags` -- the entry being
  // served -- is right on a durable-original serve and silently wrong on an
  // optimized one, which is the composed-negotiation defect this clause
  // exists to prevent, reintroduced one level down.  It bit exactly that way:
  // a non-image entry whose origin sent `Vary: Accept` served its optimized
  // variant with the header gone, on the class the record arm admits BECAUSE
  // this clause puts the header back.
  decision->vary_accept_origin_declared =
      (original_flags & kPsFlagOriginVariesAccept) != 0;
  decision->emit_vary_accept =
      decision->vary_accept_negotiated || decision->vary_accept_origin_declared;
}

DaemonServeDecision DaemonServeReader::Serve(const DaemonServeRequest& request,
                                             int64 now_seconds) {
  DaemonServeDecision decision;

  if (abi_ == nullptr || cache_ == nullptr) {
    decision.reason = daemon_serve_reason::kSubstrateUnavailable;
    decision.serve_class = kPsServeClassOriginalSkew;
    return decision;
  }

  // The site, before any read: an entry is served only under the site that
  // admitted the request, and without one there is no keyspace to read.
  if (!IsSiteId(request.site)) {
    decision.reason = daemon_serve_reason::kNoSiteId;
    return decision;
  }

  // The same two URL restrictions the record arm applies, in the same order
  // and for the same reasons.  Asked here rather than assumed from the
  // record side: a request can reach this arm for a URL nothing recorded.
  if (IsRewrittenUrlShape(request.url)) {
    decision.reason = daemon_serve_reason::kRewrittenUrlShape;
    return decision;
  }
  if (!UrlIsKeySafe(request.url)) {
    decision.reason = daemon_serve_reason::kUrlNotKeySafe;
    return decision;
  }

  // ---- rule 6: the origin sent something this substrate cannot put back ---
  //
  // ASKED BEFORE ANYTHING IS SELECTED, and of the durable original alone.  A
  // marked URL is declined whichever class would have answered it: the
  // optimized variant is precisely the thing that would have been served with
  // the origin's other headers missing, and the durable original would be
  // served with them missing too.  So the substrate declines and the request
  // goes out by the plain, non-in-place path -- rule 6's ruled destination,
  // and exactly what a server with no daemon would do.
  //
  // The reason is its own, not folded into `no-entry`: see the constant.
  //
  // The probe's STATUS is kept and reused below, so a key with no durable
  // original pays for this read instead of paying for a second one later --
  // the extra read is confined to the path that ends up serving the original,
  // which is the one place the entry is genuinely read twice (the selection
  // in between replaces whatever result is held).
  //
  // The byte it hands back is ALSO what clause (ii) of the `Vary`
  // biconditional is answered from on the NEGOTIATED (optimized variant)
  // path, further down -- see Compose; that is the only original byte that
  // path has.  On the durable-original serve the original is read again and
  // the served entry's own byte is used instead.  Both statements belong to
  // the durable original and neither can be read off an optimized variant.
  uint8_t original_flags = 0;
  uint16_t original_cc_flags = 0;
  int original_status =
      ProbeOriginalFlags(request, &original_flags, &original_cc_flags);
  // A PROBE ERROR IS RESTRICTIONS UNKNOWN, NOT NONE.  Only the two statuses
  // that carry an answer are taken as one: found hands back the byte, and
  // not found says the URL was never recorded so there is nothing to drop.
  // Every other status -- busy while the original is re-recorded, an I/O
  // error, a corrupted entry, a closed volume -- leaves both questions this
  // read answers UNANSWERED, and the zeroed byte it leaves behind is not
  // "no restrictions", it is what no restrictions looks like.  Serving on
  // it is the variant leg of a marked URL going out without the origin's
  // other headers and without its `Vary: Accept`, with a full lifetime --
  // the exact response rule 6 exists to prevent, delivered by the error
  // path.  So the request falls through to the origin exactly as a miss
  // does, in the read-failure class: not cold (the volume was not empty)
  // and not declined (nothing was refused on purpose -- the substrate
  // could not answer).
  if (original_status != kPsOk && original_status != kPsErrNotFound) {
    decision.reason = daemon_serve_reason::kReadFailed;
    decision.serve_class = kPsServeClassOriginalPending;
    return decision;
  }
  if ((original_flags & kPsFlagOriginHeadersNotReproducible) != 0) {
    decision.reason = daemon_serve_reason::kOriginHeadersNotReproducible;
    // The entry EXISTS and is being declined, which is the peer's
    // original-declined class.  Reporting it as cold or pending would put a
    // deliberate refusal in a bucket that means "nothing to serve yet".
    decision.serve_class = kPsServeClassOriginalDeclined;
    return decision;
  }

  // ---- a cross-origin CORS request ----------------------------------------
  //
  // Whatever this arm would serve carries no Access-Control-Allow-Origin: an
  // origin that sent one has its durable original marked above.  An origin
  // that sends it only to requests carrying Origin leaves the entry clean,
  // and a web font or crossorigin script answered from it would be blocked
  // by the browser.  So such a request goes out by the plain path, where
  // the server answers it with its own CORS headers.
  //
  // A request to the page's own origin carries Origin too, in browsers that
  // send it with every module script, web font and crossorigin element.  The
  // browser does no CORS check on that answer, so it is served, and says that
  // it varies on Origin (see DaemonServeDecision::vary_origin).
  if (cors_guard_ && !request.origin.empty()) {
    if (!RequestIsSameOrigin(request.scheme, request.hostname, request.origin,
                             request.sec_fetch_site)) {
      decision.reason = daemon_serve_reason::kCorsRequest;
      if (original_status == kPsOk) {
        decision.serve_class = kPsServeClassOriginalDeclined;
      }
      return decision;
    }
    decision.vary_origin = true;
  }

  // THE CAPABILITY MASK IS THE PEER'S ANSWER OVER THIS REQUEST'S HEADERS.
  // Five request fields in (the fifth, the density hint, applied by the
  // peer's rule on top of its classifier), one mask out, and nothing else reaches it -- no
  // configuration value, no options signature, no server state.  That is
  // what makes the entry this arm selects a function of the request alone,
  // which is the only thing the shared cache's key can express.
  GoogleString accept, user_agent, save_data, accept_encoding;
  decision.client_mask = ApplySecChDprHint(
      abi_->Classify(CStrOrNull(request.accept, &accept),
                     CStrOrNull(request.user_agent, &user_agent),
                     CStrOrNull(request.save_data, &save_data),
                     CStrOrNull(request.accept_encoding, &accept_encoding)),
      request.sec_ch_dpr);

  // THE MASK THE READ IS TAKEN AT.  With this reader's switch off -- the
  // default, and every port's behaviour until its operator turns the
  // directive on -- it is the classifier's answer with the transfer-encoding
  // field normalized to identity: see ServeMaskWithIdentityEncoding for why
  // that is a correctness fix and not a preference.  With the switch on, the
  // classifier's coding is kept when the request lists it plainly, and the
  // peer then returns the stored coded sibling when there is one and the
  // identity sibling when there is not.  See ServeSelectionMask.
  decision.selection_mask = ServeSelectionMask(
      decision.client_mask, request.accept_encoding, serve_stored_encodings_);

  // ---- variant selection ------------------------------------------------
  // An origin that says `Cache-Control: no-transform` gets its own bytes sent
  // (RFC 9111 section 5.2.2.6).  Variants can still be stored under the key:
  // the origin may have added the directive after they were made.  So none is
  // looked for, and the request is answered with the durable original.
  // Nor for a file that a page names with an integrity hash.
  int status =
      original_only_ || (original_cc_flags & kPsCcOriginNoTransform) != 0
          ? kPsErrNotFound
          : ReadBest(request, decision.selection_mask);
  if (status == kPsOk) {
    const uint32_t stored_mask = abi_->ReadMask(result_);
    const int stored_content_type = abi_->ReadContentType(result_);
    if (!ServeEncodingIsServable(stored_mask, decision.selection_mask,
                                 stored_content_type,
                                 serve_stored_encodings_)) {
      // A FLOOR, not the working path.  With the selection mask normalized
      // to identity the peer hard-disqualifies every non-identity variant
      // itself, so reaching here means the peer returned something its own
      // scoring rule says it should not have.  Refuse rather than trust it:
      // emitting pre-compressed bytes the seam will not label produces a
      // response no client can decode.  The by-id retries below use the
      // normalized mask too, so they cannot land back here.  With the switch
      // on it is also where a coded copy of a class this arm serves uncoded
      // (HTML), or a coded image outside the original-format slot, is
      // refused, and the retry then reaches its identity sibling.
      Release();
      decision.reason = daemon_serve_reason::kEncodingNotServable;
      decision.serve_class = kPsServeClassOriginalPending;
      // A coded copy refused for its CLASS has no coded sibling this arm
      // would serve either: ask for the uncoded ones only.
      status = RetryByExactId(request, &decision,
                              !ServeEncodedContentClass(stored_content_type));
    } else if (!ServeFormatIsAdvertised(decision.client_mask, stored_mask)) {
      // THE REFUSAL, AND THE RECOVERY IT OWES.
      //
      // Among ordinary variants the refusal costs nothing at the pinned peer
      // and cannot even be reached by them: a format-EXACT variant scores at
      // least 1000 while a mismatched raster format is hard-disqualified to
      // 0, so the selection returns the compatible one when it exists and
      // returns nothing at all when it does not.  Against those families this
      // branch is defense in depth against a scorer that is not published
      // contract -- see ServeFormatIsAdvertised.
      //
      // kSvg IS THE REGIME THAT MAKES THE RETRY NECESSARY.  The peer awards a
      // stored SVG variant +1200 regardless of the client's format, plus the
      // viewport, density and Save-Data bonuses unconditionally -- roughly
      // 1400 -- so on a vectorized URL the SVG variant outranks the WebP and
      // AVIF siblings that are sitting right beside it and perfectly
      // servable.  Refusing with no recovery would make EVERY optimized
      // variant of that URL unreachable.  So the arm asks for what it wants
      // by name: the request's own id first, then its format-normalized one.
      Release();
      decision.reason = daemon_serve_reason::kNoCompatibleVariant;
      decision.serve_class = kPsServeClassOriginalPending;
      status = RetryByExactId(request, &decision);
    }
  }

  if (status == kPsOk) {
    Compose(request, now_seconds, true /* negotiated */, original_flags,
            &decision);
    if (decision.selected) {
      decision.verdict = DaemonServeVerdict::kServeOptimized;
      decision.reason = daemon_serve_reason::kOptimizedVariant;
      decision.serve_class = kPsServeClassOptimized;
      // A FALLBACK HIT IS A SERVE, and it is answered here rather than
      // declined: the stored variant is one this client can decode, it is
      // merely not the one this client's mask names.  The comparison is
      // against the mask the read was taken at -- see the field's comment
      // for why `client_mask` would name the wrong axis -- with ONE field
      // excluded, on both sides, for content the field does not describe:
      // the image-format field says nothing about a stylesheet or script,
      // while a browser's selection mask carries an image format, so
      // comparing the field for non-image content classes every stylesheet
      // and script serve as a permanent mismatch and re-notifies the worker
      // for ever.  Viewport, density and Save-Data stay in the comparison
      // for every class; that convergence is the point of the re-notify.
      // THE CODING AXIS IS OUT OF THE COMPARISON TOO, on both sides: the
      // worker writes the coded siblings of every variant itself, so a
      // client served the uncoded copy because no coded one exists yet is
      // not a fallback, and asking for one on every request would be
      // permanent traffic.  With the switch off both sides are identity
      // already and this changes nothing.
      const bool format_is_a_fact = decision.ps_content_type == kPsContentImage;
      const uint32_t stored_for_comparison = ServeMaskWithIdentityEncoding(
          format_is_a_fact ? decision.stored_mask
                           : ServeMaskWithOriginalFormat(decision.stored_mask));
      const uint32_t selected_for_comparison = ServeMaskWithIdentityEncoding(
          format_is_a_fact
              ? decision.selection_mask
              : ServeMaskWithOriginalFormat(decision.selection_mask));
      decision.fallback_hit = stored_for_comparison != selected_for_comparison;
    }
    return decision;
  }

  // ---- origin mode: the durable original, BY ID ------------------------
  //
  // THE TRAP THIS AVOIDS.  `ps_cache_read_best` can never return the
  // durable-originals class: the peer's selector skips it unconditionally
  // and by design, so that the original never competes with the optimized
  // variants.  A serving path that reached for the original through the
  // selector would find nothing, for every URL this module recorded, and
  // would read as a substrate with no entries rather than as a selector
  // doing what its own header says it does.  The class is read by exact id,
  // which is the read the peer blesses for it.
  //
  // The rule-6 probe above already asked this question and its answer is
  // reused: a key it found nothing under is not asked again, and one it DID
  // find is re-read because the selection in between released the result.
  //
  // The served entry's OWN flags byte decides rule 6 and clause (ii) of the
  // `Vary` biconditional on this path, not the probe's: the original may have
  // been re-recorded between the two reads, and the bytes sent are the second
  // read's.  Rule 6 is therefore asked again of the re-read entry.
  uint8_t served_original_flags = original_flags;
  // No variant of any kind was found for this key: the selection and the
  // by-id retries refused nothing (a refusal sets its own reason).  This is
  // an original-only family, as opposed to one whose variants exist but are
  // not selectable for this request.
  const bool family_has_no_variants =
      status == kPsErrNotFound && !decision.selected &&
      decision.reason == daemon_serve_reason::kNoEntry;
  if (original_status == kPsOk) {
    original_status = ReadById(request, kPsSentinelOriginal);
    if (original_status == kPsOk) {
      served_original_flags = abi_->ReadFlags(result_);
      if ((served_original_flags & kPsFlagOriginHeadersNotReproducible) != 0) {
        Release();
        decision.reason = daemon_serve_reason::kOriginHeadersNotReproducible;
        decision.serve_class = kPsServeClassOriginalDeclined;
        return decision;
      }
    }
  }
  if (original_status != kPsOk) {
    if (!decision.selected &&
        decision.reason == daemon_serve_reason::kNoEntry) {
      // Nothing of any class under this key.  Distinguished from "entries
      // exist but none is usable", which the branches above already set.
      decision.serve_class = original_status == kPsErrNotFound
                                 ? kPsServeClassOriginalCold
                                 : kPsServeClassOriginalPending;
      decision.reason = original_status == kPsErrNotFound
                            ? daemon_serve_reason::kNoEntry
                            : daemon_serve_reason::kReadFailed;
    }
    return decision;
  }

  Compose(request, now_seconds, false /* negotiated */, served_original_flags,
          &decision);
  if (decision.selected) {
    decision.verdict = DaemonServeVerdict::kServeOriginal;
    decision.reason = daemon_serve_reason::kDurableOriginal;
    // ORIGIN BYTES, not an optimized serve.  The entry exists and no
    // acceptable alternate does, which is exactly the class the peer
    // publishes for it -- reporting it as OPTIMIZED would make the
    // partition say this substrate optimized something it did not.
    decision.serve_class = kPsServeClassOriginalPending;
    // Nothing is due for a no-transform original, so nobody is asked: any
    // notification makes the worker optimize the URL.  Read off the served
    // entry, which may have been recorded again since the probe.
    if (original_only_ ||
        (abi_->ReadOriginCcFlags(result_) & kPsCcOriginNoTransform) != 0) {
      return decision;
    }
    // The one durable-original serve that needs someone to ask again: see
    // the field.  A reader with no limiter never looks.
    bool no_worker_copy_seen = false;
    decision.lost_optimized_copy =
        LostOptimizedCopy(request, decision, now_seconds, &no_worker_copy_seen);
    // A stylesheet or script is original-only only when the gzip look ran and
    // found no optimizer-written copy: with one (already-minimal content,
    // whose identity lookup disqualifies the compressed copies) the worker
    // has finished with the URL.  Other classes have no such evidence.
    const bool css_or_js = decision.ps_content_type == kPsContentCss ||
                           decision.ps_content_type == kPsContentJs;
    if (family_has_no_variants && !decision.lost_optimized_copy &&
        (!css_or_js || no_worker_copy_seen || heal_limiter_ == nullptr)) {
      decision.original_only_family = true;
      // The record-time notification is lost when the worker is down, and
      // an exact hit on the original never re-notifies.  Ask again, at most
      // once per URL per window.  A flagged lost copy is a different state
      // with its own ask and is excluded above.
      decision.renotify_original_only =
          heal_limiter_ != nullptr && !decision.vary_accept_origin_declared &&
          heal_limiter_->AdmitAskKey(
              heal_limiter_->UrlKey(request.site, request.scheme,
                                    request.hostname, request.url),
              now_seconds);
    }
  }
  return decision;
}

DaemonServeStats::DaemonServeStats(const DaemonAbi* abi, StringPiece cache_path)
    : abi_(abi), cache_path_(cache_path.data(), cache_path.size()) {}

DaemonServeStats::~DaemonServeStats() {
  if (handle_ != nullptr) {
    abi_->ServeStatsClose(handle_);
    handle_ = nullptr;
  }
}

void DaemonServeStats::Record(int serve_class) {
  if (abi_ == nullptr || cache_path_.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!EnsureOpenLocked()) {
    return;
  }
  // kPsServeFlagNone always: the peer's flag on this call reports a FRONT
  // END's own cooldown or dedup having suppressed a request it would
  // otherwise have made, and this arm has no such cooldown to report.  Back
  // pressure is observe-only at this revision and nothing here branches on
  // it.
  abi_->ServeStatsRecordServeClass(handle_, serve_class, kPsServeFlagNone);
}

void DaemonServeStats::RecordHit(int content_type, uint64_t original_bytes,
                                 uint64_t optimized_bytes, uint32_t mask) {
  if (abi_ == nullptr || cache_path_.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!EnsureOpenLocked()) {
    return;
  }
  abi_->ServeStatsRecordHit(handle_, content_type, original_bytes,
                            optimized_bytes, mask);
}

void DaemonServeStats::RecordHit(int content_type, uint64_t original_bytes,
                                 uint64_t optimized_bytes, uint32_t mask,
                                 StringPiece host) {
  if (abi_ == nullptr || cache_path_.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!EnsureOpenLocked()) {
    return;
  }
  // The host-aware recorder where the optimizer has one; otherwise -- an
  // empty host, or an optimizer from before per-host serve savings -- the
  // hit is recorded exactly as the host-less form records it.  Never both.
  if (!host.empty() &&
      abi_->ServeStatsRecordHitForHost(handle_, content_type, original_bytes,
                                       optimized_bytes, mask, host)) {
    return;
  }
  abi_->ServeStatsRecordHit(handle_, content_type, original_bytes,
                            optimized_bytes, mask);
}

void DaemonServeStats::RecordHitSplit(int content_type, uint64_t original_bytes,
                                      uint64_t encoded_origin_bytes,
                                      uint64_t optimized_bytes, uint32_t mask,
                                      StringPiece host) {
  if (abi_ == nullptr || cache_path_.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!EnsureOpenLocked()) {
    return;
  }
  // The split recorder where the optimizer has one; otherwise the recording
  // is the host form's, never both.
  if (abi_->ServeStatsRecordHitSplit(handle_, content_type, original_bytes,
                                     encoded_origin_bytes, optimized_bytes,
                                     mask, host)) {
    return;
  }
  if (!host.empty() &&
      abi_->ServeStatsRecordHitForHost(handle_, content_type, original_bytes,
                                       optimized_bytes, mask, host)) {
    return;
  }
  abi_->ServeStatsRecordHit(handle_, content_type, original_bytes,
                            optimized_bytes, mask);
}

bool DaemonServeStats::EnsureOpenLocked() {
  if (handle_ == nullptr) {
    if (attempted_ && ++since_attempt_ < kReopenInterval) {
      return false;
    }
    attempted_ = true;
    since_attempt_ = 0;
    if (abi_->ServeStatsOpen(cache_path_.c_str(), &handle_) != kPsOk) {
      handle_ = nullptr;
      return false;
    }
  }
  return true;
}

namespace {

// The body the two factories share, so they cannot drift: the handle is the
// only thing they obtain differently.  A reader is built only against a
// handle this process holds and a bound library.
DaemonServeReader* MakeDaemonServeReaderWithHandle(DaemonAdapter* adapter,
                                                   void* cache) {
  // Both callers have already checked `adapter` and its health.
  if (cache == nullptr || adapter->abi() == nullptr) {
    return nullptr;
  }
  return new DaemonServeReader(adapter->abi(), cache);
}

}  // namespace

DaemonServeReader* MakeDaemonServeReaderIfReady(DaemonAdapter* adapter) {
  if (adapter == nullptr || adapter->health() != DaemonHealth::kReady) {
    return nullptr;
  }
  // Asked for BEFORE the reader exists, not after: the volume handle is what
  // makes a reader able to answer at all, and one built without it would
  // classify every request as a cold cache.
  return MakeDaemonServeReaderWithHandle(adapter,
                                         adapter->RecordCacheForRequest());
}

DaemonServeReader* MakeDaemonServeReaderIfOpen(DaemonAdapter* adapter) {
  if (adapter == nullptr || adapter->health() != DaemonHealth::kReady) {
    return nullptr;
  }
  // The same question, answered without the open: nullptr whenever this
  // process has no handle yet, and nothing is waited on or logged for it.
  return MakeDaemonServeReaderWithHandle(adapter, adapter->RecordCacheIfOpen());
}

bool DaemonServeFallbackRenotify(const DaemonAbi& abi, StringPiece socket_path,
                                 const DaemonServeRequest& request,
                                 const DaemonServeDecision& decision,
                                 StringPiece option_context,
                                 StringPiece option_signature,
                                 Variable* notified, Variable* notify_failed) {
  // Fallback serves only: an exact serve means the family already holds this
  // client's variant, and anything that was not an optimized serve has the
  // miss -> record -> notify path to converge on.
  if (decision.verdict != DaemonServeVerdict::kServeOptimized ||
      !decision.fallback_hit) {
    return false;
  }
  // THE 0x04 GATE.  See the declaration for the full reasoning: a URL whose
  // origin negotiates on `Accept` never acquires a variant family at the
  // current pin, so re-notifying would be permanent per-request traffic
  // asking for work the worker will never do.
  if (decision.vary_accept_origin_declared) {
    return false;
  }
  // Both halves or neither: a request whose configuration could not be named
  // asks for nothing, mirroring the record gate's kNoOptionContext outcome.
  if (option_context.empty() || option_signature.empty()) {
    return false;
  }

  ModuleNotifyInput notify;
  notify.url = request.url;
  notify.hostname = request.hostname;
  notify.scheme = request.scheme;
  notify.site = request.site;
  notify.content_type = decision.ps_content_type;
  // THE RAW CLIENT MASK, as the classifier answered -- the same value the
  // record arm notifies at and the peer's own front end sends.  The worker
  // normalizes for dedup, so the normalization this arm applies at selection
  // time would only hide what the client actually advertised.
  notify.mask = decision.client_mask;
  notify.option_context = option_context;
  notify.option_signature = option_signature;
  ModuleNotifyParams built;
  if (!BuildModuleNotifyParams(abi, notify, &built)) {
    return false;
  }
  GoogleString socket;
  socket_path.CopyToString(&socket);
  // Fire and forget: the peer answers nothing, and a delivery failure costs
  // this request its convergence and nothing else.  No retry -- the next
  // fallback hit asks again.  A failure is not silent, though: it moves the
  // failure counter, so a dead socket is distinguishable from a quiet family
  // at rollout (see the declaration for why a suppression moves neither).
  if (abi.NotifyWorker(socket.c_str(), &built.params()) == kPsOk) {
    if (notified != nullptr) {
      notified->Add(1);
    }
    return true;
  }
  if (notify_failed != nullptr) {
    notify_failed->Add(1);
  }
  return false;
}

bool DaemonServeOriginRefreshedNotify(
    const DaemonAbi& abi, StringPiece socket_path,
    const DaemonServeRequest& request, const DaemonServeDecision& decision,
    StringPiece option_context, StringPiece option_signature,
    Variable* notified, Variable* notify_failed) {
  // Flagged fall-throughs only: every other outcome either served (no purge
  // needed) or declined for a reason that is not "the variant set is
  // outdated" -- a cold key, a client force-revalidate, origin `no-cache` --
  // and those converge by the ordinary record -> notify path or have nothing
  // to purge.  See the field comment for why the verdict alone cannot draw
  // that line.
  if (decision.verdict != DaemonServeVerdict::kFallThrough ||
      !decision.stale_variant_expired_by_age) {
    return false;
  }
  // Both halves or neither, exactly as the record gate and the fallback
  // re-notify: a request whose configuration could not be named asks for
  // nothing, because a context-less notification is processed under the
  // default one.
  if (option_context.empty() || option_signature.empty()) {
    return false;
  }

  ModuleNotifyInput notify;
  notify.url = request.url;
  notify.hostname = request.hostname;
  notify.scheme = request.scheme;
  notify.site = request.site;
  notify.content_type = decision.ps_content_type;
  // THE SENTINEL MASK, not a capability vector: this notification carries no
  // variant request at all -- it is the "the origin was re-fetched fresh,
  // the stored variants may be stale" event, and the worker reads the value
  // by name.  A mask a classifier could produce would be dedup-processed as
  // an ordinary notification and would not purge anything.
  notify.mask = kOriginRefreshedSentinel;
  notify.option_context = option_context;
  notify.option_signature = option_signature;
  ModuleNotifyParams built;
  if (!BuildModuleNotifyParams(abi, notify, &built)) {
    return false;
  }
  GoogleString socket;
  socket_path.CopyToString(&socket);
  // Fire and forget, once, no retry -- the same discipline as the fallback
  // re-notify, and the same failure accounting: a suppression moved neither
  // counter to get here, a send moves `notified`, and a failure moves
  // `notify_failed`, so a dead socket reads as the failure counter climbing
  // rather than as a quiet substrate.  The worker rate-limits the sentinel
  // per URL, so re-asking on the next age-expired fall-through is absorbed
  // rather than amplified.
  if (abi.NotifyWorker(socket.c_str(), &built.params()) == kPsOk) {
    if (notified != nullptr) {
      notified->Add(1);
    }
    return true;
  }
  if (notify_failed != nullptr) {
    notify_failed->Add(1);
  }
  return false;
}

DaemonHealNotifyLimiter::DaemonHealNotifyLimiter() {
  // 128 bits, drawn once.  The system's random source can throw where none
  // is reachable; that must never take a serving process down, so the
  // fallback mixes the clocks with this object's address.  Weaker, and
  // still nothing a visitor can read.
  try {
    std::random_device device;
    key0_ = (static_cast<uint64>(device()) << 32) ^ device();
    key1_ = (static_cast<uint64>(device()) << 32) ^ device();
  } catch (...) {
    std::mt19937_64 generator(
        static_cast<uint64>(
            std::chrono::system_clock::now().time_since_epoch().count()) ^
        (static_cast<uint64>(
             std::chrono::steady_clock::now().time_since_epoch().count())
         << 20) ^
        static_cast<uint64>(reinterpret_cast<uintptr_t>(this)));
    key0_ = generator();
    key1_ = generator();
  }
}

DaemonHealNotifyLimiter::DaemonHealNotifyLimiter(uint64 test_key)
    : key0_(test_key), key1_(0) {}

uint64 DaemonHealNotifyLimiter::Hash(StringPiece key) const {
  SipHash24 hash(key0_, key1_);
  hash.Update(key.data(), key.size());
  return hash.Finish();
}

uint64 DaemonHealNotifyLimiter::UrlKey(StringPiece site, StringPiece scheme,
                                       StringPiece hostname,
                                       StringPiece url) const {
  // The host as the cache key has it: a port split off (the last colon,
  // when only digits follow; after the bracket for a bracketed address),
  // ASCII letters lowercased, one trailing dot dropped, and the port put
  // back unless it is 80 or 443.  Hashed piece by piece: this runs on every
  // stored-original serve of a stylesheet or script, and builds no string.
  StringPiece host = hostname;
  StringPiece port;
  if (!hostname.empty() && hostname[0] == '[') {
    const size_t bracket_end = hostname.find(']');
    if (bracket_end != StringPiece::npos && bracket_end + 1 < hostname.size() &&
        hostname[bracket_end + 1] == ':') {
      host = hostname.substr(0, bracket_end + 1);
      port = hostname.substr(bracket_end + 2);
    }
  } else {
    const size_t colon = hostname.rfind(':');
    if (colon != StringPiece::npos) {
      const StringPiece candidate = hostname.substr(colon + 1);
      bool is_port = !candidate.empty();
      for (char i : candidate) {
        if (i < '0' || i > '9') {
          is_port = false;
          break;
        }
      }
      if (is_port) {
        host = hostname.substr(0, colon);
        port = candidate;
      }
    }
  }
  if (!host.empty() && host[host.size() - 1] == '.') {
    host.remove_suffix(1);
  }

  SipHash24 hash(key0_, key1_);
  // The site first, at its fixed length or empty, so it cannot run into the
  // scheme.
  hash.Update(site.data(), site.size());
  hash.Update("\n", 1);
  hash.Update(scheme.data(), scheme.size());
  hash.Update("://", 3);
  for (char c : host) {
    hash.UpdateByte(
        static_cast<unsigned char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c));
  }
  if (!port.empty() && port != "80" && port != "443") {
    hash.Update(":", 1);
    hash.Update(port.data(), port.size());
  }
  hash.Update(url.data(), url.size());
  return hash.Finish();
}

bool DaemonHealNotifyLimiter::Take(Slot* table, uint64 key_hash,
                                   int64 now_seconds) {
  // The URL's two places.
  Slot* places = &table[(key_hash % (kSlots / 2)) * 2];
  for (int i = 0; i < 2; ++i) {
    Slot* slot = &places[i];
    if (slot->used && slot->key_hash == key_hash) {
      const int64 elapsed = now_seconds - slot->second;
      // Inside the window.  A NEGATIVE elapsed time is a clock that stepped
      // back, and counts as a run-out window: a clock change must never
      // silence a URL for as long as the step was.
      if (elapsed >= 0 && elapsed < kIntervalSeconds) {
        return false;
      }
      slot->second = now_seconds;
      return true;
    }
  }
  // Not remembered.  It takes an empty place, or else the place of the
  // entry that has been there longer, which is forgotten.  Two reads, one
  // write, no search -- and never a refusal.
  Slot* slot = !places[0].used                        ? &places[0]
               : !places[1].used                      ? &places[1]
               : places[0].second <= places[1].second ? &places[0]
                                                      : &places[1];
  slot->used = true;
  slot->key_hash = key_hash;
  slot->second = now_seconds;
  return true;
}

bool DaemonHealNotifyLimiter::ShouldLook(StringPiece key, int64 now_seconds) {
  return ShouldLookKey(Hash(key), now_seconds);
}

bool DaemonHealNotifyLimiter::AdmitAsk(StringPiece key, int64 now_seconds) {
  return AdmitAskKey(Hash(key), now_seconds);
}

bool DaemonHealNotifyLimiter::ShouldLookKey(uint64 url_key, int64 now_seconds) {
  std::lock_guard<std::mutex> lock(mutex_);
  return Take(looked_, url_key, now_seconds);
}

bool DaemonHealNotifyLimiter::AdmitAskKey(uint64 url_key, int64 now_seconds) {
  std::lock_guard<std::mutex> lock(mutex_);
  return Take(asked_, url_key, now_seconds);
}

DaemonHealNotifyLimiter* ProcessDaemonHealNotifyLimiter() {
  // Deliberately never destroyed: serving threads may still be running when
  // static destructors would run.
  static DaemonHealNotifyLimiter* limiter = new DaemonHealNotifyLimiter();
  return limiter;
}

bool DaemonServeReader::LostOptimizedCopy(const DaemonServeRequest& request,
                                          const DaemonServeDecision& decision,
                                          int64 now_seconds,
                                          bool* no_worker_copy_seen) const {
  if (heal_limiter_ == nullptr) {
    return false;
  }
  // Stylesheets and scripts only: the classes whose optimized copy is one
  // entry with compressed siblings.  An image's variants can be absent by
  // verdict in ways the entry does not show.
  if (decision.ps_content_type != kPsContentCss &&
      decision.ps_content_type != kPsContentJs) {
    return false;
  }
  // The optimizer derives nothing for a URL whose origin negotiates on
  // `Accept`; there is nothing to ask for.
  if (decision.vary_accept_origin_declared) {
    return false;
  }
  // One look per URL per window: a URL served as its stored original is
  // served so on every request, and the read below must not be per request.
  // This memo sees every such URL, lost or not, and can only cause an extra
  // look, never refuse one for another URL's sake.
  const uint64 url_key = heal_limiter_->UrlKey(request.site, request.scheme,
                                               request.hostname, request.url);
  if (!heal_limiter_->ShouldLookKey(url_key, now_seconds)) {
    return false;
  }

  GoogleString url, hostname, scheme, site;
  request.url.CopyToString(&url);
  request.hostname.CopyToString(&hostname);
  request.scheme.CopyToString(&scheme);
  request.site.CopyToString(&site);
  // The best copy for this client IF it accepted gzip: with no identity
  // copy in the entry that is the optimizer's gzip copy, at whichever
  // viewport, density and Save-Data it was written for.  An INDEPENDENT
  // read: `result_` holds the durable original the served body borrows
  // from and must not be released or replaced here.
  const uint32_t gzip_mask =
      (decision.selection_mask &
       ~(kPsMaskTransferEncodingBits << kPsMaskTransferEncodingShift)) |
      (kPsTransferEncodingGzip << kPsMaskTransferEncodingShift);
  void* probe = nullptr;
  const int probe_status =
      abi_->CacheReadBestSite(cache_, url.c_str(), hostname.c_str(),
                              scheme.c_str(), site.c_str(), gzip_mask, &probe);
  if (probe_status != kPsOk || probe == nullptr) {
    if (probe_status == kPsErrNotFound && no_worker_copy_seen != nullptr) {
      *no_worker_copy_seen = true;
    }
    return false;
  }

  bool lost = false;
  const bool worker_copy =
      ServeTransferEncoding(abi_->ReadMask(probe)) == kPsTransferEncodingGzip &&
      abi_->ReadIsWorkerProcessed(probe) != 0;
  if (!worker_copy && no_worker_copy_seen != nullptr) {
    *no_worker_copy_seen = true;
  }
  // Only the optimizer's own gzip copy is evidence of what it did.
  if (worker_copy) {
    const uint32_t original_length = abi_->ReadOriginContentLength(probe);
    const uint8_t* data = nullptr;
    size_t length = 0;
    // A gzip stream is at least a 10-byte header and an 8-byte trailer, and
    // its last four bytes are the length of what it compresses,
    // little-endian (RFC 1952).  0 is "no original length recorded" and the
    // maximum is "4 GiB or more": neither can be compared.
    if (original_length != 0 && original_length != UINT32_MAX &&
        abi_->ReadContent(probe, &data, &length) == kPsOk && data != nullptr &&
        length >= 18) {
      const uint32_t compressed_content_length =
          static_cast<uint32_t>(data[length - 4]) |
          (static_cast<uint32_t>(data[length - 3]) << 8) |
          (static_cast<uint32_t>(data[length - 2]) << 16) |
          (static_cast<uint32_t>(data[length - 1]) << 24);
      // Equal: the copies are of the original -- the optimizer found
      // nothing to gain and no optimized copy was ever due.  Smaller: they
      // are of an optimized copy, and that copy is what is missing.
      lost = compressed_content_length < original_length;
    }
  }
  abi_->ReadFree(probe);
  // Only now -- for a URL that DID lose its copy -- is the ask limiter
  // entered.  A server full of URLs that are merely not optimized, or
  // already minimal, never touches it.
  return lost && heal_limiter_->AdmitAskKey(url_key, now_seconds);
}

bool DaemonServeLostCopyNotify(const DaemonAbi& abi, StringPiece socket_path,
                               const DaemonServeRequest& request,
                               const DaemonServeDecision& decision,
                               StringPiece option_context,
                               StringPiece option_signature, Variable* notified,
                               Variable* notify_failed) {
  // Flagged durable-original serves only.  Every other outcome either
  // served an optimized copy or has its own path to converge on.
  if (decision.verdict != DaemonServeVerdict::kServeOriginal ||
      !(decision.lost_optimized_copy || decision.renotify_original_only)) {
    return false;
  }
  // The same gate the detection applied, restated where the send is: a URL
  // whose origin negotiates on `Accept` is never asked for.
  if (decision.vary_accept_origin_declared) {
    return false;
  }
  // Both halves or neither, exactly as the two notifications above.
  if (option_context.empty() || option_signature.empty()) {
    return false;
  }

  ModuleNotifyInput notify;
  notify.url = request.url;
  notify.hostname = request.hostname;
  notify.scheme = request.scheme;
  notify.site = request.site;
  notify.content_type = decision.ps_content_type;
  // THE RAW CLIENT MASK, as the fallback re-notify sends it: an ordinary
  // capability vector, so the worker handles this exactly as it handles a
  // repeat notification for the URL -- which is what it is.
  notify.mask = decision.client_mask;
  notify.option_context = option_context;
  notify.option_signature = option_signature;
  ModuleNotifyParams built;
  if (!BuildModuleNotifyParams(abi, notify, &built)) {
    return false;
  }
  GoogleString socket;
  socket_path.CopyToString(&socket);
  // Fire and forget, once.  The next admitted look asks again.
  if (abi.NotifyWorker(socket.c_str(), &built.params()) == kPsOk) {
    if (notified != nullptr) {
      notified->Add(1);
    }
    return true;
  }
  if (notify_failed != nullptr) {
    notify_failed->Add(1);
  }
  return false;
}

int64 DaemonServeReadersConstructed() {
  return g_serve_readers_constructed.value();
}

void RecordDaemonServedClass(RewriteStats* stats, int ps_content_type) {
  if (stats == nullptr) return;
  switch (ps_content_type) {
    case kPsContentCss:
      stats->ipro_daemon_served_css()->Add(1);
      break;
    case kPsContentJs:
      stats->ipro_daemon_served_js()->Add(1);
      break;
    case kPsContentImage:
      stats->ipro_daemon_served_image()->Add(1);
      break;
    case kPsContentOther:
      stats->ipro_daemon_served_other()->Add(1);
      break;
    default:
      break;
  }
}

namespace {

// The per-type split of a durable-original serve: css, js and image move
// their own counter, anything else moves other, so the four add up to
// ipro_daemon_served_original.
void RecordDaemonServedOriginalClass(RewriteStats* stats, int ps_content_type) {
  switch (ps_content_type) {
    case kPsContentCss:
      stats->ipro_daemon_served_original_css()->Add(1);
      break;
    case kPsContentJs:
      stats->ipro_daemon_served_original_js()->Add(1);
      break;
    case kPsContentImage:
      stats->ipro_daemon_served_original_image()->Add(1);
      break;
    default:
      stats->ipro_daemon_served_original_other()->Add(1);
      break;
  }
}

ServedSavings::CachedType ServedSizesType(int ps_content_type) {
  switch (ps_content_type) {
    case kPsContentImage:
      return ServedSavings::kCachedImage;
    case kPsContentCss:
      return ServedSavings::kCachedCss;
    case kPsContentJs:
      return ServedSavings::kCachedJavascript;
    default:
      return ServedSavings::kCachedOther;
  }
}

// The sizes of one optimized serve, by the rule stated at
// RecordDaemonServeCounters.
void RecordDaemonServedSizes(RewriteStats* stats,
                             const DaemonServeDecision& decision,
                             const DaemonServeSent& sent) {
  if (decision.serve_class != kPsServeClassOptimized ||
      !decision.worker_processed || decision.origin_content_length == 0) {
    return;
  }
  ServedSavings::OptimizerCacheResponse response;
  if (decision.content_encoding.empty()) {
    response.original_size = decision.origin_content_length;
  } else if (decision.encoded_origin_known &&
             decision.encoded_origin_length > 0) {
    response.original_size = static_cast<int64>(decision.encoded_origin_length);
  } else {
    return;
  }
  response.optimized_size = static_cast<int64>(sent.body_size);
  response.get_request = sent.get_request;
  response.body_sent = sent.body_sent;
  response.range_request = sent.range_request;
  response.user_agent = sent.user_agent;
  response.type = ServedSizesType(decision.ps_content_type);
  ServedSavings::RecordOptimizerCacheServe(response, stats);
}

}  // namespace

void RecordDaemonServeCounters(RewriteStats* stats,
                               const DaemonServeDecision& decision,
                               const DaemonServeSent& sent) {
  if (stats == nullptr) return;
  if (decision.reason == daemon_serve_reason::kNoSiteId) {
    stats->daemon_serve_declined_no_site()->Add(1);
  }
  if (decision.reason == daemon_serve_reason::kPurged) {
    stats->ipro_daemon_fallthrough_purged()->Add(1);
  }
  if (decision.verdict == DaemonServeVerdict::kServeOptimized) {
    stats->ipro_daemon_served()->Add(1);
    RecordDaemonServedClass(stats, decision.ps_content_type);
    RecordDaemonServedSizes(stats, decision, sent);
  } else if (decision.verdict == DaemonServeVerdict::kServeOriginal) {
    stats->ipro_daemon_served_original()->Add(1);
    RecordDaemonServedOriginalClass(stats, decision.ps_content_type);
    if (decision.original_only_family) {
      stats->ipro_daemon_served_original_only()->Add(1);
    }
  }
}

}  // namespace net_instaweb

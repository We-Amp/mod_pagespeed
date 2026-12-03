// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/http/configured_host_ada.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "ada.h"

namespace net_instaweb {
namespace {

bool HasWildcard(StringPiece text) {
  return text.find_first_of("*?") != StringPiece::npos;
}

// A label the WHATWG host parser reads as a number: decimal digits, or "0x"
// followed by hex digits.
bool IsNumericLabel(StringPiece label) {
  if (label.empty()) {
    return false;
  }
  if (label.size() >= 2 && label[0] == '0' &&
      (label[1] == 'x' || label[1] == 'X')) {
    for (size_t i = 2; i < label.size(); ++i) {
      if (!IsHexDigit(label[i])) {
        return false;
      }
    }
    return true;
  }
  for (const char c : label) {
    if (!IsDecimalDigit(c)) {
      return false;
    }
  }
  return true;
}

// The WHATWG "ends in a number" check: such a host is read as an IPv4
// address.
bool EndsInANumber(StringPiece host) {
  StringPieceVector labels;
  SplitStringPieceToVector(host, ".", &labels, false);
  if (labels.size() > 1 && labels.back().empty()) {
    labels.pop_back();
  }
  return !labels.empty() && IsNumericLabel(labels.back());
}

// IDNA for one host or label; false when the result is unusable.
bool ToAscii(StringPiece text, std::string* out) {
  if (!ada::idna::to_ascii(std::string_view(text.data(), text.size()), *out) ||
      out->empty() || ada::idna::contains_forbidden_domain_code_point(*out)) {
    return false;
  }
  return out->find_first_of("*?") == std::string::npos;
}

}  // namespace

bool HasNonAscii(StringPiece text) {
  for (const char c : text) {
    if (static_cast<unsigned char>(c) >= 0x80) {
      return true;
    }
  }
  return false;
}

bool ConfiguredHostToAscii(StringPiece host, GoogleString* ascii) {
  if (!HasNonAscii(host)) {
    host.CopyToString(ascii);
    return true;
  }
  if (host.find_first_of("@#\\%/:[]") != StringPiece::npos) {
    return false;
  }
  if (!HasWildcard(host)) {
    std::string converted;
    if (!ToAscii(host, &converted) || EndsInANumber(converted)) {
      return false;
    }
    ascii->assign(converted);
    return true;
  }
  StringPieceVector labels;
  SplitStringPieceToVector(host, ".", &labels, false);
  ascii->clear();
  for (size_t i = 0; i < labels.size(); ++i) {
    if (i > 0) {
      ascii->push_back('.');
    }
    const StringPiece label = labels[i];
    if (!HasNonAscii(label)) {
      label.AppendToString(ascii);
      continue;
    }
    std::string converted;
    if (HasWildcard(label) || !ToAscii(label, &converted) ||
        converted.find('.') != std::string::npos || IsNumericLabel(converted)) {
      return false;
    }
    ascii->append(converted);
  }
  return true;
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// With the ada parser a URL on an internationalized domain is valid and its
// host is reported in ASCII (punycode) form, so a configured domain written in
// Unicode is converted to that form when it is added.  An entry the
// conversion cannot read is refused rather than kept in a form no URL host
// will ever equal, and so is one whose host turns out to be an address: an
// address is written in ASCII.  Entries written in ASCII are used as written,
// exactly as with the default parser.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "ada.h"
#include "net/instaweb/rewriter/public/domain_lawyer_host.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace {

bool IsAscii(StringPiece text) {
  for (const char c : text) {
    if (static_cast<unsigned char>(c) >= 0x80) {
      return false;
    }
  }
  return true;
}

bool HasWildcard(StringPiece text) {
  return text.find_first_of("*?") != StringPiece::npos;
}

// The whole host through the WHATWG host parser, as a URL's host is read.
bool HostToAscii(StringPiece host, GoogleString* ascii) {
  GoogleString url = StrCat("http://", host, "/");
  ada::result<ada::url_aggregator> parsed =
      ada::parse<ada::url_aggregator>(std::string_view(url));
  if (!parsed || parsed->host_type != ada::url_host_type::DEFAULT) {
    return false;
  }
  std::string_view hostname = parsed->get_hostname();
  if (hostname.empty()) {
    return false;
  }
  ascii->assign(hostname.data(), hostname.size());
  return true;
}

// A wildcarded host label by label: a label with a wildcard character must be
// ASCII already; every other label is converted on its own.
bool WildcardHostToAscii(StringPiece host, GoogleString* ascii) {
  StringPieceVector labels;
  SplitStringPieceToVector(host, ".", &labels, false);
  ascii->clear();
  for (size_t i = 0; i < labels.size(); ++i) {
    if (i > 0) {
      ascii->push_back('.');
    }
    const StringPiece label = labels[i];
    if (IsAscii(label)) {
      label.AppendToString(ascii);
      continue;
    }
    if (HasWildcard(label)) {
      return false;
    }
    std::string converted;
    if (!ada::idna::to_ascii(std::string_view(label.data(), label.size()),
                             converted) ||
        converted.empty() ||
        ada::idna::contains_forbidden_domain_code_point(converted)) {
      return false;
    }
    ascii->append(converted);
  }
  return true;
}

}  // namespace

bool CanonicalizeConfiguredDomainHost(GoogleString* normalized_domain,
                                      MessageHandler* handler) {
  const size_t scheme_end = normalized_domain->find("://");
  if (scheme_end == GoogleString::npos) {
    return true;
  }
  const size_t authority_begin = scheme_end + 3;
  size_t authority_end = normalized_domain->find('/', authority_begin);
  if (authority_end == GoogleString::npos) {
    authority_end = normalized_domain->size();
  }
  const StringPiece authority(normalized_domain->data() + authority_begin,
                              authority_end - authority_begin);
  if (IsAscii(authority)) {
    return true;
  }

  // The port, if any, is kept as written; a bracketed address is ASCII.
  StringPiece host = authority;
  StringPiece port;
  const size_t colon = authority.rfind(':');
  if (colon != StringPiece::npos) {
    host = authority.substr(0, colon);
    port = authority.substr(colon);
  }
  GoogleString ascii;
  const bool converted = host.find('[') == StringPiece::npos &&
                         (HasWildcard(host) ? WildcardHostToAscii(host, &ascii)
                                            : HostToAscii(host, &ascii));
  if (!converted) {
    if (handler != nullptr) {
      handler->Message(kWarning,
                       "Domain %s has a host name that cannot be read as an "
                       "internationalized domain name; it is ignored.  Write "
                       "the host in its ASCII (punycode) form.",
                       normalized_domain->c_str());
    }
    return false;
  }
  GoogleString result(*normalized_domain, 0, authority_begin);
  StrAppend(&result, ascii, port,
            StringPiece(*normalized_domain).substr(authority_end));
  normalized_domain->swap(result);
  return true;
}

}  // namespace net_instaweb

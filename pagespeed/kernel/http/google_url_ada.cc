// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The ada backend of GoogleUrl: ada::url_aggregator, a WHATWG URL Standard
// parser, behind the contract GoogleUrl has with its callers.  Where ada has
// no direct counterpart of a googleurl operation, this file supplies it:
//  - an invalid URL keeps the raw input as its text, for UncheckedSpec() and
//    spec_c_str() (googleurl keeps its partial canonicalization; ada keeps
//    nothing);
//  - the components are reported with googleurl's url::Parsed meaning;
//  - ExtractFileName stops at the first ';' of the last segment;
//  - the port helpers use googleurl's table and its "unspecified" value;
//  - replacing the query goes through ada's setter;
//  - CanonicalizePath parses the path under a placeholder http origin.
// The scheme rules of IsWebValid() and IsWebOrDataValid() live in GoogleUrl
// and are the same for both backends.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "ada.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url_backend.h"

namespace net_instaweb {
namespace {

constexpr uint32_t kOmitted = ada::url_components::omitted;

UrlComponent MakeComponent(uint32_t begin, uint32_t end) {
  UrlComponent result;
  result.begin = static_cast<int>(begin);
  result.len = static_cast<int>(end - begin);
  return result;
}

std::string_view View(StringPiece piece) {
  return std::string_view(piece.data(), piece.size());
}

// googleurl's url::DefaultPortForScheme: only these schemes have one.
int DefaultPortForScheme(StringPiece scheme) {
  if (scheme == "http" || scheme == "ws") {
    return 80;
  }
  if (scheme == "https" || scheme == "wss") {
    return 443;
  }
  if (scheme == "ftp") {
    return 21;
  }
  return kUrlPortUnspecified;
}

// The longest host (authority) span a URL may have on this backend.  Host
// conversion (IDNA) does work that grows faster than the host's length, so a
// URL with a longer host is refused before it is parsed.  No host name in DNS
// comes near it.
constexpr size_t kMaxHostSpan = 1024;

bool IsSpecialScheme(StringPiece scheme) {
  return StringCaseEqual(scheme, "http") || StringCaseEqual(scheme, "https") ||
         StringCaseEqual(scheme, "ws") || StringCaseEqual(scheme, "wss") ||
         StringCaseEqual(scheme, "ftp") || StringCaseEqual(scheme, "file");
}

bool IsSlash(char c) { return c == '/' || c == '\\'; }

// A linear scan for the host span of input, as an absolute URL or a
// reference: what follows "scheme:" (for a scheme with hosts) or a leading
// "//", up to the first '/', '\\', '?' or '#'.  True when it is longer than
// kMaxHostSpan.  The parser removes tabs and newlines anywhere before it
// reads the input, so the scan reads the input without them too.
bool HostSpanTooLongIn(StringPiece input);

bool HostSpanTooLong(StringPiece input) {
  if (input.find_first_of("\t\n\r") == StringPiece::npos) {
    return HostSpanTooLongIn(input);
  }
  GoogleString stripped;
  stripped.reserve(input.size());
  for (const char c : input) {
    if (c != '\t' && c != '\n' && c != '\r') {
      stripped.push_back(c);
    }
  }
  return HostSpanTooLongIn(stripped);
}

bool HostSpanTooLongIn(StringPiece input) {
  size_t i = 0;
  while (i < input.size() && static_cast<unsigned char>(input[i]) <= 0x20) {
    ++i;
  }
  if (i + 1 < input.size() && IsSlash(input[i]) && IsSlash(input[i + 1])) {
    // A network-path reference.
  } else {
    size_t j = i;
    while (j < input.size() &&
           (IsAsciiAlphaNumeric(input[j]) || input[j] == '+' ||
            input[j] == '-' || input[j] == '.')) {
      ++j;
    }
    if (j == i || j >= input.size() || input[j] != ':' ||
        !IsSpecialScheme(input.substr(i, j - i))) {
      return false;
    }
    i = j + 1;
  }
  while (i < input.size() && IsSlash(input[i])) {
    ++i;
  }
  size_t end = i;
  while (end < input.size() && !IsSlash(input[end]) && input[end] != '?' &&
         input[end] != '#') {
    ++end;
    if (end - i > kMaxHostSpan) {
      return true;
    }
  }
  return false;
}

// The same limit on a parsed URL's own text.  Percent-encoding (one byte
// becomes three) and punycode make the serialized span longer than the
// span of the input it came from, so a URL is refused when its Spec() would
// be refused: every valid Spec() then parses again to itself.
bool SerializedHostSpanTooLong(const ada::url_aggregator& url) {
  const std::string_view href = url.get_href();
  return HostSpanTooLongIn(StringPiece(href.data(), href.size()));
}

class AdaBackend : public UrlBackend {
 public:
  // An empty invalid URL.
  AdaBackend() { SetInvalid(StringPiece()); }

  // A valid URL.
  explicit AdaBackend(ada::url_aggregator url) : url_(std::move(url)) {
    SetValid();
  }

  // An invalid URL whose text is raw.
  static AdaBackend* Invalid(StringPiece raw) {
    AdaBackend* backend = new AdaBackend();
    backend->SetInvalid(raw);
    return backend;
  }

  static AdaBackend* Parse(StringPiece spec) {
    if (HostSpanTooLong(spec)) {
      return Invalid(spec);
    }
    ada::result<ada::url_aggregator> parsed =
        ada::parse<ada::url_aggregator>(View(spec));
    if (!parsed || SerializedHostSpanTooLong(*parsed)) {
      return Invalid(spec);
    }
    return new AdaBackend(std::move(*parsed));
  }

  UrlBackend* Clone() const override {
    if (!is_valid_) {
      return Invalid(raw_);
    }
    return new AdaBackend(*url_);
  }

  UrlBackend* Resolve(StringPiece relative) const override {
    if (!is_valid_ || HostSpanTooLong(relative)) {
      return new AdaBackend();
    }
    ada::result<ada::url_aggregator> resolved =
        ada::parse<ada::url_aggregator>(View(relative), &*url_);
    if (!resolved || SerializedHostSpanTooLong(*resolved)) {
      return new AdaBackend();
    }
    return new AdaBackend(std::move(*resolved));
  }

  UrlBackend* ReplaceQuery(const GoogleString& escaped_query) const override {
    if (!is_valid_) {
      return new AdaBackend();
    }
    ada::url_aggregator url = *url_;
    // The search setter drops one leading '?', so a query that starts with
    // '?' keeps it, and an empty query leaves an empty "?" behind, as
    // googleurl's query replacement does.
    std::string search;
    search.reserve(escaped_query.size() + 1);
    search.push_back('?');
    // googleurl takes the query as a C string.
    search.append(escaped_query.c_str());
    url.set_search(search);
    return new AdaBackend(std::move(url));
  }

  GoogleString ExtractFileName() const override {
    // As googleurl's url::ExtractFileName: the file name runs from after
    // the last slash of the path to the first ';' after that slash.
    const UrlComponent& path = parts_.path;
    if (!path.is_nonempty()) {
      return GoogleString();
    }
    int file_end = path.end();
    for (int i = path.end() - 1; i >= path.begin; --i) {
      char c = spec_[i];
      if (c == ';') {
        file_end = i;
      } else if (c == '/' || c == '\\') {
        return GoogleString(spec_.data() + i + 1, file_end - i - 1);
      }
    }
    return GoogleString(spec_.data() + path.begin, file_end - path.begin);
  }

  int IntPort() const override {
    if (!is_valid_) {
      return kUrlPortUnspecified;
    }
    uint32_t port = url_->get_components().port;
    return port == kOmitted ? kUrlPortUnspecified : static_cast<int>(port);
  }

  int EffectiveIntPort() const override {
    int port = IntPort();
    if (port == kUrlPortUnspecified && parts_.scheme.is_valid()) {
      return DefaultPortForScheme(
          spec_.substr(parts_.scheme.begin, parts_.scheme.len));
    }
    return port;
  }

 protected:
  // Silent.  The googleurl build this repository pins compiles its own
  // report of such an access out, so neither backend reports it today;
  // callers must not rely on a report from either.
  void ReportInvalidSpecAccess() const override {}

 private:
  void SetInvalid(StringPiece raw) {
    url_.reset();
    raw_.assign(raw.data(), raw.size());
    is_valid_ = false;
    spec_ = raw_;
    parts_ = UrlParts();
  }

  // Fills parts_ from ada's offsets, with googleurl's meaning.
  void SetValid() {
    is_valid_ = true;
    raw_.clear();
    // get_href() is a view of the whole of ada's std::string buffer, so it
    // is followed by a NUL.
    std::string_view href = url_->get_href();
    spec_ = StringPiece(href.data(), href.size());
    const ada::url_components& c = url_->get_components();
    const uint32_t size = static_cast<uint32_t>(href.size());
    parts_ = UrlParts();

    // "scheme:" -- protocol_end is just past the ':'.
    parts_.scheme = MakeComponent(0, c.protocol_end - 1);

    if (url_->has_hostname()) {
      // "//" [username [":" password] "@"] host [":" port]
      const uint32_t authority = c.protocol_end + 2;
      if (c.username_end > authority) {
        parts_.username = MakeComponent(authority, c.username_end);
      }
      if (c.host_start > c.username_end && href[c.username_end] == ':') {
        parts_.password = MakeComponent(c.username_end + 1, c.host_start);
      }
      uint32_t host_start = c.host_start;
      if (host_start < c.host_end && href[host_start] == '@') {
        ++host_start;
      }
      // googleurl reports an empty host ("file:///x") as absent.
      if (c.host_end > host_start) {
        parts_.host = MakeComponent(host_start, c.host_end);
      }
      if (c.port != kOmitted) {
        parts_.port = MakeComponent(c.host_end + 1, c.pathname_start);
      }
    }

    uint32_t path_end = size;
    if (c.search_start != kOmitted) {
      path_end = c.search_start;
    } else if (c.hash_start != kOmitted) {
      path_end = c.hash_start;
    }
    // googleurl has no path at all for an empty opaque path ("data:",
    // "foo:#bar"); a hierarchical path is never empty.
    if (path_end > c.pathname_start || !url_->has_opaque_path) {
      parts_.path = MakeComponent(c.pathname_start, path_end);
    }

    if (c.search_start != kOmitted) {
      const uint32_t query_end = c.hash_start != kOmitted ? c.hash_start : size;
      parts_.query = MakeComponent(c.search_start + 1, query_end);
    }
    if (c.hash_start != kOmitted) {
      parts_.ref = MakeComponent(c.hash_start + 1, size);
    }
  }

  std::optional<ada::url_aggregator> url_;
  // The text of an invalid URL.
  std::string raw_;
};

UrlBackend* NewEmpty() { return new AdaBackend(); }

UrlBackend* Parse(StringPiece spec) { return AdaBackend::Parse(spec); }

GoogleString CanonicalizePath(StringPiece path) {
  // ada has no path canonicalizer of its own, so parse the path under a
  // placeholder origin and take the pathname back.  googleurl treats the
  // whole input as path, so a '?' or '#' in it is escaped first rather than
  // read as the start of a query or fragment.  A URL parse also drops tabs and
  // newlines anywhere and trims control characters and spaces from the ends,
  // which googleurl's path canonicalizer does not: it escapes them.  Escaping
  // them here first keeps every such byte, as googleurl does.
  GoogleString url = "http://h";
  if (path.empty() || (path[0] != '/' && path[0] != '\\')) {
    url.push_back('/');
  }
  for (char c : path) {
    const unsigned char byte = static_cast<unsigned char>(c);
    if (c == '?') {
      url.append("%3F");
    } else if (c == '#') {
      url.append("%23");
    } else if (byte <= 0x20) {
      static const char kHex[] = "0123456789ABCDEF";
      url.push_back('%');
      url.push_back(kHex[byte >> 4]);
      url.push_back(kHex[byte & 0xF]);
    } else {
      url.push_back(c);
    }
  }
  ada::result<ada::url_aggregator> parsed =
      ada::parse<ada::url_aggregator>(url);
  if (!parsed) {
    return GoogleString(url, STATIC_STRLEN("http://h"));
  }
  std::string_view pathname = parsed->get_pathname();
  return GoogleString(pathname.data(), pathname.size());
}

}  // namespace

extern const UrlBackendOps kAdaUrlBackend;
constinit const UrlBackendOps kAdaUrlBackend = {
    "ada", &NewEmpty, &Parse, &CanonicalizePath, &DefaultPortForScheme,
};

bool AdaHostSpanTooLongForTest(StringPiece input) {
  return HostSpanTooLong(input);
}

}  // namespace net_instaweb

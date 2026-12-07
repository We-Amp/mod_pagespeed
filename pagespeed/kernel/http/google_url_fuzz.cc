// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Fuzz harness for GoogleUrl on the ada URL parser
// (pagespeed/kernel/http/google_url_ada.cc), with an optional differential
// mode against the googleurl parser.
//
//     bazel build --config=clang-asan -c opt \
//         //pagespeed/kernel/http:google_url_fuzz
//
// One source, two build modes (as the other harnesses in this tree):
//   * default                -> deterministic main(): replays the embedded
//                               seeds, then every file named on the command
//                               line; `--dump_corpus=DIR` writes the seeds
//                               into DIR and exits.
//   * -DGOOGLE_URL_LIBFUZZER -> LLVMFuzzerTestOneInput, for linking with
//                               -fsanitize=fuzzer.
//
// The first input byte picks the shape: low bit clear, the rest is one URL
// parsed on its own; low bit set, the rest is a base URL, a '\n', and a
// reference resolved against it (no '\n': the reference is empty).
//
// Invariant mode (always on).  On ada, any violation aborts:
//   1. no crash and no sanitizer report, and every accessor of a valid URL
//      runs;
//   2. a valid URL's Spec(), parsed again, is valid and gives the same
//      Spec() (callers store a Spec() and parse it later: cache keys,
//      rewritten resource names);
//   3. IsWebValid() is true exactly for a valid http or https URL;
//   4. resolving a reference against a valid http(s) base never takes the
//      host (or port) from the reference unless the reference carries an
//      authority: it starts, after an optional scheme, with two slashes or
//      backslashes, or it is itself an absolute URL with that host.
//
// Differential mode (-DGOOGLE_URL_FUZZ_DIFFERENTIAL).  The same input also
// goes through the googleurl parser, in the same binary.  Where the two
// disagree on validity or on Spec() (or, for an http(s) URL both serialize
// the same way, on a component), the input must be in one of the known
// difference classes: a corpus class (url_difference_class.h) or a class
// fuzzing found that the corpus does not have yet (FuzzFoundClass() below).
// An unclassified difference prints both parsers' answers and aborts.  Only the nightly fuzz lane builds this mode: the two parsers are
// expected to differ inside the known classes, and the differential run
// exists to find differences outside them, which a public fuzzing service
// would otherwise report as bugs.

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/google_url_backend.h"
#include "pagespeed/kernel/http/url_difference_class.h"

namespace {

using net_instaweb::GoogleUrl;
using net_instaweb::kAdaUrlBackend;
using net_instaweb::kGurlUrlBackend;
using net_instaweb::ScopedUrlBackendForTesting;

// Shape byte first ('\x00': one URL; '\x01': base, '\n', reference).
const char* const kSeeds[] = {
    "\x01http://a.example/b/c/d.html\n../x/y.css?v=1#f",
    "\x01http://a.example/b/c/d.html\n//cdn.example/a.js",
    "\x01http://a.example/b/c/d.html\n\\\\evil.example/a.js",
    "\x01https://a.example:8443/b/\n/root?q",
    "\x01http://a.example/b/\nhttps:other.example/x",
    "\x01http://a.example/b/\nhttp:same-scheme-relative",
    "\x01http://a.example/b/\n x.css.pagespeed.ce.0.css",
    "\x01http://a.example/b/\nA.a.css+b.css,Mcc.0.css.pagespeed.cf.0.css",
    "\x01http://a.example/b/\n%2e%2e/%2E/c",
    "\x01http://a.example/b/\na%2eb/c|d",
    "\x01http://a.example/\n\t/\nx",
    "\x01http://u:p@a.example/\n?only-query",
    "\x01http://a.example/a/b\n#frag",
    "\x00http://a.example/a|b",
    "\x00http://*.example/",
    "\x00http://a b.example/",
    "\x00http://u'v@a.example/",
    "\x00http://xn--nxasmq6b.example/",
    "\x00http://\xce\xb1\xce\xb2.example/",
    "\x00http://%5B::1%5D/",
    "\x00http://[::1.2.3.04]/",
    "\x00http://[::1]:8080/x",
    "\x00http://0x7f.1/",
    "\x00http://2130706433/",
    "\x00http://0177.0.0.1/",
    "\x00http://%31%32%37.0.0.1/",
    "\x00http://\xef\xbc\x91\xef\xbc\x92\xef\xbc\x97.0.0.1/",
    "\x00HTTP://A.EXAMPLE:80/%7e/./../x?%41#%42",
    "\x00https://a.example:443/",
    "\x00"
    "data:text/plain,hello",
    "\x00"
    "file:///etc/hosts",
    "\x00mailto:a@example.com",
    "\x00"
    "foo://host/path",
    "\x00javascript:alert(1)",
    "\x00http://a.example/\"<>`{}^ '",
    "\x00http://a.example/%00%ff\x7f",
    "\x00http:\\\\a.example\\b\\c",
    "\x00  http://a.example/  ",
    "\x00http://a.example:65536/",
    "\x00http://",
    "\x00",
};

// Seeds too long to write out above: long-host-span inputs whose span the
// product's scan reads with trailing spaces or NULs that ada then trims, and
// two that stay under the limit once those count one byte each (so both
// parsers must agree on them).
std::vector<GoogleString> LongSeeds() {
  const GoogleString one(1, '\x00');
  return {
      one + "http://" + GoogleString(1008, 'a') + GoogleString(17, ' '),
      one + "http://" + GoogleString(1000, 'a') + GoogleString(30, '\0'),
      "\x01http://base.example/\n//" + GoogleString(1000, 'a') +
          GoogleString(30, ' '),
      one + "http://" + GoogleString(600, 'a') + GoogleString(150, ' '),
      "\x01http://base.example/\n//" + GoogleString(600, 'a') +
          GoogleString(150, '\0'),
  };
}

// Text with every byte outside printable ASCII (and the backslash) as \xHH,
// the corpus's escaping.
GoogleString Escaped(std::string_view s) {
  static constexpr char kHex[] = "0123456789abcdef";
  GoogleString out;
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (u >= 0x20 && u < 0x7f && c != '\\') {
      out.push_back(c);
    } else {
      out.append("\\x");
      out.push_back(kHex[u >> 4]);
      out.push_back(kHex[u & 0x0f]);
    }
  }
  return out;
}

[[noreturn]] void Fail(const char* what, std::string_view base,
                       std::string_view input) {
  std::fprintf(stderr,
               "google_url_fuzz: %s\n  base:  \"%s\"\n  input: \"%s\"\n", what,
               Escaped(base).c_str(), Escaped(input).c_str());
  std::abort();
}

bool IsHttp(const GoogleUrl& url) {
  return url.IsAnyValid() && (url.SchemeIs("http") || url.SchemeIs("https"));
}

// Property 1: every accessor runs.  The sum keeps the calls from being
// optimized away.
size_t TouchAccessors(const GoogleUrl& url) {
  size_t n = url.UncheckedSpec().size() + std::strlen(url.spec_c_str());
  n += url.has_scheme() + url.has_path() + url.has_query() + url.is_empty();
  if (!url.IsAnyValid()) {
    // The component accessors are for valid URLs only (they report a
    // caller bug otherwise).
    return n;
  }
  n += url.Spec().size();
  n += url.AllExceptQuery().size() + url.AllAfterQuery().size();
  n += url.AllExceptLeaf().size() + url.LeafWithQuery().size();
  n += url.LeafSansQuery().size() + url.PathAndLeaf().size();
  n += url.PathSansLeaf().size() + url.PathSansQuery().size();
  n += url.NetPath().size() + url.ExtractFileName().size();
  n += url.Host().size() + url.HostAndPort().size() + url.Origin().size();
  n += url.Query().size() + url.Scheme().size();
  n += static_cast<size_t>(url.IntPort() + url.EffectiveIntPort());
  if (url.IsWebValid()) {
    GoogleUrl self(url, "x");
    n += url.Relativize(net_instaweb::kRelativePath, self).size();
    n += url.Relativize(net_instaweb::kAbsolutePath, self).size();
    n += url.Relativize(net_instaweb::kNetPath, self).size();
  }
  return n;
}

// Properties 1 to 3 for one URL on the active parser.
void CheckUrl(const GoogleUrl& url, std::string_view base,
              std::string_view input) {
  static volatile size_t sink = 0;
  sink = sink + TouchAccessors(url);
  if (url.IsWebValid() != IsHttp(url)) {
    Fail("IsWebValid() disagrees with the scheme", base, input);
  }
  if (!url.IsAnyValid()) {
    return;
  }
  const GoogleString spec = url.Spec().as_string();
  GoogleUrl again(spec);
  if (!again.IsAnyValid() || again.Spec() != spec) {
    Fail("a valid Spec() does not parse again to itself", base, input);
  }
  if (again.IsWebValid() != url.IsWebValid()) {
    Fail("a Spec() parsed again changes IsWebValid()", base, input);
  }
}

// Leading and trailing C0 controls and spaces trimmed, tab and newlines
// removed: what a URL parser reads.
GoogleString Stripped(std::string_view s) {
  size_t begin = 0;
  size_t end = s.size();
  while (begin < end && static_cast<unsigned char>(s[begin]) <= 0x20) ++begin;
  while (end > begin && static_cast<unsigned char>(s[end - 1]) <= 0x20) --end;
  GoogleString out;
  for (size_t i = begin; i < end; ++i) {
    if (s[i] != '\t' && s[i] != '\n' && s[i] != '\r') out.push_back(s[i]);
  }
  return out;
}

// Property 4: does the reference carry the authority the result has?
bool ReferenceCarriesAuthority(std::string_view ref, const GoogleUrl& result) {
  const GoogleUrl alone(StringPiece(ref.data(), ref.size()));
  if (alone.IsAnyValid() && alone.HostAndPort() == result.HostAndPort()) {
    return true;
  }
  const GoogleString s = Stripped(ref);
  size_t at = 0;
  if (!s.empty() &&
      ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) {
    size_t i = 1;
    while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) ||
                            s[i] == '+' || s[i] == '.' || s[i] == '-')) {
      ++i;
    }
    if (i < s.size() && s[i] == ':') at = i + 1;
  }
  auto slash = [](char c) { return c == '/' || c == '\\'; };
  return at + 1 < s.size() && slash(s[at]) && slash(s[at + 1]);
}

#ifdef GOOGLE_URL_FUZZ_DIFFERENTIAL
// True when s is not valid UTF-8 (a truncated or overlong sequence, a
// surrogate, or a byte that cannot start a sequence).
bool InvalidUtf8(std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    const auto c = static_cast<unsigned char>(s[i]);
    size_t len;
    uint32_t cp;
    if (c < 0x80) {
      ++i;
      continue;
    } else if (c >= 0xc2 && c <= 0xdf) {
      len = 2;
      cp = c & 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
      len = 3;
      cp = c & 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      len = 4;
      cp = c & 0x07;
    } else {
      return true;
    }
    if (i + len > s.size()) return true;
    for (size_t k = 1; k < len; ++k) {
      const auto cc = static_cast<unsigned char>(s[i + k]);
      if ((cc & 0xc0) != 0x80) return true;
      cp = (cp << 6) | (cc & 0x3f);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
        cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
      return true;
    }
    i += len;
  }
  return false;
}

// True when the host of s (the authority that follows "scheme:" and any
// slashes or backslashes, after its last '@' and before a ":port") contains
// %2A, any case.
bool PercentStarInHost(std::string_view s) {
  const GoogleString t = Stripped(s);
  size_t at = 0;
  const size_t colon = t.find(':');
  if (colon != GoogleString::npos && t.find_first_of("/\\?#") > colon) {
    at = colon + 1;
  } else if (t.size() < 2 || (t[0] != '/' && t[0] != '\\') ||
             (t[1] != '/' && t[1] != '\\')) {
    return false;  // A relative reference without an authority.
  }
  while (at < t.size() && (t[at] == '/' || t[at] == '\\')) ++at;
  const size_t end = t.find_first_of("/\\?#", at);
  GoogleString host =
      t.substr(at, end == GoogleString::npos ? GoogleString::npos : end - at);
  const size_t userinfo_end = host.rfind('@');
  if (userinfo_end != GoogleString::npos) host = host.substr(userinfo_end + 1);
  if (host.empty() || host[0] != '[') {
    const size_t port = host.find(':');
    if (port != GoogleString::npos) host = host.substr(0, port);
  }
  for (char& c : host) c = std::tolower(static_cast<unsigned char>(c));
  return host.find("%2a") != GoogleString::npos;
}

// A byte ada percent-encodes in userinfo (ada 4.1.1's
// USERINFO_PERCENT_ENCODE): C0 controls, space, '"', '#', '/', ':', ';',
// '<', '=', '>', '?', '@', '[', '\\', ']', '^', '`', '{', '|', '}' and 0x7F
// and above.
bool EncodedInUserinfo(unsigned char c) {
  return c <= 0x20 || c >= 0x7F ||
         (c != 0 && std::strchr("\"#/:;<=>?@[\\]^`{|}", c) != nullptr);
}

// long-host-span: an upper bound on the host span (google_url_ada.cc's
// HostSpanTooLong: the authority, any userinfo included) of the URL ada
// writes for s, over ada's 1 KB limit.  A byte ada percent-encodes in
// userinfo counts as three, every other byte as one, plus 16 for an IP
// address written longer than it was read ("0" is written "0.0.0.0", at most
// six more bytes; an IPv6 address at most two more).  It is
// an upper bound for every class Compare() compares (-, invalid-utf8,
// pct-star-host), where the scheme is http(s) and the host is ASCII (a host
// byte, or escape, of 0x80 or above is the idn-host class): ada writes an
// ASCII host as it is, lowercased, or shorter (escapes decoded).  ada
// refuses such a URL, so that every Spec() it gives parses again to itself;
// googleurl may accept it.  Compare() allows only that difference: ada
// invalid.  The input text decides, as for the classes below.
bool MayHaveLongHostSpan(std::string_view s) {
  // The text as google_url_ada.cc's scan reads it: tabs and newlines
  // removed, leading C0 controls and spaces skipped, and the tail kept,
  // since the scan counts trailing ones in the span.  Every byte counts at
  // least one, so the bound is never below that span plus 16.
  GoogleString t;
  for (const char c : s) {
    if (c != '\t' && c != '\n' && c != '\r') t.push_back(c);
  }
  size_t lead = 0;
  while (lead < t.size() && static_cast<unsigned char>(t[lead]) <= 0x20) {
    ++lead;
  }
  t.erase(0, lead);
  size_t at = 0;
  if (t.size() >= 2 && (t[0] == '/' || t[0] == '\\') &&
      (t[1] == '/' || t[1] == '\\')) {
    at = 2;
  } else {
    const size_t colon = t.find(':');
    if (colon == GoogleString::npos || t.find_first_of("/\\?#") < colon) {
      return false;  // No scheme: a reference without an authority.
    }
    at = colon + 1;
  }
  while (at < t.size() && (t[at] == '/' || t[at] == '\\')) ++at;
  // Trailing C0 controls and spaces: the scan counts them, but ada trims
  // them before it parses, so they are never written.  They count one each,
  // not three.
  size_t tail = t.size();
  while (tail > at && static_cast<unsigned char>(t[tail - 1]) <= 0x20) {
    --tail;
  }
  size_t bound = 16;
  for (size_t i = at; i < t.size(); ++i) {
    const char c = t[i];
    if (c == '/' || c == '\\' || c == '?' || c == '#') break;
    bound +=
        i < tail && EncodedInUserinfo(static_cast<unsigned char>(c)) ? 3 : 1;
  }
  return bound > 1024;
}

// Differences outside the corpus classes (url_difference_class.h) that
// fuzzing has found and that are understood: the input text decides, never
// either parser's answer.  Each is a candidate for the next corpus
// version; until then it is listed here.  Returns nullptr for none.
//   invalid-utf8: the input holds bytes that are not valid UTF-8.  Where
//     googleurl writes U+FFFD (%EF%BF%BD) for them (userinfo, query,
//     fragment), ada percent-encodes the bytes as they are.  In a path both
//     percent-encode the bytes.  Only the parts that hold those bytes may
//     differ: Compare() still requires the same validity, scheme, host,
//     port, origin (without the userinfo) and path.
//   pct-star-host: the host holds %2A.  ada decodes it to '*' (as in the
//     star-host class), googleurl keeps %2A.  Compare() still requires the
//     same URL once googleurl's host is read with %2A as '*'.
// One more is decided apart, since it holds whatever else the input holds:
//   long-host-span: the host span ada would write may exceed its 1 KB limit
//     (MayHaveLongHostSpan()).  Compare() allows only ada invalid for it.
const char* FuzzFoundClass(const std::string_view* base,
                           std::string_view input) {
  if (InvalidUtf8(input) || (base != nullptr && InvalidUtf8(*base))) {
    return "invalid-utf8";
  }
  if (PercentStarInHost(input) ||
      (base != nullptr && PercentStarInHost(*base))) {
    return "pct-star-host";
  }
  return nullptr;
}

// The class of an input: a corpus class, else a class found by fuzzing,
// else "-".  The corpus's long-host class is left out: a long host is
// compared as a short one is, with ada's 1 KB limit allowed for by
// long-host-span, and a long IDNA host still falls in idn-host.
const char* DifferenceClass(const std::string_view* base,
                            std::string_view input) {
  const StringPiece input_sp(input.data(), input.size());
  const char* cls;
  if (base == nullptr) {
    cls = net_instaweb::UrlDifferenceClassWithoutLongHost(nullptr, input_sp);
  } else {
    const StringPiece base_sp(base->data(), base->size());
    cls = net_instaweb::UrlDifferenceClassWithoutLongHost(&base_sp, input_sp);
  }
  if (std::strcmp(cls, "-") != 0) return cls;
  const char* found = FuzzFoundClass(base, input);
  return found != nullptr ? found : "-";
}

// Components compared when both parsers give an http(s) URL the same Spec().
bool SameComponents(const GoogleUrl& a, const GoogleUrl& b) {
  return a.Scheme() == b.Scheme() && a.Host() == b.Host() &&
         a.HostAndPort() == b.HostAndPort() && a.Origin() == b.Origin() &&
         a.PathAndLeaf() == b.PathAndLeaf() &&
         a.PathSansLeaf() == b.PathSansLeaf() && a.Query() == b.Query() &&
         a.AllExceptLeaf() == b.AllExceptLeaf() &&
         a.AllExceptQuery() == b.AllExceptQuery() &&
         a.LeafWithQuery() == b.LeafWithQuery() &&
         a.ExtractFileName() == b.ExtractFileName() &&
         a.IntPort() == b.IntPort() &&
         a.EffectiveIntPort() == b.EffectiveIntPort();
}

// The two parsers' answers for one URL: same validity, same Spec() and,
// for http(s), same components; or a known class.
void PrintBoth(const GoogleUrl& ada, const GoogleUrl& gurl) {
  std::fprintf(stderr, "  ada:       %s \"%s\"\n  googleurl: %s \"%s\"\n",
               ada.IsAnyValid() ? "valid" : "invalid",
               Escaped(ada.UncheckedSpec()).c_str(),
               gurl.IsAnyValid() ? "valid" : "invalid",
               Escaped(gurl.UncheckedSpec()).c_str());
}

// GoogleUrl::Origin() is the spec up to the path, userinfo included; the
// origin proper leaves the userinfo out.
GoogleString OriginSansUserinfo(const GoogleUrl& url) {
  GoogleString origin = url.Origin().as_string();
  const size_t scheme_end = origin.find("://");
  const size_t at = origin.rfind('@');
  if (scheme_end != GoogleString::npos && at != GoogleString::npos &&
      at > scheme_end) {
    origin.erase(scheme_end + 3, at - scheme_end - 2);
  }
  return origin;
}

// text with every %2A (any case) read as '*'.  Applied to host text only.
GoogleString StarHost(StringPiece text) {
  GoogleString out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && text[i + 1] == '2' &&
        (text[i + 2] == 'A' || text[i + 2] == 'a')) {
      out.push_back('*');
      i += 2;
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

// googleurl's spec with %2A (any case) in its host read as '*'.
GoogleString StarHostSpec(const GoogleUrl& gurl) {
  const StringPiece spec = gurl.Spec();
  const StringPiece host = gurl.Host();
  if (host.data() < spec.data() ||
      host.data() + host.size() > spec.data() + spec.size()) {
    return spec.as_string();
  }
  const size_t begin = host.data() - spec.data();
  const GoogleString mapped = StarHost(host);
  return StrCat(spec.substr(0, begin), mapped,
                spec.substr(begin + host.size()));
}

// The two parsers' answers for one URL: same validity, same Spec() and,
// for http(s), same components; or a known class.  Two fuzz-found classes
// narrow the comparison instead of skipping it (FuzzFoundClass()), and
// long_host_span allows ada, and only ada, to refuse the URL.
void Compare(const GoogleUrl& ada, const GoogleUrl& gurl, const char* cls,
             bool long_host_span, std::string_view base,
             std::string_view input) {
  if (long_host_span && !ada.IsAnyValid()) {
    return;  // long-host-span: ada's limit refused it.
  }
  const bool invalid_utf8 = std::strcmp(cls, "invalid-utf8") == 0;
  const bool star_host = std::strcmp(cls, "pct-star-host") == 0;
  if (std::strcmp(cls, "-") != 0 && !invalid_utf8 && !star_host) {
    return;
  }
  if (ada.IsAnyValid() != gurl.IsAnyValid()) {
    PrintBoth(ada, gurl);
    Fail("unclassified difference: validity", base, input);
  }
  if (!ada.IsAnyValid()) {
    return;
  }
  if (ada.IsWebValid() != gurl.IsWebValid()) {
    PrintBoth(ada, gurl);
    Fail("unclassified difference: IsWebValid()", base, input);
  }
  if (invalid_utf8) {
    // Only the userinfo, query and fragment may differ.  googleurl's host is
    // read with %2A as '*' (ada always decodes it there), so an input that
    // is in the pct-star-host class as well is compared the same way.
    if (ada.IsWebValid() &&
        !(ada.Scheme() == gurl.Scheme() &&
          ada.Host() == StarHost(gurl.Host()) &&
          ada.HostAndPort() == StarHost(gurl.HostAndPort()) &&
          OriginSansUserinfo(ada) == StarHost(OriginSansUserinfo(gurl)) &&
          ada.PathSansQuery() == gurl.PathSansQuery() &&
          ada.EffectiveIntPort() == gurl.EffectiveIntPort())) {
      PrintBoth(ada, gurl);
      Fail(
          "unclassified difference: invalid-utf8 input differs outside "
          "the userinfo, query and fragment",
          base, input);
    }
    return;
  }
  if (star_host) {
    if (ada.Spec() != StarHostSpec(gurl)) {
      PrintBoth(ada, gurl);
      Fail(
          "unclassified difference: pct-star-host input differs beyond "
          "%2A read as '*' in the host",
          base, input);
    }
    return;
  }
  if (ada.Spec() != gurl.Spec()) {
    PrintBoth(ada, gurl);
    Fail("unclassified difference: Spec()", base, input);
  }
  if (ada.IsWebValid() && !SameComponents(ada, gurl)) {
    PrintBoth(ada, gurl);
    Fail("unclassified difference: components", base, input);
  }
}
#endif

void CheckOne(const uint8_t* data, size_t size) {
  if (size == 0) return;
  const bool resolve = (data[0] & 1) != 0;
  std::string_view rest(reinterpret_cast<const char*>(data + 1), size - 1);
  std::string_view base;
  std::string_view input = rest;
  if (resolve) {
    const size_t nl = rest.find('\n');
    base = rest.substr(0, nl);
    input =
        nl == std::string_view::npos ? std::string_view() : rest.substr(nl + 1);
  }
  const StringPiece base_sp(base.data(), base.size());
  const StringPiece input_sp(input.data(), input.size());

  ScopedUrlBackendForTesting on_ada(&kAdaUrlBackend);
  if (!resolve) {
    const GoogleUrl url(input_sp);
    CheckUrl(url, base, input);
#ifdef GOOGLE_URL_FUZZ_DIFFERENTIAL
    ScopedUrlBackendForTesting on_gurl(&kGurlUrlBackend);
    const GoogleUrl gurl(input_sp);
    Compare(url, gurl, DifferenceClass(nullptr, input),
            MayHaveLongHostSpan(input), base, input);
#endif
    return;
  }
  const GoogleUrl base_url(base_sp);
  CheckUrl(base_url, base, input);
  const GoogleUrl url(base_url, input_sp);
  CheckUrl(url, base, input);
  if (base_url.IsWebValid() && url.IsWebValid() &&
      url.HostAndPort() != base_url.HostAndPort() &&
      !ReferenceCarriesAuthority(input, url)) {
    Fail("the result's host comes from a reference without an authority", base,
         input);
  }
#ifdef GOOGLE_URL_FUZZ_DIFFERENTIAL
  ScopedUrlBackendForTesting on_gurl(&kGurlUrlBackend);
  const GoogleUrl gurl_base(base_sp);
  const char* base_class = DifferenceClass(nullptr, base);
  Compare(base_url, gurl_base, base_class, MayHaveLongHostSpan(base), base,
          input);
  if (std::strcmp(base_class, "-") != 0 ||
      base_url.IsAnyValid() != gurl_base.IsAnyValid()) {
    // A classified base: the resolutions may differ because the bases do.
    return;
  }
  const GoogleUrl gurl(gurl_base, input_sp);
  Compare(url, gurl, DifferenceClass(&base, input), MayHaveLongHostSpan(input),
          base, input);
#endif
}

void CheckString(std::string_view s) {
  CheckOne(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// The seeds start with a shape byte that may be NUL.
size_t SeedSize(const char* seed) {
  return seed[0] == '\0' ? 1 + std::strlen(seed + 1) : std::strlen(seed);
}

}  // namespace

#ifdef GOOGLE_URL_LIBFUZZER
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  CheckOne(data, size);
  return 0;
}
#else
int main(int argc, char** argv) {
  if (argc > 1) {
    const std::string_view arg1(argv[1]);
    constexpr std::string_view kDumpPrefix = "--dump_corpus=";
    if (arg1.substr(0, kDumpPrefix.size()) == kDumpPrefix) {
      const std::string dir(arg1.substr(kDumpPrefix.size()));
      std::error_code ec;
      std::filesystem::create_directories(dir, ec);
      if (ec) {
        std::fprintf(stderr, "dump_corpus: cannot create %s: %s\n", dir.c_str(),
                     ec.message().c_str());
        return 1;
      }
      size_t written = 0;
      for (const char* seed : kSeeds) {
        char path[4096];
        std::snprintf(path, sizeof(path), "%s/seed-%02zu", dir.c_str(),
                      written);
        FILE* f = std::fopen(path, "wb");
        if (f == nullptr) {
          std::fprintf(stderr, "dump_corpus: cannot write %s\n", path);
          return 1;
        }
        const size_t len = SeedSize(seed);
        const bool short_write = std::fwrite(seed, 1, len, f) != len;
        if (std::fclose(f) != 0 || short_write) {
          std::fprintf(stderr, "dump_corpus: write failed on %s\n", path);
          return 1;
        }
        ++written;
      }
      for (const GoogleString& seed : LongSeeds()) {
        char path[4096];
        std::snprintf(path, sizeof(path), "%s/seed-%02zu", dir.c_str(),
                      written);
        FILE* f = std::fopen(path, "wb");
        if (f == nullptr) {
          std::fprintf(stderr, "dump_corpus: cannot write %s\n", path);
          return 1;
        }
        const bool short_write =
            std::fwrite(seed.data(), 1, seed.size(), f) != seed.size();
        if (std::fclose(f) != 0 || short_write) {
          std::fprintf(stderr, "dump_corpus: write failed on %s\n", path);
          return 1;
        }
        ++written;
      }
      std::fprintf(stderr, "dump_corpus: wrote %zu seeds to %s\n", written,
                   dir.c_str());
      return 0;
    }
  }
  for (const char* seed : kSeeds) {
    CheckString(std::string_view(seed, SeedSize(seed)));
  }
  const std::vector<GoogleString> long_seeds = LongSeeds();
  for (const GoogleString& seed : long_seeds) {
    CheckString(seed);
  }
  size_t files = 0;
  for (int i = 1; i < argc; ++i) {
    FILE* f = std::fopen(argv[i], "rb");
    if (f == nullptr) {
      std::fprintf(stderr, "skip: cannot read %s\n", argv[i]);
      continue;
    }
    std::string input;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
      input.append(buf, n);
    }
    std::fclose(f);
    CheckString(input);
    ++files;
  }
  std::fprintf(stderr,
               "google_url fuzz harness (%s): %zu seeds clean; %zu files "
               "replayed clean\n",
#ifdef GOOGLE_URL_FUZZ_DIFFERENTIAL
               "invariants and differential",
#else
               "invariants",
#endif
               sizeof(kSeeds) / sizeof(kSeeds[0]) + long_seeds.size(), files);
  return 0;
}
#endif

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The parser behind GoogleUrl.  GoogleUrl keeps its public API; the library
// that parses, resolves and serializes a URL sits behind this interface.
// Two implementations exist: googleurl (google_url_gurl.cc) and ada
// (google_url_ada.cc).  Each is its own library with its own names, so one
// binary can link both; the build flag
// //pagespeed/kernel/http:url_backend picks the one GoogleUrl uses.
//
// This header is internal to GoogleUrl, its tests, benchmarks and fuzzers.
// Everything else uses GoogleUrl.

#ifndef PAGESPEED_KERNEL_HTTP_GOOGLE_URL_BACKEND_H_
#define PAGESPEED_KERNEL_HTTP_GOOGLE_URL_BACKEND_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// The port value meaning "no port", as googleurl's url::PORT_UNSPECIFIED.
inline constexpr int kUrlPortUnspecified = -1;

// A range in a URL spec, as googleurl's url::Component: len == -1 means the
// component is absent, len == 0 that it is present and empty.
struct UrlComponent {
  int begin = 0;
  int len = -1;

  bool is_valid() const { return len != -1; }
  bool is_nonempty() const { return len > 0; }
  int end() const { return begin + len; }
};

// The components of a spec, with googleurl's url::Parsed meaning: the scheme
// without its ':', the query without its '?', the fragment without its '#',
// the port without its ':'.  The host of an IPv6 literal keeps its brackets.
struct UrlParts {
  UrlComponent scheme;
  UrlComponent username;
  UrlComponent password;
  UrlComponent host;
  UrlComponent port;
  UrlComponent path;
  UrlComponent query;
  UrlComponent ref;
};

// One parsed URL.  A backend sets is_valid_, spec_ and parts_ whenever its
// URL changes; spec_ points into storage the backend owns and is followed
// by a NUL, so spec_c_str() can hand out spec_.data().
class UrlBackend {
 public:
  UrlBackend() = default;
  UrlBackend(const UrlBackend&) = delete;
  UrlBackend& operator=(const UrlBackend&) = delete;
  virtual ~UrlBackend() = default;

  bool is_valid() const { return is_valid_; }

  // The URL text, valid or not.  For a valid URL it is the serialization;
  // for an invalid one it is whatever the backend kept (googleurl keeps its
  // partial canonicalization, ada keeps the raw input).  Never use it to
  // build a fetch or a cache key.
  StringPiece possibly_invalid_spec() const { return spec_; }
  const char* possibly_invalid_spec_c_str() const { return spec_.data(); }

  // The serialization of a valid URL.  An invalid URL with a non-empty spec
  // is a caller bug: it is reported and the result is empty.
  StringPiece spec() const {
    if (is_valid_ || spec_.empty()) {
      return spec_;
    }
    ReportInvalidSpecAccess();
    // An empty string with valid data, as googleurl returns.
    return StringPiece("", 0);
  }

  const UrlParts& parts() const { return parts_; }

  // A new URL of the same backend: a copy, the resolution of relative
  // against this URL, or this URL with its query replaced by escaped_query.
  // Resolving against an invalid URL, or a resolution that fails, gives an
  // empty invalid URL, as googleurl's GURL::Resolve does.  Replacing the
  // query of an invalid URL gives an empty invalid URL.
  virtual UrlBackend* Clone() const = 0;
  virtual UrlBackend* Resolve(StringPiece relative) const = 0;
  virtual UrlBackend* ReplaceQuery(const GoogleString& escaped_query) const = 0;

  // The last path segment up to its first ';' (as GURL::ExtractFileName).
  virtual GoogleString ExtractFileName() const = 0;
  // The explicit port, or kUrlPortUnspecified.
  virtual int IntPort() const = 0;
  // The explicit port, else the scheme's default, else kUrlPortUnspecified.
  virtual int EffectiveIntPort() const = 0;

 protected:
  // Called by spec() on an invalid URL with a non-empty spec.
  virtual void ReportInvalidSpecAccess() const = 0;

  bool is_valid_ = false;
  StringPiece spec_{""};
  UrlParts parts_;
};

// The operations of one backend that need no URL object.  Every field is a
// plain function pointer, so the tables below are constant-initialized and
// usable from any static initializer.
struct UrlBackendOps {
  const char* name;
  // An empty invalid URL.
  UrlBackend* (*new_empty)();
  // spec parsed as an absolute URL.  An invalid result keeps what the
  // backend keeps for possibly_invalid_spec().
  UrlBackend* (*parse)(StringPiece spec);
  // See GoogleUrl::CanonicalizePath.
  GoogleString (*canonicalize_path)(StringPiece path);
  // See GoogleUrl::DefaultPortForScheme.
  int (*default_port_for_scheme)(StringPiece lower_ascii_scheme);
};

// Defined by google_url_gurl.cc and google_url_ada.cc respectively; a
// binary may link either or both.
extern const UrlBackendOps kGurlUrlBackend;
extern const UrlBackendOps kAdaUrlBackend;

// Whether the ada backend refuses input, as written, for the length of its
// host span (HostSpanTooLong in google_url_ada.cc), before parsing it.
// Tests only.
bool AdaHostSpanTooLongForTest(StringPiece input);

// The backend GoogleUrl uses: the one the build selected, unless a test
// replaced it.
const UrlBackendOps& ActiveUrlBackend();

// Makes GoogleUrl use ops (nullptr: the build's backend again) for every URL
// created afterwards.  Tests, benchmarks and fuzzers only, before any other
// thread uses GoogleUrl.  A URL keeps the backend it was created with:
// resolving against it or copying it stays on that backend.
void SetUrlBackendForTesting(const UrlBackendOps* ops);

class ScopedUrlBackendForTesting {
 public:
  explicit ScopedUrlBackendForTesting(const UrlBackendOps* ops)
      : previous_(&ActiveUrlBackend()) {
    SetUrlBackendForTesting(ops);
  }
  ~ScopedUrlBackendForTesting() { SetUrlBackendForTesting(previous_); }
  ScopedUrlBackendForTesting(const ScopedUrlBackendForTesting&) = delete;
  ScopedUrlBackendForTesting& operator=(const ScopedUrlBackendForTesting&) =
      delete;

 private:
  const UrlBackendOps* previous_;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_GOOGLE_URL_BACKEND_H_

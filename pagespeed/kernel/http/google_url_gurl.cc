// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The googleurl backend of GoogleUrl: every operation is the GURL call
// GoogleUrl made before the backend seam existed.

#include <string>
#include <string_view>
#include <utility>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url_backend.h"
#undef DISALLOW_COPY_AND_ASSIGN  // Will be redefined below.
#include "url/gurl.h"
#include "url/third_party/mozilla/url_parse.h"
#include "url/url_canon.h"
#include "url/url_canon_stdstring.h"

namespace net_instaweb {
namespace {

static_assert(url::PORT_UNSPECIFIED == kUrlPortUnspecified,
              "GoogleUrl's unspecified port must be googleurl's");

UrlComponent FromGurl(const url::Component& component) {
  UrlComponent result;
  result.begin = component.begin;
  result.len = component.len;
  return result;
}

class GurlBackend : public UrlBackend {
 public:
  GurlBackend() { Sync(); }
  explicit GurlBackend(StringPiece spec)
      : gurl_(std::string_view(spec.data(), spec.size())) {
    Sync();
  }
  explicit GurlBackend(const GURL& gurl) : gurl_(gurl) { Sync(); }
  explicit GurlBackend(GURL&& gurl) : gurl_(std::move(gurl)) { Sync(); }

  UrlBackend* Clone() const override { return new GurlBackend(gurl_); }

  UrlBackend* Resolve(StringPiece relative) const override {
    return new GurlBackend(
        gurl_.Resolve(std::string_view(relative.data(), relative.size())));
  }

  UrlBackend* ReplaceQuery(const GoogleString& escaped_query) const override {
    GURL::Replacements replace_query;
    replace_query.SetQueryStr(escaped_query.c_str());
    return new GurlBackend(gurl_.ReplaceComponents(replace_query));
  }

  GoogleString ExtractFileName() const override {
    return gurl_.ExtractFileName();
  }
  int IntPort() const override { return gurl_.IntPort(); }
  int EffectiveIntPort() const override { return gurl_.EffectiveIntPort(); }

 protected:
  void ReportInvalidSpecAccess() const override {
    // GURL::spec() reports the access itself.
    static_cast<void>(gurl_.spec());
  }

 private:
  void Sync() {
    is_valid_ = gurl_.is_valid();
    spec_ = gurl_.possibly_invalid_spec();
    const url::Parsed& parsed = gurl_.parsed_for_possibly_invalid_spec();
    parts_.scheme = FromGurl(parsed.scheme);
    parts_.username = FromGurl(parsed.username);
    parts_.password = FromGurl(parsed.password);
    parts_.host = FromGurl(parsed.host);
    parts_.port = FromGurl(parsed.port);
    parts_.path = FromGurl(parsed.path);
    parts_.query = FromGurl(parsed.query);
    parts_.ref = FromGurl(parsed.ref);
  }

  GURL gurl_;
};

UrlBackend* NewEmpty() { return new GurlBackend(); }

UrlBackend* Parse(StringPiece spec) { return new GurlBackend(spec); }

GoogleString CanonicalizePath(StringPiece path) {
  GoogleString buffer;
  url::StdStringCanonOutput output(&buffer);
  url::Component in_range, out_range;
  in_range.begin = 0;
  in_range.len = path.size();

  url::CanonicalizePath(
      path.data(), in_range, &output,
      &out_range);  // NOLINT(bugprone-suspicious-stringview-data-usage)
  output.Complete();
  return buffer.substr(out_range.begin, out_range.len);
}

int DefaultPortForScheme(StringPiece scheme) {
  return url::DefaultPortForScheme(scheme.data(), scheme.size());
}

}  // namespace

extern const UrlBackendOps kGurlUrlBackend;
constinit const UrlBackendOps kGurlUrlBackend = {
    "googleurl", &NewEmpty, &Parse, &CanonicalizePath, &DefaultPortForScheme,
};

}  // namespace net_instaweb

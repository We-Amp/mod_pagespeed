// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The decisions that compare URL text against configuration, on the URL
// parser this build uses (--//pagespeed/kernel/http:url_backend): domain
// authorization, Content-Security-Policy host sources, Allow/Disallow, cache
// invalidation, LoadFromFile, .pagespeed. names and the URLs written back
// into a page.  The two parsers write a few rare URL forms differently (an
// internationalized host, a '|' in a path, an escaped dot inside a path
// segment, a '*' or a space in a host, encoded IPv6 hosts).  Each row states
// the answer for both parsers; where they differ the row names the form, and
// the answer on either parser never authorizes, fetches or emits more than
// the configuration says.

#include <memory>

#include "net/instaweb/rewriter/public/csp.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/file_load_policy.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {
namespace {

// "bücher.de" in UTF-8 and in its ASCII (punycode) form.
const char kUnicodeHost[] =
    "b\xc3\xbc"
    "cher.de";
const char kPunycodeHost[] = "xn--bcher-kva.de";

// --- Domain authorization -----------------------------------------------

class DomainAuthorizationTest : public testing::Test {
 protected:
  DomainAuthorizationTest()
      : handler_(new NullMutex), page_("http://www.example.com/index.html") {}

  bool Add(StringPiece domain) { return lawyer_.AddDomain(domain, &handler_); }

  bool Authorized(StringPiece url) {
    GoogleUrl gurl(url);
    return lawyer_.IsDomainAuthorized(page_, gurl);
  }

  MockMessageHandler handler_;
  DomainLawyer lawyer_;
  GoogleUrl page_;
};

// An internationalized host in a URL is valid only on ada, which reports it
// in punycode.  A configured domain written in Unicode is converted to that
// form on ada, so the two compare equal; on googleurl it is kept as written
// and no URL matches it, as before.
TEST_F(DomainAuthorizationTest, UnicodeConfigAuthorizesPunycodeHost) {
  ASSERT_TRUE(Add(kUnicodeHost));
  const GoogleString unicode_url = StrCat("http://", kUnicodeHost, "/a.css");
  const GoogleString punycode_url = StrCat("http://", kPunycodeHost, "/a.css");
  EXPECT_EQ(UrlBackendIsAda(), Authorized(unicode_url));
  EXPECT_EQ(UrlBackendIsAda(), Authorized(punycode_url));
  // Case and width are folded by the conversion.
  DomainLawyer upper;
  ASSERT_TRUE(
      upper.AddDomain("B\xc3\x9c"
                      "CHER.de",
                      &handler_));
  GoogleUrl punycode(punycode_url);
  EXPECT_EQ(UrlBackendIsAda(), upper.IsDomainAuthorized(page_, punycode));
  // Nothing else is authorized by the entry.
  EXPECT_FALSE(Authorized("http://bucher.de/a.css"));
  EXPECT_FALSE(Authorized("http://xn--bcher-kva.de.evil.com/a.css"));
  EXPECT_FALSE(Authorized("http://evil.com/xn--bcher-kva.de/a.css"));
}

TEST_F(DomainAuthorizationTest, PunycodeConfigAuthorizesBothSpellings) {
  ASSERT_TRUE(Add(kPunycodeHost));
  EXPECT_TRUE(Authorized(StrCat("http://", kPunycodeHost, "/a.css")));
  EXPECT_EQ(UrlBackendIsAda(),
            Authorized(StrCat("http://", kUnicodeHost, "/a.css")));
}

TEST_F(DomainAuthorizationTest, UnicodeWildcardIsConvertedLabelByLabel) {
  ASSERT_TRUE(Add(StrCat("*.", kUnicodeHost)));
  EXPECT_EQ(UrlBackendIsAda(),
            Authorized(StrCat("http://www.", kUnicodeHost, "/a.css")));
  EXPECT_EQ(UrlBackendIsAda(),
            Authorized(StrCat("http://www.", kPunycodeHost, "/a.css")));
  // "*." matches subdomains only.
  EXPECT_FALSE(Authorized(StrCat("http://", kPunycodeHost, "/a.css")));
  EXPECT_FALSE(Authorized("http://www.example.org/a.css"));
}

// On ada a Unicode entry that cannot be read as a domain name is refused
// with a message, rather than kept in a form nothing will match.
TEST_F(DomainAuthorizationTest, UnreadableUnicodeEntriesAreRefused) {
  const char* const kRefused[] = {
      // A wildcard character in a Unicode label.
      "*b\xc3\xbc"
      "cher.de",
      // Forms that turn out to name an address once mapped (fullwidth
      // digits, the ideographic full stop): addresses are written in ASCII.
      "\xef\xbc\x91\xef\xbc\x92\xef\xbc\x97.0.0.1",
      "127\xe3\x80\x82"
      "0\xe3\x80\x82"
      "0\xe3\x80\x82"
      "1",
      // A forbidden code point.
      "b\xc3\xbc"
      "cher<.de",
      // Characters that map to a wildcard character: an entry must never
      // become a wildcard it was not written as (fullwidth and small
      // asterisk).
      "\xef\xbc\x8a.example.com",
      "\xef\xbc\x8a",
      "a\xef\xb9\xa1"
      "b.example.com",
      "*.a\xef\xbc\x8a"
      "b.com",
      // Text that only a whole-URL parse would read as another host, or as a
      // host plus a fragment or a path.
      "b\xc3\xbc"
      "cher.de@evil.com",
      "b\xc3\xbc"
      "cher#x.evil.com",
      "b\xc3\xbc"
      "cher\\evil.com",
      "b\xc3\xbc"
      "cher%2Ede",
      // A wildcard entry whose labels map to an address.
      "\xef\xbc\x91\xef\xbc\x92\xef\xbc\x97.0.0.*",
      "*.0x\xef\xbc\x97"
      "f",
      // Fullwidth solidus, commercial at and colon map to '/', '@', ':'.
      "b\xc3\xbc"
      "cher\xef\xbc\x8f"
      "evil.com",
      "b\xc3\xbc"
      "cher\xef\xbc\xa0"
      "evil.com",
      "b\xc3\xbc"
      "cher\xef\xbc\x9a"
      "80",
      // A dot written as U+3002, U+FF0E or U+FF61 inside a wildcard entry's
      // label would change which labels the wildcard covers.
      "*.b\xc3\xbc"
      "cher\xe3\x80\x82"
      "de",
      "*.b\xc3\xbc"
      "cher\xef\xbc\x8e"
      "de",
      "*.b\xc3\xbc"
      "cher\xef\xbd\xa1"
      "de",
  };
  for (const char* entry : kRefused) {
    DomainLawyer lawyer;
    const int before = handler_.MessagesOfType(kWarning);
    EXPECT_EQ(!UrlBackendIsAda(), lawyer.AddDomain(entry, &handler_)) << entry;
    EXPECT_EQ(UrlBackendIsAda() ? before + 1 : before,
              handler_.MessagesOfType(kWarning))
        << entry;
    const char* const kNever[] = {
        "http://127.0.0.1/a.css",       "http://evil.com/a.css",
        "http://www.example.com/a.css", "http://xn--bcher-kva.de/a.css",
        "http://a.example.com/a.css",   "http://x.a.b.com/a.css",
    };
    for (const char* url : kNever) {
      GoogleUrl gurl(url);
      EXPECT_FALSE(
          lawyer.IsDomainAuthorized(GoogleUrl("http://page.test/"), gurl))
          << entry << " " << url;
    }
  }
}

// In a host without wildcards, U+3002, U+FF0E and U+FF61 separate labels as
// a dot does.
TEST_F(DomainAuthorizationTest, UnicodeFullStopsSeparateLabels) {
  const char* const kStops[] = {"\xe3\x80\x82", "\xef\xbc\x8e", "\xef\xbd\xa1"};
  for (const char* stop : kStops) {
    DomainLawyer lawyer;
    ASSERT_TRUE(
        lawyer.AddDomain(StrCat("b\xc3\xbc", "cher", stop, "de"), &handler_))
        << stop;
    GoogleUrl punycode(StrCat("http://", kPunycodeHost, "/a.css"));
    EXPECT_EQ(UrlBackendIsAda(), lawyer.IsDomainAuthorized(page_, punycode))
        << stop;
  }
}

// Every spelling of an IPv4 address is read as its dotted-decimal form before
// it is compared, so an entry for one address authorizes exactly that
// address and an entry for a name never authorizes an address.
TEST_F(DomainAuthorizationTest, AddressFormsCompareCanonically) {
  ASSERT_TRUE(Add("127.0.0.1"));
  ASSERT_TRUE(Add("example.org"));
  const char* const kLoopback[] = {
      "http://0x7f.1/a.css",          "http://2130706433/a.css",
      "http://0177.0.0.1/a.css",      "http://127.1/a.css",
      "http://%31%32%37.0.0.1/a.css",
  };
  for (const char* url : kLoopback) {
    EXPECT_TRUE(Authorized(url)) << url;
  }
  // The forms only ada reads through IDNA mapping.
  EXPECT_EQ(UrlBackendIsAda(),
            Authorized("http://\xef\xbc\x91\xef\xbc\x92\xef\xbc\x97.0.0.1/"));
  EXPECT_EQ(UrlBackendIsAda(), Authorized("http://127\xe3\x80\x82"
                                          "0\xe3\x80\x82"
                                          "0\xe3\x80\x82"
                                          "1/"));
  EXPECT_FALSE(Authorized("http://127.0.0.2/a.css"));
  EXPECT_FALSE(Authorized("http://[::1]/a.css"));
  EXPECT_FALSE(Authorized("http://[::ffff:127.0.0.1]/a.css"));

  DomainLawyer name_only;
  ASSERT_TRUE(name_only.AddDomain("localhost", &handler_));
  for (const char* url : kLoopback) {
    GoogleUrl gurl(url);
    EXPECT_FALSE(name_only.IsDomainAuthorized(page_, gurl)) << url;
  }
}

// IPv6 hosts written with escapes are read as an address by googleurl and
// refused by ada; neither reads them as an address the entry does not name.
TEST_F(DomainAuthorizationTest, EncodedIpv6HostsNeverWidenAuthorization) {
  ASSERT_TRUE(Add("[::1]"));
  EXPECT_TRUE(Authorized("http://[::1]/a.css"));
  EXPECT_TRUE(Authorized("http://[0:0::1]/a.css"));
  // Class ipv6-host-form: ada refuses these hosts; googleurl may read them
  // as an address, and is then authorized only for the address the entry
  // names.
  const char* const kEncoded[] = {
      "http://%5B::1%5D/a.css",
      "http://[::%31]/a.css",
      "http://%5B::2%5D/a.css",
      "http://[::1.2.3.04]/a.css",
  };
  for (const char* spec : kEncoded) {
    GoogleUrl url(spec);
    if (UrlBackendIsAda()) {
      EXPECT_FALSE(url.IsAnyValid()) << spec;
    }
    const bool names_loopback = url.IsWebValid() && url.Host() == "[::1]";
    EXPECT_EQ(names_loopback, Authorized(spec)) << spec;
  }
  EXPECT_FALSE(Authorized("http://[::2]/a.css"));
}

// Userinfo never authorizes by its text: the authority's host decides, and a
// URL with userinfo is not matched by an entry for its host either.
TEST_F(DomainAuthorizationTest, UserinfoNeverAuthorizes) {
  ASSERT_TRUE(Add("example.org"));
  ASSERT_TRUE(Add("*.example.net"));
  const char* const kRefused[] = {
      "http://example.org@evil.com/a.css",
      "http://example.org:80@evil.com/a.css",
      "http://www.example.net@evil.com/a.css",
      "http://u:p@example.org/a.css",
      "http://example.org%40evil.com/a.css",
  };
  for (const char* url : kRefused) {
    EXPECT_FALSE(Authorized(url)) << url;
  }
  EXPECT_TRUE(Authorized("http://example.org/a.css"));
}

// A space in a host: googleurl accepts it (escaped), ada refuses the URL.
// A '*' in a host: googleurl escapes it, ada keeps it; configured wildcards
// are matched as text against either form.
TEST_F(DomainAuthorizationTest, FlippedHostFormsAgainstWildcards) {
  ASSERT_TRUE(Add("*.example.com"));
  // Class space-in-host: authorized only where the URL is valid at all.
  EXPECT_EQ(!UrlBackendIsAda(), Authorized("http://a b.example.com/a.css"));
  // Class star-host: valid on both, and the wildcard covers both spellings.
  EXPECT_TRUE(Authorized("http://*.example.com/a.css"));
  EXPECT_TRUE(Authorized("http://a*b.example.com/a.css"));
  EXPECT_FALSE(Authorized("http://*.example.org/a.css"));
  EXPECT_FALSE(Authorized("http://example.com.*/a.css"));
}

// A host written "%2A": ada decodes it to '*', googleurl keeps "%2A" (class
// pct-star-host).  A URL's host is only ever matched against configured
// patterns, never used as one, so a decoded '*' never authorizes other hosts,
// and an entry without a wildcard never matches it.
TEST_F(DomainAuthorizationTest, EscapedStarHostIsNeverAWildcard) {
  ASSERT_TRUE(Add("a.example.com"));
  ASSERT_TRUE(Add("*.example.net"));
  const char* const kRefused[] = {
      "http://%2A.example.com/a.css",
      "http://%2a/a.css",
      "http://a%2Ab.example.com/a.css",
      "http://%2A.example.org/a.css",
      "http://%2A/a.css",
  };
  for (const char* spec : kRefused) {
    EXPECT_FALSE(Authorized(spec)) << spec;
  }
  GoogleUrl star("http://%2A.example.com/a.css");
  ASSERT_TRUE(star.IsWebValid());
  EXPECT_EQ(UrlBackendIsAda() ? "*.example.com" : "%2A.example.com",
            star.Host());
  // A wildcard entry covers the host under either spelling, as it covers a
  // literal '*'.
  EXPECT_TRUE(Authorized("http://%2A.example.net/a.css"));
  // The authorized host is still that URL alone: the entry for a.example.com
  // and the URL with a decoded '*' never meet.
  DomainLawyer star_entry;
  ASSERT_TRUE(star_entry.AddDomain("%2A.example.com", &handler_));
  GoogleUrl other("http://b.example.com/a.css");
  EXPECT_FALSE(star_entry.IsDomainAuthorized(page_, other));
}

// A '?' wildcard matches the one character ada decodes "%2A" to; googleurl
// keeps the escape, which '?' cannot match (class pct-star-host).
TEST_F(DomainAuthorizationTest, QuestionWildcardAgainstEscapedStar) {
  ASSERT_TRUE(Add("a?b.example.com"));
  EXPECT_EQ(UrlBackendIsAda(), Authorized("http://a%2Ab.example.com/a.css"));
  EXPECT_TRUE(Authorized("http://axb.example.com/a.css"));
  EXPECT_FALSE(Authorized("http://ab.example.com/a.css"));
}

// Mapping writes the configured target, and the fetch sees the host that
// GoogleUrl reports, never a host only another parser would read.
TEST_F(DomainAuthorizationTest, MappedOriginAndHostHeader) {
  GoogleString out, host_header;
  bool is_proxy = false;
  if (UrlBackendIsAda()) {
    // On googleurl a Unicode entry is not a valid URL at all and mapping
    // from it is not meaningful; on ada it is converted when it is added.
    ASSERT_TRUE(lawyer_.AddOriginDomainMapping("origin.example.org",
                                               kUnicodeHost, "", &handler_));
    const GoogleString punycode_url =
        StrCat("http://", kPunycodeHost, "/a.css");
    ASSERT_TRUE(lawyer_.MapOrigin(punycode_url, &out, &host_header, &is_proxy));
    EXPECT_EQ("http://origin.example.org/a.css", out);
    EXPECT_EQ(kPunycodeHost, host_header);
  }
  ASSERT_TRUE(lawyer_.AddOriginDomainMapping("origin.example.org",
                                             "*.example.com", "", &handler_));
  // A URL GoogleUrl refuses is never mapped or fetched (class
  // space-in-host: valid only on googleurl).
  out.clear();
  host_header.clear();
  EXPECT_EQ(!UrlBackendIsAda(),
            lawyer_.MapOrigin("http://a b.example.com/x", &out, &host_header,
                              &is_proxy));
  if (UrlBackendIsAda()) {
    EXPECT_TRUE(out.empty());
    EXPECT_TRUE(host_header.empty());
  } else {
    EXPECT_EQ("http://origin.example.org/x", out);
    EXPECT_EQ("a%20b.example.com", host_header);
  }
  // The host header is the host GoogleUrl reports for a '*' host.
  ASSERT_TRUE(lawyer_.MapOrigin("http://a*b.example.com/x", &out, &host_header,
                                &is_proxy));
  EXPECT_EQ("http://origin.example.org/x", out);
  EXPECT_EQ(UrlBackendIsAda() ? "a*b.example.com" : "a%2Ab.example.com",
            host_header);
}

// --- Content-Security-Policy host sources -------------------------------

bool CspAllows(StringPiece policy, StringPiece url) {
  std::unique_ptr<CspPolicy> csp(CspPolicy::Parse(policy));
  if (csp == nullptr) {
    return false;
  }
  GoogleUrl origin("http://www.example.com/index.html");
  GoogleUrl gurl(url);
  return csp->CanLoadUrl(CspDirective::kImgSrc, origin, gurl);
}

// A host source is ASCII by grammar; a host source written in Unicode is not
// a host source, on either parser, and matches nothing.  A punycode host
// source matches the punycode host ada reports for an internationalized URL.
TEST(CspHostSourceTest, ComparesPunycodeOnBothSides) {
  const GoogleString unicode_url = StrCat("http://", kUnicodeHost, "/a.png");
  const GoogleString punycode_url = StrCat("http://", kPunycodeHost, "/a.png");
  const GoogleString punycode_policy = StrCat("img-src ", kPunycodeHost);
  EXPECT_TRUE(CspAllows(punycode_policy, punycode_url));
  EXPECT_EQ(UrlBackendIsAda(), CspAllows(punycode_policy, unicode_url));
  const GoogleString unicode_policy = StrCat("img-src ", kUnicodeHost);
  EXPECT_FALSE(CspAllows(unicode_policy, unicode_url));
  EXPECT_FALSE(CspAllows(unicode_policy, punycode_url));
}

TEST(CspHostSourceTest, StarDotMatchesSubdomainsOnly) {
  const GoogleString policy = StrCat("img-src *.", kPunycodeHost);
  EXPECT_TRUE(CspAllows(policy, StrCat("http://www.", kPunycodeHost, "/a")));
  EXPECT_EQ(UrlBackendIsAda(),
            CspAllows(policy, StrCat("http://www.", kUnicodeHost, "/a")));
  EXPECT_FALSE(CspAllows(policy, StrCat("http://", kPunycodeHost, "/a")));
  EXPECT_FALSE(CspAllows(policy, "http://evilxn--bcher-kva.de/a"));
  EXPECT_FALSE(CspAllows(policy, "http://xn--bcher-kva.de.evil.com/a"));
  EXPECT_FALSE(CspAllows("img-src *.example.com", "http://example.com/a"));
  EXPECT_FALSE(CspAllows("img-src *.example.com", "http://evilexample.com/a"));
  EXPECT_TRUE(CspAllows("img-src *.example.com", "http://a.b.example.com/a"));
}

// A path in a host source is matched component by component; a control byte
// at the end of a component in the policy keeps the component distinct.
// Class pct-star-host: a decoded '*' in a URL's host is matched as text and
// never widens a host source.
TEST(CspHostSourceTest, EscapedStarHostIsMatchedAsText) {
  EXPECT_FALSE(CspAllows("img-src a.example.com", "http://%2A.example.com/a"));
  EXPECT_FALSE(CspAllows("img-src example.com", "http://%2A/a"));
  EXPECT_TRUE(CspAllows("img-src *.example.com", "http://%2A.example.com/a"));
  EXPECT_FALSE(CspAllows("img-src *.example.com", "http://%2A/a"));
}

TEST(CspHostSourceTest, PathComponentsKeepControlBytes) {
  EXPECT_TRUE(CspAllows("img-src example.org/a/b", "http://example.org/a/b"));
  EXPECT_FALSE(
      CspAllows("img-src example.org/a\x01/b", "http://example.org/a/b"));
  EXPECT_FALSE(CspAllows("img-src example.org/a\x01", "http://example.org/a"));
}

// --- Allow / Disallow and cache invalidation ----------------------------

class UrlPatternTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    options_ = options();
  }

  RewriteOptions* options_ = nullptr;
};

// Class pct2e-in-segment: googleurl writes "a%2eb" as "a.b", ada keeps it.
// A Disallow written against one spelling refuses the other on ada.
TEST_F(UrlPatternTest, DisallowMatchesEveryDotSpelling) {
  options_->Disallow("*/private.files/*");
  const char* const kRefused[] = {
      "http://example.com/private.files/a.css",
      "http://example.com/private%2efiles/a.css",
      "http://example.com/private%2Efiles/a.css",
  };
  for (const char* spec : kRefused) {
    GoogleUrl url(spec);
    ASSERT_TRUE(url.IsWebValid()) << spec;
    EXPECT_FALSE(options_->IsAllowed(url.Spec())) << spec;
  }
  EXPECT_TRUE(options_->IsAllowed(
      GoogleUrl("http://example.com/privatefiles/a.css").Spec()));
}

// Class pipe-in-path: googleurl writes '|' as "%7C", ada keeps it.  A
// Disallow written either way refuses the URL on ada.
TEST_F(UrlPatternTest, DisallowMatchesEveryPipeSpelling) {
  options_->Disallow("*/a%7Cb/*");
  options_->Disallow("*/c|d/*");
  const char* const kRefused[] = {
      "http://example.com/a|b/x.css",
      "http://example.com/a%7Cb/x.css",
  };
  for (const char* spec : kRefused) {
    GoogleUrl url(spec);
    ASSERT_TRUE(url.IsWebValid()) << spec;
    EXPECT_FALSE(options_->IsAllowed(url.Spec())) << spec;
  }
  // "c|d" is a spelling only ada writes; on googleurl it is "c%7Cd", which
  // that pattern never named.
  GoogleUrl raw("http://example.com/c|d/x.css");
  EXPECT_EQ(!UrlBackendIsAda(), options_->IsAllowed(raw.Spec()));
}

// A dot segment is resolved by both parsers before any pattern sees it.
TEST_F(UrlPatternTest, DotSegmentsAreResolvedFirst) {
  options_->Disallow("*/private/*");
  const char* const kRefused[] = {
      "http://example.com/public/../private/a.css",
      "http://example.com/public/%2e%2e/private/a.css",
      "http://example.com/public/.%2E/private/a.css",
      "http://example.com/./private/a.css",
      "http://example.com/public\\..\\private\\a.css",
  };
  for (const char* spec : kRefused) {
    GoogleUrl url(spec);
    ASSERT_TRUE(url.IsWebValid()) << spec;
    EXPECT_FALSE(options_->IsAllowed(url.Spec())) << spec;
  }
}

// An allow list for inlining permits a URL only if it permits every spelling.
TEST_F(UrlPatternTest, AllowWhenInliningNeedsEverySpelling) {
  options_->Disallow("*");
  options_->AllowWhenInlining("*/inline.ok/*");
  GoogleUrl plain("http://example.com/inline.ok/a.css");
  GoogleUrl escaped("http://example.com/inline%2eok/a.css");
  EXPECT_TRUE(options_->IsAllowedWhenInlining(plain.Spec()));
  // googleurl reads the escaped dot as a dot; ada keeps the escape, which
  // the pattern does not name, so it is not permitted.
  EXPECT_EQ(!UrlBackendIsAda(),
            options_->IsAllowedWhenInlining(escaped.Spec()));
}

// A purge or an invalidation pattern for one spelling covers the other.
TEST_F(UrlPatternTest, InvalidationCoversEverySpelling) {
  options_->AddUrlCacheInvalidationEntry("http://example.com/x.y/*", 1000,
                                         false);
  options_->PurgeUrl("http://example.com/p.q/a.css", 1000);
  options_->PurgeUrl("http://example.com/a%7Cb.css", 1000);
  const char* const kStale[] = {
      "http://example.com/x.y/a.css", "http://example.com/x%2ey/a.css",
      "http://example.com/p.q/a.css", "http://example.com/p%2Eq/a.css",
      "http://example.com/a|b.css",   "http://example.com/a%7Cb.css",
  };
  for (const char* spec : kStale) {
    GoogleUrl url(spec);
    ASSERT_TRUE(url.IsWebValid()) << spec;
    EXPECT_FALSE(options_->IsUrlCacheValid(url.Spec(), 500, true)) << spec;
  }
  GoogleUrl purged_escaped("http://example.com/p%2Eq/a.css");
  EXPECT_FALSE(
      options_->IsUrlCacheValidIgnoringGlobal(purged_escaped.Spec(), 500));
  GoogleUrl fresh("http://example.com/x.z/a.css");
  EXPECT_TRUE(options_->IsUrlCacheValid(fresh.Spec(), 500, true));
  EXPECT_TRUE(options_->IsUrlCacheValid(fresh.Spec(), 2000, true));
}

// Class invalid-utf8: a byte that is not UTF-8 in a query or fragment is
// written as U+FFFD by googleurl and kept percent-encoded by ada.  A pattern
// that names the byte's own escape refuses it on ada; one written against the
// replacement character names it on googleurl.  Both refuse when the pattern
// does not depend on the byte.
TEST_F(UrlPatternTest, InvalidUtf8InQuery) {
  options_->Disallow("*?secret=*");
  GoogleUrl url("http://example.com/a.css?secret=\xff");
  ASSERT_TRUE(url.IsWebValid());
  EXPECT_FALSE(options_->IsAllowed(url.Spec()));
  EXPECT_EQ(UrlBackendIsAda() ? "secret=%FF" : "secret=%EF%BF%BD", url.Query());
}

// Patterns that name an internationalized host: ada reports the host in
// punycode, so a pattern written in Unicode still applies to it.  googleurl
// refuses such URLs, so nothing is rewritten under them there.
TEST_F(UrlPatternTest, UnicodeHostPatterns) {
  const GoogleString unicode_url = StrCat("http://", kUnicodeHost, "/a.css");
  GoogleUrl url(unicode_url);
  if (!UrlBackendIsAda()) {
    EXPECT_FALSE(url.IsAnyValid());
    return;
  }
  ASSERT_TRUE(url.IsWebValid());
  options_->Disallow(StrCat("http://", kUnicodeHost, "/*"));
  options_->Disallow(StrCat("*.b\xc3\xbc", "cher.org/*"));
  EXPECT_FALSE(options_->IsAllowed(url.Spec()));
  GoogleUrl sub(StrCat("http://www.b\xc3\xbc", "cher.org/a.css"));
  ASSERT_TRUE(sub.IsWebValid());
  EXPECT_FALSE(options_->IsAllowed(sub.Spec()));
  EXPECT_TRUE(options_->IsAllowed("http://example.com/a.css"));
  // A pattern without a scheme still names the host.
  std::unique_ptr<RewriteOptions> bare(options()->NewOptions());
  bare->Disallow(
      "*b\xc3\xbc"
      "cher*");
  EXPECT_FALSE(bare->IsAllowed(url.Spec()));
  // Purges and invalidation written in Unicode reach the punycode URL.
  options_->PurgeUrl(unicode_url, 1000);
  EXPECT_FALSE(options_->IsUrlCacheValid(url.Spec(), 500, false));
  options_->AddUrlCacheInvalidationEntry(
      StrCat("http://", kUnicodeHost, "/x/*"), 1000, false);
  GoogleUrl under(StrCat("http://", kUnicodeHost, "/x/b.css"));
  EXPECT_FALSE(options_->IsUrlCacheValid(under.Spec(), 500, true));
  // An allow list in Unicode keeps working for that host.
  std::unique_ptr<RewriteOptions> allow(options()->NewOptions());
  allow->Disallow("*");
  allow->Allow(StrCat("http://", kUnicodeHost, "/*"));
  EXPECT_TRUE(allow->IsAllowed(url.Spec()));
}

// A '?' in a pattern's host is a wildcard, not the start of a query: a
// Unicode label holding one is not converted, so no punycode form widens the
// pattern.
TEST_F(UrlPatternTest, WildcardInUnicodePatternHostIsNotConverted) {
  options_->Disallow("*");
  options_->Allow("http://b\xc3\xbc?her.de/*");
  EXPECT_FALSE(options_->IsAllowed("http://xn--b-xkazher.de/a.css"));
  EXPECT_FALSE(options_->IsAllowed("http://xn--b-xka/a.css"));
}

// A pattern host in fullwidth letters is stored in the ASCII form it maps to
// as well, so it covers that host (pin).
TEST_F(UrlPatternTest, FullwidthPatternHostCoversItsAsciiForm) {
  options_->Disallow("*");
  options_->Allow(
      "http://\xef\xbd\x85\xef\xbd\x98\xef\xbd\x81\xef\xbd\x8d\xef\xbd\x90"
      "\xef\xbd\x8c\xef\xbd\x85.com/*");
  EXPECT_EQ(UrlBackendIsAda(), options_->IsAllowed("http://example.com/a.css"));
  EXPECT_FALSE(options_->IsAllowed("http://example.org/a.css"));
}

// --- LoadFromFile -------------------------------------------------------

// A URL maps to the same file on both parsers or, on ada, to no file at all
// (it is fetched over HTTP instead).  No row ever names a dot segment or an
// encoded separator as a file system path.
TEST(LoadFromFileTest, SameFileOrNoFile) {
  FileLoadPolicy policy;
  policy.Associate("http://example.com/static/", "/var/www/static/");
  GoogleString error;
  ASSERT_TRUE(policy.AddRule("/var/www/static/secret", false /* is_regexp */,
                             false /* allowed */, &error));
  const struct {
    const char* url;
    const char* gurl_file;  // nullptr: not loaded from a file
    const char* ada_file;
  } kRows[] = {
      {"http://example.com/static/a.css", "/var/www/static/a.css",
       "/var/www/static/a.css"},
      {"http://example.com/static/a%20b.css", "/var/www/static/a b.css",
       "/var/www/static/a b.css"},
      // pct2e-in-segment
      {"http://example.com/static/a%2eb.css", "/var/www/static/a.b.css",
       nullptr},
      {"http://example.com/static/a%2Eb.css", "/var/www/static/a.b.css",
       nullptr},
      // pipe-in-path
      {"http://example.com/static/a|b.css", "/var/www/static/a%7Cb.css",
       nullptr},
      // Dot segments are resolved by the parser on both.
      {"http://example.com/static/x/%2E%2E/a.css", "/var/www/static/a.css",
       "/var/www/static/a.css"},
      {"http://example.com/static/x/.%2e/a.css", "/var/www/static/a.css",
       "/var/www/static/a.css"},
      {"http://example.com/static/%2e%2e/etc/passwd", nullptr, nullptr},
      {"http://example.com/static/x\\..\\a.css", "/var/www/static/a.css",
       "/var/www/static/a.css"},
      // Encoded separators stay encoded: one file name, no extra segment.
      {"http://example.com/static/a%2fb.css", "/var/www/static/a%2fb.css",
       "/var/www/static/a%2fb.css"},
      {"http://example.com/static/a%5cb.css", "/var/www/static/a%5cb.css",
       "/var/www/static/a%5cb.css"},
      // The disallow rule holds under every spelling.
      {"http://example.com/static/secret.css", nullptr, nullptr},
      {"http://example.com/static/secre%74.css", "/var/www/static/secre%74.css",
       "/var/www/static/secre%74.css"},
      {"http://example.com/static/secret%2ecss", nullptr, nullptr},
  };
  for (const auto& row : kRows) {
    GoogleUrl url(row.url);
    ASSERT_TRUE(url.IsWebValid()) << row.url;
    GoogleString filename;
    const bool load = policy.ShouldLoadFromFile(url, &filename);
    const char* want = UrlBackendIsAda() ? row.ada_file : row.gurl_file;
    if (want == nullptr) {
      EXPECT_FALSE(load) << row.url << " -> " << filename;
    } else {
      EXPECT_TRUE(load) << row.url;
      EXPECT_EQ(want, filename) << row.url;
    }
    if (load) {
      EXPECT_EQ(GoogleString::npos, filename.find("/../")) << row.url;
      EXPECT_EQ(GoogleString::npos, filename.find("/./")) << row.url;
    }
  }
}

// The file is named after the path alone: a LoadFromFile prefix written with
// the ASCII form of an internationalized host applies on both parsers.
TEST(LoadFromFileTest, PunycodeHostPrefix) {
  FileLoadPolicy policy;
  policy.Associate("http://xn--bcher-kva.de/static/", "/var/www/static/");
  GoogleString filename;
  GoogleUrl ascii("http://xn--bcher-kva.de/static/a.css");
  ASSERT_TRUE(policy.ShouldLoadFromFile(ascii, &filename));
  EXPECT_EQ("/var/www/static/a.css", filename);
  GoogleUrl unicode(StrCat("http://", kUnicodeHost, "/static/a.css"));
  filename.clear();
  EXPECT_EQ(UrlBackendIsAda(), policy.ShouldLoadFromFile(unicode, &filename));
  // A path spelling still keeps the file out.
  GoogleUrl pipe("http://xn--bcher-kva.de/static/a|b.css");
  filename.clear();
  EXPECT_EQ(!UrlBackendIsAda(), policy.ShouldLoadFromFile(pipe, &filename));
}

// --- .pagespeed. names and emitted URLs ----------------------------------

class EmittedUrlTest : public RewriteTestBase {};

// A .pagespeed. name whose dots are written as "%2e" is read as a .pagespeed.
// name by googleurl, which decodes them, and as an ordinary file name by ada.
// The module never writes such a name; on ada the request is passed on to the
// server like any other.
TEST_F(EmittedUrlTest, EscapedDotsInPagespeedNames) {
  const GoogleString encoded =
      Encode("http://example.com/dir/", "ce", "0", "orig.css", "css");
  GoogleUrl plain(encoded);
  ASSERT_TRUE(plain.IsWebValid());
  EXPECT_TRUE(server_context()->IsPagespeedResource(plain));
  const size_t leaf = encoded.rfind('/');
  GoogleString escaped_leaf = encoded.substr(leaf + 1);
  GlobalReplaceSubstring(".", "%2e", &escaped_leaf);
  const GoogleString escaped_spec =
      StrCat(encoded.substr(0, leaf + 1), escaped_leaf);
  GoogleUrl escaped(escaped_spec);
  ASSERT_TRUE(escaped.IsWebValid()) << escaped_spec;
  EXPECT_EQ(!UrlBackendIsAda(), server_context()->IsPagespeedResource(escaped))
      << escaped_spec;
  GoogleUrl one_dot(
      StrCat(encoded.substr(0, leaf + 1), "orig.css.pagespeed%2e", "ce.0.css"));
  ASSERT_TRUE(one_dot.IsWebValid());
  EXPECT_EQ(!UrlBackendIsAda(), server_context()->IsPagespeedResource(one_dot));
}

// A <base> the parser refuses is not used.  On ada, a refused <base> may
// still be one a browser uses (a host longer than the parser accepts that the
// browser's host conversion shortens), so the page's base URL is not known
// and nothing is made relative to it; a googleurl build keeps the page URL
// as the base, as before.
TEST_F(EmittedUrlTest, RefusedBaseLeavesBaseUnknown) {
  // A soft hyphen written as "%C2%AD": the text is ASCII and over 1 KB, and
  // a browser's host conversion drops every soft hyphen.
  GoogleString host;
  for (int i = 0; i < 200; ++i) {
    host.append("a%C2%AD");
  }
  StrAppend(&host, ".example.com");
  const GoogleString page = StrCat(kTestDomain, "base.html");
  // Whether the page's base URL is known once the <base> was seen.  The flag
  // is the driver's for the whole page, so each case is a fresh document and
  // the case that sets it comes last.
  auto base_unknown = [&](StringPiece base_href) {
    SetupWriter();
    EXPECT_TRUE(rewrite_driver()->StartParse(page));
    rewrite_driver()->ParseText(
        StrCat("<html><head><base href=\"", base_href,
               "\"></head><body><img src=\"a.png\"></body></html>"));
    rewrite_driver()->Flush();
    const bool unknown = rewrite_driver()->other_base_problem();
    rewrite_driver()->FinishParse();
    return unknown;
  };
  EXPECT_FALSE(base_unknown("http://cdn.example.com/"));
  EXPECT_EQ(UrlBackendIsAda(), base_unknown(StrCat("http://", host, "/")));
}

// URLs written back into a page stay inside their attribute, whatever the
// parser left raw: quotes, angle brackets, backtick and '|' in the path, and
// the characters ada leaves raw in a host.  The value is read back and must
// be the mapped URL.
TEST_F(EmittedUrlTest, RewrittenUrlsStayInTheirAttribute) {
  DomainLawyer* lawyer = options()->WriteableDomainLawyer();
  ASSERT_TRUE(lawyer->AddRewriteDomainMapping(
      "http://new.example.com", "http://*.old.example.com", &message_handler_));
  AddFilter(RewriteOptions::kRewriteDomains);
  // Each row: the attribute value as written in the page (escaped), and the
  // path the mapped URL must keep once read back.
  const struct {
    const char* escaped_value;
  } kRows[] = {
      {"http://a.old.example.com/q&quot;r.css"},
      {"http://a.old.example.com/q&#39;r.css"},
      {"http://a.old.example.com/q&lt;r&gt;.css"},
      {"http://a.old.example.com/q`r.css"},
      {"http://a.old.example.com/q|r.css"},
      {"http://a&#39;b.old.example.com/x.css"},
      {"http://a`b.old.example.com/x.css"},
      {"http://a{b}.old.example.com/x.css"},
      {"http://a*b.old.example.com/x.css"},
  };
  const char* const kQuotes[] = {"\"", "'", ""};
  int id = 0;
  for (const auto& row : kRows) {
    GoogleString unescaped_buf;
    bool decoding_error = false;
    const GoogleString original =
        HtmlKeywords::Unescape(row.escaped_value, &unescaped_buf,
                               &decoding_error)
            .as_string();
    ASSERT_FALSE(decoding_error);
    GoogleUrl original_url(original);
    if (!original_url.IsWebValid()) {
      continue;
    }
    for (const char* quote : kQuotes) {
      if (*quote == '\0' &&
          StringPiece(row.escaped_value).find_first_of("\"'`<>=") !=
              StringPiece::npos) {
        continue;  // not a valid unquoted attribute value in the input
      }
      const GoogleString html = StrCat("<link rel=stylesheet href=", quote,
                                       row.escaped_value, quote, ">");
      ParseUrl(StrCat(kTestDomain, "emit", ++id, ".html"), html);
      // Read the attribute back from the output.
      const StringPiece out(output_buffer_);
      const size_t href = out.find(" href=");
      ASSERT_NE(StringPiece::npos, href) << out;
      size_t begin = href + 6;
      char close = ' ';
      if (out[begin] == '"' || out[begin] == '\'') {
        close = out[begin];
        ++begin;
      }
      size_t end = out.find_first_of(
          close == ' ' ? StringPiece(" >") : StringPiece(&close, 1), begin);
      ASSERT_NE(StringPiece::npos, end) << out;
      // The tag ends right after the value.
      const size_t after = close == ' ' ? end : end + 1;
      EXPECT_EQ('>', out[after]) << out;
      const StringPiece value = out.substr(begin, end - begin);
      EXPECT_EQ(StringPiece::npos, value.find_first_of("<>")) << out;
      GoogleString value_buf;
      const GoogleString read_back =
          HtmlKeywords::Unescape(value, &value_buf, &decoding_error)
              .as_string();
      GoogleUrl read_url(read_back);
      ASSERT_TRUE(read_url.IsWebValid()) << out;
      EXPECT_EQ("new.example.com", read_url.Host()) << out;
      EXPECT_EQ(original_url.PathAndLeaf(), read_url.PathAndLeaf()) << out;
    }
  }
}

}  // namespace
}  // namespace net_instaweb

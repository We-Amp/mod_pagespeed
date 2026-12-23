// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

// Files that a page names with an integrity hash are served as the origin
// sent them: what counts as such a name, and what in-place optimization then
// does.

#include "net/instaweb/rewriter/public/integrity_pins.h"

#include <memory>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/integrity_pin_table.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

namespace {

const char kPage[] = "http://test.com/dir/page.html";
const char kCss[] = "http://test.com/dir/a.css";
const char kCssBody[] = ".a { color: red; }  /* comment */\n";
const char kMinifiedCss[] = ".a{color:red}";

class WaitAsyncFetch : public StringAsyncFetch {
 public:
  WaitAsyncFetch(const RequestContextPtr& request, GoogleString* content,
                 ThreadSystem* threads)
      : StringAsyncFetch(request, content), sync_(threads) {}
  void HandleDone(bool ok) override {
    StringAsyncFetch::HandleDone(ok);
    sync_.Notify();
  }
  void Wait() { sync_.Wait(); }

 private:
  WorkerTestBase::SyncPoint sync_;
};

class IntegrityPinsTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    table_ = IntegrityPinTable::CreateAnonymous(timer()->NowMs());
    server_context()->set_integrity_pins(NewPins("server:80"));
  }

  std::unique_ptr<IntegrityPins> NewPins(StringPiece server) {
    return std::make_unique<IntegrityPins>(
        server, StrCat("name of ", server), table_.get(), &tables_, timer(),
        statistics(), statistics(), message_handler());
  }

  IntegrityPins* pins() { return server_context()->integrity_pins(); }

  bool IsPinned(StringPiece url) {
    return MustServeOriginal(pins(), url);
  }

  static bool MustServeOriginal(IntegrityPins* pins, StringPiece url,
                                StringPiece origin = "",
                                bool vary_on_origin = false,
                                StringPiece sec_fetch_site = "same-origin") {
    bool vary = !vary_on_origin;
    const bool original =
        pins->MustServeOriginal(GoogleUrl(url), origin,
                                sec_fetch_site, &vary);
    EXPECT_EQ(vary_on_origin, vary) << url;
    return original;
  }

  // A page that names `count` files, which pins them for `pins`.
  static void Name(int count, StringPiece prefix, IntegrityPins* pins) {
    for (int i = 0; i < count; ++i) {
      pins->Pin(GoogleUrl(StrCat("http://test.com/", prefix,
                                 IntegerToString(i), ".css")),
                false);
    }
  }

  GoogleString Log() {
    GoogleString log;
    StringWriter writer(&log);
    message_handler()->Dump(&writer);
    return log;
  }

  // How many lines of the log name the server. A full part of the table has a
  // line of its own, and the seed decides whether there is one.
  int LinesAboutTheServer() {
    const GoogleString log = Log();
    int count = 0;
    for (size_t pos = 0;
         (pos = log.find("name of server:80: ", pos)) != GoogleString::npos;
         ++pos) {
      ++count;
    }
    return count;
  }

  // Whether a page with `html` in its head pins `url`.
  bool Pins(StringPiece html, StringPiece url) {
    table_ = IntegrityPinTable::CreateAnonymous(timer()->NowMs());
    server_context()->set_integrity_pins(NewPins("server:80"));
    ParseUrl(kPage, StrCat("<head>", html, "</head>"));
    return IsPinned(url);
  }

  int64 Stat(const char* name) { return statistics()->GetVariable(name)->Get(); }

  GoogleString FetchInPlace(StringPiece url, bool proxy_mode = false,
                            const char* if_none_match = nullptr,
                            const char* origin = nullptr) {
    GoogleUrl gurl(url);
    GoogleString content;
    WaitAsyncFetch fetch(CreateRequestContext(), &content,
                         server_context()->thread_system());
    fetch.set_response_headers(&response_headers_);
    response_headers_.Clear();
    if (if_none_match != nullptr) {
      fetch.request_headers()->Add(HttpAttributes::kIfNoneMatch, if_none_match);
    }
    if (origin != nullptr) {
      fetch.request_headers()->Add(HttpAttributes::kOrigin, origin);
      fetch.request_headers()->Add(HttpAttributes::kSecFetchSite,
                                   "same-origin");
    }
    rewrite_driver()->SetRequestHeaders(*fetch.request_headers());
    rewrite_driver()->FetchInPlaceResource(gurl, proxy_mode, &fetch);
    fetch.Wait();
    rewrite_driver()->WaitForShutDown();
    ClearRewriteDriver();
    EXPECT_TRUE(fetch.done());
    return content;
  }

  IntegrityPinTables tables_;
  std::unique_ptr<IntegrityPinTable> table_;
};

TEST_F(IntegrityPinsTest, ElementsThatNameAFile) {
  EXPECT_TRUE(Pins("<link rel=stylesheet integrity=x href=a.css>", kCss));
  EXPECT_TRUE(Pins("<link rel=preload as=style href=a.css INTEGRITY=x>", kCss));
  EXPECT_TRUE(Pins("<link rel=modulepreload href=a.js integrity=x>",
                   "http://test.com/dir/a.js"));
  EXPECT_TRUE(Pins("<script src=/a.js integrity='sha384-x'></script>",
                   "http://test.com/a.js"));
  EXPECT_TRUE(Pins("<script type=module src=/a.js integrity=x></script>",
                   "http://test.com/a.js"));
  EXPECT_FALSE(Pins("<link rel=stylesheet href=a.css>", kCss));
  EXPECT_FALSE(Pins("<link rel=stylesheet integrity href=a.css>", kCss));
  EXPECT_FALSE(Pins("<link rel=stylesheet integrity=' ' href=a.css>", kCss));
  EXPECT_FALSE(Pins("<link rel=stylesheet integrity=x href=b.css>", kCss));
  EXPECT_FALSE(Pins("<!-- <link integrity=x href=a.css> -->", kCss));
}

// Every spelling that a browser sends as one request.
TEST_F(IntegrityPinsTest, SpellingsOfOneName) {
  struct Row {
    const char* in_page;
    const char* requested;
  };
  for (const Row& row : std::vector<Row>{
           {"./x/../a.css", kCss},
           {"//test.com/dir/a.css", kCss},
           {"HTTP://TEST.com:80/dir/a.css", kCss},
           {"\\dir\\a.css", kCss},
           {" a.css\n", kCss},
           {"a\t.c\nss", kCss},
           {"%61.css", kCss},
           {"a.css", "http://test.com/dir/%61.css"},
           {"&#97;.css", kCss},
           {"&#x61;&#46css", kCss},
           {"a.css?", kCss},
           {"a.css#fragment", kCss},
           {"a.css?x=1&amp;y=2", "http://test.com/dir/a.css?x=1&y=2"},
           {"a.css?x=1&y=2", "http://test.com/dir/a.css?x=1&y=2"},
           {"a.css?x=%20y", "http://test.com/dir/a.css?x= y"},
           {"a.css?PageSpeed=off", kCss},
           {"a.css", "http://test.com/dir/a.css?PageSpeed=on"},
           {"\xc3\xa9.css", "http://test.com/dir/%C3%A9.css"},
           {"&eacute;.css", "http://test.com/dir/%C3%A9.css"},
           {"&#233;.css", "http://test.com/dir/%c3%a9.css"},
           {"%C3%A9.css", "http://test.com/dir/\xc3\xa9.css"},
       }) {
    EXPECT_TRUE(Pins(StrCat("<link rel=stylesheet integrity=x href=\"",
                            row.in_page, "\">"),
                     row.requested))
        << row.in_page << " " << row.requested;
    EXPECT_EQ(0, table_->GetUsage(timer()->NowMs()).wildcards) << row.in_page;
  }
  EXPECT_FALSE(Pins("<link integrity=x href='a.css?x=1'>", kCss));
  EXPECT_FALSE(Pins("<link integrity=x href='a.css'>",
                    "http://test.com/dir/a.css?x=1"));
}

// Browsers send a path as UTF-8 whatever the page is written in.
TEST_F(IntegrityPinsTest, APageInLatin1) {
  EXPECT_TRUE(Pins("<meta charset=iso-8859-1><link integrity=x href=\"\xe9.css\">",
                   "http://test.com/dir/%C3%A9.css"));
  EXPECT_TRUE(Pins("<link integrity=x href=\"\x80.css\">",
                   "http://test.com/dir/%E2%82%AC.css"));
}

TEST_F(IntegrityPinsTest, ANameThatIsNotUnderstoodPinsEverything) {
  EXPECT_TRUE(Pins("<link integrity=x href='&notaname;.css'>",
                   "http://test.com/other.css"));
  EXPECT_TRUE(IsPinned("http://test.com/no-extension"));
  // An image can not be named with a hash.
  EXPECT_FALSE(IsPinned("http://test.com/other.png"));
  EXPECT_EQ(2, Stat(IntegrityPins::kServedWildcard));
  AdvanceTimeMs(31 * Timer::kDayMs);
  EXPECT_FALSE(IsPinned("http://test.com/other.css"));
}

TEST_F(IntegrityPinsTest, TheBaseOfThePage) {
  EXPECT_TRUE(Pins("<base href=/b/><link integrity=x href=a.css>",
                   "http://test.com/b/a.css"));
  EXPECT_FALSE(IsPinned(kCss));
  // With two of them the first one counts, in a browser. Both are pinned.
  EXPECT_TRUE(Pins("<base href=/b/><base href=/c/><link integrity=x href=a.css>",
                   "http://test.com/b/a.css"));
}

TEST_F(IntegrityPinsTest, ImportMaps) {
  const auto map = [this](StringPiece json, StringPiece url) {
    return Pins(StrCat("<script type=importmap>", json, "</script>"), url);
  };
  const char kJs[] = "http://test.com/a.js";
  EXPECT_TRUE(map("{\"integrity\":{\"/a.js\":\"sha384-x\"}}", kJs));
  EXPECT_TRUE(map("{\"imports\":{\"a\":\"/a.js\"},"
                  "\"integrity\":{\"http://test.com/a.js\":\"x\"}}",
                  kJs));
  EXPECT_TRUE(map("{\"\\u0069ntegrity\":{\"/\\u0061.js\":\"x\"}}", kJs));
  EXPECT_FALSE(map("{\"imports\":{\"integrity\":\"/a.js\"}}", kJs));
  // Not valid, so browsers ignore it.
  EXPECT_FALSE(map("{\"integrity\":{\"/a.js\":\"x\"},}", kJs));
  EXPECT_FALSE(map("{\"integrity\":[\"/a.js\"]}", kJs));
  EXPECT_FALSE(map("", kJs));
  // In another kind of script.
  EXPECT_FALSE(Pins("<script type=application/json>"
                    "{\"integrity\":{\"/a.js\":\"x\"}}</script>",
                    kJs));
  // Too deep or too long to read.
  GoogleString deep(100000, '[');
  EXPECT_TRUE(map(StrCat("{\"integrity\":", deep, "}"), kJs));
  EXPECT_TRUE(map(StrCat("{\"integrity\":{\"/a.js\":\"x\"}}",
                         GoogleString(1 << 20, ' ')),
                  "http://test.com/other.js"));
}

// A map past a limit counts as one that names every file.
TEST_F(IntegrityPinsTest, ImportMapLimits) {
  const auto pins_other = [this](StringPiece member) {
    return Pins(StrCat("<script type=importmap>{\"integrity\":{\"/a.js\":\"x\"},"
                       "\"more\":",
                       member, "}</script>"),
                "http://test.com/other.js");
  };
  // The map itself is a level too.
  const auto nested = [](int levels) {
    return StrCat(GoogleString(levels - 1, '['),
                  GoogleString(levels - 1, ']'));
  };
  EXPECT_FALSE(pins_other(nested(100)));
  EXPECT_TRUE(IsPinned("http://test.com/a.js"));
  EXPECT_TRUE(pins_other(nested(101)));
  // The map, two members, their two brackets and the commas in the second.
  const auto wide = [](int values) {
    GoogleString list("[0");
    for (int i = 5; i < values; ++i) {
      list += ",0";
    }
    return list + "]";
  };
  EXPECT_FALSE(pins_other(wide(65536)));
  EXPECT_TRUE(IsPinned("http://test.com/a.js"));
  EXPECT_TRUE(pins_other(wide(65537)));
  // Brackets and commas in a name or a hash do not count.
  EXPECT_FALSE(pins_other(StrCat("\"\\\"", GoogleString(1000, '['),
                                 GoogleString(70000, ','), "\"")));
  // The count relies on it that a comment is not valid, as in browsers.
  EXPECT_FALSE(pins_other("0 /* \" */"));
  EXPECT_FALSE(IsPinned("http://test.com/a.js"));
  // About as many names with a real hash as fit in the longest map.
  GoogleString hashes("{\"/0\":\"\"");
  for (int i = 1; i <= 12000; ++i) {
    StrAppend(&hashes, ",\"/", IntegerToString(i), "\":\"sha384-",
              GoogleString(64, 'x'), "\"");
  }
  EXPECT_FALSE(pins_other(StrCat(hashes, "}")));
  EXPECT_TRUE(IsPinned("http://test.com/a.js"));
}

TEST_F(IntegrityPinsTest, LinkHeaders) {
  rewrite_driver()->AddFilters();
  const auto header = [this](const char* value) {
    table_ = IntegrityPinTable::CreateAnonymous(timer()->NowMs());
    server_context()->set_integrity_pins(NewPins("server:80"));
    ResponseHeaders headers;
    headers.Add(HttpAttributes::kLink, value);
    rewrite_driver()->set_response_headers_ptr(&headers);
    rewrite_driver()->StartParse(kPage);
    rewrite_driver()->ParseText("<head></head>");
    rewrite_driver()->FinishParse();
    rewrite_driver()->set_response_headers_ptr(nullptr);
    return IsPinned(kCss);
  };
  EXPECT_TRUE(header("<a.css>; rel=preload; as=style; integrity=\"x\""));
  EXPECT_TRUE(header("<b.css>; rel=preload, </dir/a.css>;Integrity = x"));
  EXPECT_FALSE(header("<a.css>; rel=preload; as=style"));
  EXPECT_FALSE(header("<a.css>; rel=preload, <b.css>; integrity=x"));
  EXPECT_FALSE(header("<a.css>; title=\"; integrity=x\""));
}

TEST_F(IntegrityPinsTest, ServersOfOneTable) {
  std::unique_ptr<IntegrityPins> other = NewPins("other:80");
  ParseUrl(kPage,
           "<link integrity=x href=a.css>"
           "<link integrity=x href='http://cdn.test/c.css'>");
  EXPECT_TRUE(MustServeOriginal(pins(), kCss));
  EXPECT_FALSE(MustServeOriginal(other.get(), kCss));
  // Which server answers for another host is not known.
  EXPECT_TRUE(MustServeOriginal(other.get(), "http://cdn.test/c.css"));
  EXPECT_TRUE(MustServeOriginal(other.get(), "https://cdn.test/c.css"));
  EXPECT_FALSE(MustServeOriginal(other.get(), "http://test.com/c.css"));
  // The same server by another name.
  EXPECT_TRUE(MustServeOriginal(pins(), "http://alias/dir/a.css"));
}

TEST_F(IntegrityPinsTest, TooManyNamesOnOnePage) {
  GoogleString html;
  for (int i = 0; i < IntegrityPageScanner::kMaxNewPinsPerPage; ++i) {
    StrAppend(&html, "<link integrity=x href=", IntegerToString(i), ".css>");
  }
  ParseUrl(kPage, html);
  EXPECT_FALSE(IsPinned("http://test.com/other.css"));
  // The names that are known already do not count.
  ParseUrl(kPage, StrCat(html, "<link integrity=x href=1000.css>"));
  EXPECT_FALSE(IsPinned("http://test.com/other.css"));
  EXPECT_EQ(1001, Stat(IntegrityPins::kPinsAdded));

  EXPECT_TRUE(Pins(StrCat(html, "<link integrity=x href=1000.css>"),
                   "http://test.com/other.css"));
  EXPECT_FALSE(MustServeOriginal(NewPins("other:80").get(),
                                 "http://test.com/other.css"));
}

TEST_F(IntegrityPinsTest, Statistics) {
  tables_.Add(table_.get());
  EXPECT_FALSE(IsPinned(kCss));
  ParseUrl(kPage, "<link integrity=x href=a.css>");
  ParseUrl(kPage, "<link integrity=x href=a.css>");
  EXPECT_TRUE(IsPinned(kCss));
  EXPECT_EQ(1, Stat(IntegrityPins::kPinsAdded));
  EXPECT_EQ(1, Stat(IntegrityPins::kServedPinned));
  EXPECT_EQ(0, Stat(IntegrityPins::kServedWildcard));
  UpDownCounter* wildcards =
      statistics()->GetUpDownCounter(IntegrityPins::kWildcards);
  EXPECT_EQ(0, wildcards->Get());

  // Seen a minute later, and gone when it is over. One warning a day.
  pins()->PinEverything();
  AdvanceTimeMs(2 * Timer::kMinuteMs);
  EXPECT_TRUE(IsPinned("http://test.com/b.css"));
  EXPECT_TRUE(IsPinned("http://test.com/c.css"));
  EXPECT_EQ(1, wildcards->Get());
  EXPECT_EQ(2, Stat(IntegrityPins::kServedWildcard));
  EXPECT_EQ(1, message_handler()->MessagesOfType(kWarning));
  AdvanceTimeMs(Timer::kDayMs);
  EXPECT_TRUE(IsPinned("http://test.com/c.css"));
  EXPECT_EQ(2, message_handler()->MessagesOfType(kWarning));
  AdvanceTimeMs(31 * Timer::kDayMs);
  EXPECT_FALSE(IsPinned("http://test.com/c.css"));
  EXPECT_EQ(0, wildcards->Get());
}

constexpr int kLimit = IntegrityPinTable::kMaxPlacesPerDay;

TEST_F(IntegrityPinsTest, AServerPastItsBudget) {
  tables_.Add(table_.get());
  std::unique_ptr<IntegrityPins> other = NewPins("other:80");
  Name(kLimit, "", pins());
  EXPECT_FALSE(IsPinned(kCss));
  EXPECT_EQ(0, Stat(IntegrityPins::kPinsOverBudget));
  Name(100, "more", pins());
  EXPECT_LE(90, Stat(IntegrityPins::kPinsOverBudget));
  // Every file, but no image: no refused name was one.
  EXPECT_TRUE(IsPinned(kCss));
  EXPECT_TRUE(IsPinned("http://test.com/file"));
  EXPECT_FALSE(IsPinned("http://test.com/a.png"));
  EXPECT_FALSE(MustServeOriginal(other.get(), kCss));
  EXPECT_EQ(2, Stat(IntegrityPins::kServedOverBudget));
  AdvanceTimeMs(2 * Timer::kMinuteMs);
  EXPECT_TRUE(IsPinned(kCss));
  EXPECT_EQ(
      1,
      statistics()->GetUpDownCounter(IntegrityPins::kOverBudget)->Get());
  EXPECT_EQ(1,
            statistics()->GetUpDownCounter(IntegrityPins::kBudgets)->Get());
  // The operator reads which server it is, once a day.
  EXPECT_THAT(Log(), ::testing::HasSubstr("name of server:80: CSS and"));
  EXPECT_EQ(1, LinesAboutTheServer());
  // A refused name does not count for the limit of one page.
  GoogleString html;
  for (int i = 0; i <= IntegrityPageScanner::kMaxNewPinsPerPage; ++i) {
    StrAppend(&html, "<link integrity=x href=p", IntegerToString(i), ".css>");
  }
  ParseUrl(kPage, html);
  EXPECT_FALSE(table_->IsEverythingPinned("server server:80",
                                          timer()->NowMs()));

  pins()->Pin(GoogleUrl("http://test.com/preload.png"), false);
  EXPECT_TRUE(IsPinned("http://test.com/a.png"));
  EXPECT_FALSE(MustServeOriginal(other.get(), "http://test.com/a.png"));
  EXPECT_EQ(1, LinesAboutTheServer());
  AdvanceTimeMs(2 * Timer::kDayMs);
  EXPECT_FALSE(IsPinned(kCss));
  EXPECT_FALSE(IsPinned("http://test.com/a.png"));
}

TEST_F(IntegrityPinsTest, ARefusedNameUnderAnotherHost) {
  std::unique_ptr<IntegrityPins> cdn = NewPins("cdn:80");
  Name(kLimit, "", pins());
  Name(20, "more", pins());
  const char kFile[] = "http://cdn.test/c.css";
  EXPECT_FALSE(MustServeOriginal(cdn.get(), kFile, "http://test.com"));
  EXPECT_EQ(1, LinesAboutTheServer());

  ParseUrl(kPage, StrCat("<link integrity=x href='", kFile, "'>"));
  EXPECT_FALSE(MustServeOriginal(cdn.get(), kFile, "", true));
  EXPECT_FALSE(
      MustServeOriginal(cdn.get(), kFile, "http://cdn.test", true));
  EXPECT_EQ(0, Stat(IntegrityPins::kServedOtherOrigin));
  for (const char* origin :
       {"http://test.com", "null", "https://cdn.test", "http://cdn.test:81",
        "http://cdn.test, http://cdn.test", "http://cdn.test.evil"}) {
    EXPECT_TRUE(MustServeOriginal(cdn.get(), kFile, origin, true)) << origin;
  }
  // The browser knows better which URL it asked for.
  EXPECT_TRUE(MustServeOriginal(cdn.get(), kFile, "http://cdn.test", true,
                                "cross-site"));
  EXPECT_TRUE(MustServeOriginal(cdn.get(), "http://cdn.test/a.png",
                                "http://test.com", true));
  EXPECT_EQ(8, Stat(IntegrityPins::kServedOtherOrigin));
  EXPECT_THAT(Log(), ::testing::HasSubstr("name of server:80: a page of"));
  EXPECT_EQ(2, LinesAboutTheServer());
  AdvanceTimeMs(2 * Timer::kDayMs);
  EXPECT_FALSE(MustServeOriginal(cdn.get(), kFile, "http://test.com"));
}

TEST_F(IntegrityPinsTest, AFileForAnotherOriginIsServedAsTheOriginal) {
  // It leaves a request with Origin alone in any case.
  options()->set_in_place_cors_guard(false);
  AddFilter(RewriteOptions::kRewriteCss);
  SetResponseWithDefaultHeaders(kCss, kContentTypeCss, kCssBody, 1000);
  FetchInPlace(kCss, true);
  EXPECT_EQ(kMinifiedCss, FetchInPlace(kCss, true, nullptr, "null"));
  const auto varies = [this] {
    return response_headers_.HasValue(HttpAttributes::kVary,
                                      HttpAttributes::kOrigin);
  };
  EXPECT_FALSE(varies());
  const GoogleString etag(response_headers_.Lookup1(HttpAttributes::kEtag));

  // By a page of another server.
  std::unique_ptr<IntegrityPins> other = NewPins("other:80");
  Name(kLimit, "", other.get());
  for (int i = 0; i < 20; ++i) {
    other->Pin(GoogleUrl(StrCat("http://x.test/", IntegerToString(i))), true);
  }
  for (bool proxy_mode : {true, false}) {
    EXPECT_EQ(kMinifiedCss, FetchInPlace(kCss, proxy_mode));
    EXPECT_TRUE(varies());
    EXPECT_EQ("", FetchInPlace(kCss, proxy_mode, etag.c_str()));
    EXPECT_EQ(HttpStatus::kNotModified, response_headers_.status_code());
    EXPECT_TRUE(varies());
    EXPECT_EQ(kCssBody, FetchInPlace(kCss, proxy_mode, nullptr, "null"));
    EXPECT_TRUE(varies());
    // What is stored does not have it, and is optimized for all others.
    EXPECT_EQ(kMinifiedCss,
              FetchInPlace(kCss, proxy_mode, nullptr, "http://test.com"));
  }
  AdvanceTimeMs(2 * Timer::kDayMs);
  FetchInPlace(kCss, true);
  EXPECT_FALSE(varies());
}

// The file was optimized before a page named it with a hash.
TEST_F(IntegrityPinsTest, AnOptimizedFileIsServedAsTheOriginal) {
  AddFilter(RewriteOptions::kRewriteCss);
  SetResponseWithDefaultHeaders(kCss, kContentTypeCss, kCssBody, 1000);
  SetResponseWithDefaultHeaders("http://test.com/dir/b.css", kContentTypeCss,
                                kCssBody, 1000);
  // Only proxy mode fetches a file that is not stored yet.
  for (bool proxy_mode : {true, false}) {
    FetchInPlace(kCss, proxy_mode);
    EXPECT_EQ(kMinifiedCss, FetchInPlace(kCss, proxy_mode));
  }
  const char* etag = response_headers_.Lookup1(HttpAttributes::kEtag);
  ASSERT_TRUE(etag != nullptr);
  const GoogleString optimized_etag(etag);

  ParseUrl(kPage, "<link rel=stylesheet integrity=x href=a.css>");
  ClearRewriteDriver();
  for (bool proxy_mode : {true, false}) {
    EXPECT_EQ(kCssBody, FetchInPlace(kCss, proxy_mode));
    // A browser that has the optimized file must not keep it.
    EXPECT_EQ(kCssBody, FetchInPlace(kCss, proxy_mode, optimized_etag.c_str()));
    EXPECT_EQ(HttpStatus::kOK, response_headers_.status_code());
    // Another file still gains.
    FetchInPlace("http://test.com/dir/b.css", proxy_mode);
    EXPECT_EQ(kMinifiedCss,
              FetchInPlace("http://test.com/dir/b.css", proxy_mode));
  }
}

// Nothing is stored yet.
TEST_F(IntegrityPinsTest, AFirstRequestIsServedAndNotOptimized) {
  AddFilter(RewriteOptions::kRewriteCss);
  SetResponseWithDefaultHeaders(kCss, kContentTypeCss, kCssBody, 1000);
  ParseUrl(kPage, "<link rel=preload integrity=x href=a.css>");
  ClearRewriteDriver();
  const int64 inserts = lru_cache()->num_inserts();
  EXPECT_EQ(kCssBody, FetchInPlace(kCss, true /* proxy_mode */));
  EXPECT_EQ(kCssBody, FetchInPlace(kCss, true /* proxy_mode */));
  // At most the original.
  EXPECT_GE(inserts + 1, static_cast<int64>(lru_cache()->num_inserts()));
}

}  // namespace

}  // namespace net_instaweb

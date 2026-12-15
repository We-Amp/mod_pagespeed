// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The Web Bot Auth conformance vectors through the nginx adapter's header
// view, on structs laid out like ngx_list_t, ngx_list_part_t and
// ngx_table_elt_t (nginx itself cannot be linked into a test). Each vector's
// header lines are spread over list parts the way ngx_list_push spreads
// them, so the walk across parts is exercised too. Each vector's authority
// reaches the service the way nginx holds it: a Host header line, the line
// nginx makes from an HTTP/2 ":authority", an HTTP/3 ":authority" held in
// r->host_start and r->host_end, or an absolute-form request line.

#include <cstddef>
#include <cstring>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/nginx/ngx_webbotauth_header_view.h"
#include "pagespeed/system/webbotauth_service.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/system/webbotauth_conformance.h"

namespace net_instaweb {
namespace {

struct Str {
  size_t len;
  unsigned char* data;
};

struct Elt {
  size_t hash;
  Str key;
  Str value;
  unsigned char* lowcase_key;
};

struct Part {
  void* elts;
  size_t nelts;
  Part* next;
};

struct List {
  Part* last;
  Part part;
  size_t size;
  size_t nalloc;
};

using HeaderView = NgxWebBotAuthHeaderView<Elt, Part, List>;

// A header list built like ngx_list_push builds one, `nalloc` elements per
// part.
class FakeHeaderList {
 public:
  explicit FakeHeaderList(size_t nalloc) {
    list_.part.elts = NewElts(nalloc);
    list_.part.nelts = 0;
    list_.part.next = nullptr;
    list_.last = &list_.part;
    list_.size = sizeof(Elt);
    list_.nalloc = nalloc;
  }

  void Push(const GoogleString& name, const GoogleString& value) {
    Part* last = list_.last;
    if (last->nelts == list_.nalloc) {
      parts_.push_back(std::make_unique<Part>());
      last->next = parts_.back().get();
      last = last->next;
      last->elts = NewElts(list_.nalloc);
      last->nelts = 0;
      last->next = nullptr;
      list_.last = last;
    }
    Elt* e = static_cast<Elt*>(last->elts) + last->nelts++;
    e->hash = 1;
    e->key = Keep(name);
    e->value = Keep(value);
    e->lowcase_key = nullptr;
  }

  // The first line named `name` (ASCII case-insensitive), as nginx keeps
  // r->headers_in.host; null when there is none.
  const Elt* Find(StringPiece name) const {
    for (const Part* part = &list_.part; part != nullptr; part = part->next) {
      const Elt* e = static_cast<const Elt*>(part->elts);
      for (size_t i = 0; i < part->nelts; ++i) {
        if (StringCaseEqual(
                StringPiece(reinterpret_cast<const char*>(e[i].key.data),
                            e[i].key.len),
                name)) {
          return &e[i];
        }
      }
    }
    return nullptr;
  }

  const List* list() const { return &list_; }
  size_t parts() const { return parts_.size() + 1; }

 private:
  void* NewElts(size_t n) {
    elts_.push_back(std::make_unique<Elt[]>(n));
    return elts_.back().get();
  }

  // nginx leaves data null for an empty value it never allocated.
  Str Keep(const GoogleString& s) {
    if (s.empty()) return Str{0, nullptr};
    bytes_.push_back(std::make_unique<GoogleString>(s));
    return Str{s.size(), reinterpret_cast<unsigned char*>(
                             const_cast<char*>(bytes_.back()->data()))};
  }

  List list_;
  std::vector<std::unique_ptr<Part>> parts_;
  std::vector<std::unique_ptr<Elt[]>> elts_;
  std::vector<std::unique_ptr<GoogleString>> bytes_;
};

// Where nginx's request line parser leaves r->host_end for `authority`:
// after an IP literal's ']', else at the port's ':' or the end.
size_t HostEnd(StringPiece authority) {
  const StringPiece::size_type end =
      authority[0] == '[' ? authority.find(']') + 1 : authority.find(':');
  return end == StringPiece::npos ? authority.size() : end;
}

webbotauth::WbaOutcome ClassifyThroughNginxView(
    const WebBotAuthService& service, const WbaConformanceVector& v,
    size_t nalloc) {
  FakeHeaderList list(nalloc);
  // HTTP/2 and HTTP/3: nginx turns ":authority" into a Host header line,
  // ahead of the regular fields.
  if (v.authority_source == "h2-authority") {
    list.Push("host", v.authority);
  }
  for (const auto& [name, value] : v.headers) {
    list.Push(name, value);
  }
  // The request line, and r->host_start and r->host_end the way nginx
  // leaves them: for an absolute-form target, pointing into the request
  // line, the host ending before the port (older nginx's parser); for an
  // HTTP/3 ":authority", bounding the value in its own buffer, port
  // included, with nothing readable after it.
  const bool absolute_form = v.authority_source == "absolute-form";
  const GoogleString request_line =
      absolute_form
          ? StrCat(v.method, " http://", v.authority, v.wire_path, " HTTP/1.1")
          : StrCat(v.method, " ", v.wire_path, " HTTP/1.1");
  const auto* line =
      reinterpret_cast<const unsigned char*>(request_line.data());
  std::unique_ptr<unsigned char[]> h3_value;
  const unsigned char* host_start = nullptr;
  const unsigned char* host_end = nullptr;
  if (absolute_form) {
    host_start = line + v.method.size() + strlen(" http://");
    host_end = host_start + HostEnd(v.authority);
  } else if (v.authority_source == "h3-authority") {
    // Exactly the value's bytes: no NUL or other byte follows it.
    h3_value = std::make_unique<unsigned char[]>(v.authority.size());
    memcpy(h3_value.get(), v.authority.data(), v.authority.size());
    host_start = h3_value.get();
    host_end = host_start + v.authority.size();
  }
  const StringPiece authority = NgxWebBotAuthRawAuthority(
      host_start, host_end, line, request_line.size(), list.Find("Host"));
  EXPECT_EQ(v.authority, authority) << v.name;

  HeaderView headers(list.list());
  webbotauth::WbaRequest request;
  request.method = v.method;
  request.authority = authority;
  request.wire_path = v.wire_path;
  request.headers = &headers;
  return service.Classify(request);
}

TEST(NgxWebBotAuthConformanceTest, VectorsThroughTheNginxHeaderView) {
  WbaConformanceSuite suite;
  GoogleString error;
  ASSERT_TRUE(LoadWbaConformanceSuite(&suite, &error)) << error;
  WbaConformanceHarness harness(suite);
  // One part per line, a few lines per part, and everything in one part.
  for (size_t nalloc : {size_t{1}, size_t{3}, size_t{20}}) {
    for (const WbaConformanceVector& v : suite.vectors) {
      SCOPED_TRACE(nalloc);
      ExpectWbaConformance(
          v, ClassifyThroughNginxView(harness.service(), v, nalloc));
    }
  }
}

// The port is read after host_end only inside the request line, and never
// past its end.
TEST(NgxWebBotAuthRawAuthorityTest, ReadsStayInBounds) {
  const Elt* no_host = nullptr;
  // An ":authority" value followed by bytes that look like more port: only
  // the value counts.
  const GoogleString buffer = "example.com:8443:1234";
  const auto* value = reinterpret_cast<const unsigned char*>(buffer.data());
  const GoogleString other_line = "GET / HTTP/3";
  const auto* other = reinterpret_cast<const unsigned char*>(other_line.data());
  EXPECT_EQ("example.com:8443",
            NgxWebBotAuthRawAuthority(value, value + 16, other,
                                      other_line.size(), no_host));
  // A value that stops at a ':' outside the request line gets no port.
  EXPECT_EQ("example.com",
            NgxWebBotAuthRawAuthority(value, value + 11, other,
                                      other_line.size(), no_host));
  // In the request line, the port's digits stop at the line's end.
  const GoogleString line = "GET http://example.com:8443";
  const auto* l = reinterpret_cast<const unsigned char*>(line.data());
  EXPECT_EQ("example.com:84", NgxWebBotAuthRawAuthority(
                                  l + 11, l + 22, l, line.size() - 2, no_host));
  // A host that ends at the line's end reads nothing after it.
  EXPECT_EQ("example.com",
            NgxWebBotAuthRawAuthority(l + 11, l + 22, l, 22, no_host));
  // Newer nginx ends an absolute-form host after its port.
  EXPECT_EQ("example.com:8443",
            NgxWebBotAuthRawAuthority(l + 11, l + 27, l, line.size(), no_host));
}

TEST(NgxWebBotAuthHeaderViewTest, ProbeAndCollect) {
  FakeHeaderList list(2);
  list.Push("Host", "example.com");
  list.Push("signature-input", "");
  list.Push("X-Other", "a");
  list.Push("SIGNATURE-INPUT", "sig1=()");
  list.Push("Signature-Inputs", "x");
  EXPECT_EQ(3u, list.parts());
  HeaderView view(list.list());
  // An empty first line does not hide the second.
  EXPECT_TRUE(view.HasNonEmpty("Signature-Input"));
  EXPECT_FALSE(view.HasNonEmpty("Signature"));
  EXPECT_FALSE(view.HasNonEmpty("Absent"));
  std::vector<StringPiece> lines;
  view.Collect("Signature-Input", &lines);
  ASSERT_EQ(2u, lines.size());
  EXPECT_TRUE(lines[0].empty());
  EXPECT_EQ("sig1=()", lines[1]);
}

}  // namespace
}  // namespace net_instaweb

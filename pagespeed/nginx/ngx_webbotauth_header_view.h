// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The nginx request's header lines (r->headers_in.headers) as the Web Bot
// Auth service's HeaderView (pagespeed/system/webbotauth_service.h), and the
// authority the request named.
//
// A template over the list, part and element types, so it can be unit-tested
// without nginx (//test/pagespeed/nginx:ngx_webbotauth_conformance_test);
// the module instantiates it with ngx_list_t, ngx_list_part_t and
// ngx_table_elt_t.

#ifndef PAGESPEED_NGINX_NGX_WEBBOTAUTH_HEADER_VIEW_H_
#define PAGESPEED_NGINX_NGX_WEBBOTAUTH_HEADER_VIEW_H_

#include <cstddef>
#include <vector>

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/webbotauth_service.h"

namespace net_instaweb {

template <typename Elt, typename Part, typename List>
class NgxWebBotAuthHeaderView : public webbotauth::HeaderView {
 public:
  explicit NgxWebBotAuthHeaderView(const List* list) : list_(list) {}

  bool HasNonEmpty(StringPiece name) const override {
    bool found = false;
    ForEachLine(name, [&found](const Elt& line) {
      if (line.value.len > 0) found = true;
      return !found;
    });
    return found;
  }

  void Collect(StringPiece name, std::vector<StringPiece>* out) const override {
    ForEachLine(name, [out](const Elt& line) {
      out->push_back(
          line.value.data == nullptr
              ? StringPiece()
              : StringPiece(reinterpret_cast<const char*>(line.value.data),
                            line.value.len));
      return true;
    });
  }

 private:
  // Calls `fn` for every line named `name` (ASCII case-insensitive), in
  // wire order, until it returns false.
  template <typename Fn>
  void ForEachLine(StringPiece name, Fn fn) const {
    for (const Part* part = &list_->part; part != nullptr; part = part->next) {
      const Elt* h = static_cast<const Elt*>(part->elts);
      for (size_t i = 0; i < part->nelts; ++i) {
        if (h[i].key.len == name.size() &&
            StringCaseEqual(
                StringPiece(reinterpret_cast<const char*>(h[i].key.data),
                            h[i].key.len),
                name) &&
            !fn(h[i])) {
          return;
        }
      }
    }
  }

  const List* const list_;
};

// The authority an nginx request named, exactly as received (see
// webbotauth::WbaRequest::authority), for the service to normalise:
//   - for an absolute-form request target, the request line's host and port,
//     which win over Host (RFC 9112 section 3.2.2): `host_start` and
//     `host_end` are r->host_start and r->host_end. The port is read from
//     the bytes after host_end, not from r->port_end, which nginx does not
//     move when it copies a long request line into a larger buffer;
//   - else the Host header, `host` being r->headers_in.host. HTTP/2 and
//     HTTP/3 turn ":authority" into that header.
// Empty when the request named no authority. r->headers_in.server is not
// used: nginx has removed the port and a trailing dot from it.
template <typename Elt>
StringPiece NgxWebBotAuthRawAuthority(const unsigned char* host_start,
                                      const unsigned char* host_end,
                                      const Elt* host) {
  if (host_start != nullptr && host_end != nullptr) {
    const unsigned char* end = host_end;
    if (*end == ':') {
      // nginx accepted the request line, so the port's digits are followed
      // by '/', '?' or ' ' inside the same buffer.
      for (++end; *end >= '0' && *end <= '9'; ++end) {
      }
    }
    return StringPiece(reinterpret_cast<const char*>(host_start),
                       end - host_start);
  }
  if (host == nullptr || host->value.data == nullptr) {
    return StringPiece();
  }
  return StringPiece(reinterpret_cast<const char*>(host->value.data),
                     host->value.len);
}

}  // namespace net_instaweb

#endif  // PAGESPEED_NGINX_NGX_WEBBOTAUTH_HEADER_VIEW_H_

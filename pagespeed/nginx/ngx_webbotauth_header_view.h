// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The nginx request's header lines (r->headers_in.headers) as the Web Bot
// Auth service's HeaderView (pagespeed/system/webbotauth_service.h).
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

}  // namespace net_instaweb

#endif  // PAGESPEED_NGINX_NGX_WEBBOTAUTH_HEADER_VIEW_H_

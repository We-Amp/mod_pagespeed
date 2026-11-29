/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 * 
 *   http://www.apache.org/licenses/LICENSE-2.0
 * 
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

//
// Contains CssResourceSlot (for representing locations in CSS AST during async
// rewrites) and CssResourceSlotFactory (for getting the same slot object for
// the same location).

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_CSS_RESOURCE_SLOT_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_CSS_RESOURCE_SLOT_H_

#include <cstddef>
#include <set>

#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"

namespace Css {
class Values;
}

namespace net_instaweb {

class HtmlElement;
class RewriteOptions;

// A place storing a rewritable URL inside a CSS AST.
class CssResourceSlot : public ResourceSlot {
 public:
  void Render() override;
  void Finished() override;
  GoogleString LocationString() const override;

  HtmlElement* element() const override { return nullptr; }
  Css::Values* values() const { return values_; }
  size_t value_index() const { return value_index_; }
  UrlRelativity url_relativity() const { return url_relativity_; }

  bool DirectSetUrl(const StringPiece& url) override;
  bool CanDirectSetUrl() override { return true; }

  // When false, the URL is written absolute: never trimmed or made relative
  // to the trim URL.
  void set_trim_allowed(bool allowed) { trim_allowed_ = allowed; }

 protected:
  CssResourceSlot(const ResourcePtr& resource, const GoogleUrl& trim_url,
                  const RewriteOptions* options, Css::Values* values,
                  size_t value_index);

  REFCOUNT_FRIEND_DECLARATION(CssResourceSlot);
  ~CssResourceSlot() override;

 private:
  friend class CssResourceSlotFactory;

  Css::Values* values_;
  size_t value_index_;

  UrlRelativity url_relativity_;
  GoogleUrl trim_url_;
  bool trim_allowed_ = true;
  const RewriteOptions* options_;

  CssResourceSlot(const CssResourceSlot&) = delete;
  CssResourceSlot& operator=(const CssResourceSlot&) = delete;
};

using CssResourceSlotPtr = RefCountedPtr<CssResourceSlot>;

// Helper factory that makes sure we get a single CSS object for given value
// slot in the CSS AST.
class CssResourceSlotFactory {
 public:
  CssResourceSlotFactory() {}
  ~CssResourceSlotFactory();

  // Warning: this is only safe if the declaration containing this property is
  // not modified while this exists.
  CssResourceSlotPtr GetSlot(const ResourcePtr& resource,
                             const GoogleUrl& trim_url,
                             const RewriteOptions* options, Css::Values* values,
                             size_t value_index);
  CssResourceSlotPtr UniquifySlot(CssResourceSlotPtr slot);

  // Forgets all slots; the RewriteContexts that use them keep them alive.
  // Call when the walk over one stylesheet is finished.
  void Clear() { slots_.clear(); }

 private:
  class SlotComparator {
   public:
    bool operator()(const CssResourceSlotPtr& p,
                    const CssResourceSlotPtr& q) const;
  };
  using SlotSet = std::set<CssResourceSlotPtr, SlotComparator>;

  SlotSet slots_;
  CssResourceSlotFactory(const CssResourceSlotFactory&) = delete;
  CssResourceSlotFactory& operator=(const CssResourceSlotFactory&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_CSS_RESOURCE_SLOT_H_

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "net/instaweb/rewriter/public/image_hints_filter.h"

#include <utility>

#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/page_work_budget.h"
#include "net/instaweb/rewriter/public/resource_tag_scanner.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/script_tag_scanner.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/srcset_slot.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/semantic_type.h"

namespace net_instaweb {

namespace {

using Candidates = std::vector<SrcSetSlotCollection::ImageCandidate>;

// The resolved URL, or empty if there is none.
GoogleString Resolve(const RewriteDriver& driver, const char* url) {
  if (url == nullptr) {
    return "";
  }
  GoogleUrl resolved(driver.base_url(), url);
  return resolved.IsAnyValid() ? resolved.Spec().as_string() : "";
}

HtmlElement::Attribute* ImageSrcSet(HtmlElement* hint) {
  for (HtmlElement::Attribute& attribute : *hint->mutable_attributes()) {
    if (StringCaseEqual(attribute.name_str(), "imagesrcset")) {
      return &attribute;
    }
  }
  return nullptr;
}

Candidates ParseCandidates(const HtmlElement::Attribute* srcset) {
  Candidates candidates;
  if (srcset != nullptr && srcset->DecodedValueOrNull() != nullptr) {
    SrcSetSlotCollection::ParseSrcSet(srcset->DecodedValueOrNull(),
                                      &candidates);
  }
  return candidates;
}

// The resolved URLs of a hint.
std::vector<GoogleString> HintUrls(const RewriteDriver& driver,
                                   HtmlElement* hint) {
  std::vector<GoogleString> urls;
  urls.push_back(Resolve(driver, hint->AttributeValue(HtmlName::kHref)));
  for (const auto& candidate : ParseCandidates(ImageSrcSet(hint))) {
    urls.push_back(Resolve(driver, candidate.url.c_str()));
  }
  return urls;
}

// Whether the module may give an image with this resolved URL another one, in a
// document where image URLs can change.
bool MayRewrite(const GoogleString& resolved, RewriteDriver* driver) {
  const RewriteOptions* options = driver->options();
  return !resolved.empty() && options->IsAllowed(resolved) &&
         options->domain_lawyer()->IsDomainAuthorized(
             driver->decoded_base_url(), GoogleUrl(resolved));
}

// Whether the URL's extension says that it is of this type.
bool IsOfType(const GoogleString& resolved, const char* type) {
  const ContentType* url_type =
      NameExtensionToContentType(GoogleUrl(resolved).LeafSansQuery());
  const ContentType* hint_type =
      type == nullptr ? nullptr : MimeTypeToContentType(type);
  return url_type != nullptr && hint_type != nullptr &&
         url_type->type() == hint_type->type();
}

}  // namespace

const char ImageHintsSecondFilter::kKept[] = "image_preloads_kept";
const char ImageHintsSecondFilter::kChanged[] = "image_preloads_changed";
const char ImageHintsSecondFilter::kRemoved[] = "image_preloads_removed";

ImageHintsFirstFilter::ImageHintsFirstFilter(RewriteDriver* driver)
    : CommonFilter(driver) {}

ImageHintsFirstFilter::~ImageHintsFirstFilter() {}

ImageHintsFirstFilter::Urls ImageHintsFirstFilter::ImageUrls(
    HtmlElement* element, RewriteDriver* driver) {
  Urls urls;
  const auto add = [&](StringPiece place, const char* url) {
    GoogleString resolved = Resolve(*driver, url);
    if (!resolved.empty()) {
      urls[place.as_string()] = {url, std::move(resolved)};
    }
  };
  resource_tag_scanner::UrlCategoryVector attributes;
  resource_tag_scanner::ScanElement(element, driver->options(), &attributes);
  for (const auto& attribute : attributes) {
    if (attribute.category == semantic_type::kImage) {
      add(attribute.url->name_str(), attribute.url->DecodedValueOrNull());
    }
  }
  // Filters that load an image later move its URLs to a name of their own, and
  // may put a placeholder in the src.
  add("src", element->AttributeValue(HtmlName::kDataPagespeedLazySrc));
  add("src", element->AttributeValue(HtmlName::kDataPagespeedHighResSrc));
  const struct {
    HtmlName::Keyword name;
    const char* place;
  } kSrcSets[] = {
      {HtmlName::kSrcset, "srcset"},
      {HtmlName::kDataSrcset, "data-srcset"},
      {HtmlName::kDataPagespeedLazySrcset, "srcset"},
      {HtmlName::kDataPagespeedHighResSrcset, "srcset"},
  };
  for (const auto& srcset : kSrcSets) {
    int i = 0;
    for (const auto& candidate :
         ParseCandidates(element->FindAttribute(srcset.name))) {
      add(StrCat(srcset.place, " ", IntegerToString(i++)),
          candidate.url.c_str());
    }
  }
  return urls;
}

void ImageHintsFirstFilter::StartDocumentImpl() {
  // Otherwise image URLs stay, and so do the hints. Some filters win over
  // image_preserve_urls.
  const RewriteOptions* options = driver()->options();
  enabled_ = driver()->can_modify_urls() &&
             (options->ImageUrlsCanChangeInHtml() ||
              options->Enabled(RewriteOptions::kExtendCacheImages));
  app_router_ = false;
  pages_router_ = false;
  num_urls_ = 0;
  hints_.clear();
  elements_.clear();
  images_.clear();
}

void ImageHintsFirstFilter::StartElementImpl(HtmlElement* element) {
  // ScanFilter has seen this whole flush window already.
  const bool hydrated = driver()->is_hydrated_document();
  for (const HtmlElement::Attribute& attribute : element->attributes()) {
    if (!hydrated || pages_router_) {
      break;
    }
    // Next.js 15 marks its head tags with the attribute, earlier versions put
    // <meta name="next-head-count"> after them.
    const char* value = attribute.DecodedValueOrNull();
    if (StringCaseEqual(attribute.name_str(), "data-next-head") ||
        (value != nullptr && ((attribute.keyword() == HtmlName::kId &&
                               StringPiece(value) == "__NEXT_DATA__") ||
                              (attribute.keyword() == HtmlName::kName &&
                               StringPiece(value) == "next-head-count")))) {
      pages_router_ = true;
    }
  }
  if (!enabled_ || IsInsideSometimesLiteralElement(element)) {
    // Browsers that run scripts read the latter as text.
    return;
  }
  if (element->keyword() == HtmlName::kLink &&
      StringCaseEqual(element->AttributeValue(HtmlName::kRel), "preload")) {
    if (StringCaseEqual(element->AttributeValue(HtmlName::kAs), "image")) {
      hints_.push_back(element);
    }
    return;
  }
  elements_.push_back(element);
}

void ImageHintsFirstFilter::CharactersImpl(HtmlCharactersNode* characters) {
  // The App Router sends the data to hydrate with in these scripts.
  if (driver()->is_hydrated_document() && !app_router_ &&
      characters->parent() != nullptr &&
      characters->parent()->keyword() == HtmlName::kScript &&
      characters->contents().find("self.__next_f") != GoogleString::npos) {
    app_router_ = true;
  }
}

void ImageHintsFirstFilter::Flush() {
  if (!hints_.empty()) {
    const int64_t limit =
        driver()->page_work_budget()->limits().image_hint_urls;
    for (HtmlElement* element : elements_) {
      if (num_urls_ >= limit) {
        break;
      }
      Urls urls = ImageUrls(element, driver());
      num_urls_ += urls.size();
      if (!urls.empty() && num_urls_ <= limit) {
        images_[element] = std::move(urls);
      }
    }
  }
  elements_.clear();
}

ImageHintsSecondFilter::ImageHintsSecondFilter(RewriteDriver* driver,
                                               ImageHintsFirstFilter* first)
    : CommonFilter(driver), first_(first) {
  Statistics* statistics = driver->server_context()->statistics();
  kept_ = statistics->GetVariable(kKept);
  changed_ = statistics->GetVariable(kChanged);
  removed_ = statistics->GetVariable(kRemoved);
}

ImageHintsSecondFilter::~ImageHintsSecondFilter() {}

void ImageHintsSecondFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kKept);
  statistics->AddVariable(kChanged);
  statistics->AddVariable(kRemoved);
}

void ImageHintsSecondFilter::StartDocumentImpl() {
  present_.clear();
  uses_.clear();
}

void ImageHintsSecondFilter::StartElementImpl(HtmlElement* element) {
  if (!first_->hints_.empty()) {
    present_.insert(element);
  }
}

void ImageHintsSecondFilter::RecordImages() {
  for (const auto& image : first_->images_) {
    ImageHintsFirstFilter::Urls after;
    if (present_.count(image.first) > 0) {
      after = ImageHintsFirstFilter::ImageUrls(
          const_cast<HtmlElement*>(image.first), driver());
    }
    const auto srcset = image.second.lower_bound("srcset ");
    const bool had_srcset = srcset != image.second.end() &&
                            HasPrefixString(srcset->first, "srcset ");
    const bool gets_srcset = !had_srcset && after.count("srcset 0") > 0;
    const bool lazy = StringCaseEqual(
        image.first->AttributeValue(HtmlName::kLoading), "lazy");
    for (const auto& use : image.second) {
      const GoogleString& before = use.second.resolved;
      const auto now = after.find(use.first);
      const bool is_src = use.first == "src";
      const bool changed = now == after.end() ||
                           now->second.resolved != before ||
                           (is_src && gets_srcset);
      Use& entry = uses_[before];
      entry.changed |= changed;
      entry.all_lazy &= lazy;
      if (present_.count(image.first) == 0) {
        // Not in the response, so it says nothing about the URL.
        continue;
      }
      if (is_src && had_srcset) {
        // Browsers take the candidate, if the srcset has this URL as well.
        bool in_srcset = false;
        for (const auto& other : image.second) {
          in_srcset |= HasPrefixString(other.first, "srcset ") &&
                       other.second.resolved == before;
        }
        if (in_srcset) {
          continue;
        }
      }
      const bool usable = now != after.end() && !(is_src && gets_srcset) &&
                          !HasPrefixString(now->second.resolved, "data:");
      if (!usable ||
          (entry.known && entry.url.resolved != now->second.resolved)) {
        entry.usable = false;
      } else {
        entry.url = now->second;
      }
      entry.known = true;
    }
  }
}

void ImageHintsSecondFilter::Remove(HtmlElement* hint) {
  driver()->DeleteNode(hint);
  removed_->Add(1);
}

void ImageHintsSecondFilter::MakeInert(HtmlElement* hint) {
  bool used = false;
  bool changed = false;
  bool all_lazy = true;
  bool may_rewrite = false;
  for (const GoogleString& url : HintUrls(*driver(), hint)) {
    const auto use = uses_.find(url);
    if (use != uses_.end()) {
      used = true;
      changed |= use->second.changed;
      all_lazy &= use->second.all_lazy;
    }
    may_rewrite |= MayRewrite(url, driver());
  }
  if (!used && may_rewrite) {
    if (hint->AttributeValue(HtmlName::kHref) != nullptr) {
      Remove(hint);
      return;
    }
    changed = true;
  }
  if (changed || (used && all_lazy && may_rewrite)) {
    // React does not look at media, so the author's own can go.
    hint->DeleteAttribute(HtmlName::kMedia);
    driver()->AddAttribute(hint, HtmlName::kMedia, "not all");
    changed_->Add(1);
  } else {
    kept_->Add(1);
  }
}

ImageHintsSecondFilter::Result ImageHintsSecondFilter::Map(GoogleString* url) {
  const GoogleString resolved = Resolve(*driver(), url->c_str());
  const auto found = uses_.find(resolved);
  if (found == uses_.end() || !found->second.known) {
    return MayRewrite(resolved, driver()) ? kUnknownUrl : kSameUrl;
  }
  if (!found->second.usable) {
    return kUnknownUrl;
  }
  if (found->second.url.resolved == resolved) {
    return kSameUrl;
  }
  // A <base> may apply to only one of the two.
  *url = driver()->base_url().Spec() == driver()->google_url().Spec()
             ? found->second.url.written
             : found->second.url.resolved;
  return kNewUrl;
}

void ImageHintsSecondFilter::Update(HtmlElement* hint) {
  HtmlElement::Attribute* href = hint->FindAttribute(HtmlName::kHref);
  Candidates candidates = ParseCandidates(ImageSrcSet(hint));
  const char* type = hint->AttributeValue(HtmlName::kType);
  bool new_url = false;
  bool right_type = true;
  // Returns false if it is not known what the URL became.
  const auto update = [&](GoogleString* url) {
    const Result result = Map(url);
    if (result == kNewUrl) {
      new_url = true;
      right_type &= IsOfType(Resolve(*driver(), url->c_str()), type);
    }
    return result != kUnknownUrl;
  };
  for (auto& candidate : candidates) {
    if (!update(&candidate.url)) {
      Remove(hint);
      return;
    }
  }
  const bool new_srcset = new_url;
  GoogleString new_href;
  bool drop_href = false;
  bool set_href = false;
  if (href != nullptr && href->DecodedValueOrNull() != nullptr) {
    new_href = href->DecodedValueOrNull();
    // Only browsers that do not know imagesrcset look at it next to one.
    const GoogleString old_href = new_href;
    drop_href = !update(&new_href);
    set_href = !drop_href && new_href != old_href;
  }
  if ((candidates.empty() && (new_href.empty() || drop_href)) ||
      (new_srcset && !SrcSetSlotCollection::IsValidSrcSet(candidates)) ||
      (new_url && ScriptTagScanner::HasIntegrityAttribute(hint))) {
    // No URL that is known to be right, or a digest of other bytes.
    Remove(hint);
    return;
  }
  if (!new_url && !drop_href) {
    kept_->Add(1);
    return;
  }
  changed_->Add(1);
  if (new_srcset) {
    ImageSrcSet(hint)->SetValue(SrcSetSlotCollection::Serialize(candidates));
  }
  if (new_url && !right_type) {
    hint->DeleteAttribute(HtmlName::kType);
  }
  // Deleting an attribute can move the others.
  if (drop_href) {
    hint->DeleteAttribute(HtmlName::kHref);
  } else if (set_href) {
    hint->FindAttribute(HtmlName::kHref)->SetValue(new_href);
  }
}

void ImageHintsSecondFilter::Flush() {
  RecordImages();
  for (HtmlElement* hint : first_->hints_) {
    if (present_.count(hint) == 0) {
      continue;
    }
    if (!driver()->is_hydrated_document()) {
      Update(hint);
    } else if (first_->app_router_ && !first_->pages_router_) {
      MakeInert(hint);
    } else {
      const char* href = hint->AttributeValue(HtmlName::kHref);
      if (href == nullptr || MayRewrite(Resolve(*driver(), href), driver())) {
        Remove(hint);
      } else {
        kept_->Add(1);
      }
    }
  }
  first_->hints_.clear();
  first_->images_.clear();
  present_.clear();
  uses_.clear();
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// A <link rel=preload as=image> names an image by the URL that the page gives
// it. When the module gives the image another URL, a hint that stays as it is
// makes the browser fetch the original as well. This pair of filters decides
// about each hint once the URLs of the images are final. Both are resolved in
// the same pass, so a hint and its image cannot disagree.
//
// On most pages the hint gets the URL that the image got:
//  - imagesrcset: each candidate gets its new URL, descriptors stay.
//  - href: the new URL of the src or srcset candidate that has this URL. For an
//    image with a srcset the candidate counts, because browsers load from it.
//  - the images that use the URL disagree about the new one, it is a data: URL,
//    or a src became a srcset: the hint is removed.
//  - no image in the hint's flush window uses the URL: it is removed if the
//    module may rewrite it, because a later image or a stylesheet may, and
//    stays otherwise. The same goes for images past a fixed number of URLs.
//  - the hint has integrity=: it is removed if it would get another URL,
//    because the digest is of the original.
//  - nothing changed: the hint stays as written.
// A flush window without an image hint costs next to nothing.
//
// On a page that a client-side framework hydrates this would not help. React
// adds an image preload of its own, with the URL it rendered, unless the
// document has one with the same rel, as and href (or imagesrcset and
// imagesizes). So for the App Router of Next.js the hint stays for React to
// find, and gets media="not all", with which browsers do not fetch it:
//  - an image in the flush window got another URL for a URL of the hint: the
//    hint becomes inert, whatever else is true. The browser then loads what the
//    image says, once.
//  - all images that use them are lazy: also inert, if the module may rewrite
//    one of the URLs. WebKit would fetch such an image twice, for the hint and
//    again when it comes into view.
//  - the hint's URLs are used and none changed: it stays as written.
//  - no image uses them: removed if the module may rewrite one of them; React
//    adds it later. One without an href may be an ordinary element of React's
//    tree, which has to stay for hydration: it becomes inert.
//
// The Next.js Pages Router compares every attribute of the tags it put in the
// head, and would add a changed hint again. There, on other hydrated pages, and
// whenever it is not certain which kind it is, a hint for an image that the
// module may rewrite is removed.

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_IMAGE_HINTS_FILTER_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_IMAGE_HINTS_FILTER_H_

#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "net/instaweb/rewriter/public/common_filter.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class HtmlCharactersNode;
class HtmlElement;
class RewriteDriver;
class Statistics;
class Variable;

// Runs before anything is rewritten: records the page's image hints, and the
// image URLs in the origin's HTML.
class ImageHintsFirstFilter : public CommonFilter {
 public:
  explicit ImageHintsFirstFilter(RewriteDriver* driver);
  ~ImageHintsFirstFilter() override;

  void StartDocumentImpl() override;
  void StartElementImpl(HtmlElement* element) override;
  void EndElementImpl(HtmlElement* element) override {}
  void CharactersImpl(HtmlCharactersNode* characters) override;
  void Flush() override;
  const char* Name() const override { return "ImageHintsFirst"; }

 private:
  friend class ImageHintsSecondFilter;

  struct Url {
    GoogleString written;
    GoogleString resolved;
  };
  // The image URLs of one element by the place that names them: an attribute,
  // or a candidate in one.
  using Urls = std::map<GoogleString, Url>;

  static Urls ImageUrls(HtmlElement* element, RewriteDriver* driver);

  // Of the document so far.
  bool enabled_ = false;
  bool app_router_ = false;
  bool pages_router_ = false;
  int64_t num_urls_ = 0;
  // Of the current flush window. The second filter clears them, before the
  // elements go away.
  std::vector<HtmlElement*> hints_;
  std::vector<HtmlElement*> elements_;
  std::map<const HtmlElement*, Urls> images_;
};

// Runs when all URLs are final, and decides about each hint; see above.
class ImageHintsSecondFilter : public CommonFilter {
 public:
  ImageHintsSecondFilter(RewriteDriver* driver, ImageHintsFirstFilter* first);
  ~ImageHintsSecondFilter() override;

  // Image hints that left as written, with another URL or inert, and not at
  // all.
  static const char kKept[];
  static const char kChanged[];
  static const char kRemoved[];
  static void InitStats(Statistics* statistics);

  void StartDocumentImpl() override;
  void StartElementImpl(HtmlElement* element) override;
  void EndElementImpl(HtmlElement* element) override {}
  void Flush() override;
  const char* Name() const override { return "ImageHintsSecond"; }

 private:
  // What the images of this flush window made of one of the page's URLs.
  struct Use {
    bool changed = false;
    bool all_lazy = true;
    // Whether an image says what the URL became, and all agree on `url`.
    bool known = false;
    bool usable = true;
    ImageHintsFirstFilter::Url url;
  };
  enum Result { kSameUrl, kNewUrl, kUnknownUrl };

  void RecordImages();
  void MakeInert(HtmlElement* hint);
  void Update(HtmlElement* hint);
  void Remove(HtmlElement* hint);
  // Replaces a URL of a hint by the one that its images got.
  Result Map(GoogleString* url);

  ImageHintsFirstFilter* first_;
  // Elements of this flush window that are in the response.
  std::set<const HtmlElement*> present_;
  // By the resolved URL in the origin's HTML.
  std::map<GoogleString, Use> uses_;
  Variable* kept_;
  Variable* changed_;
  Variable* removed_;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_IMAGE_HINTS_FILTER_H_

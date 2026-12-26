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

#include "net/instaweb/rewriter/public/rewrite_options.h"

#include <atomic>
#include <cstdint>
#include <iterator>
#include <memory>

#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/experiment_util.h"
#include "net/instaweb/rewriter/public/image_rewrite_filter.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/packs/signature_format.h"
#include "pagespeed/kernel/util/copy_on_write.h"
#include "test/net/instaweb/rewriter/rewrite_options_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/message_handler_test_base.h"
#include "test/pagespeed/kernel/base/mock_hasher.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"

namespace net_instaweb {

class RewriteOptionsTest : public RewriteOptionsTestBase<RewriteOptions> {
 protected:
  using FilterSet = RewriteOptions::FilterSet;

  RewriteOptionsTest() : options_(&thread_system_) {}

  void SetUp() override {
    // Deprecation warnings are latched once per filter name per process:
    // reset the latch so a test asserting a warning, or its absence, does
    // not depend on the order tests run in this binary.
    RewriteOptions::ResetDeprecatedFilterWarnings();
  }

  bool NoneEnabled() {
    FilterSet s;
    return OnlyEnabled(s);
  }

  bool OnlyEnabled(const FilterSet& filters) {
    bool ret = true;
    for (RewriteOptions::Filter f = RewriteOptions::kFirstFilter;
         ret && (f < RewriteOptions::kEndOfFilters);
         f = static_cast<RewriteOptions::Filter>(f + 1)) {
      if (filters.IsSet(f)) {
        if (!options_.Enabled(f)) {
          ret = false;
        }
      } else {
        if (options_.Enabled(f)) {
          ret = false;
        }
      }
    }
    return ret;
  }

  bool OnlyEnabled(RewriteOptions::Filter filter) {
    FilterSet s;
    s.Insert(filter);
    return OnlyEnabled(s);
  }

  void MergeOptions(const RewriteOptions& one, const RewriteOptions& two) {
    options_.Merge(one);
    options_.Merge(two);
  }

  // Tests either SetOptionFromName or SetOptionFromNameAndLog depending
  // on 'test_log_variant'
  void TestNameSet(RewriteOptions::OptionSettingResult expected_result,
                   bool test_log_variant, const StringPiece& name,
                   const StringPiece& value, MessageHandler* handler) {
    if (test_log_variant) {
      bool expected = (expected_result == RewriteOptions::kOptionOk);
      EXPECT_EQ(expected,
                options_.SetOptionFromNameAndLog(name, value, handler));
    } else {
      GoogleString msg;
      EXPECT_EQ(expected_result, options_.SetOptionFromName(name, value, &msg));
      // Should produce a message exactly when not OK.
      EXPECT_EQ(expected_result != RewriteOptions::kOptionOk, !msg.empty())
          << msg;
    }
  }

  // Helper method that is used to verify different kinds of merges between
  // InlineResourcesWithoutExplicitAuthorization values for global and local
  // options.
  void VerifyInlineUnauthorizedResourceTypeMerges(StringPiece global_option_val,
                                                  StringPiece local_option_val,
                                                  bool expect_script,
                                                  bool expect_stylesheet) {
    std::unique_ptr<RewriteOptions> new_options =
        std::make_unique<RewriteOptions>(&thread_system_);
    // Initialize global options.
    std::unique_ptr<RewriteOptions> global_options =
        std::make_unique<RewriteOptions>(&thread_system_);
    if (!global_option_val.empty()) {
      RewriteOptions::ResourceCategorySet x;
      ASSERT_TRUE(RewriteOptions::ParseInlineUnauthorizedResourceType(
          global_option_val, &x));
      global_options->set_inline_unauthorized_resource_types(x);
    }
    // Initialize local options.
    RewriteOptions local_options(&thread_system_);
    if (!local_option_val.empty()) {
      RewriteOptions::ResourceCategorySet x;
      ASSERT_TRUE(RewriteOptions::ParseInlineUnauthorizedResourceType(
          local_option_val, &x));
      local_options.set_inline_unauthorized_resource_types(x);
    }

    // Merge the options.
    new_options->Merge(*global_options);
    new_options->Merge(local_options);

    // Check what resource types have been authorized.
    EXPECT_EQ(expect_script, new_options->HasInlineUnauthorizedResourceType(
                                 semantic_type::kScript))
        << "Global: " << global_option_val << ", local: " << local_option_val;
    EXPECT_EQ(expect_stylesheet, new_options->HasInlineUnauthorizedResourceType(
                                     semantic_type::kStylesheet))
        << "Global: " << global_option_val << ", local: " << local_option_val;
  }

  // Adds an experiment spec to the options.  We take the spec as a
  // const char* and make a scoped GoogleString specifically to reproduce
  // a bug with lifetime of the experiment option names.
  bool AddExperimentSpec(const char* spec) {
    NullMessageHandler handler;
    GoogleString spec_string(spec);
    return options_.AddExperimentSpec(spec_string, &handler);
  }

  void SetupTestExperimentSpecs() {
    options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
    options_.set_running_experiment(true);

    EXPECT_TRUE(
        AddExperimentSpec("id=1;percent=15;enable=defer_javascript;"
                          "options=CssInlineMaxBytes=1024"));
    EXPECT_TRUE(AddExperimentSpec(
        "id=2;percent=15;enable=resize_images;options=BogusOption=35"));
    EXPECT_TRUE(AddExperimentSpec("id=3;percent=15;enable=defer_javascript"));
    EXPECT_TRUE(
        AddExperimentSpec("id=4;percent=15;enable=defer_javascript;"
                          "options=CssInlineMaxBytes=Cabbage"));
    EXPECT_TRUE(AddExperimentSpec(
        "id=5;percent=15;enable=defer_javascript;"
        "options=Potato=Carrot,5=10,6==9,CssInlineMaxBytes=1024"));
    EXPECT_TRUE(AddExperimentSpec(
        "id=6;percent=15;enable=defer_javascript;"
        "options=JsOutlineMinBytes=4096,JpegRecompresssionQuality=50,"
        "CssInlineMaxBytes=100,JsInlineMaxBytes=123"));
  }

  void VerifyMapOrigin(const DomainLawyer& lawyer,
                       const GoogleString& serving_url,
                       const GoogleString& expected_origin_domain,
                       const GoogleString& expected_host_header,
                       bool expected_is_proxy) {
    GoogleString actual_origin_domain;
    GoogleString actual_host_header;
    bool actual_is_proxy;

    EXPECT_TRUE(lawyer.MapOrigin(serving_url, &actual_origin_domain,
                                 &actual_host_header, &actual_is_proxy));

    EXPECT_EQ(expected_origin_domain, actual_origin_domain);
    EXPECT_EQ(expected_host_header, actual_host_header);
    EXPECT_EQ(expected_is_proxy, actual_is_proxy);
  }

  void VerifyNoMapOrigin(const DomainLawyer& lawyer,
                         const GoogleString& serving_domain) {
    GoogleUrl url(serving_domain);

    ASSERT_TRUE(url.IsWebValid());
    EXPECT_FALSE(lawyer.IsOriginKnown(url));
  }

  void TestSetOptionFromName(bool test_log_variant);

  NullThreadSystem thread_system_;
  RewriteOptions options_;
  MockHasher hasher_;
};

TEST_F(RewriteOptionsTest, DirectoryExperimentSetsNoServerWideChoice) {
  // An ExperimentSpec in .htaccess stays valid, but such options have no
  // effect. In the server configuration they do.
  NullMessageHandler handler;
  static const char kSpec[] =
      "id=2;percent=100;options=CacheFragment=other,CssInlineMaxBytes=77";
  for (bool server : {false, true}) {
    RewriteOptions options(&thread_system_);
    options.set_running_experiment(true);
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionOk,
              options.ParseAndSetOptionFromNameWithScope(
                  RewriteOptions::kExperimentSpec, kSpec,
                  server ? RewriteOptions::kServerScope
                         : RewriteOptions::kDirectoryScope,
                  &msg, &handler))
        << msg;
    EXPECT_EQ(server, msg.empty()) << msg;
    ASSERT_TRUE(options.SetExperimentState(2));
    EXPECT_EQ(server ? "other" : "", options.cache_fragment());
    EXPECT_EQ(77, options.css_inline_max_bytes());
  }
}

TEST_F(RewriteOptionsTest, EnabledStates) {
  options_.set_enabled(RewriteOptions::kEnabledUnplugged);
  ASSERT_FALSE(options_.enabled());
  ASSERT_TRUE(options_.unplugged());
  options_.set_enabled(RewriteOptions::kEnabledOff);
  ASSERT_FALSE(options_.enabled());
  ASSERT_FALSE(options_.unplugged());
  options_.set_enabled(RewriteOptions::kEnabledOn);
  ASSERT_TRUE(options_.enabled());
  ASSERT_FALSE(options_.unplugged());
  options_.set_enabled(RewriteOptions::kEnabledStandby);
  ASSERT_FALSE(options_.enabled());
  ASSERT_FALSE(options_.unplugged());
}

TEST_F(RewriteOptionsTest, DefaultEnabledFilters) {
  ASSERT_TRUE(OnlyEnabled(RewriteOptions::kHtmlWriterFilter));
}

TEST_F(RewriteOptionsTest, InstrumentationDisabled) {
  // Make sure the kCoreFilters enables some filters.
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  ASSERT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  ASSERT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheImages));

  // Now disable all filters and make sure none are enabled.
  for (RewriteOptions::Filter f = RewriteOptions::kFirstFilter;
       f < RewriteOptions::kEndOfFilters;
       f = static_cast<RewriteOptions::Filter>(f + 1)) {
    options_.DisableFilter(f);
  }
  ASSERT_TRUE(NoneEnabled());
}

TEST_F(RewriteOptionsTest, DisableTrumpsEnable) {
  // Disable the default filter.
  options_.DisableFilter(RewriteOptions::kHtmlWriterFilter);
  for (RewriteOptions::Filter f = RewriteOptions::kFirstFilter;
       f < RewriteOptions::kEndOfFilters;
       f = static_cast<RewriteOptions::Filter>(f + 1)) {
    options_.DisableFilter(f);
    options_.EnableFilter(f);
  }
}

TEST_F(RewriteOptionsTest, ForceEnableFilter) {
  options_.DisableFilter(RewriteOptions::kHtmlWriterFilter);
  options_.EnableFilter(RewriteOptions::kHtmlWriterFilter);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kHtmlWriterFilter));

  options_.ForceEnableFilter(RewriteOptions::kHtmlWriterFilter);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kHtmlWriterFilter));
}

TEST_F(RewriteOptionsTest, NumFilterInLevels) {
  const RewriteOptions::RewriteLevel levels[] = {
      RewriteOptions::kOptimizeForBandwidth, RewriteOptions::kCoreFilters,
      RewriteOptions::kMobilizeFilters, RewriteOptions::kTestingCoreFilters,
      RewriteOptions::kAllFilters};

  for (auto level : levels) {
    options_.SetRewriteLevel(level);
    FilterSet s;
    for (RewriteOptions::Filter f = RewriteOptions::kFirstFilter;
         f < RewriteOptions::kEndOfFilters;
         f = static_cast<RewriteOptions::Filter>(f + 1)) {
      if (options_.Enabled(f)) {
        s.Insert(f);
      }
    }

    // Make sure that more than one filter is enabled in the filter set.
    ASSERT_GT(s.size(), 1);
  }
}

TEST_F(RewriteOptionsTest, Enable) {
  FilterSet s;
  for (RewriteOptions::Filter f = RewriteOptions::kFirstFilter;
       f < RewriteOptions::kEndOfFilters;
       f = static_cast<RewriteOptions::Filter>(f + 1)) {
    s.Insert(f);
    s.Insert(RewriteOptions::kHtmlWriterFilter);  // enabled by default
    options_.EnableFilter(f);
    ASSERT_TRUE(OnlyEnabled(s));
  }
}

TEST_F(RewriteOptionsTest, CommaSeparatedList) {
  FilterSet s;
  s.Insert(RewriteOptions::kAddInstrumentation);
  s.Insert(RewriteOptions::kLeftTrimUrls);
  s.Insert(RewriteOptions::kHtmlWriterFilter);  // enabled by default
  static const char kList[] = "add_instrumentation,trim_urls";
  NullMessageHandler handler;
  ASSERT_TRUE(options_.EnableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(s));
  ASSERT_TRUE(options_.DisableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(RewriteOptions::kHtmlWriterFilter));  // default
}

TEST_F(RewriteOptionsTest, CommaSeparatedListRejectsBogusFilter) {
  // A bogus filter name must make the call fail even when accompanied by valid
  // names; the valid names are still applied (documented contract).
  NullMessageHandler handler;
  EXPECT_FALSE(options_.EnableFiltersByCommaSeparatedList(
      "bogus_filter,rewrite_css", &handler));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRewriteCss));

  // The failure must stick regardless of the order of the bad name, and the
  // valid name must still be applied/removed even when the bad name comes
  // first -- this pins the accumulation fix, not merely the early-exit path.
  EXPECT_FALSE(options_.DisableFiltersByCommaSeparatedList(
      "another_bogus_filter,rewrite_css", &handler));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRewriteCss));
  // Use a filter that was not explicitly disabled above: an explicit disable
  // trumps a later "+" adjustment by design.
  EXPECT_FALSE(options_.AdjustFiltersByCommaSeparatedList("+nope,+inline_css",
                                                          &handler));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineCss));
}

// Filters that deliberately have no configuration name, and so cannot be named
// in EnableFilters.  These are internal filters that the rewriter turns on by
// itself; rewrite_filter_names.gperf warns explicitly against listing internal
// filters there, because anything listed becomes reachable from query params.
//
// This list is an allowlist, not a description: a filter belongs here only if
// leaving it unconfigurable is a deliberate decision.  If you add a filter and
// AllFiltersAreNameable fails, the default answer is to give it a name in
// rewrite_filter_names.gperf, not to add it here.
const RewriteOptions::Filter kFiltersWithoutConfigNames[] = {
    RewriteOptions::kComputeVisibleTextDeprecated,  // deprecated, inert
    RewriteOptions::kHandleNoscriptRedirect,        // internal
    RewriteOptions::kHtmlWriterFilter,              // internal, always on
};

bool ExpectedToBeUnnameable(RewriteOptions::Filter filter) {
  for (auto kFiltersWithoutConfigName : kFiltersWithoutConfigNames) {
    if (kFiltersWithoutConfigName == filter) {
      return true;
    }
  }
  return false;
}

// Every filter that is not on the internal allowlist above must have a
// configuration name in rewrite_filter_names.gperf, and that name must map back
// to the same filter.  Without this, a filter can ship fully implemented and
// still be unreachable from any configuration -- which is exactly how the AVIF
// filters shipped unreachable from any configuration.  The DCHECK in
// InitFilterIdToEnumArray()
// validates the enum/id table but says nothing about nameability.
TEST_F(RewriteOptionsTest, AllFiltersAreNameable) {
  for (RewriteOptions::Filter f = RewriteOptions::kFirstFilter;
       f < RewriteOptions::kEndOfFilters;
       f = static_cast<RewriteOptions::Filter>(f + 1)) {
    StringPiece name = RewriteOptions::LookupFilterName(f);
    // Identify the filter by everything we have, so a future failure names the
    // culprit without anyone having to count enum values by hand.
    GoogleString who =
        StrCat("filter enum value ", IntegerToString(static_cast<int>(f)),
               " (id \"", RewriteOptions::FilterId(f), "\", description \"",
               RewriteOptions::FilterName(f), "\")");
    if (ExpectedToBeUnnameable(f)) {
      EXPECT_TRUE(name.empty())
          << who << " is listed in kFiltersWithoutConfigNames as deliberately "
          << "unconfigurable, but rewrite_filter_names.gperf now gives it the "
          << "name \"" << name << "\".  If exposing it is intended, remove it "
          << "from kFiltersWithoutConfigNames.";
    } else {
      ASSERT_FALSE(name.empty())
          << who << " has no entry in net/instaweb/rewriter/"
          << "rewrite_filter_names.gperf, so it cannot be enabled from any "
          << "configuration (EnableFilters, query params, headers).  Add a "
          << "name there, or -- if it is deliberately internal -- add it to "
          << "kFiltersWithoutConfigNames in this file.";
      EXPECT_EQ(f, RewriteOptions::LookupFilter(name))
          << who << " is named \"" << name << "\" but that name does not map "
          << "back to it.";
    }
  }
}

// Pins the four AVIF filter names specifically: they resolve, they
// resolve to the right enum, and they work through the real option-parsing
// entry point a user's config goes through.
TEST_F(RewriteOptionsTest, AvifFilterNames) {
  EXPECT_EQ(RewriteOptions::kConvertJpegToAvif,
            RewriteOptions::LookupFilter("convert_jpeg_to_avif"));
  EXPECT_EQ(RewriteOptions::kConvertToAvifAnimated,
            RewriteOptions::LookupFilter("convert_to_avif_animated"));
  EXPECT_EQ(RewriteOptions::kConvertToAvifLossless,
            RewriteOptions::LookupFilter("convert_to_avif_lossless"));
  EXPECT_EQ(RewriteOptions::kRecompressAvif,
            RewriteOptions::LookupFilter("recompress_avif"));

  FilterSet s;
  s.Insert(RewriteOptions::kConvertJpegToAvif);
  s.Insert(RewriteOptions::kConvertToAvifAnimated);
  s.Insert(RewriteOptions::kConvertToAvifLossless);
  s.Insert(RewriteOptions::kRecompressAvif);
  s.Insert(RewriteOptions::kHtmlWriterFilter);  // enabled by default
  static const char kList[] =
      "convert_jpeg_to_avif,convert_to_avif_animated,"
      "convert_to_avif_lossless,recompress_avif";
  NullMessageHandler handler;
  ASSERT_TRUE(options_.EnableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(s));
  ASSERT_TRUE(options_.DisableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(RewriteOptions::kHtmlWriterFilter));  // default
}

// The AVIF filters are deliberately opt-in only: they must NOT be pulled in by
// the rewrite_images / recompress_images compound flags or by any rewrite
// level, because AVIF encoding is far more CPU-expensive than WebP.  See the
// comment in RewriteOptions::AddByNameToFilterSet.
TEST_F(RewriteOptionsTest, AvifFiltersAreNotInCompoundSets) {
  NullMessageHandler handler;
  ASSERT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("rewrite_images", &handler));
  ASSERT_TRUE(options_.EnableFiltersByCommaSeparatedList("recompress_images",
                                                         &handler));
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kConvertJpegToAvif));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kConvertToAvifAnimated));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kConvertToAvifLossless));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRecompressAvif));
}

TEST_F(RewriteOptionsTest, CompoundFlag) {
  FilterSet s;
  s.Insert(RewriteOptions::kConvertGifToPng);
  s.Insert(RewriteOptions::kConvertJpegToProgressive);
  s.Insert(RewriteOptions::kConvertJpegToWebp);
  s.Insert(RewriteOptions::kConvertPngToJpeg);
  s.Insert(RewriteOptions::kConvertToWebpLossless);
  s.Insert(RewriteOptions::kInlineImages);
  s.Insert(RewriteOptions::kJpegSubsampling);
  s.Insert(RewriteOptions::kRecompressJpeg);
  s.Insert(RewriteOptions::kRecompressPng);
  s.Insert(RewriteOptions::kRecompressWebp);
  s.Insert(RewriteOptions::kResizeImages);
  s.Insert(RewriteOptions::kStripImageMetaData);
  s.Insert(RewriteOptions::kStripImageColorProfile);
  s.Insert(RewriteOptions::kHtmlWriterFilter);  // enabled by default
  static const char kList[] = "rewrite_images";
  NullMessageHandler handler;
  ASSERT_TRUE(options_.EnableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(s));
  ASSERT_TRUE(options_.DisableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(RewriteOptions::kHtmlWriterFilter));  // default
}

TEST_F(RewriteOptionsTest, CompoundFlagRecompressImages) {
  FilterSet s;
  s.Insert(RewriteOptions::kConvertGifToPng);
  s.Insert(RewriteOptions::kConvertJpegToProgressive);
  s.Insert(RewriteOptions::kConvertJpegToWebp);
  s.Insert(RewriteOptions::kConvertPngToJpeg);
  s.Insert(RewriteOptions::kJpegSubsampling);
  s.Insert(RewriteOptions::kRecompressJpeg);
  s.Insert(RewriteOptions::kRecompressPng);
  s.Insert(RewriteOptions::kRecompressWebp);
  s.Insert(RewriteOptions::kStripImageMetaData);
  s.Insert(RewriteOptions::kStripImageColorProfile);
  s.Insert(RewriteOptions::kHtmlWriterFilter);  // enabled by default
  static const char kList[] = "recompress_images";
  NullMessageHandler handler;
  ASSERT_TRUE(options_.EnableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(s));
  ASSERT_TRUE(options_.DisableFiltersByCommaSeparatedList(kList, &handler));
  ASSERT_TRUE(OnlyEnabled(RewriteOptions::kHtmlWriterFilter));  // default
}

TEST_F(RewriteOptionsTest, ParseRewriteLevel) {
  RewriteOptions::RewriteLevel level;
  EXPECT_TRUE(RewriteOptions::ParseRewriteLevel("PassThrough", &level));
  EXPECT_EQ(RewriteOptions::kPassThrough, level);

  EXPECT_TRUE(RewriteOptions::ParseRewriteLevel("CoreFilters", &level));
  EXPECT_EQ(RewriteOptions::kCoreFilters, level);

  EXPECT_TRUE(RewriteOptions::ParseRewriteLevel("MobilizeFilters", &level));
  EXPECT_EQ(RewriteOptions::kMobilizeFilters, level);

  EXPECT_FALSE(RewriteOptions::ParseRewriteLevel(StringPiece(), &level));
  EXPECT_FALSE(RewriteOptions::ParseRewriteLevel("", &level));
  EXPECT_FALSE(RewriteOptions::ParseRewriteLevel("Garbage", &level));
}

TEST_F(RewriteOptionsTest, IsRequestDeclined) {
  RewriteOptions one(&thread_system_);
  one.AddRejectedUrlWildcard("*blocked*");
  one.AddRejectedHeaderWildcard(HttpAttributes::kUserAgent, "*blocked UA*");
  one.AddRejectedHeaderWildcard(HttpAttributes::kXForwardedFor, "12.34.13.*");

  RequestHeaders headers;
  headers.Add(HttpAttributes::kUserAgent, "Chrome");
  ASSERT_FALSE(one.IsRequestDeclined("www.test.com/a", &headers));
  ASSERT_TRUE(one.IsRequestDeclined("www.test.com/blocked", &headers));

  headers.Add(HttpAttributes::kUserAgent, "this is blocked UA agent");
  ASSERT_TRUE(one.IsRequestDeclined("www.test.com/a", &headers));

  headers.Add(HttpAttributes::kUserAgent, "Chrome");
  headers.Add(HttpAttributes::kXForwardedFor, "12.34.13.1");
  ASSERT_TRUE(one.IsRequestDeclined("www.test.com/a", &headers));

  headers.Clear();
  ASSERT_FALSE(one.IsRequestDeclined("www.test.com/a", &headers));
}

TEST_F(RewriteOptionsTest, IsRequestDeclinedMerge) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  RequestHeaders headers;
  one.AddRejectedUrlWildcard("http://www.a.com/b/*");
  EXPECT_TRUE(one.IsRequestDeclined("http://www.a.com/b/sdsd123", &headers));
  EXPECT_FALSE(one.IsRequestDeclined("http://www.a.com/", &headers));
  EXPECT_FALSE(one.IsRequestDeclined("http://www.b.com/b/", &headers));

  two.AddRejectedHeaderWildcard(HttpAttributes::kUserAgent, "*Chrome*");
  two.AddRejectedUrlWildcard("http://www.b.com/b/*");
  MergeOptions(one, two);

  EXPECT_TRUE(options_.IsRequestDeclined("http://www.a.com/b/sds13", &headers));
  EXPECT_FALSE(options_.IsRequestDeclined("http://www.a.com/", &headers));
  EXPECT_TRUE(options_.IsRequestDeclined("http://www.b.com/b/", &headers));

  headers.Add(HttpAttributes::kUserAgent, "firefox");
  EXPECT_FALSE(options_.IsRequestDeclined("http://www.a.com/", &headers));

  headers.Add(HttpAttributes::kUserAgent, "abc Chrome 456");
  EXPECT_TRUE(options_.IsRequestDeclined("http://www.a.com/", &headers));
}

TEST_F(RewriteOptionsTest, MergeLevelsDefault) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  MergeOptions(one, two);
  EXPECT_EQ(RewriteOptions::kPassThrough, options_.level());
}

TEST_F(RewriteOptionsTest, MergeLevelsOneCore) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  MergeOptions(one, two);
  EXPECT_EQ(RewriteOptions::kCoreFilters, options_.level());
}

TEST_F(RewriteOptionsTest, MergeLevelsOneCoreTwoPass) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  two.SetRewriteLevel(RewriteOptions::kPassThrough);  // overrides default
  MergeOptions(one, two);
  EXPECT_EQ(RewriteOptions::kPassThrough, options_.level());
}

TEST_F(RewriteOptionsTest, MergeLevelsOnePassTwoCore) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kPassThrough);  // overrides default
  two.SetRewriteLevel(RewriteOptions::kCoreFilters);  // overrides one
  MergeOptions(one, two);
  EXPECT_EQ(RewriteOptions::kCoreFilters, options_.level());
}

TEST_F(RewriteOptionsTest, MergeLevelsBothCore) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  two.SetRewriteLevel(RewriteOptions::kCoreFilters);
  MergeOptions(one, two);
  EXPECT_EQ(RewriteOptions::kCoreFilters, options_.level());
}

TEST_F(RewriteOptionsTest, MergeFilterPassThrough) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  MergeOptions(one, two);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kAddHead));
}

TEST_F(RewriteOptionsTest, MergeFilterEnaOne) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.EnableFilter(RewriteOptions::kAddHead);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kAddHead));
}

TEST_F(RewriteOptionsTest, MergeFilterEnaTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  two.EnableFilter(RewriteOptions::kAddHead);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kAddHead));
}

TEST_F(RewriteOptionsTest, MergeFilterEnaOneDisTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.EnableFilter(RewriteOptions::kAddHead);
  two.DisableFilter(RewriteOptions::kAddHead);
  MergeOptions(one, two);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kAddHead));
}

TEST_F(RewriteOptionsTest, MergeFilterDisOneEnaTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.DisableFilter(RewriteOptions::kAddHead);
  two.EnableFilter(RewriteOptions::kAddHead);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kAddHead));
}

TEST_F(RewriteOptionsTest, MergeCoreFilter) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, MergeCoreFilterEnaOne) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  one.EnableFilter(RewriteOptions::kExtendCacheCss);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, MergeCoreFilterEnaTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  two.EnableFilter(RewriteOptions::kExtendCacheCss);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, MergeCoreFilterEnaOneDisTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  one.EnableFilter(RewriteOptions::kExtendCacheImages);
  two.DisableFilter(RewriteOptions::kExtendCacheImages);
  MergeOptions(one, two);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheImages));
}

TEST_F(RewriteOptionsTest, MergeCoreFilterDisOne) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  one.DisableFilter(RewriteOptions::kExtendCacheCss);
  MergeOptions(one, two);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, MergeCoreFilterDisOneEnaTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  one.DisableFilter(RewriteOptions::kExtendCacheScripts);
  two.EnableFilter(RewriteOptions::kExtendCacheScripts);
  MergeOptions(one, two);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheScripts));
}

TEST_F(RewriteOptionsTest, MergeThresholdDefault) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  MergeOptions(one, two);
  EXPECT_EQ(RewriteOptions::kDefaultCssInlineMaxBytes,
            options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, MergeThresholdOne) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.set_css_inline_max_bytes(5);
  MergeOptions(one, two);
  EXPECT_EQ(5, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, MergeThresholdTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  two.set_css_inline_max_bytes(6);
  MergeOptions(one, two);
  EXPECT_EQ(6, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, MergeThresholdOverride) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.set_css_inline_max_bytes(5);
  two.set_css_inline_max_bytes(6);
  MergeOptions(one, two);
  EXPECT_EQ(6, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, MergeCacheInvalidationTimeStampDefault) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  MergeOptions(one, two);
  EXPECT_FALSE(options_.has_cache_invalidation_timestamp_ms());
}

TEST_F(RewriteOptionsTest, MergeCacheInvalidationTimeStampOne) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.UpdateCacheInvalidationTimestampMs(11111111);
  MergeOptions(one, two);
  EXPECT_EQ(11111111, options_.cache_invalidation_timestamp());
}

TEST_F(RewriteOptionsTest, MergeCacheInvalidationTimeStampTwo) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  two.UpdateCacheInvalidationTimestampMs(22222222);
  MergeOptions(one, two);
  EXPECT_EQ(22222222, options_.cache_invalidation_timestamp());
}

TEST_F(RewriteOptionsTest, MergeCacheInvalidationTimeStampOneLarger) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.UpdateCacheInvalidationTimestampMs(33333333);
  two.UpdateCacheInvalidationTimestampMs(22222222);
  MergeOptions(one, two);
  EXPECT_EQ(33333333, options_.cache_invalidation_timestamp());
}

TEST_F(RewriteOptionsTest, MergeCacheInvalidationTimeStampTwoLarger) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.UpdateCacheInvalidationTimestampMs(11111111);
  two.UpdateCacheInvalidationTimestampMs(22222222);
  MergeOptions(one, two);
  EXPECT_EQ(22222222, options_.cache_invalidation_timestamp());
}

// A copy of the options made at configuration time, as a web server makes for
// a location or directory with settings of its own, does not see a flush or a
// purge recorded on the source later.  Taking the source's current PurgeSet
// gives a request's copy both, and leaves its own settings alone.
TEST_F(RewriteOptionsTest, CopyTakesLaterPurgesFromPurgeSet) {
  const char kPurged[] = "http://example.com/purged.css";
  const char kOther[] = "http://example.com/other.css";
  RewriteOptions server(&thread_system_);
  server.UpdateCacheInvalidationTimestampMs(1000);
  std::unique_ptr<RewriteOptions> location(server.Clone());
  location->set_css_inline_max_bytes(7);

  // A whole-cache flush at 2000 and a purge of one URL at 3000.
  server.UpdateCacheInvalidationTimestampMs(2000);
  CopyOnWrite<PurgeSet> purges(server.purge_set());
  purges.MakeWriteable()->Put(kPurged, 3000);
  EXPECT_TRUE(server.UpdateCachePurgeSet(purges));

  std::unique_ptr<RewriteOptions> request(location->Clone());
  EXPECT_EQ(1000, request->cache_invalidation_timestamp());
  EXPECT_TRUE(request->IsUrlCacheValid(kOther, 1500, true));
  EXPECT_TRUE(request->IsUrlCacheValid(kPurged, 2500, true));

  EXPECT_TRUE(request->UpdateCachePurgeSet(server.purge_set()));
  EXPECT_EQ(2000, request->cache_invalidation_timestamp());
  EXPECT_FALSE(request->IsUrlCacheValid(kOther, 1500, true));
  EXPECT_TRUE(request->IsUrlCacheValid(kOther, 2500, true));
  EXPECT_FALSE(request->IsUrlCacheValid(kPurged, 2500, true));
  EXPECT_TRUE(request->IsUrlCacheValid(kPurged, 3500, true));
  EXPECT_EQ(7, request->css_inline_max_bytes());
  EXPECT_EQ(server.PurgeSetString(), request->PurgeSetString());

  // Taking the same PurgeSet again changes nothing.
  EXPECT_FALSE(request->UpdateCachePurgeSet(server.purge_set()));
  // The configuration-time copy itself is not modified.
  EXPECT_EQ(1000, location->cache_invalidation_timestamp());
}

// The URL half of the purge set alone: a global flush never makes a URL
// invalid here, and a URL purge does from its time on (at or after).
TEST_F(RewriteOptionsTest, UrlCacheValidityIgnoringTheGlobalFlush) {
  const char kPurged[] = "http://example.com/page";
  const char kOther[] = "http://example.com/other";
  RewriteOptions options(&thread_system_);
  options.UpdateCacheInvalidationTimestampMs(1000);
  CopyOnWrite<PurgeSet> purges(options.purge_set());
  purges.MakeWriteable()->Put(kPurged, 3000);
  EXPECT_TRUE(options.UpdateCachePurgeSet(purges));

  EXPECT_FALSE(options.IsUrlCacheValid(kOther, 900, false));
  EXPECT_TRUE(options.IsUrlCacheValidIgnoringGlobal(kOther, 900));
  EXPECT_FALSE(options.IsUrlCacheValidIgnoringGlobal(kPurged, 2999));
  EXPECT_FALSE(options.IsUrlCacheValidIgnoringGlobal(kPurged, 3000));
  EXPECT_TRUE(options.IsUrlCacheValidIgnoringGlobal(kPurged, 3001));
}

TEST_F(RewriteOptionsTest, MergeOnlyProcessScopeOptions) {
  RewriteOptions dest(&thread_system_), src(&thread_system_);
  dest.set_image_max_rewrites_at_once(2);
  dest.set_max_url_segment_size(1);
  src.set_image_max_rewrites_at_once(5);
  src.set_max_url_segment_size(4);

  dest.MergeOnlyProcessScopeOptions(src);
  // Pulled in set_image_max_rewrites_at_once, which is process scope,
  // but not the other option.
  EXPECT_EQ(5, dest.image_max_rewrites_at_once());
  EXPECT_EQ(1, dest.max_url_segment_size());
}

TEST_F(RewriteOptionsTest, Allow) {
  options_.Allow("*.css");
  EXPECT_TRUE(options_.IsAllowed("abcd.css"));
  options_.Disallow("a*.css");
  EXPECT_FALSE(options_.IsAllowed("abcd.css"));
  options_.Allow("ab*.css");
  EXPECT_TRUE(options_.IsAllowed("abcd.css"));
  options_.Disallow("abc*.css");
  EXPECT_FALSE(options_.IsAllowed("abcd.css"));
}

TEST_F(RewriteOptionsTest, MergeAllow) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.Allow("*.css");
  EXPECT_TRUE(one.IsAllowed("abcd.css"));
  one.Disallow("a*.css");
  EXPECT_FALSE(one.IsAllowed("abcd.css"));

  two.Allow("ab*.css");
  EXPECT_TRUE(two.IsAllowed("abcd.css"));
  two.Disallow("abc*.css");
  EXPECT_FALSE(two.IsAllowed("abcd.css"));

  MergeOptions(one, two);
  EXPECT_FALSE(options_.IsAllowed("abcd.css"));
  EXPECT_FALSE(options_.IsAllowed("abc.css"));
  EXPECT_TRUE(options_.IsAllowed("ab.css"));
  EXPECT_FALSE(options_.IsAllowed("a.css"));
}

TEST_F(RewriteOptionsTest, DisableAllFilters) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.EnableFilter(RewriteOptions::kAddHead);
  two.EnableFilter(RewriteOptions::kExtendCacheCss);
  two.DisableAllFilters();  // Should disable both.
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));

  MergeOptions(one, two);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kAddHead));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, DisableAllFiltersNotExplicitlyEnabled) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.EnableFilter(RewriteOptions::kAddHead);
  two.EnableFilter(RewriteOptions::kExtendCacheCss);
  two.DisableAllFiltersNotExplicitlyEnabled();  // Should disable AddHead.
  MergeOptions(one, two);

  // Make sure AddHead enabling didn't leak through.
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kAddHead));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, DisableAllFiltersOverrideFilterLevel) {
  // Disable the default enabled filter.
  options_.DisableFilter(RewriteOptions::kHtmlWriterFilter);

  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.EnableFilter(RewriteOptions::kAddHead);
  options_.DisableAllFiltersNotExplicitlyEnabled();

  // Check that *only* AddHead is enabled, even though we have CoreFilters
  // level set.
  EXPECT_TRUE(OnlyEnabled(RewriteOptions::kAddHead));
}

TEST_F(RewriteOptionsTest, ForbidFilter) {
  // Forbid a core filter: this will disable it.
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.ForbidFilter(RewriteOptions::kExtendCacheCss);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options_.Forbidden(
      RewriteOptions::FilterId(RewriteOptions::kExtendCacheCss)));

  // Forbid a filter, then try to merge in an enablement: it won't take.
  // At the same time, merge in a new "forbiddenment": it will take.
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.SetRewriteLevel(RewriteOptions::kCoreFilters);
  one.ForbidFilter(RewriteOptions::kExtendCacheCss);
  two.SetRewriteLevel(RewriteOptions::kCoreFilters);
  two.ForbidFilter(RewriteOptions::kFlattenCssImports);
  one.Merge(two);
  EXPECT_FALSE(one.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_FALSE(one.Enabled(RewriteOptions::kFlattenCssImports));
  EXPECT_TRUE(
      one.Forbidden(RewriteOptions::FilterId(RewriteOptions::kExtendCacheCss)));
  EXPECT_TRUE(one.Forbidden(
      RewriteOptions::FilterId(RewriteOptions::kFlattenCssImports)));
}

// The tests below build options in production order: configuration scopes
// first, merged the way the server merges them, then the request last.

TEST_F(RewriteOptionsTest, ForbidAllDisabledRefusesRequestEnablingLevelOff) {
  // The configuration forbids all disabled filters at the core level; the
  // request asks for a filter that is off only because the level leaves it
  // out, and for one the configuration disabled.
  RewriteOptions site(&thread_system_), request(&thread_system_),
      later(&thread_system_);
  site.SetRewriteLevel(RewriteOptions::kCoreFilters);
  site.DisableFilter(RewriteOptions::kCombineCss);
  site.set_forbid_all_disabled_filters(true);
  NullMessageHandler handler;
  ASSERT_TRUE(request.AdjustFiltersByCommaSeparatedList(
      "+remove_comments,+combine_css", &handler));
  MergeOptions(site, request);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRemoveComments));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kRemoveComments));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRewriteCss));

  // The refusal is recorded: a later merge asking again changes nothing.
  ASSERT_TRUE(
      later.AdjustFiltersByCommaSeparatedList("+remove_comments", &handler));
  options_.Merge(later);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRemoveComments));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kRemoveComments));
}

TEST_F(RewriteOptionsTest, ForbidAllDisabledRefusesRequestRaisingLevel) {
  RewriteOptions site(&thread_system_), request(&thread_system_);
  site.SetRewriteLevel(RewriteOptions::kPassThrough);
  site.EnableFilter(RewriteOptions::kRewriteCss);
  site.set_forbid_all_disabled_filters(true);
  request.SetRewriteLevel(RewriteOptions::kCoreFilters);
  MergeOptions(site, request);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRewriteCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kInlineCss));
}

TEST_F(RewriteOptionsTest, ForbidAllDisabledRefusesRequestDroppingPreserve) {
  RewriteOptions site(&thread_system_), request(&thread_system_);
  site.SetRewriteLevel(RewriteOptions::kCoreFilters);
  site.set_css_preserve_urls(true);
  site.set_forbid_all_disabled_filters(true);
  request.set_css_preserve_urls(false);
  options_.Merge(site);
  ASSERT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  options_.Merge(request);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kExtendCacheCss));
}

TEST_F(RewriteOptionsTest, ForbidAllDisabledNoscriptRequestEnablesNothing) {
  // A noscript request turns off filters that need script and asks for the
  // noscript redirect handler, which was not on: only the first takes.
  RewriteOptions site(&thread_system_), request(&thread_system_);
  site.SetRewriteLevel(RewriteOptions::kCoreFilters);
  site.EnableFilter(RewriteOptions::kDeferJavascript);
  site.set_forbid_all_disabled_filters(true);
  request.DisableFiltersRequiringScriptExecution();
  request.EnableFilter(RewriteOptions::kHandleNoscriptRedirect);
  MergeOptions(site, request);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kHandleNoscriptRedirect));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteOptionsTest, ForbidAllDisabledKeepsSubsetAndSameScopeEnables) {
  // Directory scopes as Apache merges them: the parent enables three filters
  // and disables one; the child forbids all disabled filters, disables the
  // three and enables the fourth again in the same scope; a grandchild tries
  // to enable the three again; then a request turns one filter off and asks
  // for the three.
  NullMessageHandler handler;
  RewriteOptions parent(&thread_system_), child(&thread_system_),
      grandchild(&thread_system_), request(&thread_system_);
  parent.set_forbid_all_disabled_filters(false);
  parent.SetRewriteLevel(RewriteOptions::kCoreFilters);
  parent.DisableFilter(RewriteOptions::kInlineCss);
  ASSERT_TRUE(parent.AdjustFiltersByCommaSeparatedList(
      "+remove_quotes,+remove_comments,+collapse_whitespace", &handler));
  child.set_forbid_all_disabled_filters(true);
  ASSERT_TRUE(child.AdjustFiltersByCommaSeparatedList(
      "-remove_quotes,-remove_comments,-collapse_whitespace", &handler));
  child.EnableFilter(RewriteOptions::kInlineCss);
  grandchild.set_forbid_all_disabled_filters(false);
  grandchild.SetRewriteLevel(RewriteOptions::kCoreFilters);
  ASSERT_TRUE(grandchild.AdjustFiltersByCommaSeparatedList(
      "+remove_quotes,+remove_comments,+collapse_whitespace", &handler));

  RewriteOptions child_dir(&thread_system_), grandchild_dir(&thread_system_);
  child_dir.Merge(parent);
  child_dir.Merge(child);
  EXPECT_TRUE(child_dir.Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(child_dir.Enabled(RewriteOptions::kRemoveComments));
  grandchild_dir.Merge(child_dir);
  grandchild_dir.Merge(grandchild);
  EXPECT_TRUE(grandchild_dir.forbid_all_disabled_filters());
  EXPECT_TRUE(grandchild_dir.Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(grandchild_dir.Enabled(RewriteOptions::kRemoveComments));
  EXPECT_TRUE(grandchild_dir.Forbidden(RewriteOptions::kRemoveComments));

  ASSERT_TRUE(request.AdjustFiltersByCommaSeparatedList(
      "-rewrite_css,+remove_quotes,+remove_comments", &handler));
  options_.Merge(grandchild_dir);
  options_.Merge(request);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRemoveComments));
}

TEST_F(RewriteOptionsTest, DisabledButNotForbiddenFilterCanBeRequested) {
  // Control: without a forbid, a request may still enable a filter that a
  // scope above it merely disabled.
  RewriteOptions site(&thread_system_), request(&thread_system_);
  site.SetRewriteLevel(RewriteOptions::kCoreFilters);
  site.DisableFilter(RewriteOptions::kCombineCss);
  NullMessageHandler handler;
  ASSERT_TRUE(
      request.AdjustFiltersByCommaSeparatedList("+combine_css", &handler));
  MergeOptions(site, request);
  EXPECT_FALSE(options_.forbid_all_disabled_filters());
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options_.Forbidden(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options_.Forbidden(RewriteOptions::kCssCombinerId));
}

TEST_F(RewriteOptionsTest, ForbiddenFilterStaysOffInExperimentArm) {
  // The configuration forbids a filter; an experiment arm with its own level
  // that would include it, and that names it, is assigned to the request.
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kPassThrough);
  options_.ForbidFilter(RewriteOptions::kCombineCss);
  options_.set_running_experiment(true);
  ASSERT_TRUE(options_.AddExperimentSpec(
      "id=41;percent=50;level=AllFilters;enable=combine_css", &handler));
  options_.SetExperimentStateStr("a");
  EXPECT_EQ(41, options_.experiment_id());
  EXPECT_EQ(RewriteOptions::kAllFilters, options_.level());
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kCssCombinerId));
}

TEST_F(RewriteOptionsTest, ForbidAllDisabledHoldsInExperimentArm) {
  // The configuration disables a filter and forbids all disabled filters; an
  // experiment arm whose level includes it is assigned to the request.
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.DisableFilter(RewriteOptions::kInlineCss);
  options_.set_forbid_all_disabled_filters(true);
  options_.set_running_experiment(true);
  ASSERT_TRUE(options_.AddExperimentSpec("id=43;percent=50;level=AllFilters",
                                         &handler));
  options_.SetExperimentStateStr("a");
  EXPECT_EQ(43, options_.experiment_id());
  EXPECT_EQ(RewriteOptions::kAllFilters, options_.level());
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kInlineCss));
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kCssInlineId));
}

TEST_F(RewriteOptionsTest, ForbidCompoundFilterIds) {
  // "ce" is the compound id shared by the cache-extension filters; it does
  // not resolve to a single filter enum.  It counts as forbidden only once
  // every filter that can produce "ce" URLs is forbidden.
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  EXPECT_FALSE(options_.Forbidden(RewriteOptions::kCacheExtenderId));

  // Partial forbid: the other cache-extension filters can still produce
  // "ce" URLs, so the id as a whole is not forbidden.
  options_.ForbidFilter(RewriteOptions::kExtendCacheImages);
  EXPECT_FALSE(options_.Forbidden(RewriteOptions::kCacheExtenderId));

  options_.ForbidFilter(RewriteOptions::kExtendCacheCss);
  options_.ForbidFilter(RewriteOptions::kExtendCachePdfs);
  options_.ForbidFilter(RewriteOptions::kExtendCacheScripts);
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kCacheExtenderId));
}

TEST_F(RewriteOptionsTest, ForbidCompoundImageFilterId) {
  // Same as above for "ic", the compound id shared by the image-optimization
  // filters.
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  EXPECT_FALSE(options_.Forbidden(RewriteOptions::kImageCompressionId));

  for (int i = 0; i < ImageRewriteFilter::kRelatedFiltersSize; ++i) {
    options_.ForbidFilter(ImageRewriteFilter::kRelatedFilters[i]);
  }
  EXPECT_TRUE(options_.Forbidden(RewriteOptions::kImageCompressionId));
}

TEST_F(RewriteOptionsTest, AllDoesNotImplyStripScrips) {
  options_.SetRewriteLevel(RewriteOptions::kAllFilters);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kStripScripts));
}

// rule_packs applies an operator-written file; no rewrite level may turn it
// on, only its name.
TEST_F(RewriteOptionsTest, RulePacksIsOnlyEverOnByName) {
  options_.SetRewriteLevel(RewriteOptions::kAllFilters);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRulePacks));
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRulePacks));
  options_.SetRewriteLevel(RewriteOptions::kOptimizeForBandwidth);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRulePacks));
  options_.SetRewriteLevel(RewriteOptions::kMobilizeFilters);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kRulePacks));

  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kAllFilters);
  ASSERT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("rule_packs", &handler));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRulePacks));
  EXPECT_EQ(RewriteOptions::kRulePacks,
            RewriteOptions::LookupFilter("rule_packs"));
  EXPECT_STREQ("rpk", RewriteOptions::FilterId(RewriteOptions::kRulePacks));
  EXPECT_EQ(RewriteOptions::kRulePacks,
            RewriteOptions::LookupFilterById("rpk"));
  EXPECT_STREQ("Rule Packs",
               RewriteOptions::FilterName(RewriteOptions::kRulePacks));
}

TEST_F(RewriteOptionsTest, DaemonHtmlCacheOption) {
  GoogleString msg;
  NullMessageHandler handler;
  // Off is the default.
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheOff, options_.daemon_html_cache());
  EXPECT_EQ(5 * 1024 * 1024, options_.daemon_html_max_bytes());
  const GoogleString signature_before = [this] {
    RewriteOptions copy(&thread_system_);
    copy.ComputeSignature();
    return copy.signature();
  }();
  // Turning the report on, away from the default, does not re-key cached
  // work.
  {
    RewriteOptions report(&thread_system_);
    EXPECT_EQ(RewriteOptions::kOptionOk,
              report.ParseAndSetOptionFromName1("DaemonHtmlCache",
                                                "report-only", &msg, &handler));
    EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheReportOnly,
              report.daemon_html_cache());
    report.ComputeSignature();
    EXPECT_EQ(signature_before, report.signature());
  }
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("DaemonHtmlCache",
                                                "report-only", &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheReportOnly,
            options_.daemon_html_cache());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "DaemonHtmlCache", "serve-variants", &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeVariants,
            options_.daemon_html_cache());
  // An explicit off turns it off again.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("DaemonHtmlCache", "off", &msg,
                                                &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheOff, options_.daemon_html_cache());
  // Any other value is a configuration error.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1("DaemonHtmlCache", "serve",
                                                &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheOff, options_.daemon_html_cache());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("DaemonHtmlMaxBytes", "1000",
                                                &msg, &handler));
  EXPECT_EQ(1000, options_.daemon_html_max_bytes());
  // Turning serving on and off again does not re-key cached work.
  options_.ComputeSignature();
  EXPECT_EQ(signature_before, options_.signature());
}

// Agent-class counting is on by default, independent of DaemonHtmlCache (an
// explicit DaemonHtmlCache off still counts), and turning it off does not
// re-key cached work.
TEST_F(RewriteOptionsTest, AgentClassCountersOption) {
  GoogleString msg;
  NullMessageHandler handler;
  EXPECT_TRUE(options_.agent_class_counters());
  const GoogleString signature_before = [this] {
    RewriteOptions copy(&thread_system_);
    copy.ComputeSignature();
    return copy.signature();
  }();
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("DaemonHtmlCache", "off", &msg,
                                                &handler));
  EXPECT_TRUE(options_.agent_class_counters());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("AgentClassCounters", "off",
                                                &msg, &handler));
  EXPECT_FALSE(options_.agent_class_counters());
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheOff, options_.daemon_html_cache());
  options_.ComputeSignature();
  EXPECT_EQ(signature_before, options_.signature());
  RewriteOptions on(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            on.ParseAndSetOptionFromName1("AgentClassCounters", "on", &msg,
                                          &handler));
  EXPECT_TRUE(on.agent_class_counters());
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            on.ParseAndSetOptionFromName1("AgentClassCounters", "sometimes",
                                          &msg, &handler));
  EXPECT_EQ(
      RewriteOptions::kServerScope,
      RewriteOptions::LookupOptionByName(RewriteOptions::kAgentClassCounters)
          ->scope());
}

// serve-cached-html is a mode of its own, on every path a port's
// configuration takes, with no warning; it sorts after serve-variants, so
// everything that accepts serve-variants accepts it.
TEST_F(RewriteOptionsTest, DaemonHtmlCacheServeCachedHtmlIsAMode) {
  GoogleString msg;
  MockMessageHandler handler(new NullMutex);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "DaemonHtmlCache", "serve-cached-html", &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeCachedHtml,
            options_.daemon_html_cache());
  EXPECT_EQ(0, handler.TotalMessages());
  EXPECT_GT(RewriteOptions::kDaemonHtmlCacheServeCachedHtml,
            RewriteOptions::kDaemonHtmlCacheServeVariants);

  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("DaemonHtmlCache",
                                                "report-only", &msg, &handler));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromNameWithScope(
                "DaemonHtmlCache", "Serve-Cached-HTML",
                RewriteOptions::kProcessScopeStrict, &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeCachedHtml,
            options_.daemon_html_cache());
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "DaemonHtmlCache", "serve-variants", &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeVariants,
            options_.daemon_html_cache());

  // With no handler the caller gets no message either.
  msg.clear();
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "DaemonHtmlCache", "serve-cached-html", &msg, nullptr));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeCachedHtml,
            options_.daemon_html_cache());
  EXPECT_EQ("", msg);

  // Below the option's scope, the scope error stands.
  EXPECT_NE(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromNameWithScope(
                "DaemonHtmlCache", "serve-cached-html",
                RewriteOptions::kDirectoryScope, &msg, &handler));
  // An unknown mode is still a configuration error.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(
                "DaemonHtmlCache", "serve-everything", &msg, &handler));
  EXPECT_EQ(0, handler.MessagesOfType(kWarning));

  // The handler-less setter, and the value's own spelling.
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("DaemonHtmlCache",
                                                "report-only", &msg, &handler));
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.SetOptionFromName("DaemonHtmlCache", "serve-cached-html", &msg));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeCachedHtml,
            options_.daemon_html_cache());
  EXPECT_NE(GoogleString::npos,
            options_.OptionsToString().find("serve-cached-html"));
  RewriteOptions::DaemonHtmlCacheMode mode;
  ASSERT_TRUE(RewriteOptions::ParseFromString("serve-cached-html", &mode));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeCachedHtml, mode);
}

// The settings of serve-cached-html and the credentialed policy parse and are
// kept, with no warning; an invalid value is a configuration error.  The
// values are exactly the ones the earlier release accepts inert, so a
// configuration that loads here also loads there.
TEST_F(RewriteOptionsTest, DaemonHtmlCacheServeSettingsParse) {
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeScopeAgents,
            options_.daemon_html_cache_serve_scope());
  EXPECT_EQ(3600, options_.daemon_html_cache_max_age_s());
  // Shipped off.
  EXPECT_EQ(0, options_.daemon_html_cache_agent_default_max_age_s());
  // Auto: resolved per scope and entry by the engine.
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheGraceAuto,
            options_.daemon_html_cache_grace_s());
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheCredentialedAnonymousOnly,
            options_.daemon_html_cache_credentialed());
  EXPECT_TRUE(options_.daemon_html_cache_ignore_cookies());
  EXPECT_EQ("", options_.daemon_html_cache_ignore_cookie());
  const GoogleString signature_before = [this] {
    RewriteOptions copy(&thread_system_);
    copy.ComputeSignature();
    return copy.signature();
  }();

  MockMessageHandler handler(new NullMutex);
  auto set = [&](const char* name, const char* value) {
    GoogleString msg;
    RewriteOptions::OptionSettingResult result =
        options_.ParseAndSetOptionFromName1(name, value, &msg, &handler);
    if (result == RewriteOptions::kOptionOk) {
      EXPECT_EQ(0, handler.MessagesOfType(kWarning)) << name;
      GoogleString alone;
      RewriteOptions copy(&thread_system_);
      EXPECT_EQ(RewriteOptions::kOptionOk,
                copy.ParseAndSetOptionFromName1(name, value, &alone, nullptr));
      EXPECT_EQ("", alone) << name;
    }
    return result;
  };
  const RewriteOptions::OptionSettingResult kOk = RewriteOptions::kOptionOk;
  const RewriteOptions::OptionSettingResult kInvalid =
      RewriteOptions::kOptionValueInvalid;

  EXPECT_EQ(kOk, set("DaemonHtmlCacheServeScope", "all"));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeScopeAll,
            options_.daemon_html_cache_serve_scope());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheServeScope", "Agents"));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeScopeAgents,
            options_.daemon_html_cache_serve_scope());
  EXPECT_EQ(kInvalid, set("DaemonHtmlCacheServeScope", "browsers"));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeScopeAgents,
            options_.daemon_html_cache_serve_scope());

  EXPECT_EQ(kOk, set("DaemonHtmlCacheMaxAge", "0"));
  EXPECT_EQ(0, options_.daemon_html_cache_max_age_s());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheMaxAge", "86400"));
  EXPECT_EQ(86400, options_.daemon_html_cache_max_age_s());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheMaxAge", "300"));
  EXPECT_EQ(300, options_.daemon_html_cache_max_age_s());
  for (const char* bad : {"86401", "-1", "60s", "", "1e3"}) {
    EXPECT_EQ(kInvalid, set("DaemonHtmlCacheMaxAge", bad)) << bad;
  }
  EXPECT_EQ(300, options_.daemon_html_cache_max_age_s());

  EXPECT_EQ(kOk, set("DaemonHtmlCacheAgentDefaultMaxAge", "86400"));
  EXPECT_EQ(86400, options_.daemon_html_cache_agent_default_max_age_s());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheAgentDefaultMaxAge", "0"));
  EXPECT_EQ(0, options_.daemon_html_cache_agent_default_max_age_s());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheAgentDefaultMaxAge", "300"));
  EXPECT_EQ(300, options_.daemon_html_cache_agent_default_max_age_s());
  for (const char* bad : {"86401", "-1", "300s", "", "1e3"}) {
    EXPECT_EQ(kInvalid, set("DaemonHtmlCacheAgentDefaultMaxAge", bad)) << bad;
  }
  EXPECT_EQ(300, options_.daemon_html_cache_agent_default_max_age_s());

  // DaemonHtmlCacheGrace: seconds; auto (-1) is the default only.
  EXPECT_EQ(kOk, set("DaemonHtmlCacheGrace", "0"));
  EXPECT_EQ(0, options_.daemon_html_cache_grace_s());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheGrace", "86400"));
  EXPECT_EQ(86400, options_.daemon_html_cache_grace_s());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheGrace", "600"));
  for (const char* bad : {"86401", "-1", "auto", "60s", "", "1e3"}) {
    EXPECT_EQ(kInvalid, set("DaemonHtmlCacheGrace", bad)) << bad;
  }
  EXPECT_EQ(600, options_.daemon_html_cache_grace_s());

  EXPECT_EQ(kOk, set("DaemonHtmlCacheCredentialed", "explicit-public"));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheCredentialedExplicitPublic,
            options_.daemon_html_cache_credentialed());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheCredentialed", "anonymous-only"));
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheCredentialedAnonymousOnly,
            options_.daemon_html_cache_credentialed());
  EXPECT_EQ(kInvalid, set("DaemonHtmlCacheCredentialed", "rfc9111"));

  EXPECT_EQ(kOk, set("DaemonHtmlCacheIgnoreCookies", "off"));
  EXPECT_FALSE(options_.daemon_html_cache_ignore_cookies());
  EXPECT_EQ(kOk, set("DaemonHtmlCacheIgnoreCookies", "on"));
  EXPECT_TRUE(options_.daemon_html_cache_ignore_cookies());
  EXPECT_EQ(kInvalid, set("DaemonHtmlCacheIgnoreCookies", "maybe"));

  // Repeatable: each line adds a name or a prefix.
  EXPECT_EQ(kOk, set("DaemonHtmlCacheIgnoreCookie", "_my_ab"));
  EXPECT_EQ(kOk, set("DaemonHtmlCacheIgnoreCookie", "hubspotutk"));
  EXPECT_EQ(kOk, set("DaemonHtmlCacheIgnoreCookie", "__hs*"));
  EXPECT_EQ("_my_ab hubspotutk __hs*",
            options_.daemon_html_cache_ignore_cookie());
  // A name given twice is kept once.
  EXPECT_EQ(kOk, set("DaemonHtmlCacheIgnoreCookie", "hubspotutk"));
  EXPECT_EQ("_my_ab hubspotutk __hs*",
            options_.daemon_html_cache_ignore_cookie());
  for (const char* bad :
       {"", "a b", "a,b", "a;b", "a=b", "_h*j", "**", "a\tb"}) {
    EXPECT_EQ(kInvalid, set("DaemonHtmlCacheIgnoreCookie", bad)) << bad;
  }
  EXPECT_EQ("_my_ab hubspotutk __hs*",
            options_.daemon_html_cache_ignore_cookie());

  // Server scope, like DaemonHtmlCache: refused per directory.
  GoogleString msg;
  EXPECT_NE(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromNameWithScope(
                "DaemonHtmlCacheMaxAge", "10", RewriteOptions::kDirectoryScope,
                &msg, &handler));
  EXPECT_EQ(300, options_.daemon_html_cache_max_age_s());
  EXPECT_NE(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromNameWithScope(
                "DaemonHtmlCacheAgentDefaultMaxAge", "10",
                RewriteOptions::kDirectoryScope, &msg, &handler));
  EXPECT_EQ(300, options_.daemon_html_cache_agent_default_max_age_s());
  EXPECT_NE(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromNameWithScope(
                "DaemonHtmlCacheGrace", "10", RewriteOptions::kDirectoryScope,
                &msg, &handler));
  EXPECT_EQ(600, options_.daemon_html_cache_grace_s());

  // They change what is served from the HTML cache, never what the rewriter
  // produces: nothing they change re-keys cached work.
  options_.ComputeSignature();
  EXPECT_EQ(signature_before, options_.signature());
}

// A scope's first DaemonHtmlCacheIgnoreCookie line replaces the list it
// merges over; the list and the other settings merge like any option.
TEST_F(RewriteOptionsTest, DaemonHtmlCacheLaterReleaseSettingsMerge) {
  NullMessageHandler handler;
  GoogleString msg;
  RewriteOptions global(&thread_system_);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            global.ParseAndSetOptionFromName1("DaemonHtmlCacheIgnoreCookie",
                                              "global_a", &msg, &handler));
  ASSERT_EQ(RewriteOptions::kOptionOk,
            global.ParseAndSetOptionFromName1("DaemonHtmlCacheMaxAge", "120",
                                              &msg, &handler));
  ASSERT_EQ(RewriteOptions::kOptionOk,
            global.ParseAndSetOptionFromName1(
                "DaemonHtmlCacheAgentDefaultMaxAge", "300", &msg, &handler));
  RewriteOptions vhost(&thread_system_);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            vhost.ParseAndSetOptionFromName1("DaemonHtmlCacheIgnoreCookie",
                                             "vhost_b", &msg, &handler));
  ASSERT_EQ(RewriteOptions::kOptionOk,
            vhost.ParseAndSetOptionFromName1("DaemonHtmlCacheServeScope", "all",
                                             &msg, &handler));
  ASSERT_EQ(RewriteOptions::kOptionOk,
            vhost.ParseAndSetOptionFromName1("DaemonHtmlCacheGrace", "0", &msg,
                                             &handler));
  RewriteOptions merged(&thread_system_);
  merged.Merge(global);
  merged.Merge(vhost);
  EXPECT_EQ("vhost_b", merged.daemon_html_cache_ignore_cookie());
  EXPECT_EQ(120, merged.daemon_html_cache_max_age_s());
  EXPECT_EQ(300, merged.daemon_html_cache_agent_default_max_age_s());
  EXPECT_EQ(0, merged.daemon_html_cache_grace_s());
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheServeScopeAll,
            merged.daemon_html_cache_serve_scope());
}

// DaemonHtmlCachePolicy: each two-argument line adds a rule to one line of
// storage, in the canonical form; every refused form sets the refusal
// field; a scope that sets any rule replaces the inherited list; neither
// option is part of the signature, and neither is safe to print.
TEST_F(RewriteOptionsTest, DaemonHtmlCachePolicyLines) {
  NullMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ("", options_.daemon_html_cache_policy());
  EXPECT_FALSE(options_.daemon_html_cache_policy_was_set());
  options_.ComputeSignature();
  const GoogleString signature_before = options_.signature();
  options_.ClearSignatureForTesting();
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                "DaemonHtmlCachePolicy", "/Cart*", "OFF", &msg, &handler))
      << msg;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                "daemonhtmlcachepolicy", "/account/*", "off", &msg, &handler))
      << msg;
  ASSERT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName2("DaemonHtmlCachePolicy", "/Blog/*",
                                          "Scope=All,GRACE=60", &msg, &handler))
      << msg;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                "DaemonHtmlCachePolicy", "/docs/*",
                "grace=86400,Default-Max-Age=600", &msg, &handler))
      << msg;
  EXPECT_EQ(
      "/cart* off /account/* off /blog/* grace=60,scope=all /docs/* "
      "default-max-age=600,grace=86400",
      options_.daemon_html_cache_policy());
  EXPECT_EQ("", options_.daemon_html_cache_policy_refused());
  options_.ComputeSignature();
  EXPECT_EQ(signature_before, options_.signature());

  for (const char* name : {RewriteOptions::kDaemonHtmlCachePolicy,
                           RewriteOptions::kDaemonHtmlCachePolicyRefused}) {
    const RewriteOptions::PropertyBase* property =
        RewriteOptions::LookupOptionByName(name);
    ASSERT_TRUE(property != nullptr) << name;
    EXPECT_EQ(RewriteOptions::kServerScope, property->scope()) << name;
    EXPECT_FALSE(property->safe_to_print()) << name;
    // No help text: no server registers either as a one-argument directive.
    EXPECT_TRUE(property->help_text() == nullptr) << name;
  }
}

TEST_F(RewriteOptionsTest, DaemonHtmlCachePolicyRefusals) {
  NullMessageHandler handler;
  struct Refusal {
    int args;  // 1, 2 or 3
    const char* a1;
    const char* a2;
    const char* a3;
    const char* message;
  };
  const Refusal kRefusals[] = {
      {2, "cart*", "off", nullptr, "must start with / or be *"},
      {2, "/cart*", "of", nullptr, "unknown key of"},
      {2, "/cart*", "default-max-age=86401", nullptr, "from 0 to 86400"},
      {2, "/cart*", "grace=86401", nullptr, "from 0 to 86400"},
      {2, "/cart*", "scope=some", nullptr, "scope takes agents or all"},
      {2, "/cart*", "override-origin", nullptr,
       "not available in this release"},
      {2, "/cart*", "max-age=60", nullptr, "use default-max-age=N"},
      {1, "/cart*", nullptr, nullptr, "takes a path pattern and a key list"},
      {3, "/cart*", "off,", "grace=1",
       "DaemonHtmlCachePolicy: separate keys with commas and no spaces, for "
       "example default-max-age=600,grace=86400"},
  };
  for (const Refusal& r : kRefusals) {
    RewriteOptions options(&thread_system_);
    GoogleString msg;
    RewriteOptions::OptionSettingResult result =
        r.args == 1 ? options.ParseAndSetOptionFromName1(
                          "DaemonHtmlCachePolicy", r.a1, &msg, &handler)
        : r.args == 2
            ? options.ParseAndSetOptionFromName2("DaemonHtmlCachePolicy", r.a1,
                                                 r.a2, &msg, &handler)
            : options.ParseAndSetOptionFromName3("DaemonHtmlCachePolicy", r.a1,
                                                 r.a2, r.a3, &msg, &handler);
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid, result) << r.message;
    EXPECT_NE(GoogleString::npos, msg.find(r.message)) << msg;
    EXPECT_NE(GoogleString::npos,
              options.daemon_html_cache_policy_refused().find(r.a1))
        << r.message;
    EXPECT_EQ("", options.daemon_html_cache_policy());
  }

  // The 65th rule of a scope is refused; the first refusal is kept.
  RewriteOptions options(&thread_system_);
  GoogleString msg;
  for (int i = 0; i < 64; ++i) {
    ASSERT_EQ(RewriteOptions::kOptionOk,
              options.ParseAndSetOptionFromName2(
                  "DaemonHtmlCachePolicy", StrCat("/p", IntegerToString(i)),
                  "off", &msg, &handler));
  }
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options.ParseAndSetOptionFromName2("DaemonHtmlCachePolicy", "/p64",
                                               "off", &msg, &handler));
  EXPECT_NE(GoogleString::npos, msg.find("at most 64 rules")) << msg;
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options.ParseAndSetOptionFromName2("DaemonHtmlCachePolicy", "/q",
                                               "of", &msg, &handler));
  EXPECT_EQ("/p64 off: at most 64 rules per server or virtual host",
            options.daemon_html_cache_policy_refused());
}

TEST_F(RewriteOptionsTest, DaemonHtmlCachePolicyReplaceMerge) {
  NullMessageHandler handler;
  GoogleString msg;
  RewriteOptions global(&thread_system_);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            global.ParseAndSetOptionFromName2("DaemonHtmlCachePolicy", "/cart*",
                                              "off", &msg, &handler));
  RewriteOptions untouched(&thread_system_);
  RewriteOptions vhost(&thread_system_);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            vhost.ParseAndSetOptionFromName2("DaemonHtmlCachePolicy", "/blog/*",
                                             "off", &msg, &handler));
  RewriteOptions inherited(&thread_system_);
  inherited.Merge(global);
  inherited.Merge(untouched);
  EXPECT_EQ("/cart* off", inherited.daemon_html_cache_policy());
  RewriteOptions replaced(&thread_system_);
  replaced.Merge(global);
  replaced.Merge(vhost);
  EXPECT_EQ("/blog/* off", replaced.daemon_html_cache_policy());
  // A refusal in an outer scope reaches every scope below it.
  RewriteOptions refused_global(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            refused_global.ParseAndSetOptionFromName2(
                "DaemonHtmlCachePolicy", "/cart*", "of", &msg, &handler));
  RewriteOptions site(&thread_system_);
  site.Merge(refused_global);
  site.Merge(vhost);
  EXPECT_EQ("/cart* of: unknown key of",
            site.daemon_html_cache_policy_refused());
}

TEST_F(RewriteOptionsTest, RulePackOptionsDefaultParseAndRoundTrip) {
  EXPECT_TRUE(options_.rule_pack_files().empty());
  EXPECT_EQ(RewriteOptions::kRulePackModeReport, options_.rule_pack_mode());

  NullMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(
          "RulePackFile", "/etc/pagespeed/packs/site.json", &msg, &handler));
  EXPECT_EQ(std::vector<GoogleString>{"/etc/pagespeed/packs/site.json"},
            options_.rule_pack_files());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("RulePackMode", "Enforce", &msg,
                                                &handler));
  EXPECT_EQ(RewriteOptions::kRulePackModeEnforce, options_.rule_pack_mode());
  // A misspelled mode is a configuration error, never a silent default.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1("RulePackMode", "enforc", &msg,
                                                &handler));
  EXPECT_EQ(RewriteOptions::kRulePackModeEnforce, options_.rule_pack_mode());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("RulePackMode", "report", &msg,
                                                &handler));
  EXPECT_EQ(RewriteOptions::kRulePackModeReport, options_.rule_pack_mode());

  RewriteOptions::RulePackMode mode;
  EXPECT_FALSE(RewriteOptions::ParseFromString("", &mode));
  EXPECT_TRUE(RewriteOptions::ParseFromString("ENFORCE", &mode));
  EXPECT_EQ(RewriteOptions::kRulePackModeEnforce, mode);
  EXPECT_TRUE(RewriteOptions::ParseFromString("report", &mode));
  EXPECT_EQ(RewriteOptions::kRulePackModeReport, mode);
  // The value prints by name (debug output, the admin pages).
  GoogleString value;
  const char* id = nullptr;
  bool was_set = false;
  ASSERT_TRUE(options_.OptionValue(RewriteOptions::kRulePackMode, &id, &was_set,
                                   &value));
  EXPECT_STREQ("rpkm", id);
  EXPECT_EQ("report", value);

  // Both are server scoped and survive a merge and a clone.
  for (const char* name :
       {RewriteOptions::kRulePackFile, RewriteOptions::kRulePackMode,
        RewriteOptions::kRulePackRequireSigned}) {
    const RewriteOptions::PropertyBase* property =
        RewriteOptions::LookupOptionByName(name);
    ASSERT_TRUE(property != nullptr) << name;
    EXPECT_EQ(RewriteOptions::kServerScope, property->scope()) << name;
    EXPECT_TRUE(property->help_text() != nullptr) << name;
  }
  options_.set_rule_pack_mode(RewriteOptions::kRulePackModeEnforce);
  RewriteOptions merged(&thread_system_);
  merged.Merge(options_);
  EXPECT_EQ(std::vector<GoogleString>{"/etc/pagespeed/packs/site.json"},
            merged.rule_pack_files());
  EXPECT_EQ(RewriteOptions::kRulePackModeEnforce, merged.rule_pack_mode());
  std::unique_ptr<RewriteOptions> clone(options_.Clone());
  EXPECT_EQ(std::vector<GoogleString>{"/etc/pagespeed/packs/site.json"},
            clone->rule_pack_files());
  EXPECT_EQ(RewriteOptions::kRulePackModeEnforce, clone->rule_pack_mode());
}

// RulePackFile is a list: lines in one scope append in order, the first line
// of a scope replaces an inherited list, the same path twice collapses, and a
// ninth distinct file is a configuration error.
TEST_F(RewriteOptionsTest, RulePackFileIsAList) {
  NullMessageHandler handler;
  GoogleString msg;
  EXPECT_TRUE(options_.rule_pack_files().empty());

  // One line: a list of one.
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("RulePackFile", "/p/a.json",
                                                &msg, &handler));
  ASSERT_EQ(1u, options_.rule_pack_files().size());
  EXPECT_EQ("/p/a.json", options_.rule_pack_files()[0]);

  // A second line in the same scope appends.
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("RulePackFile", "/p/b.json",
                                                &msg, &handler));
  ASSERT_EQ(2u, options_.rule_pack_files().size());
  EXPECT_EQ("/p/a.json", options_.rule_pack_files()[0]);
  EXPECT_EQ("/p/b.json", options_.rule_pack_files()[1]);

  // The same path spelled differently collapses to the first entry.
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "RulePackFile", "/p//x/../a.json", &msg, &handler));
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("RulePackFile", "/p/./b.json",
                                                &msg, &handler));
  EXPECT_EQ(2u, options_.rule_pack_files().size());

  // A scope that sets the option replaces the inherited list.
  RewriteOptions vhost(&thread_system_);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            vhost.ParseAndSetOptionFromName1("RulePackFile", "/p/c.json", &msg,
                                             &handler));
  RewriteOptions merged(&thread_system_);
  merged.Merge(options_);
  merged.Merge(vhost);
  ASSERT_EQ(1u, merged.rule_pack_files().size());
  EXPECT_EQ("/p/c.json", merged.rule_pack_files()[0]);
  // A scope that does not set it inherits the list in order.
  RewriteOptions untouched(&thread_system_);
  RewriteOptions inherited(&thread_system_);
  inherited.Merge(options_);
  inherited.Merge(untouched);
  ASSERT_EQ(2u, inherited.rule_pack_files().size());
  EXPECT_EQ("/p/b.json", inherited.rule_pack_files()[1]);
  std::unique_ptr<RewriteOptions> clone(options_.Clone());
  EXPECT_EQ(options_.rule_pack_files(), clone->rule_pack_files());

  // The ninth distinct file is refused with a clear message.
  RewriteOptions many(&thread_system_);
  for (int i = 1; i <= 8; ++i) {
    ASSERT_EQ(RewriteOptions::kOptionOk,
              many.ParseAndSetOptionFromName1(
                  "RulePackFile", StrCat("/p/", IntegerToString(i), ".json"),
                  &msg, &handler))
        << i;
  }
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            many.ParseAndSetOptionFromName1("RulePackFile", "/p/9.json", &msg,
                                            &handler));
  EXPECT_NE(GoogleString::npos, msg.find("at most 8 rule pack files"));
  EXPECT_EQ(8u, many.rule_pack_files().size());
  // A repeat of an existing path is not a ninth file.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            many.ParseAndSetOptionFromName1("RulePackFile", "/p/1.json", &msg,
                                            &handler));
}

TEST_F(RewriteOptionsTest, RulePackFileListIsNotSettableFromAQuery) {
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options_.SetOptionFromQuery("RulePackFile", "/p/a.json"));
  EXPECT_TRUE(options_.rule_pack_files().empty());
}

// Neither option changes what is cached: both stay out of the signature.
TEST_F(RewriteOptionsTest, RulePackOptionsAreNotInTheSignature) {
  std::unique_ptr<RewriteOptions> with(options_.Clone());
  with->set_rule_pack_file("/etc/pagespeed/packs/site.json");
  with->set_rule_pack_mode(RewriteOptions::kRulePackModeEnforce);
  options_.ComputeSignature();
  with->ComputeSignature();
  EXPECT_EQ(options_.signature(), with->signature());
}

TEST_F(RewriteOptionsTest, RulePackTrustListGainsBuiltInKey) {
  NullMessageHandler handler;
  GoogleString msg;
  // The option itself lists only what the configuration names.
  EXPECT_TRUE(options_.rule_pack_trust_keys().empty());
  EXPECT_EQ(
      1u, pagespeed::packs::WithBuiltInTrustKey(options_.rule_pack_trust_keys())
              .size());
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName2(
          RewriteOptions::kRulePackTrustKey, "a-publisher",
          "fuRqJ3FnXonzbp8KuLy7yWR8oZU8Yue62CUrstW39Z4=", &msg, &handler));
  ASSERT_EQ(1u, options_.rule_pack_trust_keys().size());
  const std::vector<pagespeed::packs::TrustKey> effective =
      pagespeed::packs::WithBuiltInTrustKey(options_.rule_pack_trust_keys());
  ASSERT_EQ(2u, effective.size());
  EXPECT_EQ("a-publisher", effective[0].key_id);
  EXPECT_EQ("we-amp", effective[1].key_id);
}

TEST_F(RewriteOptionsTest, RulePackSigningOptionsParseAndMerge) {
  const char kKeyA[] = "fuRqJ3FnXonzbp8KuLy7yWR8oZU8Yue62CUrstW39Z4=";
  const char kKeyB[] = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=";
  NullMessageHandler null_handler;
  MessageHandler* handler = &null_handler;
  GoogleString msg;
  EXPECT_FALSE(options_.rule_pack_require_signed());
  EXPECT_TRUE(options_.rule_pack_trust_keys().empty());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kRulePackRequireSigned, "on", &msg, handler));
  EXPECT_TRUE(options_.rule_pack_require_signed());

  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName2(RewriteOptions::kRulePackTrustKey,
                                          "b-publisher", kKeyB, &msg, handler));
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName2(RewriteOptions::kRulePackTrustKey,
                                          "a-publisher", kKeyA, &msg, handler));
  // The same pair again is accepted.
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName2(RewriteOptions::kRulePackTrustKey,
                                          "a-publisher", kKeyA, &msg, handler));
  ASSERT_EQ(2u, options_.rule_pack_trust_keys().size());
  EXPECT_EQ("a-publisher", options_.rule_pack_trust_keys()[0].key_id);
  EXPECT_EQ(32u, options_.rule_pack_trust_keys()[0].public_key.size());

  auto expect_invalid = [&](const char* id, const char* key,
                            const char* message) {
    GoogleString m;
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
              options_.ParseAndSetOptionFromName2(
                  RewriteOptions::kRulePackTrustKey, id, key, &m, handler))
        << id;
    EXPECT_EQ(message, m);
  };
  expect_invalid("Bad_Id", kKeyA,
                 "RulePackTrustKey: the key id must match [a-z0-9-]{1,64}");
  expect_invalid("c-publisher", "short",
                 "RulePackTrustKey: the public key must be the base64 of 32 "
                 "bytes (44 characters)");
  expect_invalid("a-publisher", kKeyB,
                 "RulePackTrustKey: key id \"a-publisher\" is already set to "
                 "another key");
  for (int i = 2; i < 16; ++i) {
    EXPECT_EQ(RewriteOptions::kOptionOk,
              options_.ParseAndSetOptionFromName2(
                  RewriteOptions::kRulePackTrustKey, StrCat("k", i), kKeyA,
                  &msg, handler));
  }
  expect_invalid("k99", kKeyA, "RulePackTrustKey: at most 16 keys");

  // A virtual host's key overrides a global one of the same id; the list
  // stays sorted; the limit does not apply to the merged list.
  RewriteOptions vhost(&thread_system_);
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      vhost.ParseAndSetOptionFromName2(RewriteOptions::kRulePackTrustKey,
                                       "a-publisher", kKeyB, &msg, handler));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            vhost.ParseAndSetOptionFromName2(RewriteOptions::kRulePackTrustKey,
                                             "0-first", kKeyA, &msg, handler));
  RewriteOptions merged(&thread_system_);
  merged.Merge(options_);
  merged.Merge(vhost);
  ASSERT_EQ(17u, merged.rule_pack_trust_keys().size());
  EXPECT_EQ("0-first", merged.rule_pack_trust_keys()[0].key_id);
  EXPECT_EQ("a-publisher", merged.rule_pack_trust_keys()[1].key_id);
  EXPECT_NE(options_.rule_pack_trust_keys()[0].public_key,
            merged.rule_pack_trust_keys()[1].public_key);
  EXPECT_TRUE(merged.rule_pack_require_signed());

  // Neither is part of the signature.
  RewriteOptions plain(&thread_system_);
  plain.ComputeSignature();
  options_.ComputeSignature();
  EXPECT_EQ(plain.signature(), options_.signature());
}

TEST_F(RewriteOptionsTest, ExplicitlyEnabledDangerousFilters) {
  options_.SetRewriteLevel(RewriteOptions::kAllFilters);
  options_.EnableFilter(RewriteOptions::kStripScripts);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDivStructureDeprecated));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kStripScripts));
  options_.EnableFilter(RewriteOptions::kDivStructureDeprecated);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDivStructureDeprecated));
}

TEST_F(RewriteOptionsTest, CoreAndNotDangerous) {
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kAddInstrumentation));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineCss));
}

TEST_F(RewriteOptionsTest, CoreByNameNotLevel) {
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kPassThrough);
  ASSERT_TRUE(options_.EnableFiltersByCommaSeparatedList("core", &handler));

  // Test the same ones as tested in InstrumentationDisabled.
  ASSERT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  ASSERT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheImages));

  // Test these for PlusAndMinus validation.
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDivStructureDeprecated));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineCss));
}

TEST_F(RewriteOptionsTest, PlusAndMinus) {
  static const char kList[] =
      "core,+div_structure, -inline_css,+extend_cache_css";
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kPassThrough);
  ASSERT_TRUE(options_.AdjustFiltersByCommaSeparatedList(kList, &handler));

  // Test the same ones as tested in InstrumentationDisabled.
  ASSERT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  ASSERT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheImages));

  // These should be opposite from normal.
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDivStructureDeprecated));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
}

TEST_F(RewriteOptionsTest, SetDefaultRewriteLevel) {
  NullMessageHandler handler;
  RewriteOptions new_options(&thread_system_);
  new_options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);

  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  options_.Merge(new_options);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
}

void RewriteOptionsTest::TestSetOptionFromName(bool test_log_variant) {
  NullMessageHandler handler;

  // TODO(sriharis): Add tests for all Options here per LookupOptionByNameTest.

  TestNameSet(RewriteOptions::kOptionOk, test_log_variant, "FetcherTimeOutMs",
              "1024", &handler);
  // Default for this is 5 * Timer::kSecondMs.
  EXPECT_EQ(1024, options_.blocking_fetch_timeout_ms());

  TestNameSet(RewriteOptions::kOptionOk, test_log_variant, "CssInlineMaxBytes",
              "1024", &handler);
  // Default for this is 2048.
  EXPECT_EQ(1024L, options_.css_inline_max_bytes());

  TestNameSet(RewriteOptions::kOptionOk, test_log_variant,
              "JpegRecompressionQuality", "1", &handler);
  // Default is -1.
  EXPECT_EQ(1, options_.ImageJpegQuality());

  TestNameSet(RewriteOptions::kOptionOk, test_log_variant, "CombineAcrossPaths",
              "false", &handler);
  // Default is true
  EXPECT_FALSE(options_.combine_across_paths());

  TestNameSet(RewriteOptions::kOptionOk, test_log_variant, "BeaconUrl",
              "http://www.example.com/beacon", &handler);
  EXPECT_EQ("http://www.example.com/beacon", options_.beacon_url().http);
  EXPECT_EQ("https://www.example.com/beacon", options_.beacon_url().https);
  TestNameSet(RewriteOptions::kOptionOk, test_log_variant, "BeaconUrl",
              "http://www.example.com/beacon2 https://www.example.com/beacon3",
              &handler);
  EXPECT_EQ("http://www.example.com/beacon2", options_.beacon_url().http);
  EXPECT_EQ("https://www.example.com/beacon3", options_.beacon_url().https);
  TestNameSet(RewriteOptions::kOptionOk, test_log_variant, "BeaconUrl",
              "/pagespeed_beacon?", &handler);
  EXPECT_EQ("/pagespeed_beacon?", options_.beacon_url().http);
  EXPECT_EQ("/pagespeed_beacon?", options_.beacon_url().https);

  RewriteOptions::RewriteLevel old_level = options_.level();
  TestNameSet(RewriteOptions::kOptionValueInvalid, test_log_variant,
              "RewriteLevel", "does_not_work", &handler);
  EXPECT_EQ(old_level, options_.level());

  TestNameSet(RewriteOptions::kOptionNameUnknown, test_log_variant,
              "InvalidName", "example", &handler);

  TestNameSet(RewriteOptions::kOptionValueInvalid, test_log_variant,
              "JsInlineMaxBytes", "NOT_INT", &handler);
  EXPECT_EQ(RewriteOptions::kDefaultJsInlineMaxBytes,
            options_.js_inline_max_bytes());  // unchanged from default.

  // Bounded numeric options reject out-of-range values at parse time, while
  // accepting in-range values and documented sentinels.
  TestNameSet(RewriteOptions::kOptionValueInvalid, test_log_variant,
              "RewriteRandomDropPercentage", "101", &handler);
  EXPECT_EQ(0, options_.rewrite_random_drop_percentage());  // unchanged.
  TestNameSet(RewriteOptions::kOptionOk, test_log_variant,
              "RewriteRandomDropPercentage", "50", &handler);
  EXPECT_EQ(50, options_.rewrite_random_drop_percentage());
  TestNameSet(RewriteOptions::kOptionValueInvalid, test_log_variant,
              "JpegRecompressionQuality", "101", &handler);
  TestNameSet(RewriteOptions::kOptionOk, test_log_variant,
              "JpegRecompressionQuality", "-1", &handler);  // sentinel.
}

TEST_F(RewriteOptionsTest, SetOptionFromName) { TestSetOptionFromName(false); }

TEST_F(RewriteOptionsTest, SetOptionFromNameAndLog) {
  TestSetOptionFromName(true);
}

// All the base option names are explicitly enumerated here. Modifications are
// handled by the explicit tests. Additions/deletions are handled by checking
// the count explicitly (and assuming we add/delete an option value when we
// add/delete an option name).
TEST_F(RewriteOptionsTest, LookupOptionByNameTest) {
  const char* const option_names[] = {
      RewriteOptions::kAcceptInvalidSignatures,
      RewriteOptions::kAccessControlAllowOrigins,
      RewriteOptions::kAddOptionsToUrls,
      RewriteOptions::kAgentOptimize,
      RewriteOptions::kAllowAllRequestOptions,
      RewriteOptions::kAllowLoggingUrlsInLogRecord,
      RewriteOptions::kAllowOptionsToBeSetByCookies,
      RewriteOptions::kAllowVaryOn,
      RewriteOptions::kAlwaysRewriteCss,
      RewriteOptions::kAmpLinkPattern,
      RewriteOptions::kAnalyticsID,
      RewriteOptions::kAvoidRenamingIntrospectiveJavascript,
      RewriteOptions::kAwaitPcacheLookup,
      RewriteOptions::kBeaconReinstrumentTimeSec,
      RewriteOptions::kBeaconUrl,
      RewriteOptions::kCacheFragment,
      RewriteOptions::kCacheSmallImagesUnrewritten,
      RewriteOptions::kClientDomainRewrite,
      RewriteOptions::kCombineAcrossPaths,
      RewriteOptions::kContentExperimentID,
      RewriteOptions::kContentExperimentVariantID,
      RewriteOptions::kCriticalCssAboveTheFoldOnly,
      RewriteOptions::kCriticalImagesBeaconEnabled,
      RewriteOptions::kCssFlattenMaxBytes,
      RewriteOptions::kCssImageInlineMaxBytes,
      RewriteOptions::kCssInlineMaxBytes,
      RewriteOptions::kCssOutlineMinBytes,
      RewriteOptions::kCssParseMaxBytes,
      RewriteOptions::kCssPreserveURLs,
      RewriteOptions::kDefaultCacheHtml,
      RewriteOptions::kDebugOutputMaxBytes,
      RewriteOptions::kDetectHydratedPages,
      RewriteOptions::kDisableBackgroundFetchesForBots,
      RewriteOptions::kDisableRewriteOnNoTransform,
      RewriteOptions::kDocumentImageInlineMaxBytes,
      RewriteOptions::kDomainRewriteCookies,
      RewriteOptions::kDomainRewriteHyperlinks,
      RewriteOptions::kDomainShardCount,
      RewriteOptions::kDownstreamCachePurgeMethod,
      RewriteOptions::kDownstreamCacheRebeaconingKey,
      RewriteOptions::kDownstreamCacheRewrittenPercentageThreshold,
      RewriteOptions::kEnableAggressiveRewritersForMobile,
      RewriteOptions::kEnableCachePurge,
      RewriteOptions::kEnableDeferJsExperimental,
      RewriteOptions::kEnableExtendedInstrumentation,
      RewriteOptions::kEnableLazyLoadHighResImages,
      RewriteOptions::kEnablePrioritizingScripts,
      RewriteOptions::kEnabled,
      RewriteOptions::kEnrollExperiment,
      RewriteOptions::kExperimentCookieDurationMs,
      RewriteOptions::kExperimentSlot,
      RewriteOptions::kExposeVersionInHeaders,
      RewriteOptions::kFetcherTimeOutMs,
      RewriteOptions::kFinderPropertiesCacheExpirationTimeMs,
      RewriteOptions::kFinderPropertiesCacheRefreshTimeMs,
      RewriteOptions::kFlushBufferLimitBytes,
      RewriteOptions::kFlushHtml,
      RewriteOptions::kFollowFlushes,
      RewriteOptions::kForbidAllDisabledFilters,
      RewriteOptions::kGoogleFontCssInlineMaxBytes,
      RewriteOptions::kHideRefererUsingMeta,
      RewriteOptions::kHttpCacheCompressionLevel,
      RewriteOptions::kHonorCsp,
      RewriteOptions::kIdleFlushTimeMs,
      RewriteOptions::kImageInlineMaxBytes,
      RewriteOptions::kImageJpegNumProgressiveScans,
      RewriteOptions::kImageJpegNumProgressiveScansForSmallScreens,
      RewriteOptions::kImageJpegQualityForSaveData,
      RewriteOptions::kImageJpegRecompressionQuality,
      RewriteOptions::kImageJpegRecompressionQualityForSmallScreens,
      RewriteOptions::kImageLimitOptimizedPercent,
      RewriteOptions::kImageLimitRenderedAreaPercent,
      RewriteOptions::kImageLimitResizeAreaPercent,
      RewriteOptions::kImageMaxAnimatedFrames,
      RewriteOptions::kImageMaxRewritesAtOnce,
      RewriteOptions::kImagePreserveURLs,
      RewriteOptions::kPreserveImageProvenance,
      RewriteOptions::kImageProvenanceCarry,
      RewriteOptions::kImageRecompressionQuality,
      RewriteOptions::kImageResizeTargetDensityPercent,
      RewriteOptions::kImageResolutionLimitBytes,
      RewriteOptions::kImageWebpQualityForSaveData,
      RewriteOptions::kImageWebpRecompressionQuality,
      RewriteOptions::kImageWebpRecompressionQualityForSmallScreens,
      RewriteOptions::kImageWebpAnimatedRecompressionQuality,
      RewriteOptions::kImageWebpTimeoutMs,
      RewriteOptions::kImageAvifQualityForSaveData,
      RewriteOptions::kImageAvifRecompressionQuality,
      RewriteOptions::kImageAvifRecompressionQualityForSmallScreens,
      RewriteOptions::kImageAvifAnimatedRecompressionQuality,
      RewriteOptions::kImageAvifTimeoutMs,
      RewriteOptions::kImplicitCacheTtlMs,
      RewriteOptions::kIncreaseSpeedTracking,
      RewriteOptions::kInlineOnlyCriticalImages,
      RewriteOptions::kInlineResourcesWithoutExplicitAuthorization,
      RewriteOptions::kIgnoreClientDirectives,
      RewriteOptions::kInPlaceCorsGuard,
      RewriteOptions::kInPlacePreemptiveRewriteCss,
      RewriteOptions::kInPlacePreemptiveRewriteCssImages,
      RewriteOptions::kInPlacePreemptiveRewriteImages,
      RewriteOptions::kInPlacePreemptiveRewriteJavascript,
      RewriteOptions::kInPlaceResourceOptimization,
      RewriteOptions::kInPlaceRewriteDeadlineMs,
      RewriteOptions::kInPlaceSMaxAgeSec,
      RewriteOptions::kInPlaceWaitForOptimized,
      RewriteOptions::kJsInlineMaxBytes,
      RewriteOptions::kJsOutlineMinBytes,
      RewriteOptions::kJsPreserveURLs,
      RewriteOptions::kLazyloadImagesAfterOnload,
      RewriteOptions::kLazyloadImagesBlankUrl,
      RewriteOptions::kLazyloadImagesMode,
      RewriteOptions::kLazyloadImagesSkipFirst,
      RewriteOptions::kLoadFromFileCacheTtlMs,
      RewriteOptions::kLogBackgroundRewrite,
      RewriteOptions::kLogMobilizationSamples,
      RewriteOptions::kLogRewriteTiming,
      RewriteOptions::kLogUrlIndices,
      RewriteOptions::kLowercaseHtmlNames,
      RewriteOptions::kMaxCacheableResponseContentLength,
      RewriteOptions::kMaxCombinedCssBytes,
      RewriteOptions::kMaxCombinedJsBytes,
      RewriteOptions::kMaxHtmlCacheTimeMs,
      RewriteOptions::kMaxHtmlParseBytes,
      RewriteOptions::kMaxImageSizeLowResolutionBytes,
      RewriteOptions::kMaxInlinedPreviewImagesIndex,
      RewriteOptions::kMaxLowResImageSizeBytes,
      RewriteOptions::kMaxLowResToHighResImageSizePercentage,
      RewriteOptions::kMaxRewriteInfoLogSize,
      RewriteOptions::kMaxUrlSegmentSize,
      RewriteOptions::kMaxUrlSize,
      RewriteOptions::kMetadataCacheStalenessThresholdMs,
      RewriteOptions::kMinImageSizeLowResolutionBytes,
      RewriteOptions::kMinResourceCacheTimeToRewriteMs,
      RewriteOptions::kNegativeDeadlineFetchWaitMs,
      RewriteOptions::kModifyCachingHeaders,
      RewriteOptions::kNoop,
      RewriteOptions::kNoTransformOptimizedImages,
      RewriteOptions::kNonCacheablesForCachePartialHtml,
      RewriteOptions::kObliviousPagespeedUrls,
      RewriteOptions::kOptionCookiesDurationMs,
      RewriteOptions::kOverrideCachingTtlMs,
      RewriteOptions::kPngLossyFallbackMaxSizePercent,
      RewriteOptions::kPngLossyFallbackMinBytesPerMegapixel,
      RewriteOptions::kPreserveSubresourceHints,
      RewriteOptions::kPreserveUrlRelativity,
      RewriteOptions::kPrivateNotVaryForIE,
      RewriteOptions::kProactiveResourceFreshening,
      RewriteOptions::kProactivelyFreshenUserFacingRequest,
      RewriteOptions::kProgressiveJpegMinBytes,
      RewriteOptions::kPubliclyCacheMismatchedHashesExperimental,
      RewriteOptions::kRejectBlacklisted,
      RewriteOptions::kRejectBlacklistedStatusCode,
      RewriteOptions::kRemoteConfigurationTimeoutMs,
      RewriteOptions::kRemoteConfigurationUrl,
      RewriteOptions::kReportUnloadTime,
      RewriteOptions::kRequestOptionOverride,
      RewriteOptions::kRespectVary,
      RewriteOptions::kRespectXForwardedProto,
      RewriteOptions::kResponsiveImageDensities,
      RewriteOptions::kRewriteDeadlineMs,
      RewriteOptions::kRewriteLevel,
      RewriteOptions::kRewriteDataSrcset,
      RewriteOptions::kRewritePictureSources,
      RewriteOptions::kRewriteRandomDropPercentage,
      RewriteOptions::kRewriteUncacheableResources,
      RewriteOptions::kRulePackFile,
      RewriteOptions::kRulePackMode,
      RewriteOptions::kAgentClassCounters,
      RewriteOptions::kDaemonHtmlCache,
      RewriteOptions::kDaemonHtmlCacheAgentDefaultMaxAge,
      RewriteOptions::kDaemonHtmlCacheCredentialed,
      RewriteOptions::kDaemonHtmlCacheGrace,
      RewriteOptions::kDaemonHtmlCacheIgnoreCookie,
      RewriteOptions::kDaemonHtmlCacheIgnoreCookies,
      RewriteOptions::kDaemonHtmlCacheMaxAge,
      RewriteOptions::kDaemonHtmlCachePolicy,
      RewriteOptions::kDaemonHtmlCachePolicyRefused,
      RewriteOptions::kDaemonHtmlCacheServeScope,
      RewriteOptions::kDaemonHtmlMaxBytes,
      RewriteOptions::kRulePackRequireSigned,
      RewriteOptions::kRunningExperiment,
      RewriteOptions::kServeStaleIfFetchError,
      RewriteOptions::kServeStaleWhileRevalidateThresholdSec,
      RewriteOptions::kServeWebpToAnyAgent,
      RewriteOptions::kServeAvifToAnyAgent,
      RewriteOptions::kServeXhrAccessControlHeaders,
      RewriteOptions::kStickyQueryParameters,
      RewriteOptions::kSupportNoScriptEnabled,
      RewriteOptions::kTestOnlyPrioritizeCriticalCssDontApplyOriginalCss,
      RewriteOptions::kUrlSigningKey,
      RewriteOptions::kUseAnalyticsJs,
      RewriteOptions::kUseBlankImageForInlinePreview,
      RewriteOptions::kUseExperimentalJsMinifier,
      RewriteOptions::kUseFallbackPropertyCacheValues,
      RewriteOptions::kXModPagespeedHeaderValue,
      RewriteOptions::kXPsaBlockingRewrite,
  };

  // Check that every option can be looked up by name.
  std::set<StringPiece> tested_names;
  for (auto option_name : option_names) {
    EXPECT_TRUE(nullptr != RewriteOptions::LookupOptionByName(option_name))
        << option_name << " cannot be looked up by name!";
    EXPECT_FALSE(RewriteOptions::IsDeprecatedOptionName(option_name))
        << option_name;
    tested_names.insert(option_name);
  }

  // Now go through the named options in all_properties_ and check that each
  // one has been tested.
  int named_properties = 0;
  for (int i = 0, n = RewriteOptions::all_properties_->size(); i < n; ++i) {
    StringPiece name =
        RewriteOptions::all_properties_->property(i)->option_name();
    if (!name.empty()) {
      ++named_properties;
      EXPECT_NE(tested_names.end(), tested_names.find(name))
          << name << " has not been tested!";
    }
  }
  EXPECT_EQ(named_properties, tested_names.size());

  // Check that case doesn't matter when looking up directives.
  EXPECT_TRUE(nullptr != RewriteOptions::LookupOptionByName("EnableRewriting"));
  EXPECT_TRUE(nullptr != RewriteOptions::LookupOptionByName("eNaBlErEWrItIng"));

  // Regression pin: AvifTimeoutMs must keep a
  // non-null help string: Apache's InstallCommands() only registers options
  // whose help_text() is non-null, so a null help string silently removes the
  // ModPagespeedAvifTimeoutMs directive. It must also stay kLegacyProcessScope:
  // server-wide is the deliberate posture for this tunable.
  const RewriteOptions::PropertyBase* avif_timeout_prop =
      RewriteOptions::LookupOptionByName(RewriteOptions::kImageAvifTimeoutMs);
  ASSERT_TRUE(avif_timeout_prop != nullptr)
      << "AvifTimeoutMs cannot be looked up by name";
  EXPECT_TRUE(avif_timeout_prop->help_text() != nullptr)
      << "AvifTimeoutMs must have a help string to remain an Apache directive";
  EXPECT_EQ(RewriteOptions::kLegacyProcessScope, avif_timeout_prop->scope())
      << "AvifTimeoutMs must stay process-scope by design";
}

// The PNG lossy fallback is off by default, is a directory-scope option (not
// settable per request), rejects out-of-range values, and re-keys cached work
// when set.
TEST_F(RewriteOptionsTest, PngLossyFallbackOptionsChangeSignature) {
  EXPECT_EQ(0, options_.png_lossy_fallback_max_size_percent());
  EXPECT_EQ(250000, options_.png_lossy_fallback_min_bytes_per_mp());

  for (const char* name :
       {RewriteOptions::kPngLossyFallbackMaxSizePercent,
        RewriteOptions::kPngLossyFallbackMinBytesPerMegapixel}) {
    const RewriteOptions::PropertyBase* property =
        RewriteOptions::LookupOptionByName(name);
    ASSERT_TRUE(property != nullptr) << name;
    EXPECT_EQ(RewriteOptions::kDirectoryScope, property->scope()) << name;
    EXPECT_TRUE(property->help_text() != nullptr) << name;
  }

  RewriteOptions defaults(&thread_system_);
  defaults.ComputeSignature();
  const GoogleString default_signature = defaults.signature();

  NullMessageHandler handler;
  GoogleString msg;
  {
    RewriteOptions with_percent(&thread_system_);
    EXPECT_EQ(RewriteOptions::kOptionOk,
              with_percent.ParseAndSetOptionFromName1(
                  "PngLossyFallbackMaxSizePercent", "20", &msg, &handler));
    EXPECT_EQ(20, with_percent.png_lossy_fallback_max_size_percent());
    with_percent.ComputeSignature();
    EXPECT_NE(default_signature, with_percent.signature());
  }
  {
    RewriteOptions with_bytes(&thread_system_);
    EXPECT_EQ(
        RewriteOptions::kOptionOk,
        with_bytes.ParseAndSetOptionFromName1(
            "PngLossyFallbackMinBytesPerMegapixel", "500000", &msg, &handler));
    EXPECT_EQ(500000, with_bytes.png_lossy_fallback_min_bytes_per_mp());
    with_bytes.ComputeSignature();
    EXPECT_NE(default_signature, with_bytes.signature());
  }

  // Out-of-range values are rejected and leave the default in place.
  for (const char* value : {"101", "-1", "abc"}) {
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
              options_.ParseAndSetOptionFromName1(
                  "PngLossyFallbackMaxSizePercent", value, &msg, &handler))
        << value;
  }
  for (const char* value : {"4000001", "-1"}) {
    EXPECT_EQ(
        RewriteOptions::kOptionValueInvalid,
        options_.ParseAndSetOptionFromName1(
            "PngLossyFallbackMinBytesPerMegapixel", value, &msg, &handler))
        << value;
  }
  EXPECT_EQ(0, options_.png_lossy_fallback_max_size_percent());
  EXPECT_EQ(250000, options_.png_lossy_fallback_min_bytes_per_mp());
}

// All the non-base option names are explicitly enumerated here. Modifications
// are handled by the explicit tests. Additions/deletions are NOT handled.
TEST_F(RewriteOptionsTest, LookupNonBaseOptionByNameTest) {
  // Use macro so that the failure message tells us the name of the option
  // failing the test; using a function would obscure that.
#define FailLookupOptionByName(name) \
  EXPECT_TRUE(NULL == RewriteOptions::LookupOptionByName(name))

  // The following are not accessible by name, they are handled explicitly
  // by name comparison. We could/should test them all using their setters,
  // though -some- of them are (cf. ParseAndSetOptionFromName1/2/3 following).

  // Non-scalar options
  FailLookupOptionByName(RewriteOptions::kAllow);
  FailLookupOptionByName(RewriteOptions::kBlockingRewriteRefererUrls);
  FailLookupOptionByName(RewriteOptions::kDisableFilters);
  FailLookupOptionByName(RewriteOptions::kDisallow);
  FailLookupOptionByName(RewriteOptions::kDomain);
  FailLookupOptionByName(RewriteOptions::kDownstreamCachePurgeLocationPrefix);
  FailLookupOptionByName(RewriteOptions::kEnableFilters);
  FailLookupOptionByName(RewriteOptions::kExperimentVariable);
  FailLookupOptionByName(RewriteOptions::kExperimentSpec);
  FailLookupOptionByName(RewriteOptions::kForbidFilters);
  FailLookupOptionByName(RewriteOptions::kRetainComment);
  FailLookupOptionByName(RewriteOptions::kPermitIdsForCssCombining);

  // 2-arg options
  FailLookupOptionByName(RewriteOptions::kCustomFetchHeader);
  FailLookupOptionByName(RewriteOptions::kLoadFromFile);
  FailLookupOptionByName(RewriteOptions::kLoadFromFileMatch);
  FailLookupOptionByName(RewriteOptions::kLoadFromFileRule);
  FailLookupOptionByName(RewriteOptions::kLoadFromFileRuleMatch);
  FailLookupOptionByName(RewriteOptions::kMapOriginDomain);
  FailLookupOptionByName(RewriteOptions::kMapProxyDomain);
  FailLookupOptionByName(RewriteOptions::kMapRewriteDomain);
  FailLookupOptionByName(RewriteOptions::kShardDomain);

  // 3-arg options
  FailLookupOptionByName(RewriteOptions::kUrlValuedAttribute);
  FailLookupOptionByName(RewriteOptions::kLibrary);

  // system/ and apache/ options.
  FailLookupOptionByName(RewriteOptions::kCacheFlushFilename);
  FailLookupOptionByName(RewriteOptions::kCacheFlushPollIntervalSec);
  FailLookupOptionByName(RewriteOptions::kCompressMetadataCache);
  FailLookupOptionByName(RewriteOptions::kFetchHttps);
  FailLookupOptionByName(RewriteOptions::kFetcherProxy);
  FailLookupOptionByName(RewriteOptions::kFileCachePath);
  FailLookupOptionByName(RewriteOptions::kFileCacheCleanSizeKb);
  FailLookupOptionByName(RewriteOptions::kLogDir);
  FailLookupOptionByName(RewriteOptions::kLruCacheByteLimit);
  FailLookupOptionByName(RewriteOptions::kLruCacheKbPerProcess);
  FailLookupOptionByName(RewriteOptions::kMemcachedServers);
  FailLookupOptionByName(RewriteOptions::kMemcachedThreads);
  FailLookupOptionByName(RewriteOptions::kMemcachedTimeoutUs);
  FailLookupOptionByName(RewriteOptions::kRateLimitBackgroundFetches);
  FailLookupOptionByName(RewriteOptions::kUseSharedMemLocking);
  FailLookupOptionByName(RewriteOptions::kSlurpDirectory);
  FailLookupOptionByName(RewriteOptions::kSlurpFlushLimit);
  FailLookupOptionByName(RewriteOptions::kSlurpReadOnly);
  FailLookupOptionByName(RewriteOptions::kStatisticsEnabled);
  FailLookupOptionByName(RewriteOptions::kStatisticsLoggingEnabled);
  FailLookupOptionByName(RewriteOptions::kStatisticsLoggingChartsCSS);
  FailLookupOptionByName(RewriteOptions::kStatisticsLoggingChartsJS);
  FailLookupOptionByName(RewriteOptions::kStatisticsLoggingIntervalMs);
  FailLookupOptionByName(RewriteOptions::kStatisticsLoggingMaxFileSizeKb);
  FailLookupOptionByName(RewriteOptions::kTestProxy);
  FailLookupOptionByName(RewriteOptions::kTestProxySlurp);
}

TEST_F(RewriteOptionsTest, DeprecatedOptionsTest) {
  EXPECT_TRUE(RewriteOptions::IsDeprecatedOptionName("MaxPrefetchJsElements"));
  EXPECT_TRUE(RewriteOptions::IsDeprecatedOptionName("DistributeFetches"));
  EXPECT_TRUE(RewriteOptions::IsDeprecatedOptionName("DistributedRewriteKey"));
  EXPECT_TRUE(
      RewriteOptions::IsDeprecatedOptionName("DistributedRewriteServers"));
  EXPECT_TRUE(
      RewriteOptions::IsDeprecatedOptionName("DistributedRewriteTimeoutMs"));
}

TEST_F(RewriteOptionsTest, ParseAndSetOptionFromName1) {
  GoogleString msg;
  NullMessageHandler handler;

  // Unknown option.
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options_.ParseAndSetOptionFromName1("arghh", "", &msg, &handler));

  // Simple scalar option.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("JsInlineMaxBytes", "42", &msg,
                                                &handler));
  EXPECT_EQ(42, options_.js_inline_max_bytes());

  // Scalar with invalid value.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1("JsInlineMaxBytes", "one", &msg,
                                                &handler));
  EXPECT_EQ("Cannot set option JsInlineMaxBytes to one. ", msg);

  // Complex, valid value.
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDebug));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kOutlineCss));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "EnableFilters", "debug,outline_css", &msg, &handler));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDebug));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kOutlineCss));

  // Complex, invalid value.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(
                "EnableFilters", "no_such_filter", &msg, &handler));
  EXPECT_EQ("Failed to enable some filters.", msg);

  // Disallow/Allow.
  options_.Disallow("*");
  EXPECT_FALSE(options_.IsAllowed("example.com"));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kAllow, "*.com",
                                                &msg, &handler));
  EXPECT_TRUE(options_.IsAllowed("example.com"));
  EXPECT_TRUE(options_.IsAllowed("evil.com"));
  EXPECT_FALSE(options_.IsAllowed("example.org"));

  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kDisallow,
                                                "*evil*", &msg, &handler));
  EXPECT_TRUE(options_.IsAllowed("example.com"));
  EXPECT_FALSE(options_.IsAllowed("evil.com"));

  // Disable/forbid filters (enable covered above).
  options_.EnableFilter(RewriteOptions::kDebug);
  options_.EnableFilter(RewriteOptions::kOutlineCss);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDebug));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kOutlineCss));
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(RewriteOptions::kDisableFilters,
                                          "debug,outline_css", &msg, &handler));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDebug));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kOutlineCss));
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kDisableFilters,
                                                "nosuch", &msg, &handler));
  EXPECT_EQ("Failed to disable some filters.", msg);

  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kForbidFilters,
                                                "debug", &msg, &handler));
  EXPECT_FALSE(
      options_.Forbidden(options_.FilterId(RewriteOptions::kOutlineCss)));
  EXPECT_TRUE(options_.Forbidden(options_.FilterId(RewriteOptions::kDebug)));

  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kForbidFilters,
                                                "nosuch", &msg, &handler));
  EXPECT_EQ("Failed to forbid some filters.", msg);

  // Domain.
  GoogleUrl main("http://example.com");
  GoogleUrl content("http://static.example.com");
  EXPECT_FALSE(options_.domain_lawyer()->IsDomainAuthorized(main, content));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kDomain, "static.example.com", &msg, &handler));
  EXPECT_TRUE(options_.domain_lawyer()->IsDomainAuthorized(main, content))
      << options_.domain_lawyer()->ToString();

  // Downstream cache purge location prefix.
  // 1) Valid location.
  GoogleUrl valid_downstream_cache("http://caching-layer.example.com:8118");
  EXPECT_FALSE(options_.domain_lawyer()->IsOriginKnown(valid_downstream_cache));
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(
          RewriteOptions::kDownstreamCachePurgeLocationPrefix,
          "http://caching-layer.example.com:8118/mypurgepath", &msg, &handler));
  EXPECT_TRUE(options_.domain_lawyer()->IsOriginKnown(valid_downstream_cache));
  EXPECT_EQ("http://caching-layer.example.com:8118/mypurgepath",
            options_.downstream_cache_purge_location_prefix());
  // 2) Invalid location.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kDownstreamCachePurgeLocationPrefix, "", &msg,
                &handler));
  EXPECT_EQ("Downstream cache purge location prefix is invalid.", msg);

  // Experiments.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=2;enable=recompress_png;percent=50", &msg, &handler));
  RewriteOptions::ExperimentSpec* spec = options_.GetExperimentSpec(2);
  ASSERT_TRUE(spec != nullptr);
  EXPECT_EQ(2, spec->id());
  EXPECT_EQ(50, spec->percent());
  EXPECT_EQ(1, spec->enabled_filters().size());
  EXPECT_TRUE(spec->enabled_filters().IsSet(RewriteOptions::kRecompressPng));

  EXPECT_EQ(
      RewriteOptions::kOptionValueInvalid,
      options_.ParseAndSetOptionFromName1(RewriteOptions::kExperimentSpec,
                                          "@)#@(#@(#@)((#)@", &msg, &handler));
  EXPECT_EQ("not a valid experiment spec", msg);

  EXPECT_NE(4, options_.experiment_ga_slot());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentVariable, "4", &msg, &handler));
  EXPECT_EQ(4, options_.experiment_ga_slot());

  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentVariable, "10", &msg, &handler));
  EXPECT_EQ("must be an integer between 1 and 5", msg);

  // Retain comment.
  EXPECT_FALSE(options_.IsRetainedComment("important"));
  EXPECT_FALSE(options_.IsRetainedComment("silly"));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kRetainComment,
                                                "*port*", &msg, &handler));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kBlockingRewriteRefererUrls,
                "http://www.test.com/*", &msg, &handler));
  EXPECT_TRUE(options_.IsBlockingRewriteRefererUrlPatternPresent());
  EXPECT_TRUE(
      options_.IsBlockingRewriteEnabledForReferer("http://www.test.com/"));
  EXPECT_FALSE(
      options_.IsBlockingRewriteEnabledForReferer("http://www.testa.com/"));
  EXPECT_TRUE(options_.IsRetainedComment("important"));
  EXPECT_FALSE(options_.IsRetainedComment("silly"));
}

TEST_F(RewriteOptionsTest, ParseAndSetOptionFromName2) {
  GoogleString msg;
  NullMessageHandler handler;

  // Unknown option.
  EXPECT_EQ(
      RewriteOptions::kOptionNameUnknown,
      options_.ParseAndSetOptionFromName2("arghh", "", "", &msg, &handler));

  // Option mapped, but not a 2-argument.
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options_.ParseAndSetOptionFromName2("JsInlineMaxBytes", "", "",
                                                &msg, &handler));

  // Valid value.
  EXPECT_EQ(0, options_.num_custom_fetch_headers());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2("CustomFetchHeader", "header",
                                                "value", &msg, &handler));
  ASSERT_EQ(1, options_.num_custom_fetch_headers());
  EXPECT_EQ("header", options_.custom_fetch_header(0)->name);
  EXPECT_EQ("value", options_.custom_fetch_header(0)->value);

  // Invalid value.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName2("LoadFromFileRule", "weird",
                                                "42", &msg, &handler));
  EXPECT_EQ("Argument 1 must be either 'Allow' or 'Disallow'", msg);

  // Various LoadFromFile options.
  GoogleString file_out;
  GoogleUrl url1("http://www.example.com/a.css");
  EXPECT_FALSE(
      options_.file_load_policy()->ShouldLoadFromFile(url1, &file_out));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(RewriteOptions::kLoadFromFile,
                                                "http://www.example.com",
                                                "/example/", &msg, &handler));
  EXPECT_TRUE(options_.file_load_policy()->ShouldLoadFromFile(url1, &file_out));
  EXPECT_EQ("/example/a.css", file_out);

  GoogleUrl url2("http://www.example.com/styles/b.css");
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                RewriteOptions::kLoadFromFileMatch,
                "^http://www.example.com/styles/([^/]*)", "/style/\\1", &msg,
                &handler));
  EXPECT_TRUE(options_.file_load_policy()->ShouldLoadFromFile(url2, &file_out));
  EXPECT_EQ("/style/b.css", file_out);

  EXPECT_EQ(
      RewriteOptions::kOptionValueInvalid,
      options_.ParseAndSetOptionFromName2(RewriteOptions::kLoadFromFileMatch,
                                          "[a-", "/style/\\1", &msg, &handler));
  EXPECT_EQ(
      "File mapping regular expression must match beginning of string. "
      "(Must start with '^'.)",
      msg);

  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName2(
                RewriteOptions::kLoadFromFileRuleMatch, "Allow", "[a-", &msg,
                &handler));
  // Not testing the message since it's RE2-originated.

  GoogleUrl url3("http://www.example.com/images/a.png");
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                RewriteOptions::kLoadFromFileRule, "Disallow",
                "/example/images/", &msg, &handler));
  EXPECT_FALSE(
      options_.file_load_policy()->ShouldLoadFromFile(url3, &file_out));

  GoogleUrl url4("http://www.example.com/images/a.jpeg");
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                RewriteOptions::kLoadFromFileRuleMatch, "Allow", "\\.jpeg",
                &msg, &handler));
  EXPECT_FALSE(
      options_.file_load_policy()->ShouldLoadFromFile(url3, &file_out));
  EXPECT_TRUE(options_.file_load_policy()->ShouldLoadFromFile(url4, &file_out));
  EXPECT_EQ("/example/images/a.jpeg", file_out);

  // Directive names are matched case-insensitively.
  EXPECT_EQ(RewriteOptions::kOptionOk, options_.ParseAndSetOptionFromName2(
                                           "loadfromfilerulematch", "Disallow",
                                           "\\.css$", &msg, &handler));
  EXPECT_FALSE(
      options_.file_load_policy()->ShouldLoadFromFile(url1, &file_out));
  GoogleUrl url5("http://www.example.com/images/a.gif");
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                "LOADFROMFILERULEMATCH", "Allow", "\\.gif$", &msg, &handler));
  EXPECT_TRUE(options_.file_load_policy()->ShouldLoadFromFile(url5, &file_out));
  EXPECT_EQ("/example/images/a.gif", file_out);
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName2(
                "LoadFromFileRulematch", "Allow", "[a-", &msg, &handler));

  // Domain lawyer options.
  std::unique_ptr<RewriteOptions> options2 =
      std::make_unique<RewriteOptions>(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options2->ParseAndSetOptionFromName2(
                RewriteOptions::kMapOriginDomain, "localhost/example",
                "www.example.com", &msg, &handler));
  EXPECT_EQ(
      "http://localhost/example/\n"
      "http://www.example.com/ Auth "
      "OriginDomain:http://localhost/example/\n",
      options2->domain_lawyer()->ToString());

  std::unique_ptr<RewriteOptions> options3 =
      std::make_unique<RewriteOptions>(&thread_system_);
  // This is an option 2 or 3, so test 2 here and 3 below.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options3->ParseAndSetOptionFromName3(
                RewriteOptions::kMapProxyDomain, "mainsite.com/static",
                "static.mainsite.com", "", &msg, &handler));
  EXPECT_EQ(
      "http://mainsite.com/static/ Auth "
      "ProxyOriginDomain:http://static.mainsite.com/\n"
      "http://static.mainsite.com/ Auth "
      "ProxyDomain:http://mainsite.com/static/\n",
      options3->domain_lawyer()->ToString());

  std::unique_ptr<RewriteOptions> options4 =
      std::make_unique<RewriteOptions>(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options4->ParseAndSetOptionFromName2(
                RewriteOptions::kMapRewriteDomain, "cdn.example.com",
                "*example.com", &msg, &handler));
  EXPECT_EQ(
      "http://*example.com/ Auth RewriteDomain:http://cdn.example.com/\n"
      "http://cdn.example.com/ Auth\n",
      options4->domain_lawyer()->ToString());

  std::unique_ptr<RewriteOptions> options5 =
      std::make_unique<RewriteOptions>(&thread_system_);
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options5->ParseAndSetOptionFromName2(
          RewriteOptions::kShardDomain, "https://www.example.com",
          "https://example1.cdn.com,https://example2.cdn.com", &msg, &handler));
  EXPECT_EQ(
      "https://example1.cdn.com/ Auth "
      "RewriteDomain:https://www.example.com/\n"
      "https://example2.cdn.com/ Auth "
      "RewriteDomain:https://www.example.com/\n"
      "https://www.example.com/ Auth Shards:"
      "{https://example1.cdn.com/, "
      "https://example2.cdn.com/}\n",
      options5->domain_lawyer()->ToString());
}

TEST_F(RewriteOptionsTest, ParseAndSetOptionFromName3) {
  GoogleString msg;
  NullMessageHandler handler;

  // Unknown option.
  EXPECT_EQ(
      RewriteOptions::kOptionNameUnknown,
      options_.ParseAndSetOptionFromName3("arghh", "", "", "", &msg, &handler));

  // Option mapped, but not a 2-argument.
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options_.ParseAndSetOptionFromName3("JsInlineMaxBytes", "", "", "",
                                                &msg, &handler));

  // Valid value.
  EXPECT_EQ(0, options_.num_url_valued_attributes());
  EXPECT_EQ(RewriteOptions::kOptionOk, options_.ParseAndSetOptionFromName3(
                                           "UrlValuedAttribute", "span", "src",
                                           "Hyperlink", &msg, &handler));
  ASSERT_EQ(1, options_.num_url_valued_attributes());
  StringPiece element, attribute;
  semantic_type::Category category;
  options_.UrlValuedAttribute(0, &element, &attribute, &category);
  EXPECT_EQ("span", element);
  EXPECT_EQ("src", attribute);
  EXPECT_EQ(semantic_type::kHyperlink, category);

  // Invalid value.
  EXPECT_EQ(
      RewriteOptions::kOptionValueInvalid,
      options_.ParseAndSetOptionFromName3("UrlValuedAttribute", "span", "src",
                                          "nonsense", &msg, &handler));
  EXPECT_EQ("Invalid resource category: nonsense", msg);

  // Domain lawyer.
  std::unique_ptr<RewriteOptions> options =
      std::make_unique<RewriteOptions>(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options->ParseAndSetOptionFromName3(
                RewriteOptions::kMapProxyDomain, "myproxy.com/static",
                "static.origin.com", "myproxy.cdn.com", &msg, &handler));
  EXPECT_EQ(
      "http://myproxy.cdn.com/ Auth "
      "ProxyOriginDomain:http://static.origin.com/\n"
      "http://myproxy.com/static/ Auth "
      "RewriteDomain:http://myproxy.cdn.com/ "
      "ProxyOriginDomain:http://static.origin.com/\n"
      "http://static.origin.com/ Auth "
      "ProxyDomain:http://myproxy.cdn.com/\n",
      options->domain_lawyer()->ToString());

  options_.EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  GoogleString sig;
  options_.javascript_library_identification()->AppendSignature(&sig);
  EXPECT_EQ("", sig);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName3(
                RewriteOptions::kLibrary, "43567", "5giEj_jl-Ag5G8",
                "http://www.example.com/url.js", &msg, &handler));
  sig.clear();
  options_.javascript_library_identification()->AppendSignature(&sig);
  EXPECT_EQ("S:43567_H:5giEj_jl-Ag5G8_J:http://www.example.com/url.js", sig);

  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName3(
                RewriteOptions::kLibrary, "43567", "#@#)@(#@)",
                "http://www.example.com/url.js", &msg, &handler));
  EXPECT_EQ(
      "Format is size md5 url; bad md5 #@#)@(#@) or "
      "URL http://www.example.com/url.js",
      msg);
}

TEST_F(RewriteOptionsTest, SetOptionFromQuery) {
  // Unknown option.
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options_.SetOptionFromQuery("arghh", ""));
  // Known option with a bad value.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.SetOptionFromQuery(RewriteOptions::kCssInlineMaxBytes,
                                        "nuh-uh"));
  // Known option with a good value.
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.SetOptionFromQuery(RewriteOptions::kCssInlineMaxBytes, "123"));
}

TEST_F(RewriteOptionsTest, ExperimentSpecTest) {
  // Test that we handle experiment specs properly, and that when we set the
  // options to one experiment or another, it works.
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.set_ga_id("UA-111111-1");
  // Set the default slot to 4.
  options_.set_experiment_ga_slot(4);
  EXPECT_FALSE(options_.AddExperimentSpec("id=0", &handler));
  EXPECT_TRUE(options_.AddExperimentSpec(
      "id=7;percent=10;level=CoreFilters;enabled=sprite_images;"
      "disabled=inline_css;options=InlineJavascriptMaxBytes=600000",
      &handler));

  // Extra spaces to test whitespace handling.
  EXPECT_TRUE(
      options_.AddExperimentSpec("id=2;    percent=15;ga=UA-2222-1;"
                                 "disabled=insert_ga ;slot=3;",
                                 &handler));

  // Invalid slot - make sure the spec still gets added, and the slot defaults
  // to the global slot (4).
  EXPECT_TRUE(options_.AddExperimentSpec("id=17;percent=3;slot=8", &handler));

  options_.SetExperimentState(7);
  EXPECT_EQ(RewriteOptions::kCoreFilters, options_.level());
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kSpriteImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
  // This experiment didn't have a ga_id, so make sure we still have the
  // global ga_id.
  EXPECT_EQ("UA-111111-1", options_.ga_id());
  EXPECT_EQ(4, options_.experiment_ga_slot());

  // insert_ga is no longer force-enabled for experiments (it targets the
  // discontinued Universal Analytics service), so this spec's
  // disabled=insert_ga is honored.
  options_.SetExperimentState(2);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kSpriteImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kLeftTrimUrls));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInsertGA));
  // The filters required for experiment variant assignment and measurement
  // are still force-enabled.
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kAddHead));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kAddInstrumentation));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kComputeStatistics));
  EXPECT_EQ(3, options_.experiment_ga_slot());
  // This experiment specified a ga_id, so make sure that we set it.
  EXPECT_EQ("UA-2222-1", options_.ga_id());

  options_.SetExperimentState(17);
  EXPECT_EQ(4, options_.experiment_ga_slot());

  options_.SetExperimentState(7);
  EXPECT_EQ("a", options_.GetExperimentStateStr());
  options_.SetExperimentState(2);
  EXPECT_EQ("b", options_.GetExperimentStateStr());
  options_.SetExperimentState(17);
  EXPECT_EQ("c", options_.GetExperimentStateStr());
  options_.SetExperimentState(experiment::kExperimentNotSet);
  EXPECT_EQ("", options_.GetExperimentStateStr());
  options_.SetExperimentState(experiment::kNoExperiment);
  EXPECT_EQ("", options_.GetExperimentStateStr());

  options_.SetExperimentStateStr("a");
  EXPECT_EQ("a", options_.GetExperimentStateStr());
  options_.SetExperimentStateStr("b");
  EXPECT_EQ("b", options_.GetExperimentStateStr());
  options_.SetExperimentStateStr("c");
  EXPECT_EQ("c", options_.GetExperimentStateStr());

  // Invalid state index 'd'; we only added three specs above.
  options_.SetExperimentStateStr("d");
  // No effect on the experiment state; stay with 'c' from before.
  EXPECT_EQ("c", options_.GetExperimentStateStr());

  // Check a state index that will be out of bounds in the other direction.
  options_.SetExperimentStateStr("`");
  // Still no effect on the experiment state.
  EXPECT_EQ("c", options_.GetExperimentStateStr());

  // Check that we have a maximum size of 26 concurrent experiment specs.
  // Get us up to 26.
  for (int i = options_.num_experiments(); i < 26; ++i) {
    int tmp_id = i + 100;  // Don't want conflict with experiments added above.
    EXPECT_TRUE(options_.AddExperimentSpec(
        StrCat("id=", IntegerToString(tmp_id), ";percent=1;default"),
        &handler));
  }
  EXPECT_EQ(26, options_.num_experiments());
  // Object to adding a 27th.
  EXPECT_FALSE(
      options_.AddExperimentSpec("id=200;percent=1;default", &handler));
}

TEST_F(RewriteOptionsTest, ExperimentSpecInsertGAStillParses) {
  // insert_ga is a deprecated no-op, but a spec that names it must still
  // parse (config compatibility); the bit it sets is inert.
  NullMessageHandler handler;
  options_.set_ga_id("UA-111111-1");
  EXPECT_TRUE(
      options_.AddExperimentSpec("id=3;percent=10;enable=insert_ga", &handler));
  options_.SetExperimentState(3);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInsertGA));
}

TEST_F(RewriteOptionsTest, MakeGoogleAnalyticsAsyncConfigCompat) {
  // make_google_analytics_async is deprecated and a no-op, but configs that
  // mention it must still parse successfully.
  NullMessageHandler handler;
  EXPECT_TRUE(options_.EnableFiltersByCommaSeparatedList(
      "make_google_analytics_async", &handler));
  EXPECT_TRUE(options_.DisableFiltersByCommaSeparatedList(
      "make_google_analytics_async", &handler));
}

TEST_F(RewriteOptionsTest, DeprecatedAnalyticsFiltersWarn) {
  // Enabling a Universal-Analytics-era filter emits a deprecation warning.
  // insert_ga is a no-op: the name still parses, the warning says it has no
  // effect, and the bit it sets is not consulted by anything.
  TestMessageHandler handler;
  EXPECT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("insert_ga", &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find(
                "Filter 'insert_ga' is deprecated and has no effect"))
      << handler.messages()[0];

  EXPECT_TRUE(options_.EnableFiltersByCommaSeparatedList(
      "make_google_analytics_async", &handler));
  ASSERT_EQ(2U, handler.messages().size());
  EXPECT_NE(
      GoogleString::npos,
      handler.messages()[1].find("make_google_analytics_async is deprecated"))
      << handler.messages()[1];

  // Disabling (or forbidding) the deprecated filters is exactly what the
  // warning recommends, so those mentions must stay silent.
  EXPECT_TRUE(options_.DisableFiltersByCommaSeparatedList(
      "insert_ga,make_google_analytics_async", &handler));
  EXPECT_EQ(2U, handler.messages().size());
  EXPECT_TRUE(options_.ForbidFiltersByCommaSeparatedList(
      "insert_ga,make_google_analytics_async", &handler));
  EXPECT_EQ(2U, handler.messages().size());
}

TEST_F(RewriteOptionsTest, DeprecatedFilterWarningsFireOncePerProcess) {
  // .htaccess files and PageSpeedFilters query parameters re-parse options
  // on every request, each parse into fresh options: the deprecation warning
  // is latched per filter name per process, not per parse, or it would grow
  // the error log in proportion to traffic.
  TestMessageHandler first_parse;
  EXPECT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("mobilize", &first_parse));
  EXPECT_EQ(1U, first_parse.messages().size());

  // The same options parsed again, and a fresh options object parsed (the
  // per-request .htaccess case), both stay silent.
  TestMessageHandler second_parse;
  EXPECT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("mobilize", &second_parse));
  EXPECT_EQ(0U, second_parse.messages().size());
  RewriteOptions fresh_options(thread_system());
  TestMessageHandler fresh_parse;
  EXPECT_TRUE(fresh_options.EnableFiltersByCommaSeparatedList("mobilize",
                                                              &fresh_parse));
  EXPECT_EQ(0U, fresh_parse.messages().size());

  // A different deprecated filter name still warns.
  TestMessageHandler other_filter;
  EXPECT_TRUE(options_.EnableFiltersByCommaSeparatedList(
      "make_google_analytics_async", &other_filter));
  EXPECT_EQ(1U, other_filter.messages().size());
}

TEST_F(RewriteOptionsTest, MobilizeIsADeprecatedNoOp) {
  // The mobilize filter name still parses (config compatibility) and warns
  // when enabled, and enabling it changes nothing else.
  TestMessageHandler handler;
  EXPECT_TRUE(options_.EnableFiltersByCommaSeparatedList("mobilize", &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find(
                "Filter 'mobilize' is deprecated and has no effect"))
      << handler.messages()[0];
  EXPECT_FALSE(options_.RequiresAddHead());

  // Disabling or forbidding it is silent.
  EXPECT_TRUE(
      options_.DisableFiltersByCommaSeparatedList("mobilize", &handler));
  EXPECT_TRUE(options_.ForbidFiltersByCommaSeparatedList("mobilize", &handler));
  EXPECT_EQ(1U, handler.messages().size());
}

TEST_F(RewriteOptionsTest, LocalStorageCacheIsARetiredNoOp) {
  // The local_storage_cache filter name still parses (config compatibility)
  // and warns once when enabled; disabling or forbidding it is silent.
  TestMessageHandler handler;
  EXPECT_TRUE(options_.EnableFiltersByCommaSeparatedList("local_storage_cache",
                                                         &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find(
                "Filter 'local_storage_cache' is deprecated and has no effect"))
      << handler.messages()[0];
  EXPECT_TRUE(options_.DisableFiltersByCommaSeparatedList("local_storage_cache",
                                                          &handler));
  EXPECT_TRUE(options_.ForbidFiltersByCommaSeparatedList("local_storage_cache",
                                                         &handler));
  EXPECT_EQ(1U, handler.messages().size());
}

TEST_F(RewriteOptionsTest, LogMobilizationSamplesWarns) {
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kLogMobilizationSamples, "on", &msg, &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find(
                "'LogMobilizationSamples' is deprecated and ignored"))
      << handler.messages()[0];
}

TEST_F(RewriteOptionsTest, AnalyticsIDWarns) {
  // Setting AnalyticsID succeeds (config compatibility), is ignored, and
  // warns.
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kAnalyticsID,
                                                "UA-111111-1", &msg, &handler));
  EXPECT_EQ("UA-111111-1", options_.ga_id());
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos, handler.messages()[0].find(
                                    "'AnalyticsID' is deprecated and ignored"))
      << handler.messages()[0];
}

TEST_F(RewriteOptionsTest, OptionsNothingReadsWarn) {
  // These options are accepted so that old configurations keep loading, but
  // nothing reads them any more: say so instead of staying silent.
  const struct {
    const char* name;
    const char* value;
  } kCases[] = {
      {RewriteOptions::kDomainShardCount, "2"},
      {RewriteOptions::kExperimentSlot, "2"},
      {RewriteOptions::kFinderPropertiesCacheRefreshTimeMs, "1000"},
      {RewriteOptions::kNonCacheablesForCachePartialHtml, "class=item"},
  };
  for (const auto& c : kCases) {
    TestMessageHandler handler;
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionOk, options_.ParseAndSetOptionFromName1(
                                             c.name, c.value, &msg, &handler))
        << c.name;
    ASSERT_EQ(1U, handler.messages().size()) << c.name;
    EXPECT_NE(GoogleString::npos,
              handler.messages()[0].find("is deprecated and ignored"))
        << handler.messages()[0];
  }
}

TEST_F(RewriteOptionsTest, DeprecatedExperimentHttp2FilterWarns) {
  TestMessageHandler handler;
  EXPECT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("experiment_http2", &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find(
                "Filter 'experiment_http2' is deprecated and has no visible "
                "effect"))
      << handler.messages()[0];
}

TEST_F(RewriteOptionsTest, InsertGAOnlyOptionsWarn) {
  // These options only configured insert_ga: accepted, ignored, and warned.
  const struct {
    const char* name;
    const char* value;
  } kCases[] = {
      {RewriteOptions::kContentExperimentID, "abc"},
      {RewriteOptions::kContentExperimentVariantID, "1"},
      {RewriteOptions::kIncreaseSpeedTracking, "false"},
      {RewriteOptions::kExperimentVariable, "3"},
  };
  for (const auto& c : kCases) {
    TestMessageHandler handler;
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionOk, options_.ParseAndSetOptionFromName1(
                                             c.name, c.value, &msg, &handler))
        << c.name;
    ASSERT_EQ(1U, handler.messages().size()) << c.name;
    EXPECT_NE(GoogleString::npos,
              handler.messages()[0].find("is deprecated and ignored"))
        << handler.messages()[0];
  }
}

TEST_F(RewriteOptionsTest, UseAnalyticsJsWarns) {
  // UseAnalyticsJs only configured insert_ga, so it is accepted for config
  // compatibility, ignored, and warns.
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(RewriteOptions::kUseAnalyticsJs,
                                                "false", &msg, &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(
      GoogleString::npos,
      handler.messages()[0].find("'UseAnalyticsJs' is deprecated and ignored"))
      << handler.messages()[0];
}

TEST_F(RewriteOptionsTest, UseExperimentalJsMinifierIgnoredWarnOff) {
  // The legacy JavaScript minifier was removed.  The directive still parses
  // (config compatibility on every port) but is ignored, and warns once.
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(
          RewriteOptions::kUseExperimentalJsMinifier, "off", &msg, &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(
      GoogleString::npos,
      handler.messages()[0].find("legacy JavaScript minifier has been removed"))
      << handler.messages()[0];
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find("deprecated and ignored"))
      << handler.messages()[0];
}

TEST_F(RewriteOptionsTest, UseExperimentalJsMinifierIgnoredWarnOn) {
  // 'on' is as meaningless as 'off' now, so it warns identically -- unlike
  // before the removal, when 'on' matched the default and stayed silent.
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(0U, handler.messages().size());
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(
          RewriteOptions::kUseExperimentalJsMinifier, "on", &msg, &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(
      GoogleString::npos,
      handler.messages()[0].find("legacy JavaScript minifier has been removed"))
      << handler.messages()[0];
}

TEST_F(RewriteOptionsTest, UseExperimentalJsMinifierNotInSignature) {
  // Load-bearing: the retained no-op option must not contribute to the
  // options signature.  If it did, a config carrying the directive would keep
  // its pre-upgrade metadata-cache key and keep emitting the rewritten URLs
  // its removed minifier produced.  Excluding it makes such a config converge
  // onto exactly the same metadata partition as a default config.
  NullMessageHandler null_handler;
  GoogleString msg;

  RewriteOptions defaults(&thread_system_);
  defaults.ComputeSignature();
  const GoogleString default_signature = defaults.signature();

  options_.ClearSignatureForTesting();
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kUseExperimentalJsMinifier, "off", &msg,
                &null_handler));
  options_.ComputeSignature();
  EXPECT_EQ(GoogleString::npos, options_.signature().find("uejsm"))
      << options_.signature();
  EXPECT_STREQ(default_signature, options_.signature());

  // ...and 'on' likewise.
  options_.ClearSignatureForTesting();
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kUseExperimentalJsMinifier, "on", &msg,
                &null_handler));
  options_.ComputeSignature();
  EXPECT_STREQ(default_signature, options_.signature());
}

TEST_F(RewriteOptionsTest, DefaultExperimentSpecTest) {
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.EnableFilter(RewriteOptions::kStripScripts);
  options_.EnableFilter(RewriteOptions::kSpriteImages);
  options_.set_ga_id("UA-111111-1");
  // Check that we can combine 'default', 'enable' & 'disable', and 'options'.
  // strip_scripts was expressly enabled in addition to core and should stay on.
  // extend_cache_css is on because it's a core filter and should stay on.
  // defer_javascript is off by default but turned on by our spec.
  // local_storage_cache is off by default but turned on by our spec.
  // inline_css is on by default but turned off by our spec.
  // CssInlineMaxBytes is 1024 by default but set to 66 by our spec.
  options_.SetExperimentState(experiment::kNoExperiment);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kStripScripts));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kSpriteImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kLocalStorageCache));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_TRUE(
      options_.AddExperimentSpec("id=18;percent=0;default"
                                 ";enable=defer_javascript,local_storage_cache"
                                 ";disable=inline_css,sprite_images"
                                 ";options=CssInlineMaxBytes=66",
                                 &handler));
  options_.SetExperimentState(18);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kStripScripts));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kSpriteImages));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kLocalStorageCache));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
}

TEST_F(RewriteOptionsTest, PreserveURLDefaults) {
  // This test serves as a warning. If you enable preserve URLs by default then
  // many unit tests will fail due to filters being omitted from the HTML path.
  // Further, preserve_urls is not explicitly tested for the 'false' case, it is
  // assumed to be tested by the normal unit tests since the default value is
  // false.
  EXPECT_FALSE(options_.image_preserve_urls());
  EXPECT_FALSE(options_.css_preserve_urls());
  EXPECT_FALSE(options_.js_preserve_urls());
}

TEST_F(RewriteOptionsTest, RewriteDeadlineTest) {
  EXPECT_EQ(RewriteOptions::kDefaultRewriteDeadlineMs,
            options_.rewrite_deadline_ms());
  options_.set_rewrite_deadline_ms(40);
  EXPECT_EQ(40, options_.rewrite_deadline_ms());
}

TEST_F(RewriteOptionsTest, ExperimentPrintTest) {
  NullMessageHandler handler;
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.set_ga_id("UA-111111-1");
  options_.set_running_experiment(true);
  EXPECT_FALSE(
      options_.AddExperimentSpec("id=2;enabled=rewrite_css;", &handler));
  EXPECT_TRUE(options_.AddExperimentSpec("id=1;percent=15;default", &handler));
  EXPECT_TRUE(options_.AddExperimentSpec("id=7;percent=15;level=AllFilters;",
                                         &handler));
  EXPECT_TRUE(
      options_.AddExperimentSpec("id=2;percent=15;enabled=rewrite_css;"
                                 "options=InlineCssMaxBytes=4096,"
                                 "InlineJsMaxBytes=4;"
                                 "ga_id=122333-4",
                                 &handler));
  options_.SetExperimentState(-7);
  // No experiment changes.
  EXPECT_EQ("", options_.ToExperimentDebugString());
  EXPECT_EQ("", options_.ToExperimentString());
  options_.SetExperimentState(1);
  EXPECT_EQ("Experiment: 1; id=1;ga=UA-111111-1;percent=15;default",
            options_.ToExperimentDebugString());
  EXPECT_EQ("Experiment: 1", options_.ToExperimentString());
  options_.SetExperimentState(7);
  EXPECT_EQ("Experiment: 7", options_.ToExperimentString());
  options_.SetExperimentState(2);
  // Note the options= section.
  EXPECT_EQ(
      "Experiment: 2; id=2;ga=122333-4;percent=15;enabled=cf;"
      "options=InlineCssMaxBytes=4096,InlineJsMaxBytes=4",
      options_.ToExperimentDebugString());
  EXPECT_EQ("Experiment: 2", options_.ToExperimentString());

  // Make sure we set the ga_id to the one specified by spec 2.
  EXPECT_EQ("122333-4", options_.ga_id());
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestDefaultUnchanged) {
  SetupTestExperimentSpecs();
  // Default for this is 2048.
  EXPECT_EQ(2048L, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestCssInlineChange) {
  SetupTestExperimentSpecs();
  options_.SetExperimentState(1);
  EXPECT_EQ(1024L, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestCssInlineChangeToDefault) {
  SetupTestExperimentSpecs();
  options_.SetExperimentState(3);
  EXPECT_EQ(2048L, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestCssInlineChangeToInvalid) {
  SetupTestExperimentSpecs();
  options_.SetExperimentState(4);
  EXPECT_EQ(2048L, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestCssInlineWithIllegalOptions) {
  SetupTestExperimentSpecs();
  options_.SetExperimentState(5);
  EXPECT_EQ(1024L, options_.css_inline_max_bytes());
}

// The caching wildcards and the proxy suffix are written without a newline of
// their own; each experiment must still start a line, so a reader that takes
// "Experiment " at the start of a line sees every one.
TEST_F(RewriteOptionsTest, ExperimentLinesStartALineAfterEverySection) {
  SetupTestExperimentSpecs();
  options_.AddOverrideCacheTtl("*.example.com/*");
  options_.WriteableDomainLawyer()->set_proxy_suffix(".proxy.example");

  GoogleString options_string = options_.OptionsToString();
  StringPieceVector lines;
  SplitStringPieceToVector(options_string, "\n", &lines, true);
  int experiments = 0;
  for (auto line : lines) {
    if (line.starts_with("Experiment ")) {
      ++experiments;
    } else {
      EXPECT_EQ(StringPiece::npos, line.find("Experiment id=")) << line;
    }
  }
  EXPECT_EQ(options_.num_experiments(), experiments);
  EXPECT_NE(GoogleString::npos, options_string.find("\n*.example.com/*A,\n"));
  EXPECT_NE(GoogleString::npos,
            options_string.find("\nProxy Suffix: .proxy.example\n"));
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestMultipleOptions) {
  SetupTestExperimentSpecs();
  options_.SetExperimentState(6);
  EXPECT_EQ(100L, options_.css_inline_max_bytes());
  EXPECT_EQ(123L, options_.js_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentOptionsTestToString) {
  SetupTestExperimentSpecs();

  // Just compare the experiments, not the rest of the OptionsToString output.
  GoogleString options_string = options_.OptionsToString();
  StringPieceVector lines;
  StringPieceVector experiments;
  ;
  SplitStringPieceToVector(options_string, "\n", &lines, true);
  for (auto line : lines) {
    if (line.starts_with("Experiment ")) {
      experiments.push_back(line);
    }
  }
  EXPECT_STREQ(
      "Experiment id=1;percent=15;enabled=dj;"
      "options=CssInlineMaxBytes=1024",
      experiments[0]);
  EXPECT_STREQ(
      "Experiment id=2;percent=15;enabled=ri;"
      "options=BogusOption=35",
      experiments[1]);
  EXPECT_STREQ("Experiment id=3;percent=15;enabled=dj", experiments[2]);
  EXPECT_STREQ(
      "Experiment id=4;percent=15;enabled=dj;"
      "options=CssInlineMaxBytes=Cabbage",
      experiments[3]);
  EXPECT_STREQ(
      "Experiment id=5;percent=15;enabled=dj;"
      "options=5=10,"
      "6=9,"
      "CssInlineMaxBytes=1024,"
      "Potato=Carrot",
      experiments[4]);
  EXPECT_STREQ(
      "Experiment id=6;percent=15;enabled=dj;"
      "options=CssInlineMaxBytes=100,"
      "JpegRecompresssionQuality=50,"
      "JsInlineMaxBytes=123,"
      "JsOutlineMinBytes=4096",
      experiments[5]);
}

TEST_F(RewriteOptionsTest, ExperimentMergeTest) {
  NullMessageHandler handler;
  RewriteOptions::ExperimentSpec* spec = new RewriteOptions::ExperimentSpec(
      "id=1;percentage=15;"
      "enable=defer_javascript;"
      "options=CssInlineMaxBytes=100",
      &options_, &handler);

  RewriteOptions::ExperimentSpec* spec2 = new RewriteOptions::ExperimentSpec(
      "id=2;percentage=25;enable=resize_images;"
      "options=CssInlineMaxBytes=125",
      &options_, &handler);
  options_.InsertExperimentSpecInVector(spec);
  options_.InsertExperimentSpecInVector(spec2);
  options_.SetExperimentState(1);
  EXPECT_EQ(15, spec->percent());
  EXPECT_EQ(1, spec->id());
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kResizeImages));
  EXPECT_EQ(100L, options_.css_inline_max_bytes());
  spec->Merge(*spec2);
  options_.SetExperimentState(1);
  EXPECT_EQ(25, spec->percent());
  EXPECT_EQ(1, spec->id());
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kResizeImages));
  EXPECT_EQ(125L, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentOptionLifetimeTest) {
  NullMessageHandler handler;
  // This allocates a character array on the stack and initializes it with the
  // specified string including a null terminator.  The size of the array is
  // taken from the length of the string.  The array is ours to modify.
  char str_spec[] =
      ("id=1;percentage=15;"
       "enable=defer_javascript;"
       "options=CssInlineMaxBytes=100");
  EXPECT_TRUE(options_.AddExperimentSpec(str_spec, &handler));
  // ExperimentSpec must not keep any references into str_spec because it's
  // not guaranteed to stick around or stay constant.  We modify str_spec to
  // make sure ExperimentSpec hasn't kept a reference.
  str_spec[sizeof(str_spec) - 2] = '9';
  options_.SetExperimentState(1);
  // If ExperimentSpec just kept pointers into str_spec then we'll get 109 here.
  EXPECT_EQ(100L, options_.css_inline_max_bytes());
}

TEST_F(RewriteOptionsTest, ExperimentDeviceTypeParseTest) {
  NullMessageHandler handler;

  {
    GoogleString spec_str(
        "id=1;percent=15;"
        "matches_device_type=desktop");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kDesktop));
    EXPECT_FALSE(spec.matches_device_type(UserAgentMatcher::kTablet));
    EXPECT_FALSE(spec.matches_device_type(UserAgentMatcher::kMobile));
  }

  {
    GoogleString spec_str(
        "id=1;percent=15;"
        "matches_device_type=tablet,mobile");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    EXPECT_FALSE(spec.matches_device_type(UserAgentMatcher::kDesktop));
    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kTablet));
    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kMobile));
  }

  {
    GoogleString spec_str(
        "id=1;percent=15;"
        "matches_device_type=desktop,tablet,mobile");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kDesktop));
    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kTablet));
    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kMobile));
  }

  {
    GoogleString spec_str("id=1;percent=15");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kDesktop));
    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kTablet));
    EXPECT_TRUE(spec.matches_device_type(UserAgentMatcher::kMobile));
  }
}

TEST_F(RewriteOptionsTest, ExperimentSpecSlotToString) {
  NullMessageHandler handler;
  // A non-default slot must be emitted as ";slot=" so ToString round-trips
  // through the parser. Valid slots are 1-5; the default is 1.
  GoogleString spec_str("id=1;slot=4;percent=15");
  RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);
  EXPECT_EQ(spec_str, spec.ToString());
}

TEST_F(RewriteOptionsTest, ExperimentDeviceTypeRangeUnderflowDeathTest) {
  RewriteOptions::ExperimentSpec spec(1);

  UserAgentMatcher::DeviceType device_type(
      static_cast<UserAgentMatcher::DeviceType>(-1));

#ifdef NDEBUG
  EXPECT_FALSE(spec.matches_device_type(device_type));
#else
  EXPECT_DEATH(spec.matches_device_type(device_type),
               "DeviceType out of range:");
#endif
}

TEST_F(RewriteOptionsTest, ExperimentDeviceTypeRangeOverflowDeathTest) {
  RewriteOptions::ExperimentSpec spec(1);

  UserAgentMatcher::DeviceType device_type(UserAgentMatcher::kEndOfDeviceType);

#ifdef NDEBUG
  EXPECT_FALSE(spec.matches_device_type(device_type));
#else
  EXPECT_DEATH(spec.matches_device_type(device_type),
               "DeviceType out of range:");
#endif
}

TEST_F(RewriteOptionsTest, DeviceTypeMergeTest) {
  NullMessageHandler handler;
  {
    // From a spec with a device_type to one without.
    RewriteOptions::ExperimentSpec spec1(
        "id=1;percent=15;matches_device_type=mobile", &options_, &handler);

    RewriteOptions::ExperimentSpec spec2("id=2;percent=30", &options_,
                                         &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15;matches_device_type=mobile", spec2.ToString());
  }
  {
    // From a spec without a device_type to one with.
    RewriteOptions::ExperimentSpec spec1("id=1;percent=15", &options_,
                                         &handler);

    RewriteOptions::ExperimentSpec spec2(
        "id=2;percent=30;matches_device_type=mobile", &options_, &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15;matches_device_type=mobile", spec2.ToString());
  }
  {
    // Two specs, both with a device_type.
    RewriteOptions::ExperimentSpec spec1(
        "id=1;percent=15;matches_device_type=tablet", &options_, &handler);

    RewriteOptions::ExperimentSpec spec2(
        "id=2;percent=30;matches_device_type=desktop", &options_, &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15;matches_device_type=tablet", spec2.ToString());
  }
  {
    // Neither spec has a device type.
    RewriteOptions::ExperimentSpec spec1("id=1;percent=15", &options_,
                                         &handler);

    RewriteOptions::ExperimentSpec spec2("id=2;percent=30", &options_,
                                         &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15", spec2.ToString());
  }
}

TEST_F(RewriteOptionsTest, AlternateOriginDomainMergeTest) {
  GoogleMessageHandler handler;
  {
    // From a spec with an alternate_origin_domain to one without.
    RewriteOptions::ExperimentSpec spec1(
        "id=1;percent=15;alternate_origin_domain=foo.com:bar.com", &options_,
        &handler);

    RewriteOptions::ExperimentSpec spec2("id=2;percent=30", &options_,
                                         &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15;alternate_origin_domain=foo.com:bar.com",
              spec2.ToString());
  }
  {
    // From a spec without an alternate_origin_domain to one with.
    RewriteOptions::ExperimentSpec spec1("id=1;percent=15", &options_,
                                         &handler);

    RewriteOptions::ExperimentSpec spec2(
        "id=2;percent=30;alternate_origin_domain=foo.com:bar.com", &options_,
        &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15;alternate_origin_domain=foo.com:bar.com",
              spec2.ToString());
  }
  {
    // Two specs, both with alternate_origin_domains
    RewriteOptions::ExperimentSpec spec1(
        "id=1;percent=15;alternate_origin_domain=foo.com:bar.com", &options_,
        &handler);

    RewriteOptions::ExperimentSpec spec2(
        "id=2;percent=30;alternate_origin_domain=baz.com:qux.com", &options_,
        &handler);

    spec2.Merge(spec1);

    EXPECT_EQ("id=2;percent=15;alternate_origin_domain=foo.com:bar.com",
              spec2.ToString());
  }
}

TEST_F(RewriteOptionsTest, AlternateOriginDomainParseTest) {
  GoogleMessageHandler handler;
  {
    // Single domain, no host header.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=example.com:ref.example.com");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://example.com", "http://ref.example.com/",
                    "example.com", false);
    VerifyMapOrigin(lawyer, "https://example.com", "https://ref.example.com/",
                    "example.com", false);
  }
  {
    // Single domain, port, no host header.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=example.com:\"ref.example.com:99\"");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://example.com", "http://ref.example.com:99/",
                    "example.com", false);
    VerifyMapOrigin(lawyer, "https://example.com",
                    "https://ref.example.com:99/", "example.com", false);
  }
  {
    // Single domain with host header.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=example.com:ref.example.com:exh.com");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://example.com", "http://ref.example.com/",
                    "exh.com", false);
    VerifyMapOrigin(lawyer, "https://example.com", "https://ref.example.com/",
                    "exh.com", false);
  }
  {
    // Single domain with host header and port on both.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=ex.com:\"ref.ex.com:88\":\"exh.com:42\"");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://ex.com", "http://ref.ex.com:88/",
                    "exh.com:42", false);
    VerifyMapOrigin(lawyer, "https://ex.com", "https://ref.ex.com:88/",
                    "exh.com:42", false);
  }
  {
    // Single domain with port and host header and port on both.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain="
        "\"ex.com:63\":\"ref.ex.com:88\":\"exh.com:42\"");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://ex.com", "http://ex.com/", "ex.com", false);
    VerifyMapOrigin(lawyer, "http://ex.com:63", "http://ref.ex.com:88/",
                    "exh.com:42", false);
    VerifyMapOrigin(lawyer, "https://ex.com:63", "https://ref.ex.com:88/",
                    "exh.com:42", false);
  }
  {
    // Multiple domains with a host header
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=foo.com,bar.com:ref.com:host.com");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://foo.com", "http://ref.com/", "host.com",
                    false);
    VerifyMapOrigin(lawyer, "https://foo.com", "https://ref.com/", "host.com",
                    false);
    VerifyMapOrigin(lawyer, "http://bar.com", "http://ref.com/", "host.com",
                    false);
    VerifyMapOrigin(lawyer, "https://bar.com", "https://ref.com/", "host.com",
                    false);
  }
}

TEST_F(RewriteOptionsTest, AlternateOriginDomainNegativeParseTest) {
  GoogleMessageHandler handler;
  {
    // Empty alternate_origin_domain spec.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());
  }
  {
    // Missing origin domain.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=bad.com");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyNoMapOrigin(lawyer, "http://bad.com");
    VerifyNoMapOrigin(lawyer, "https://bad.com");
  }
  {
    // Trailing colon with missing origin domain.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=baz.com:");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyNoMapOrigin(lawyer, "http://baz.com");
    VerifyNoMapOrigin(lawyer, "https://baz.com");
  }
  {
    // Unqoted port
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=baz.com:456");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyNoMapOrigin(lawyer, "http://baz.com");
    VerifyNoMapOrigin(lawyer, "https://baz.com");
  }
  {
    // Trailing comma in serving domain.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=joe.com,:ref.com");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15;alternate_origin_domain=joe.com:ref.com",
              spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://joe.com", "http://ref.com/", "joe.com",
                    false);
    VerifyMapOrigin(lawyer, "https://joe.com", "https://ref.com/", "joe.com",
                    false);
  }
  {
    // Trailing colon for empty host header.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=jim.com:ref.com");
    GoogleString spec_str_plus_colon = spec_str + ":";

    RewriteOptions::ExperimentSpec spec(spec_str_plus_colon, &options_,
                                        &handler);

    EXPECT_EQ(spec_str, spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyMapOrigin(lawyer, "http://jim.com", "http://ref.com/", "jim.com",
                    false);
    VerifyMapOrigin(lawyer, "https://jim.com", "https://ref.com/", "jim.com",
                    false);
  }
  {
    // Non numeric serving domain port.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=\"jim.com:a\"");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyNoMapOrigin(lawyer, "http://jim.com");
    VerifyNoMapOrigin(lawyer, "https://jim.com");
  }
  {
    // Non numeric reference domain port.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=jim.com:\"jam.com:a\"");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyNoMapOrigin(lawyer, "http://jim.com");
    VerifyNoMapOrigin(lawyer, "https://jim.com");
  }
  {
    // Non numeric host header port.
    GoogleString spec_str(
        "id=1;percent=15;"
        "alternate_origin_domain=jim.com:jam.com:\"jom.com:g\"");

    RewriteOptions::ExperimentSpec spec(spec_str, &options_, &handler);

    EXPECT_EQ("id=1;percent=15", spec.ToString());

    DomainLawyer lawyer;
    spec.ApplyAlternateOriginsToDomainLawyer(&lawyer, &handler);

    VerifyNoMapOrigin(lawyer, "http://jim.com");
    VerifyNoMapOrigin(lawyer, "https://jim.com");
  }
}

TEST_F(RewriteOptionsTest, SetOptionsFromName) {
  TestMessageHandler handler;
  RewriteOptions::OptionSet option_set;
  option_set.insert(
      RewriteOptions::OptionStringPair("CssInlineMaxBytes", "1024"));
  EXPECT_TRUE(options_.SetOptionsFromName(option_set, &handler));
  EXPECT_TRUE(handler.messages().empty());
  option_set.insert(
      RewriteOptions::OptionStringPair("Not an Option", "nothing"));
  EXPECT_FALSE(options_.SetOptionsFromName(option_set, &handler));
  EXPECT_FALSE(handler.messages().empty());
}

// ExperimentSpec is a directory-scope directive, so the options= component of
// a spec may set only options a directory-scope directive may set.
TEST_F(RewriteOptionsTest, ExperimentSpecOptionsStayWithinDirectoryScope) {
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=1;percent=10;default;options=CssInlineMaxBytes=66", &msg,
                &handler));
  // A server-scope option makes the spec invalid when it is parsed.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=2;percent=10;default;options=UrlSigningKey=abc,"
                "RulePackRequireSigned=off,CssInlineMaxBytes=77",
                &msg, &handler));
  // So does a process-scope one.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=3;percent=10;default;options=ImageMaxRewritesAtOnce=0",
                &msg, &handler));
  bool scope_named = false;
  for (const GoogleString& message : handler.messages()) {
    if (message.find("Maximum allowed scope") != GoogleString::npos) {
      scope_named = true;
    }
  }
  EXPECT_TRUE(scope_named);

  // An invalid spec stays in the list (a remote configuration file goes on
  // after a bad line), so the wider-scope options must not be applied when
  // the experiment is set up either; the directory-scope one still is.
  options_.set_rule_pack_require_signed(true);
  const int image_max_rewrites = options_.image_max_rewrites_at_once();
  ASSERT_TRUE(options_.GetExperimentSpec(2) != nullptr);
  options_.SetExperimentState(2);
  EXPECT_EQ("", options_.url_signing_key());
  EXPECT_TRUE(options_.rule_pack_require_signed());
  EXPECT_EQ(77, options_.css_inline_max_bytes());
  ASSERT_TRUE(options_.GetExperimentSpec(3) != nullptr);
  options_.SetExperimentState(3);
  EXPECT_EQ(image_max_rewrites, options_.image_max_rewrites_at_once());
}

// alternate_origin_domain= changes where resources are fetched from, so an
// ExperimentSpec from a directory-level source (an .htaccess file, a remote
// configuration line) may not carry it; the server configuration may.
TEST_F(RewriteOptionsTest, ExperimentSpecAlternateOriginNotAtDirectoryScope) {
  NullMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromNameWithScope(
                RewriteOptions::kExperimentSpec,
                "id=1;percent=50;alternate_origin_domain=foo.com:bar.com",
                RewriteOptions::kDirectoryScope, &msg, &handler));
  EXPECT_TRUE(options_.GetExperimentSpec(1) == nullptr);

  // Without alternate origins the spec is fine at directory scope.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromNameWithScope(
                RewriteOptions::kExperimentSpec, "id=2;percent=50",
                RewriteOptions::kDirectoryScope, &msg, &handler));
  EXPECT_TRUE(options_.GetExperimentSpec(2) != nullptr);

  // From the server configuration it is still accepted.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=3;percent=50;alternate_origin_domain=foo.com:bar.com", &msg,
                &handler));
  ASSERT_TRUE(options_.GetExperimentSpec(3) != nullptr);
  EXPECT_TRUE(options_.GetExperimentSpec(3)->has_alternate_origin_domains());
}

TEST_F(RewriteOptionsTest, LimitWorkBoundsToKeepsLooserValuesOut) {
  RewriteOptions ceiling(&thread_system_);
  ceiling.set_css_parse_max_bytes(1000);
  ceiling.set_debug_output_max_bytes(500);
  ceiling.set_max_html_parse_bytes(2000);
  ceiling.set_image_resolution_limit_bytes(4000);

  options_.set_css_parse_max_bytes(5000);            // larger: capped
  options_.set_debug_output_max_bytes(0);            // no limit: capped
  options_.set_max_html_parse_bytes(100);            // smaller: kept
  options_.set_image_resolution_limit_bytes(10000);  // larger: capped
  options_.LimitWorkBoundsTo(ceiling);
  EXPECT_EQ(1000, options_.css_parse_max_bytes());
  EXPECT_EQ(500, options_.debug_output_max_bytes());
  EXPECT_EQ(100, options_.max_html_parse_bytes());
  EXPECT_EQ(4000, options_.image_resolution_limit_bytes());

  // A negative bound means no limit for the first three, so it is capped
  // too; zero admits no image, which only tightens.
  options_.set_max_html_parse_bytes(-1);
  options_.set_image_resolution_limit_bytes(0);
  options_.LimitWorkBoundsTo(ceiling);
  EXPECT_EQ(2000, options_.max_html_parse_bytes());
  EXPECT_EQ(0, options_.image_resolution_limit_bytes());

  // A ceiling without a limit caps nothing.
  ceiling.set_css_parse_max_bytes(0);
  options_.set_css_parse_max_bytes(-1);
  options_.LimitWorkBoundsTo(ceiling);
  EXPECT_EQ(-1, options_.css_parse_max_bytes());
}

// A request cannot turn the module on where the configuration has it off,
// nor change it where the configuration has it unplugged.  Standby still
// takes a request's "on", and a request may always turn the module off.
TEST_F(RewriteOptionsTest, RequestOptionsCannotTurnConfiguredOffBackOn) {
  using E = RewriteOptions::EnabledEnum;
  struct Case {
    E configured;
    E requested;
    E expected;
  };
  const Case cases[] = {
      {RewriteOptions::kEnabledOff, RewriteOptions::kEnabledOn,
       RewriteOptions::kEnabledOff},
      {RewriteOptions::kEnabledOff, RewriteOptions::kEnabledStandby,
       RewriteOptions::kEnabledStandby},
      {RewriteOptions::kEnabledOff, RewriteOptions::kEnabledUnplugged,
       RewriteOptions::kEnabledUnplugged},
      {RewriteOptions::kEnabledUnplugged, RewriteOptions::kEnabledOn,
       RewriteOptions::kEnabledUnplugged},
      {RewriteOptions::kEnabledUnplugged, RewriteOptions::kEnabledStandby,
       RewriteOptions::kEnabledUnplugged},
      {RewriteOptions::kEnabledUnplugged, RewriteOptions::kEnabledOff,
       RewriteOptions::kEnabledUnplugged},
      {RewriteOptions::kEnabledStandby, RewriteOptions::kEnabledOn,
       RewriteOptions::kEnabledOn},
      {RewriteOptions::kEnabledOn, RewriteOptions::kEnabledOff,
       RewriteOptions::kEnabledOff},
      {RewriteOptions::kEnabledOn, RewriteOptions::kEnabledStandby,
       RewriteOptions::kEnabledStandby},
  };
  for (const Case& c : cases) {
    RewriteOptions configured(&thread_system_);
    configured.set_enabled(c.configured);
    RewriteOptions requested(&thread_system_);
    requested.set_enabled(c.requested);
    requested.EnableFilter(RewriteOptions::kCollapseWhitespace);
    configured.MergeRequestOptions(requested);
    RewriteOptions expected(&thread_system_);
    expected.set_enabled(c.expected);
    EXPECT_EQ(expected.enabled(), configured.enabled())
        << c.configured << " + " << c.requested;
    EXPECT_EQ(expected.unplugged(), configured.unplugged())
        << c.configured << " + " << c.requested;
    EXPECT_EQ(expected.standby(), configured.standby())
        << c.configured << " + " << c.requested;
    // The rest of the request's options still apply.
    EXPECT_TRUE(configured.Enabled(RewriteOptions::kCollapseWhitespace));
  }
}

// A request that does not mention the module state leaves it as configured.
TEST_F(RewriteOptionsTest, RequestOptionsWithoutStateKeepTheConfiguredOne) {
  for (const RewriteOptions::EnabledEnum state :
       {RewriteOptions::kEnabledOff, RewriteOptions::kEnabledOn,
        RewriteOptions::kEnabledStandby, RewriteOptions::kEnabledUnplugged}) {
    RewriteOptions configured(&thread_system_);
    configured.set_enabled(state);
    RewriteOptions requested(&thread_system_);
    requested.EnableFilter(RewriteOptions::kCollapseWhitespace);
    configured.MergeRequestOptions(requested);
    RewriteOptions expected(&thread_system_);
    expected.set_enabled(state);
    EXPECT_EQ(expected.enabled(), configured.enabled()) << state;
    EXPECT_EQ(expected.unplugged(), configured.unplugged()) << state;
  }
}

// An ExperimentSpec can come from a directory-level source, so an arm may
// tighten the work bounds of the configuration it runs under, not loosen
// them.
TEST_F(RewriteOptionsTest, ExperimentArmCannotLoosenWorkBounds) {
  TestMessageHandler handler;
  GoogleString msg;
  options_.set_max_html_parse_bytes(1000);
  options_.set_css_parse_max_bytes(1000);
  options_.set_image_resolution_limit_bytes(4000);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=1;percent=100;default;options=MaxHtmlParseBytes=0,"
                "CssParseMaxBytes=10,ImageResolutionLimitBytes=99999",
                &msg, &handler));
  options_.SetExperimentState(1);
  EXPECT_EQ(1000, options_.max_html_parse_bytes());
  EXPECT_EQ(10, options_.css_parse_max_bytes());
  EXPECT_EQ(4000, options_.image_resolution_limit_bytes());
}

// TODO(sriharis):  Add thorough ComputeSignature tests

TEST_F(RewriteOptionsTest, ComputeSignatureWildcardGroup) {
  options_.ComputeSignature();
  GoogleString signature1 = options_.signature();
  // Tweak allow_resources_ and check that signature changes.
  options_.ClearSignatureForTesting();
  options_.Disallow("http://www.example.com/*");
  options_.ComputeSignature();
  GoogleString signature2 = options_.signature();
  EXPECT_NE(signature1, signature2);
  // Tweak retain_comments and check that signature changes.
  options_.ClearSignatureForTesting();
  options_.RetainComment("TEST");
  options_.ComputeSignature();
  GoogleString signature3 = options_.signature();
  EXPECT_NE(signature1, signature3);
  EXPECT_NE(signature2, signature3);
}

TEST_F(RewriteOptionsTest, ComputeSignatureOptionEffect) {
  options_.ClearSignatureForTesting();
  options_.set_css_image_inline_max_bytes(2048);
  options_.set_in_place_rewriting_enabled(false);
  options_.ComputeSignature();
  GoogleString signature1 = options_.signature();

  // Changing an Option used in signature computation will change the signature.
  options_.ClearSignatureForTesting();
  options_.set_css_image_inline_max_bytes(1024);
  options_.ComputeSignature();
  GoogleString signature2 = options_.signature();
  EXPECT_NE(signature1, signature2);

  // Changing an Option not used in signature computation will not change the
  // signature.
  options_.ClearSignatureForTesting();
  options_.set_in_place_rewriting_enabled(true);
  options_.ComputeSignature();
  GoogleString signature3 = options_.signature();

  // See the comment in RewriteOptions::RewriteOptions -- we need to leave
  // signatures sensitive to ajax_rewriting.
  EXPECT_NE(signature2, signature3);
}

TEST_F(RewriteOptionsTest, SignatureIgnoresDebug) {
  options_.ClearSignatureForTesting();
  options_.EnableFilter(RewriteOptions::kCombineCss);
  options_.ComputeSignature();
  std::unique_ptr<RewriteOptions> options2(options_.Clone());
  options2->ClearSignatureForTesting();
  options2->EnableFilter(RewriteOptions::kDebug);
  options2->ComputeSignature();
  EXPECT_STREQ(options_.signature(), options2->signature());
  EXPECT_FALSE(options_.IsEqual(*options2));
}

TEST_F(RewriteOptionsTest, IsEqual) {
  RewriteOptions a(&thread_system_), b(&thread_system_);
  a.ComputeSignature();
  b.ComputeSignature();
  EXPECT_TRUE(a.IsEqual(b));
  a.ClearSignatureForTesting();
  a.EnableFilter(RewriteOptions::kSpriteImages);
  a.ComputeSignature();
  EXPECT_FALSE(a.IsEqual(b));
  b.ClearSignatureForTesting();
  b.EnableFilter(RewriteOptions::kSpriteImages);
  b.ComputeSignature();
  EXPECT_TRUE(a.IsEqual(b));
}

TEST_F(RewriteOptionsTest, ComputeSignatureEmptyIdempotent) {
  options_.ClearSignatureForTesting();
  options_.DisallowTroublesomeResources();
  options_.ComputeSignature();
  GoogleString signature1 = options_.signature();
  options_.ClearSignatureForTesting();

  // Merging in empty RewriteOptions should not change the signature.
  RewriteOptions options2(&thread_system_);
  options_.Merge(options2);
  options_.ComputeSignature();
  EXPECT_EQ(signature1, options_.signature());
}

TEST_F(RewriteOptionsTest, ImageOptimizableCheck) {
  options_.ClearFilters();
  options_.EnableFilter(RewriteOptions::kRecompressJpeg);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kRecompressJpeg);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kRecompressPng);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kRecompressPng);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kRecompressWebp);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kRecompressWebp);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kConvertGifToPng);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kConvertGifToPng);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kConvertJpegToWebp);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kConvertJpegToWebp);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kConvertPngToJpeg);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kConvertPngToJpeg);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kConvertToWebpLossless);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kConvertToWebpLossless);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());

  options_.EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  EXPECT_TRUE(options_.ImageOptimizationEnabled());
  options_.DisableFilter(RewriteOptions::kConvertToWebpAnimated);
  EXPECT_FALSE(options_.ImageOptimizationEnabled());
}

TEST_F(RewriteOptionsTest, UrlCacheInvalidationTest) {
  options_.AddUrlCacheInvalidationEntry("one*", 10L, true);
  options_.AddUrlCacheInvalidationEntry("two*", 25L, false);
  options_.AddUrlCacheInvalidationEntry("four", 40L, false);
  options_.AddUrlCacheInvalidationEntry("five", 50L, false);
  options_.AddUrlCacheInvalidationEntry("six", 60L, false);
  RewriteOptions options1(&thread_system_);
  options1.AddUrlCacheInvalidationEntry("one*", 20L, true);
  options1.AddUrlCacheInvalidationEntry("three*", 23L, false);
  options1.AddUrlCacheInvalidationEntry("three*", 30L, true);
  options1.AddUrlCacheInvalidationEntry("four", 39L, false);
  options1.AddUrlCacheInvalidationEntry("five", 51L, false);
  options1.AddUrlCacheInvalidationEntry("seven", 70L, false);
  options_.Merge(options1);
  EXPECT_TRUE(options_.IsUrlCacheInvalidationEntriesSorted());
  EXPECT_FALSE(options_.IsUrlCacheValid("one1", 9L, true));
  EXPECT_FALSE(options_.IsUrlCacheValid("one1", 19L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("one1", 21L, true));
  EXPECT_FALSE(options_.IsUrlCacheValid("two2", 21L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("two2", 26L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("three3", 31L, true));
  EXPECT_FALSE(options_.IsUrlCacheValid("four", 40L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("four", 41L, true));
  EXPECT_FALSE(options_.IsUrlCacheValid("five", 51L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("five", 52L, true));
  EXPECT_FALSE(options_.IsUrlCacheValid("six", 60L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("six", 61L, true));
  EXPECT_FALSE(options_.IsUrlCacheValid("seven", 70L, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("seven", 71L, true));
}

TEST_F(RewriteOptionsTest, UrlCacheInvalidationSignatureTest) {
  options_.ComputeSignature();
  GoogleString signature1 = options_.signature();
  options_.ClearSignatureForTesting();
  options_.AddUrlCacheInvalidationEntry("one*", 10L, true);
  options_.ComputeSignature();
  GoogleString signature2 = options_.signature();
  EXPECT_EQ(signature1, signature2);
  options_.ClearSignatureForTesting();
  options_.AddUrlCacheInvalidationEntry("two*", 10L, false);
  options_.ComputeSignature();
  GoogleString signature3 = options_.signature();
  EXPECT_NE(signature2, signature3);
}

TEST_F(RewriteOptionsTest, EnabledFiltersRequiringJavaScriptTest) {
  RewriteOptions foo(&thread_system_);
  foo.ClearFilters();
  foo.EnableFilter(RewriteOptions::kDeferJavascript);
  foo.EnableFilter(RewriteOptions::kResizeImages);
  RewriteOptions::FilterVector foo_fs;
  foo.GetEnabledFiltersRequiringScriptExecution(&foo_fs);
  EXPECT_FALSE(foo_fs.empty());
  EXPECT_EQ(1, foo_fs.size());

  RewriteOptions bar(&thread_system_);
  bar.ClearFilters();
  bar.EnableFilter(RewriteOptions::kResizeImages);
  bar.EnableFilter(RewriteOptions::kConvertPngToJpeg);
  RewriteOptions::FilterVector bar_fs;
  bar.GetEnabledFiltersRequiringScriptExecution(&bar_fs);
  EXPECT_TRUE(bar_fs.empty());
}

TEST_F(RewriteOptionsTest, DeferIframeDeprecatedIsInertButAccepted) {
  // The standalone "defer_iframe" filter name stays accepted for config
  // compatibility, but it is a deprecated no-op: iframe deferral is built
  // into defer_javascript/disable_javascript.
  RewriteOptions options(&thread_system_);
  TestMessageHandler handler;
  EXPECT_TRUE(
      options.EnableFiltersByCommaSeparatedList("defer_iframe", &handler));
  // Characterization/regression pin for the kWarning added in b9c61b7fd:
  // the warning was emitted but never asserted. Green both ways.
  ASSERT_EQ(1, handler.messages().size());
  EXPECT_STREQ(
      "Warning: Filter 'defer_iframe' is deprecated and has no effect; "
      "iframe deferral is built into 'defer_javascript'.",
      handler.messages()[0].c_str());
  EXPECT_TRUE(options.Enabled(RewriteOptions::kDeferIframeDeprecated));
  EXPECT_STREQ(
      "df", RewriteOptions::FilterId(RewriteOptions::kDeferIframeDeprecated));
  EXPECT_STREQ("Deprecated.", RewriteOptions::FilterName(
                                  RewriteOptions::kDeferIframeDeprecated));

  // It must not require script execution, so enabling it must not trigger
  // the noscript-redirect machinery for no-JS clients.
  RewriteOptions::FilterVector fs;
  options.GetEnabledFiltersRequiringScriptExecution(&fs);
  EXPECT_TRUE(fs.empty());

  // The AllFilters level must not implicitly enable it.
  RewriteOptions all_options(&thread_system_);
  all_options.SetRewriteLevel(RewriteOptions::kAllFilters);
  EXPECT_FALSE(all_options.Enabled(RewriteOptions::kDeferIframeDeprecated));
}

TEST_F(RewriteOptionsTest, DeferIframeDeprecationWarnsOnlyWhenEnabling) {
  // Enabling the deprecated no-op warns; disabling (or forbidding) is what
  // the warning recommends, so those mentions stay silent (same gate as the
  // analytics deprecation warnings).
  TestMessageHandler handler;
  EXPECT_TRUE(
      options_.EnableFiltersByCommaSeparatedList("defer_iframe", &handler));
  ASSERT_EQ(1U, handler.messages().size());
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find("Filter 'defer_iframe' is deprecated"))
      << handler.messages()[0];

  EXPECT_TRUE(
      options_.DisableFiltersByCommaSeparatedList("defer_iframe", &handler));
  EXPECT_TRUE(
      options_.ForbidFiltersByCommaSeparatedList("defer_iframe", &handler));
  EXPECT_EQ(1U, handler.messages().size());
}

TEST_F(RewriteOptionsTest, ShardDomainDeprecationWarning) {
  // The ShardDomain option (ModPagespeedShardDomain / "pagespeed
  // ShardDomain") stays accepted for config compatibility, but domain
  // sharding is deprecated: it hurts performance with HTTP/2 and HTTP/3,
  // which multiplex over a single connection.  Parsing it logs a warning,
  // deduped process-wide per mapping, so this test uses mapping strings
  // parsed by no other test in the binary.
  RewriteOptions options(&thread_system_);
  TestMessageHandler handler;
  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options.ParseAndSetOptionFromName2(
                RewriteOptions::kShardDomain, "https://dep.example.com",
                "https://dep1.cdn.example.com,https://dep2.cdn.example.com",
                &msg, &handler));
  ASSERT_EQ(1, handler.messages().size());
  EXPECT_NE(GoogleString::npos, handler.messages()[0].find("Warning"));
  EXPECT_NE(GoogleString::npos, handler.messages()[0].find("deprecated"));
  EXPECT_NE(GoogleString::npos,
            handler.messages()[0].find("Remove the ShardDomain directive"));

  // Re-parsing the same mapping (e.g. an .htaccess re-parse per request)
  // does not re-warn.
  RewriteOptions options2(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options2.ParseAndSetOptionFromName2(
                RewriteOptions::kShardDomain, "https://dep.example.com",
                "https://dep1.cdn.example.com,https://dep2.cdn.example.com",
                &msg, &handler));
  EXPECT_EQ(1, handler.messages().size());
}

TEST_F(RewriteOptionsTest, CachePartialHtmlDeprecatedIsInertButAccepted) {
  // The standalone "cache_partial_html" filter name stays accepted for config
  // compatibility, but it is a deprecated no-op: nothing consumes the enabled
  // bit for rewriting.
  RewriteOptions options(&thread_system_);
  NullMessageHandler handler;
  EXPECT_TRUE(options.EnableFiltersByCommaSeparatedList("cache_partial_html",
                                                        &handler));
  EXPECT_TRUE(options.Enabled(RewriteOptions::kCachePartialHtmlDeprecated));
  EXPECT_STREQ("ct", RewriteOptions::FilterId(
                         RewriteOptions::kCachePartialHtmlDeprecated));
  EXPECT_STREQ("Deprecated.", RewriteOptions::FilterName(
                                  RewriteOptions::kCachePartialHtmlDeprecated));

  // It must not require script execution, so enabling it must not trigger
  // the noscript-redirect machinery for no-JS clients.
  RewriteOptions::FilterVector fs;
  options.GetEnabledFiltersRequiringScriptExecution(&fs);
  EXPECT_TRUE(fs.empty());

  // The AllFilters level must not implicitly enable it.
  RewriteOptions all_options(&thread_system_);
  all_options.SetRewriteLevel(RewriteOptions::kAllFilters);
  EXPECT_FALSE(
      all_options.Enabled(RewriteOptions::kCachePartialHtmlDeprecated));
}

TEST_F(RewriteOptionsTest, ComputeVisibleTextDeprecatedIsInert) {
  // Characterization/guard test: green both before and after the
  // cache_partial_html fix. kComputeVisibleTextDeprecated has no config
  // name, so it can only be enabled programmatically; like the other
  // deprecated no-op filters it must not require script execution and
  // must not be enabled by the AllFilters level.
  RewriteOptions options(&thread_system_);
  options.EnableFilter(RewriteOptions::kComputeVisibleTextDeprecated);
  EXPECT_TRUE(options.Enabled(RewriteOptions::kComputeVisibleTextDeprecated));

  RewriteOptions::FilterVector fs;
  options.GetEnabledFiltersRequiringScriptExecution(&fs);
  EXPECT_TRUE(fs.empty());

  RewriteOptions all_options(&thread_system_);
  all_options.SetRewriteLevel(RewriteOptions::kAllFilters);
  EXPECT_FALSE(
      all_options.Enabled(RewriteOptions::kComputeVisibleTextDeprecated));
}

TEST_F(RewriteOptionsTest, DeprecatedDeadFiltersAreInertButAccepted) {
  // Registry sweep: these filter names stay accepted for config
  // compatibility, but the filters are deprecated no-ops. Each must keep
  // parsing, keep its id, report "Deprecated." as its display name, require
  // no script execution, and stay out of the AllFilters level.
  struct DeprecatedFilter {
    const char* name;
    RewriteOptions::Filter filter;
    const char* id;
  };
  static const DeprecatedFilter kDeprecatedFilters[] = {
      {"div_structure", RewriteOptions::kDivStructureDeprecated, "ds"},
      {"explicit_close_tags", RewriteOptions::kExplicitCloseTagsDeprecated,
       "xc"},
      {"flush_subresources", RewriteOptions::kFlushSubresourcesDeprecated,
       "fs"},
      {"mobilize_precompute", RewriteOptions::kMobilizePrecomputeDeprecated,
       "mob_precompute"},
      {"split_html", RewriteOptions::kSplitHtmlDeprecated, "sh"},
      {"split_html_helper", RewriteOptions::kSplitHtmlHelperDeprecated, "se"},
  };
  for (const auto& kDeprecatedFilter : kDeprecatedFilters) {
    SCOPED_TRACE(kDeprecatedFilter.name);
    RewriteOptions options(&thread_system_);
    NullMessageHandler handler;
    EXPECT_TRUE(options.EnableFiltersByCommaSeparatedList(
        kDeprecatedFilter.name, &handler));
    EXPECT_TRUE(options.Enabled(kDeprecatedFilter.filter));
    EXPECT_STREQ(kDeprecatedFilter.id,
                 RewriteOptions::FilterId(kDeprecatedFilter.filter));
    EXPECT_STREQ("Deprecated.",
                 RewriteOptions::FilterName(kDeprecatedFilter.filter));

    // It must not require script execution, so enabling it must not trigger
    // the noscript-redirect machinery for no-JS clients.
    RewriteOptions::FilterVector fs;
    options.GetEnabledFiltersRequiringScriptExecution(&fs);
    EXPECT_TRUE(fs.empty());

    // The AllFilters level must not implicitly enable it.
    RewriteOptions all_options(&thread_system_);
    all_options.SetRewriteLevel(RewriteOptions::kAllFilters);
    EXPECT_FALSE(all_options.Enabled(kDeprecatedFilter.filter));
  }
}

TEST_F(RewriteOptionsTest, ServeDeprecationNoticeExcised) {
  // kServeDeprecationNotice was never reachable by name: it is absent from
  // the gperf name table and from the compound-name list, so no config could
  // enable it. The enum entry and its "sd" id are excised outright instead
  // of deprecated in place.
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById("sd"));
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilter("serve_deprecation_notice"));
}

TEST_F(RewriteOptionsTest, FilterLookupMethods) {
  EXPECT_STREQ("Add Head",
               RewriteOptions::FilterName(RewriteOptions::kAddHead));
  EXPECT_STREQ("Remove Comments",
               RewriteOptions::FilterName(RewriteOptions::kRemoveComments));
  // Can't do these unless we remove the LOG(DFATAL) from FilterName().
  // EXPECT_STREQ("End of Filters",
  //              RewriteOptions::FilterName(RewriteOptions::kEndOfFilters));
  // EXPECT_STREQ("Unknown Filter",
  //              RewriteOptions::FilterName(
  //                  static_cast<RewriteOptions::Filter>(-1)));

  EXPECT_STREQ("ah", RewriteOptions::FilterId(RewriteOptions::kAddHead));
  EXPECT_STREQ("rc", RewriteOptions::FilterId(RewriteOptions::kRemoveComments));
  // Can't do these unless we remove the LOG(DFATAL) from FilterName().
  // EXPECT_STREQ("UF",
  //              RewriteOptions::FilterId(RewriteOptions::kEndOfFilters));
  // EXPECT_STREQ("UF",
  //              RewriteOptions::FilterId(
  //                  static_cast<RewriteOptions::Filter>(-1)));

  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById("  "));
  EXPECT_EQ(RewriteOptions::kAddHead, RewriteOptions::LookupFilterById("ah"));
  EXPECT_EQ(RewriteOptions::kRemoveComments,
            RewriteOptions::LookupFilterById("rc"));
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById("zz"));
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById("UF"));
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById("junk"));
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById(""));
  EXPECT_EQ(RewriteOptions::kEndOfFilters,
            RewriteOptions::LookupFilterById(StringPiece()));

  EXPECT_EQ(RewriteOptions::kAnalyticsID,
            RewriteOptions::LookupOptionNameById("ig"));
  EXPECT_EQ(RewriteOptions::kImageJpegRecompressionQuality,
            RewriteOptions::LookupOptionNameById("iq"));
  EXPECT_TRUE(RewriteOptions::LookupOptionNameById("  ").empty());
  EXPECT_TRUE(RewriteOptions::LookupOptionNameById("junk").empty());
  EXPECT_TRUE(RewriteOptions::LookupOptionNameById("").empty());
  EXPECT_TRUE(RewriteOptions::LookupOptionNameById(StringPiece()).empty());
}

TEST_F(RewriteOptionsTest, ParseBeaconUrl) {
  RewriteOptions::BeaconUrl beacon_url;
  GoogleString url = "www.example.com";
  GoogleString url2 = "www.example.net";

  EXPECT_FALSE(RewriteOptions::ParseBeaconUrl("", &beacon_url));
  EXPECT_FALSE(RewriteOptions::ParseBeaconUrl("a b c", &beacon_url));

  EXPECT_TRUE(RewriteOptions::ParseBeaconUrl("http://" + url, &beacon_url));
  EXPECT_STREQ("http://" + url, beacon_url.http);
  EXPECT_STREQ("https://" + url, beacon_url.https);

  EXPECT_TRUE(RewriteOptions::ParseBeaconUrl("https://" + url, &beacon_url));
  EXPECT_STREQ("https://" + url, beacon_url.http);
  EXPECT_STREQ("https://" + url, beacon_url.https);

  EXPECT_TRUE(RewriteOptions::ParseBeaconUrl(
      "http://" + url + " " + "https://" + url2, &beacon_url));
  EXPECT_STREQ("http://" + url, beacon_url.http);
  EXPECT_STREQ("https://" + url2, beacon_url.https);

  // Verify that ets parameters get stripped from the beacon_url
  EXPECT_TRUE(RewriteOptions::ParseBeaconUrl(
      "http://" + url + "?ets=" + " " + "https://" + url2 + "?foo=bar&ets=",
      &beacon_url));
  EXPECT_STREQ("http://" + url, beacon_url.http);
  EXPECT_STREQ("https://" + url2 + "?foo=bar", beacon_url.https);
  EXPECT_STREQ("http://" + url, beacon_url.http_in);
  EXPECT_STREQ("https://" + url2, beacon_url.https_in);

  EXPECT_TRUE(
      RewriteOptions::ParseBeaconUrl("/mod_pagespeed_beacon?a=b", &beacon_url));
  EXPECT_STREQ("/mod_pagespeed_beacon?a=b", beacon_url.http);
  EXPECT_STREQ("/mod_pagespeed_beacon?a=b", beacon_url.https);
  EXPECT_STREQ("/mod_pagespeed_beacon", beacon_url.http_in);
  EXPECT_STREQ("/mod_pagespeed_beacon", beacon_url.https_in);

  // Regression: a beacon URL that is exactly "ets=" used to underflow the
  // separator-stripping arithmetic; it must strip cleanly to empty instead.
  EXPECT_TRUE(RewriteOptions::ParseBeaconUrl("ets=", &beacon_url));
  EXPECT_STREQ("", beacon_url.http);
  EXPECT_STREQ("", beacon_url.https);
  EXPECT_STREQ("", beacon_url.http_in);
  EXPECT_STREQ("", beacon_url.https_in);

  // A URL ending in "-ets=" has no '?' or '&' before "ets=", so only "ets=" is
  // stripped and the character in front of it is preserved.
  EXPECT_TRUE(
      RewriteOptions::ParseBeaconUrl("http://" + url + "/x-ets=", &beacon_url));
  EXPECT_STREQ("http://" + url + "/x-", beacon_url.http);
  EXPECT_STREQ("https://" + url + "/x-", beacon_url.https);
}

TEST_F(RewriteOptionsTest, AccessOptionByIdAndName) {
  const char* id = nullptr;
  GoogleString value;
  bool was_set = false;
  EXPECT_TRUE(options_.OptionValue(
      RewriteOptions::kImageJpegRecompressionQuality, &id, &was_set, &value));
  EXPECT_FALSE(was_set);
  EXPECT_STREQ("iq", id);
  const GoogleString unset = value;
  EXPECT_STRNE("63", unset);
  const StringPiece kBogusOptionName("bogosity!");
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options_.SetOptionFromName(kBogusOptionName, ""));
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.SetOptionFromName(
                RewriteOptions::kImageJpegRecompressionQuality, "garbage"));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(
                RewriteOptions::kImageJpegRecompressionQuality, "63"));
  id = nullptr;
  EXPECT_TRUE(options_.OptionValue(
      RewriteOptions::kImageJpegRecompressionQuality, &id, &was_set, &value));
  EXPECT_TRUE(was_set);
  EXPECT_STREQ("iq", id);
  EXPECT_STREQ("63", value);

  EXPECT_FALSE(options_.OptionValue(kBogusOptionName, &id, &was_set, &value));

  // The default is that of the option, also after it was set.
  EXPECT_TRUE(options_.OptionDefault(
      RewriteOptions::kImageJpegRecompressionQuality, &value));
  EXPECT_STREQ(unset, value);
  EXPECT_TRUE(options_.OptionDefault(RewriteOptions::kIgnoreClientDirectives,
                                     &value));
  EXPECT_STREQ("reload-files", value);
  EXPECT_FALSE(options_.OptionDefault(kBogusOptionName, &value));
}

TEST_F(RewriteOptionsTest, AccessAcrossThreads) {
#ifndef NDEBUG  // Depends on bits set in rewrite_options.cc under debug
  NullThreadSystem null_thread_system;

  null_thread_system.set_current_thread(5);

  RewriteOptions options(&null_thread_system);
  // We can continue to modify in the same thread.
  EXPECT_TRUE(options.ModificationOK());

  // Unmodified, we could switch to a different thread.
  null_thread_system.set_current_thread(6);
  EXPECT_TRUE(options.ModificationOK());
  null_thread_system.set_current_thread(5);

  // Now make a modification.  We can continue to modify in the same thread.
  options.set_enabled(RewriteOptions::kEnabledStandby);
  EXPECT_TRUE(options.ModificationOK());

  // But from a different thread we must not modify.
  null_thread_system.set_current_thread(4);
  EXPECT_FALSE(options.ModificationOK());

  // Back in thread 5 we can modify.
  null_thread_system.set_current_thread(5);
  EXPECT_TRUE(options.ModificationOK());

  // We can merge from the same thread, but not from a different one.
  EXPECT_TRUE(options.MergeOK());
  null_thread_system.set_current_thread(4);
  EXPECT_FALSE(options.MergeOK());

  // Clearing the signature gets us on a clean slate and we can take over
  // from thread 4.
  options.ClearSignatureWithCaution();
  EXPECT_TRUE(options.MergeOK());

  // Once we freeze it we can merge from it.
  options.Freeze();
  EXPECT_TRUE(options.MergeOK());
  null_thread_system.set_current_thread(5);
  EXPECT_TRUE(options.MergeOK());
#endif
}

TEST_F(RewriteOptionsTest, ParseAndSetDeprecatedOptionFromName1) {
  GoogleString msg;
  NullMessageHandler handler;

  // 'ImageWebpRecompressionQuality' is replaced by 'WebpRecompressionQuality'.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("ImageWebpRecompressionQuality",
                                                "12", &msg, &handler));
  EXPECT_EQ(12, options_.ImageWebpQuality());

  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("WebpRecompressionQuality",
                                                "23", &msg, &handler));
  EXPECT_EQ(23, options_.ImageWebpQuality());

  // 'ImageWebpRecompressionQualityForSmallScreens' is replaced by
  // 'WebpRecompressionQualityForSmallScreens'.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1(
                "ImageWebpRecompressionQualityForSmallScreens", "34", &msg,
                &handler));
  EXPECT_EQ(34, options_.ImageWebpQualityForSmallScreen());

  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(
          "WebpRecompressionQualityForSmallScreens", "45", &msg, &handler));
  EXPECT_EQ(45, options_.ImageWebpQualityForSmallScreen());
}

TEST_F(RewriteOptionsTest, BandwidthMode) {
  std::unique_ptr<RewriteOptions> vhost_options(
      new RewriteOptions(&thread_system_));
  vhost_options->SetRewriteLevel(RewriteOptions::kOptimizeForBandwidth);
  EXPECT_FALSE(vhost_options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kConvertGifToPng));
  EXPECT_TRUE(
      vhost_options->Enabled(RewriteOptions::kConvertJpegToProgressive));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kConvertJpegToWebp));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kConvertPngToJpeg));
  // The retired in_place_optimize_for_browser filter is no longer part of
  // the OptimizeForBandwidth level.
  EXPECT_FALSE(
      vhost_options->Enabled(RewriteOptions::kInPlaceOptimizeForBrowser));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kJpegSubsampling));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kRecompressPng));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kRecompressWebp));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(
      vhost_options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kRewriteJavascriptInline));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kStripImageColorProfile));
  EXPECT_TRUE(vhost_options->Enabled(RewriteOptions::kStripImageMetaData));
  EXPECT_FALSE(
      vhost_options->Enabled(RewriteOptions::kInPlaceOptimizeForBrowser));
  EXPECT_TRUE(vhost_options->in_place_rewriting_enabled());
  EXPECT_TRUE(vhost_options->css_preserve_urls());
  EXPECT_TRUE(vhost_options->image_preserve_urls());
  EXPECT_TRUE(vhost_options->js_preserve_urls());

  // We use preemptive rewrites so that there's a chance that a first or
  // second view will yield optimized resources.
  EXPECT_TRUE(vhost_options->in_place_preemptive_rewrite_css());
  EXPECT_TRUE(vhost_options->in_place_preemptive_rewrite_css_images());
  EXPECT_TRUE(vhost_options->in_place_preemptive_rewrite_images());
  EXPECT_TRUE(vhost_options->in_place_preemptive_rewrite_javascript());

  // Now override a bandwidth-option.  Let's say it's OK to mutate
  // CSS urls.
  vhost_options->set_css_preserve_urls(false);
  EXPECT_FALSE(vhost_options->css_preserve_urls());

  // JS and Image URLs must still be preserved.
  EXPECT_TRUE(vhost_options->image_preserve_urls());
  EXPECT_TRUE(vhost_options->js_preserve_urls());

  // Now merge with an options-set with Core enabled many of these answers
  // change.
  std::unique_ptr<RewriteOptions> core =
      std::make_unique<RewriteOptions>(&thread_system_);
  std::unique_ptr<RewriteOptions> vhost_core =
      std::make_unique<RewriteOptions>(&thread_system_);
  core->SetRewriteLevel(RewriteOptions::kCoreFilters);

  vhost_core->Merge(*vhost_options);
  vhost_core->Merge(*core);

  EXPECT_TRUE(vhost_core->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(vhost_core->Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_TRUE(vhost_core->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(vhost_core->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(vhost_core->Enabled(RewriteOptions::kRewriteJavascriptInline));
  EXPECT_FALSE(vhost_core->Enabled(RewriteOptions::kInPlaceOptimizeForBrowser));
  EXPECT_TRUE(vhost_core->in_place_rewriting_enabled());
  EXPECT_FALSE(vhost_core->css_preserve_urls());
  EXPECT_FALSE(vhost_core->image_preserve_urls());
  EXPECT_FALSE(vhost_core->js_preserve_urls());

  // Finally, merge in another option-set that is bandwidth-only.  We'll
  // revert back to the bandwidth-behavior, but we will inherit the override
  // for CSS preservation we made.
  std::unique_ptr<RewriteOptions> bandwidth(
      new RewriteOptions(&thread_system_));
  bandwidth->SetRewriteLevel(RewriteOptions::kOptimizeForBandwidth);
  MergeOptions(*vhost_core, *bandwidth);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kRewriteJavascriptInline));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInPlaceOptimizeForBrowser));
  EXPECT_TRUE(options_.in_place_rewriting_enabled());
  EXPECT_FALSE(options_.css_preserve_urls());
  EXPECT_TRUE(options_.image_preserve_urls());
  EXPECT_TRUE(options_.js_preserve_urls());
}

TEST_F(RewriteOptionsTest, BandwidthOverride) {
  options_.SetRewriteLevel(RewriteOptions::kOptimizeForBandwidth);
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineCss));
  options_.EnableFilter(RewriteOptions::kCombineCss);
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineCss));

  // Now test it the other way around.
  RewriteOptions other_way(&thread_system_);
  other_way.SetRewriteLevel(RewriteOptions::kOptimizeForBandwidth);
  other_way.ComputeSignature();
  EXPECT_FALSE(other_way.Enabled(RewriteOptions::kCombineCss));
  other_way.ClearSignatureForTesting();
  other_way.EnableFilter(RewriteOptions::kCombineCss);
  other_way.ComputeSignature();
  EXPECT_TRUE(other_way.Enabled(RewriteOptions::kCombineCss));
}

TEST_F(RewriteOptionsTest, PreserveOverridesCoreCss) {
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.set_css_preserve_urls(true);
  options_.ComputeSignature();
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineGoogleFontCss));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineImportToLink));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kLeftTrimUrls));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kOutlineCss));
}

TEST_F(RewriteOptionsTest, ExplicitCssFiltersOverridePreserve) {
  options_.set_css_preserve_urls(true);
  options_.ClearSignatureForTesting();
  options_.EnableFilter(RewriteOptions::kCombineCss);
  options_.EnableFilter(RewriteOptions::kExtendCacheCss);
  options_.EnableFilter(RewriteOptions::kInlineCss);
  options_.EnableFilter(RewriteOptions::kInlineGoogleFontCss);
  options_.EnableFilter(RewriteOptions::kInlineImportToLink);
  options_.EnableFilter(RewriteOptions::kLeftTrimUrls);
  options_.EnableFilter(RewriteOptions::kOutlineCss);
  options_.ComputeSignature();

  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineGoogleFontCss));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineImportToLink));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kLeftTrimUrls));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kOutlineCss));
}

TEST_F(RewriteOptionsTest, PreserveOverridesCoreImages) {
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.set_image_preserve_urls(true);
  options_.ComputeSignature();
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDelayImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kLazyloadImages));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kResizeImages));
  EXPECT_FALSE(
      options_.Enabled(RewriteOptions::kResizeToRenderedImageDimensions));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kSpriteImages));
}

TEST_F(RewriteOptionsTest, ExplicitImageFiltersOverridePreserve) {
  options_.set_image_preserve_urls(true);
  options_.EnableFilter(RewriteOptions::kDelayImages);
  options_.EnableFilter(RewriteOptions::kExtendCacheImages);
  options_.EnableFilter(RewriteOptions::kInlineImages);
  options_.EnableFilter(RewriteOptions::kLazyloadImages);
  options_.EnableFilter(RewriteOptions::kResizeImages);
  options_.EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  options_.EnableFilter(RewriteOptions::kSpriteImages);
  options_.ComputeSignature();

  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDelayImages));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheImages));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineImages));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kLazyloadImages));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kResizeImages));
  EXPECT_TRUE(
      options_.Enabled(RewriteOptions::kResizeToRenderedImageDimensions));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kSpriteImages));
}

TEST_F(RewriteOptionsTest, PreserveOverridesCoreJavaScript) {
  options_.SetRewriteLevel(RewriteOptions::kCoreFilters);
  options_.set_js_preserve_urls(true);
  options_.ComputeSignature();
  EXPECT_FALSE(
      options_.Enabled(RewriteOptions::kCanonicalizeJavascriptLibraries));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kCombineJavascript));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheScripts));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kInlineJavascript));
  EXPECT_FALSE(options_.Enabled(RewriteOptions::kOutlineJavascript));
}

TEST_F(RewriteOptionsTest, ExplicitJavaScriptFiltersOverridesPreserve) {
  options_.EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  options_.EnableFilter(RewriteOptions::kCombineJavascript);
  options_.EnableFilter(RewriteOptions::kDeferJavascript);
  options_.EnableFilter(RewriteOptions::kExtendCacheScripts);
  options_.EnableFilter(RewriteOptions::kInlineJavascript);
  options_.EnableFilter(RewriteOptions::kOutlineJavascript);
  options_.set_js_preserve_urls(true);
  options_.ComputeSignature();

  EXPECT_TRUE(
      options_.Enabled(RewriteOptions::kCanonicalizeJavascriptLibraries));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kCombineJavascript));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kDeferJavascript));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kExtendCacheScripts));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineJavascript));
  EXPECT_TRUE(options_.Enabled(RewriteOptions::kOutlineJavascript));
}

TEST_F(RewriteOptionsTest, ExtendCacheScriptsOverridesPreserve) {
  RewriteOptions global_options(&thread_system_);
  global_options.set_js_preserve_urls(true);
  global_options.SetRewriteLevel(RewriteOptions::kCoreFilters);
  global_options.ComputeSignature();
  EXPECT_FALSE(global_options.Enabled(RewriteOptions::kInlineJavascript));

  RewriteOptions vhost_options(&thread_system_);
  vhost_options.EnableFilter(RewriteOptions::kExtendCacheScripts);
  MergeOptions(global_options, vhost_options);
  options_.ComputeSignature();

  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineJavascript));
  EXPECT_FALSE(options_.js_preserve_urls());
}

TEST_F(RewriteOptionsTest, ExtendCacheImagesOverridesPreserve) {
  RewriteOptions global_options(&thread_system_);
  global_options.set_image_preserve_urls(true);
  global_options.SetRewriteLevel(RewriteOptions::kCoreFilters);
  global_options.ComputeSignature();
  EXPECT_FALSE(global_options.Enabled(RewriteOptions::kInlineImages));

  RewriteOptions vhost_options(&thread_system_);
  vhost_options.EnableFilter(RewriteOptions::kExtendCacheImages);
  MergeOptions(global_options, vhost_options);
  options_.ComputeSignature();

  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineImages));
  EXPECT_FALSE(options_.image_preserve_urls());
}

TEST_F(RewriteOptionsTest, ExtendCacheStylesOverridesPreserve) {
  RewriteOptions global_options(&thread_system_);
  global_options.set_css_preserve_urls(true);
  global_options.SetRewriteLevel(RewriteOptions::kCoreFilters);
  global_options.ComputeSignature();
  EXPECT_FALSE(global_options.Enabled(RewriteOptions::kInlineCss));

  RewriteOptions vhost_options(&thread_system_);
  vhost_options.EnableFilter(RewriteOptions::kExtendCacheCss);
  MergeOptions(global_options, vhost_options);
  options_.ComputeSignature();

  EXPECT_TRUE(options_.Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(options_.css_preserve_urls());
}

TEST_F(RewriteOptionsTest, PreserveOverridesExplicitFiltersScripts) {
  RewriteOptions global_options(&thread_system_);
  global_options.EnableFilter(RewriteOptions::kExtendCacheScripts);
  global_options.ComputeSignature();

  RewriteOptions vhost_options(&thread_system_);
  vhost_options.set_js_preserve_urls(true);
  MergeOptions(global_options, vhost_options);
  options_.ComputeSignature();

  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheScripts));
  EXPECT_TRUE(options_.js_preserve_urls());
}

TEST_F(RewriteOptionsTest, PreserveOverridesExplicitFiltersImages) {
  RewriteOptions global_options(&thread_system_);
  global_options.EnableFilter(RewriteOptions::kExtendCacheImages);
  global_options.ComputeSignature();

  RewriteOptions vhost_options(&thread_system_);
  vhost_options.set_image_preserve_urls(true);
  MergeOptions(global_options, vhost_options);
  options_.ComputeSignature();

  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheImages));
  EXPECT_TRUE(options_.image_preserve_urls());
}

TEST_F(RewriteOptionsTest, PreserveOverridesExplicitFiltersStyles) {
  RewriteOptions global_options(&thread_system_);
  global_options.EnableFilter(RewriteOptions::kExtendCacheCss);
  global_options.ComputeSignature();

  RewriteOptions vhost_options(&thread_system_);
  vhost_options.set_css_preserve_urls(true);
  MergeOptions(global_options, vhost_options);
  options_.ComputeSignature();

  EXPECT_FALSE(options_.Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options_.css_preserve_urls());
}

TEST_F(RewriteOptionsTest, MergeInlineResourcesWithoutExplicitAuthorization) {
  // Different variations of "off" and no-value in global and local options.
  VerifyInlineUnauthorizedResourceTypeMerges("off", "", false, false);
  VerifyInlineUnauthorizedResourceTypeMerges("off", "off", false, false);
  VerifyInlineUnauthorizedResourceTypeMerges("", "off", false, false);
  VerifyInlineUnauthorizedResourceTypeMerges("", "", false, false);

  // Local has "script", and global has effective "off".
  VerifyInlineUnauthorizedResourceTypeMerges("off", "script", true, false);
  VerifyInlineUnauthorizedResourceTypeMerges("", "script", true, false);

  // Local has no-value and global has "script".
  VerifyInlineUnauthorizedResourceTypeMerges("script", "", true, false);

  // Local has "off" and global has "script".
  VerifyInlineUnauthorizedResourceTypeMerges("script", "off", false, false);

  // Merging of script, stylesheet.
  VerifyInlineUnauthorizedResourceTypeMerges("script", "stylesheet", false,
                                             true);
  VerifyInlineUnauthorizedResourceTypeMerges("script", "script,stylesheet",
                                             true, true);
  VerifyInlineUnauthorizedResourceTypeMerges("script,stylesheet", "stylesheet",
                                             false, true);
  VerifyInlineUnauthorizedResourceTypeMerges("script,stylesheet", "", true,
                                             true);
}

TEST_F(RewriteOptionsTest, OptionsToString) {
  options_.SetRewriteLevel(RewriteOptions::kPassThrough);
  options_.UpdateCacheInvalidationTimestampMs(MockTimer::kApr_5_2010_ms);
  options_.EnableFilter(RewriteOptions::kSpriteImages);
  options_.set_inline_only_critical_images(true);
  RewriteOptions::ResourceCategorySet resources;
  resources.insert(semantic_type::kImage);
  resources.insert(semantic_type::kScript);
  options_.set_inline_unauthorized_resource_types(resources);
  options_.set_lazyload_images_blank_url("1.gif");
  NullMessageHandler handler;
  options_.WriteableDomainLawyer()->AddOriginDomainMapping(
      "origin.com", "from.com", "host.com", &handler);

  // These two options must be set to override settings established in
  // RewriteOptions' constructor when running on valgrind, otherwise
  // we'll see different results from OptionsForString.
  options_.set_rewrite_deadline_ms(100);
  options_.set_in_place_rewrite_deadline_ms(200);

  EXPECT_STREQ(
      StrCat("Version: ", IntegerToString(RewriteOptions::kOptionsVersion),
             ": on\n"
             "\n"
             "Filters\n"
             "hw\tFlushes html\n"  // TODO(jmarantz): remove from base config?
             "is\tSprite Images\n"
             "\n"
             "Options\n"
             "  InlineOnlyCriticalImages (ioci)                      True\n"
             "  InlineResourcesWithoutExplicitAuthorization (irwea)  "
             "Image,Script\n"
             "  InPlaceRewriteDeadlineMs (iprdm)                     200\n"
             "  LazyloadImagesBlankUrl (llbu)                        1.gif\n"
             "  RewriteDeadlinePerFlushMs (rdm)                      100\n"
             "  RewriteLevel (l)                                     Pass "
             "Through\n"
             "\n"
             "Domain Lawyer\n"
             "  http://from.com/ Auth OriginDomain:http://origin.com/ "
             "HostHeader:host.com\n"
             "  http://origin.com/\n"
             "\n"
             "Invalidation Timestamp: Mon, 05 Apr 2010 18:51:26 GMT "
             "(1270493486000)\n"),
      options_.OptionsToString());
}

// Regression test for the SRWLock-recursive-acquisition defect that caused
// /pagespeed_admin/config to RST under AppVerifier's SRWLock provider on
// Windows.
//
// The defect: OptionsToString() took a shared lock on cache_purge_mutex_,
// then called has_cache_invalidation_timestamp_ms() and
// cache_invalidation_timestamp(), both of which reacquire the same lock
// shared. Windows SRWLocks are NOT recursive — AppVerifier raises
// STATUS_BREAKPOINT, which on the runner gets swallowed and abandons the
// response.
//
// This test uses a RWLock that bans recursive shared acquisition and
// invokes the call sites that historically recursed. Pre-fix: this test
// fails with a fatal log. Post-fix: clean OptionsToString() run.
namespace {

// RWLock that detects recursive shared/exclusive acquisition by the same
// thread — mirrors the contract of Windows SRWLock that AppVerifier
// enforces. Backed by a non-recursive primitive.
class NonRecursiveRWLock : public ThreadSystem::RWLock {
 public:
  NonRecursiveRWLock() = default;
  ~NonRecursiveRWLock() override = default;

  bool TryLock() override {
    if (writer_held_.load() || readers_.load() > 0) return false;
    writer_held_.store(true);
    return true;
  }
  void Lock() override {
    // Detect recursion: writer can't already be held.
    CHECK(!writer_held_.load())
        << "Recursive exclusive lock acquisition (SRWLock would deadlock)";
    writer_held_.store(true);
  }
  void Unlock() override { writer_held_.store(false); }
  bool ReaderTryLock() override {
    if (writer_held_.load()) return false;
    readers_.fetch_add(1);
    return true;
  }
  void ReaderLock() override {
    // Detect recursion: same-thread shared-while-shared is the AppVerifier
    // SRWLock violation. We approximate by tracking total readers; since
    // the rewrite_options unit test is single-threaded, any reader count >
    // 0 here means recursion.
    CHECK_EQ(0, readers_.load())
        << "Recursive shared lock acquisition (SRWLock would deadlock under "
           "AppVerifier; this was the /pagespeed_admin/config defect)";
    readers_.fetch_add(1);
  }
  void ReaderUnlock() override { readers_.fetch_sub(1); }
  void DCheckLocked() override { CHECK(writer_held_.load()); }
  void DCheckReaderLocked() override {
    CHECK(writer_held_.load() || readers_.load() > 0);
  }

 private:
  std::atomic<bool> writer_held_{false};
  std::atomic<int> readers_{0};
};

}  // namespace

TEST_F(RewriteOptionsTest, OptionsToStringDoesNotRecursivelyAcquireSharedLock) {
  // Install a non-recursive RWLock on cache_purge_mutex_, simulating
  // WinRWLock's (Windows SRWLock) non-reentrant semantics.
  options_.set_cache_invalidation_timestamp_mutex(new NonRecursiveRWLock());

  // Establish a cache-invalidation timestamp so the "Invalidation Timestamp:"
  // branch of OptionsToString — the one that historically recursed — runs.
  EXPECT_TRUE(
      options_.UpdateCacheInvalidationTimestampMs(MockTimer::kApr_5_2010_ms));

  // Pre-fix: this CHECK-fails inside OptionsToString() because the block at
  // rewrite_options.cc:3303 acquired the lock shared and then called
  // has_cache_invalidation_timestamp_ms() / cache_invalidation_timestamp()
  // which each re-acquired shared.
  GoogleString output = options_.OptionsToString();
  EXPECT_NE(GoogleString::npos, output.find("Invalidation Timestamp:"));
}

// Mode-tracking RWLock that records every acquisition mode. Used to assert
// that ComputeSignature() — which writes `signature_` — acquires the
// cache_purge_mutex_ as EXCLUSIVE, not shared. Holding a shared lock while
// writing was the upstream-PageSpeed lock-discipline defect previously
// annotated as SHARED_LOCKS_REQUIRED; it races concurrent writers on
// `signature_` even when the platform-specific verifier instrumentation
// doesn't directly flag it.
namespace {

class ModeTrackingRWLock : public ThreadSystem::RWLock {
 public:
  enum class Mode : std::uint8_t { kIdle, kShared, kExclusive };

  ModeTrackingRWLock() = default;
  ~ModeTrackingRWLock() override = default;

  // Tracks every acquisition (most recent wins).
  Mode last_mode() const { return last_mode_.load(); }
  int exclusive_acquisitions() const { return exclusive_count_.load(); }
  int shared_acquisitions() const { return shared_count_.load(); }

  bool TryLock() override {
    if (active_mode_.load() != Mode::kIdle) return false;
    active_mode_.store(Mode::kExclusive);
    last_mode_.store(Mode::kExclusive);
    exclusive_count_.fetch_add(1);
    return true;
  }
  void Lock() override {
    CHECK_EQ(static_cast<int>(Mode::kIdle),
             static_cast<int>(active_mode_.load()))
        << "Recursive lock acquisition (SRWLock would deadlock)";
    active_mode_.store(Mode::kExclusive);
    last_mode_.store(Mode::kExclusive);
    exclusive_count_.fetch_add(1);
  }
  void Unlock() override {
    CHECK_EQ(static_cast<int>(Mode::kExclusive),
             static_cast<int>(active_mode_.load()));
    active_mode_.store(Mode::kIdle);
  }
  bool ReaderTryLock() override {
    if (active_mode_.load() == Mode::kExclusive) return false;
    active_mode_.store(Mode::kShared);
    last_mode_.store(Mode::kShared);
    shared_count_.fetch_add(1);
    return true;
  }
  void ReaderLock() override {
    CHECK_NE(static_cast<int>(Mode::kExclusive),
             static_cast<int>(active_mode_.load()))
        << "Cannot acquire shared while exclusive held (would deadlock)";
    active_mode_.store(Mode::kShared);
    last_mode_.store(Mode::kShared);
    shared_count_.fetch_add(1);
  }
  void ReaderUnlock() override {
    CHECK_EQ(static_cast<int>(Mode::kShared),
             static_cast<int>(active_mode_.load()));
    active_mode_.store(Mode::kIdle);
  }
  void DCheckLocked() override {
    CHECK_NE(static_cast<int>(Mode::kIdle),
             static_cast<int>(active_mode_.load()));
  }
  void DCheckReaderLocked() override {
    CHECK_NE(static_cast<int>(Mode::kIdle),
             static_cast<int>(active_mode_.load()));
  }

 private:
  std::atomic<Mode> active_mode_{Mode::kIdle};
  std::atomic<Mode> last_mode_{Mode::kIdle};
  std::atomic<int> exclusive_count_{0};
  std::atomic<int> shared_count_{0};
};

}  // namespace

TEST_F(RewriteOptionsTest, ComputeSignatureAcquiresLockExclusive) {
  // ComputeSignature() writes `signature_` (via ComputeSignatureLockHeld()).
  // Pre-fix it acquired cache_purge_mutex_ as ScopedReader (shared), which
  // races writers on `signature_` under multi-threaded use — the upstream-
  // PageSpeed lock-discipline defect this guard exists to keep out.
  ModeTrackingRWLock* lock = new ModeTrackingRWLock();
  options_.set_cache_invalidation_timestamp_mutex(lock);

  options_.ComputeSignature();

  // Post-fix: signature was computed under exclusive lock.
  EXPECT_EQ(static_cast<int>(ModeTrackingRWLock::Mode::kExclusive),
            static_cast<int>(lock->last_mode()))
      << "ComputeSignature must acquire cache_purge_mutex_ exclusive; "
         "writing `signature_` under a shared lock races writers and trips "
         "Windows AppVerifier.";
  EXPECT_GE(lock->exclusive_acquisitions(), 1)
      << "ComputeSignature acquired the lock zero times as exclusive — "
         "still using ScopedReader (shared)?";
}

// The source of a merge may be the options of the whole server, which every
// request that needs its own copy reads at the same time.
TEST_F(RewriteOptionsTest, MergeOnlyReadsTheSourcesPurgeSet) {
  RewriteOptions source(&thread_system_);
  source.PurgeUrl("http://example.com/a.css", 10);
  ModeTrackingRWLock* source_lock = new ModeTrackingRWLock();
  source.set_cache_invalidation_timestamp_mutex(source_lock);

  options_.Merge(source);

  EXPECT_EQ(0, source_lock->exclusive_acquisitions());
  EXPECT_LE(1, source_lock->shared_acquisitions());
  EXPECT_FALSE(options_.IsUrlCacheValid("http://example.com/a.css", 9, true));
  EXPECT_TRUE(options_.IsUrlCacheValid("http://example.com/a.css", 11, true));
}

TEST_F(RewriteOptionsTest, ColorUtilTest) {
  RewriteOptions::Color out;
  EXPECT_FALSE(RewriteOptions::ParseFromString("", &out));
  EXPECT_FALSE(RewriteOptions::ParseFromString("!123456", &out));
  EXPECT_FALSE(RewriteOptions::ParseFromString("#12345", &out));
  EXPECT_TRUE(RewriteOptions::ParseFromString("#123456", &out));
  EXPECT_EQ(0x12u, out.r);
  EXPECT_EQ(0x34u, out.g);
  EXPECT_EQ(0x56u, out.b);
  EXPECT_TRUE(RewriteOptions::ParseFromString("#ABCDEF", &out));
  EXPECT_EQ(0xabu, out.r);
  EXPECT_EQ(0xcdu, out.g);
  EXPECT_EQ(0xefu, out.b);

  EXPECT_EQ("#abcdef", RewriteOptions::ToString(out));
}

TEST_F(RewriteOptionsTest, OptionsScopeApplications) {
  NullMessageHandler handler;
  GoogleString msg;
  std::unique_ptr<RewriteOptions> new_options(
      new RewriteOptions(&thread_system_));

  // MaxHtmlParseBytes has RewriteOptions::kLegacyProcessScope.
  // Setting this value should work.
  RewriteOptions::OptionSettingResult result =
      new_options->ParseAndSetOptionFromNameWithScope(
          RewriteOptions::kMaxHtmlParseBytes, "44",
          RewriteOptions::kLegacyProcessScope, &msg, &handler);
  EXPECT_EQ("", msg);
  EXPECT_EQ(result, RewriteOptions::kOptionOk);

  // Setting the value with a max_scope of RewriteOptions::kQueryScope should
  // not work.
  result = new_options->ParseAndSetOptionFromNameWithScope(
      RewriteOptions::kMaxHtmlParseBytes, "44", RewriteOptions::kQueryScope,
      &msg, &handler);
  EXPECT_EQ("", msg);
  EXPECT_EQ(result, RewriteOptions::kOptionNameUnknown);
}

// ImageMaxAnimatedFrames bounds the work spent on one animation, so a request
// must not be able to raise or disable it through the query or headers.
TEST_F(RewriteOptionsTest, ImageMaxAnimatedFramesNotSettableFromQuery) {
  NullMessageHandler handler;
  GoogleString msg;
  RewriteOptions options(&thread_system_);
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options.ParseAndSetOptionFromNameWithScope(
                RewriteOptions::kImageMaxAnimatedFrames, "0",
                RewriteOptions::kQueryScope, &msg, &handler));
  EXPECT_EQ(RewriteOptions::kDefaultImageMaxAnimatedFrames,
            options.image_max_animated_frames());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options.ParseAndSetOptionFromNameWithScope(
                RewriteOptions::kImageMaxAnimatedFrames, "50",
                RewriteOptions::kDirectoryScope, &msg, &handler));
  EXPECT_EQ(50, options.image_max_animated_frames());
}

// ImageResizeTargetDensityPercent defaults to 100 (the displayed size) and
// parses as an integer percent.
TEST_F(RewriteOptionsTest, ImageResizeTargetDensityPercent) {
  NullMessageHandler handler;
  GoogleString msg;
  RewriteOptions options(&thread_system_);
  EXPECT_EQ(100, RewriteOptions::kDefaultImageResizeTargetDensityPercent);
  EXPECT_EQ(100, options.image_resize_target_density_percent());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options.ParseAndSetOptionFromName1(
                "ImageResizeTargetDensityPercent", "200", &msg, &handler));
  EXPECT_EQ(200, options.image_resize_target_density_percent());
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options.ParseAndSetOptionFromName1(
                "ImageResizeTargetDensityPercent", "150", &msg, &handler));
  EXPECT_EQ(150, options.image_resize_target_density_percent());
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options.ParseAndSetOptionFromName1(
                "ImageResizeTargetDensityPercent", "2x", &msg, &handler));
  EXPECT_EQ(150, options.image_resize_target_density_percent());
  // Values outside [100,300] are rejected at parse time and leave the
  // setting as it was.
  for (const char* value : {"99", "50", "0", "-100", "301", "1000"}) {
    msg.clear();
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
              options.ParseAndSetOptionFromName1(
                  "ImageResizeTargetDensityPercent", value, &msg, &handler))
        << value;
    EXPECT_NE(GoogleString::npos, msg.find("[100,300]")) << msg;
    EXPECT_EQ(150, options.image_resize_target_density_percent()) << value;
  }
  for (const char* value : {"100", "300"}) {
    EXPECT_EQ(RewriteOptions::kOptionOk,
              options.ParseAndSetOptionFromName1(
                  "ImageResizeTargetDensityPercent", value, &msg, &handler))
        << value;
  }
  EXPECT_EQ(300, options.image_resize_target_density_percent());
}

// How long a fetch with a negative rewrite deadline waits is set in the server
// or virtual-host configuration only: not by a request, an .htaccess file, an
// ExperimentSpec arm or remote configuration, and never above the blocking
// fetch timeout.
TEST_F(RewriteOptionsTest, NegativeDeadlineFetchWaitIsServerScopeOnly) {
  NullMessageHandler handler;
  GoogleString msg;
  const char* const name = RewriteOptions::kNegativeDeadlineFetchWaitMs;
  RewriteOptions options(&thread_system_);
  EXPECT_EQ(1000, RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs);
  EXPECT_EQ(RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs,
            options.negative_deadline_fetch_wait_ms());
  const RewriteOptions::PropertyBase* property =
      RewriteOptions::LookupOptionByName(name);
  ASSERT_TRUE(property != nullptr);
  EXPECT_EQ(RewriteOptions::kServerScope, property->scope());

  // Not from a query or a request header (the same scope as a URL option).
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options.SetOptionFromQuery(name, "60000"));
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options.ParseAndSetOptionFromNameWithScope(
                name, "60000", RewriteOptions::kQueryScope, &msg, &handler));
  // Not from .htaccess or a directory block.
  EXPECT_EQ(
      RewriteOptions::kOptionNameUnknown,
      options.ParseAndSetOptionFromNameWithScope(
          name, "60000", RewriteOptions::kDirectoryScope, &msg, &handler));
  // Not from remote configuration.
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            options.SetOptionFromRemoteConfig(name, "60000"));
  EXPECT_EQ(RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs,
            options.negative_deadline_fetch_wait_ms());

  // Not from an ExperimentSpec arm: the spec that sets it is invalid, and if
  // it is kept all the same, applying the experiment leaves it alone.
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options.ParseAndSetOptionFromName1(
                RewriteOptions::kExperimentSpec,
                "id=1;percent=10;default;options=NegativeDeadlineFetchWaitMs="
                "60000",
                &msg, &handler));
  if (options.GetExperimentSpec(1) != nullptr) {
    options.SetExperimentState(1);
  }
  EXPECT_EQ(RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs,
            options.negative_deadline_fetch_wait_ms());

  // From the server configuration, yes; never more than the blocking fetch
  // timeout, never negative.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options.ParseAndSetOptionFromNameWithScope(
                name, "300", RewriteOptions::kServerScope, &msg, &handler));
  EXPECT_EQ(300, options.negative_deadline_fetch_wait_ms());
  options.set_blocking_fetch_timeout_ms(2000);
  options.set_negative_deadline_fetch_wait_ms(60000);
  EXPECT_EQ(2000, options.negative_deadline_fetch_wait_ms());
  options.set_negative_deadline_fetch_wait_ms(-5);
  EXPECT_EQ(0, options.negative_deadline_fetch_wait_ms());
}

TEST_F(RewriteOptionsTest, ParseFloats) {
  RewriteOptions::ResponsiveDensities densities, expected_densities;

  expected_densities.push_back(2);
  expected_densities.push_back(2.8);
  expected_densities.push_back(3.1);

  EXPECT_TRUE(RewriteOptions::ParseFromString("2, 2.8, 3.1", &densities));
  EXPECT_EQ(expected_densities, densities);
  EXPECT_STREQ("2,2.8,3.1", RewriteOptions::ToString(densities));

  EXPECT_TRUE(RewriteOptions::ParseFromString("2.8, 2, 3.1", &densities));
  EXPECT_EQ(expected_densities, densities);
  EXPECT_STREQ("2,2.8,3.1", RewriteOptions::ToString(densities));

  EXPECT_TRUE(RewriteOptions::ParseFromString("3.1, 2.8, 2", &densities));
  EXPECT_EQ(expected_densities, densities);
  EXPECT_STREQ("2,2.8,3.1", RewriteOptions::ToString(densities));

  EXPECT_TRUE(RewriteOptions::ParseFromString("13", &densities));
  ASSERT_EQ(1, densities.size());
  EXPECT_EQ(13, densities[0]);
  EXPECT_STREQ("13", RewriteOptions::ToString(densities));

  EXPECT_FALSE(RewriteOptions::ParseFromString("", &densities));
  EXPECT_FALSE(RewriteOptions::ParseFromString("Hello", &densities));
  EXPECT_FALSE(RewriteOptions::ParseFromString("1, 2; 3", &densities));
  EXPECT_FALSE(RewriteOptions::ParseFromString("1, 2, 3f", &densities));
  EXPECT_FALSE(RewriteOptions::ParseFromString("1, 2, -5", &densities));
  EXPECT_FALSE(RewriteOptions::ParseFromString("1.2.3", &densities));
  EXPECT_FALSE(RewriteOptions::ParseFromString("1 2 3", &densities));
}

// AllowVaryOn is retired.  It stays registered so that an existing
// configuration file still loads, but any value is accepted and ignored.
TEST_F(RewriteOptionsTest, AllowVaryOnIsAcceptedAndIgnored) {
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(RewriteOptions::kAllowVaryOn, "Auto"));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(RewriteOptions::kAllowVaryOn, "None"));
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(RewriteOptions::kAllowVaryOn,
                                       "Accept,User-Agent"));
  // Even values the old parser rejected must not fail a config load now.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(RewriteOptions::kAllowVaryOn,
                                       "Content-Length"));
}

// The retired AllowVaryOn and PrivateNotVaryForIE directives must not
// contribute to the options signature: their values are never read, so a
// config (or request) carrying them -- with any value at all -- must land on
// exactly the same metadata-cache partition as a default config.  Before this
// exclusion, any value of the ignored AllowVaryOn string minted a fresh
// signature, fragmenting the metadata cache.
TEST_F(RewriteOptionsTest, RetiredVaryDirectivesNotInSignature) {
  RewriteOptions defaults(&thread_system_);
  defaults.ComputeSignature();
  const GoogleString default_signature = defaults.signature();

  options_.ClearSignatureForTesting();
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(RewriteOptions::kAllowVaryOn,
                                       "some-junk-value"));
  // A non-default value for the retired boolean, likewise.
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      options_.SetOptionFromName(RewriteOptions::kPrivateNotVaryForIE, "off"));
  options_.ComputeSignature();
  EXPECT_EQ(GoogleString::npos, options_.signature().find("avo"))
      << options_.signature();
  EXPECT_EQ(GoogleString::npos, options_.signature().find("pnvie"))
      << options_.signature();
  EXPECT_STREQ(default_signature, options_.signature());
}

TEST_F(RewriteOptionsTest, MergeAllowDisallow) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.Disallow("*");
  EXPECT_FALSE(one.IsAllowed("foobar"));
  EXPECT_FALSE(one.IsAllowed("bar"));
  two.Allow("foo*");
  EXPECT_TRUE(two.IsAllowed("foobar"));
  EXPECT_TRUE(two.IsAllowed("bar"));
  MergeOptions(one, two);
  EXPECT_TRUE(options_.IsAllowed("foobar"));
  EXPECT_FALSE(options_.IsAllowed("bar"));
}

TEST_F(RewriteOptionsTest, MergeAllowDisallowStar) {
  RewriteOptions one(&thread_system_), two(&thread_system_);
  one.Disallow("*");
  EXPECT_FALSE(one.IsAllowed("foo"));
  two.Allow("*");
  EXPECT_TRUE(two.IsAllowed("foo"));
  MergeOptions(one, two);
  EXPECT_TRUE(options_.IsAllowed("foo"));
}

TEST_F(RewriteOptionsTest, ImageQualitiesOverride) {
  options_.set_image_recompress_quality(1);

  options_.set_image_webp_recompress_quality(20);
  options_.set_image_webp_recompress_quality_for_small_screens(30);
  options_.set_image_webp_quality_for_save_data(40);
  options_.set_image_webp_animated_recompress_quality(50);

  options_.set_image_jpeg_recompress_quality(21);
  options_.set_image_jpeg_recompress_quality_for_small_screens(31);
  options_.set_image_jpeg_quality_for_save_data(41);
  options_.set_image_jpeg_num_progressive_scans(5);
  options_.set_image_jpeg_num_progressive_scans_for_small_screens(3);

  CHECK_EQ(20, options_.ImageWebpQuality());
  CHECK_EQ(30, options_.ImageWebpQualityForSmallScreen());
  CHECK_EQ(40, options_.ImageWebpQualityForSaveData());
  CHECK_EQ(50, options_.ImageWebpAnimatedQuality());
  CHECK_EQ(21, options_.ImageJpegQuality());
  CHECK_EQ(31, options_.ImageJpegQualityForSmallScreen());
  CHECK_EQ(41, options_.ImageJpegQualityForSaveData());
  CHECK_EQ(5, options_.image_jpeg_num_progressive_scans());
  CHECK_EQ(3, options_.ImageJpegNumProgressiveScansForSmallScreen());

  EXPECT_TRUE(options_.HasValidSmallScreenQualities());
  EXPECT_TRUE(options_.HasValidSaveDataQualities());
}

TEST_F(RewriteOptionsTest, ImageQualitiesSubEqualToBase) {
  options_.set_image_recompress_quality(1);

  options_.set_image_webp_recompress_quality(20);
  options_.set_image_webp_recompress_quality_for_small_screens(20);
  options_.set_image_webp_quality_for_save_data(20);
  options_.set_image_webp_animated_recompress_quality(20);

  options_.set_image_jpeg_recompress_quality(21);
  options_.set_image_jpeg_recompress_quality_for_small_screens(21);
  options_.set_image_jpeg_quality_for_save_data(21);
  options_.set_image_jpeg_num_progressive_scans(5);
  options_.set_image_jpeg_num_progressive_scans_for_small_screens(5);

  CHECK_EQ(20, options_.ImageWebpQuality());
  CHECK_EQ(20, options_.ImageWebpQualityForSmallScreen());
  CHECK_EQ(20, options_.ImageWebpQualityForSaveData());
  CHECK_EQ(20, options_.ImageWebpAnimatedQuality());
  CHECK_EQ(21, options_.ImageJpegQuality());
  CHECK_EQ(21, options_.ImageJpegQualityForSmallScreen());
  CHECK_EQ(21, options_.ImageJpegQualityForSaveData());
  CHECK_EQ(5, options_.image_jpeg_num_progressive_scans());
  CHECK_EQ(5, options_.ImageJpegNumProgressiveScansForSmallScreen());

  EXPECT_FALSE(options_.HasValidSmallScreenQualities());
  EXPECT_FALSE(options_.HasValidSaveDataQualities());
}

TEST_F(RewriteOptionsTest, ImageQualitiesSubInheritFromBase) {
  options_.set_image_recompress_quality(1);

  options_.set_image_webp_recompress_quality(-1);
  options_.set_image_webp_recompress_quality_for_small_screens(-1);
  options_.set_image_webp_quality_for_save_data(-1);
  options_.set_image_webp_animated_recompress_quality(-1);

  options_.set_image_jpeg_recompress_quality(-1);
  options_.set_image_jpeg_recompress_quality_for_small_screens(-1);
  options_.set_image_jpeg_quality_for_save_data(-1);
  options_.set_image_jpeg_num_progressive_scans(5);
  options_.set_image_jpeg_num_progressive_scans_for_small_screens(-1);

  CHECK_EQ(1, options_.ImageWebpQuality());
  CHECK_EQ(1, options_.ImageWebpQualityForSmallScreen());
  CHECK_EQ(1, options_.ImageWebpQualityForSaveData());
  CHECK_EQ(1, options_.ImageWebpAnimatedQuality());
  CHECK_EQ(1, options_.ImageJpegQuality());
  CHECK_EQ(1, options_.ImageJpegQualityForSmallScreen());
  CHECK_EQ(1, options_.ImageJpegQualityForSaveData());
  CHECK_EQ(5, options_.image_jpeg_num_progressive_scans());
  CHECK_EQ(5, options_.ImageJpegNumProgressiveScansForSmallScreen());

  EXPECT_FALSE(options_.HasValidSmallScreenQualities());
  EXPECT_FALSE(options_.HasValidSaveDataQualities());
}

TEST_F(RewriteOptionsTest, ImageQualitiesAllDisabled) {
  options_.set_image_recompress_quality(-1);

  options_.set_image_webp_recompress_quality(-1);
  options_.set_image_webp_recompress_quality_for_small_screens(-1);
  options_.set_image_webp_quality_for_save_data(-1);
  options_.set_image_webp_animated_recompress_quality(-1);

  options_.set_image_jpeg_recompress_quality(-1);
  options_.set_image_jpeg_recompress_quality_for_small_screens(-1);
  options_.set_image_jpeg_quality_for_save_data(-1);

  CHECK_EQ(-1, options_.ImageWebpQuality());
  CHECK_EQ(-1, options_.ImageWebpQualityForSmallScreen());
  CHECK_EQ(-1, options_.ImageWebpQualityForSaveData());
  CHECK_EQ(-1, options_.ImageWebpAnimatedQuality());
  CHECK_EQ(-1, options_.ImageJpegQuality());
  CHECK_EQ(-1, options_.ImageJpegQualityForSmallScreen());
  CHECK_EQ(-1, options_.ImageJpegQualityForSaveData());

  EXPECT_FALSE(options_.HasValidSmallScreenQualities());
  EXPECT_FALSE(options_.HasValidSaveDataQualities());
}

// Save-Data image qualities are used whenever they are configured; there is no
// longer a separate opt-in for varying on the header, because the Save-Data
// variant is only ever published under its own rewritten URL.
TEST_F(RewriteOptionsTest, SupportSaveData) {
  options_.set_image_jpeg_quality_for_save_data(-1);
  options_.set_image_webp_quality_for_save_data(-1);
  EXPECT_FALSE(options_.HasValidSaveDataQualities());
  EXPECT_FALSE(options_.SupportSaveData());

  options_.set_image_jpeg_quality_for_save_data(20);
  options_.set_image_webp_quality_for_save_data(30);
  EXPECT_TRUE(options_.HasValidSaveDataQualities());
  EXPECT_TRUE(options_.SupportSaveData());

  // The retired AllowVaryOn directive no longer suppresses it.
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.SetOptionFromName(RewriteOptions::kAllowVaryOn, "None"));
  EXPECT_TRUE(options_.SupportSaveData());
}

// The agent_optimize toggle round-trips and merges.
TEST_F(RewriteOptionsTest, AgentOptimizeOptionRoundTrip) {
  EXPECT_FALSE(options_.agent_optimize());  // OFF by default.
  options_.set_agent_optimize(true);
  EXPECT_TRUE(options_.agent_optimize());

  NullMessageHandler handler;
  GoogleString msg;
  RewriteOptions fresh(&thread_system_);
  EXPECT_EQ(
      RewriteOptions::kOptionOk,
      fresh.ParseAndSetOptionFromName1("AgentOptimize", "on", &msg, &handler));
  EXPECT_TRUE(fresh.agent_optimize());
  EXPECT_TRUE(msg.empty());

  // Merge propagates an explicitly-set value.
  RewriteOptions dest(&thread_system_);
  EXPECT_FALSE(dest.agent_optimize());
  dest.Merge(fresh);
  EXPECT_TRUE(dest.agent_optimize());
}

// Config-parity: 2.0-only render directives are rejected at parse
// time on 1.1 (no headless browser) with a helpful message — one shared
// rejection point, so all four ports error identically.
TEST_F(RewriteOptionsTest, RenderOnlyDirectivesRejectedOn11) {
  NullMessageHandler handler;
  for (const char* name :
       {"AgentMarkdownRender", "AgentRenderTimeout", "AgentRenderAllowHosts"}) {
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
              options_.ParseAndSetOptionFromName1(name, "x", &msg, &handler))
        << name;
    EXPECT_NE(GoogleString::npos, msg.find("optimizer worker"))
        << name << ": " << msg;
  }
  // The real toggle is NOT mistaken for a render-only directive.
  GoogleString ok_msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("AgentOptimize", "on", &ok_msg,
                                                &handler));
}

namespace {

// Reaches set_default_x_header_value (protected), which is how every port
// supplies the product version as the default of XHeaderValue.
class VersionDefaultOptions : public RewriteOptions {
 public:
  explicit VersionDefaultOptions(ThreadSystem* thread_system)
      : RewriteOptions(thread_system) {}
  using RewriteOptions::set_default_x_header_value;
};

}  // namespace

// The PageSpeed response header value: an explicit XHeaderValue wins, then
// the ExposeVersionInHeaders opt-in (the version the port supplied as the
// default), then the generic "on".
TEST_F(RewriteOptionsTest, EffectiveXHeaderValuePrecedence) {
  VersionDefaultOptions probe(&thread_system_);
  probe.set_default_x_header_value("9.8.7");
  NullMessageHandler handler;
  GoogleString msg;

  {  // Default: generic, no version.
    std::unique_ptr<RewriteOptions> o(new RewriteOptions(&thread_system_));
    EXPECT_EQ("on", o->EffectiveXHeaderValue());
  }
  {  // Opt-in: the version.
    std::unique_ptr<RewriteOptions> o(new RewriteOptions(&thread_system_));
    EXPECT_EQ(RewriteOptions::kOptionOk,
              o->ParseAndSetOptionFromName1("ExposeVersionInHeaders", "on",
                                            &msg, &handler));
    EXPECT_EQ("9.8.7", o->EffectiveXHeaderValue());
  }
  {  // Custom value beats the opt-in.
    std::unique_ptr<RewriteOptions> o(new RewriteOptions(&thread_system_));
    o->set_expose_version_in_headers(true);
    o->set_x_header_value("custom");
    EXPECT_EQ("custom", o->EffectiveXHeaderValue());
  }
  {  // Custom value beats the default too.
    std::unique_ptr<RewriteOptions> o(new RewriteOptions(&thread_system_));
    o->set_x_header_value("custom");
    EXPECT_EQ("custom", o->EffectiveXHeaderValue());
  }
  {  // An explicit empty value is a custom value.
    std::unique_ptr<RewriteOptions> o(new RewriteOptions(&thread_system_));
    o->set_expose_version_in_headers(true);
    o->set_x_header_value("");
    EXPECT_EQ("", o->EffectiveXHeaderValue());
  }
  probe.set_default_x_header_value("");
  {  // Opt-in with no version supplied by the port falls back to "on".
    std::unique_ptr<RewriteOptions> o(new RewriteOptions(&thread_system_));
    o->set_expose_version_in_headers(true);
    EXPECT_EQ("on", o->EffectiveXHeaderValue());
  }
}

// Only a response header depends on it, so it stays out of the signature.
TEST_F(RewriteOptionsTest, ExposeVersionInHeadersIsNotInTheSignature) {
  std::unique_ptr<RewriteOptions> with(options_.Clone());
  with->set_expose_version_in_headers(true);
  options_.ComputeSignature();
  with->ComputeSignature();
  EXPECT_EQ(options_.signature(), with->signature());
}

// Server-wide only: the vhost/location scope must reject it.
TEST_F(RewriteOptionsTest, ExposeVersionInHeadersIsProcessScope) {
  const RewriteOptions::PropertyBase* property =
      RewriteOptions::LookupOptionByName("ExposeVersionInHeaders");
  ASSERT_NE(nullptr, property);
  EXPECT_EQ(RewriteOptions::kProcessScopeStrict, property->scope());
  EXPECT_FALSE(options_.expose_version_in_headers());
}

namespace {

// Updates the options' purge set over and over, as a server's purge poll does
// on whichever thread runs it. A small set of URLs, so the purge set never
// evicts (which would raise its global invalidation time).
class PurgeSetUpdater : public ThreadSystem::Thread {
 public:
  static constexpr int kUrls = 100;

  PurgeSetUpdater(ThreadSystem* threads, RewriteOptions* options, int updates)
      : Thread(threads, "purge_set_updater", ThreadSystem::kJoinable),
        options_(options),
        updates_(updates) {}

  static GoogleString Url(int i) {
    return StrCat("http://example.com/", i % kUrls);
  }

  void Run() override {
    for (int i = 0; i < updates_; ++i) {
      CopyOnWrite<PurgeSet> purges(options_->purge_set());
      purges.MakeWriteable()->Put(Url(i), 1000 + i);
      options_->UpdateCachePurgeSet(purges);
    }
  }

 private:
  RewriteOptions* options_;
  const int updates_;
};

}  // namespace

// Request threads clone the server's options and compare a pooled driver's
// options with them while another thread updates their purge set. The update
// unfreezes, modifies and refreezes the options under the purge lock; a
// reader must not see them in between. In CHECK-enabled builds a reader that
// did aborted (the frozen and thread checks in Merge and IsEqual); under TSan
// this also covers the merge's read of the modified flag.
TEST_F(RewriteOptionsTest, ReadWhileAnotherThreadUpdatesThePurgeSet) {
  ThreadSystem* threads = thread_system();
  RewriteOptions server(threads);
  server.set_cache_invalidation_timestamp_mutex(threads->NewRWLock());
  server.ComputeSignature();
  std::unique_ptr<RewriteOptions> pooled(server.Clone());
  pooled->ComputeSignature();

  const int kUpdates = 1000;
  PurgeSetUpdater updater(threads, &server, kUpdates);
  ASSERT_TRUE(updater.Start());
  for (int i = 0; i < kUpdates; ++i) {
    std::unique_ptr<RewriteOptions> request(server.Clone());
    EXPECT_TRUE(request != nullptr);
    pooled->IsEqual(server);
    pooled->IsEqual(server);
  }
  updater.Join();

  // The last update is in: its URL is purged up to its time, a URL never
  // purged is not.
  const int last = kUpdates - 1;
  std::unique_ptr<RewriteOptions> after(server.Clone());
  EXPECT_FALSE(
      after->IsUrlCacheValid(PurgeSetUpdater::Url(last), 1000 + last, true));
  EXPECT_TRUE(after->IsUrlCacheValid(PurgeSetUpdater::Url(last),
                                     1000 + last + 1, true));
  EXPECT_TRUE(after->IsUrlCacheValid("http://example.org/", 1000, true));
}

// Image quality options take -1 (use the default, or the more general quality
// option) or a quality from 0 to 100. Any other value is refused when the
// configuration is read, so it never reaches an encoder.
TEST_F(RewriteOptionsTest, ImageQualityOptionsRefuseOutOfRangeValues) {
  const char* kQualityOptions[] = {
      "ImageRecompressionQuality",
      "JpegRecompressionQuality",
      "JpegRecompressionQualityForSmallScreens",
      "JpegQualityForSaveData",
      "WebpRecompressionQuality",
      "WebpRecompressionQualityForSmallScreens",
      "WebpAnimatedRecompressionQuality",
      "WebpQualityForSaveData",
      "AvifRecompressionQuality",
      "AvifRecompressionQualityForSmallScreens",
      "AvifAnimatedRecompressionQuality",
      "AvifQualityForSaveData",
  };
  NullMessageHandler handler;
  for (const char* name : kQualityOptions) {
    SCOPED_TRACE(name);
    for (const char* value : {"-1", "0", "100"}) {
      GoogleString msg;
      EXPECT_EQ(RewriteOptions::kOptionOk, options_.ParseAndSetOptionFromName1(
                                               name, value, &msg, &handler))
          << value << ": " << msg;
    }
    for (const char* value : {"101", "150", "-2"}) {
      GoogleString msg;
      EXPECT_EQ(
          RewriteOptions::kOptionValueInvalid,
          options_.ParseAndSetOptionFromName1(name, value, &msg, &handler))
          << value;
      EXPECT_NE(GoogleString::npos, msg.find("must be in [-1,100]")) << msg;
      // Nor is it taken from a request.
      EXPECT_NE(RewriteOptions::kOptionOk,
                options_.SetOptionFromQuery(name, value))
          << value;
    }
  }
  // The refused values left the last accepted one in place.
  EXPECT_EQ(100, options_.ImageWebpQuality());
}

}  // namespace net_instaweb

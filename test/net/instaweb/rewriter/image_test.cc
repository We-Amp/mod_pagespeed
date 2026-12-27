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

// Unit tests for Image class used in rewriting.

#include "net/instaweb/rewriter/public/image.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

#include "avif/avif.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/public/image_data_lookup.h"
#include "net/instaweb/rewriter/public/image_url_encoder.h"
#include "pagespeed/kernel/base/base64_util.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/statistics_template.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/data_url.h"
#include "pagespeed/kernel/image/image_util.h"
#include "pagespeed/kernel/image/jpeg_utils.h"
#include "pagespeed/kernel/image/png_optimizer.h"
#include "pagespeed/kernel/image/read_image.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "test/net/instaweb/rewriter/image_test_base.h"
#include "test/net/instaweb/rewriter/image_testing_peer.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/image/jpeg_optimizer_test_helper.h"
#include "test/pagespeed/kernel/image/test_utils.h"

using pagespeed::image_compression::JpegUtils;
using pagespeed::image_compression::kMessagePatternAnimatedGif;
using pagespeed::image_compression::kMessagePatternPixelFormat;
using pagespeed::image_compression::kMessagePatternStats;
using pagespeed::image_compression::kMessagePatternUnexpectedEOF;
using pagespeed::image_compression::kMessagePatternWritingToWebp;
using pagespeed::image_compression::LIBAVIF_LOSSLESS;
using pagespeed::image_compression::LIBAVIF_LOSSY;
using pagespeed::image_compression::PixelFormat;
using pagespeed::image_compression::WEBP_ANIMATED;
using pagespeed::image_compression::WEBP_LOSSLESS;
using pagespeed::image_compression::WEBP_LOSSY;
using pagespeed::image_compression::WEBP_NONE;
using pagespeed_testing::image_compression::GetColorProfileMarker;
using pagespeed_testing::image_compression::GetExifDataMarker;
using pagespeed_testing::image_compression::
    GetJpegNumComponentsAndSamplingFactors;
using pagespeed_testing::image_compression::GetNumScansInJpeg;
using pagespeed_testing::image_compression::IsJpegSegmentPresent;

namespace net_instaweb {
namespace {

const char kProgressiveHeader[] = "\xFF\xC2";
const int kProgressiveHeaderStartIndex = 158;
const char kMessagePatternDataTruncated[] = "*data truncated*";
const char kMessagePatternFailedToCreateWebp[] = "*Failed to create webp*";
const char kMessagePatternFailedToEncodeWebp[] = "*Could not encode webp data*";
const char kMessagePatternNoDimension[] = "*Couldn't find * dimensions*";
const char kMessagePatternTimedOut[] = "*conversion timed out*";
const char kMessagePatternFailedToDecoode[] = "*failed to decode the image*";

class ConversionVarChecker {
 public:
  explicit ConversionVarChecker(Image::CompressionOptions* options)
      : thread_system_(Platform::CreateThreadSystem()),
        simple_stats_(thread_system_.get()) {
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_GIF)
        ->timeout_count = simple_stats_.AddVariable("gif_webp_timeout");
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_GIF)
        ->success_ms = simple_stats_.AddHistogram("gif_webp_success");
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_GIF)
        ->failure_ms = simple_stats_.AddHistogram("gif_webp_failure");

    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->timeout_count = simple_stats_.AddVariable("png_webp_timeout");
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->success_ms = simple_stats_.AddHistogram("png_webp_success");
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->failure_ms = simple_stats_.AddHistogram("png_webp_failure");

    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->timeout_count = simple_stats_.AddVariable("jpeg_webp_timeout");
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->success_ms = simple_stats_.AddHistogram("jpeg_webp_success");
    webp_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->failure_ms = simple_stats_.AddHistogram("jpeg_webp_failure");

    webp_conversion_variables_.Get(Image::ConversionVariables::NONOPAQUE)
        ->timeout_count = simple_stats_.AddVariable("webp_alpha_timeout");
    webp_conversion_variables_.Get(Image::ConversionVariables::NONOPAQUE)
        ->success_ms = simple_stats_.AddHistogram("webp_alpha_success");
    webp_conversion_variables_.Get(Image::ConversionVariables::NONOPAQUE)
        ->failure_ms = simple_stats_.AddHistogram("webp_alpha_failure");

    webp_conversion_variables_.Get(Image::ConversionVariables::OPAQUE)
        ->timeout_count = simple_stats_.AddVariable("webp_opaque_timeout");
    webp_conversion_variables_.Get(Image::ConversionVariables::OPAQUE)
        ->success_ms = simple_stats_.AddHistogram("webp_opaque_success");
    webp_conversion_variables_.Get(Image::ConversionVariables::OPAQUE)
        ->failure_ms = simple_stats_.AddHistogram("webp_opaque_failure");

    webp_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->timeout_count =
        simple_stats_.AddVariable("gif_webp_animated_timeout");
    webp_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->success_ms = simple_stats_.AddHistogram("gif_webp_animated_success");
    webp_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->failure_ms = simple_stats_.AddHistogram("gif_webp_animated_failure");

    options->webp_conversion_variables = &webp_conversion_variables_;

    // AVIF conversion-statistics family.  Same shape as the WebP
    // family above, minus the opaque/alpha buckets, which the AVIF encode
    // funnel has no transparency signal for.
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->timeout_count = simple_stats_.AddVariable("png_avif_timeout");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->success_ms = simple_stats_.AddHistogram("png_avif_success");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->failure_ms = simple_stats_.AddHistogram("png_avif_failure");

    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->timeout_count = simple_stats_.AddVariable("jpeg_avif_timeout");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->success_ms = simple_stats_.AddHistogram("jpeg_avif_success");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->failure_ms = simple_stats_.AddHistogram("jpeg_avif_failure");

    avif_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->timeout_count =
        simple_stats_.AddVariable("gif_avif_animated_timeout");
    avif_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->success_ms = simple_stats_.AddHistogram("gif_avif_animated_success");
    avif_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->failure_ms = simple_stats_.AddHistogram("gif_avif_animated_failure");

    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_AVIF)
        ->timeout_count = simple_stats_.AddVariable("avif_avif_timeout");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_AVIF)
        ->success_ms = simple_stats_.AddHistogram("avif_avif_success");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_AVIF)
        ->failure_ms = simple_stats_.AddHistogram("avif_avif_failure");

    // Budget OVERRUN buckets: an encode that produced a served image but took
    // longer than avif_conversion_timeout_ms allowed.  Distinct from the
    // timeout buckets above, which count conversions that produced nothing.
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_PNG)
        ->overrun_count = simple_stats_.AddVariable("png_avif_overrun");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_JPEG)
        ->overrun_count = simple_stats_.AddVariable("jpeg_avif_overrun");
    avif_conversion_variables_
        .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
        ->overrun_count =
        simple_stats_.AddVariable("gif_avif_animated_overrun");
    avif_conversion_variables_.Get(Image::ConversionVariables::FROM_AVIF)
        ->overrun_count = simple_stats_.AddVariable("avif_avif_overrun");

    options->avif_conversion_variables = &avif_conversion_variables_;
  }

  // AVIF accessors.  Deliberately not folded into Test() above: Test() is
  // called from ~30 WebP tests and its positional signature is already at the
  // limit of readability.
  int64 AvifTimeouts(Image::ConversionVariables::VariableType var_type) {
    return avif_conversion_variables_.Get(var_type)->timeout_count->Get();
  }
  int AvifSuccesses(Image::ConversionVariables::VariableType var_type) {
    return avif_conversion_variables_.Get(var_type)->success_ms->Count();
  }
  int AvifFailures(Image::ConversionVariables::VariableType var_type) {
    return avif_conversion_variables_.Get(var_type)->failure_ms->Count();
  }
  int64 AvifOverruns(Image::ConversionVariables::VariableType var_type) {
    return avif_conversion_variables_.Get(var_type)->overrun_count->Get();
  }

  void Test(int gif_webp_timeout, int gif_webp_success, int gif_webp_failure,

            int png_webp_timeout, int png_webp_success, int png_webp_failure,

            int jpeg_webp_timeout, int jpeg_webp_success, int jpeg_webp_failure,

            int gif_webp_animated_timeout, int gif_webp_animated_success,
            int gif_webp_animated_failure,

            bool opaque) {
    EXPECT_EQ(gif_webp_timeout, webp_conversion_variables_
                                    .Get(Image::ConversionVariables::FROM_GIF)
                                    ->timeout_count->Get());
    EXPECT_EQ(gif_webp_success, webp_conversion_variables_
                                    .Get(Image::ConversionVariables::FROM_GIF)
                                    ->success_ms->Count());
    EXPECT_EQ(gif_webp_failure, webp_conversion_variables_
                                    .Get(Image::ConversionVariables::FROM_GIF)
                                    ->failure_ms->Count());

    EXPECT_EQ(png_webp_timeout, webp_conversion_variables_
                                    .Get(Image::ConversionVariables::FROM_PNG)
                                    ->timeout_count->Get());
    EXPECT_EQ(png_webp_success, webp_conversion_variables_
                                    .Get(Image::ConversionVariables::FROM_PNG)
                                    ->success_ms->Count());
    EXPECT_EQ(png_webp_failure, webp_conversion_variables_
                                    .Get(Image::ConversionVariables::FROM_PNG)
                                    ->failure_ms->Count());

    EXPECT_EQ(jpeg_webp_timeout, webp_conversion_variables_
                                     .Get(Image::ConversionVariables::FROM_JPEG)
                                     ->timeout_count->Get());
    EXPECT_EQ(jpeg_webp_success, webp_conversion_variables_
                                     .Get(Image::ConversionVariables::FROM_JPEG)
                                     ->success_ms->Count());
    EXPECT_EQ(jpeg_webp_failure, webp_conversion_variables_
                                     .Get(Image::ConversionVariables::FROM_JPEG)
                                     ->failure_ms->Count());

    EXPECT_EQ(gif_webp_animated_timeout,
              webp_conversion_variables_
                  .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
                  ->timeout_count->Get());
    EXPECT_EQ(gif_webp_animated_success,
              webp_conversion_variables_
                  .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
                  ->success_ms->Count());
    EXPECT_EQ(gif_webp_animated_failure,
              webp_conversion_variables_
                  .Get(Image::ConversionVariables::FROM_GIF_ANIMATED)
                  ->failure_ms->Count());

    int total_timeout = gif_webp_timeout + png_webp_timeout +
                        jpeg_webp_timeout + gif_webp_animated_timeout;
    int total_success = gif_webp_success + png_webp_success +
                        jpeg_webp_success + gif_webp_animated_success;
    int total_failure = gif_webp_failure + png_webp_failure +
                        jpeg_webp_failure + gif_webp_animated_failure;

    Image::ConversionBySourceVariable* webp_transparency =
        webp_conversion_variables_.Get(
            (opaque ? Image::ConversionVariables::OPAQUE
                    : Image::ConversionVariables::NONOPAQUE));

    EXPECT_EQ(total_timeout, webp_transparency->timeout_count->Get());
    EXPECT_EQ(total_success, webp_transparency->success_ms->Count());
    EXPECT_EQ(total_failure, webp_transparency->failure_ms->Count());
  }

 private:
  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats simple_stats_;
  Image::ConversionVariables webp_conversion_variables_;
  Image::ConversionVariables avif_conversion_variables_;
};

// Counters for the PNG lossy fallback, attached to a CompressionOptions.
class PngLossyFallbackStats {
 public:
  explicit PngLossyFallbackStats(Image::CompressionOptions* options)
      : thread_system_(Platform::CreateThreadSystem()),
        simple_stats_(thread_system_.get()) {
    attempted_ = simple_stats_.AddVariable("png_lossy_fallback_attempted");
    adopted_ = simple_stats_.AddVariable("png_lossy_fallback_adopted");
    rejected_quality_ =
        simple_stats_.AddVariable("png_lossy_fallback_rejected_quality");
    options->png_lossy_fallback_attempted = attempted_;
    options->png_lossy_fallback_adopted = adopted_;
    options->png_lossy_fallback_rejected_quality = rejected_quality_;
  }

  Variable* attempted_var() { return attempted_; }
  int64 attempted() const { return attempted_->Get(); }
  int64 adopted() const { return adopted_->Get(); }
  int64 rejected_quality() const { return rejected_quality_->Get(); }

 private:
  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats simple_stats_;
  Variable* attempted_;
  Variable* adopted_;
  Variable* rejected_quality_;
};

// A timer that stands still until the lossy trial has started (the attempted
// counter moves), then jumps ten seconds on every reading, so the trial and
// only the trial runs past its timeout.
class TrialSlowTimer : public MockTimer {
 public:
  explicit TrialSlowTimer(Variable* attempted)
      : MockTimer(new NullMutex, 0), attempted_(attempted) {}

  int64 NowUs() const override {
    if (attempted_->Get() > 0) {
      const_cast<TrialSlowTimer*>(this)->AdvanceUs(10 * Timer::kSecondUs);
    }
    return MockTimer::NowUs();
  }

 private:
  Variable* attempted_;
};

}  // namespace

class ImageTest : public ImageTestBase {
 public:
  ImageTest() : options_(new Image::CompressionOptions()) {}

 protected:
  void SetUp() override {
    message_handler_.AddPatternToSkipPrinting(kMessagePatternAnimatedGif);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternDataTruncated);
    message_handler_.AddPatternToSkipPrinting(
        kMessagePatternFailedToCreateWebp);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternFailedToDecoode);
    message_handler_.AddPatternToSkipPrinting(
        kMessagePatternFailedToEncodeWebp);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternNoDimension);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternPixelFormat);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternStats);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternTimedOut);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternUnexpectedEOF);
    message_handler_.AddPatternToSkipPrinting(kMessagePatternWritingToWebp);
  }

  GoogleString* GetOutputContents(Image* image) {
    return &(image->output_contents_);
  }

  void WriteToBuffer(const char* contents, GoogleString* str) {
    *str = contents;
  }

  void ExpectEmptyOutput(Image* image) {
    EXPECT_FALSE(image->output_valid_);
    EXPECT_TRUE(image->output_contents_.empty());
  }

  void ExpectContentType(ImageType image_type, Image* image) {
    EXPECT_EQ(image_type, image->image_type_);
  }

  void ExpectDimensions(ImageType image_type, int size, int expected_width,
                        int expected_height, Image* image) {
    EXPECT_EQ(size, image->input_size());
    EXPECT_EQ(image_type, image->image_type());
    ImageDim image_dim;
    image_dim.Clear();
    image->Dimensions(&image_dim);
    EXPECT_TRUE(ImageUrlEncoder::HasValidDimensions(image_dim));
    EXPECT_EQ(expected_width, image_dim.width());
    EXPECT_EQ(expected_height, image_dim.height());
    EXPECT_EQ(
        absl::StrFormat("%dx%dxZZ", image_dim.width(), image_dim.height()),
        EncodeUrlAndDimensions("ZZ", image_dim));
  }

  void CheckInvalid(const GoogleString& name, const GoogleString& contents,
                    ImageType input_type, ImageType output_type,
                    bool progressive) {
    ImagePtr image(ImageFromString(output_type, name, contents, progressive));
    EXPECT_EQ(contents.size(), image->input_size());
    EXPECT_EQ(input_type, image->image_type());
    ImageDim image_dim;
    image_dim.Clear();
    image->Dimensions(&image_dim);
    EXPECT_FALSE(ImageUrlEncoder::HasValidDimension(image_dim));
    EXPECT_FALSE(image_dim.has_width());
    EXPECT_FALSE(image_dim.has_height());
    EXPECT_EQ(contents.size(), image->output_size());
    EXPECT_EQ("xZZ", EncodeUrlAndDimensions("ZZ", image_dim));
  }

  bool CheckImageFromFile(const char* filename, ImageType input_type,
                          ImageType output_type, int min_bytes_to_type,
                          int min_bytes_to_dimensions, int width, int height,
                          int size, bool optimizable) {
    return CheckImageFromFile(filename, input_type, output_type, output_type,
                              input_type, min_bytes_to_type,
                              min_bytes_to_dimensions, width, height, size,
                              optimizable);
  }

  bool CheckImageFromFile(const char* filename, ImageType input_type,
                          ImageType intended_output_type,
                          ImageType actual_output_type,
                          ImageType type_for_truncated_image,
                          int min_bytes_to_type, int min_bytes_to_dimensions,
                          int width, int height, int size, bool optimizable) {
    // Set options to convert to intended_output_type, but to allow for
    // negative tests, don't clear any other options.
    if (intended_output_type == IMAGE_WEBP) {
      options_->preferred_webp = WEBP_LOSSY;
    } else if (intended_output_type == IMAGE_WEBP_LOSSLESS_OR_ALPHA) {
      options_->preferred_webp = WEBP_LOSSLESS;
    }
    switch (intended_output_type) {
      case IMAGE_WEBP:
      case IMAGE_WEBP_LOSSLESS_OR_ALPHA:
        options_->convert_jpeg_to_webp = true;
        FALLTHROUGH_INTENDED;
      case IMAGE_JPEG:
        options_->convert_png_to_jpeg = true;
        FALLTHROUGH_INTENDED;
      case IMAGE_PNG:
        options_->convert_gif_to_png = true;
        break;
      default:
        break;
    }

    bool progressive = options_->progressive_jpeg;
    int jpeg_quality = options_->jpeg_quality;
    GoogleString contents;
    ImagePtr image(
        ReadFromFileWithOptions(filename, &contents, options_.release()));
    ExpectDimensions(input_type, size, width, height, image.get());
    if (optimizable) {
      EXPECT_GT(size, image->output_size());
      ExpectDimensions(actual_output_type, size, width, height, image.get());
    } else {
      EXPECT_EQ(size, image->output_size());
      ExpectDimensions(input_type, size, width, height, image.get());
    }

    // Construct data url, then decode it and check for match.
    CachedResult cached;
    GoogleString data_url;
    EXPECT_NE(IMAGE_UNKNOWN, image->image_type());
    StringPiece image_contents = image->Contents();

    progressive &=
        ImageTestingPeer::ShouldConvertToProgressive(jpeg_quality, image.get());
    if (progressive) {
      EXPECT_STREQ(kProgressiveHeader,
                   image_contents.substr(kProgressiveHeaderStartIndex,
                                         strlen(kProgressiveHeader)));
    }

    cached.set_inlined_data(image_contents.data(), image_contents.size());
    cached.set_inlined_image_type(static_cast<int>(image->image_type()));
    DataUrl(*Image::TypeToContentType(
                static_cast<ImageType>(cached.inlined_image_type())),
            BASE64, cached.inlined_data(), &data_url);
    GoogleString data_header("data:");
    data_header.append(image->content_type()->mime_type());
    data_header.append(";base64,");
    EXPECT_EQ(data_header, data_url.substr(0, data_header.size()));
    StringPiece encoded_contents(data_url.data() + data_header.size(),
                                 data_url.size() - data_header.size());
    GoogleString decoded_contents;
    EXPECT_TRUE(Mime64Decode(encoded_contents, &decoded_contents));
    EXPECT_EQ(image->Contents(), decoded_contents);

    // Now truncate the file in various ways and make sure we still
    // get partial data.
    GoogleString dim_data(contents, 0, min_bytes_to_dimensions);
    ImagePtr dim_image(
        ImageFromString(intended_output_type, filename, dim_data, progressive));
    ExpectDimensions(input_type, min_bytes_to_dimensions, width, height,
                     dim_image.get());
    EXPECT_EQ(min_bytes_to_dimensions, dim_image->output_size());

    GoogleString no_dim_data(contents, 0, min_bytes_to_dimensions - 1);
    CheckInvalid(filename, no_dim_data, type_for_truncated_image,
                 intended_output_type, progressive);
    GoogleString type_data(contents, 0, min_bytes_to_type);
    CheckInvalid(filename, type_data, type_for_truncated_image,
                 intended_output_type, progressive);
    GoogleString junk(contents, 0, min_bytes_to_type - 1);
    CheckInvalid(filename, junk, IMAGE_UNKNOWN, IMAGE_UNKNOWN, progressive);
    return progressive;
  }

  GoogleString EncodeUrlAndDimensions(const StringPiece& origin_url,
                                      const ImageDim& dim) {
    StringVector v;
    v.push_back(origin_url.as_string());
    GoogleString out;
    ResourceContext data;
    *data.mutable_desired_image_dims() = dim;
    encoder_.Encode(v, &data, &out);
    return out;
  }

  bool DecodeUrlAndDimensions(const StringPiece& encoded, ImageDim* dim,
                              GoogleString* url) {
    ResourceContext context;
    StringVector urls;
    bool result = encoder_.Decode(encoded, &urls, &context, &message_handler_);
    if (result) {
      EXPECT_EQ(1, urls.size());
      url->assign(urls.back());
      *dim = context.desired_image_dims();
    }
    return result;
  }

  void ExpectBadDim(const StringPiece& url) {
    GoogleString origin_url;
    ImageDim dim;
    EXPECT_FALSE(DecodeUrlAndDimensions(url, &dim, &origin_url));
    EXPECT_FALSE(ImageUrlEncoder::HasValidDimension(dim));
  }

  void SetJpegRecompressionAndQuality(Image::CompressionOptions* options) {
    options->jpeg_quality = 85;
    options->recompress_jpeg = true;
  }

  // The PNG lossy fallback fixtures are generated PNGs kept with the kernel
  // image test data (see gen_lossy_fallback_fixtures.py there).
  static constexpr char kLossyFallbackDir[] =
      "/test/pagespeed/kernel/image/testdata/png/";
  static constexpr char kSmoothNoisyBlobs[] = "smooth_noisy_blobs.png";
  static constexpr char kChromaTextOverNoise[] = "chroma_text_over_noise.png";

  GoogleString ReadLossyFallbackFixture(const char* name) {
    GoogleString contents;
    EXPECT_TRUE(file_system_.ReadFile(
        StrCat(GTestSrcDir(), kLossyFallbackDir, name).c_str(), &contents,
        &message_handler_));
    return contents;
  }

  // Options of a client that takes lossless WebP, on a site that allows lossy
  // PNG output, with the fallback set to adopt a lossy file up to
  // 'max_size_percent' of the lossless size (0 is off).
  Image::CompressionOptions* LossyFallbackOptions(int max_size_percent) {
    Image::CompressionOptions* options = new Image::CompressionOptions();
    options->preferred_webp = WEBP_LOSSLESS;
    options->allow_webp_alpha = true;
    options->convert_png_to_jpeg = true;
    options->convert_jpeg_to_webp = true;
    options->webp_quality = 80;
    options->jpeg_quality = 85;
    options->png_lossy_fallback_max_size_percent = max_size_percent;
    return options;
  }

  // The fourcc of the first WebP chunk: "VP8 " lossy, "VP8L" lossless.
  static GoogleString WebpChunk(StringPiece contents) {
    if (contents.size() < 16 || !contents.starts_with("RIFF") ||
        contents.substr(8, 4) != "WEBP") {
      return "not webp";
    }
    return contents.substr(12, 4).as_string();
  }

  ImageUrlEncoder encoder_;
  std::unique_ptr<Image::CompressionOptions> options_;

 private:
  ImageTest(const ImageTest&) = delete;
  ImageTest& operator=(const ImageTest&) = delete;
};

namespace {

TEST_F(ImageTest, EmptyImageUnidentified) {
  CheckInvalid("Empty string", "", IMAGE_UNKNOWN, IMAGE_UNKNOWN, false);
}

TEST_F(ImageTest, InputWebpTest) {
  CheckImageFromFile(kScenery, IMAGE_WEBP, IMAGE_WEBP, IMAGE_WEBP,
                     IMAGE_UNKNOWN,
                     29,  // Min bytes to bother checking file type at all.
                     30, 550, 368, 30320, false);
}

TEST_F(ImageTest, WebpLowResTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_webp = true;
  options->preferred_webp = WEBP_LOSSY;
  GoogleString contents;
  ImagePtr image(ReadFromFileWithOptions(kScenery, &contents, options));
  int filesize = 30320;
  image->SetTransformToLowRes();
  EXPECT_GT(filesize, image->output_size());
}

TEST_F(ImageTest, WebpLaLowResTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_webp = true;
  options->preferred_webp = WEBP_LOSSLESS;
  GoogleString contents;
  ImagePtr image(ReadFromFileWithOptions(kScenery, &contents, options));
  int filesize = 30320;
  image->SetTransformToLowRes();
  EXPECT_GT(filesize, image->output_size());
}

TEST_F(ImageTest, PngTest) {
  options_->recompress_png = true;
  CheckImageFromFile(
      kBikeCrash, IMAGE_PNG, IMAGE_PNG, ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 100, 100,
      26548, true);
}

TEST_F(ImageTest, PngToWebpTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->webp_quality = 75;
  CheckImageFromFile(
      kBikeCrash, IMAGE_PNG, IMAGE_WEBP, ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 100, 100,
      26548, true);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 1, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, PngToWebpFailToJpegDueToPreferredTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->preferred_webp = WEBP_NONE;
  options_->webp_quality = 75;
  options_->jpeg_quality = 85;
  options_->convert_jpeg_to_webp = true;
  CheckImageFromFile(
      kBikeCrash, IMAGE_PNG, IMAGE_JPEG, ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 100, 100,
      26548, true);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, PngToWebpLaTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->webp_quality = 75;
  CheckImageFromFile(
      kCuppa, IMAGE_PNG, IMAGE_WEBP_LOSSLESS_OR_ALPHA,
      ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 65, 70,
      1763, true);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 1, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

// Every output has one frame, so an animated PNG is served as it is.
TEST_F(ImageTest, AnimatedPngIsNotRewritten) {
  GoogleString still;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &still,
      &message_handler_));
  const GoogleString animated =
      pagespeed::image_compression::MakeAnimatedPng(still);

  struct {
    const char* name;
    std::function<void(Image::CompressionOptions*)> set;
  } const kOutputs[] = {
      {"png", [](Image::CompressionOptions* o) { o->recompress_png = true; }},
      {"jpeg",
       [](Image::CompressionOptions* o) { o->convert_png_to_jpeg = true; }},
      {"webp",
       [](Image::CompressionOptions* o) {
         o->preferred_webp = WEBP_LOSSY;
         o->convert_png_to_jpeg = true;
         o->convert_jpeg_to_webp = true;
       }},
      {"lossless webp",
       [](Image::CompressionOptions* o) { o->preferred_webp = WEBP_LOSSLESS; }},
      {"animated webp",
       [](Image::CompressionOptions* o) {
         o->preferred_webp = WEBP_ANIMATED;
         o->allow_webp_animated = true;
       }},
      {"avif",
       [](Image::CompressionOptions* o) {
         o->preferred_avif = LIBAVIF_LOSSLESS;
         o->convert_png_to_jpeg = true;
         o->convert_jpeg_to_avif = true;
       }},
  };
  for (const auto& output : kOutputs) {
    for (const bool resize : {false, true}) {
      for (const bool preview : {false, true}) {
        SCOPED_TRACE(StrCat(output.name, resize ? " resized" : "",
                            preview ? " preview" : ""));
        for (const bool is_animated : {false, true}) {
          const GoogleString& png = is_animated ? animated : still;
          Image::CompressionOptions* options = new Image::CompressionOptions;
          output.set(options);
          if (resize || preview) {
            options->recompress_png = true;
          }
          ImagePtr image(NewImage(png, "animated", GTestTempDir(), options,
                                  &timer_, &message_handler_));
          if (preview) {
            image->SetTransformToLowRes();
          }
          if (resize) {
            ImageDim dim;
            dim.set_width(20);
            dim.set_height(20);
            EXPECT_EQ(!is_animated, image->ResizeTo(dim));
          }
          // The still PNG shows that these options do make something.
          EXPECT_EQ(is_animated, image->Contents() == png);
          if (is_animated) {
            EXPECT_EQ(IMAGE_PNG, image->image_type());
          }
        }
      }
    }
  }
}

// ---- PNG lossy fallback (PngLossyFallbackMaxSizePercent) ----
//
// smooth_noisy_blobs.png is a smooth, noisy picture the photo detector calls
// graphics (PhotoMetric 5): 9.4 bits per pixel as lossless WebP, a few percent
// of that as lossy. chroma_text_over_noise.png passes the same size and ratio
// gates but carries saturated text a lossy encode smears (worst 32x32 tile near
// 20 dB), so only the local quality guard stops it. Margins below are wide
// against any encoder drift.

TEST_F(ImageTest, PngLossyFallbackAdoptsSmoothPhoto) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);

  // The lossless size, with the fallback off.
  ImagePtr lossless(NewImage(png, "lossless", GTestTempDir(),
                             LossyFallbackOptions(0), &timer_,
                             &message_handler_));
  const size_t lossless_size = lossless->output_size();
  ASSERT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, lossless->image_type());

  Image::CompressionOptions* options = LossyFallbackOptions(20);
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "adopts", GTestTempDir(), options, &timer_,
                          &message_handler_));
  const size_t size = image->output_size();
  EXPECT_EQ(IMAGE_WEBP, image->image_type());
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  EXPECT_EQ("VP8 ", WebpChunk(image->Contents()));
  EXPECT_LE(size * 100, lossless_size * 20);
  EXPECT_GT(size, 0);
  EXPECT_NE(GoogleString::npos,
            image->debug_message().find("lossy trial adopted"))
      << image->debug_message();
  EXPECT_NE(GoogleString::npos, image->debug_message().find(" bpp;"))
      << image->debug_message();
  EXPECT_EQ(1, stats.attempted());
  EXPECT_EQ(1, stats.adopted());
  EXPECT_EQ(0, stats.rejected_quality());
}

TEST_F(ImageTest, PngLossyFallbackOffByDefault) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  // Not even set: the option's default is off.
  Image::CompressionOptions* options = LossyFallbackOptions(0);
  PngLossyFallbackStats stats(options);
  EXPECT_EQ(0, Image::CompressionOptions().png_lossy_fallback_max_size_percent);
  ImagePtr image(NewImage(png, "off", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_EQ("VP8L", WebpChunk(image->Contents()));
  EXPECT_EQ(GoogleString::npos, image->debug_message().find("lossy trial"))
      << image->debug_message();
  EXPECT_EQ(0, stats.attempted());
  EXPECT_EQ(0, stats.adopted());
}

TEST_F(ImageTest, PngLossyFallbackRejectsChromaTextOverNoise) {
  const GoogleString png = ReadLossyFallbackFixture(kChromaTextOverNoise);
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "chroma", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  // It passes the size floor, the bits-per-pixel gate and the ratio gate (the
  // lossy file is about 5% of the lossless one), and still stays lossless.
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_EQ("VP8L", WebpChunk(image->Contents()));
  EXPECT_NE(GoogleString::npos,
            image->debug_message().find("local quality guard"))
      << image->debug_message();
  EXPECT_EQ(1, stats.attempted());
  EXPECT_EQ(0, stats.adopted());
  EXPECT_EQ(1, stats.rejected_quality());
}

TEST_F(ImageTest, PngLossyFallbackRejectsWhenLossyNotSmallEnough) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  // The lossy file is about 1.2% of the lossless one; 1% is not enough.
  Image::CompressionOptions* options = LossyFallbackOptions(1);
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "ratio", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_NE(GoogleString::npos, image->debug_message().find("not small enough"))
      << image->debug_message();
  EXPECT_EQ(1, stats.attempted());
  EXPECT_EQ(0, stats.adopted());
  EXPECT_EQ(0, stats.rejected_quality());
}

// The bits per pixel gate divides by the pixels of the image that was encoded,
// which after a resize is the resized image, not the natural one.
TEST_F(ImageTest, PngLossyFallbackUsesResizedDimensions) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  ImageDim resized_dim;
  resized_dim.set_width(360);
  resized_dim.set_height(270);

  ImagePtr lossless(NewImage(png, "resized-lossless", GTestTempDir(),
                             LossyFallbackOptions(0), &timer_,
                             &message_handler_));
  ASSERT_TRUE(lossless->ResizeTo(resized_dim));
  const double lossless_size = lossless->output_size();
  ASSERT_GT(lossless_size, 65536);
  ASSERT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, lossless->image_type());

  // Bytes per megapixel of the lossless file, over the pixels it encodes and
  // over the natural pixels (the bug). A gate between the two lets the trial
  // run only when the right pixel count is used.
  const double right = lossless_size / (360.0 * 270.0 / 1e6);
  const double wrong = lossless_size / (400.0 * 300.0 / 1e6);
  ASSERT_GT(right, wrong);

  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->png_lossy_fallback_min_bytes_per_mp =
      static_cast<int64>((right + wrong) / 2);
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "resized", GTestTempDir(), options, &timer_,
                          &message_handler_));
  ASSERT_TRUE(image->ResizeTo(resized_dim));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP, image->image_type());
  EXPECT_EQ(1, stats.attempted());
  EXPECT_EQ(1, stats.adopted());
}

TEST_F(ImageTest, PngLossyFallbackSaveDataTier) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  {
    // The Save-Data tier (quality 50) still takes the fallback.
    Image::CompressionOptions* options = LossyFallbackOptions(20);
    options->webp_quality = 50;
    PngLossyFallbackStats stats(options);
    ImagePtr image(NewImage(png, "q50", GTestTempDir(), options, &timer_,
                            &message_handler_));
    image->output_size();
    EXPECT_EQ(IMAGE_WEBP, image->image_type());
    EXPECT_EQ(1, stats.adopted());
  }
  {
    // Below the floor there is no trial at all.
    Image::CompressionOptions* options = LossyFallbackOptions(20);
    options->webp_quality = 49;
    PngLossyFallbackStats stats(options);
    ImagePtr image(NewImage(png, "q49", GTestTempDir(), options, &timer_,
                            &message_handler_));
    image->output_size();
    EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
    EXPECT_EQ(0, stats.attempted());
  }
}

// AVIF stays lossless for an image that took the fallback: the candidate is
// built exactly as without the fallback and loses pick-smaller to the lossy
// WebP; no lossy AVIF is made.
TEST_F(ImageTest, PngLossyFallbackAvifStaysLossless) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->preferred_avif = LIBAVIF_LOSSLESS;
  options->avif_quality = 60;
  ConversionVarChecker conversion_var_checker(options);
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "avif", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP, image->image_type());
  EXPECT_EQ("VP8 ", WebpChunk(image->Contents()));
  EXPECT_EQ(1, stats.adopted());
  // The (lossless) AVIF candidate was encoded, and was not the smaller one.
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_PNG));
}

// A trial that runs past the WebP timeout is dropped and the lossless result
// is served; it is not a failure of the image.
TEST_F(ImageTest, PngLossyFallbackTimeoutKeepsLossless) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->webp_conversion_timeout_ms = 500;
  PngLossyFallbackStats stats(options);
  TrialSlowTimer slow_timer(stats.attempted_var());
  ImagePtr image(NewImage(png, "timeout", GTestTempDir(), options, &slow_timer,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_EQ("VP8L", WebpChunk(image->Contents()));
  EXPECT_NE(GoogleString::npos, image->debug_message().find("timed out"))
      << image->debug_message();
  EXPECT_EQ(1, stats.attempted());
  EXPECT_EQ(0, stats.adopted());
  EXPECT_EQ(0, stats.rejected_quality());
}

// Under 64 KiB of lossless WebP there is no trial, however good the ratio.
TEST_F(ImageTest, PngLossyFallbackSizeFloor) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  ImageDim small_dim;
  small_dim.set_width(200);
  small_dim.set_height(150);
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->png_lossy_fallback_min_bytes_per_mp = 0;  // only the floor applies
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "floor", GTestTempDir(), options, &timer_,
                          &message_handler_));
  ASSERT_TRUE(image->ResizeTo(small_dim));
  const size_t size = image->output_size();
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_LT(size, 65536);
  EXPECT_NE(GoogleString::npos, image->debug_message().find("no lossy trial"))
      << image->debug_message();
  EXPECT_EQ(0, stats.attempted());
}

TEST_F(ImageTest, PngLossyFallbackBitsPerPixelGate) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  // 9.4 bpp is 1.18 MB per megapixel; ask for more.
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->png_lossy_fallback_min_bytes_per_mp = 1500000;
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "bpp", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_NE(GoogleString::npos, image->debug_message().find("per megapixel"))
      << image->debug_message();
  EXPECT_EQ(0, stats.attempted());
}

TEST_F(ImageTest, PngLossyFallbackNeedsPngToJpeg) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->convert_png_to_jpeg = false;  // the site does not allow lossy PNG
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "no-lossy", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_EQ(0, stats.attempted());
}

// A still GIF: a 256-entry palette and one frame of smooth, noisy indices,
// written as an uncompressed LZW stream (a clear code every 254 literals keeps
// the code width at 9 bits), so the test needs no external image or encoder.
// The result is large and noisy enough to clear the lossy trial's size floor
// and bits-per-pixel gate once it is stored as lossless WebP.
static GoogleString MakeNoisyStillGif(int width, int height) {
  GoogleString gif("GIF89a");
  auto le16 = [&gif](int v) {
    gif.push_back(static_cast<char>(v & 0xff));
    gif.push_back(static_cast<char>((v >> 8) & 0xff));
  };
  le16(width);
  le16(height);
  gif.push_back(static_cast<char>(0xF7));  // global palette, 256 entries
  gif.push_back(0);                        // background colour index
  gif.push_back(0);                        // pixel aspect ratio
  for (int i = 0; i < 256; ++i) {
    gif.push_back(static_cast<char>(i));
    gif.push_back(static_cast<char>(255 - i));
    gif.push_back(static_cast<char>(128));
  }
  gif.push_back(',');
  le16(0);
  le16(0);
  le16(width);
  le16(height);
  gif.push_back(0);  // no local palette, not interlaced
  gif.push_back(8);  // minimum LZW code size

  GoogleString bits;
  uint32_t accumulator = 0;
  int bit_count = 0;
  auto put_code = [&](int code) {
    accumulator |= static_cast<uint32_t>(code) << bit_count;
    bit_count += 9;
    while (bit_count >= 8) {
      bits.push_back(static_cast<char>(accumulator & 0xff));
      accumulator >>= 8;
      bit_count -= 8;
    }
  };
  uint32_t state = 12345;
  int since_clear = 0;
  put_code(256);  // clear
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      state = state * 1664525u + 1013904223u;
      const int noise = static_cast<int>((state >> 24) & 127);
      put_code((x + y) * 127 / (width + height) + noise);  // at most 253
      if (++since_clear == 254) {
        put_code(256);
        since_clear = 0;
      }
    }
  }
  put_code(257);  // end of information
  if (bit_count > 0) {
    bits.push_back(static_cast<char>(accumulator & 0xff));
  }
  for (size_t pos = 0; pos < bits.size(); pos += 255) {
    const size_t n = std::min<size_t>(255, bits.size() - pos);
    gif.push_back(static_cast<char>(n));
    gif.append(bits, pos, n);
  }
  gif.push_back(0);
  gif.push_back(';');
  return gif;
}

// A GIF never takes the lossy trial, even resized (which makes it a PNG on the
// way) with every option on and a lossless result that clears both size gates.
TEST_F(ImageTest, PngLossyFallbackSkipsGif) {
  const GoogleString gif = MakeNoisyStillGif(400, 300);
  ImageDim resized_dim;
  resized_dim.set_width(360);
  resized_dim.set_height(270);

  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->png_lossy_fallback_min_bytes_per_mp = 250000;
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(gif, "gif", GTestTempDir(), options, &timer_,
                          &message_handler_));
  ASSERT_EQ(IMAGE_GIF, image->image_type());
  ASSERT_TRUE(image->ResizeTo(resized_dim));
  const size_t size = image->output_size();
  // The lossless result is what a PNG would have to clear: at least 64 KiB and
  // above the 2 bits per pixel gate, so only the GIF exclusion keeps it out.
  EXPECT_EQ(IMAGE_WEBP_LOSSLESS_OR_ALPHA, image->image_type());
  EXPECT_GE(size, 65536);
  EXPECT_GT(size * 8.0 / (360.0 * 270.0), 2.0);
  EXPECT_EQ("VP8L", WebpChunk(image->Contents()));
  EXPECT_EQ(GoogleString::npos, image->debug_message().find("lossy trial"))
      << image->debug_message();
  EXPECT_EQ(0, stats.attempted());
  EXPECT_EQ(0, stats.adopted());
  EXPECT_EQ(0, stats.rejected_quality());
}

// The trial is not one of the kMaxConversionAttempts: with one already used,
// the WebP encode takes the second and the AVIF candidate still gets the third.
TEST_F(ImageTest, PngLossyFallbackKeepsConversionBudget) {
  const GoogleString png = ReadLossyFallbackFixture(kSmoothNoisyBlobs);
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->preferred_avif = LIBAVIF_LOSSLESS;
  options->avif_quality = 60;
  options->conversions_attempted = 1;
  ConversionVarChecker conversion_var_checker(options);
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(png, "budget", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(IMAGE_WEBP, image->image_type());
  EXPECT_EQ(1, stats.adopted());
  EXPECT_EQ(3, options->conversions_attempted);
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_PNG));
}

TEST_F(ImageTest, PngAlphaFailToWebpLossyTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_webp = WEBP_LOSSY;
  options->allow_webp_alpha = false;
  options->webp_quality = 75;
  options->jpeg_quality = 85;
  options->convert_png_to_jpeg = true;
  options->convert_jpeg_to_webp = true;
  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCuppaTransparent, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kPng, image->content_type()->type());

  // "kCuppaTransparent" is a graphic. It should be compressed losslessly,
  // but the configuration only allows lossy compression, so no compression
  // will be attempted.
  EXPECT_EQ(0, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, PngAlphaToWebpLaTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_webp = WEBP_LOSSLESS;
  options->allow_webp_alpha = true;
  options->convert_png_to_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->webp_quality = 75;
  options->jpeg_quality = 85;
  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCuppaTransparent, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  EXPECT_EQ(1, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 1, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);
}

TEST_F(ImageTest, PngAlphaToWebpTestFailsBecauseTooManyTries) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_webp = WEBP_LOSSLESS;
  options->allow_webp_alpha = true;
  options->convert_png_to_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->webp_quality = 75;
  options->jpeg_quality = 85;
  // Pre-exhaust the shared conversion budget (kMaxConversionAttempts, now 3:
  // WebP probe, AVIF probe, jpeg-recompress fallback).
  options->conversions_attempted = 3;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCuppaTransparent, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kPng, image->content_type()->type());
  EXPECT_EQ(3, options->conversions_attempted);
  // There were already enough (3) attempts, so we shouldn't try any
  // more conversions.
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);
}

// This tests that we compress the alpha channel on the webp. If we
// don't on this image, it becomes larger than the original.
TEST_F(ImageTest, PngLargeAlphaToWebpLaTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_webp = WEBP_LOSSLESS;
  options->allow_webp_alpha = true;
  options->convert_png_to_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->webp_quality = 75;
  options->jpeg_quality = 85;
  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kRedbrush, &buffer, options));
  EXPECT_GT(image->input_size(), image->output_size());
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  EXPECT_EQ(1, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 1, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);
  // TODO(vchudnov): Check that the pixels match.
}

// Same image and settings that succeed in PngLargeAlphaToWebpTest,
// should fail when using a very short timeout.
TEST_F(ImageTest, PngLargeAlphaToWebpTimesOutToPngTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_webp = WEBP_LOSSLESS;
  options->allow_webp_alpha = true;
  options->convert_png_to_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->webp_quality = 75;
  options->jpeg_quality = 85;
  options->webp_conversion_timeout_ms = 1;
  EXPECT_EQ(0, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kRedbrush, &buffer, options));
  timer_.SetTimeDeltaUs(1);  // When setting deadline
  timer_.SetTimeDeltaUs(1);  // Before attempting webp lossless
  timer_.SetTimeDeltaUs(     // During conversion
      1000 * options->webp_conversion_timeout_ms + 1);
  image->output_size();
  EXPECT_EQ(ContentType::kPng, image->content_type()->type());
  conversion_var_checker.Test(0, 0, 0,  // gif
                              1, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);

  // One attempt for WebpP conversion, one attempt for the fall-back
  // to PNG/JPEG.
  EXPECT_EQ(2, options->conversions_attempted);
}

// Same image and settings that succeed in PngLargeAlphaToWebpTest,
// should succeed if processing is really fast.
TEST_F(ImageTest, PngLargeAlphaToWebpDoesNotTimeOutTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_webp = WEBP_LOSSLESS;
  options->allow_webp_alpha = true;
  options->convert_png_to_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->webp_quality = 75;
  options->jpeg_quality = 85;
  options->webp_conversion_timeout_ms = 1;
  EXPECT_EQ(0, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kRedbrush, &buffer, options));
  timer_.SetTimeDeltaUs(1);  // When setting deadline
  timer_.SetTimeDeltaUs(1);  // Before attempting webp lossless
  timer_.SetTimeDeltaUs(     // During conversion
      1000 * options->webp_conversion_timeout_ms - 2);
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 1, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);

  // One attempt for WebpP conversion.
  EXPECT_EQ(1, options->conversions_attempted);
}

TEST_F(ImageTest, PngToJpegTest) {
  options_->jpeg_quality = 85;
  CheckImageFromFile(
      kBikeCrash, IMAGE_PNG, IMAGE_JPEG, ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 100, 100,
      26548, true);
}

TEST_F(ImageTest, TooSmallToConvertPngToProgressiveJpegTest) {
  options_->progressive_jpeg = true;
  options_->jpeg_quality = 85;
  bool progressive = CheckImageFromFile(
      kBikeCrash, IMAGE_PNG, IMAGE_JPEG, ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 100, 100,
      26548, true);
  EXPECT_FALSE(progressive);
}

TEST_F(ImageTest, PngToProgressiveJpegTest) {
  options_->progressive_jpeg = true;
  options_->jpeg_quality = 85;
  options_->progressive_jpeg_min_bytes = 100;  // default is 10k.
  bool progressive = CheckImageFromFile(
      kBikeCrash, IMAGE_PNG, IMAGE_JPEG, ImageHeaders::kPngHeaderLength,
      ImageHeaders::kIHDRDataStart + ImageHeaders::kPngIntSize * 2, 100, 100,
      26548, true);
  EXPECT_TRUE(progressive);
}

TEST_F(ImageTest, GifToPngTest) {
  CheckImageFromFile(kIronChef, IMAGE_GIF, IMAGE_PNG,
                     8,  // Min bytes to bother checking file type at all.
                     ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize * 2,
                     192, 256, 24941, true);
}

TEST_F(ImageTest, GifToPngDisabledTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  options->convert_gif_to_png = false;
  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kIronChef, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(0, options->conversions_attempted);
}

TEST_F(ImageTest, GifToJpegTest) {
  options_->jpeg_quality = 85;
  CheckImageFromFile(kIronChef, IMAGE_GIF, IMAGE_JPEG,
                     8,  // Min bytes to bother checking file type at all.
                     ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize * 2,
                     192, 256, 24941, true);
}

TEST_F(ImageTest, GifToWebpTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->webp_quality = 25;
  CheckImageFromFile(kIronChef, IMAGE_GIF, IMAGE_WEBP,
                     8,  // Min bytes to bother checking file type at all.
                     ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize * 2,
                     192, 256, 24941, true);
  conversion_var_checker.Test(0, 1, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, GifToWebpLaTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->webp_quality = 75;
  CheckImageFromFile(kTransparent, IMAGE_GIF, IMAGE_WEBP_LOSSLESS_OR_ALPHA,
                     8,  // Min bytes to bother checking file type at all.
                     ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize * 2,
                     320, 320, 55800, true);
  conversion_var_checker.Test(0, 1, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              false);
}

TEST_F(ImageTest, AnimatedFilterNotEnabledTest) {
  CheckImageFromFile(kCradle, IMAGE_GIF, IMAGE_PNG,
                     8,  // Min bytes to bother checking file type at all.
                     ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize * 2,
                     200, 150, 583374, false);
}

// The size of a GIF is the canvas the frame reader decodes. When the first
// frame is larger than the logical screen in the header, the reader grows the
// canvas to that frame, and Dimensions() has to say so.
TEST_F(ImageTest, GifDimensionsAreTheDecodedCanvas) {
  // red_empty_screen.gif declares a 0x0 screen around a 5x3 frame.
  GoogleString empty_screen;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, "red_empty_screen.gif").c_str(),
      &empty_screen, &message_handler_));
  ImagePtr empty_screen_image(
      ImageFromString(IMAGE_PNG, "red_empty_screen.gif", empty_screen, false));
  ExpectDimensions(IMAGE_GIF, empty_screen.size(), 5, 3,
                   empty_screen_image.get());

  // transparent.gif is 320x320 throughout. Declare a screen of half its
  // height; the frame stays as it is.
  GoogleString half_screen;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kTransparent).c_str(), &half_screen,
      &message_handler_));
  const size_t height_pos =
      ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize;
  ASSERT_GT(half_screen.size(), height_pos + 1);
  half_screen[height_pos] = static_cast<char>(160);
  half_screen[height_pos + 1] = 0;
  ImagePtr half_screen_image(
      ImageFromString(IMAGE_PNG, kTransparent, half_screen, false));
  ExpectDimensions(IMAGE_GIF, half_screen.size(), 320, 320,
                   half_screen_image.get());

  // With only the header present nothing else is known, so the header holds.
  GoogleString header_only(half_screen, 0, height_pos + 2);
  ImagePtr header_only_image(
      ImageFromString(IMAGE_PNG, kTransparent, header_only, false));
  ExpectDimensions(IMAGE_GIF, header_only.size(), 320, 160,
                   header_only_image.get());
}

TEST_F(ImageTest, JpegTest) {
  options_->recompress_jpeg = true;
  CheckImageFromFile(kPuzzle, IMAGE_JPEG, IMAGE_JPEG,
                     8,     // Min bytes to bother checking file type at all.
                     6468,  // Specific to this test
                     1023, 766, 241260, true);
}

// The reported dimensions are those libjpeg decodes.
TEST_F(ImageTest, JpegDimensionsMatchDecoder) {
  // SOF0 for an 8-bit, one-component frame of the given size.
  auto sof0 = [](int width, int height) {
    const char bytes[] = {'\xff',
                          '\xc0',
                          0,
                          11,
                          8,
                          static_cast<char>(height >> 8),
                          static_cast<char>(height),
                          static_cast<char>(width >> 8),
                          static_cast<char>(width),
                          1,
                          1,
                          0x11,
                          0};
    return GoogleString(bytes, sizeof(bytes));
  };
  const GoogleString real_sof0 = sof0(64, 48);
  GoogleString contents("\xff\xd8", 2);  // SOI
  contents.append("\xff\x01", 2);
  contents.push_back(0);
  contents.push_back(static_cast<char>(2 + real_sof0.size()));
  contents.append(real_sof0);
  contents.append(sof0(1, 1).substr(1));
  contents.append("\xff\xdb\x00\x43\x00", 5);  // DQT
  contents.append(GoogleString(64, 1));
  contents.append("\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00", 10);  // SOS
  contents.append("\xff\xd9", 2);                                   // EOI

  // What libjpeg makes of the header.
  size_t libjpeg_width = 0, libjpeg_height = 0;
  ASSERT_TRUE(ReadImage(pagespeed::image_compression::IMAGE_JPEG,
                        contents.data(), contents.size(), nullptr, nullptr,
                        &libjpeg_width, &libjpeg_height, nullptr,
                        &message_handler_));
  EXPECT_EQ(64, libjpeg_width);
  EXPECT_EQ(48, libjpeg_height);

  ImagePtr image(ImageFromString(IMAGE_JPEG, "markers.jpg", contents, false));
  EXPECT_EQ(IMAGE_JPEG, image->image_type());
  ImageDim dim;
  image->Dimensions(&dim);
  EXPECT_EQ(64, dim.width());
  EXPECT_EQ(48, dim.height());
}

TEST_F(ImageTest, ProgressiveJpegTest) {
  options_->recompress_jpeg = true;
  options_->progressive_jpeg = true;
  CheckImageFromFile(kPuzzle, IMAGE_JPEG, IMAGE_JPEG,
                     8,     // Min bytes to bother checking file type at all.
                     6468,  // Specific to this test
                     1023, 766, 241260, true);
}

TEST_F(ImageTest, NumProgressiveScansTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->progressive_jpeg = true;
  options->jpeg_num_progressive_scans = 3;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_EQ(3, GetNumScansInJpeg(image->Contents().as_string()));
}

TEST_F(ImageTest, UseJpegLossyIfInputQualityIsLowTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->progressive_jpeg = true;

  GoogleString buffer;
  // Input image quality is 50.
  ImagePtr image(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_EQ(50, JpegUtils::GetImageQualityFromImage(image->Contents().data(),
                                                    image->Contents().size(),
                                                    &message_handler_));

  // When num progressive scans is set, we use lossy path. The compression
  // quality is the minimum of the input and the configuration, i.e., 50.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->progressive_jpeg = true;
  buffer.clear();
  options->jpeg_num_progressive_scans = 1;
  image.reset(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_EQ(50, JpegUtils::GetImageQualityFromImage(image->Contents().data(),
                                                    image->Contents().size(),
                                                    &message_handler_));

  // Empty image will return -1 when we try to determine its quality.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->progressive_jpeg = true;
  image.reset(
      NewImage("", "", GTestTempDir(), options, &timer_, &message_handler_));
  EXPECT_EQ(-1, JpegUtils::GetImageQualityFromImage(image->Contents().data(),
                                                    image->Contents().size(),
                                                    &message_handler_));
}

TEST_F(ImageTest, JpegRetainColorProfileTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->retain_color_profile = true;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_TRUE(IsJpegSegmentPresent(buffer, GetColorProfileMarker()));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_TRUE(IsJpegSegmentPresent(image->Contents().as_string(),
                                   GetColorProfileMarker()));
  // Try stripping the color profile information.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->retain_color_profile = false;
  buffer.clear();
  image.reset(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_TRUE(IsJpegSegmentPresent(buffer, GetColorProfileMarker()));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_FALSE(IsJpegSegmentPresent(image->Contents().as_string(),
                                    GetColorProfileMarker()));
}

TEST_F(ImageTest, JpegRetainColorSamplingTest) {
  int num_components, h_sampling_factor, v_sampling_factor;
  Image::CompressionOptions* options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->retain_color_profile = false;

  GoogleString buffer;
  // Input image color sampling is YUV 422. By defult we force YUV420.
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  GetJpegNumComponentsAndSamplingFactors(
      buffer, &num_components, &h_sampling_factor, &v_sampling_factor);
  EXPECT_EQ(3, num_components);
  EXPECT_EQ(2, h_sampling_factor);
  EXPECT_EQ(1, v_sampling_factor);
  EXPECT_GT(buffer.size(), image->output_size());
  GetJpegNumComponentsAndSamplingFactors(image->Contents().as_string(),
                                         &num_components, &h_sampling_factor,
                                         &v_sampling_factor);
  EXPECT_EQ(3, num_components);
  EXPECT_EQ(2, h_sampling_factor);
  EXPECT_EQ(2, v_sampling_factor);

  // Try retaining the color sampling.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->retain_color_sampling = true;
  buffer.clear();
  image.reset(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  GetJpegNumComponentsAndSamplingFactors(image->Contents().as_string(),
                                         &num_components, &h_sampling_factor,
                                         &v_sampling_factor);
  EXPECT_EQ(3, num_components);
  EXPECT_EQ(2, h_sampling_factor);
  EXPECT_EQ(1, v_sampling_factor);
}

TEST_F(ImageTest, JpegRetainExifDataTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->retain_exif_data = true;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_TRUE(IsJpegSegmentPresent(buffer, GetExifDataMarker()));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_TRUE(
      IsJpegSegmentPresent(image->Contents().as_string(), GetExifDataMarker()));
  // Try stripping the color profile information.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->retain_exif_data = false;
  buffer.clear();
  image.reset(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_TRUE(IsJpegSegmentPresent(buffer, GetExifDataMarker()));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_FALSE(
      IsJpegSegmentPresent(image->Contents().as_string(), GetExifDataMarker()));
}

TEST_F(ImageTest, WebpTest) {
  options_->webp_quality = 75;
  CheckImageFromFile(kPuzzle, IMAGE_JPEG, IMAGE_WEBP,
                     8,     // Min bytes to bother checking file type at all.
                     6468,  // Specific to this test
                     1023, 766, 241260, true);
}

TEST_F(ImageTest, JpegToWebpTimesOutTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->recompress_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->preferred_webp = WEBP_LOSSY;
  options->webp_quality = 75;
  options->webp_conversion_timeout_ms = 1;
  timer_.SetTimeDeltaUs(1);  // 1st increment of time, used for setting deadline
  timer_.SetTimeDeltaUs(1);  // 2nd increment of time, used for setting deadline
  timer_.SetTimeDeltaUs(     // During conversion
      1000 * options->webp_conversion_timeout_ms + 1);

  EXPECT_EQ(0, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kJpeg, image->content_type()->type());

  EXPECT_EQ(2, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              1, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, JpegToWebpDoesNotTimeOutTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->recompress_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->preferred_webp = WEBP_LOSSY;
  options->webp_quality = 75;
  options->webp_conversion_timeout_ms = 1;
  timer_.SetTimeDeltaUs(1);  // When setting deadline
  timer_.SetTimeDeltaUs(     // During conversion
      1000 * options->webp_conversion_timeout_ms - 1);

  EXPECT_EQ(0, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());

  EXPECT_EQ(1, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 1, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

// A refused speculative AVIF probe (WebP disabled) must not
// starve the guaranteed jpeg-recompress fallback -- the output must be the
// RECOMPRESSED JPEG, never the original bytes.
//
// Unlike the WebP tests above, this does NOT drive a MockTimer delta queue.
// The AVIF still-image path has no mid-encode deadline to trip (AV1 exposes no
// abort), so a 1 ms budget is enforced up front instead: PrepareImage()
// estimates Puzzle.jpg's cost (0.78 Mpx costs tens of ms even at the fastest
// speed the writer will step up to) and declines before encoding. That refusal
// is deterministic and clock-independent, which is why no timer deltas are
// queued here: adding some would just be misleading decoration. The encode is
// never run, so the test also does not depend on how fast the machine is.
TEST_F(ImageTest, JpegToAvifTimesOutToJpegRecompressTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  options->avif_conversion_timeout_ms = 1;

  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kJpeg, image->content_type()->type());
  // The recompressed JPEG, not the original bytes.
  EXPECT_GT(image->input_size(), image->output_size());
  // One attempt for the failed AVIF probe, one for the recompress fallback.
  EXPECT_EQ(2, options->conversions_attempted);
  // No WebP conversion was attempted.
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
  // ... and the AVIF timeout counter is actually incremented.  Before the AVIF
  // counter family existed this was invisible: the fallback to JPEG looked
  // identical, from the stats page, to a plain JPEG recompress.  Note the
  // counter now tallies a REFUSAL (the encode was never started) rather than
  // an expiry; both mean "AvifTimeoutMs is turning conversions away".
  EXPECT_EQ(1, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_JPEG));
  // A timeout is recorded as a timeout, not as a failure.
  EXPECT_EQ(0, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_JPEG));
}

// The case the kMaxConversionAttempts bump (2 -> 3) fixes: with BOTH
// speculative probes enabled and BOTH failing, the budget must still leave
// room for the guaranteed jpeg-recompress fallback. Under the old cap of 2
// the two failed probes exhausted the budget and the ORIGINAL bytes were
// served.
TEST_F(ImageTest, JpegToWebpAndAvifBothTimeOutToJpegRecompressTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_webp = true;
  options->preferred_webp = WEBP_LOSSY;
  options->webp_quality = 75;
  options->webp_conversion_timeout_ms = 1;
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  options->avif_conversion_timeout_ms = 1;
  // WebP probe: handler ctor, Start(), then time out in the progress hook.
  // These deltas are POSITIONAL -- they are consumed in NowUs() call order --
  // so anything that changes the number or order of clock reads in the WebP
  // path invalidates them.
  timer_.SetTimeDeltaUs(1);
  timer_.SetTimeDeltaUs(1);
  timer_.SetTimeDeltaUs(1000 * options->webp_conversion_timeout_ms + 1);
  timer_.SetTimeDeltaUs(0);  // Stop() of the WebP timeout handler
  // The AVIF probe needs no deltas: its 1 ms budget is enforced as an up-front
  // admission refusal in PrepareImage() (estimated cost vs budget), not by the
  // clock, so it fails deterministically whatever the timer says.

  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kJpeg, image->content_type()->type());
  // The recompressed JPEG, not the original bytes.
  EXPECT_GT(image->input_size(), image->output_size());
  // Failed WebP probe + failed AVIF probe + recompress fallback.
  EXPECT_EQ(3, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              1, 0, 0,  // jpeg (WebP probe timed out)
                              0, 0, 0,  // gif animated
                              true);
}

// POSITIVE AVIF coverage. The timeout tests
// above only prove the fallback chain; this proves a real AVIF encode
// SUCCEEDS end to end -- correct content type, genuinely AVIF bytes, smaller
// than the JPEG input. A codec-less libavif build (no AOM encoder threaded)
// fails here instead of silently passing the suite.
TEST_F(ImageTest, JpegToAvifSuccessTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  // Deliberately NO conversion-timeout mock: the real encode must complete.

  EXPECT_EQ(0, options->conversions_attempted);

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();

  // The AVIF candidate won: the output is served as image/avif ...
  EXPECT_EQ(ContentType::kAvif, image->content_type()->type());
  ExpectContentType(IMAGE_AVIF, image.get());
  // ... its bytes sniff as a genuine ISO-BMFF AVIF ...
  EXPECT_EQ(IMAGE_AVIF,
            pagespeed::image_compression::ComputeImageType(image->Contents()));
  // ... and the conversion actually shrank the photo.
  EXPECT_LT(image->output_size(), image->input_size());

  // Exactly one conversion attempt: the successful AVIF encode. The
  // jpeg-recompress fallback was not needed.
  EXPECT_EQ(1, options->conversions_attempted);

  // The success is observable in the AVIF stats family, in the FROM_JPEG
  // bucket and nowhere else.
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_PNG));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_AVIF));
}

// The admission guard must ADMIT, not only refuse.
//
// This test exists because its absence made the guard untestable in the one
// direction that matters. The timeout tests above all drive a 1 ms budget and
// assert a refusal, and JpegToAvifSuccessTest leaves avif_conversion_timeout_ms
// at its -1 default -- which DISABLES the guard entirely. So every unit-level
// exercise of the estimate was a refusal, and a guard broken in the
// refuse-everything direction (wrong units, wrong table index, sign flip,
// estimate scaled by 1e6) would have kept the whole suite green while silently
// removing AVIF from production.
//
// Here the budget is a realistic 5000 ms -- the shipped default -- so the guard
// is ON and must let an ordinary photo through. Puzzle.jpg is 1023x766
// (0.78 Mpx); at speed 6 -- the configured floor, which a 5000 ms budget
// comfortably affords -- the estimate is a few hundred milliseconds on either
// architecture, well inside 5000 ms, so no step-up is needed.
TEST_F(ImageTest, JpegToAvifAdmittedWithinBudgetTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  // The guard is ENABLED (positive budget) and must still admit.
  options->avif_conversion_timeout_ms = 5000;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();

  // The AVIF encode ran and won.
  EXPECT_EQ(ContentType::kAvif, image->content_type()->type());
  EXPECT_EQ(IMAGE_AVIF,
            pagespeed::image_compression::ComputeImageType(image->Contents()));
  EXPECT_LT(image->output_size(), image->input_size());
  EXPECT_EQ(1, options->conversions_attempted);

  // Counted as a success, and -- the point of this test -- NOT turned away.
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_JPEG));
  // The mock timer never advances here, so elapsed is 0: an admitted encode
  // inside its budget records no overrun either.
  EXPECT_EQ(0, conversion_var_checker.AvifOverruns(
                   Image::ConversionVariables::FROM_JPEG));
}

// The exact budget at which Puzzle.jpg flips from admitted to refused.
//
// Puzzle.jpg is 1023x766. The writer derives the speed from
// the budget: it tries the configured floor (6) first and steps UP through the
// table until one fits, refusing only when not even the FASTEST known speed
// does. The refusal boundary is therefore set by the cheapest table entry at or
// above the floor -- speed 9 on both architectures -- so the estimate
//   pixels * min(kAvifEncodeMsPerMpxBySpeed[6..10]) / 1000000
// is the largest budget that still admits, and one less is the smallest that
// refuses. (Before the budget-derived speed table this boundary was set by
// speed 8, because a sub-2s
// timeout pinned the speed there and 9/10 were unreachable.)
//
// The per-megapixel constant is duplicated here ON PURPOSE rather than derived
// from the writer: that is what makes the pair a tripwire on the table itself.
// It is per-architecture for the same reason the table is -- 64-bit ARM encodes
// roughly 2.8x faster, so a single hard-coded boundary would be wrong on one of
// the two lanes. Keep these in step with the cheapest entry of
// kAvifEncodeMsPerMpxBySpeed in avif_optimizer.cc.
#if defined(__aarch64__) || defined(_M_ARM64)
const int64 kAvifFastestMsPerMpx = 26;  // speed 9
#else
const int64 kAvifFastestMsPerMpx = 72;  // speed 9
#endif
const int64 kPuzzlePixels = 1023 * 766;
const int64 kPuzzleFastestEstimateMs =
    kPuzzlePixels * kAvifFastestMsPerMpx / 1000000;

// Boundary pair, part 1 of 2: JUST INSIDE the cutoff must be admitted.
//
// The pair pins the guard's actual threshold, not merely its two extremes.
// Both halves are decided by the same table entry -- the cheapest reachable
// speed -- which makes this a direct test of that entry's value, and of the
// arithmetic around it.
TEST_F(ImageTest, JpegToAvifAdmittedAtBudgetBoundaryTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  // estimate == budget: admitted (refusal requires estimate > budget).
  options->avif_conversion_timeout_ms = kPuzzleFastestEstimateMs;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();

  EXPECT_EQ(ContentType::kAvif, image->content_type()->type());
  EXPECT_EQ(IMAGE_AVIF,
            pagespeed::image_compression::ComputeImageType(image->Contents()));
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_JPEG));
}

// Boundary pair, part 2 of 2: ONE MILLISECOND TIGHTER must be refused.
// Same image, same speed, one millisecond less budget than the estimate.
TEST_F(ImageTest, JpegToAvifRefusedJustBelowBudgetBoundaryTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  // estimate > budget by exactly 1 ms: refused.
  options->avif_conversion_timeout_ms = kPuzzleFastestEstimateMs - 1;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();

  // AVIF was declined, so the guaranteed jpeg-recompress fallback served it.
  EXPECT_EQ(ContentType::kJpeg, image->content_type()->type());
  EXPECT_EQ(1, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_JPEG));
  // A refusal costs no CPU and produces no image, so it is NOT an overrun.
  EXPECT_EQ(0, conversion_var_checker.AvifOverruns(
                   Image::ConversionVariables::FROM_JPEG));
}

// The encode-budget contract, end to end: AvifTimeoutMs must be MONOTONE,
// and crossing the
// old 2000 ms speed cliff must not silently change the encode.
//
// This is the test that was missing. The timeout used to select the
// encoder speed on a fixed threshold in image.cc -- below 2000 ms speed 8,
// otherwise speed 6 -- while the writer's admission test estimated cost from
// that same speed. Speed 6 costs ~5x more per megapixel, so raising the
// timeout across 2000 ms admitted FEWER megapixels, and the shipped 5000 ms
// default admitted less than a "tighter" 1999 ms would have. Nothing covered
// the coupling, so nothing objected.
//
// Two properties are asserted over a sweep that straddles the old cliff:
//   1. admission never gets STRICTER as the budget grows; and
//   2. the produced bytes are IDENTICAL across the sweep -- the timeout no
//      longer moves the quality knob at all. Under the old design the
//      1999 -> 2000 step changed the encoder speed and therefore the output.
// The encode is deterministic here (single-threaded aom, identical settings),
// so byte equality is a legitimate assertion and a much sharper one than
// comparing sizes.
TEST_F(ImageTest, JpegToAvifTimeoutIsMonotoneAcrossOldSpeedCliffTest) {
  const int64 kBudgets[] = {1000, 1999, 2000, 2001, 5000};

  GoogleString first_output;
  int64 first_budget = 0;
  for (int64 budget : kBudgets) {
    Image::CompressionOptions* options = new Image::CompressionOptions;
    SetJpegRecompressionAndQuality(options);
    options->convert_jpeg_to_avif = true;
    options->preferred_avif = LIBAVIF_LOSSY;
    options->avif_quality = 75;
    options->avif_conversion_timeout_ms = budget;

    GoogleString buffer;
    ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
    image->output_size();

    // (1) Every budget in the sweep admits. Puzzle.jpg fits at the floor
    // speed even at the tightest budget here, so any refusal means the
    // budget got stricter as it grew.
    ASSERT_EQ(ContentType::kAvif, image->content_type()->type())
        << "AvifTimeoutMs " << budget
        << " refused an image that a smaller budget admitted";

    GoogleString output(image->Contents().data(), image->Contents().size());
    if (first_output.empty()) {
      first_output = output;
      first_budget = budget;
    } else {
      // (2) Same bytes, whichever side of the old 2000 ms cliff we are on.
      EXPECT_EQ(first_output.size(), output.size())
          << "AvifTimeoutMs " << budget << " produced a different-sized AVIF "
          << "than AvifTimeoutMs " << first_budget
          << ": the timeout is still moving the encoder speed";
      EXPECT_TRUE(first_output == output)
          << "AvifTimeoutMs " << budget << " produced different AVIF bytes "
          << "than AvifTimeoutMs " << first_budget;
    }
  }
}

// An admitted still encode that RUNS PAST its budget must be counted -- and
// its output must still be served.
//
// This is the case the admission guard structurally cannot prevent: the
// estimate said the image would fit, so it was let in, and an AV1 still encode
// cannot be interrupted once started (no deadline parameter, no cancel flag).
// The budget is therefore exceeded in reality and discovered only afterwards.
//
// Two things are asserted, and they pull in opposite directions on purpose:
//   1. the AVIF image is still produced and served -- discarding finished work
//      is the original defect this whole change removes; and
//   2. the overrun is nevertheless RECORDED, so it is not silent.
//
// It is recorded in a bucket of its own rather than in the timeout counter.
// The conversion SUCCEEDED, so `ok` is true here; feeding this into
// was_timed_out would trip UpdateConversionStats' DCHECK(!ok) in debug builds
// and would report a served image as a conversion that never happened.
//
// The overrun is manufactured with MockTimer deltas rather than a real slow
// encode, so the test is deterministic and does not depend on machine speed.
// The deltas are POSITIONAL -- consumed in NowUs() call order: the
// ConversionTimeoutHandler constructor, Start()'s Reset(), then Stop()'s
// TimeElapsedMs(). The still path consults no progress hook, so those three
// are the only clock reads in it.
TEST_F(ImageTest, JpegToAvifBudgetOverrunIsCountedAndOutputKeptTest) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  SetJpegRecompressionAndQuality(options);
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  // Generous enough that the ~348 ms estimate is admitted ...
  options->avif_conversion_timeout_ms = 5000;
  timer_.SetTimeDeltaUs(1);  // ctor (initial deadline)
  timer_.SetTimeDeltaUs(1);  // Start(): deadline re-baselined
  // ... but the clock then reports far more than 5000 ms actually elapsed.
  timer_.SetTimeDeltaUs(1000 * (options->avif_conversion_timeout_ms + 1000));

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kPuzzle, &buffer, options));
  image->output_size();

  // (1) The finished encode was KEPT and served as AVIF.
  EXPECT_EQ(ContentType::kAvif, image->content_type()->type());
  EXPECT_EQ(IMAGE_AVIF,
            pagespeed::image_compression::ComputeImageType(image->Contents()));
  EXPECT_LT(image->output_size(), image->input_size());

  // (2) ... and the overrun was recorded.
  EXPECT_EQ(1, conversion_var_checker.AvifOverruns(
                   Image::ConversionVariables::FROM_JPEG));

  // It is a SUCCESS that cost too much -- not a timeout, not a failure.
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_JPEG));
  EXPECT_EQ(0, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_JPEG));
}

// The third outcome: a codec FAILURE that is not a timeout.  An AVIF-sniffing
// input whose payload is truncated passes format detection and then fails
// inside the frame reader, which is the early-return path in
// Image::RewriteToAvif that is easiest to leave uninstrumented (and was).
TEST_F(ImageTest, AvifRecompressFailureIsCounted) {
  // First produce a genuine AVIF to truncate.
  Image::CompressionOptions* enc_options = new Image::CompressionOptions;
  SetJpegRecompressionAndQuality(enc_options);
  enc_options->convert_jpeg_to_avif = true;
  enc_options->preferred_avif = LIBAVIF_LOSSY;
  enc_options->avif_quality = 75;
  GoogleString enc_buffer;
  ImagePtr encoded(ReadFromFileWithOptions(kPuzzle, &enc_buffer, enc_options));
  encoded->output_size();
  ASSERT_EQ(ContentType::kAvif, encoded->content_type()->type());
  GoogleString avif_bytes(encoded->Contents().data(),
                          encoded->Contents().size());
  ASSERT_GT(avif_bytes.size(), static_cast<size_t>(64));

  // Truncate to the first half: still sniffs as AVIF (the ftyp box is intact),
  // no longer decodable.
  GoogleString truncated = avif_bytes.substr(0, avif_bytes.size() / 2);
  ASSERT_EQ(IMAGE_AVIF,
            pagespeed::image_compression::ComputeImageType(truncated));

  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->recompress_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  ImagePtr image(NewImage(truncated, "truncated.avif", GTestTempDir(), options,
                          &timer_, &message_handler_));
  image->output_size();

  // The failure is counted in the AVIF->AVIF bucket, as a failure rather than
  // a timeout.
  EXPECT_EQ(1, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_AVIF));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_AVIF));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_AVIF));
}

TEST_F(ImageTest, WebpNonLaFromJpgTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->webp_quality = 75;
  // Note that jpeg->webp cannot return a lossless webp.
  CheckImageFromFile(kPuzzle, IMAGE_JPEG, IMAGE_WEBP_LOSSLESS_OR_ALPHA,
                     IMAGE_WEBP, IMAGE_JPEG,
                     8,     // Min bytes to bother checking file type at all.
                     6468,  // Specific to this test
                     1023, 766, 241260, true);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 1, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, DrawImage) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  GoogleString buf1;
  ImagePtr image1(ReadFromFileWithOptions(kBikeCrash, &buf1, options));
  ImageDim image_dim1;
  image1->Dimensions(&image_dim1);

  options = new Image::CompressionOptions();
  options->recompress_png = true;
  GoogleString buf2;
  ImagePtr image2(ReadFromFileWithOptions(kCuppa, &buf2, options));
  ImageDim image_dim2;
  image2->Dimensions(&image_dim2);

  int width = std::max(image_dim1.width(), image_dim2.width());
  int height = image_dim1.height() + image_dim2.height();
  ASSERT_GT(width, 0);
  ASSERT_GT(height, 0);
  options = new Image::CompressionOptions();
  options->recompress_png = true;
  ImagePtr canvas(BlankImageWithOptions(width, height, IMAGE_PNG,
                                        GTestTempDir(), &timer_,
                                        &message_handler_, options));
  EXPECT_TRUE(canvas->DrawImage(image1.get(), 0, 0));
  EXPECT_TRUE(canvas->DrawImage(image2.get(), 0, image_dim1.height()));
  // The combined image should be bigger than either of the components, but
  // smaller than their unoptimized sum.
  EXPECT_GT(canvas->output_size(), image1->output_size());
  EXPECT_GT(canvas->output_size(), image2->output_size());
  EXPECT_GT(image1->input_size() + image2->input_size(), canvas->output_size());
}

// Offsets outside the canvas are rejected, including negative ones.
TEST_F(ImageTest, DrawImageRejectsOutOfBoundsOffsets) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  GoogleString buf1;
  ImagePtr image1(ReadFromFileWithOptions(kBikeCrash, &buf1, options));
  ImageDim image_dim1;
  image1->Dimensions(&image_dim1);

  options = new Image::CompressionOptions();
  options->recompress_png = true;
  ImagePtr canvas(BlankImageWithOptions(
      image_dim1.width() + 10, image_dim1.height() + 10, IMAGE_PNG,
      GTestTempDir(), &timer_, &message_handler_, options));
  EXPECT_FALSE(canvas->DrawImage(image1.get(), -1, 0));
  EXPECT_FALSE(canvas->DrawImage(image1.get(), 0, -1));
  EXPECT_FALSE(canvas->DrawImage(image1.get(), -100000, -100000));
  EXPECT_FALSE(canvas->DrawImage(image1.get(), 11, 0));
  EXPECT_FALSE(canvas->DrawImage(image1.get(), 0, 11));
  EXPECT_TRUE(canvas->DrawImage(image1.get(), 10, 10));
}

// Make sure that the image produced by 'DrawImage()' is accurate for every
// pixel.
TEST_F(ImageTest, DrawImageDetails) {
  GoogleString buf1, buf2;
  uint8_t* image1_pixels = nullptr;
  uint8_t* image2_pixels = nullptr;
  uint8_t* canvas_pixels = nullptr;
  PixelFormat image1_format, image2_format, canvas_format;
  size_t image1_width, image2_width, canvas_width;
  size_t image1_height, image2_height, canvas_height;
  size_t image1_stride, image2_stride, canvas_stride;
  Image::CompressionOptions* image1_options = new Image::CompressionOptions();
  Image::CompressionOptions* image2_options = new Image::CompressionOptions();
  Image::CompressionOptions* canvas_options = new Image::CompressionOptions();
  canvas_options->recompress_png = true;

  // 'kIronChef' is an RGB GIF image while 'kCuppaTransparent' is a grayscale
  // transparent PNG image.
  ImagePtr image1(ReadFromFileWithOptions(kIronChef, &buf1, image1_options));
  ImagePtr image2(
      ReadFromFileWithOptions(kCuppaTransparent, &buf2, image2_options));

  ASSERT_TRUE(ReadImage(pagespeed::image_compression::IMAGE_GIF, buf1.data(),
                        buf1.length(), reinterpret_cast<void**>(&image1_pixels),
                        &image1_format, &image1_width, &image1_height,
                        &image1_stride, &message_handler_));

  ASSERT_TRUE(ReadImage(pagespeed::image_compression::IMAGE_PNG, buf2.data(),
                        buf2.length(), reinterpret_cast<void**>(&image2_pixels),
                        &image2_format, &image2_width, &image2_height,
                        &image2_stride, &message_handler_));

  int width = std::max(image1_width, image2_width);
  int height = image1_height + image2_height;
  ImagePtr canvas(BlankImageWithOptions(width, height, IMAGE_PNG,
                                        GTestTempDir(), &timer_,
                                        &message_handler_, canvas_options));
  EXPECT_TRUE(canvas->DrawImage(image1.get(), 0, 0));
  EXPECT_TRUE(canvas->DrawImage(image2.get(), 0, image1_height));

  ASSERT_TRUE(ReadImage(pagespeed::image_compression::IMAGE_PNG,
                        canvas->Contents().data(), canvas->Contents().length(),
                        reinterpret_cast<void**>(&canvas_pixels),
                        &canvas_format, &canvas_width, &canvas_height,
                        &canvas_stride, &message_handler_));

  CompareImageRegions(image1_pixels, image1_format, image1_stride, 0, 0,
                      canvas_pixels, canvas_format, canvas_stride, 0, 0,
                      image1_width, image1_height, &message_handler_);

  CompareImageRegions(image2_pixels, image2_format, image2_stride, 0, 0,
                      canvas_pixels, canvas_format, canvas_stride, 0,
                      image1_height, image2_width, image2_height,
                      &message_handler_);

  free(image1_pixels);
  free(image2_pixels);
  free(canvas_pixels);
}

// Writes a side x side RGB PNG whose pixels are derived from 'seed', so that
// every seed gives a different image.
GoogleString MakeSeededPng(int side, int seed, MessageHandler* handler) {
  GoogleString png;
  pagespeed::image_compression::PngCompressParams config(
      /*try_best_compression=*/false, /*is_progressive=*/false);
  std::unique_ptr<pagespeed::image_compression::ScanlineWriterInterface> writer(
      pagespeed::image_compression::CreateScanlineWriter(
          pagespeed::image_compression::IMAGE_PNG,
          pagespeed::image_compression::RGB_888, side, side, &config, &png,
          handler));
  if (writer == nullptr) {
    return GoogleString();
  }
  std::vector<uint8_t> line(side * 3);
  for (int row = 0; row < side; ++row) {
    for (int col = 0; col < side; ++col) {
      line[col * 3] = static_cast<uint8_t>(seed * 7 + col);
      line[col * 3 + 1] = static_cast<uint8_t>(seed * 13 + row);
      line[col * 3 + 2] = static_cast<uint8_t>(seed);
    }
    if (!writer->WriteNextScanline(line.data())) {
      return GoogleString();
    }
  }
  if (!writer->FinalizeWrite()) {
    return GoogleString();
  }
  return png;
}

// Draws 'count' distinct side x side images in a vertical strip and returns
// the canvas pixel work it took, including encoding the result.
int64 VerticalStripWork(int count, int side, Timer* timer,
                        MessageHandler* handler) {
  std::vector<GoogleString> pngs;
  pngs.reserve(count);  // The images keep pointers into these strings.
  for (int i = 0; i < count; ++i) {
    pngs.push_back(MakeSeededPng(side, i, handler));
    EXPECT_FALSE(pngs.back().empty());
  }
  std::vector<std::unique_ptr<Image>> images;
  for (int i = 0; i < count; ++i) {
    images.emplace_back(NewImage(pngs[i], StrCat("strip", i, ".png"),
                                 GTestTempDir(), new Image::CompressionOptions(),
                                 timer, handler));
  }
  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  std::unique_ptr<Image> canvas(BlankImageWithOptions(
      side, side * count, IMAGE_PNG, GTestTempDir(), timer, handler, options));
  EXPECT_TRUE(canvas != nullptr);
  if (canvas == nullptr) {
    return 0;
  }
  for (int i = 0; i < count; ++i) {
    EXPECT_TRUE(canvas->DrawImage(images[i].get(), 0, side * i)) << i;
  }
  EXPECT_FALSE(canvas->Contents().empty());
  return ImageTestingPeer::CanvasPixelWork(canvas.get());
}

// Drawing twice as many images onto a canvas twice as large must cost about
// twice the pixel work, not four times: each image is drawn once onto one
// canvas, which is filled and encoded once.
TEST_F(ImageTest, DrawImageWorkIsLinearInImageCount) {
  constexpr int kSide = 16;
  constexpr int kCount = 24;
  const int64 work = VerticalStripWork(kCount, kSide, &timer_,
                                       &message_handler_);
  const int64 work_doubled = VerticalStripWork(2 * kCount, kSide, &timer_,
                                               &message_handler_);
  ASSERT_GT(work, 0);
  // A small constant allowance (one image) for fixed costs.
  EXPECT_LE(work_doubled, 2 * work + kSide * kSide) << work << " vs "
                                                    << work_doubled;
}

// Reading the output between draws encodes the canvas; a later draw must
// keep what was drawn before.
TEST_F(ImageTest, DrawImageAfterReadingOutputKeepsEarlierDraws) {
  constexpr int kSide = 8;
  const GoogleString png1 = MakeSeededPng(kSide, 1, &message_handler_);
  const GoogleString png2 = MakeSeededPng(kSide, 2, &message_handler_);
  ImagePtr image1(NewImage(png1, "first.png", GTestTempDir(),
                           new Image::CompressionOptions(), &timer_,
                           &message_handler_));
  ImagePtr image2(NewImage(png2, "second.png", GTestTempDir(),
                           new Image::CompressionOptions(), &timer_,
                           &message_handler_));
  ImagePtr canvas(BlankImageWithOptions(kSide, 2 * kSide, IMAGE_PNG,
                                        GTestTempDir(), &timer_,
                                        &message_handler_,
                                        new Image::CompressionOptions()));
  ASSERT_TRUE(canvas != nullptr);
  ASSERT_TRUE(canvas->DrawImage(image1.get(), 0, 0));
  EXPECT_FALSE(canvas->Contents().empty());
  ASSERT_TRUE(canvas->DrawImage(image2.get(), 0, kSide));

  uint8_t* pixels[3] = {nullptr, nullptr, nullptr};
  PixelFormat formats[3];
  size_t widths[3], heights[3], strides[3];
  const GoogleString canvas_png(canvas->Contents().data(),
                                canvas->Contents().size());
  const GoogleString* sources[3] = {&png1, &png2, &canvas_png};
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(ReadImage(pagespeed::image_compression::IMAGE_PNG,
                          sources[i]->data(), sources[i]->length(),
                          reinterpret_cast<void**>(&pixels[i]), &formats[i],
                          &widths[i], &heights[i], &strides[i],
                          &message_handler_));
  }
  EXPECT_EQ(static_cast<size_t>(kSide), widths[2]);
  EXPECT_EQ(static_cast<size_t>(2 * kSide), heights[2]);
  CompareImageRegions(pixels[0], formats[0], strides[0], 0, 0, pixels[2],
                      formats[2], strides[2], 0, 0, kSide, kSide,
                      &message_handler_);
  CompareImageRegions(pixels[1], formats[1], strides[1], 0, 0, pixels[2],
                      formats[2], strides[2], 0, kSide, kSide, kSide,
                      &message_handler_);
  for (uint8_t* p : pixels) {
    free(p);
  }
}

TEST_F(ImageTest, BlankTransparentImage) {
  int width = 1000, height = 1000;
  Image::CompressionOptions* options = new Image::CompressionOptions();

  options->use_transparent_for_blank_image = true;
  ImagePtr blank(BlankImageWithOptions(width, height, IMAGE_PNG, GTestTempDir(),
                                       &timer_, &message_handler_, options));
  bool loaded = blank->EnsureLoaded(false);
  EXPECT_EQ(loaded, true);
  EXPECT_GT(blank->Contents().size(), 0);

  ImageDim blank_dim;
  blank->Dimensions(&blank_dim);
  EXPECT_EQ(blank_dim.width(), width);
  EXPECT_EQ(blank_dim.height(), height);
}

TEST_F(ImageTest, BlankImageWithBadDimensionsReturnsNull) {
  // Characterization test: green both before and after the null-blank-image
  // consumer guards.  It pins the producer contract those guards rely on:
  // BlankImageWithOptions fails for dimensions the PNG writer rejects (see
  // PngScanlineWriter::InitWithStatus and libpng's own IHDR validation).
  //
  // A negative width wraps to a huge size_t at the writer boundary and is
  // rejected by libpng's IHDR validation (logged at info/error level), so
  // BlankImageWithOptions returns nullptr in all build modes.
  Image::CompressionOptions* options = new Image::CompressionOptions();
  ImagePtr blank(BlankImageWithOptions(-5, 100, IMAGE_PNG, GTestTempDir(),
                                       &timer_, &message_handler_, options));
  EXPECT_EQ(nullptr, blank.get());

  // Zero dimensions trip the writer's explicit width/height < 1 check, which
  // logs via PS_LOG_DFATAL: in opt builds (NDEBUG) that degrades to
  // PS_LOG_ERROR and BlankImageWithOptions returns nullptr, while in debug
  // builds it is a FatalError (LOG(FATAL)) and aborts.  Same #ifdef idiom as
  // the other PS_LOG_DFATAL tests in the tree (e.g. png_optimizer_test.cc).
#ifdef NDEBUG
  options = new Image::CompressionOptions();
  blank.reset(BlankImageWithOptions(0, 0, IMAGE_PNG, GTestTempDir(), &timer_,
                                    &message_handler_, options));
  EXPECT_EQ(nullptr, blank.get());
#else
  EXPECT_DEATH(
      BlankImageWithOptions(0, 0, IMAGE_PNG, GTestTempDir(), &timer_,
                            &message_handler_, new Image::CompressionOptions()),
      "dimensions are not positive");
#endif
}

TEST_F(ImageTest, ResizeTo) {
  GoogleString buf;
  ImagePtr image(ReadImageFromFile(IMAGE_JPEG, kPuzzle, &buf, false));
  ImageDim new_dim;
  new_dim.set_width(10);
  new_dim.set_height(10);
  ASSERT_TRUE(image->ResizeTo(new_dim));

  ExpectEmptyOutput(image.get());
  ExpectContentType(IMAGE_JPEG, image.get());
}

TEST_F(ImageTest, CompressJpegUsingLossyOrLossless) {
  Image::CompressionOptions* options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  GoogleString buffer;

  // Input image quality is 50. When jpeg_quality is set to -1, lossless
  // will be used and the quality of the input image will be preserved.
  options->jpeg_quality = -1;
  ImagePtr image(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_EQ(50, JpegUtils::GetImageQualityFromImage(image->Contents().data(),
                                                    image->Contents().size(),
                                                    &message_handler_));

  // When jpeg_num_progressive_scans > 0, lossy will be used and the quality
  // will be set to the minimum of input quality and jpeg_quality.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->jpeg_num_progressive_scans = 1;
  options->jpeg_quality = 51;
  buffer.clear();
  image.reset(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_EQ(50, JpegUtils::GetImageQualityFromImage(image->Contents().data(),
                                                    image->Contents().size(),
                                                    &message_handler_));

  // When jpeg_quality is less than input quality, lossy will be used and the
  // output quality is the minimum of them.
  options = new Image::CompressionOptions();
  SetJpegRecompressionAndQuality(options);
  options->jpeg_quality = 49;
  buffer.clear();
  image.reset(ReadFromFileWithOptions(kAppSegments, &buffer, options));
  EXPECT_GT(buffer.size(), image->output_size());
  EXPECT_EQ(49, JpegUtils::GetImageQualityFromImage(image->Contents().data(),
                                                    image->Contents().size(),
                                                    &message_handler_));
}

void SetBaseJpegOptions(Image::CompressionOptions* options) {
  options->preferred_webp = WEBP_LOSSY;
  options->allow_webp_alpha = true;
  options->convert_gif_to_png = true;
  options->convert_png_to_jpeg = true;
  options->webp_quality = 75;
  options->webp_animated_quality = 75;
  options->jpeg_quality = 85;
}

TEST_F(ImageTest, IgnoreTimeoutWhenFinishingWebp) {
  // Get the jpeg reference image
  Image::CompressionOptions* jpeg_options = new Image::CompressionOptions;
  SetBaseJpegOptions(jpeg_options);

  GoogleString jpeg_buffer;
  ImagePtr jpeg_image(
      ReadFromFileWithOptions(kBikeCrash, &jpeg_buffer, jpeg_options));

  jpeg_image->output_size();
  EXPECT_EQ(ContentType::kJpeg, jpeg_image->content_type()->type());

  // Get the webp reference image
  Image::CompressionOptions* webp_options = new Image::CompressionOptions;
  SetBaseJpegOptions(webp_options);
  webp_options->convert_jpeg_to_webp = true;
  webp_options->webp_conversion_timeout_ms = 1;
  GoogleString webp_buffer;
  ImagePtr webp_image(
      ReadFromFileWithOptions(kBikeCrash, &webp_buffer, webp_options));

  webp_image->output_size();
  EXPECT_EQ(ContentType::kWebp, webp_image->content_type()->type());

  // Make sure that if the timeout occurs before the first byte is
  // written, we do indeed time out.
  Image::CompressionOptions* timed_out_webp_options =
      new Image::CompressionOptions;
  SetBaseJpegOptions(timed_out_webp_options);
  timed_out_webp_options->convert_jpeg_to_webp = true;
  timed_out_webp_options->webp_conversion_timeout_ms = 1;

  GoogleString timed_out_webp_buffer;
  ImagePtr timed_out_webp_image(ReadFromFileWithOptions(
      kBikeCrash, &timed_out_webp_buffer, timed_out_webp_options));
  timer_.SetTimeMs(10);
  timer_.SetTimeDeltaUs(1);  // When setting deadline
  timer_.SetTimeDeltaUs(1);  // Before attempting webp lossless
  timer_.SetTimeDeltaUs(1);
  timer_.SetTimeDeltaUs(2000);

  timed_out_webp_image->output_size();
  EXPECT_EQ(ContentType::kJpeg, timed_out_webp_image->content_type()->type());
  EXPECT_EQ(jpeg_image->Contents(), timed_out_webp_image->Contents());

  // Test that if we time out after the first output byte is emitted, we keep
  // going with the webp output.
  Image::CompressionOptions* almost_done_webp_options =
      new Image::CompressionOptions;
  SetBaseJpegOptions(almost_done_webp_options);
  almost_done_webp_options->convert_jpeg_to_webp = true;
  almost_done_webp_options->webp_conversion_timeout_ms = 1;

  const char* kSomeData = "some data";
  GoogleString almost_done_webp_buffer;
  ImagePtr almost_done_webp_image(ReadFromFileWithOptions(
      kBikeCrash, &almost_done_webp_buffer, almost_done_webp_options));
  timer_.SetTimeMs(20);
  timer_.SetTimeDeltaUs(1);  // When setting deadline
  timer_.SetTimeDeltaUs(1);  // Before attempting webp lossless
  timer_.SetTimeDeltaUs(1);
  timer_.SetTimeDeltaUs(1);
  timer_.SetTimeDeltaUs(1);
  timer_.SetTimeDeltaUs(1);
  // We need to specify the template typenames explicitly below
  // because the compiler can't decide whether to use this test class
  // or its base class, ImageTest.
  timer_.SetTimeDeltaUsWithCallback(
      2000,
      MakeFunction<ImageTest_IgnoreTimeoutWhenFinishingWebp_Test, const char*,
                   GoogleString*>(
          this, &ImageTest_IgnoreTimeoutWhenFinishingWebp_Test::WriteToBuffer,
          kSomeData, GetOutputContents(almost_done_webp_image.get())));

  almost_done_webp_image->output_size();
  EXPECT_EQ(ContentType::kWebp, almost_done_webp_image->content_type()->type());
  GoogleString expected = kSomeData;
  expected.append(webp_image->Contents().as_string());
  EXPECT_EQ(expected, almost_done_webp_image->Contents());
}

TEST_F(ImageTest, AnimatedGifToWebpTest) {
  ConversionVarChecker conversion_var_checker(options_.get());
  options_->webp_animated_quality = 25;
  options_->allow_webp_animated = true;
  options_->preferred_webp = WEBP_ANIMATED;
  CheckImageFromFile(kCradle, IMAGE_GIF, IMAGE_WEBP_ANIMATED,
                     8,  // Min bytes to bother checking file type at all.
                     ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize * 2,
                     200, 150, 583374, true);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 1, 0,  // gif animated
                              true);
}

// An animated GIF conversion that is still encoding frames when the default
// WebP timeout passes is abandoned, and the GIF is left unconverted.
TEST_F(ImageTest, AnimatedGifToWebpTimesOutAtDefaultTimeout) {
  ASSERT_LT(0, RewriteOptions::kDefaultImageWebpTimeoutMs);
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;
  options->webp_conversion_timeout_ms =
      RewriteOptions::kDefaultImageWebpTimeoutMs;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  timer_.SetTimeDeltaUs(1);  // When creating the timeout handler
  timer_.SetTimeDeltaUs(1);  // When setting deadline
  timer_.SetTimeDeltaUs(     // During conversion
      1000 * options->webp_conversion_timeout_ms + 1);
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(buffer, image->Contents());
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              1, 0, 0,  // gif animated
                              true);
}

// kCradle has 36 frames. An animation over the frame cap is left unconverted;
// one at the cap is still converted.
TEST_F(ImageTest, AnimatedGifOverFrameCapNotConverted) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;
  options->max_animated_frames = 35;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(buffer, image->Contents());
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 1,  // gif animated
                              true);
}

// Same cap on the animated GIF to AVIF path.
TEST_F(ImageTest, AnimatedGifOverFrameCapNotConvertedToAvif) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_avif =
      pagespeed::image_compression::LIBAVIF_ANIMATED;
  options->allow_avif_animated = true;
  options->avif_animated_quality = 50;
  options->max_animated_frames = 35;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(buffer, image->Contents());
  EXPECT_EQ(1, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
}

// A low-resolution preview is never an animation, so the animated AVIF
// conversion is not attempted for it.
TEST_F(ImageTest, AnimatedGifLowResNotConvertedToAvif) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_avif = pagespeed::image_compression::LIBAVIF_ANIMATED;
  options->allow_avif_animated = true;
  options->avif_animated_quality = 50;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->SetTransformToLowRes();
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(buffer, image->Contents());
  EXPECT_EQ(0, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
}

// How often an animation is played.  0 is for ever.
struct LoopCase {
  int gif_count;  // In the loop block of the GIF; -1 is no loop block.
  int plays;
};

// A browser shows an animated GIF once, and then repeats it as often as its
// loop block says.  WebP has room for 65535 plays, so there the last count of a
// GIF is one play short, and in AVIF too, where the same count is written.
const LoopCase kLoopCases[] = {{-1, 1}, {0, 0},         {1, 2},
                               {3, 4},  {65534, 65535}, {65535, 65535}};

// Puts a loop block with this count, or none, into kCradle.
GoogleString WithLoopCount(const GoogleString& gif, int count) {
  const GoogleString start(StrCat(StringPiece("\x21\xff\x0b", 3), "NETSCAPE2.0",
                                  StringPiece("\x03\x01", 2)));
  const size_t kLoopBlockSize = 19;
  const size_t pos = gif.find(start);
  CHECK(pos != GoogleString::npos);
  GoogleString out(gif);
  if (count < 0) {
    out.erase(pos, kLoopBlockSize);
  } else {
    out[pos + start.size()] = static_cast<char>(count & 0xff);
    out[pos + start.size() + 1] = static_cast<char>(count >> 8);
  }
  return out;
}

// The plays in the ANIM chunk of a WebP: after its name and size (4 bytes
// each) and the background colour (4 bytes), little-endian.
int WebpPlays(StringPiece webp) {
  const size_t pos = webp.find("ANIM");
  CHECK(pos != StringPiece::npos);
  return static_cast<uint8_t>(webp.at(pos + 12)) |
         static_cast<uint8_t>(webp.at(pos + 13)) << 8;
}

// The plays of an AVIF, as libavif reads it: its count is of the repetitions
// after the first play.
int AvifPlays(StringPiece avif) {
  avifDecoder* decoder = avifDecoderCreate();
  CHECK_EQ(
      AVIF_RESULT_OK,
      avifDecoderSetIOMemory(
          decoder, reinterpret_cast<const uint8_t*>(avif.data()), avif.size()));
  CHECK_EQ(AVIF_RESULT_OK, avifDecoderParse(decoder));
  const int repetitions = decoder->repetitionCount;
  avifDecoderDestroy(decoder);
  CHECK_NE(AVIF_REPETITION_COUNT_UNKNOWN, repetitions);
  return repetitions == AVIF_REPETITION_COUNT_INFINITE ? 0 : repetitions + 1;
}

TEST_F(ImageTest, AnimatedGifToAvifKeepsLoopCount) {
  GoogleString cradle;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kCradle).c_str(),
                            &cradle, &message_handler_));
  for (const LoopCase& loop : kLoopCases) {
    SCOPED_TRACE(loop.gif_count);
    Image::CompressionOptions* options = new Image::CompressionOptions;
    options->preferred_avif = pagespeed::image_compression::LIBAVIF_ANIMATED;
    options->allow_avif_animated = true;
    options->avif_animated_quality = 50;
    const GoogleString gif = WithLoopCount(cradle, loop.gif_count);
    ImagePtr image(NewImage(gif, "loop.gif", GTestTempDir(), options, &timer_,
                            &message_handler_));
    image->output_size();
    ASSERT_EQ(IMAGE_AVIF_ANIMATED, image->image_type());
    EXPECT_EQ(loop.plays, AvifPlays(image->Contents()));
  }
}

TEST_F(ImageTest, AnimatedGifToWebpKeepsLoopCount) {
  GoogleString cradle;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kCradle).c_str(),
                            &cradle, &message_handler_));
  for (const LoopCase& loop : kLoopCases) {
    SCOPED_TRACE(loop.gif_count);
    Image::CompressionOptions* options = new Image::CompressionOptions;
    options->preferred_webp = WEBP_ANIMATED;
    options->allow_webp_animated = true;
    options->webp_animated_quality = 25;
    const GoogleString gif = WithLoopCount(cradle, loop.gif_count);
    ImagePtr image(NewImage(gif, "loop.gif", GTestTempDir(), options, &timer_,
                            &message_handler_));
    image->output_size();
    ASSERT_EQ(IMAGE_WEBP_ANIMATED, image->image_type());
    EXPECT_EQ(loop.plays, WebpPlays(image->Contents()));
  }
}

// kCradle has 36 frames, the most the AVIF writer encodes.
TEST_F(ImageTest, AnimatedGifAtAvifFrameLimitConvertedToAvif) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_avif = pagespeed::image_compression::LIBAVIF_ANIMATED;
  options->allow_avif_animated = true;
  options->avif_animated_quality = 50;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kAvif, image->content_type()->type());
  EXPECT_EQ(IMAGE_AVIF_ANIMATED, image->image_type());
  EXPECT_EQ(1, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
}

// One frame more, and the animation is not converted to AVIF. With no other
// conversion allowed the original is kept, and nothing of an AVIF is left.
TEST_F(ImageTest, AnimatedGifOverAvifFrameLimitNotConvertedToAvif) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->preferred_avif = pagespeed::image_compression::LIBAVIF_ANIMATED;
  options->allow_avif_animated = true;
  options->avif_animated_quality = 50;

  GoogleString cradle;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kCradle).c_str(), &cradle,
      &message_handler_));
  const GoogleString buffer = AppendCopyOfLastGifFrame(cradle);
  ASSERT_LT(cradle.size(), buffer.size());
  ImagePtr image(NewImage(buffer, "long.gif", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(buffer, image->Contents());
  EXPECT_EQ(1, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifTimeouts(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
}

// The AVIF limit does not touch the animated WebP conversion: the same
// 37-frame animation is served as animated WebP when that is allowed too.
TEST_F(ImageTest, AnimatedGifOverAvifFrameLimitFallsBackToWebp) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;
  options->preferred_avif = pagespeed::image_compression::LIBAVIF_ANIMATED;
  options->allow_avif_animated = true;
  options->avif_animated_quality = 50;

  GoogleString cradle;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kCradle).c_str(), &cradle,
      &message_handler_));
  const GoogleString buffer = AppendCopyOfLastGifFrame(cradle);
  ASSERT_LT(cradle.size(), buffer.size());
  ImagePtr image(NewImage(buffer, "long.gif", GTestTempDir(), options, &timer_,
                          &message_handler_));
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  EXPECT_EQ(IMAGE_WEBP_ANIMATED, image->image_type());
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 1, 0,  // gif animated
                              true);
  EXPECT_EQ(1, conversion_var_checker.AvifFailures(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
  EXPECT_EQ(0, conversion_var_checker.AvifSuccesses(
                   Image::ConversionVariables::FROM_GIF_ANIMATED));
}

// The animation made for the two tests above really has 37 frames: a frame
// cap of 36 stops its conversion, and one of 37 does not.
TEST_F(ImageTest, AppendCopyOfLastGifFrameAddsOneFrame) {
  GoogleString cradle;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kCradle).c_str(), &cradle,
      &message_handler_));
  const GoogleString buffer = AppendCopyOfLastGifFrame(cradle);
  for (int cap = 36; cap <= 37; ++cap) {
    Image::CompressionOptions* options = new Image::CompressionOptions;
    options->webp_animated_quality = 25;
    options->allow_webp_animated = true;
    options->preferred_webp = WEBP_ANIMATED;
    options->max_animated_frames = cap;
    ImagePtr image(NewImage(buffer, "long.gif", GTestTempDir(), options,
                            &timer_, &message_handler_));
    image->output_size();
    EXPECT_EQ(cap == 36 ? ContentType::kGif : ContentType::kWebp,
              image->content_type()->type())
        << cap;
  }
}

TEST_F(ImageTest, AnimatedGifAtFrameCapConverted) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;
  options->max_animated_frames = 36;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 1, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, AnimatedGifFrameCapDisabled) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;
  options->max_animated_frames = 0;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
}

// Animated GIF to WebP conversion shares the per-image conversion-attempt
// budget with the other conversions.
TEST_F(ImageTest, AnimatedGifToWebpHonoursConversionAttemptLimit) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  ConversionVarChecker conversion_var_checker(options);
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;
  // Pre-exhaust the budget (kMaxConversionAttempts is 3).
  options->conversions_attempted = 3;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kGif, image->content_type()->type());
  EXPECT_EQ(buffer, image->Contents());
  EXPECT_EQ(3, options->conversions_attempted);
  conversion_var_checker.Test(0, 0, 0,  // gif
                              0, 0, 0,  // png
                              0, 0, 0,  // jpeg
                              0, 0, 0,  // gif animated
                              true);
}

TEST_F(ImageTest, AnimatedGifToWebpConsumesConversionAttempt) {
  Image::CompressionOptions* options = new Image::CompressionOptions;
  options->webp_animated_quality = 25;
  options->allow_webp_animated = true;
  options->preferred_webp = WEBP_ANIMATED;

  GoogleString buffer;
  ImagePtr image(ReadFromFileWithOptions(kCradle, &buffer, options));
  image->output_size();
  EXPECT_EQ(ContentType::kWebp, image->content_type()->type());
  EXPECT_EQ(1, options->conversions_attempted);
}

}  // namespace

// ----------------------------------------------------------------------------
// C2PA / Content-Credentials preserve-by-default.
//
// Two mechanisms, exercised through ImageImpl::ComputeOutputContents():
//  * Codec carry (jpeg_optimizer.cc): a JPEG that is recompressed but NOT resized
//    and NOT format-converted keeps its APP11/JUMBF manifest THROUGH the re-encode
//    (optimize AND preserve).
//  * Detect-and-skip fallback (the gate): for paths the codec cannot carry -- resize
//    (any format), JPEG->WebP, PNG/GIF -- a manifest-bearing image is served from the
//    ORIGINAL bytes byte-for-byte (skip-not-strip). Detection is a conservative byte
//    scan, so a spliced marker suffices and the tests stay hermetic (no real signing).
// ----------------------------------------------------------------------------

namespace {

// Splices a minimal JUMBF/C2PA stub into an APP11 (0xFF 0xEB) JPEG segment right
// after the SOI marker (0xFF 0xD8). The JPEG decoder ignores the unknown APP11
// segment, so the recompress path still yields a valid JPEG (without the
// segment) when preservation is off.
GoogleString SpliceC2paApp11IntoJpeg(const GoogleString& jpeg) {
  EXPECT_GE(jpeg.size(), static_cast<size_t>(2));
  EXPECT_EQ('\xFF', jpeg[0]);
  EXPECT_EQ('\xD8', jpeg[1]);
  const GoogleString payload =
      "JP"
      "jumb"
      "jumd"
      "c2pa";
  const size_t seg_len = payload.size() + 2;  // +2 for the length field itself.
  GoogleString out;
  out.append(jpeg.data(), 2);  // SOI.
  out.push_back('\xFF');       // APP11 marker...
  out.push_back('\xEB');       // ...0xFF 0xEB.
  out.push_back(static_cast<char>((seg_len >> 8) & 0xFF));
  out.push_back(static_cast<char>(seg_len & 0xFF));
  out.append(payload);
  out.append(jpeg.data() + 2, jpeg.size() - 2);  // Rest of the original JPEG.
  return out;
}

// ---- Opt-in PNG carry-through fixtures (ImageProvenanceCarry) ----
// The detector + ExtractPngC2paChunks key off a "jumb"/"jumd"/"c2pa" JUMBF byte
// signature inside a caBX chunk, so a spliced stub trips them without any real
// signing -- the tests stay hermetic.

// CRC-32 (ISO 3309 / PNG) over a byte range. PNG chunk CRCs cover the 4-byte type
// plus the data; a real CRC keeps the spliced caBX chunk valid so libpng decodes
// the image cleanly (a bad ancillary-chunk CRC would warn under the strict
// handler).
uint32_t PngCrc32(const char* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= static_cast<unsigned char>(data[i]);
    for (int b = 0; b < 8; ++b) {
      crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1u) + 1u));
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

void AppendBE32(uint32_t v, GoogleString* out) {
  out->push_back(static_cast<char>((v >> 24) & 0xFF));
  out->push_back(static_cast<char>((v >> 16) & 0xFF));
  out->push_back(static_cast<char>((v >> 8) & 0xFF));
  out->push_back(static_cast<char>(v & 0xFF));
}

// Builds a valid caBX (C2PA box) PNG chunk carrying the JUMBF signature, framed
// as length(BE32) + "caBX" + data + crc(BE32). `extra_data_bytes` pads the chunk
// data so a large (>64KB) single-chunk manifest can be exercised. The exact bytes
// are what ExtractPngC2paChunks captures and the carry path must re-insert.
GoogleString MakeCaBxChunk(size_t extra_data_bytes) {
  GoogleString type_and_data;
  type_and_data.append("caBX");                    // PNG C2PA chunk type.
  type_and_data.append("JP");                      // JUMBF superbox tag.
  type_and_data.append("jumb");                    // detector token.
  type_and_data.append("jumd");                    // detector token.
  type_and_data.append("c2pa");                    // detector token.
  type_and_data.append(extra_data_bytes, '\x7E');  // opaque manifest padding.
  const uint32_t data_len = static_cast<uint32_t>(type_and_data.size() - 4);
  GoogleString chunk;
  AppendBE32(data_len, &chunk);
  chunk.append(type_and_data);
  AppendBE32(PngCrc32(type_and_data.data(), type_and_data.size()), &chunk);
  return chunk;
}

// Splices a caBX C2PA chunk into a PNG immediately after the IHDR chunk (the first
// chunk after the 8-byte signature), where ancillary chunks legitimately live.
// The unknown caBX chunk is ignored by the decoder, so the image still
// recompresses to a valid (smaller) PNG that has dropped the chunk when carry is
// off.
GoogleString SpliceC2paCaBxIntoPng(const GoogleString& png,
                                   size_t extra_bytes) {
  static const char kSig[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1A', '\n'};
  EXPECT_GE(png.size(), static_cast<size_t>(8 + 25));
  EXPECT_EQ(0, memcmp(png.data(), kSig, 8));
  // IHDR is the first chunk: 4 (len) + 4 (type) + 13 (data) + 4 (crc) = 25.
  const size_t ihdr_end = 8 + 25;
  EXPECT_EQ(0, memcmp(png.data() + 12, "IHDR", 4));  // type at sig+8+4.
  GoogleString out;
  out.append(png.data(), ihdr_end);        // signature + IHDR.
  out.append(MakeCaBxChunk(extra_bytes));  // spliced caBX.
  out.append(png.data() + ihdr_end,
             png.size() - ihdr_end);  // rest (IDAT..IEND).
  return out;
}

// Builds a valid iTXt PNG chunk carrying a Content-Credentials XMP packet
// (keyword "XML:com.adobe.xmp", an xpacket marker, and the "cr:" namespace) --
// the XMP form of a C2PA manifest, with NO caBX box. Trips ImageHasXmpC2pa.
GoogleString MakeXmpItxtChunk() {
  GoogleString type_and_data;
  type_and_data.append("iTXt");
  type_and_data.append("XML:com.adobe.xmp");  // standard XMP iTXt keyword.
  type_and_data.append(
      " <?xpacket begin?> cr:provenance contentauth </xpacket>");
  const uint32_t data_len = static_cast<uint32_t>(type_and_data.size() - 4);
  GoogleString chunk;
  AppendBE32(data_len, &chunk);
  chunk.append(type_and_data);
  AppendBE32(PngCrc32(type_and_data.data(), type_and_data.size()), &chunk);
  return chunk;
}

GoogleString SpliceXmpItxtIntoPng(const GoogleString& png) {
  static const char kSig[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1A', '\n'};
  EXPECT_GE(png.size(), static_cast<size_t>(8 + 25));
  EXPECT_EQ(0, memcmp(png.data(), kSig, 8));
  const size_t ihdr_end = 8 + 25;
  EXPECT_EQ(0, memcmp(png.data() + 12, "IHDR", 4));
  GoogleString out;
  out.append(png.data(), ihdr_end);  // signature + IHDR.
  out.append(MakeXmpItxtChunk());    // spliced XMP iTXt.
  out.append(png.data() + ihdr_end, png.size() - ihdr_end);  // rest.
  return out;
}

// Appends a top-level ISO-BMFF "uuid" box tagged with the
// C2PA manifest UUID (d8fec3d6-1b0e-483c-9297-5828877ec481) to an AVIF.
// Appended at the END of the file -- inserting it mid-stream would shift mdat
// and invalidate the meta box's absolute iloc offsets, corrupting the decode;
// a trailing unknown top-level box is skipped cleanly by libavif. No
// "jumb"/"c2pa" tokens on purpose -- detection must come from the ISO-BMFF
// uuid path of ImageHasC2paManifest.
GoogleString SpliceC2paUuidBoxIntoAvif(const GoogleString& avif) {
  EXPECT_GE(avif.size(), static_cast<size_t>(16));
  EXPECT_EQ(0, memcmp(avif.data() + 4, "ftyp", 4));
  static const unsigned char kC2paUuid[16] = {
      0xd8, 0xfe, 0xc3, 0xd6, 0x1b, 0x0e, 0x48, 0x3c,
      0x92, 0x97, 0x58, 0x28, 0x87, 0x7e, 0xc4, 0x81};
  const GoogleString payload = "opaque-manifest-bytes";
  GoogleString out = avif;
  AppendBE32(static_cast<uint32_t>(8 + 16 + payload.size()), &out);
  out.append("uuid");
  out.append(reinterpret_cast<const char*>(kC2paUuid), 16);
  out.append(payload);
  return out;
}

}  // namespace

TEST_F(ImageTest, PreserveC2paJpegRecompressKeepsManifest) {
  // The optimize-AND-preserve fast path: a non-resized JPEG is genuinely
  // recompressed, and the codec carries the APP11/JUMBF manifest into the output.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  const GoogleString with_c2pa = SpliceC2paApp11IntoJpeg(original);

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_jpeg = true;
  EXPECT_TRUE(options->preserve_c2pa);  // Default-on.
  ImagePtr image(NewImage(with_c2pa, "c2pa-recompress", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Recompressed (not a byte-identical skip) AND the manifest survives.
  EXPECT_NE(with_c2pa, out);
  EXPECT_NE(GoogleString::npos, out.find("c2pa"));
  ExpectContentType(IMAGE_JPEG, image.get());  // Stayed JPEG.
}

TEST_F(ImageTest, PreserveC2paOffStripsOnRecompress) {
  // The opt-out: with preserve OFF the codec carry is disabled, so recompression
  // strips the manifest (legacy behavior). Proves the ON path is non-tautological.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  const GoogleString with_c2pa = SpliceC2paApp11IntoJpeg(original);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));

  Image::CompressionOptions* on_options = new Image::CompressionOptions();
  on_options->recompress_jpeg = true;
  EXPECT_TRUE(on_options->preserve_c2pa);  // Default-on.
  ImagePtr on(NewImage(with_c2pa, "c2pa-on", GTestTempDir(), on_options,
                       &timer_, &message_handler_));
  const GoogleString on_out(on->Contents().data(), on->Contents().size());

  Image::CompressionOptions* off_options = new Image::CompressionOptions();
  off_options->recompress_jpeg = true;
  off_options->preserve_c2pa = false;
  ImagePtr off(NewImage(with_c2pa, "c2pa-off", GTestTempDir(), off_options,
                        &timer_, &message_handler_));
  const GoogleString off_out(off->Contents().data(), off->Contents().size());

  EXPECT_NE(GoogleString::npos, on_out.find("c2pa"));   // ON preserves.
  EXPECT_EQ(GoogleString::npos, off_out.find("c2pa"));  // OFF strips.
  EXPECT_NE(on_out, off_out);
}

TEST_F(ImageTest, PreserveC2paNoOpOnCleanImage) {
  // On a manifest-free image the gate and the codec carry must both be pure no-ops:
  // preserve ON and preserve OFF must produce byte-identical output.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));

  Image::CompressionOptions* on_options = new Image::CompressionOptions();
  EXPECT_TRUE(on_options->preserve_c2pa);  // Default-on.
  on_options->recompress_jpeg = true;
  ImagePtr on(NewImage(original, "clean-on", GTestTempDir(), on_options,
                       &timer_, &message_handler_));
  const GoogleString on_out(on->Contents().data(), on->Contents().size());

  Image::CompressionOptions* off_options = new Image::CompressionOptions();
  off_options->recompress_jpeg = true;
  off_options->preserve_c2pa = false;
  ImagePtr off(NewImage(original, "clean-off", GTestTempDir(), off_options,
                        &timer_, &message_handler_));
  const GoogleString off_out(off->Contents().data(), off->Contents().size());

  EXPECT_EQ(off_out, on_out);
  EXPECT_EQ(GoogleString::npos, on_out.find("c2pa"));
}

TEST_F(ImageTest, PreserveC2paXmpJpegSkipsWhenExifStripped) {
  // Regression (review blocker): an XMP-carried Content-Credentials manifest in a JPEG
  // lives in APP1 (shared with EXIF). The codec carry only handles APP11/JUMBF, so when
  // EXIF stripping is on (the DEFAULT CoreFilters posture, retain_exif_data=false) a
  // plain recompress would drop the APP1/XMP manifest. The gate must skip-not-strip.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  ASSERT_GE(original.size(), static_cast<size_t>(2));
  // Splice an APP1 (0xFF 0xE1) XMP segment carrying the Content-Credentials namespace
  // right after the SOI. No JUMBF FourCC, so it is detected ONLY via the XMP path. The
  // decoder skips the unknown APP1 during decode. (No "c2pa"/"jumb" tokens on purpose.)
  const GoogleString xmp_payload =
      "http://ns.adobe.com/xap/1.0/ "
      "<?xpacket begin=\"\"?><x:xmpmeta><rdf:Description "
      "cr:provenance=\"urn:uuid:test\"/></x:xmpmeta><?xpacket end=\"w\"?>";
  const size_t seg_len = xmp_payload.size() + 2;  // +2 for the length field.
  GoogleString with_xmp;
  with_xmp.append(original.data(), 2);  // SOI.
  with_xmp.push_back('\xFF');
  with_xmp.push_back('\xE1');  // APP1.
  with_xmp.push_back(static_cast<char>((seg_len >> 8) & 0xFF));
  with_xmp.push_back(static_cast<char>(seg_len & 0xFF));
  with_xmp.append(xmp_payload);
  with_xmp.append(original.data() + 2, original.size() - 2);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasXmpC2pa(with_xmp));

  // EXIF stripping ON (retain_exif_data=false) + preserve ON: gate skip-not-strips.
  Image::CompressionOptions* on_options = new Image::CompressionOptions();
  on_options->recompress_jpeg = true;
  on_options->retain_exif_data = false;    // StripImageMetaData posture.
  EXPECT_TRUE(on_options->preserve_c2pa);  // Default-on.
  ImagePtr on(NewImage(with_xmp, "xmp-on", GTestTempDir(), on_options, &timer_,
                       &message_handler_));
  const GoogleString on_out(on->Contents().data(), on->Contents().size());
  EXPECT_EQ(with_xmp, on_out);  // Served original byte-identical (gate fired).
  EXPECT_NE(GoogleString::npos, on_out.find("cr:provenance"));

  // preserve OFF + EXIF stripping: recompress drops the APP1/XMP manifest (the legacy
  // strip). Confirms the ON path is non-tautological.
  Image::CompressionOptions* off_options = new Image::CompressionOptions();
  off_options->recompress_jpeg = true;
  off_options->retain_exif_data = false;
  off_options->preserve_c2pa = false;
  ImagePtr off(NewImage(with_xmp, "xmp-off", GTestTempDir(), off_options,
                        &timer_, &message_handler_));
  const GoogleString off_out(off->Contents().data(), off->Contents().size());
  EXPECT_NE(with_xmp, off_out);  // Recompressed.
  EXPECT_EQ(GoogleString::npos,
            off_out.find("cr:provenance"));  // XMP stripped.
}

TEST_F(ImageTest, PreserveC2paResizedJpegSkipsToOriginal) {
  // The codec cannot carry the manifest through a resize (the ScanlineWriter copies
  // no markers), so the fallback serves the ORIGINAL bytes un-resized.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  const GoogleString with_c2pa = SpliceC2paApp11IntoJpeg(original);

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_jpeg = true;
  EXPECT_TRUE(options->preserve_c2pa);  // Default-on.
  ImagePtr image(NewImage(with_c2pa, "c2pa-resize", GTestTempDir(), options,
                          &timer_, &message_handler_));
  ImageDim new_dim;
  new_dim.set_width(10);
  new_dim.set_height(10);
  ASSERT_TRUE(image->ResizeTo(new_dim));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Gate fired: byte-identical to the manifest-bearing original, manifest intact.
  EXPECT_EQ(with_c2pa, out);
  EXPECT_NE(GoogleString::npos, out.find("c2pa"));
}

TEST_F(ImageTest, PreserveC2paResizedOffAllowsResize) {
  // With preservation OFF the operator opts into legacy behavior: the image is
  // resized (and the manifest stripped) -- the gate must NOT fire.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  const GoogleString with_c2pa = SpliceC2paApp11IntoJpeg(original);

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_jpeg = true;
  options->preserve_c2pa = false;
  ImagePtr image(NewImage(with_c2pa, "c2pa-resize-off", GTestTempDir(), options,
                          &timer_, &message_handler_));
  ImageDim new_dim;
  new_dim.set_width(10);
  new_dim.set_height(10);
  ASSERT_TRUE(image->ResizeTo(new_dim));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Gate bypassed: output differs from the original and the manifest is gone.
  EXPECT_NE(with_c2pa, out);
  EXPECT_EQ(GoogleString::npos, out.find("c2pa"));
}

TEST_F(ImageTest, PreserveC2paJpegToWebpStaysJpeg) {
  // WebP carries no APP11/JUMBF, so a manifest-bearing JPEG must NOT be converted to
  // WebP under the default -- it stays a (recompressed) JPEG that keeps the manifest.
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  const GoogleString with_c2pa = SpliceC2paApp11IntoJpeg(original);

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_jpeg = true;
  options->convert_jpeg_to_webp = true;
  options->preferred_webp = WEBP_LOSSY;
  EXPECT_TRUE(options->preserve_c2pa);  // Default-on.
  ImagePtr image(NewImage(with_c2pa, "c2pa-webp", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Stayed JPEG (not WebP), manifest intact.
  EXPECT_EQ(ContentType::kJpeg, image->content_type()->type());
  EXPECT_NE(GoogleString::npos, out.find("c2pa"));

  // Contrast: preservation OFF does not keep the manifest (whether it converts to
  // WebP or strips on recompress), proving the ON path's skip is real.
  Image::CompressionOptions* off_options = new Image::CompressionOptions();
  off_options->recompress_jpeg = true;
  off_options->convert_jpeg_to_webp = true;
  off_options->preferred_webp = WEBP_LOSSY;
  off_options->preserve_c2pa = false;
  ImagePtr off(NewImage(with_c2pa, "c2pa-webp-off", GTestTempDir(), off_options,
                        &timer_, &message_handler_));
  const GoogleString off_out(off->Contents().data(), off->Contents().size());
  // The OFF arm actually converts to WebP, proving the ON arm's kJpeg result is the
  // !has_c2pa guard suppressing a conversion that would otherwise have succeeded.
  EXPECT_EQ(ContentType::kWebp, off->content_type()->type());
  EXPECT_EQ(GoogleString::npos, off_out.find("c2pa"));
  EXPECT_NE(out, off_out);
}

// The preserve-by-default skip-not-strip floor extends to the AVIF
// conversion path. The AVIF encoder does not carry an APP11/JUMBF
// manifest, so a manifest-bearing JPEG must NOT be converted to AVIF under the
// default -- it stays a (recompressed) JPEG that keeps the manifest, and is
// NEVER served as a provenance-stripped AVIF.
TEST_F(ImageTest, PreserveC2paJpegToAvifStaysJpeg) {
  GoogleString original;
  ASSERT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, kPuzzle).c_str(),
                            &original, &message_handler_));
  const GoogleString with_c2pa = SpliceC2paApp11IntoJpeg(original);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_jpeg = true;
  options->convert_jpeg_to_avif = true;
  options->preferred_avif = LIBAVIF_LOSSY;
  options->avif_quality = 75;
  EXPECT_TRUE(options->preserve_c2pa);  // Default-on.
  ImagePtr image(NewImage(with_c2pa, "c2pa-avif", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Stayed JPEG (not AVIF), manifest intact: skip-not-strip, output unchanged
  // in type and provenance.
  EXPECT_EQ(ContentType::kJpeg, image->content_type()->type());
  EXPECT_NE(GoogleString::npos, out.find("c2pa"));

  // Contrast: preservation OFF actually converts to AVIF and drops the
  // manifest, proving the ON arm's kJpeg result is the !has_c2pa guard
  // suppressing a conversion that would otherwise have succeeded.
  Image::CompressionOptions* off_options = new Image::CompressionOptions();
  off_options->recompress_jpeg = true;
  off_options->convert_jpeg_to_avif = true;
  off_options->preferred_avif = LIBAVIF_LOSSY;
  off_options->avif_quality = 75;
  off_options->preserve_c2pa = false;
  ImagePtr off(NewImage(with_c2pa, "c2pa-avif-off", GTestTempDir(), off_options,
                        &timer_, &message_handler_));
  const GoogleString off_out(off->Contents().data(), off->Contents().size());
  EXPECT_EQ(ContentType::kAvif, off->content_type()->type());
  EXPECT_EQ(GoogleString::npos, off_out.find("c2pa"));
  EXPECT_NE(out, off_out);
}

// A manifest-bearing AVIF INPUT (C2PA in a top-level ISO-BMFF uuid box) must
// not be recompressed: the avif->avif re-encode cannot carry the uuid box, so
// the gate serves the ORIGINAL bytes byte-for-byte (skip-not-strip).
TEST_F(ImageTest, PreserveC2paAvifInputSkipsRecompress) {
  // Build a genuine AVIF from the JPEG fixture, then splice the C2PA uuid box.
  Image::CompressionOptions* make_options = new Image::CompressionOptions();
  make_options->recompress_jpeg = true;
  make_options->jpeg_quality = 85;
  make_options->convert_jpeg_to_avif = true;
  make_options->preferred_avif = LIBAVIF_LOSSY;
  make_options->avif_quality = 75;
  GoogleString buffer;
  ImagePtr made(ReadFromFileWithOptions(kPuzzle, &buffer, make_options));
  made->output_size();
  ASSERT_EQ(ContentType::kAvif, made->content_type()->type());
  const GoogleString avif(made->Contents().data(), made->Contents().size());

  const GoogleString with_c2pa = SpliceC2paUuidBoxIntoAvif(avif);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));
  ASSERT_EQ(IMAGE_AVIF,
            pagespeed::image_compression::ComputeImageType(with_c2pa));

  // Preserve ON (default): the recompress is skipped and the original
  // manifest-bearing bytes are served unchanged -- never a stripped AVIF.
  Image::CompressionOptions* on_options = new Image::CompressionOptions();
  on_options->recompress_avif = true;
  on_options->avif_quality = 50;
  EXPECT_TRUE(on_options->preserve_c2pa);  // Default-on.
  ImagePtr on(NewImage(with_c2pa, "c2pa-avif-in", GTestTempDir(), on_options,
                       &timer_, &message_handler_));
  const GoogleString on_out(on->Contents().data(), on->Contents().size());
  EXPECT_EQ(with_c2pa, on_out);  // Byte-identical skip.
  EXPECT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(on_out));

  // Preserve OFF: the avif->avif recompress genuinely runs (bytes differ),
  // proving the ON arm's byte-identical result is the gate firing rather than
  // the recompress path being inert.
  Image::CompressionOptions* off_options = new Image::CompressionOptions();
  off_options->recompress_avif = true;
  off_options->avif_quality = 50;
  off_options->preserve_c2pa = false;
  ImagePtr off(NewImage(with_c2pa, "c2pa-avif-in-off", GTestTempDir(),
                        off_options, &timer_, &message_handler_));
  const GoogleString off_out(off->Contents().data(), off->Contents().size());
  EXPECT_NE(with_c2pa, off_out);
}

// ---- Opt-in PNG carry-through (ImageProvenanceCarry) ----
// JPEG carry is already covered by the PreserveC2pa* tests above (jpeg_optimizer
// carries APP11/JUMBF through a recompress via libjpeg's marker API). These tests
// cover the PNG path the carry flag adds: recompress AND re-splice the original
// caBX/iTXt chunks (the PNG optimizer strips ancillary chunks, so it cannot carry
// the manifest on its own).

TEST_F(ImageTest, CarryC2paPngRecompressesKeepsManifestAndDecodes) {
  GoogleString original;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &original,
      &message_handler_));
  const GoogleString with_c2pa = SpliceC2paCaBxIntoPng(original, /*extra=*/0);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));
  // The exact original caBX chunk bytes the carry path must re-insert verbatim.
  const StringPieceVector chunks =
      pagespeed::image_compression::ExtractPngC2paChunks(with_c2pa);
  ASSERT_EQ(static_cast<size_t>(1), chunks.size());
  const GoogleString carrier(chunks[0].data(), chunks[0].size());

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  EXPECT_TRUE(options->preserve_c2pa);  // Level B floor, default-on.
  options->c2pa_carry = true;           // Level A opt-in.
  ImagePtr image(NewImage(with_c2pa, "carry-png", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Recompressed (NOT the Level-B byte-identical skip) and stayed PNG ...
  EXPECT_NE(with_c2pa, out);
  EXPECT_EQ(IMAGE_PNG, image->image_type());
  // ... and the ORIGINAL caBX chunk (incl. its CRC) is carried verbatim (D3).
  EXPECT_NE(GoogleString::npos, out.find(carrier));

  // Decodability: the spliced output re-reads as a valid PNG with the original
  // dimensions -- a corrupt chunk stream would not.
  ImagePtr reread(NewImage(out, "carry-png-reread", GTestTempDir(),
                           new Image::CompressionOptions(), &timer_,
                           &message_handler_));
  EXPECT_EQ(IMAGE_PNG, reread->image_type());
  ImageDim dim;
  dim.Clear();
  reread->Dimensions(&dim);
  EXPECT_TRUE(ImageUrlEncoder::HasValidDimensions(dim));
  EXPECT_EQ(100, dim.width());
  EXPECT_EQ(100, dim.height());

  // Stronger decodability: fully re-optimize the carried output with BOTH carry
  // and the preserve floor OFF, which forces a complete decode and strips all
  // ancillary chunks. The PngReader must walk past the spliced caBX to the IDAT
  // pixels and re-emit; on success the now-unknown caBX is dropped. If the chunk
  // stream were malformed the recompress would fail and the original
  // (manifest-bearing) bytes would come back -- so a manifest-free result proves
  // the spliced PNG decoded cleanly end to end.
  Image::CompressionOptions* reopt_opts = new Image::CompressionOptions();
  reopt_opts->recompress_png = true;
  reopt_opts->preserve_c2pa = false;  // allow the strip (force a real decode).
  ImagePtr reopt(NewImage(out, "carry-png-reopt", GTestTempDir(), reopt_opts,
                          &timer_, &message_handler_));
  const GoogleString reopt_out(reopt->Contents().data(),
                               reopt->Contents().size());
  EXPECT_EQ(IMAGE_PNG, reopt->image_type());
  EXPECT_FALSE(pagespeed::image_compression::ImageHasC2paManifest(reopt_out));
}

TEST_F(ImageTest, CarryC2paXmpItxtPngCarriesAndDecodes) {
  // XMP-form manifest (iTXt with cr:, NO caBX box): has_c2pa fires via the XMP
  // path, png_carry triggers, and the iTXt is carried verbatim into the
  // recompressed output.
  GoogleString original;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &original,
      &message_handler_));
  const GoogleString with_xmp = SpliceXmpItxtIntoPng(original);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_xmp));
  const StringPieceVector chunks =
      pagespeed::image_compression::ExtractPngC2paChunks(with_xmp);
  ASSERT_EQ(static_cast<size_t>(1), chunks.size());
  const GoogleString carrier(chunks[0].data(), chunks[0].size());

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  options->c2pa_carry = true;
  ImagePtr image(NewImage(with_xmp, "carry-png-xmp", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  EXPECT_NE(with_xmp, out);  // recompressed, not a skip.
  EXPECT_EQ(IMAGE_PNG, image->image_type());
  EXPECT_NE(GoogleString::npos,
            out.find(carrier));  // XMP iTXt carried verbatim.
}

TEST_F(ImageTest, CarryC2paPngOffSkipsToOriginal) {
  // Carry OFF (default) but the preserve floor ON: a manifest-bearing PNG is
  // served byte-for-byte (Level-B skip), NOT recompressed -- and NOT stripped.
  GoogleString original;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &original,
      &message_handler_));
  const GoogleString with_c2pa = SpliceC2paCaBxIntoPng(original, 0);

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  EXPECT_TRUE(options->preserve_c2pa);
  EXPECT_FALSE(options->c2pa_carry);  // default off.
  ImagePtr image(NewImage(with_c2pa, "carry-png-off", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());
  EXPECT_EQ(with_c2pa, out);  // byte-identical skip.
}

TEST_F(ImageTest, CarryC2paPngToJpegFallsBackToSkip) {
  // Carry ON but the PNG converts to JPEG: the PNG caBX carrier cannot be spliced
  // into a JPEG, so fail-safe to Level-B (serve the ORIGINAL PNG byte-for-byte,
  // manifest intact) rather than emit a JPEG with corrupt PNG chunks or a
  // stripped manifest. Regression guard for the cross-format splice bug.
  GoogleString original;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &original,
      &message_handler_));
  const GoogleString with_c2pa = SpliceC2paCaBxIntoPng(original, 0);

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  options->convert_png_to_jpeg = true;
  options->jpeg_quality = 85;
  EXPECT_TRUE(options->preserve_c2pa);
  options->c2pa_carry = true;
  ImagePtr image(NewImage(with_c2pa, "carry-png2jpeg", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());

  // Served the ORIGINAL PNG (Level-B skip): stayed PNG, byte-identical.
  EXPECT_EQ(IMAGE_PNG, image->image_type());
  EXPECT_EQ(with_c2pa, out);
}

// The PNG provenance carry path needs a PNG output, so it takes no lossy trial.
TEST_F(ImageTest, PngLossyFallbackSkipsC2paCarry) {
  const GoogleString with_c2pa = SpliceC2paCaBxIntoPng(
      ReadLossyFallbackFixture(kSmoothNoisyBlobs), /*extra_bytes=*/0);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));
  Image::CompressionOptions* options = LossyFallbackOptions(20);
  options->recompress_png = true;
  options->c2pa_carry = true;
  PngLossyFallbackStats stats(options);
  ImagePtr image(NewImage(with_c2pa, "carry", GTestTempDir(), options, &timer_,
                          &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());
  EXPECT_EQ(0, stats.attempted());
  EXPECT_EQ(IMAGE_PNG, image->image_type());
  EXPECT_EQ(with_c2pa, out);  // served as it came: the manifest is intact
}

TEST_F(ImageTest, CarryC2paPngCleanImageRecompresses) {
  // Carry ON but NO manifest: ordinary optimization (the carry gate is a no-op).
  GoogleString original;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &original,
      &message_handler_));
  ASSERT_FALSE(pagespeed::image_compression::ImageHasC2paManifest(original));

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  options->c2pa_carry = true;
  ImagePtr image(NewImage(original, "carry-png-clean", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());
  EXPECT_EQ(IMAGE_PNG, image->image_type());
  // No manifest appeared, and the output is a valid (re-readable) PNG.
  EXPECT_FALSE(pagespeed::image_compression::ImageHasC2paManifest(out));
  ImagePtr reread(NewImage(out, "carry-png-clean-reread", GTestTempDir(),
                           new Image::CompressionOptions(), &timer_,
                           &message_handler_));
  EXPECT_EQ(IMAGE_PNG, reread->image_type());
  ImageDim dim;
  dim.Clear();
  reread->Dimensions(&dim);
  EXPECT_TRUE(ImageUrlEncoder::HasValidDimensions(dim));
}

TEST_F(ImageTest, CarryC2paLargePngManifestCarriesAndDecodes) {
  // A large (>64KB) single caBX chunk carries verbatim -- PNG chunk lengths are
  // 32-bit, so there is no 64KB-per-segment limit like JPEG APP markers -- and
  // the output still decodes.
  GoogleString original;
  ASSERT_TRUE(file_system_.ReadFile(
      StrCat(GTestSrcDir(), kTestData, kBikeCrash).c_str(), &original,
      &message_handler_));
  const size_t kBig = 80 * 1024;  // > 64KB of manifest payload.
  const GoogleString with_c2pa = SpliceC2paCaBxIntoPng(original, kBig);
  const StringPieceVector chunks =
      pagespeed::image_compression::ExtractPngC2paChunks(with_c2pa);
  ASSERT_EQ(static_cast<size_t>(1), chunks.size());
  EXPECT_GT(chunks[0].size(), kBig);
  const GoogleString carrier(chunks[0].data(), chunks[0].size());

  Image::CompressionOptions* options = new Image::CompressionOptions();
  options->recompress_png = true;
  options->c2pa_carry = true;
  ImagePtr image(NewImage(with_c2pa, "carry-png-big", GTestTempDir(), options,
                          &timer_, &message_handler_));
  const GoogleString out(image->Contents().data(), image->Contents().size());
  EXPECT_NE(GoogleString::npos, out.find(carrier));  // carried verbatim.

  ImagePtr reread(NewImage(out, "carry-png-big-reread", GTestTempDir(),
                           new Image::CompressionOptions(), &timer_,
                           &message_handler_));
  EXPECT_EQ(IMAGE_PNG, reread->image_type());
  ImageDim dim;
  dim.Clear();
  reread->Dimensions(&dim);
  EXPECT_TRUE(ImageUrlEncoder::HasValidDimensions(dim));
}

}  // namespace net_instaweb

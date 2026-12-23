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

// Some common routines and constants for tests dealing with Images

#include "test/net/instaweb/rewriter/image_test_base.h"

#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/image/image_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

const char ImageTestBase::kTestData[] = "/test/net/instaweb/rewriter/testdata/";
const char ImageTestBase::kAppSegments[] = "AppSegments.jpg";
const char ImageTestBase::kBikeCrash[] = "BikeCrashIcn.png";
const char ImageTestBase::kCradle[] = "CradleAnimation.gif";
const char ImageTestBase::kCuppa[] = "Cuppa.png";
const char ImageTestBase::kCuppaTransparent[] = "CuppaT.png";
const char ImageTestBase::kIronChef[] = "IronChef2.gif";
const char ImageTestBase::kPuzzle[] = "Puzzle.jpg";
const char ImageTestBase::kScenery[] = "Scenery.webp";
const char ImageTestBase::kTransparent[] = "transparent.gif";

// From: http://libpng.org/pub/png/png-RedbrushAlpha.html
const char ImageTestBase::kRedbrush[] = "RedbrushAlpha-0.5.png";

ImageTestBase::~ImageTestBase() {}

GoogleString AppendCopyOfLastGifFrame(const GoogleString& gif) {
  const size_t size = gif.size();
  // A read past the end looks like the trailer, which ends the walk.
  auto at = [&gif, size](size_t i) -> size_t {
    return i < size ? static_cast<unsigned char>(gif[i]) : 0x3B;
  };
  auto color_table_bytes = [](size_t flags) -> size_t {
    return (flags & 0x80) != 0 ? 3 * (static_cast<size_t>(2) << (flags & 7))
                               : 0;
  };
  auto skip_sub_blocks = [&at, size](size_t i) -> size_t {
    while (i < size && at(i) != 0) {
      i += at(i) + 1;
    }
    return i + 1;
  };

  // Header and logical screen descriptor, then the global colour table.
  size_t i = 13 + color_table_bytes(at(10));
  size_t frame_start = 0;
  size_t frame_end = 0;
  size_t control_start = 0;  // A graphic control extension belongs to the
                             // image that follows it.
  while (i < size && at(i) != 0x3B) {
    if (at(i) == 0x21) {  // Extension.
      if (at(i + 1) == 0xF9) {
        control_start = i;
      }
      i = skip_sub_blocks(i + 2);
    } else if (at(i) == 0x2C) {  // Image descriptor.
      frame_start = control_start != 0 ? control_start : i;
      control_start = 0;
      i += 10 + color_table_bytes(at(i + 9));
      i = skip_sub_blocks(i + 1);  // Minimum code size, then the data.
      frame_end = i;
    } else {
      break;
    }
  }
  if (frame_end == 0 || frame_end > size) {
    return GoogleString();
  }
  GoogleString out = gif.substr(0, frame_end);
  out.append(gif, frame_start, frame_end - frame_start);
  out.append(gif, frame_end, GoogleString::npos);
  return out;
}

// We use the output_type (ultimate expected output type after image
// processing) to set up rewrite permissions for the resulting Image object.
Image* ImageTestBase::ImageFromString(ImageType output_type,
                                      const GoogleString& name,
                                      const GoogleString& contents,
                                      bool progressive) {
  net_instaweb::Image::CompressionOptions* image_options =
      new net_instaweb::Image::CompressionOptions();
  if (output_type == IMAGE_WEBP) {
    image_options->preferred_webp = pagespeed::image_compression::WEBP_LOSSY;
  } else if (output_type == IMAGE_WEBP_LOSSLESS_OR_ALPHA) {
    image_options->preferred_webp = pagespeed::image_compression::WEBP_LOSSLESS;
  } else {
    image_options->preferred_webp = pagespeed::image_compression::WEBP_NONE;
  }
  image_options->jpeg_quality = -1;
  image_options->progressive_jpeg = progressive;
  image_options->convert_png_to_jpeg = output_type == IMAGE_JPEG;
  image_options->recompress_png = true;

  return NewImage(contents, name, GTestTempDir(), image_options, &timer_,
                  &message_handler_);
}

Image* ImageTestBase::ReadFromFileWithOptions(
    const char* name, GoogleString* contents,
    Image::CompressionOptions* options) {
  EXPECT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, name).c_str(),
                            contents, &message_handler_));
  return NewImage(*contents, name, GTestTempDir(), options, &timer_,
                  &message_handler_);
}

Image* ImageTestBase::ReadImageFromFile(ImageType output_type,
                                        const char* filename,
                                        GoogleString* buffer,
                                        bool progressive) {
  EXPECT_TRUE(
      file_system_.ReadFile(StrCat(GTestSrcDir(), kTestData, filename).c_str(),
                            buffer, &message_handler_));
  return ImageFromString(output_type, filename, *buffer, progressive);
}

}  // namespace net_instaweb

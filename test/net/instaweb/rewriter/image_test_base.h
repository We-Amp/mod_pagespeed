
/*
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Some common routines and constants for tests dealing with Images

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_IMAGE_TEST_BASE_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_IMAGE_TEST_BASE_H_

#include <memory>

#include "net/instaweb/rewriter/public/image.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/image_types.pb.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

// Returns `gif` with a copy of its last frame added at the end, so an
// animation of N frames becomes one of N + 1. Returns an empty string if no
// frame is found.
GoogleString AppendCopyOfLastGifFrame(const GoogleString& gif);

class ImageTestBase : public testing::Test {
 protected:
  static const char kTestData[];
  static const char kAppSegments[];
  static const char kBikeCrash[];
  static const char kCradle[];
  static const char kCuppa[];
  static const char kCuppaTransparent[];
  static const char kIronChef[];
  static const char kPuzzle[];
  static const char kRedbrush[];
  static const char kScenery[];
  static const char kTransparent[];

  using ImagePtr = std::unique_ptr<Image>;

  ImageTestBase() : timer_(new NullMutex, 0), message_handler_(new NullMutex) {}

  ~ImageTestBase() override;

  // We use the output_type (ultimate expected output type after image
  // processing) to set up rewrite permissions for the resulting Image object.
  Image* ImageFromString(ImageType output_type, const GoogleString& name,
                         const GoogleString& contents, bool progressive);

  // Read an image with given filename and compression options. This also
  // transfers the ownership of options to image object.
  Image* ReadFromFileWithOptions(const char* name, GoogleString* contents,
                                 Image::CompressionOptions* options);

  // We use the output_type (ultimate expected output type after image
  // processing) to set up rewrite permissions for the resulting Image object.
  Image* ReadImageFromFile(ImageType output_type, const char* filename,
                           GoogleString* buffer, bool progressive);

  MockTimer timer_;
  StdioFileSystem file_system_;
  MockMessageHandler message_handler_;

 private:
  ImageTestBase(const ImageTestBase&) = delete;
  ImageTestBase& operator=(const ImageTestBase&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_IMAGE_TEST_BASE_H_

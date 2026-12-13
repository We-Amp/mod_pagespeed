// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Memory-safety harness for GIF decoding (pagespeed/kernel/image/
// gif_reader.cc on the bundled giflib), which runs on untrusted image bytes
// fetched from origins. Build optimized with a sanitizer, so release
// behaviour is what gets exercised and the sanitizers are the oracle:
//
//     bazel build --config=clang-asan -c opt //pagespeed/kernel/image:gif_decode_fuzz
//
// One source, two build modes (the same split as the other harnesses):
//   * default                 -> deterministic main() that replays every
//                                file named on the command line. A plain
//                                GIF file is a valid input, so the GIF test
//                                images seed it directly.
//   * -DGIF_DECODE_LIBFUZZER  -> exposes LLVMFuzzerTestOneInput for
//                                coverage-guided discovery when linked with
//                                -fsanitize=fuzzer.
//
// Every input is the bytes of one GIF file and goes through both decode
// paths the product uses:
//   1. GifFrameReader, the frame-by-frame reader behind image conversion
//      (animated and still GIFs), under each quirks mode: every scanline of
//      every frame is read in full, frame-width times bytes-per-pixel bytes;
//   2. GifReader::ReadPng and GetAttributes, the GIF-to-PNG path, with and
//      without palette expansion and with and without require_opaque.
// The harness bounds the frame count it walks; the decoder enforces its own
// dimension and pixel caps (scanline_utils.h).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/image/gif_reader.h"
#include "pagespeed/kernel/image/image_frame_interface.h"
#include "pagespeed/kernel/image/image_util.h"
#include "pagespeed/kernel/image/png_optimizer.h"
#include "pagespeed/kernel/image/scanline_status.h"

namespace pagespeed {
namespace image_compression {

// The reader's constructor is private to the factory in read_image.cc, which
// links every codec; this is the subclass the GIF unit tests construct it
// through, so the harness links only the GIF decoder.
class TestGifFrameReader : public GifFrameReader {
 public:
  explicit TestGifFrameReader(MessageHandler* handler)
      : GifFrameReader(handler) {}
};

}  // namespace image_compression
}  // namespace pagespeed

// Where Touch() leaves its result, so the reads are not optimized away.
volatile uint8_t gif_decode_fuzz_sink = 0;

namespace {

using net_instaweb::NullMessageHandler;
using pagespeed::image_compression::FrameSpec;
using pagespeed::image_compression::GetBytesPerPixel;
using pagespeed::image_compression::GifReader;
using pagespeed::image_compression::ImageSpec;
using pagespeed::image_compression::MultipleFrameReader;
using pagespeed::image_compression::QUIRKS_CHROME;
using pagespeed::image_compression::QUIRKS_FIREFOX;
using pagespeed::image_compression::QUIRKS_NONE;
using pagespeed::image_compression::QuirksMode;
using pagespeed::image_compression::ScopedPngStruct;
using pagespeed::image_compression::TestGifFrameReader;

// Frames walked per input. Each frame costs a full decode; a GIF can declare
// far more frames than a fuzz iteration should spend time on.
constexpr size_t kMaxFrames = 64;

// Reads every byte of a scanline, so a row shorter than its frame's width
// shows up under the sanitizer.
void Touch(const void* row, size_t bytes) {
  const auto* p = static_cast<const volatile uint8_t*>(row);
  uint8_t acc = 0;
  for (size_t i = 0; i < bytes; ++i) acc ^= p[i];
  gif_decode_fuzz_sink = acc;
}

void DecodeFrames(const GoogleString& body, QuirksMode quirks,
                  NullMessageHandler* handler) {
  TestGifFrameReader gif_reader(handler);
  // Through the base: the two-argument Initialize lives there.
  MultipleFrameReader& reader = gif_reader;
  if (!reader.set_quirks_mode(quirks).Success()) return;
  if (!reader.Initialize(body.data(), body.size()).Success()) return;
  ImageSpec image_spec;
  if (!reader.GetImageSpec(&image_spec).Success()) return;
  for (size_t frames = 0; reader.HasMoreFrames() && frames < kMaxFrames;
       ++frames) {
    if (!reader.PrepareNextFrame().Success()) return;
    FrameSpec frame_spec;
    if (!reader.GetFrameSpec(&frame_spec).Success()) return;
    const size_t row_bytes = static_cast<size_t>(frame_spec.width) *
                             GetBytesPerPixel(frame_spec.pixel_format);
    while (reader.HasMoreScanlines()) {
      const void* row = nullptr;
      if (!reader.ReadNextScanline(&row).Success()) return;
      if (row != nullptr) Touch(row, row_bytes);
    }
  }
}

void DecodeToPng(const GoogleString& body, int transforms, bool require_opaque,
                 NullMessageHandler* handler) {
  GifReader reader(handler);
  int width = 0;
  int height = 0;
  int bit_depth = 0;
  int color_type = 0;
  reader.GetAttributes(body, &width, &height, &bit_depth, &color_type);
  ScopedPngStruct png(ScopedPngStruct::READ, handler);
  if (!png.valid()) return;
  reader.ReadPng(body, png.png_ptr(), png.info_ptr(), transforms,
                 require_opaque);
}

void DecodeOne(const uint8_t* data, size_t size) {
  NullMessageHandler handler;
  const GoogleString body(reinterpret_cast<const char*>(data), size);
  for (QuirksMode quirks : {QUIRKS_NONE, QUIRKS_CHROME, QUIRKS_FIREFOX}) {
    DecodeFrames(body, quirks, &handler);
  }
  DecodeToPng(body, PNG_TRANSFORM_IDENTITY, false, &handler);
  DecodeToPng(body, PNG_TRANSFORM_EXPAND, false, &handler);
  DecodeToPng(body, PNG_TRANSFORM_EXPAND, true, &handler);
}

}  // namespace

#ifdef GIF_DECODE_LIBFUZZER
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  DecodeOne(data, size);
  return 0;
}
#else
int main(int argc, char** argv) {
  size_t n = 0;
  for (int i = 1; i < argc; ++i) {
    FILE* f = std::fopen(argv[i], "rb");
    if (f == nullptr) {
      std::fprintf(stderr, "skip: cannot open %s\n", argv[i]);
      continue;
    }
    std::string buf;
    char chunk[65536];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
      buf.append(chunk, got);
    }
    std::fclose(f);
    DecodeOne(reinterpret_cast<const uint8_t*>(buf.data()), buf.size());
    ++n;
  }
  std::fprintf(stderr, "gif decode fuzz harness: %zu inputs processed clean\n",
               n);
  return n == 0 ? 1 : 0;
}
#endif

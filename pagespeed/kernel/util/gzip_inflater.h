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

#ifndef PAGESPEED_KERNEL_UTIL_GZIP_INFLATER_H_
#define PAGESPEED_KERNEL_UTIL_GZIP_INFLATER_H_

#include <cstddef>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_page_limit.h"

using z_stream = struct z_stream_s;

namespace net_instaweb {

class Writer;

class GzipInflater {
 public:
  enum InflateType { kGzip, kDeflate };

  // The most that a compressed HTML response may inflate to on every port. A
  // response past it is cut off at that point, like a corrupt one.
  static constexpr int64 kMaxInflatedHtmlBytes = kHtmlPageLimitBytes;

  explicit GzipInflater(InflateType type);
  ~GzipInflater();

  // Should be called once, before inflating any data.
  bool Init();

  // Should be called once, after inflating is finished.
  void ShutDown();

  // Does the inflater still have input that has not yet been
  // consumed? If true, the caller should call InflateBytes(). If
  // false, the gzip inflater is ready for additional input.
  bool HasUnconsumedInput() const;

  // Pass a gzip-compressed buffer to the gzip inflater. The gzip
  // inflater will inflate the buffer via InflateBytes(). SetInput
  // should not be called if HasUnconsumedInput() is true, and the
  // buffer passed into SetInput should not be modified by the caller
  // until HasUnconsumedInput() returns false.
  bool SetInput(const void* in, size_t in_size);

  // Decompress the input passed in via SetInput. Should be called
  // until HasUnconsumedInput returns false. Returns the number of
  // bytes inflated, or -1 if an error was encountered while
  // inflating.
  int InflateBytes(char* buf, size_t buf_size);

  // Limits how many bytes InflateBytes() produces over the life of this
  // inflater; a negative value (the default) means no limit. Once the input
  // would inflate past the limit, InflateBytes() fails like it does for a
  // corrupt stream: it returns -1, error() is true, limit_exceeded() is true,
  // and no further input is accepted. At most max_inflated_bytes bytes have
  // been handed out by then.
  void set_max_inflated_bytes(int64 max_inflated_bytes) {
    max_inflated_bytes_ = max_inflated_bytes;
  }

  // Did the input try to inflate past the limit set above?
  bool limit_exceeded() const { return limit_exceeded_; }

  // Has the entire input been inflated?
  bool finished() const { return finished_; }

  // Was an error encountered during inflating?
  bool error() const { return error_; }

  // After the end of a gzip stream (finished() is true), does the input that
  // was not consumed look like the start of another gzip member? This
  // inflater stops at the end of the first member.
  bool AnotherGzipMemberFollows() const;

  // Deflates a stringpiece, writing output to Writer.  Returns false
  // if there was some kind of failure, though none are expected.
  static bool Deflate(StringPiece in, InflateType format, Writer* writer);
  static bool Deflate(StringPiece in, InflateType format, int compression_level,
                      Writer* writer);

  // Inflates a stringpiece, writing output to Writer.  Returns false
  // if there was some kind of failure, such as a corrupt input, an input
  // that ends before the end of the compressed stream (including its
  // trailer), or a gzip input of more than one member.
  static bool Inflate(StringPiece in, InflateType format, Writer* writer);

  // Inflates like Inflate(), but gives up (returning false, with *writer
  // holding no more than max_inflated_bytes) once the input is known to
  // inflate past max_inflated_bytes. Bounds the memory spent on untrusted
  // input, which can expand a thousandfold.
  static bool InflateWithLimit(StringPiece in, InflateType format,
                               size_t max_inflated_bytes, Writer* writer);

  // Checks whether in starts with the gzip file signature.
  static bool HasGzipMagicBytes(StringPiece in);

 private:
  friend class GzipInflaterTestPeer;

  enum StreamFormat {
    FORMAT_GZIP,         // RFC1952
    FORMAT_ZLIB_STREAM,  // RFC1950
    FORMAT_RAW_INFLATE,  // RFC1951
  };

  static bool GetWindowBitsForFormat(StreamFormat format, int* out_window_bits);
  void Free();
  void SetInputInternal(const void* in, size_t in_size);
  void SwitchToRawDeflateFormat();

  z_stream* zlib_;
  StreamFormat format_;
  bool finished_;
  bool error_;
  int64 max_inflated_bytes_ = -1;
  int64 inflated_bytes_ = 0;
  bool limit_exceeded_ = false;

  GzipInflater(const GzipInflater&) = delete;
  GzipInflater& operator=(const GzipInflater&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_UTIL_GZIP_INFLATER_H_

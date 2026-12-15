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

#include "pagespeed/kernel/util/gzip_inflater.h"

#include <zlib.h>  // @zlib_ng//:zlib-ng (ZLIB_COMPAT); includes zconf.h

#include <cstddef>
#include <cstdlib>

#include "base/logging.h"
#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/writer.h"

namespace {

// Helper that snapshots the state of a z_stream structure.
struct ZlibSnapshot {
 public:
  explicit ZlibSnapshot(z_stream* zlib)
      : total_out(zlib->total_out),
        total_in(zlib->total_in),
        avail_in(zlib->avail_in),
        next_in(zlib->next_in) {}

  const uLong total_out;
  const uLong total_in;
  const uInt avail_in;
  Bytef* const next_in;
};

bool IsValidZlibStreamHeaderByte(uint8 first_byte) {
  // The first byte of a zlib stream contains the compression method
  // and the compression info. See http://www.ietf.org/rfc/rfc1950.txt
  // for more details.
  const uint8 compression_method = first_byte & 0xf;
  const uint8 compression_info = first_byte >> 4;
  // Zlib RFC states that compression method must be 8, and that
  // compression info must be 7 or less. If either of these does not
  // hold, we do not have a valid zlib stream.
  return (compression_method == 8 && compression_info <= 7);
}

// Whether the bytes left over after the end of a gzip member could be the start
// of another member (RFC 1952 allows a body of several, concatenated). A lone
// leftover 0x1f counts, as the rest of the signature may not have arrived.
bool StartsAnotherGzipMember(const Bytef* next_in, uInt avail_in) {
  return avail_in >= 1 && next_in[0] == 0x1f &&
         (avail_in == 1 || next_in[1] == 0x8b);
}

}  // namespace

namespace net_instaweb {

GzipInflater::GzipInflater(InflateType type)
    : zlib_(nullptr),
      format_(type == kGzip ? FORMAT_GZIP : FORMAT_ZLIB_STREAM),
      finished_(false),
      error_(false) {
  if (type != kGzip && type != kDeflate) {
    LOG(INFO) << "Received unexpected inflate type: " << type;
    error_ = true;
  }
}

GzipInflater::~GzipInflater() { Free(); }

void GzipInflater::Free() {
  if (zlib_ == nullptr) {
    // Already freed.
    return;
  }

  int err = inflateEnd(zlib_);
  if (err != Z_OK) {
    error_ = true;
  }

  free(zlib_);

  zlib_ = nullptr;
}

/* static */
bool GzipInflater::GetWindowBitsForFormat(StreamFormat format,
                                          int* out_window_bits) {
  // From zlib.h:
  //  [For zlib stream format] the windowBits parameter is the base
  //  two logarithm of the window size... windowBits can also be
  //  -8..-15 for raw inflate... or add 16 to decode only the gzip
  //  format.
  switch (format) {
    case FORMAT_GZIP:
      *out_window_bits = 31;
      return true;
    case FORMAT_ZLIB_STREAM:
      *out_window_bits = 15;
      return true;
    case FORMAT_RAW_INFLATE:
      *out_window_bits = -15;
      return true;
  }
  LOG(INFO) << "Unknown StreamFormat: " << format;
  return false;
}

bool GzipInflater::Init() {
  if (zlib_ != nullptr) {
    return false;
  }

  zlib_ = static_cast<z_stream*>(malloc(sizeof(z_stream)));
  if (zlib_ == nullptr) {
    return false;
  }
  memset(zlib_, 0, sizeof(z_stream));

  int window_bits = 0;
  if (!GetWindowBitsForFormat(format_, &window_bits)) {
    error_ = true;
    return false;
  }
  int err = inflateInit2(zlib_, window_bits);

  if (err != Z_OK) {
    Free();
    error_ = true;
    return false;
  }

  return true;
}

bool GzipInflater::HasUnconsumedInput() const {
  if (zlib_ == nullptr) {
    return false;
  }

  if (finished_ || error_) {
    return false;
  }

  return zlib_->avail_in > 0;
}

bool GzipInflater::SetInput(const void* in, size_t in_size) {
  if (zlib_ == nullptr) {
    return false;
  }

  if (HasUnconsumedInput()) {
    return false;
  }

  if (finished_) {
    return false;
  }

  if (error_) {
    return false;
  }

  if (in == nullptr || in_size == 0) {
    return false;
  }

  if (format_ == FORMAT_ZLIB_STREAM && zlib_->total_in == 0 &&
      !IsValidZlibStreamHeaderByte(static_cast<const uint8*>(in)[0])) {
    // Special case: Content-Encoding: deflate can sometimes be zlib
    // stream and sometimes be raw deflate. The header byte is not a
    // valid zlib stream header byte, so try to decode as raw deflate
    // format. See comments in SwitchToRawDeflateFormat for more
    // information.
    LOG(INFO) << "Detected invalid zlib stream header byte. "
              << "Trying raw deflate format.";
    SwitchToRawDeflateFormat();
  }

  SetInputInternal(in, in_size);
  return true;
}

void GzipInflater::SetInputInternal(const void* in, size_t in_size) {
  // The zlib library won't modify the buffer, but it does not use
  // const here, so we must const cast.
  zlib_->next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(in));
  zlib_->avail_in = static_cast<uInt>(in_size);
}

void GzipInflater::SwitchToRawDeflateFormat() {
  // The HTTP RFC indicates that the "deflate" Content-Encoding is
  // actually the zlib stream format: "The "zlib" format defined in
  // RFC 1950 [31] in combination with the "deflate" compression
  // mechanism described in RFC 1951 [29]."
  //
  // There is some confusion about this and some HTTP servers will
  // serve "raw deflate" whereas others will serve the correct zlib
  // stream format. From http://www.zlib.net/zlib_faq.html#faq39:
  //  "gzip" is the gzip format, and "deflate" is the zlib
  //  format. They should probably have called the second one "zlib"
  //  instead to avoid confusion with the raw deflate compressed data
  //  format. While the HTTP 1.1 RFC 2616 correctly points to the zlib
  //  specification in RFC for the "deflate" transfer encoding, there
  //  have been reports of servers and browsers that incorrectly
  //  produce or expect raw deflate data per the deflate specficiation
  //  in RFC 1951, most notably Microsoft. So even though the
  //  "deflate" transfer encoding using the zlib format would be the
  //  more efficient approach (and in fact exactly what the zlib
  //  format was designed for), using the "gzip" transfer encoding is
  //  probably more reliable due to an unfortunate choice of name on
  //  the part of the HTTP 1.1 authors."
  Free();
  format_ = FORMAT_RAW_INFLATE;
  Init();
}

int GzipInflater::InflateBytes(char* buf, size_t buf_size) {
  if (zlib_ == nullptr) {
    return -1;
  }

  if (!HasUnconsumedInput()) {
    return -1;
  }

  if (finished_) {
    return -1;
  }

  if (error_) {
    return -1;
  }

  if (buf == nullptr || buf_size == 0) {
    return -1;
  }

  // With a limit, ask for no more than one byte past it, which is enough to
  // tell that the input inflates past the limit.
  size_t out_size = buf_size;
  if (max_inflated_bytes_ >= 0) {
    const uint64 remaining = max_inflated_bytes_ - inflated_bytes_;
    if (remaining + 1 < out_size) {
      out_size = remaining + 1;
    }
  }

  zlib_->next_out = reinterpret_cast<Bytef*>(buf);
  zlib_->avail_out = static_cast<uInt>(out_size);

  // Take a snapshot of the zlib state before we attempt to inflate,
  // as we may need to recall the previous state if the inflate fails.
  const ZlibSnapshot zlib_snapshot(zlib_);
  int err = inflate(zlib_, Z_SYNC_FLUSH);

  if (format_ == FORMAT_ZLIB_STREAM && zlib_snapshot.total_in == 0 &&
      err == Z_DATA_ERROR) {
    // Special case: Content-Encoding: deflate can sometimes be zlib
    // stream and sometimes be raw deflate. We failed to decode the
    // response as zlib stream so we'll try raw deflate
    // format. Ideally we would auto-detect which of zlib stream and
    // raw deflate was being used, but the set of legal headers for
    // each stream overlaps, so the only sure way to detect is to try
    // one format, then switch the other if the first one fails.  See
    // comments in SwitchToRawDeflateFormat for more information.
    LOG(INFO) << "Failed to decode as zlib stream. Trying raw deflate.";
    SwitchToRawDeflateFormat();
    zlib_->next_in = zlib_snapshot.next_in;
    zlib_->avail_in = zlib_snapshot.avail_in;
    zlib_->next_out = reinterpret_cast<Bytef*>(buf);
    zlib_->avail_out = static_cast<uInt>(out_size);
    err = inflate(zlib_, Z_SYNC_FLUSH);
  }

  const size_t inflated_bytes = zlib_->total_out - zlib_snapshot.total_out;
  if (max_inflated_bytes_ >= 0 &&
      inflated_bytes_ + static_cast<int64>(inflated_bytes) >
          max_inflated_bytes_) {
    error_ = true;
    limit_exceeded_ = true;
    return -1;
  }
  inflated_bytes_ += inflated_bytes;

  if (err == Z_STREAM_END) {
    finished_ = true;
  } else if (err == Z_OK) {
    if (inflated_bytes < out_size) {
      // Sanity check that if we didn't fill the output buffer, it's
      // because we consumed all of the input.
      DCHECK(!HasUnconsumedInput());
    }
  } else if (err == Z_BUF_ERROR) {
    // Sanity check that if we encountered this error, it's because we
    // were unable to write any inflated bytes to the output
    // buffer. zlib documentation says that this is a non-terminal
    // error, so we do not set error_ to true here.
    DCHECK_EQ(inflated_bytes, static_cast<size_t>(0));
  } else {
    error_ = true;
    return -1;
  }

  return static_cast<int>(inflated_bytes);
}

bool GzipInflater::AnotherGzipMemberFollows() const {
  return finished_ && zlib_ != nullptr && format_ == FORMAT_GZIP &&
         StartsAnotherGzipMember(zlib_->next_in, zlib_->avail_in);
}

void GzipInflater::ShutDown() { Free(); }

// One-shot contiguous-buffer inflate/deflate code adapted from
// http://www.zlib.net/zpipe.c.  The Inflate usage model here is
// a little simpler to use than the incremental InflateBytes flow.
//
// TODO(jmarantz): make an incremental interface to Deflate.
bool GzipInflater::Deflate(StringPiece in, InflateType format,
                           int compression_level, Writer* writer) {
  z_stream strm;
  char out[kStackBufferSize];

  // set compression level
  if (compression_level < 0 || compression_level > 9) {
    compression_level = Z_DEFAULT_COMPRESSION;
  }

  // allocate deflate state
  strm.zalloc = Z_NULL;
  strm.zfree = Z_NULL;
  strm.opaque = Z_NULL;
  int ret;
  if (format == kGzip) {
    ret = deflateInit2(&strm, compression_level, Z_DEFLATED, 16 | 15, 8,
                       Z_DEFAULT_STRATEGY);
  } else {
    ret = deflateInit(&strm, compression_level);
  }
  if (ret != Z_OK) {
    return false;
  }

  // compress until end of file
  strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  strm.avail_in = in.size();
  // run deflate() on input until output buffer not full, finish
  // compression if all of source has been read in
  do {
    strm.avail_out = kStackBufferSize;
    strm.next_out = reinterpret_cast<Byte*>(out);
    ret = deflate(&strm, Z_FINISH);  // no bad return value
    if (ret == Z_STREAM_ERROR) {
      return false;
    }
    int have = kStackBufferSize - strm.avail_out;
    if (!writer->Write(StringPiece(out, have), nullptr)) {
      deflateEnd(&strm);
      return false;
    }
  } while (strm.avail_out == 0);
  if (strm.avail_in != 0) {
    return false;
  }

  // clean up and return
  deflateEnd(&strm);
  return true;
}

bool GzipInflater::Deflate(StringPiece in, InflateType format, Writer* writer) {
  return GzipInflater::Deflate(in, format, Z_DEFAULT_COMPRESSION, writer);
}

// TODO(jmarantz): Consider using the incremental interface to implement
// Inflate.
bool GzipInflater::Inflate(StringPiece in, InflateType format, Writer* writer) {
  z_stream strm;
  char out[kStackBufferSize];
  const int kOutSize = sizeof(out);

  // allocate inflate state
  strm.zalloc = Z_NULL;
  strm.zfree = Z_NULL;
  strm.opaque = Z_NULL;
  strm.avail_in = 0;
  strm.next_in = Z_NULL;
  if (format == kGzip) {
    if (inflateInit2(&strm, (16 + MAX_WBITS)) != Z_OK) {
      return false;
    }
  } else {
    if (inflateInit(&strm) != Z_OK) {
      return false;
    }
  }

  strm.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
  strm.avail_in = in.size();

  // run inflate() on input until the end of the stream, or until the output
  // buffer is not full, which means the input ran out first.
  bool stream_end = false;
  do {
    strm.avail_out = kOutSize;
    strm.next_out = reinterpret_cast<Bytef*>(out);
    switch (inflate(&strm, Z_NO_FLUSH)) {
      case Z_STREAM_ERROR:
        LOG(DFATAL) << "state should not be not clobbered";
        FALLTHROUGH_INTENDED;
      case Z_NEED_DICT:
        FALLTHROUGH_INTENDED;
      case Z_DATA_ERROR:
      case Z_MEM_ERROR:
        inflateEnd(&strm);
        return false;
      case Z_STREAM_END:
        stream_end = true;
        break;
      default:
        break;
    }
    int have = kOutSize - strm.avail_out;
    if (!writer->Write(StringPiece(static_cast<char*>(out), have), nullptr)) {
      inflateEnd(&strm);
      return false;
    }
  } while (!stream_end && strm.avail_out == 0);

  // Only a stream that reached its end, whose trailer zlib has checked, is
  // complete. A body that stops early is not. Neither is one with a further
  // gzip member, which this does not inflate: rather than drop that member,
  // fail.
  const bool complete =
      stream_end && (format != kGzip ||
                     !StartsAnotherGzipMember(strm.next_in, strm.avail_in));

  // clean up and return
  inflateEnd(&strm);
  return complete;
}

// All gzip files start with a ten-byte header beginning with 0x1f8b.
bool GzipInflater::HasGzipMagicBytes(StringPiece in) {
  return in.size() >= 10 && in[0] == static_cast<char>(0x1f) &&
         in[1] == static_cast<char>(0x8b);
}

namespace {

// Delegates to another writer but refuses to accept bytes beyond a fixed
// total, so an inflate whose output exceeds that total fails instead of
// buffering all of it.
class BoundedWriter : public Writer {
 public:
  BoundedWriter(Writer* sink, size_t max_bytes)
      : sink_(sink), max_bytes_(max_bytes), bytes_written_(0) {}

  bool Write(const StringPiece& str, MessageHandler* handler) override {
    if (str.size() > max_bytes_ - bytes_written_) {
      return false;
    }
    bytes_written_ += str.size();
    return sink_->Write(str, handler);
  }

  bool Flush(MessageHandler* handler) override { return sink_->Flush(handler); }

 private:
  Writer* sink_;
  size_t max_bytes_;
  size_t bytes_written_;

  BoundedWriter(const BoundedWriter&) = delete;
  BoundedWriter& operator=(const BoundedWriter&) = delete;
};

}  // namespace

bool GzipInflater::InflateWithLimit(StringPiece in, InflateType format,
                                    size_t max_inflated_bytes, Writer* writer) {
  BoundedWriter bounded(writer, max_inflated_bytes);
  return Inflate(in, format, &bounded);
}

}  // namespace net_instaweb

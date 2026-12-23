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

#include "pagespeed/system/daemon_abi.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/scoped_signal_block.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

#ifndef _WIN32
#include <dlfcn.h>
#else
#include <windows.h>
#endif

namespace net_instaweb {

#ifdef _WIN32
// The FILE name of the Windows artefact.  A NAME, never a path: on this
// platform the loader refuses anything that is not an absolute path (see
// NativeOps::Load), so a caller must join this to a directory -- the IIS
// port resolves it against its own module directory.
const char kDefaultDaemonLibraryName[] = "pagespeed.dll";
#else
const char kDefaultDaemonLibraryName[] = "libpagespeed.so";
#endif

DaemonAbi::DaemonAbi() = default;
DaemonAbi::~DaemonAbi() = default;

namespace {

// The three platform touch points of the run-time binding, in ONE place:
// open the library, look a symbol up, and what "close" means.  Everything
// else -- the bind order, the version gate, the layout handshakes, the
// error texts -- is written once, below, and is the same on every platform.
#ifdef _WIN32

// UTF-8 to wide, on the caller's stack; the loader's path argument stays
// UTF-8 everywhere else.  Returns false for invalid UTF-8 (or an empty
// input, which the caller reports with its own message): the two are errors
// in the path itself, not in anything the loader could answer.
bool Utf8ToWide(StringPiece utf8, std::wstring* out) {
  if (utf8.empty()) {
    return false;
  }
  const int length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                          static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return false;
  }
  out->assign(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                      static_cast<int>(utf8.size()), &(*out)[0], length);
  return true;
}

// Absolute in the forms this platform's loader fully qualifies: a
// drive-letter root ("X:\" or "X:/") or a UNC path, in either separator
// style ("\\host\share" or "//host/share").  A bare name and every relative
// or drive-relative form fail this, deliberately.  This is a FORM check, not
// a loadability guarantee: a `\\?\`-prefixed path passes it and fails at the
// API with the path named, which is the same honesty.
bool PathIsFullyQualified(StringPiece path) {
  if (path.size() < 2) {
    return false;  // also keeps the first-byte read below in bounds
  }
  const unsigned char drive = static_cast<unsigned char>(path[0]);
  // Drive letters are ASCII, never locale-dependent: isalpha() on a plain
  // char is undefined for bytes >= 0x80, and a UTF-8 path may start with one.
  const bool is_drive_letter =
      (drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z');
  return (path.size() >= 3 && is_drive_letter && path[1] == ':' &&
          (path[2] == '\\' || path[2] == '/')) ||
         (path.size() >= 2 && (path[0] == '\\' || path[0] == '/') &&
          path[0] == path[1]);
}

// GetLastError() rendered as UTF-8 text, with the trailing line break
// FormatMessage appends trimmed.
GoogleString LastErrorText(DWORD code) {
  wchar_t* message = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPWSTR>(&message), 0, nullptr);
  GoogleString out;
  if (length != 0 && message != nullptr) {
    std::wstring trimmed(message, length);
    while (!trimmed.empty() &&
           (trimmed.back() == L'\r' || trimmed.back() == L'\n' ||
            trimmed.back() == L' ')) {
      trimmed.pop_back();
    }
    const int utf8_length = WideCharToMultiByte(
        CP_UTF8, 0, trimmed.data(), static_cast<int>(trimmed.size()), nullptr,
        0, nullptr, nullptr);
    if (utf8_length > 0) {
      out.resize(utf8_length);
      WideCharToMultiByte(CP_UTF8, 0, trimmed.data(),
                          static_cast<int>(trimmed.size()), &out[0],
                          utf8_length, nullptr, nullptr);
    }
  }
  if (message != nullptr) {
    LocalFree(message);
  }
  if (out.empty()) {
    out = "error " + Integer64ToString(static_cast<int64>(code));
  }
  return out;
}

struct NativeOps {
  // UTF-8 path in, wide to the API.  The path must be ABSOLUTE, refused
  // before the API is touched: with LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR a
  // relative path fails with an opaque "parameter is incorrect", and a bare
  // name searched anywhere is the hijack surface the flags exist to close.
  // The two flags cover the application directory, System32 and directories
  // added via AddDllDirectory -- never PATH, never the current directory,
  // and never a bare LoadLibraryW.  (LoadLibraryExW is MAX_PATH-bound and
  // takes no \\?\ prefix; an install root past 260 characters is out of
  // scope here.)
  static void* Load(const GoogleString& path, GoogleString* error) {
    if (path.empty()) {
      StrAppend(error, "the optimizer library path is empty");
      return nullptr;
    }
    std::wstring wide;
    if (!Utf8ToWide(path, &wide)) {
      StrAppend(error,
                "the optimizer library path is not valid "
                "UTF-8: ",
                path);
      return nullptr;
    }
    if (!PathIsFullyQualified(path)) {
      StrAppend(error,
                "the optimizer library path must be absolute "
                "on this platform (the loader searches no "
                "directories): ",
                path);
      return nullptr;
    }
    // Thread-scoped and restored after the call: a failed load inside the
    // server process must never surface a dialog box, but flipping the
    // process-wide switch is not this library's to do inside a host
    // process.
    DWORD previous_mode = 0;
    const BOOL mode_changed =
        SetThreadErrorMode(SEM_FAILCRITICALERRORS, &previous_mode);
    HMODULE handle = LoadLibraryExW(
        wide.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    const DWORD why = handle == nullptr ? GetLastError() : 0;
    if (mode_changed != 0) {
      SetThreadErrorMode(previous_mode, nullptr);
    }
    if (handle == nullptr) {
      StrAppend(error, "cannot load the optimizer library ", path, ": ",
                LastErrorText(why));
    }
    return handle;
  }

  static void* Sym(void* handle, const char* symbol, GoogleString* error) {
    SetLastError(0);
    void* address = reinterpret_cast<void*>(
        GetProcAddress(static_cast<HMODULE>(handle), symbol));
    if (address == nullptr) {
      const DWORD why = GetLastError();
      StrAppend(error, "the optimizer library does not export ", symbol, ": ",
                LastErrorText(why));
    }
    return address;
  }

  static void Close(void* handle) {
    // NOT FreeLibrary, deliberately: the teardown order around
    // DLL_PROCESS_DETACH has a recycle-leak history in this module, and the
    // module already keeps process-lifetime singletons for the same reason.
    // The place a reader would look for the FreeLibrary is here: a
    // successfully returned binding is the process's, for the process's
    // lifetime.  A REJECTED library is a different operation, one call
    // below.
  }

  static void CloseUnused(void* handle) {
    // A REJECTED library was never accepted into use, so the never-free
    // rationale above does not cover it: a file that failed the version
    // gate, a required symbol or a layout handshake is freed here, so a bad
    // file does not stay mapped -- and, on Windows, locked against
    // replacement -- for the process's life.
    FreeLibrary(static_cast<HMODULE>(handle));
  }
};

#else

struct NativeOps {
  // RTLD_LOCAL: the daemon library's symbols stay private to this handle so
  // they can never satisfy an unrelated lookup elsewhere in the server.
  static void* Load(const GoogleString& path, GoogleString* error) {
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
      const char* why = dlerror();
      StrAppend(error, "cannot load the optimizer library ", path,
                why == nullptr ? "" : ": ", why == nullptr ? "" : why);
    }
    return handle;
  }

  static void* Sym(void* handle, const char* symbol, GoogleString* error) {
    dlerror();  // Clear any stale condition before the lookup.
    void* address = dlsym(handle, symbol);
    if (address == nullptr) {
      const char* why = dlerror();
      StrAppend(error, "the optimizer library does not export ", symbol,
                why == nullptr ? "" : ": ", why == nullptr ? "" : why);
    }
    return address;
  }

  static void Close(void* handle) { dlclose(handle); }

  // Same operation as Close on this platform: a rejected library is freed,
  // exactly as the destructor has always freed it.
  static void CloseUnused(void* handle) { dlclose(handle); }
};

#endif  // _WIN32

// Signatures of the entry points bound below.  Spelled out here rather than
// in the header so the only thing the rest of the tree sees is the C++
// interface, never a raw function pointer into the peer.
using VersionFn = int (*)();
using CacheConfigInitFn = void (*)(PsCacheConfig*);
using CacheConfigInitSizedFn = void (*)(PsCacheConfig*, size_t);
using CacheAttachFn = int (*)(const PsCacheConfig*, uint32_t, void**);
using CacheCloseFn = void (*)(void*);
using StrErrorFn = const char* (*)(int);
using LastErrorMessageFn = const char* (*)();
using SharedConfigVolumeSizeFn = uint64_t (*)(const char*);
using SharedConfigGenerationFn = uint32_t (*)(const char*);
using WriteParamsInitSizedFn = void (*)(PsWriteParams*, size_t);
using NotifyParamsInitSizedFn = void (*)(PsNotifyParams*, size_t);
using CacheWriteOriginalSiteFn = int (*)(void*, const char*, const char*,
                                         const char*, const char*,
                                         const PsWriteParams*, void**);
using WriteDataFn = int (*)(void*, const void*, size_t);
using WriteCloseFn = int (*)(void*);
using WriteAbortFn = void (*)(void*);
using VaryUncacheableFn = int (*)(const char*);
using VaryVariesAcceptFn = int (*)(const char*);
using ParseCacheControlFn = int (*)(const char*, PsCacheControl*);
using AgeAdjustedInsertTimeFn = uint32_t (*)(uint32_t, uint32_t);
using ClassifyFn = uint32_t (*)(const char*, const char*, const char*,
                                const char*);
using ClassifyContentTypeFn = int (*)(const char*);
using OptionContextSignatureFn = int (*)(const char*, size_t, char*, size_t);
using NotifyWorkerExFn = int (*)(const char*, const PsNotifyParams*);
using CacheReadBestSiteFn = int (*)(void*, const char*, const char*,
                                    const char*, const char*, uint32_t, void**);
using CacheReadAlternateSiteFn = int (*)(void*, const char*, const char*,
                                         const char*, const char*, uint8_t,
                                         void**);
using ReadContentFn = int (*)(const void*, const uint8_t**, size_t*);
using ReadUint32Fn = uint32_t (*)(const void*);
using ReadUint16Fn = uint16_t (*)(const void*);
using ReadUint8Fn = uint8_t (*)(const void*);
using ReadIntFn = int (*)(const void*);
using ReadStringFn = const char* (*)(const void*);
using ReadBytesFn = const uint8_t* (*)(const void*);
using ReadFreeFn = void (*)(void*);
using EvaluateFreshnessFn = int (*)(const PsFreshnessInput*,
                                    const PsFreshnessConfig*,
                                    PsFreshnessResult*);
using BuildCacheControlFn = int (*)(const PsCacheControlInput*, char*, size_t,
                                    size_t*, uint32_t*);
using ServeStatsOpenFn = int (*)(const char*, void**);
using ServeStatsRecordServeClassFn = void (*)(void*, int, uint32_t);
using ServeStatsRecordHitFn = void (*)(void*, int, uint64_t, uint64_t,
                                       uint32_t);
using ServeStatsRecordHitHostFn = void (*)(void*, int, uint64_t, uint64_t,
                                           uint32_t, const char*, size_t);
using ServeStatsRecordHitSplitFn = void (*)(void*, int, uint64_t, uint64_t,
                                            uint64_t, uint32_t, const char*,
                                            size_t);
using ReadEncodedOriginLengthFn = int (*)(const void*, uint64_t*);
using ServeStatsCloseFn = void (*)(void*);

using HtmlStoreClassifyFn = int (*)(int, const char*, const char*, uint32_t,
                                    int, const char* const*, const char* const*,
                                    size_t, uint64_t, int, const char*, size_t,
                                    uint64_t, uint32_t, int*, uint32_t*,
                                    uint32_t*, uint16_t*, int*, char*, size_t,
                                    size_t*);
using HtmlDecisionFormatFn = int (*)(const char* const*, const char* const*,
                                     size_t, char*, size_t, size_t*);
using HtmlStoreReasonNameFn = const char* (*)(int);

// The HTML serve set (1.13 + 1.14).  ps_error_t is pinned to int width by the
// peer, so the cache calls are spelled with int returns like every other.
using HtmlServeClassifyFn = int (*)(const PsHtmlServeRequest*,
                                    const PsHtmlStoredFacts*,
                                    PsHtmlServeVerdict*);
using HtmlServeReasonNameFn = const char* (*)(int);
using HtmlStoreWriteParamsFn = int (*)(int, uint32_t, uint32_t, uint16_t, int,
                                       int64_t, const char* const*, size_t,
                                       uint64_t, const char*, PsWriteParams*);
using HtmlStoredFactsFromReadsFn = int (*)(const void*, const void*,
                                           const void*, int,
                                           PsHtmlStoredFacts*);
using HtmlMarkdownEtagFn = int (*)(const uint8_t*, const uint8_t*, char*,
                                   size_t, size_t*);
using IfNoneMatchMatchesWeakFn = int (*)(const char*, const char*);
using CacheWriteHeadersSidecarSiteFn = int (*)(void*,
                                               const PsSidecarWriteParams*,
                                               const char* const*,
                                               const char* const*, size_t, int*,
                                               int*);
using HeadersSidecarReadFn = int (*)(void*, const char*, const char*,
                                     const char*, const char*, void**);
using HeaderBlockCountFn = size_t (*)(const void*);
using HeaderBlockGetFn = int (*)(const void*, size_t, const char**, size_t*,
                                 const char**, size_t*);
using HeaderBlockPairingHashFn = const uint8_t* (*)(const void*);
using HeaderBlockPairingFn = int (*)(const void*, const uint8_t*);
using HeaderBlockFreeFn = void (*)(void*);
using CacheRemoveSiteFn = int (*)(void*, const char*, const char*, const char*,
                                  const char*);
using CacheWriteSitePurgeEpochFn = int (*)(void*, const char*, uint64_t);
using CacheReadSitePurgeEpochFn = int (*)(void*, const char*, uint64_t*);
using ReadSharedConfigIntFn = int (*)(const char*);
using WantsAgentMarkdownFn = int (*)(const char*);

// The resolved HTML serve set.  Filled as a whole or left empty: see
// LibraryDaemonAbi::BindHtmlServeSet.
struct HtmlServeSetFns {
  HtmlServeClassifyFn serve_classify = nullptr;
  HtmlServeReasonNameFn serve_reason_name = nullptr;
  HtmlStoreWriteParamsFn store_write_params = nullptr;
  HtmlStoredFactsFromReadsFn stored_facts_from_reads = nullptr;
  HtmlMarkdownEtagFn markdown_etag = nullptr;
  IfNoneMatchMatchesWeakFn if_none_match_matches_weak = nullptr;
  CacheWriteHeadersSidecarSiteFn write_headers_sidecar_site = nullptr;
  HeadersSidecarReadFn headers_sidecar_read = nullptr;
  HeaderBlockCountFn header_block_count = nullptr;
  HeaderBlockGetFn header_block_get = nullptr;
  HeaderBlockPairingHashFn header_block_pairing_hash = nullptr;
  HeaderBlockPairingFn header_block_pairing = nullptr;
  HeaderBlockFreeFn header_block_free = nullptr;
  ReadSharedConfigIntFn read_shared_config_html_mode = nullptr;
  ReadSharedConfigIntFn read_shared_config_agent_entitled = nullptr;
  WantsAgentMarkdownFn wants_agent_markdown = nullptr;
};

// The 1.15 serve set.
using HtmlRequestGuardFn = int (*)(const char*, const char* const*,
                                   const char* const*, size_t, const char*,
                                   PsHtmlRequestGuard*);
using HtmlClassifyCookiesFn = int (*)(const char* const*, size_t, int,
                                      const char* const*, size_t,
                                      PsHtmlCookieSpan*, size_t,
                                      PsHtmlCookieClass*);
using HtmlIgnoreCookieGuardFn = int (*)(const char*, int*);
using HtmlPolicyStampFn = int (*)(int, int, uint32_t, const char* const*,
                                  size_t, uint64_t*);
using HtmlUnsafeMethodInvalidatesFn = int (*)(const char*, int);
using HeaderBlockPolicyStampFn = int (*)(const void*, uint64_t*);
using HtmlStoredFactsFromReadsExFn = int (*)(const void*, const void*,
                                             const void*, int, const void*,
                                             PsHtmlStoredFacts*);

// The 1.16 set.
using MarkdownSelectEncodingFn = int (*)(const char* const*, size_t, int*);
using HtmlStoredFactsFromReadsCodedFn = int (*)(const void*, const void*,
                                                const void*, int, const void*,
                                                const void*, int,
                                                PsHtmlStoredFacts*);
using HtmlMarkdownEtagCodedFn = int (*)(const uint8_t*, const uint8_t*, int,
                                        char*, size_t, size_t*);
using ReadSharedConfigMarkdownCodingsFn = int (*)(const char*);

// The resolved 1.16 set.  Filled as a whole or left empty: see
// LibraryDaemonAbi::BindHtmlServe16Set.
struct HtmlServe16SetFns {
  MarkdownSelectEncodingFn select_encoding = nullptr;
  HtmlStoredFactsFromReadsCodedFn stored_facts_from_reads_coded = nullptr;
  HtmlMarkdownEtagCodedFn markdown_etag_coded = nullptr;
  ReadSharedConfigMarkdownCodingsFn read_shared_config_markdown_codings =
      nullptr;
};

// The 1.17 set.
using ReadSharedConfigModuleMarkdownFn = int (*)(const char*);

// The resolved 1.17 set.  Filled as a whole or left empty: see
// LibraryDaemonAbi::BindHtmlServe17Set.
struct HtmlServe17SetFns {
  ReadSharedConfigModuleMarkdownFn read_shared_config_module_markdown = nullptr;
};

// The resolved 1.15 set.  Filled as a whole or left empty: see
// LibraryDaemonAbi::BindHtmlServe15Set.
struct HtmlServe15SetFns {
  HeaderBlockPolicyStampFn header_block_policy_stamp = nullptr;
  HtmlStoredFactsFromReadsExFn stored_facts_from_reads_ex = nullptr;
  HtmlRequestGuardFn request_guard = nullptr;
  HtmlClassifyCookiesFn classify_cookies = nullptr;
  HtmlIgnoreCookieGuardFn ignore_cookie_guard = nullptr;
  HtmlPolicyStampFn policy_stamp = nullptr;
  HtmlUnsafeMethodInvalidatesFn unsafe_method_invalidates = nullptr;
};

class LibraryDaemonAbi : public DaemonAbi {
 public:
  explicit LibraryDaemonAbi(void* handle) : handle_(handle) {}

  ~LibraryDaemonAbi() override {
    if (handle_ != nullptr) {
      NativeOps::Close(handle_);
    }
  }

  // The loader calls this when it REJECTS the library after a successful
  // open: the handle is freed by the caller (CloseUnused), and the
  // destructor must not free it a second time.
  void ForgetHandle() { handle_ = nullptr; }

  int VersionMajor() const override { return version_major_(); }
  int VersionMinor() const override { return version_minor_(); }

  void CacheConfigInit(PsCacheConfig* config) const override {
    if (cache_config_init_sized_ != nullptr) {
      // sizeof(PsCacheConfig), NOT the size of the buffer behind it.  The
      // sized spelling records the number it is given as the struct's size,
      // so handing it the over-allocation would have it describe a struct
      // this build does not have -- and the caller would then be telling
      // ps_cache_open to read fields that are not there.
      cache_config_init_sized_(config, sizeof(PsCacheConfig));
      return;
    }
    // Older daemon: the initializer writes its own struct's worth regardless
    // of what we own.  The caller's over-allocation is what makes that safe;
    // there is nothing to pass and nothing to check first.
    cache_config_init_(config);
  }

  bool HasSizedCacheConfigInit() const override {
    return cache_config_init_sized_ != nullptr;
  }

  uint64_t SharedConfigVolumeSize(const char* volume_path) const override {
    if (shared_config_volume_size_ == nullptr) {
      return 0;
    }
    return shared_config_volume_size_(volume_path);
  }

  bool PublishesHtmlStorePolicy() const override {
    return html_store_classify_ != nullptr;
  }

  int HtmlStoreClassify(int mode, const char* method, const char* url_path,
                        uint32_t request_flags, int status,
                        const char* const* names, const char* const* values,
                        size_t count, uint64_t body_bytes, int body_complete,
                        const char* body_prefix, size_t body_prefix_len,
                        uint64_t max_body_bytes, uint32_t now_seconds,
                        int* out_reason, uint32_t* out_lifetime_s,
                        uint32_t* out_flags, uint16_t* out_cc_flags,
                        int* out_sidecar, char* detail_buf,
                        size_t detail_capacity,
                        size_t* out_detail_len) const override {
    if (html_store_classify_ == nullptr) return -1;
    // A library below 1.15 does not know the serve-cached-html mode.
    if (mode == kPsHtmlCacheServeCachedHtml && !HasHtmlServe15Set()) {
      return -1;
    }
    return html_store_classify_(
        mode, method, url_path, request_flags, status, names, values, count,
        body_bytes, body_complete, body_prefix, body_prefix_len, max_body_bytes,
        now_seconds, out_reason, out_lifetime_s, out_flags, out_cc_flags,
        out_sidecar, detail_buf, detail_capacity, out_detail_len);
  }

  int HtmlDecisionFormat(const char* const* keys, const char* const* values,
                         size_t count, char* buf, size_t capacity,
                         size_t* out_len) const override {
    if (html_decision_format_ == nullptr) return -1;
    return html_decision_format_(keys, values, count, buf, capacity, out_len);
  }

  const char* HtmlStoreReasonName(int reason) const override {
    if (html_store_reason_name_ == nullptr) return nullptr;
    return html_store_reason_name_(reason);
  }

  bool PublishesVolumeSize() const override {
    return shared_config_volume_size_ != nullptr;
  }

  // The HTML serve set.  html_serve_ is either wholly bound or wholly empty,
  // so testing one pointer answers for the set.
  bool HasHtmlServeSet() const override {
    return html_serve_.serve_classify != nullptr;
  }

  GoogleString HtmlServeSetUnavailableReason() const override {
    return html_serve_unavailable_;
  }

  int HtmlServeClassify(const PsHtmlServeRequest* request,
                        const PsHtmlStoredFacts* facts,
                        PsHtmlServeVerdict* out) const override {
    if (!HasHtmlServeSet()) return -1;
    if (HasHtmlServe18Set() || request == nullptr || facts == nullptr ||
        out == nullptr) {
      return html_serve_.serve_classify(request, facts, out);
    }
    if (HasHtmlServe16Set()) {
      // A library below 1.18 is sent nothing past the 1.17 sizes: no
      // grace_s, so it serves fresh entries only, and its verdict ends
      // before serve_flags, which reads zero.
      return ServeClassifyAtSize17(request, facts, out);
    }
    if (HasHtmlServe15Set()) {
      // A library below 1.16 is sent the 1.15 verdict size, and nothing it
      // could read as a coding: the plain copy, exactly as before.
      PsHtmlServeRequest plain_request = *request;
      if (plain_request.struct_size > kPsHtmlServeRequestSize17) {
        plain_request.struct_size = kPsHtmlServeRequestSize17;
      }
      if (plain_request.struct_size >= kPsHtmlServeRequestSize17) {
        plain_request.markdown_encoding = 0;
      }
      PsHtmlStoredFacts short_facts = *facts;
      if (short_facts.struct_size > kPsHtmlStoredFactsSize17) {
        short_facts.struct_size = kPsHtmlStoredFactsSize17;
      }
      plain_request.request_flags &=
          ~(kPsHtmlServeRequestIdentityOk | kPsHtmlServeRequestEncodingNone);
      return ServeClassifyAtVerdictSize15(&plain_request, &short_facts, out);
    }
    // A library below 1.15 reads only the 1.14 prefix of a larger request:
    // it would serve HTML in serve-cached-html with no scope, no cap and no
    // fresh-only.  That mode is never sent to it, and nothing past the 1.14
    // sizes is either, whatever the caller stamped.
    if (request->mode == kPsHtmlCacheServeCachedHtml) return -1;
    PsHtmlServeRequest short_request = *request;
    if (short_request.struct_size > kPsHtmlServeRequestSize14) {
      short_request.struct_size = kPsHtmlServeRequestSize14;
    }
    short_request.request_flags &=
        ~(kPsHtmlServeRequestIdentityOk | kPsHtmlServeRequestEncodingNone);
    PsHtmlStoredFacts short_facts = *facts;
    if (short_facts.struct_size > kPsHtmlStoredFactsSize14) {
      short_facts.struct_size = kPsHtmlStoredFactsSize14;
    }
    return ServeClassifyAtVerdictSize15(&short_request, &short_facts, out);
  }

  // A 1.16 or 1.17 library: the request and the facts at no more than their
  // 1.17 sizes, the verdict at no more than its 1.17 size, and the caller's
  // struct_size and 1.18 fields (zero) restored after.
  int ServeClassifyAtSize17(const PsHtmlServeRequest* request,
                            const PsHtmlStoredFacts* facts,
                            PsHtmlServeVerdict* out) const {
    PsHtmlServeRequest short_request = *request;
    if (short_request.struct_size > kPsHtmlServeRequestSize17) {
      short_request.struct_size = kPsHtmlServeRequestSize17;
    }
    PsHtmlStoredFacts short_facts = *facts;
    if (short_facts.struct_size > kPsHtmlStoredFactsSize17) {
      short_facts.struct_size = kPsHtmlStoredFactsSize17;
    }
    const size_t size = out->struct_size;
    if (size <= kPsHtmlServeVerdictSize17) {
      return html_serve_.serve_classify(&short_request, &short_facts, out);
    }
    out->struct_size = kPsHtmlServeVerdictSize17;
    const int rc =
        html_serve_.serve_classify(&short_request, &short_facts, out);
    out->struct_size = size;
    memset(
        reinterpret_cast<char*>(out) + kPsHtmlServeVerdictSize17, 0,
        std::min(size, sizeof(PsHtmlServeVerdict)) - kPsHtmlServeVerdictSize17);
    return rc;
  }

  // The verdict at no more than the 1.15 size, and the caller's struct_size
  // and 1.16 field (zero) restored after: a library below 1.16 never writes
  // past the 1.15 verdict.
  int ServeClassifyAtVerdictSize15(const PsHtmlServeRequest* request,
                                   const PsHtmlStoredFacts* facts,
                                   PsHtmlServeVerdict* out) const {
    const size_t size = out->struct_size;
    if (size <= kPsHtmlServeVerdictSize15) {
      return html_serve_.serve_classify(request, facts, out);
    }
    out->struct_size = kPsHtmlServeVerdictSize15;
    const int rc = html_serve_.serve_classify(request, facts, out);
    out->struct_size = size;
    // Every byte of the 1.16 part the caller's struct reaches reads zero:
    // identity, and the reserved word.
    memset(
        reinterpret_cast<char*>(out) + kPsHtmlServeVerdictSize15, 0,
        std::min(size, sizeof(PsHtmlServeVerdict)) - kPsHtmlServeVerdictSize15);
    return rc;
  }

  const char* HtmlServeReasonName(int reason) const override {
    if (!HasHtmlServeSet()) return nullptr;
    return html_serve_.serve_reason_name(reason);
  }

  int HtmlStoreWriteParams(int action, uint32_t lifetime_s,
                           uint32_t store_flags, uint16_t cc_flags,
                           int sidecar_stored, int64_t capture_start_ms,
                           const char* const* age_lines, size_t age_count,
                           uint64_t content_length,
                           const char* origin_content_type,
                           PsWriteParams* params) const override {
    if (!HasHtmlServeSet()) return -1;
    return html_serve_.store_write_params(
        action, lifetime_s, store_flags, cc_flags, sidecar_stored,
        capture_start_ms, age_lines, age_count, content_length,
        origin_content_type, params);
  }

  int HtmlStoredFactsFromReads(const void* original, const void* markdown,
                               const void* withheld_marker, int sidecar_present,
                               PsHtmlStoredFacts* out) const override {
    if (!HasHtmlServeSet()) return -1;
    if (HasHtmlServe15Set() || out == nullptr ||
        out->struct_size <= kPsHtmlStoredFactsSize14) {
      return html_serve_.stored_facts_from_reads(
          original, markdown, withheld_marker, sidecar_present, out);
    }
    // An older library is told the size it knows; the rest reads as zero.
    const size_t size = out->struct_size;
    out->struct_size = kPsHtmlStoredFactsSize14;
    const int rc = html_serve_.stored_facts_from_reads(
        original, markdown, withheld_marker, sidecar_present, out);
    out->struct_size = size;
    // Zeroed only when the caller's struct reaches it.
    if (size >=
        offsetof(PsHtmlStoredFacts, entry_policy_stamp) + sizeof(uint64_t)) {
      out->entry_policy_stamp = 0;
    }
    return rc;
  }

  bool HasHtmlServe15Set() const override {
    return html_serve15_.request_guard != nullptr;
  }

  GoogleString HtmlServe15SetUnavailableReason() const override {
    return html_serve15_unavailable_;
  }

  int HtmlRequestGuard(const char* raw_path, const char* const* names,
                       const char* const* values, size_t count,
                       const char* keyed_scheme,
                       PsHtmlRequestGuard* out) const override {
    if (!HasHtmlServe15Set()) return -1;
    return html_serve15_.request_guard(raw_path, names, values, count,
                                       keyed_scheme, out);
  }

  int HtmlClassifyCookies(const char* const* lines, size_t line_count,
                          int ignore_builtin, const char* const* additions,
                          size_t addition_count,
                          PsHtmlCookieSpan* ignorable_values,
                          size_t ignorable_capacity,
                          PsHtmlCookieClass* out) const override {
    if (!HasHtmlServe15Set()) return -1;
    return html_serve15_.classify_cookies(
        lines, line_count, ignore_builtin, additions, addition_count,
        ignorable_values, ignorable_capacity, out);
  }

  int HtmlIgnoreCookieGuard(const char* addition,
                            int* out_warning) const override {
    if (!HasHtmlServe15Set()) return -1;
    return html_serve15_.ignore_cookie_guard(addition, out_warning);
  }

  int HtmlPolicyStamp(int credentialed, int ignore_builtin,
                      uint32_t list_version, const char* const* additions,
                      size_t addition_count, uint64_t* out) const override {
    if (!HasHtmlServe15Set()) return -1;
    return html_serve15_.policy_stamp(credentialed, ignore_builtin,
                                      list_version, additions, addition_count,
                                      out);
  }

  int HtmlUnsafeMethodInvalidates(const char* method,
                                  int status) const override {
    if (!HasHtmlServe15Set()) return 0;
    return html_serve15_.unsafe_method_invalidates(method, status);
  }

  int HeaderBlockPolicyStamp(const void* block, uint64_t* out) const override {
    if (!HasHtmlServe15Set()) return -1;
    return html_serve15_.header_block_policy_stamp(block, out);
  }

  int HtmlStoredFactsFromReadsEx(const void* original, const void* markdown,
                                 const void* withheld_marker,
                                 int sidecar_present, const void* block,
                                 PsHtmlStoredFacts* out) const override {
    if (!HasHtmlServe15Set()) return -1;
    return html_serve15_.stored_facts_from_reads_ex(
        original, markdown, withheld_marker, sidecar_present, block, out);
  }

  bool HasHtmlServe16Set() const override {
    return html_serve16_.select_encoding != nullptr;
  }

  GoogleString HtmlServe16SetUnavailableReason() const override {
    return html_serve16_unavailable_;
  }

  int MarkdownSelectEncoding(const char* const* lines, size_t count,
                             int* out_order) const override {
    if (!HasHtmlServe16Set()) return -1;
    return html_serve16_.select_encoding(lines, count, out_order);
  }

  int HtmlStoredFactsFromReadsCoded(const void* original, const void* markdown,
                                    const void* withheld_marker,
                                    int sidecar_present, const void* block,
                                    const void* coded, int coding,
                                    PsHtmlStoredFacts* out) const override {
    if (!HasHtmlServe16Set()) return -1;
    return html_serve16_.stored_facts_from_reads_coded(
        original, markdown, withheld_marker, sidecar_present, block, coded,
        coding, out);
  }

  int HtmlMarkdownEtagCoded(const uint8_t* binding_hash,
                            const uint8_t* markdown_hash, int coding, char* buf,
                            size_t capacity, size_t* out_len) const override {
    if (!HasHtmlServe16Set()) return -1;
    return html_serve16_.markdown_etag_coded(binding_hash, markdown_hash,
                                             coding, buf, capacity, out_len);
  }

  int ReadSharedConfigMarkdownCodings(const char* cache_path) const override {
    if (!HasHtmlServe16Set()) return -1;
    return html_serve16_.read_shared_config_markdown_codings(cache_path);
  }

  bool HasHtmlServe17Set() const override {
    return html_serve17_.read_shared_config_module_markdown != nullptr;
  }

  GoogleString HtmlServe17SetUnavailableReason() const override {
    return html_serve17_unavailable_;
  }

  int ReadSharedConfigModuleMarkdown(const char* cache_path) const override {
    if (!HasHtmlServe17Set()) return -1;
    return html_serve17_.read_shared_config_module_markdown(cache_path);
  }

  bool HasHtmlServe18Set() const override { return html_serve18_; }

  int HtmlMarkdownEtag(const uint8_t* binding_hash,
                       const uint8_t* markdown_hash, char* buf, size_t capacity,
                       size_t* out_len) const override {
    if (!HasHtmlServeSet()) return -1;
    return html_serve_.markdown_etag(binding_hash, markdown_hash, buf, capacity,
                                     out_len);
  }

  int IfNoneMatchMatchesWeak(const char* if_none_match,
                             const char* etag) const override {
    if (!HasHtmlServeSet()) return -1;
    return html_serve_.if_none_match_matches_weak(if_none_match, etag);
  }

  int CacheWriteHeadersSidecarSite(void* cache,
                                   const PsSidecarWriteParams* params,
                                   const char* const* names,
                                   const char* const* values, size_t count,
                                   int* out_verdict,
                                   int* out_stored) const override {
    if (!HasHtmlServeSet()) return kPsErrInvalidArg;
    if (HasHtmlServe15Set() || params == nullptr ||
        params->struct_size <= kPsSidecarWriteParamsSize13) {
      return html_serve_.write_headers_sidecar_site(
          cache, params, names, values, count, out_verdict, out_stored);
    }
    // A format the library cannot write is refused rather than written as
    // an earlier one; otherwise it is told the size it knows.
    if (params->write_flags != 0) return kPsErrInvalidArg;
    PsSidecarWriteParams short_params = *params;
    short_params.struct_size = kPsSidecarWriteParamsSize13;
    return html_serve_.write_headers_sidecar_site(
        cache, &short_params, names, values, count, out_verdict, out_stored);
  }

  int HeadersSidecarRead(void* cache, const char* url, const char* hostname,
                         const char* scheme, const char* site,
                         void** out_block) const override {
    if (!HasHtmlServeSet()) {
      return DaemonAbi::HeadersSidecarRead(cache, url, hostname, scheme, site,
                                           out_block);
    }
    return html_serve_.headers_sidecar_read(cache, url, hostname, scheme, site,
                                            out_block);
  }

  size_t HeaderBlockCount(const void* block) const override {
    if (!HasHtmlServeSet()) return 0;
    return html_serve_.header_block_count(block);
  }

  int HeaderBlockGet(const void* block, size_t index, const char** out_name,
                     size_t* out_name_len, const char** out_value,
                     size_t* out_value_len) const override {
    if (!HasHtmlServeSet()) return kPsErrInvalidArg;
    return html_serve_.header_block_get(block, index, out_name, out_name_len,
                                        out_value, out_value_len);
  }

  const uint8_t* HeaderBlockPairingHash(const void* block) const override {
    if (!HasHtmlServeSet()) return nullptr;
    return html_serve_.header_block_pairing_hash(block);
  }

  int HeaderBlockPairing(const void* block,
                         const uint8_t* entry_hash) const override {
    if (!HasHtmlServeSet()) return -1;
    return html_serve_.header_block_pairing(block, entry_hash);
  }

  void HeaderBlockFree(void* block) const override {
    if (!HasHtmlServeSet()) return;
    html_serve_.header_block_free(block);
  }

  // The three purge-time calls are bound with the floor (BindAll), so they
  // reach the library whether or not the HTML serve set is bound.
  int CacheRemoveSite(void* cache, const char* url, const char* hostname,
                      const char* scheme, const char* site) const override {
    return cache_remove_site_(cache, url, hostname, scheme, site);
  }

  int CacheWriteSitePurgeEpoch(void* cache, const char* site,
                               uint64_t epoch_s) const override {
    return write_site_purge_epoch_(cache, site, epoch_s);
  }

  int CacheReadSitePurgeEpoch(void* cache, const char* site,
                              uint64_t* out_epoch_s) const override {
    return read_site_purge_epoch_(cache, site, out_epoch_s);
  }

  int ReadSharedConfigHtmlMode(const char* cache_path) const override {
    if (!HasHtmlServeSet()) return -1;
    return html_serve_.read_shared_config_html_mode(cache_path);
  }

  int ReadSharedConfigAgentEntitled(const char* cache_path) const override {
    if (!HasHtmlServeSet()) return -1;
    return html_serve_.read_shared_config_agent_entitled(cache_path);
  }

  int WantsAgentMarkdown(const char* accept) const override {
    if (!HasHtmlServeSet()) return 0;
    return html_serve_.wants_agent_markdown(accept);
  }

  uint32_t SharedConfigGeneration(const char* volume_path) const override {
    if (shared_config_generation_ == nullptr) {
      return 0;
    }
    return shared_config_generation_(volume_path);
  }

  bool PublishesGeneration() const override {
    return shared_config_generation_ != nullptr;
  }

  bool PublishesLastErrorMessage() const override {
    return last_error_message_ != nullptr;
  }

  bool HasCacheAttach() const override { return cache_attach_ != nullptr; }

  int CacheAttach(const PsCacheConfig* config, uint32_t wait_limit_ms,
                  void** out_cache) const override {
    if (cache_attach_ == nullptr) {
      return kPsErrInvalidArg;
    }
    // The threads of the opened cache start in this call.
    ScopedSignalBlock no_signals;
    return cache_attach_(config, wait_limit_ms, out_cache);
  }

  void CacheClose(void* cache) const override { cache_close_(cache); }

  const char* StrError(int error) const override { return str_error_(error); }

  const char* LastErrorMessage() const override {
    if (last_error_message_ == nullptr) {
      return nullptr;
    }
    return last_error_message_();
  }

  void WriteParamsInit(PsWriteParams* params) const override {
    write_params_init_sized_(params, sizeof(PsWriteParams));
  }

  void NotifyParamsInit(PsNotifyParams* params) const override {
    notify_params_init_sized_(params, sizeof(PsNotifyParams));
  }

  int CacheWriteOriginalSite(void* cache, const char* url, const char* hostname,
                             const char* scheme, const char* site,
                             const PsWriteParams* params,
                             void** out_handle) const override {
    return cache_write_original_site_(cache, url, hostname, scheme, site,
                                      params, out_handle);
  }

  int WriteData(void* handle, const void* data, size_t length) const override {
    return write_data_(handle, data, length);
  }

  int WriteClose(void* handle) const override { return write_close_(handle); }

  void WriteAbort(void* handle) const override { write_abort_(handle); }

  int VaryUncacheable(const char* vary) const override {
    return vary_uncacheable_(vary);
  }

  int VaryVariesAccept(const char* vary) const override {
    return vary_varies_accept_(vary);
  }

  int ParseCacheControl(const char* header_value,
                        PsCacheControl* out) const override {
    return parse_cache_control_(header_value, out);
  }

  uint32_t AgeAdjustedInsertTime(uint32_t now_seconds,
                                 uint32_t age_seconds) const override {
    return age_adjusted_insert_time_(now_seconds, age_seconds);
  }

  uint32_t Classify(const char* accept, const char* user_agent,
                    const char* save_data,
                    const char* accept_encoding) const override {
    return classify_(accept, user_agent, save_data, accept_encoding);
  }

  int ClassifyContentType(const char* content_type_header) const override {
    return classify_content_type_(content_type_header);
  }

  int OptionContextSignature(const char* payload, size_t payload_length,
                             char* out, size_t out_size) const override {
    return option_context_signature_(payload, payload_length, out, out_size);
  }

  int NotifyWorker(const char* socket_path,
                   const PsNotifyParams* params) const override {
    return notify_worker_ex_(socket_path, params);
  }

  int CacheReadBestSite(void* cache, const char* url, const char* hostname,
                        const char* scheme, const char* site, uint32_t mask,
                        void** out_result) const override {
    return cache_read_best_site_(cache, url, hostname, scheme, site, mask,
                                 out_result);
  }

  int CacheReadAlternateSite(void* cache, const char* url, const char* hostname,
                             const char* scheme, const char* site,
                             uint8_t alternate_id,
                             void** out_result) const override {
    return cache_read_alternate_site_(cache, url, hostname, scheme, site,
                                      alternate_id, out_result);
  }

  int ReadContent(const void* result, const uint8_t** out_data,
                  size_t* out_length) const override {
    return read_content_(result, out_data, out_length);
  }

  uint32_t ReadMask(const void* result) const override {
    return read_mask_(result);
  }

  uint8_t ReadFlags(const void* result) const override {
    return read_flags_(result);
  }

  int ReadContentType(const void* result) const override {
    return read_content_type_(result);
  }

  const char* ReadOriginContentType(const void* result) const override {
    return read_origin_content_type_(result);
  }

  uint32_t ReadCacheInsertedAt(const void* result) const override {
    return read_cache_inserted_at_(result);
  }

  uint32_t ReadOriginMaxAge(const void* result) const override {
    return read_origin_max_age_(result);
  }

  uint32_t ReadOriginSMaxAge(const void* result) const override {
    return read_origin_s_maxage_(result);
  }

  uint16_t ReadOriginCcFlags(const void* result) const override {
    return read_origin_cc_flags_(result);
  }

  uint32_t ReadOriginLastModified(const void* result) const override {
    return read_origin_last_modified_(result);
  }

  const char* ReadOriginEtag(const void* result) const override {
    return read_origin_etag_(result);
  }

  const uint8_t* ReadOriginHtmlHash(const void* result) const override {
    return read_origin_html_hash_(result);
  }

  int ReadIsWorkerProcessed(const void* result) const override {
    return read_is_worker_processed_(result);
  }

  uint32_t ReadOriginContentLength(const void* result) const override {
    return read_origin_content_length_(result);
  }

  bool ReadEncodedOriginLength(const void* result,
                               uint64_t* out) const override {
    return read_encoded_origin_length_ != nullptr &&
           read_encoded_origin_length_(result, out) != 0;
  }

  bool ServeStatsRecordHitSplit(void* handle, int content_type,
                                uint64_t original_bytes,
                                uint64_t encoded_origin_bytes,
                                uint64_t optimized_bytes, uint32_t mask,
                                StringPiece host) const override {
    if (serve_stats_record_hit_split_ == nullptr) {
      return false;
    }
    serve_stats_record_hit_split_(handle, content_type, original_bytes,
                                  encoded_origin_bytes, optimized_bytes, mask,
                                  host.data(), host.size());
    return true;
  }

  void ReadFree(void* result) const override { read_free_(result); }

  int EvaluateFreshness(const PsFreshnessInput* input,
                        const PsFreshnessConfig* config,
                        PsFreshnessResult* out) const override {
    return evaluate_freshness_(input, config, out);
  }

  int BuildCacheControl(const PsCacheControlInput* input, char* buf,
                        size_t capacity, size_t* out_len,
                        uint32_t* out_final_max_age) const override {
    return build_cache_control_(input, buf, capacity, out_len,
                                out_final_max_age);
  }

  int ServeStatsOpen(const char* cache_path, void** out_handle) const override {
    return serve_stats_open_(cache_path, out_handle);
  }

  void ServeStatsRecordServeClass(void* handle, int serve_class,
                                  uint32_t flags) const override {
    serve_stats_record_serve_class_(handle, serve_class, flags);
  }

  void ServeStatsRecordHit(void* handle, int content_type,
                           uint64_t original_bytes, uint64_t optimized_bytes,
                           uint32_t mask) const override {
    serve_stats_record_hit_(handle, content_type, original_bytes,
                            optimized_bytes, mask);
  }

  bool ServeStatsRecordHitForHost(void* handle, int content_type,
                                  uint64_t original_bytes,
                                  uint64_t optimized_bytes, uint32_t mask,
                                  StringPiece host) const override {
    if (serve_stats_record_hit_host_ == nullptr) {
      return false;
    }
    serve_stats_record_hit_host_(handle, content_type, original_bytes,
                                 optimized_bytes, mask, host.data(),
                                 host.size());
    return true;
  }

  void ServeStatsClose(void* handle) const override {
    serve_stats_close_(handle);
  }

  // Binds every symbol, naming the first one that is missing.  Returns false
  // and leaves the object unusable if any is absent -- a partially bound ABI
  // is never handed out.
  // The two version accessors, bound BEFORE anything else so the version gate
  // can run first.
  //
  // ORDER IS THE WHOLE POINT HERE.  Every symbol below the floor's minor is
  // bound unconditionally, so a daemon a minor too old fails on whichever
  // entry point it happens to be missing -- "the optimizer daemon library does
  // not export ps_vary_varies_accept" -- which reads to an operator like a
  // broken package rather than an old one.  Asking the version first turns the
  // same refusal into the sentence that names the version it has, the version
  // this build needs, and therefore what to do about it.  These two have been
  // at 1.0 since the ABI existed, so a library that cannot answer them is not
  // an old daemon at all.
  bool BindVersion(GoogleString* error) {
    return Bind("ps_version_major", &version_major_, error) &&
           Bind("ps_version_minor", &version_minor_, error);
  }

  bool BindAll(GoogleString* error) {
    return Bind("ps_cache_config_init", &cache_config_init_, error) &&
           Bind("ps_cache_close", &cache_close_, error) &&
           Bind("ps_strerror", &str_error_, error) &&
           Bind("ps_write_params_init_sized", &write_params_init_sized_,
                error) &&
           Bind("ps_notify_params_init_sized", &notify_params_init_sized_,
                error) &&
           // The SITED writer, never the unsited one: see kRequiredAbiMinor.
           Bind("ps_cache_write_original_site", &cache_write_original_site_,
                error) &&
           Bind("ps_write_data", &write_data_, error) &&
           Bind("ps_write_close", &write_close_, error) &&
           Bind("ps_write_abort", &write_abort_, error) &&
           Bind("ps_vary_uncacheable", &vary_uncacheable_, error) &&
           Bind("ps_vary_varies_accept", &vary_varies_accept_, error) &&
           Bind("ps_parse_cache_control", &parse_cache_control_, error) &&
           Bind("ps_age_adjusted_insert_time", &age_adjusted_insert_time_,
                error) &&
           Bind("ps_classify", &classify_, error) &&
           Bind("ps_classify_content_type", &classify_content_type_, error) &&
           Bind("ps_option_context_signature", &option_context_signature_,
                error) &&
           Bind("ps_notify_worker_ex", &notify_worker_ex_, error) &&
           // The purge-time calls (1.13), bound with the floor: every stored
           // file is checked against its site's purge time before it is
           // served, so a library without them is refused here, naming the
           // first one it lacks.  See kRequiredAbiMinor.
           Bind("ps_cache_remove_site", &cache_remove_site_, error) &&
           Bind("ps_cache_write_site_purge_epoch", &write_site_purge_epoch_,
                error) &&
           Bind("ps_cache_read_site_purge_epoch", &read_site_purge_epoch_,
                error) &&
           BindServeArm(error);
  }

  // The serve arm's surface, split out for readability only -- it is bound on
  // exactly the same terms as everything above it.  The two sited reads are
  // 1.12, below the floor, and published together with the sited writer, so
  // a library this module records into can also be served from.
  bool BindServeArm(GoogleString* error) {
    // The SITED reads, never the unsited ones: see kRequiredAbiMinor.
    return Bind("ps_cache_read_best_site", &cache_read_best_site_, error) &&
           Bind("ps_cache_read_alternate_site", &cache_read_alternate_site_,
                error) &&
           Bind("ps_read_content", &read_content_, error) &&
           Bind("ps_read_mask", &read_mask_, error) &&
           Bind("ps_read_flags", &read_flags_, error) &&
           Bind("ps_read_content_type", &read_content_type_, error) &&
           Bind("ps_read_origin_content_type", &read_origin_content_type_,
                error) &&
           Bind("ps_read_cache_inserted_at", &read_cache_inserted_at_, error) &&
           Bind("ps_read_origin_max_age", &read_origin_max_age_, error) &&
           Bind("ps_read_origin_s_maxage", &read_origin_s_maxage_, error) &&
           Bind("ps_read_origin_cc_flags", &read_origin_cc_flags_, error) &&
           Bind("ps_read_origin_last_modified", &read_origin_last_modified_,
                error) &&
           Bind("ps_read_origin_etag", &read_origin_etag_, error) &&
           Bind("ps_read_origin_html_hash", &read_origin_html_hash_, error) &&
           Bind("ps_read_is_worker_processed", &read_is_worker_processed_,
                error) &&
           Bind("ps_read_origin_content_length", &read_origin_content_length_,
                error) &&
           Bind("ps_read_free", &read_free_, error) &&
           Bind("ps_evaluate_freshness", &evaluate_freshness_, error) &&
           Bind("ps_build_cache_control", &build_cache_control_, error) &&
           Bind("ps_serve_stats_open", &serve_stats_open_, error) &&
           Bind("ps_serve_stats_record_serve_class",
                &serve_stats_record_serve_class_, error) &&
           Bind("ps_serve_stats_record_hit", &serve_stats_record_hit_, error) &&
           Bind("ps_serve_stats_close", &serve_stats_close_, error);
  }

  // Entry points that may legitimately be absent because the installed daemon
  // predates them.  Absence is recorded, never an error: the adapter decides
  // what each missing capability costs, and for the volume-size reader the
  // answer is "degrade", not "fail to start".
  void BindOptional() {
    GoogleString unused_error;
    cache_config_init_sized_ = reinterpret_cast<CacheConfigInitSizedFn>(
        NativeOps::Sym(handle_, "ps_cache_config_init_sized", &unused_error));
    shared_config_volume_size_ =
        reinterpret_cast<SharedConfigVolumeSizeFn>(NativeOps::Sym(
            handle_, "ps_read_shared_config_volume_size", &unused_error));
    shared_config_generation_ =
        reinterpret_cast<SharedConfigGenerationFn>(NativeOps::Sym(
            handle_, "ps_read_shared_config_generation", &unused_error));
    // The attach that never creates a volume (1.20).  Optional so that an older library
    // still loads, and the adapter can say what does not match.
    cache_attach_ = reinterpret_cast<CacheAttachFn>(
        NativeOps::Sym(handle_, "ps_cache_attach", &unused_error));
    // The host-aware serve recorder (1.11).  Optional for the same reason:
    // without it a serve is recorded exactly as before, without the host.
    serve_stats_record_hit_host_ =
        reinterpret_cast<ServeStatsRecordHitHostFn>(NativeOps::Sym(
            handle_, "ps_serve_stats_record_hit_host", &unused_error));
    // The split of the saving by serve (1.12): the encoded size of the
    // origin bytes, and the recorder that takes it.  Optional: without them a
    // serve is recorded as before, in the totals only.
    read_encoded_origin_length_ =
        reinterpret_cast<ReadEncodedOriginLengthFn>(NativeOps::Sym(
            handle_, "ps_read_encoded_origin_length", &unused_error));
    serve_stats_record_hit_split_ =
        reinterpret_cast<ServeStatsRecordHitSplitFn>(NativeOps::Sym(
            handle_, "ps_serve_stats_record_hit_split", &unused_error));
    // The per-failure explanation.  Optional on the same terms as the two
    // above and for a smaller stake: its absence costs one clause in an error
    // line, so refusing a library over it would trade a working degrade for a
    // server that will not start.
    last_error_message_ = reinterpret_cast<LastErrorMessageFn>(
        NativeOps::Sym(handle_, "ps_last_error_message", &unused_error));
    // The HTML cache policy (1.12), as a set: the report needs all three, so
    // a library with only some of them counts as one without the policy.
    const auto classify = reinterpret_cast<HtmlStoreClassifyFn>(
        NativeOps::Sym(handle_, "ps_html_store_classify", &unused_error));
    const auto format = reinterpret_cast<HtmlDecisionFormatFn>(
        NativeOps::Sym(handle_, "ps_html_decision_format", &unused_error));
    const auto reason_name = reinterpret_cast<HtmlStoreReasonNameFn>(
        NativeOps::Sym(handle_, "ps_html_store_reason_name", &unused_error));
    if (classify != nullptr && format != nullptr && reason_name != nullptr) {
      html_store_classify_ = classify;
      html_decision_format_ = format;
      html_store_reason_name_ = reason_name;
    }
    BindHtmlServeSet();
  }

  // The HTML serve set (1.13 + 1.14), ALL OR NOTHING.  Resolved into a local
  // first and published only when every entry point is there: one that
  // lacks any of them is treated as having none, so no caller can reach half
  // a set.  The library reports at least the set's minor, because the floor
  // is that minor (the loader refuses anything older before this runs).
  // The three purge-time calls are not part of it: they are bound with the
  // floor, in BindAll, and their absence refuses the library.  Absence of
  // the rest is never a load failure; the reason is kept for the caller's
  // one log line.
  void BindHtmlServeSet() {
    static_assert(kHtmlServeSetMinor <= kRequiredAbiMinor,
                  "the HTML serve set is bound without a version check, so "
                  "the floor must publish it");
    HtmlServeSetFns fns;
    GoogleString missing;
    const bool bound =
        Bind("ps_html_serve_classify", &fns.serve_classify, &missing) &&
        Bind("ps_html_serve_reason_name", &fns.serve_reason_name, &missing) &&
        Bind("ps_html_store_write_params", &fns.store_write_params, &missing) &&
        Bind("ps_html_stored_facts_from_reads", &fns.stored_facts_from_reads,
             &missing) &&
        Bind("ps_html_markdown_etag", &fns.markdown_etag, &missing) &&
        Bind("ps_if_none_match_matches_weak", &fns.if_none_match_matches_weak,
             &missing) &&
        Bind("ps_cache_write_headers_sidecar_site",
             &fns.write_headers_sidecar_site, &missing) &&
        Bind("ps_headers_sidecar_read", &fns.headers_sidecar_read, &missing) &&
        Bind("ps_header_block_count", &fns.header_block_count, &missing) &&
        Bind("ps_header_block_get", &fns.header_block_get, &missing) &&
        Bind("ps_header_block_pairing_hash", &fns.header_block_pairing_hash,
             &missing) &&
        Bind("ps_header_block_pairing", &fns.header_block_pairing, &missing) &&
        Bind("ps_header_block_free", &fns.header_block_free, &missing) &&
        Bind("ps_read_shared_config_html_mode",
             &fns.read_shared_config_html_mode, &missing) &&
        Bind("ps_read_shared_config_agent_entitled",
             &fns.read_shared_config_agent_entitled, &missing) &&
        Bind("ps_wants_agent_markdown", &fns.wants_agent_markdown, &missing);
    if (!bound) {
      // `missing` is the loader's sentence naming the first absent symbol.
      html_serve_unavailable_ =
          StrCat(missing, "; the HTML serve set is not used");
      return;
    }
    html_serve_ = fns;
    html_serve_unavailable_.clear();
    BindHtmlServe15Set();
  }

  // The 1.15 set, ALL OR NOTHING and only on top of a bound 1.14 set, under
  // the same rules: a library that reports an older minor does not promise
  // the 1.15 behaviour even when it exports the symbols.
  void BindHtmlServe15Set() {
    const int minor = version_minor_();
    if (minor < kHtmlServe15SetMinor) {
      html_serve15_unavailable_ =
          StrCat("the optimizer library reports C API ",
                 IntegerToString(version_major_()), ".", IntegerToString(minor),
                 "; serving cached HTML and the credentialed policy need ",
                 IntegerToString(kRequiredAbiMajor), ".",
                 IntegerToString(kHtmlServe15SetMinor), " or a later minor");
      return;
    }
    HtmlServe15SetFns fns;
    GoogleString missing;
    const bool bound =
        Bind("ps_header_block_policy_stamp", &fns.header_block_policy_stamp,
             &missing) &&
        Bind("ps_html_stored_facts_from_reads_ex",
             &fns.stored_facts_from_reads_ex, &missing) &&
        Bind("ps_html_request_guard", &fns.request_guard, &missing) &&
        Bind("ps_html_classify_cookies", &fns.classify_cookies, &missing) &&
        Bind("ps_html_ignore_cookie_guard", &fns.ignore_cookie_guard,
             &missing) &&
        Bind("ps_html_policy_stamp", &fns.policy_stamp, &missing) &&
        Bind("ps_html_unsafe_method_invalidates",
             &fns.unsafe_method_invalidates, &missing);
    if (!bound) {
      html_serve15_unavailable_ =
          StrCat(missing, "; the C API 1.15 set is not used");
      return;
    }
    html_serve15_ = fns;
    html_serve15_unavailable_.clear();
    BindHtmlServe16Set();
  }

  // The 1.16 set, ALL OR NOTHING and only on top of a bound 1.15 set, under
  // the same rules.
  void BindHtmlServe16Set() {
    const int minor = version_minor_();
    if (minor < kHtmlServe16SetMinor) {
      html_serve16_unavailable_ =
          StrCat("the optimizer library reports C API ",
                 IntegerToString(version_major_()), ".", IntegerToString(minor),
                 "; compressed Markdown copies need ",
                 IntegerToString(kRequiredAbiMajor), ".",
                 IntegerToString(kHtmlServe16SetMinor), " or a later minor");
      return;
    }
    HtmlServe16SetFns fns;
    GoogleString missing;
    const bool bound =
        Bind("ps_html_stored_facts_from_reads_coded",
             &fns.stored_facts_from_reads_coded, &missing) &&
        Bind("ps_html_markdown_etag_coded", &fns.markdown_etag_coded,
             &missing) &&
        Bind("ps_read_shared_config_markdown_codings",
             &fns.read_shared_config_markdown_codings, &missing) &&
        Bind("ps_markdown_select_encoding", &fns.select_encoding, &missing);
    if (!bound) {
      html_serve16_unavailable_ =
          StrCat(missing, "; the C API 1.16 set is not used");
      return;
    }
    html_serve16_ = fns;
    html_serve16_unavailable_.clear();
    BindHtmlServe17Set();
  }

  // The 1.17 set, ALL OR NOTHING and only on top of a bound 1.16 set, under
  // the same rules.
  void BindHtmlServe17Set() {
    const int minor = version_minor_();
    if (minor < kHtmlServe17SetMinor) {
      html_serve17_unavailable_ = StrCat(
          "the optimizer library reports C API ",
          IntegerToString(version_major_()), ".", IntegerToString(minor),
          "; the worker's statement that it derives Markdown copies needs ",
          IntegerToString(kRequiredAbiMajor), ".",
          IntegerToString(kHtmlServe17SetMinor), " or a later minor");
      return;
    }
    HtmlServe17SetFns fns;
    GoogleString missing;
    const bool bound = Bind("ps_read_shared_config_module_markdown",
                            &fns.read_shared_config_module_markdown, &missing);
    if (!bound) {
      html_serve17_unavailable_ =
          StrCat(missing, "; the C API 1.17 set is not used");
      return;
    }
    html_serve17_ = fns;
    html_serve17_unavailable_.clear();
    // The 1.18 set publishes no entry point: the minor alone binds it.
    html_serve18_ = minor >= kHtmlServe18SetMinor;
  }

 private:
  template <typename Fn>
  bool Bind(const char* symbol, Fn* out, GoogleString* error) {
    void* address = NativeOps::Sym(handle_, symbol, error);
    if (address == nullptr) {
      return false;
    }
    // A data pointer to function pointer conversion is what the platform's
    // symbol lookup contracts; there is no narrower spelling available.
    *out = reinterpret_cast<Fn>(address);
    return true;
  }

  void* handle_ = nullptr;
  VersionFn version_major_ = nullptr;
  VersionFn version_minor_ = nullptr;
  CacheConfigInitFn cache_config_init_ = nullptr;
  CacheConfigInitSizedFn cache_config_init_sized_ = nullptr;
  SharedConfigVolumeSizeFn shared_config_volume_size_ = nullptr;
  SharedConfigGenerationFn shared_config_generation_ = nullptr;
  CacheAttachFn cache_attach_ = nullptr;
  CacheCloseFn cache_close_ = nullptr;
  StrErrorFn str_error_ = nullptr;
  LastErrorMessageFn last_error_message_ = nullptr;
  HtmlStoreClassifyFn html_store_classify_ = nullptr;
  HtmlDecisionFormatFn html_decision_format_ = nullptr;
  HtmlStoreReasonNameFn html_store_reason_name_ = nullptr;
  HtmlServeSetFns html_serve_;
  GoogleString html_serve_unavailable_ = "the HTML serve set was not bound";
  HtmlServe15SetFns html_serve15_;
  GoogleString html_serve15_unavailable_ =
      "the HTML serve set was not bound, so neither is the C API 1.15 set";
  HtmlServe16SetFns html_serve16_;
  GoogleString html_serve16_unavailable_ =
      "the C API 1.15 set was not bound, so neither is the C API 1.16 set";
  HtmlServe17SetFns html_serve17_;
  GoogleString html_serve17_unavailable_ =
      "the C API 1.16 set was not bound, so neither is the C API 1.17 set";
  bool html_serve18_ = false;
  WriteParamsInitSizedFn write_params_init_sized_ = nullptr;
  NotifyParamsInitSizedFn notify_params_init_sized_ = nullptr;
  CacheWriteOriginalSiteFn cache_write_original_site_ = nullptr;
  WriteDataFn write_data_ = nullptr;
  WriteCloseFn write_close_ = nullptr;
  WriteAbortFn write_abort_ = nullptr;
  VaryUncacheableFn vary_uncacheable_ = nullptr;
  VaryVariesAcceptFn vary_varies_accept_ = nullptr;
  ParseCacheControlFn parse_cache_control_ = nullptr;
  AgeAdjustedInsertTimeFn age_adjusted_insert_time_ = nullptr;
  ClassifyFn classify_ = nullptr;
  ClassifyContentTypeFn classify_content_type_ = nullptr;
  OptionContextSignatureFn option_context_signature_ = nullptr;
  NotifyWorkerExFn notify_worker_ex_ = nullptr;
  CacheRemoveSiteFn cache_remove_site_ = nullptr;
  CacheWriteSitePurgeEpochFn write_site_purge_epoch_ = nullptr;
  CacheReadSitePurgeEpochFn read_site_purge_epoch_ = nullptr;
  CacheReadBestSiteFn cache_read_best_site_ = nullptr;
  CacheReadAlternateSiteFn cache_read_alternate_site_ = nullptr;
  ReadContentFn read_content_ = nullptr;
  ReadUint32Fn read_mask_ = nullptr;
  ReadUint8Fn read_flags_ = nullptr;
  ReadIntFn read_content_type_ = nullptr;
  ReadStringFn read_origin_content_type_ = nullptr;
  ReadUint32Fn read_cache_inserted_at_ = nullptr;
  ReadUint32Fn read_origin_max_age_ = nullptr;
  ReadUint32Fn read_origin_s_maxage_ = nullptr;
  ReadUint16Fn read_origin_cc_flags_ = nullptr;
  ReadUint32Fn read_origin_last_modified_ = nullptr;
  ReadStringFn read_origin_etag_ = nullptr;
  ReadBytesFn read_origin_html_hash_ = nullptr;
  ReadIntFn read_is_worker_processed_ = nullptr;
  ReadUint32Fn read_origin_content_length_ = nullptr;
  ReadFreeFn read_free_ = nullptr;
  EvaluateFreshnessFn evaluate_freshness_ = nullptr;
  BuildCacheControlFn build_cache_control_ = nullptr;
  ServeStatsOpenFn serve_stats_open_ = nullptr;
  ServeStatsRecordServeClassFn serve_stats_record_serve_class_ = nullptr;
  ServeStatsRecordHitFn serve_stats_record_hit_ = nullptr;
  ServeStatsRecordHitHostFn serve_stats_record_hit_host_ = nullptr;
  ServeStatsRecordHitSplitFn serve_stats_record_hit_split_ = nullptr;
  ReadEncodedOriginLengthFn read_encoded_origin_length_ = nullptr;
  ServeStatsCloseFn serve_stats_close_ = nullptr;
};

// Runs one parameter struct's size handshake.
//
// WHAT IS BEING CHECKED, and why it is not the same check as the cache
// config's.  These initializers ARE size-aware: they are told this build's
// sizeof and promise to write exactly that many bytes and stamp it back.  So
// there are two independent, cheap properties worth proving once, at load,
// rather than discovering on a request:
//
//   1. The stamped size comes back as the number we passed.  A peer that
//      stamped its own sizeof instead would have every subsequent call read a
//      different number of bytes than this build wrote.
//   2. Nothing past that size is touched.  This is the promise that makes the
//      whole append-only convention safe, and a canary is the only way to see
//      it.
//
// A failure of either means the peer's idea of the struct is not this
// build's, and the correct response is to refuse the library rather than to
// hand it a struct it will misread -- the values in question end up in the
// stored entry's origin state and on the notify wire.
template <typename Params, typename InitFn>
bool ParamsHandshakeOk(const InitFn& init, const char* what,
                       StringPiece library_path, GoogleString* error) {
  // Over-allocated so the canary has somewhere to live past the struct, and
  // so a peer that writes past the stated size lands in storage this function
  // owns instead of on whatever follows it.
  constexpr size_t kProbeBytes = sizeof(Params) * 4;
  alignas(std::max_align_t) unsigned char storage[kProbeBytes];
  memset(storage, kCacheConfigProbeCanary, sizeof(storage));
  Params* probe = reinterpret_cast<Params*>(storage);
  init(probe);

  if (probe->struct_size != sizeof(Params)) {
    StrAppend(error, "the optimizer library at ", library_path,
              " does not honour the size it is given for ", what,
              " (it reports ",
              Integer64ToString(static_cast<int64>(probe->struct_size)),
              " for a struct of ",
              Integer64ToString(static_cast<int64>(sizeof(Params))),
              " bytes); refusing to use it");
    return false;
  }
  for (size_t i = sizeof(Params); i < sizeof(storage); ++i) {
    if (storage[i] != kCacheConfigProbeCanary) {
      StrAppend(error, "the optimizer library at ", library_path,
                " wrote past the size it was given while initialising ", what,
                "; refusing to use it");
      return false;
    }
  }
  return true;
}

}  // namespace

DaemonAbi* LoadDaemonAbi(StringPiece library_path, GoogleString* error) {
#if defined(_WIN32) && !defined(_WIN64)
  // The peer publishes a 64-bit layout only: in a 32-bit process every
  // size_t and pointer in those structs is 4 bytes, and the layout guard is
  // compiled out there, so binding would mis-marshal silently.  Refuse
  // instead, with the same sentence this platform has always had.
  StrAppend(error,
            "run-time binding of the optimizer library is not "
            "implemented on this platform (a 32-bit process: the peer's "
            "layout is 64-bit only; requested: ",
            library_path, ")");
  return nullptr;
#else
  const GoogleString path(library_path.data(), library_path.size());
  void* handle = NativeOps::Load(path, error);
  if (handle == nullptr) {
    return nullptr;
  }

  std::unique_ptr<LibraryDaemonAbi> abi =
      std::make_unique<LibraryDaemonAbi>(handle);
  // Every refusal below frees the handle: a REJECTED library was never
  // accepted into use, so it must not stay mapped (and, on Windows, locked)
  // for the process's life.  The two operations are deliberately distinct:
  // a successfully returned binding is never freed anywhere (Close), a
  // rejected one is freed here (CloseUnused).  POSIX has always freed on
  // this path, through the destructor; this is the same effect, named.
  const auto reject = [&abi, handle]() -> DaemonAbi* {
    // Forget first: the object must never name a freed module, even
    // transiently.
    abi->ForgetHandle();
    NativeOps::CloseUnused(handle);
    return nullptr;
  };

  // The version gate runs FIRST, before the rest of the surface is bound: a
  // daemon below the floor is missing entry points by definition, and a
  // missing-symbol message about one of them describes the symptom rather
  // than the cause.  See BindVersion.
  if (!abi->BindVersion(error)) {
    return reject();
  }
  const int major = abi->VersionMajor();
  const int minor = abi->VersionMinor();
  if (major != kRequiredAbiMajor || minor < kRequiredAbiMinor) {
    StrAppend(error, "the optimizer library at ", path, " reports API ",
              IntegerToString(major), ".", IntegerToString(minor),
              ", which this build cannot use (needs ",
              IntegerToString(kRequiredAbiMajor), ".",
              IntegerToString(kRequiredAbiMinor), " or a later minor)");
    return reject();
  }

  if (!abi->BindAll(error)) {
    return reject();
  }
  abi->BindOptional();

  // The layout handshake.  Run against an OVER-ALLOCATED, canary-filled
  // buffer, because the size-unaware initializer writes its own struct's
  // worth before anything here can look at the result -- see the note in
  // daemon_abi.h.  Checking on a bare PsCacheConfig would be checking for an
  // overrun that had already happened, in the server's parent process.
  alignas(std::max_align_t) unsigned char probe_storage[kCacheConfigProbeBytes];
  memset(probe_storage, kCacheConfigProbeCanary, sizeof(probe_storage));
  PsCacheConfig* probe = reinterpret_cast<PsCacheConfig*>(probe_storage);
  abi->CacheConfigInit(probe);

  if (abi->HasSizedCacheConfigInit()) {
    // On this path `struct_size` cannot tell us anything: the sized spelling
    // records the number IT WAS GIVEN, and we gave it sizeof(PsCacheConfig),
    // so comparing the two only asks whether the peer can echo. What IS worth
    // checking is the promise that made this path preferable in the first
    // place -- that it writes nothing past the size it was told.
    for (size_t i = sizeof(PsCacheConfig); i < sizeof(probe_storage); ++i) {
      if (probe_storage[i] != kCacheConfigProbeCanary) {
        StrAppend(error, "the optimizer library at ", path,
                  " wrote past the size it was given while initialising a "
                  "cache configuration; refusing to use it");
        return reject();
      }
    }
  } else if (probe->struct_size != sizeof(PsCacheConfig)) {
    // Size-unaware path: the peer stamped ITS OWN sizeof, so a mismatch is a
    // real layout disagreement rather than an echo.
    StrAppend(error, "the optimizer library at ", path,
              " uses a cache-configuration layout this build does not know "
              "(peer reports ",
              Integer64ToString(static_cast<int64>(probe->struct_size)),
              " bytes, this build expects ",
              Integer64ToString(static_cast<int64>(sizeof(PsCacheConfig))),
              " bytes)");
    return reject();
  }

  // The record arm's parameter structs get the same treatment, once, here --
  // not on the request that first needs them.
  LibraryDaemonAbi* bound = abi.get();
  if (!ParamsHandshakeOk<PsWriteParams>(
          [bound](PsWriteParams* p) { bound->WriteParamsInit(p); },
          "cache-write parameters", path, error) ||
      !ParamsHandshakeOk<PsNotifyParams>(
          [bound](PsNotifyParams* p) { bound->NotifyParamsInit(p); },
          "notification parameters", path, error)) {
    return reject();
  }

  return abi.release();
#endif
}

uint32_t ApplySecChDprHint(uint32_t mask, StringPiece sec_ch_dpr) {
  // The peer's DprHintIsHighDensity: optional blanks, then
  // <digits> [ '.' <digits> ], at least one digit; anything else is no hint.
  while (!sec_ch_dpr.empty() &&
         (sec_ch_dpr[0] == ' ' || sec_ch_dpr[0] == '\t')) {
    sec_ch_dpr.remove_prefix(1);
  }
  while (!sec_ch_dpr.empty() && (sec_ch_dpr[sec_ch_dpr.size() - 1] == ' ' ||
                                 sec_ch_dpr[sec_ch_dpr.size() - 1] == '\t')) {
    sec_ch_dpr.remove_suffix(1);
  }
  size_t i = 0;
  uint32_t int_part = 0;
  bool has_int = false;
  while (i < sec_ch_dpr.size() && sec_ch_dpr[i] >= '0' &&
         sec_ch_dpr[i] <= '9') {
    if (int_part < 1000) {
      int_part = int_part * 10 + (sec_ch_dpr[i] - '0');
    }
    has_int = true;
    ++i;
  }
  uint32_t first_frac = 0;
  bool has_frac = false;
  if (i < sec_ch_dpr.size() && sec_ch_dpr[i] == '.') {
    ++i;
    while (i < sec_ch_dpr.size() && sec_ch_dpr[i] >= '0' &&
           sec_ch_dpr[i] <= '9') {
      if (!has_frac) {
        first_frac = sec_ch_dpr[i] - '0';
      }
      has_frac = true;
      ++i;
    }
  }
  if (i != sec_ch_dpr.size() || (!has_int && !has_frac)) {
    return mask;
  }
  const bool high = int_part >= 2 || (int_part == 1 && first_frac >= 5);
  const uint32_t field = kPsMaskPixelDensityBits << kPsMaskPixelDensityShift;
  return (mask & ~field) | (high ? field : 0);
}

}  // namespace net_instaweb

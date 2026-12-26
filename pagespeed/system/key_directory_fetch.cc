// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/key_directory_fetch.h"

#include <curl/curl.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>

#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/curl_url_async_fetcher.h"

namespace net_instaweb {

namespace {

bool IsReadableFile(const char* path) {
  if (path == nullptr || *path == '\0') return false;
  FILE* f = fopen(path, "r");
  if (f == nullptr) return false;
  fclose(f);
  return true;
}

bool IsDirectory(const char* path) {
  if (path == nullptr || *path == '\0') return false;
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// libcurl's built-in store. A TLS backend that uses the system's own store
// reports neither a file nor a directory.
bool DefaultCaStoreFound() {
  const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
  if (info == nullptr || info->age < CURLVERSION_SEVENTH) return true;
  if (info->cainfo == nullptr && info->capath == nullptr) return true;
  return IsReadableFile(info->cainfo) || IsDirectory(info->capath);
}

bool HasEnvironmentProxy() {
  static const char* const kVariables[] = {"https_proxy", "HTTPS_PROXY",
                                           "all_proxy", "ALL_PROXY"};
  for (const char* name : kVariables) {
    const char* value = getenv(name);
    if (value != nullptr && *value != '\0') return true;
  }
  return false;
}

}  // namespace

const char kKeyDirectoryFetchDisabled[] =
    "web_bot_auth_key_directory_fetch_disabled";

void InitKeyDirectoryFetchStats(Statistics* statistics) {
  statistics->AddUpDownCounter(kKeyDirectoryFetchDisabled);
}

void RecordKeyDirectoryFetchCheck(const KeyDirectoryFetchCheck& check,
                                  Statistics* statistics) {
  if (check.allowed() || statistics == nullptr) {
    return;
  }
  UpDownCounter* disabled =
      statistics->GetUpDownCounter(kKeyDirectoryFetchDisabled);
  if (disabled != nullptr) {
    disabled->Set(1);
  }
}

CurlKeyDirectoryTransport::CurlKeyDirectoryTransport(
    ThreadSystem* thread_system, Timer* timer, MessageHandler* handler,
    const GoogleString& ssl_cert_file, const GoogleString& ssl_cert_dir)
    : fetcher_(new CurlUrlAsyncFetcher(
          "" /* proxy */, thread_system, nullptr /* statistics */, timer,
          0 /* timeout_ms: set per fetch */, handler)) {
  // The CA store: SslCertFile / SslCertDirectory when set, as for the
  // server's other fetches, else libcurl's default store. Either way the
  // certificate and host name are always verified.
  fetcher_->SetSslCertificatesFile(ssl_cert_file);
  fetcher_->SetSslCertificatesDir(ssl_cert_dir);
}

CurlKeyDirectoryTransport::~CurlKeyDirectoryTransport() { ShutDown(); }

void CurlKeyDirectoryTransport::ShutDown() { fetcher_->ShutDown(); }

void CurlKeyDirectoryTransport::FetchPinned(
    const GoogleString& url, const GoogleString& address,
    int64_t connect_timeout_ms, int64_t timeout_ms, size_t max_response_bytes,
    MessageHandler* handler, AsyncFetch* fetch) {
  fetcher_->FetchPinned(url, address, timeout_ms, max_response_bytes, handler,
                        fetch, connect_timeout_ms);
}

GoogleString RelaxingFetchHttpsToken(StringPiece fetch_https) {
  StringPieceVector tokens;
  SplitStringPieceToVector(fetch_https, ",", &tokens, true);
  for (StringPiece token : tokens) {
    TrimWhitespace(&token);
    if (StringCaseStartsWith(token, "allow_")) {
      return GoogleString(token.data(), token.size());
    }
  }
  return GoogleString();
}

std::vector<GoogleString> KeyDirectoryFetchCheck::StartupLines() const {
  std::vector<GoogleString> lines;
  if (!refusing_token.empty()) {
    lines.push_back(StrCat(
        "Web Bot Auth: key-directory fetches are disabled for this server "
        "because FetchHttps has \"",
        refusing_token,
        "\"; key-directory fetches require full certificate and host-name "
        "verification. A local key file still works."));
    return lines;
  }
  if (proxy_set) {
    lines.push_back(
        "Web Bot Auth: key-directory fetches go direct, not through the "
        "configured or environment proxy. Where direct connections are "
        "blocked they fail; use a local key file there.");
  }
  if (!ca_store_found) {
    lines.push_back(
        "Web Bot Auth: no usable CA certificate store was found for "
        "key-directory fetches, so they will fail; set SslCertFile or "
        "SslCertDirectory.");
  }
  return lines;
}

KeyDirectoryFetchCheck CheckKeyDirectoryFetch(StringPiece fetch_https,
                                              StringPiece fetcher_proxy,
                                              StringPiece ssl_cert_file,
                                              StringPiece ssl_cert_dir) {
  KeyDirectoryFetchCheck check;
  check.refusing_token = RelaxingFetchHttpsToken(fetch_https);
  check.proxy_set = !fetcher_proxy.empty() || HasEnvironmentProxy();
  GoogleString file(ssl_cert_file.data(), ssl_cert_file.size());
  GoogleString dir(ssl_cert_dir.data(), ssl_cert_dir.size());
  if (!file.empty() || !dir.empty()) {
    check.ca_store_found =
        IsReadableFile(file.c_str()) || IsDirectory(dir.c_str());
  } else {
    check.ca_store_found = DefaultCaStoreFound();
  }
  return check;
}

}  // namespace net_instaweb

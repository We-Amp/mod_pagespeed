/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 We-Amp B.V.
 */

#include "pagespeed/system/system_ca_file.h"

#include <sys/stat.h>

#include <cstdio>

namespace net_instaweb {

bool IsReadableFile(const GoogleString& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) {
    return false;
  }
  FILE* f = fopen(path.c_str(), "r");
  if (f == nullptr) return false;
  fclose(f);
  return true;
}

const StringVector& SystemCaFiles() {
  static const StringVector* const kFiles = new StringVector{
      "/etc/ssl/certs/ca-certificates.crt",  // Debian, Ubuntu, Alpine
      "/etc/pki/tls/cert.pem",               // Enterprise Linux, Fedora
      "/etc/pki/tls/certs/ca-bundle.crt",
      "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
      "/etc/ssl/ca-bundle.pem",  // SUSE
      "/etc/ssl/cert.pem",
  };
  return *kFiles;
}

GoogleString FirstReadableFile(const StringVector& paths) {
  for (const GoogleString& path : paths) {
    if (IsReadableFile(path)) return path;
  }
  return GoogleString();
}

}  // namespace net_instaweb

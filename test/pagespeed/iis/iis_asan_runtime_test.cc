// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Prints which AddressSanitizer runtime this process loaded. Several DLLs of
// that name can be on a machine (LLVM's, the MSVC tools', a copy in the system
// directory); the Windows ASan job of the full tier reads the line from this
// test's log.

#include <windows.h>

#include <cstdio>

#include "test/pagespeed/kernel/base/gtest.h"

namespace {

TEST(IisAsanRuntimeTest, SaysWhichRuntimeIsLoaded) {
  HMODULE runtime = GetModuleHandleA("clang_rt.asan_dynamic-x86_64.dll");
#ifdef ADDRESS_SANITIZER
  ASSERT_NE(nullptr, runtime);
  char path[MAX_PATH] = "";
  ASSERT_NE(0u, GetModuleFileNameA(runtime, path, sizeof(path)));
  printf("asan runtime: %s\n", path);
#else
  EXPECT_EQ(nullptr, runtime);
#endif
}

}  // namespace

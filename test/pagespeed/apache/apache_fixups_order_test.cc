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

// Where the module's in-place mapping hooks land among the fixups hooks of
// mod_proxy and mod_rewrite, sorted by APR's own hook sort as httpd sorts
// them.  httpd up to 2.4.62 orders mod_proxy's fixup before mod_rewrite's;
// 2.4.63 and later order it after.  A registration that named both in the
// old order closed a cycle on the newer httpd, and APR's sort never returns
// on a cycle: the configuration test (httpd -t) and every start hung.
//
// Each case runs in a child process, because the hook lists are process
// global and a sort that does not end must be stopped by the child's own
// alarm.

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstring>

// clang-format off: the httpd headers below require apache_httpd_includes.h
// (httpd.h) first; alphabetical include sorting breaks them.
#include "pagespeed/apache/apache_httpd_includes.h"
#include "pagespeed/apache/instaweb_context.h"
#include "pagespeed/apache/instaweb_handler.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "apr_hooks.h"     // NOLINT
#include "apr_pools.h"     // NOLINT
#include "apr_strings.h"   // NOLINT - for apr_pstrdup
#include "apr_tables.h"    // NOLINT
#include "http_config.h"   // NOLINT - for module
#include "http_request.h"  // NOLINT - for ap_hook_fixups
// clang-format on

// instaweb_handler.o (an archive member of apache_core) refers to
// pagespeed_module through the aplog_module_index APLOG_USE_MODULE plants in
// every TU.  The real definition is in mod_instaweb.cc, which apache_core
// leaves out; an inert, never registered struct resolves the link, as in
// log_message_handler_test.cc.
extern "C" {
module pagespeed_module = {};
}  // extern "C"

namespace net_instaweb {

namespace {

// How the fixups of mod_proxy and mod_rewrite are ordered.
enum class HttpdFixups {
  kProxyFirst,    // httpd up to 2.4.62
  kRewriteFirst,  // httpd 2.4.63 and later
};

// When the module's hooks are registered relative to the others: LoadModule
// order differs between distributions (cPanel/EA4 loads mod_pagespeed after
// mod_proxy and mod_rewrite).
enum class LoadOrder { kPagespeedFirst, kPagespeedLast };

const char kProxyTarget[] = "proxy:http://backend.example.com/styles/site.css";
const char kProxyCanonical[] =
    "proxy:http://backend.example.com/styles/site.css?r=1";
const char kRewriteTarget[] =
    "proxy:http://other.example.com/styles/variant.css";

// What the fake mod_rewrite fixup does to the request.
bool rewrite_retargets = false;

// mod_proxy's fixup puts a ProxyPass target into its final form; here, it
// appends the query.
int FakeProxyFixup(request_rec* r) {
  if (r->filename != nullptr && strcmp(r->filename, kProxyTarget) == 0) {
    r->filename = apr_pstrdup(r->pool, kProxyCanonical);
  }
  return DECLINED;
}

// mod_rewrite's per-directory rules: a [P] rule sends the request elsewhere.
int FakeRewriteFixup(request_rec* r) {
  if (rewrite_retargets) {
    r->filename = apr_pstrdup(r->pool, kRewriteTarget);
    r->handler = "rewrite-target";
  }
  return DECLINED;
}

int FakeRewriteMimetype(request_rec* r) { return DECLINED; }
int FakeOtherFixup(request_rec* r) { return DECLINED; }

void RegisterHttpdFixups(HttpdFixups fixups) {
  static const char* const kRewrite[] = {"mod_rewrite.c", nullptr};
  static const char* const kProxy[] = {"mod_proxy.c", nullptr};
  static const char* const kEnv[] = {"mod_env.c", nullptr};
  const bool proxy_first = fixups == HttpdFixups::kProxyFirst;

  apr_hook_debug_current = "mod_proxy.c";
  ap_hook_fixups(FakeProxyFixup, proxy_first ? nullptr : kRewrite,
                 proxy_first ? kRewrite : nullptr, APR_HOOK_FIRST);
  apr_hook_debug_current = "mod_rewrite.c";
  ap_hook_fixups(FakeRewriteFixup, proxy_first ? kProxy : nullptr,
                 proxy_first ? nullptr : kProxy, APR_HOOK_FIRST);
  ap_hook_fixups(FakeRewriteMimetype, nullptr, nullptr, APR_HOOK_LAST);
  // Others as cPanel/EA4 loads them: mod_security2, mod_dir.
  apr_hook_debug_current = "mod_security2.c";
  ap_hook_fixups(FakeOtherFixup, kEnv, nullptr, APR_HOOK_REALLY_FIRST);
  apr_hook_debug_current = "mod_dir.c";
  ap_hook_fixups(FakeOtherFixup, nullptr, nullptr, APR_HOOK_LAST);
}

// Registers the hooks in the given order and sorts them; a sort that does
// not end within the alarm kills the child with SIGALRM.
void RegisterAndSort(HttpdFixups fixups, LoadOrder load,
                     void (*register_pagespeed)()) {
  apr_initialize();
  apr_pool_t* pool = nullptr;
  apr_pool_create(&pool, nullptr);
  apr_hook_global_pool = pool;
  if (load == LoadOrder::kPagespeedFirst) {
    apr_hook_debug_current = "mod_instaweb.cc";
    register_pagespeed();
  }
  RegisterHttpdFixups(fixups);
  if (load == LoadOrder::kPagespeedLast) {
    apr_hook_debug_current = "mod_instaweb.cc";
    register_pagespeed();
  }
  signal(SIGALRM, SIG_DFL);
  alarm(10);
  apr_hook_sort_all();
  alarm(0);
}

int IndexOf(const apr_array_header_t* fixups, ap_HOOK_fixups_t* fn) {
  const ap_LINK_fixups_t* links =
      reinterpret_cast<const ap_LINK_fixups_t*>(fixups->elts);
  for (int i = 0; i < fixups->nelts; ++i) {
    if (links[i].pFunc == fn) return i;
  }
  return -1;
}

void RegisterModuleHooks() { InstawebHandler::RegisterInPlaceTargetHooks(); }

// The registration the module used to make: one hook after mod_proxy and
// before mod_rewrite.
void RegisterOneHookNamingBoth() {
  static const char* const kAfterProxy[] = {"mod_proxy.c", nullptr};
  static const char* const kBeforeRewrite[] = {"mod_rewrite.c", nullptr};
  ap_hook_fixups(InstawebHandler::save_in_place_target_hook, kAfterProxy,
                 kBeforeRewrite, APR_HOOK_FIRST);
}

// Exit codes of the child; 0 is success.
enum Failure {
  kNoFixups = 10,
  kHookMissing,
  kSavedAfterRewrite,
  kProxiedSavedBeforeProxy,
  kWrongProxiedOrder,
  kWrongSavedMapping,
  kWrongSavedHandler,
};

// The child: sorts the hooks, checks where the module's hooks landed, then
// runs the fixups over a ProxyPass request and checks the mapping saved.
int CheckModuleHooks(HttpdFixups fixups, LoadOrder load, bool retarget) {
  RegisterAndSort(fixups, load, &RegisterModuleHooks);
  const apr_array_header_t* sorted = ap_hook_get_fixups();
  if (sorted == nullptr) return kNoFixups;
  const int saved =
      IndexOf(sorted, &InstawebHandler::save_in_place_target_hook);
  const int proxied =
      IndexOf(sorted, &InstawebHandler::save_in_place_proxied_target_hook);
  const int proxy = IndexOf(sorted, &FakeProxyFixup);
  const int rewrite = IndexOf(sorted, &FakeRewriteFixup);
  if (saved < 0 || proxied < 0 || proxy < 0 || rewrite < 0) {
    return kHookMissing;
  }
  if (saved > rewrite) return kSavedAfterRewrite;
  if (proxied < proxy) return kProxiedSavedBeforeProxy;
  const bool proxy_first = fixups == HttpdFixups::kProxyFirst;
  if (InstawebHandler::ProxiedTargetHookPrecedesRewrite(sorted) !=
      proxy_first) {
    return kWrongProxiedOrder;
  }

  // What post_config does once httpd has sorted the hooks.
  InstawebHandler::NoteInPlaceTargetHookOrder();
  apr_pool_t* pool = nullptr;
  apr_pool_create(&pool, nullptr);
  request_rec r;
  memset(&r, 0, sizeof(r));
  r.pool = pool;
  r.notes = apr_table_make(pool, 4);
  r.filename = apr_pstrdup(pool, kProxyTarget);
  r.handler = "proxy-server";
  rewrite_retargets = retarget;
  ap_run_fixups(&r);

  // Never anything mod_rewrite chose; after mod_proxy's final form where
  // httpd runs mod_proxy's fixup first, else as mapped before both.
  const char* want = proxy_first ? kProxyCanonical : kProxyTarget;
  const char* got = apr_table_get(r.notes, kPagespeedInPlaceFilename);
  if (got == nullptr || strcmp(got, want) != 0) return kWrongSavedMapping;
  const char* handler = apr_table_get(r.notes, kPagespeedInPlaceHandler);
  if (handler == nullptr || strcmp(handler, "proxy-server") != 0) {
    return kWrongSavedHandler;
  }
  return 0;
}

// Runs `child` in a child process and returns its wait status.
template <typename Child>
int RunInChild(Child child) {
  const pid_t pid = fork();
  if (pid == 0) {
    _exit(child());
  }
  if (pid < 0) {
    ADD_FAILURE() << "fork failed";
    return -1;  // Neither a normal exit nor a signal.
  }
  int status = 0;
  // Wait for exactly the child started above.
  EXPECT_EQ(pid, waitpid(pid, &status, 0));
  return status;
}

void ExpectModuleHooksPlaced(HttpdFixups fixups, LoadOrder load,
                             bool retarget) {
  const int status =
      RunInChild([=]() { return CheckModuleHooks(fixups, load, retarget); });
  ASSERT_FALSE(WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM)
      << "the hook sort did not end";
  ASSERT_TRUE(WIFEXITED(status)) << "status " << status;
  EXPECT_EQ(0, WEXITSTATUS(status));
}

TEST(ApacheFixupsOrderTest, SortsWhereModProxyRunsFirst) {
  for (LoadOrder load :
       {LoadOrder::kPagespeedFirst, LoadOrder::kPagespeedLast}) {
    for (bool retarget : {false, true}) {
      SCOPED_TRACE(testing::Message() << "load " << static_cast<int>(load)
                                      << " retarget " << retarget);
      ExpectModuleHooksPlaced(HttpdFixups::kProxyFirst, load, retarget);
    }
  }
}

TEST(ApacheFixupsOrderTest, SortsWhereModRewriteRunsFirst) {
  for (LoadOrder load :
       {LoadOrder::kPagespeedFirst, LoadOrder::kPagespeedLast}) {
    for (bool retarget : {false, true}) {
      SCOPED_TRACE(testing::Message() << "load " << static_cast<int>(load)
                                      << " retarget " << retarget);
      ExpectModuleHooksPlaced(HttpdFixups::kRewriteFirst, load, retarget);
    }
  }
}

// The harness sees a sort that does not end: one hook naming both modules
// in the old order hangs where mod_rewrite's fixup runs first, and sorts
// where mod_proxy's does.
TEST(ApacheFixupsOrderTest, OneHookNamingBothHangsWhereModRewriteRunsFirst) {
  int status = RunInChild([]() {
    RegisterAndSort(HttpdFixups::kProxyFirst, LoadOrder::kPagespeedLast,
                    &RegisterOneHookNamingBoth);
    return 0;
  });
  ASSERT_TRUE(WIFEXITED(status)) << "status " << status;
  EXPECT_EQ(0, WEXITSTATUS(status));

  status = RunInChild([]() {
    RegisterAndSort(HttpdFixups::kRewriteFirst, LoadOrder::kPagespeedLast,
                    &RegisterOneHookNamingBoth);
    return 0;
  });
  // APR's sort spins on a cycle until the child's alarm ends it.
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM)
      << "status " << status;
}

}  // namespace

}  // namespace net_instaweb

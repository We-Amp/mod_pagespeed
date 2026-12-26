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

// Unit tests for common cache configuration code.

#include "pagespeed/system/system_caches.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/integrity_pins.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/util/public/cache_property_store.h"
#include "net/instaweb/util/public/mock_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "net/instaweb/util/public/property_store.h"
#include "pagespeed/kernel/base/abstract_shared_mem.h"
#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/named_lock_manager.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/null_shared_mem.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stl_util.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/async_cache.h"
#include "pagespeed/kernel/cache/cache_batcher.h"
#include "pagespeed/kernel/cache/cache_key_prepender.h"
#include "pagespeed/kernel/cache/cache_stats.h"
#include "pagespeed/kernel/cache/compressed_cache.h"
#include "pagespeed/kernel/cache/cyclone_cache.h"
#include "pagespeed/kernel/cache/fallback_cache.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/cache/threadsafe_cache.h"
#include "pagespeed/kernel/cache/write_through_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/query_params.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_lock_manager.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_random.h"
#include "pagespeed/kernel/util/threadsafe_lock_manager.h"
#include "pagespeed/system/admin_site.h"
#include "pagespeed/system/cache_flush_file.h"
#include "pagespeed/system/daemon_html_purge_observer.h"
#include "pagespeed/system/external_server_spec.h"
#include "pagespeed/system/memcached_cache.h"
#include "pagespeed/system/system_cache_path.h"
#include "pagespeed/system/site_cache_fragment.h"
#include "pagespeed/system/system_rewrite_options.h"
#include "pagespeed/system/system_server_context.h"
#include "test/net/instaweb/rewriter/custom_rewrite_test_base.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/named_lock_tester.h"
#include "test/pagespeed/kernel/cache/cache_spammer.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"
#include "test/pagespeed/kernel/thread/blocking_callback.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

namespace {

// Helper to create a unique temp directory for cache tests.
GoogleString MakeTempCacheDir(const char* suffix) {
  GoogleString tmpl = StrCat("/tmp/ps_cache_test_", suffix, "_XXXXXX");
  char* dir = mkdtemp(tmpl.data());
  CHECK(dir != nullptr) << "Failed to create temp dir: " << tmpl;
  return GoogleString(dir) + "/";
}

// Shards of this target run as separate processes that all talk to the job's
// one memcached and one redis server, so every key this binary sends to those
// servers carries this prefix: the same bare key in two shards is exactly the
// cross-process race of issue #204. Tests inside one process run sequentially
// and read their own writes back, so the process id is enough.
GoogleString SharedServerKeyPrefix() {
  return StrCat("p", IntegerToString(getpid()), "_");
}

// Cache paths are created per-process to avoid test interference.
// These are initialized once and cleaned up via atexit.
struct TestCachePaths {
  GoogleString path;
  GoogleString alt_path;
  GoogleString alt_path2;

  TestCachePaths()
      : path(MakeTempCacheDir("main")),
        alt_path(MakeTempCacheDir("alt")),
        alt_path2(MakeTempCacheDir("alt2")) {}

  ~TestCachePaths() {
    std::filesystem::remove_all(path);
    std::filesystem::remove_all(alt_path);
    std::filesystem::remove_all(alt_path2);
  }
};

TestCachePaths& GetTestPaths() {
  static TestCachePaths paths;
  return paths;
}

#define kCachePath GetTestPaths().path.c_str()
#define kAltCachePath GetTestPaths().alt_path.c_str()
#define kAltCachePath2 GetTestPaths().alt_path2.c_str()
const char kUrl1[] = "http://example.com/a.css";
const char kUrl2[] = "http://example.com/b.css";

class SystemServerContextNoProxyHtml : public SystemServerContext {
 public:
  explicit SystemServerContextNoProxyHtml(RewriteDriverFactory* factory,
                                          StringPiece hostname = "fake_hostname",
                                          int port = 80 /* fake port */)
      : SystemServerContext(factory, hostname, port) {}

  bool ProxiesHtml() const override { return false; }

 private:
  SystemServerContextNoProxyHtml(const SystemServerContextNoProxyHtml&) =
      delete;
  SystemServerContextNoProxyHtml& operator=(
      const SystemServerContextNoProxyHtml&) = delete;
};

// `Server` is a ServerContext or its IntegrityPins.
template <class Server>
bool MustServeOriginal(Server* server, const GoogleUrl& url) {
  bool vary_on_origin;
  return server->MustServeOriginal(url, "", "", &vary_on_origin);
}

class SystemCachesTest : public CustomRewriteTestBase<SystemRewriteOptions> {
 protected:
  static constexpr int kThreadLimit = 3;
  static constexpr int kUsableMetadataCacheSize = 8 * 1024;

  // File cache sizes, right-sized per issue #260. SetUp() empties this
  // process's cache directories before every test, so every test builds its
  // Cyclone volumes from scratch and syncs them away again in TearDown, and
  // that cost scales with the stripe count, not with the bytes stored: on
  // create Cyclone zeroes and fsyncs a ~720 KB mmap directory per stripe,
  // and the shutdown pass msyncs them again. The product default
  // (FileCacheSizeKb, 1 GB) is 17 stripes (16 auto-stripes of default volume
  // plus one 128 MB small-tier stripe) for tests that store a handful of
  // small entries.
  //
  // One volume, one stripe: auto-striping rounds usable / 32 MB to the
  // nearest count, so anything below ~48 MB usable stays single-stripe, and
  // 32 MB is far under the ~256 MB two-volume floor, so the small tier stays
  // inactive. That changes no asserted cache name: the "file_cache_small"
  // label follows FileCacheSmallTierPercent (default 10), not
  // small_tier_active(), and SmallTierCacheSettings plus
  // MetadataSurvivesPayloadChurn pin the active/inactive boundary on
  // purpose. The capacity over a minimal volume is free (volume files are
  // sparse and the cost is per stripe) and still holds the biggest write
  // here, the external stress tests' 200 x 20 KB inserts, with 8x headroom.
  static constexpr int64 kFastFileCacheKb = 32 * 1024;

  // The smallest size that keeps the small-object tier ACTIVE, which the
  // restart-persistence tests need: their point is that entries come back
  // through the small-tier volume after a restart, so that volume must
  // physically exist. The floor is two volumes of one 128 MB stripe plus a
  // 64-byte header each; 264 MB clears it with one 128 MB small-volume
  // stripe (65,536 directory slots for the few entries those tests write)
  // and a ~136 MB default volume, which is also what
  // MetadataSurvivesPayloadChurn sizes its 200 MB churn against (~1.5x,
  // enough to wrap the default volume and evict).
  static constexpr int64 kSmallTierActiveFileCacheKb = 264 * 1024;

  // SystemCaches builds a volume per distinct cache path key (the key also
  // covers the purge settings and flush filename), and the largest size among
  // the configs of a directory fixes the size. So every config this fixture
  // hands to SystemCaches states its size explicitly instead of silently
  // getting the 1 GB product default; tests whose scenario needs the small
  // tier set kSmallTierActiveFileCacheKb instead.
  void UseFastFileCache(SystemRewriteOptions* options) {
    options->set_file_cache_clean_size_kb(kFastFileCacheKb);
  }

  // Helper that blocks for async HTTP cache lookups.
  class HTTPBlockingCallback : public HTTPCache::Callback {
   public:
    explicit HTTPBlockingCallback(ThreadSystem* threads)
        : Callback(RequestContext::NewTestRequestContext(threads)),
          sync_(threads) {}

    HTTPCache::FindResult result() const { return result_; }
    GoogleString value() const { return value_; }

    void Block() { sync_.Wait(); }

    // RespectVary not relevant in this context.
    ResponseHeaders::VaryOption RespectVaryOnResources() const override {
      return ResponseHeaders::kRespectVaryOnResources;
    }

   protected:
    void Done(HTTPCache::FindResult state) override {
      result_ = state;
      if (state.status == HTTPCache::kFound) {
        StringPiece contents;
        http_value()->ExtractContents(&contents);
        contents.CopyToString(&value_);
      }
      sync_.Notify();
    }

    bool IsCacheValid(const GoogleString& key,
                      const ResponseHeaders& headers) override {
      return true;
    }

   private:
    WorkerTestBase::SyncPoint sync_;
    HTTPCache::FindResult result_;
    GoogleString value_;
  };

  SystemCachesTest()
      : thread_system_(Platform::CreateThreadSystem()),
        options_(new SystemRewriteOptions(thread_system_.get())),
        purge_done_(false),
        purge_success_(false) {
    // Tests that need the small-object tier physically active raise this to
    // kSmallTierActiveFileCacheKb.
    UseFastFileCache(options_.get());
    shared_mem_ = std::make_unique<InProcessSharedMem>(thread_system_.get());
    // set_hasher() deletes the hasher that the base class has made its server
    // context and the factory's decoding driver with; neither may keep it.
    UseMd5Hasher();
    factory_->set_hasher(new MD5Hasher());
    factory_->RebuildDecodingDriverForTests(server_context_);
    Statistics* stats = factory()->statistics();
    SystemCaches::InitStats(stats);
    SystemServerContext::InitStats(stats);
    // These are normally done by SystemRewriteDriverFactory.
    ServerContext::InitBeaconCohortStats(stats);
    CacheStats::InitStats(
        PropertyCache::GetStatsPrefix(RewriteDriver::kDomCohort), stats);
    CacheStats::InitStats(
        PropertyCache::GetStatsPrefix(RewriteDriver::kDependenciesCohort),
        stats);
  }

  void SetUp() override {
    // The cache directories are created once per process (mkdtemp) and shared
    // across every test here.  Metadata now writes through to the on-disk
    // Cyclone cache, so without this an entry written by an earlier test would
    // persist on disk and leak into a later test that reuses the same path
    // (e.g. FileShare's write to the alt path being visible to ShmShare).  Wipe
    // the directory contents before each test to keep tests isolated.
    for (const char* dir : {kCachePath, kAltCachePath, kAltCachePath2}) {
      for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        std::filesystem::remove_all(entry.path());
      }
    }
    SetUpSystemCaches();
    CustomRewriteTestBase<SystemRewriteOptions>::SetUp();
  }

  void SetUpSystemCaches() {
    system_caches_ = std::make_unique<SystemCaches>(
        factory(), shared_mem_.get(), kThreadLimit);
  }

  void BreakShm() {
    // system_caches_ wants to be shut down in destructor
    system_caches_->StopCacheActivity();
    system_caches_->ShutDown(factory()->message_handler());

    shared_mem_ = std::make_unique<NullSharedMem>();
    SetUpSystemCaches();
  }

  // Simulates a process restart: tears down the caches and installs a fresh,
  // empty shared-memory segment, while leaving on-disk cache directories
  // untouched.  Anything that only lived in shared memory before the restart is
  // gone; anything written through to the on-disk Cyclone cache survives.
  void RestartPreservingDisk() {
    system_caches_->StopCacheActivity();
    system_caches_->ShutDown(factory()->message_handler());

    shared_mem_ = std::make_unique<InProcessSharedMem>(thread_system_.get());
    SetUpSystemCaches();
  }

  void TearDown() override {
    system_caches_->StopCacheActivity();
    RewriteTestBase::TearDown();
    system_caches_->ShutDown(factory()->message_handler());
  }

  void PrepareWithConfig(SystemRewriteOptions* config) {
    system_caches_->RegisterConfig(config);
    system_caches_->RootInit();
    // pretend we fork here.
    system_caches_->ChildInit();
  }

  // Takes ownership of config.
  SystemServerContext* SetupServerContext(
      SystemRewriteOptions* config, StringPiece hostname = "fake_hostname",
      int port = 80) {
    std::unique_ptr<SystemServerContext> server_context(
        new SystemServerContextNoProxyHtml(factory(), hostname, port));
    server_context->reset_global_options(config);
    server_context->set_statistics(factory()->statistics());
    server_context->set_timer(factory()->timer());
    system_caches_->SetupCaches(server_context.get(),
                                true /* enable_property_cache */);

    // Sanity-check that the two caches work.
    // Note: even though we may have AsyncCache under the hood, right now it's
    // possible with external caches only, and both of them are configured with
    // a single thread. So, Get() can only be executed after Put() finishes.
    //
    // TODO(yeputons): it's important that RedisCache is connected at that
    // point. Otherwise it will try to connect in Put() and combination of
    // AsyncCache and fast-fail in "connecting" state will play against us.
    //
    // The sanity keys reach the shared memcached/redis servers whenever an
    // external cache is configured, so they carry the per-process prefix.
    GoogleString sanity_key = StrCat(SharedServerKeyPrefix(), "a");
    TestPut(server_context->metadata_cache(), sanity_key, "b");
    TestGet(server_context->metadata_cache(), sanity_key,
            CacheInterface::kAvailable, "b");

    GoogleString sanity_url =
        StrCat("http://www.example.com/", SharedServerKeyPrefix());
    TestHttpPut(server_context->http_cache(), sanity_url, "fragment", "a");
    TestHttpGet(server_context->http_cache(), sanity_url, "fragment",
                kFoundResult, "a");
    return server_context.release();
  }

  void TestPut(CacheInterface* cache, StringPiece key, StringPiece value) {
    GoogleString value_copy;
    value.CopyToString(&value_copy);
    SharedString shared_value;
    shared_value.SwapWithString(&value_copy);
    cache->Put(key.as_string(), shared_value);
  }

  void TestGet(CacheInterface* cache, StringPiece key,
               CacheInterface::KeyState expected_result,
               StringPiece expected_value) {
    BlockingCallback callback(thread_system_.get());
    cache->Get(key.as_string(), &callback);
    callback.Block();
    EXPECT_EQ(expected_result, callback.result());
    EXPECT_EQ(expected_value, callback.value());
  }

  void TestHttpPut(HTTPCache* cache, StringPiece key, StringPiece fragment,
                   StringPiece value) {
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(&kContentTypeText, &headers);
    cache->Put(key.as_string(), fragment.as_string(),
               RequestHeaders::Properties(),
               ResponseHeaders::kRespectVaryOnResources, &headers, value,
               factory()->message_handler());
  }

  void TestHttpGet(HTTPCache* cache, StringPiece key, StringPiece fragment,
                   HTTPCache::FindResult expected_state,
                   StringPiece expected_value) {
    HTTPBlockingCallback callback(thread_system_.get());
    cache->Find(key.as_string(), fragment.as_string(),
                factory()->message_handler(), &callback);
    callback.Block();
    EXPECT_EQ(expected_state, callback.result());
    EXPECT_EQ(expected_value, callback.value());
  }

  // Unwraps any wrapper cache objects.
  CacheInterface* SkipWrappers(CacheInterface* in) {
    CacheInterface* backend = in->Backend();
    if (backend != in) {
      return SkipWrappers(backend);
    }
    return in;
  }

  // Wrapper functions to format expected cache descriptor strings with
  // concise function calls exposing the cache structure via normal code
  // indentation.
  GoogleString WriteThrough(StringPiece l1, StringPiece l2) {
    return WriteThroughCache::FormatName(l1, l2);
  }

  GoogleString HttpCache(StringPiece cache) {
    return HTTPCache::FormatName(cache);
  }

  GoogleString Fallback(StringPiece small, StringPiece large) {
    return FallbackCache::FormatName(small, large);
  }

  GoogleString Batcher(StringPiece cache, int parallel, int max) {
    return CacheBatcher::FormatName(cache, parallel, max);
  }

  GoogleString Stats(StringPiece prefix, StringPiece cache) {
    return CacheStats::FormatName(prefix, cache);
  }

  // As all keys in memcached and Redis are.
  GoogleString Prefixed(StringPiece cache) {
    return CacheKeyPrepender::FormatName(SystemCaches::kExternalCacheKeyPrefix,
                                         cache);
  }

  GoogleString ThreadsafeLRU() {
    return ThreadsafeCache::FormatName(LRUCache::FormatName());
  }

  GoogleString FileCacheName() { return CycloneCache::FormatName(); }

  GoogleString FileCacheWithStats() {
    return Stats("file_cache", FileCacheName());
  }

  // Small-object-tier view over the same Cyclone cache, with its own stats
  // label.  This is what metadata_l2 and the property store's L2 point at
  // whenever FileCacheSmallTierPercent > 0 (the default is 10).
  GoogleString SmallTierFileCacheWithStats() {
    return Stats("file_cache_small", CycloneCache::FormatSmallTierName());
  }

  GoogleString Pcache(StringPiece cache) {
    // In the order of the names.
    StringVector cohorts;
    for (const char* cohort :
         {RewriteDriver::kBeaconAskedCssCohort,
          RewriteDriver::kBeaconAskedImagesCohort,
          RewriteDriver::kBeaconCssCohort, RewriteDriver::kBeaconImagesCohort,
          RewriteDriver::kDependenciesCohort, RewriteDriver::kDomCohort}) {
      cohorts.push_back(StrCat(
          cohort, ":", Stats(PropertyCache::GetStatsPrefix(cohort), cache)));
    }
    return JoinCollection(cohorts, "\n");
  }

  GoogleString Compressed(StringPiece cache) {
    return CompressedCache::FormatName(cache);
  }

  SystemServerContext* PopulateCacheForPurgeTest() {
    options_->set_file_cache_path(kCachePath);
    SystemRewriteOptions* options = options_.get();
    PrepareWithConfig(options);
    system_server_context_.reset(SetupServerContext(options_.release()));
    HTTPCache* http_cache = system_server_context_->http_cache();
    MessageHandler* handler = message_handler();
    system_server_context_->set_message_handler(handler);
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(&kContentTypeText, &headers);
    headers.ComputeCaching();
    RequestHeaders::Properties req_properties;
    http_cache->Put(kUrl1, rewrite_driver_->CacheFragment(), req_properties,
                    ResponseHeaders::kRespectVaryOnResources, &headers,
                    "a value", handler);
    http_cache->Put(kUrl2, rewrite_driver_->CacheFragment(), req_properties,
                    ResponseHeaders::kRespectVaryOnResources, &headers,
                    "b value", handler);
    AdvanceTimeMs(1000);
    HTTPValue value;

    // As expected, both kUrl1 and kUrl2 are valid after Put.
    EXPECT_EQ(kFoundResult, HttpBlockingFindWithOptions(
                                options, kUrl1, http_cache, &value, &headers));
    EXPECT_EQ(kFoundResult, HttpBlockingFindWithOptions(
                                options, kUrl2, http_cache, &value, &headers));
    AdvanceTimeMs(1000);
    return system_server_context_.get();
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  std::unique_ptr<AbstractSharedMem> shared_mem_;
  std::unique_ptr<SystemCaches> system_caches_;
  std::unique_ptr<SystemRewriteOptions> options_;
  std::unique_ptr<SystemServerContext> system_server_context_;
  bool purge_done_;
  bool purge_success_;
};

// The inflated-size cap for the compressed metadata and property caches is
// floored at the CompressedCache default: metadata entries are not HTTP
// responses, so a small (or zero) largest-cacheable-response setting must
// not mark every larger entry corrupt, and -1 stays unlimited.
TEST(SystemCachesMaxMetadataInflatedValueSize, FloorsSmallConfiguredValues) {
  EXPECT_EQ(CompressedCache::kDefaultMaxInflatedValueSize,
            SystemCaches::MaxMetadataInflatedValueSize(0));
  EXPECT_EQ(CompressedCache::kDefaultMaxInflatedValueSize,
            SystemCaches::MaxMetadataInflatedValueSize(100));
  // A setting above the floor is honored as-is.
  EXPECT_EQ(RewriteOptions::kDefaultMaxCacheableResponseContentLength,
            SystemCaches::MaxMetadataInflatedValueSize(
                RewriteOptions::kDefaultMaxCacheableResponseContentLength));
  // Unlimited stays unlimited.
  EXPECT_EQ(-1, SystemCaches::MaxMetadataInflatedValueSize(-1));
}

TEST_F(SystemCachesTest, BasicFileAndLruCache) {
  // CycloneCache integrates its own optional RAM tier (CycloneRamCacheKb),
  // so setting lru_cache_kb_per_process never creates a separate
  // LRU + WriteThrough layer.
  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(FileCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_TRUE(server_context->filesystem_metadata_cache() == nullptr);
}

// What a page of one server process pins is served as the original by every
// other one, and after a restart.
TEST_F(SystemCachesTest, IntegrityPinsAreSharedAndKept) {
  const GoogleUrl url("http://example.com/a.css");
  int64 created_ms = 0;
  {
    options_->set_file_cache_path(kCachePath);
    options_->set_use_shared_mem_locking(false);
    UseFastFileCache(options_.get());
    std::unique_ptr<SystemRewriteOptions> clone(options_->Clone());
    PrepareWithConfig(options_.get());
    std::unique_ptr<ServerContext> server(
        SetupServerContext(options_.release()));
    std::unique_ptr<ServerContext> other_port(
        SetupServerContext(clone.release(), "fake_hostname", 81));
    ASSERT_TRUE(server->integrity_pins() != nullptr);
    created_ms = server->integrity_pins()->created_ms();
    EXPECT_FALSE(MustServeOriginal(server.get(), url));
    EXPECT_TRUE(server->integrity_pins()->Pin(url, false));
    EXPECT_TRUE(MustServeOriginal(server.get(), url));
    EXPECT_FALSE(MustServeOriginal(other_port.get(), url));
    server->integrity_pins()->PinEverything();
    EXPECT_TRUE(MustServeOriginal(
        server.get(), GoogleUrl("http://example.com/b.css")));
    GoogleString log;
    StringWriter writer(&log);
    message_handler()->Dump(&writer);
    EXPECT_THAT(log, ::testing::HasSubstr("fake_hostname:80: CSS and"));
  }
  AdvanceTimeMs(1000);
  std::unique_ptr<IntegrityPinTable> table = IntegrityPinTable::Open(
      kCachePath, timer()->NowMs(), message_handler());
  EXPECT_TRUE(table->is_persistent());
  EXPECT_EQ(created_ms, table->created_ms());
  IntegrityPins other_process("fake_hostname:80", "example.com", table.get(),
                              nullptr, timer(), statistics(), statistics(),
                              message_handler());
  EXPECT_TRUE(MustServeOriginal(&other_process, url));
}

// nginx numbers its server blocks anew when it reads its configuration again,
// and for a while the workers of both configurations run.
TEST_F(SystemCachesTest, IntegrityPinsBelongToTheSiteAcrossReloads) {
  const GoogleUrl url("http://example.com/a.css");
  const GoogleUrl other_url("http://example.com/b.css");
  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  UseFastFileCache(options_.get());
  PrepareWithConfig(options_.get());
  int blocks = 0;
  const auto server = [&](const char* name) {
    SystemRewriteOptions* config = options_->Clone();
    config->set_cache_fragment(DeriveSiteCacheFragment({{name}, {"0.0.0.0:80"}}));
    return std::unique_ptr<ServerContext>(
        SetupServerContext(config, "dummy_hostname", --blocks));
  };
  std::unique_ptr<ServerContext> before = server("example.com");
  std::unique_ptr<ServerContext> wildcard = server("*.example.com");
  EXPECT_TRUE(before->integrity_pins()->Pin(url, false));
  EXPECT_FALSE(MustServeOriginal(wildcard.get(), url));

  // More reloads than the table has places for servers with everything pinned.
  for (int i = 0; i < 130; ++i) {
    std::unique_ptr<ServerContext> after = server("example.com");
    std::unique_ptr<ServerContext> wildcard_after = server("*.example.com");
    ASSERT_TRUE(MustServeOriginal(after.get(), url)) << i;
    EXPECT_FALSE(after->integrity_pins()->Pin(url, false)) << i;
    ASSERT_FALSE(MustServeOriginal(after.get(), other_url)) << i;
    wildcard_after->integrity_pins()->PinEverything();
    EXPECT_TRUE(MustServeOriginal(wildcard.get(), other_url)) << i;
  }
  // From a new worker to an old one.
  std::unique_ptr<ServerContext> after = server("example.com");
  EXPECT_TRUE(after->integrity_pins()->Pin(other_url, false));
  EXPECT_TRUE(MustServeOriginal(before.get(), other_url));
  EXPECT_FALSE(MustServeOriginal(server("example.org").get(), url));
}

TEST_F(SystemCachesTest, BasicFileOnlyCache) {
  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(FileCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_TRUE(server_context->filesystem_metadata_cache() == nullptr);
}

TEST_F(SystemCachesTest, UnusableShmAndLru) {
  // Test that we properly fallback when we can't create the shm cache
  // due to too small a size given.
  GoogleString error_msg;
  EXPECT_FALSE(
      system_caches_->CreateShmMetadataCache(kCachePath, 10, &error_msg));
  EXPECT_STREQ("Shared memory cache unusably small.", error_msg);

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(FileCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_TRUE(server_context->filesystem_metadata_cache() == nullptr);
}

TEST_F(SystemCachesTest, BasicShmAndLru) {
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // We don't use the LRU when shm cache is on.  Metadata writes through to the
  // on-disk Cyclone cache so it survives a restart; shm is the read-fast L1.
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats())),
               server_context->metadata_cache()->Name());
  // HTTP cache is unaffected.
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_TRUE(server_context->filesystem_metadata_cache() == nullptr);
}

TEST_F(SystemCachesTest, BasicShmAndNoLru) {
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // We don't use the LRU when shm cache is on.  Metadata writes through to the
  // on-disk Cyclone cache so it survives a restart; shm is the read-fast L1.
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats())),
               server_context->metadata_cache()->Name());
  // HTTP cache is unaffected.
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_TRUE(server_context->filesystem_metadata_cache() == nullptr);
}

TEST_F(SystemCachesTest, DoubleShmCreate) {
  // Proper error message on two creation attempts for the same name.
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));
  EXPECT_FALSE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));
  EXPECT_STREQ(StrCat("Cache named ", kCachePath, " already exists."),
               error_msg);

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // We don't use the LRU when shm cache is on.  Metadata writes through to the
  // on-disk Cyclone cache so it survives a restart; shm is the read-fast L1.
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats())),
               server_context->metadata_cache()->Name());
  // HTTP cache is unaffected.
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_TRUE(server_context->filesystem_metadata_cache() == nullptr);
}

// This class is not template for several reasons:
// 1. There is currently no need in having different types depending on what
//    external cache are we testing.
// 2. Templates add complexity and boilerplate when defining functions outside
//    of the class.
// 3. When you have a class derived from template class, you cannot access
//    member functions and fields without explicitly writing `this->` or
//    something similar. It's explained in Google Test documentation and here:
//    http://stackoverflow.com/questions/1120833/derived-template-class-access-to-base-class-member-data
class SystemCachesExternalCacheTestBase : public SystemCachesTest {
 protected:
  virtual bool SkipExternalCacheTests() = 0;

  virtual GoogleString AssembledAsyncCacheWithStats() = 0;

  virtual GoogleString AssembledBlockingCacheWithStats() = 0;

  virtual void SetUpExternalCache(SystemRewriteOptions* options) = 0;

  virtual const char* AsyncStatsName() = 0;

  virtual const char* BlockingStatsName() = 0;

  // A connection of its own to the server, without the stack on top of it.
  virtual std::unique_ptr<CacheInterface> NewClient() = 0;

  // Test helpers
  void TestBasicCacheAndLru();

  void TestBasicCacheLruShm();

  void TestBasicCacheShmNoLru();

  void StressTestHelper(bool do_deletes) {
    if (SkipExternalCacheTests()) {
      return;
    }

    options_->set_file_cache_path(kCachePath);
    options_->set_use_shared_mem_locking(false);
    options_->set_lru_cache_kb_per_process(0);
    options_->set_default_shared_memory_cache_kb(0);
    options_->set_compress_metadata_cache(false);
    SetUpExternalCache(options_.get());
    PrepareWithConfig(options_.get());
    std::unique_ptr<ServerContext> server_context(
        SetupServerContext(options_.release()));
    CacheInterface* cache = server_context->metadata_cache();
    SimpleRandom random(new NullMutex);
    GoogleString value = random.GenerateHighEntropyString(20000);
    // For external caches (Redis/Memcached), we set expecting_evictions=true
    // because the async nature of these caches means keys may not be
    // immediately available after a Put. Multiple threads writing to the
    // same keys can also cause transient unavailability.
    //
    // The spammer's fixed "name%d" keys reach those shared servers too, so
    // they carry the per-process prefix: without it StressTest and
    // StressTestWithDeletions could land in different shards and fight over
    // the same keys, and the two tests write different random values, so a
    // cross-read fails the value check.
    CacheKeyPrepender prefixed_cache(SharedServerKeyPrefix(), cache);
    CacheSpammer::RunTests(4 /* num_threads */, 200 /* iters */,
                           200 /* inserts */, true /* expecting_evictions */,
                           do_deletes, value.c_str(), &prefixed_cache,
                           thread_system_.get());
  }

  // An entry that a version without the prefix stored, 2.13.0 or older, is not
  // read, by the asynchronous stack nor by the blocking one.
  void TestEntriesOfOlderVersion() {
    if (SkipExternalCacheTests()) {
      return;
    }
    options_->set_file_cache_path(kCachePath);
    options_->set_use_shared_mem_locking(false);
    options_->set_lru_cache_kb_per_process(0);
    options_->set_default_shared_memory_cache_kb(0);
    options_->set_compress_metadata_cache(false);
    SetUpExternalCache(options_.get());
    PrepareWithConfig(options_.get());
    std::unique_ptr<ServerContext> server_context(
        SetupServerContext(options_.release()));
    std::unique_ptr<CacheInterface> client = NewClient();
    int n = 0;
    for (CacheInterface* cache :
         {server_context->metadata_cache(),
          server_context->filesystem_metadata_cache()}) {
      SCOPED_TRACE(cache->Name());
      const GoogleString key =
          StrCat(SharedServerKeyPrefix(), "format", IntegerToString(n++));
      TestPut(cache, key, "value");
      TestGet(cache, key, CacheInterface::kAvailable, "value");
      TestGet(client.get(), key, CacheInterface::kNotFound, "");

      BlockingCallback stored(thread_system_.get());
      client->Get(StrCat(SystemCaches::kExternalCacheKeyPrefix, key), &stored);
      stored.Block();
      ASSERT_EQ(CacheInterface::kAvailable, stored.result());

      // The same value under the key that the older version used.
      const GoogleString old_key = StrCat(key, "_old");
      TestPut(client.get(), old_key, stored.value());
      TestGet(client.get(), old_key, CacheInterface::kAvailable,
              stored.value());
      TestGet(cache, old_key, CacheInterface::kNotFound, "");

      // A purge of one entry reaches it.
      cache->Delete(key);
      TestGet(cache, key, CacheInterface::kNotFound, "");
    }
  }

  // One lookup of more keys than MemcachedCache asks for in one round trip,
  // through the whole stack: each callback gets the value of its own key.
  void TestLookupOfManyKeys() {
    if (SkipExternalCacheTests()) {
      return;
    }
    options_->set_file_cache_path(kCachePath);
    options_->set_use_shared_mem_locking(false);
    options_->set_lru_cache_kb_per_process(0);
    options_->set_default_shared_memory_cache_kb(0);
    options_->set_compress_metadata_cache(false);
    SetUpExternalCache(options_.get());
    PrepareWithConfig(options_.get());
    std::unique_ptr<ServerContext> server_context(
        SetupServerContext(options_.release()));
    std::unique_ptr<CacheInterface> client = NewClient();

    constexpr int kKeys = 50;
    // Memcached does not get this one: it is in the file cache.
    constexpr int kLarge = 37;
    const GoogleString large(MemcachedCache::kValueSizeThreshold + 1, 'x');
    int n = 0;
    for (CacheInterface* cache :
         {server_context->metadata_cache(),
          server_context->filesystem_metadata_cache()}) {
      SCOPED_TRACE(cache->Name());
      const GoogleString prefix =
          StrCat(SharedServerKeyPrefix(), "many", IntegerToString(n++), "_");
      const auto key = [&](int i) {
        return StrCat(prefix, IntegerToString(i));
      };
      const auto value = [&](int i) {
        return i == kLarge ? large : StrCat("value", IntegerToString(i));
      };
      const auto stored = [](int i) { return i % 5 != 0; };
      for (int i = 0; i < kKeys; ++i) {
        if (stored(i)) {
          TestPut(cache, key(i), value(i));
        }
      }
      // On the server the keys have the prefix.
      TestGet(cache, key(1), CacheInterface::kAvailable, value(1));
      TestGet(client.get(), key(1), CacheInterface::kNotFound, "");

      // The asynchronous stack asks for the first key alone, and groups those
      // that arrive before it has the answer. In 3 groups or fewer, one has
      // more than 16 keys.
      Histogram* groups = factory()->statistics()->GetHistogram(
          StrCat(cache->IsBlocking() ? BlockingStatsName() : AsyncStatsName(),
                 "_get_count"));
      double num_groups = kKeys;
      for (int round = 0; round < 20 && num_groups > 3; ++round) {
        const double before = groups->Count();
        std::vector<std::unique_ptr<BlockingCallback>> callbacks;
        auto* request = new CacheInterface::MultiGetRequest;
        for (int i = 0; i < kKeys; ++i) {
          callbacks.push_back(
              std::make_unique<BlockingCallback>(thread_system_.get()));
          request->emplace_back(key(i), callbacks.back().get());
        }
        cache->MultiGet(request);
        for (int i = 0; i < kKeys; ++i) {
          SCOPED_TRACE(i);
          callbacks[i]->Block();
          EXPECT_EQ(stored(i) ? CacheInterface::kAvailable
                              : CacheInterface::kNotFound,
                    callbacks[i]->result());
          EXPECT_TRUE(callbacks[i]->value() == (stored(i) ? value(i) : ""));
        }
        num_groups = groups->Count() - before;
      }
      EXPECT_LE(num_groups, 3);
    }
  }

  void TestCacheShare();

  void TestStatsStringMinimal();

  void TestBrokenShmFallbackCacheLruShm();

  void TestBrokenShmFallbackCacheShmNoLru();
};

#define ADD_EXTERNAL_CACHE_TESTS(CacheTestClass)                              \
  TEST_F(CacheTestClass, BasicCacheAndLru) { TestBasicCacheAndLru(); }        \
  TEST_F(CacheTestClass, BasicCacheLruShm) { TestBasicCacheLruShm(); }        \
  TEST_F(CacheTestClass, BasicCacheShmNoLru) { TestBasicCacheShmNoLru(); }    \
  TEST_F(CacheTestClass, CacheShare) { TestCacheShare(); }                    \
  TEST_F(CacheTestClass, StatsStringMinimal) { TestStatsStringMinimal(); }    \
  TEST_F(CacheTestClass, EntriesOfOlderVersion) {                             \
    TestEntriesOfOlderVersion();                                              \
  }                                                                           \
  TEST_F(CacheTestClass, LookupOfManyKeys) { TestLookupOfManyKeys(); }        \
  TEST_F(CacheTestClass, StressTest) { StressTestHelper(false); }             \
  TEST_F(CacheTestClass, StressTestWithDeletions) { StressTestHelper(true); } \
  TEST_F(CacheTestClass, BrokenShmFallbackCacheLruShm) {                      \
    TestBrokenShmFallbackCacheLruShm();                                       \
  }                                                                           \
  TEST_F(CacheTestClass, BrokenShmFallbackCacheShmNoLru) {                    \
    TestBrokenShmFallbackCacheShmNoLru();                                     \
  }

class SystemCachesMemCacheTest : public SystemCachesExternalCacheTestBase {
 protected:
  bool SkipExternalCacheTests() override { return ServerSpec().empty(); }

  ExternalClusterSpec ServerSpec() {
    if (cluster_spec_.empty()) {
      // This matches the logic in memcached_cache_test.
      const char* port_string = getenv("MEMCACHED_PORT");
      int port;
      if (port_string == nullptr || !StringToInt(port_string, &port)) {
        LOG(ERROR) << "SystemCachesMemCacheTest is skipped because env var "
                   << "$MEMCACHED_PORT is not set to a valid integer. Set that "
                   << "to the port number where memcached is running to enable "
                   << "the tests.  See install/run_program_with_memcached.sh";
        return cluster_spec_;
      }
      const char* host = getenv("MEMCACHED_HOST");
      if (host == nullptr) {
        host = "localhost";
      }
      cluster_spec_.servers.emplace_back(host, port);
    }
    return cluster_spec_;
  }

  GoogleString AssembledAsyncCacheWithStats() override {
    return Fallback(
        Prefixed(
            Batcher(Stats(SystemCaches::kMemcachedAsync,
                          AsyncCache::FormatName(MemcachedCache::FormatName())),
                    1, 1000)),
        FileCacheWithStats());
  }

  GoogleString AssembledBlockingCacheWithStats() override {
    return Fallback(Prefixed(Stats(SystemCaches::kMemcachedBlocking,
                                   MemcachedCache::FormatName())),
                    FileCacheWithStats());
  }

  void SetUpExternalCache(SystemRewriteOptions* options) override {
    options->set_memcached_servers(ServerSpec());
    // The production default (500 ms) is tuned for serving. Under sanitizer
    // instrumentation a short latency blip of the shared test server produces
    // enough timeouts to trip MemcachedCache's error-burst circuit breaker,
    // after which every later operation reads as a miss.
    options->set_memcached_timeout_us(5000000);
  }

  const char* AsyncStatsName() override {
    return SystemCaches::kMemcachedAsync;
  }

  const char* BlockingStatsName() override {
    return SystemCaches::kMemcachedBlocking;
  }

  std::unique_ptr<CacheInterface> NewClient() override {
    auto client = std::make_unique<MemcachedCache>(
        ServerSpec(), 1, &client_hasher_, factory()->statistics(),
        factory()->timer(), factory()->message_handler());
    client->set_timeout_us(5000000);
    EXPECT_TRUE(client->Connect());
    return client;
  }

  void TestBasicMemCacheAndNoLru(int num_threads_specified,
                                 int num_threads_expected);

 private:
  ExternalClusterSpec cluster_spec_;
  MD5Hasher client_hasher_{20};  // As in SystemCaches.
};

ADD_EXTERNAL_CACHE_TESTS(SystemCachesMemCacheTest)

void SystemCachesExternalCacheTestBase::TestBasicCacheAndLru() {
  if (SkipExternalCacheTests()) {
    return;
  }

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  options_->set_default_shared_memory_cache_kb(0);
  SetUpExternalCache(options_.get());
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(AssembledAsyncCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(AssembledAsyncCacheWithStats()),
               server_context->http_cache()->Name());
  ASSERT_TRUE(server_context->filesystem_metadata_cache() != nullptr);
  EXPECT_TRUE(server_context->filesystem_metadata_cache()->IsBlocking());
  EXPECT_STREQ(AssembledBlockingCacheWithStats(),
               server_context->filesystem_metadata_cache()->Name());
}

void SystemCachesExternalCacheTestBase::TestBasicCacheLruShm() {
  if (SkipExternalCacheTests()) {
    return;
  }

  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  SetUpExternalCache(options_.get());
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // For metadata, we fallback to external cache behind shmcache.
  EXPECT_STREQ(Compressed(WriteThrough(
                   Stats("shm_cache", SharedMemCache<64>::FormatName()),
                   AssembledAsyncCacheWithStats())),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(AssembledAsyncCacheWithStats()),
               server_context->http_cache()->Name());
}

void SystemCachesExternalCacheTestBase::TestBasicCacheShmNoLru() {
  if (SkipExternalCacheTests()) {
    return;
  }

  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  SetUpExternalCache(options_.get());
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       AssembledAsyncCacheWithStats())),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(AssembledAsyncCacheWithStats()),
               server_context->http_cache()->Name());
  ASSERT_TRUE(server_context->filesystem_metadata_cache() != nullptr);
  EXPECT_TRUE(server_context->filesystem_metadata_cache()->IsBlocking());
  EXPECT_STREQ(Stats("shm_cache", "SharedMemCache<64>"),
               server_context->filesystem_metadata_cache()->Name());
}

void SystemCachesMemCacheTest::TestBasicMemCacheAndNoLru(
    int num_threads_specified, int num_threads_expected) {
  if (ServerSpec().empty()) {
    return;
  }

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  options_->set_memcached_servers(ServerSpec());
  options_->set_memcached_threads(num_threads_specified);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));

  GoogleString mem_cache;
  if (num_threads_expected == 0) {
    mem_cache = Batcher(
        Stats(SystemCaches::kMemcachedAsync, MemcachedCache::FormatName()), 1,
        1000);
  } else {
    mem_cache =
        Batcher(Stats(SystemCaches::kMemcachedAsync,
                      AsyncCache::FormatName(MemcachedCache::FormatName())),
                num_threads_expected, 1000);
  }

  mem_cache = Prefixed(mem_cache);

  EXPECT_STREQ(
      Compressed(Fallback(mem_cache, Stats("file_cache", FileCacheName()))),
      server_context->metadata_cache()->Name());
  EXPECT_STREQ(
      HttpCache(Fallback(mem_cache, Stats("file_cache", FileCacheName()))),
      server_context->http_cache()->Name());
  ASSERT_TRUE(server_context->filesystem_metadata_cache() != nullptr);

  // That the code that queries the FSMDC from the validator in RewriteContext
  // does a Get and needs the response to be available inline.
  EXPECT_TRUE(server_context->filesystem_metadata_cache()->IsBlocking());
  EXPECT_STREQ(AssembledBlockingCacheWithStats(),
               server_context->filesystem_metadata_cache()->Name());
}

TEST_F(SystemCachesMemCacheTest, BasicMemCachedAndNoLru_0_Threads) {
  TestBasicMemCacheAndNoLru(0, 0);
}

TEST_F(SystemCachesMemCacheTest, BasicMemCachedAndNoLru_1_Thread) {
  TestBasicMemCacheAndNoLru(1, 1);
}

TEST_F(SystemCachesMemCacheTest, BasicMemCachedAndNoLru_2_Threads) {
  TestBasicMemCacheAndNoLru(2, 1);  // Clamp to 1.
}

class SystemCachesRedisCacheTest : public SystemCachesExternalCacheTestBase {
 protected:
  // TODO(yeputons): share this code with SystemCachesMemCacheTest or move it to
  // the base class.
  bool SkipExternalCacheTests() override { return ServerSpec().empty(); }

  // TODO(yeputons): share this code with SystemCachesMemCacheTest or move it to
  // the base class.
  ExternalServerSpec ServerSpec() {
    if (server_spec_.empty()) {
      // This matches the logic in memcached_cache_test.
      const char* port_string = getenv("REDIS_PORT");
      int port;
      if (port_string == nullptr || !StringToInt(port_string, &port)) {
        LOG(ERROR) << "SystemCachesRedisCacheTest is skipped because env var "
                   << "$REDIS_PORT is not set to a valid integer. Set that to "
                   << "the port number where redis is running to enable the "
                   << "tests.  See install/run_program_with_redis.sh";
        return ExternalServerSpec();
      }
      const char* host = getenv("REDIS_HOST");
      server_spec_.host = (host != nullptr) ? host : "localhost";
      server_spec_.port = port;
    }
    return server_spec_;
  }

  GoogleString AssembledAsyncCacheWithStats() override {
    return Prefixed(
        Batcher(Stats(SystemCaches::kRedisAsync,
                      AsyncCache::FormatName(RedisCache::FormatName())),
                1, 1000));
  }

  GoogleString AssembledBlockingCacheWithStats() override {
    return Prefixed(
        Stats(SystemCaches::kRedisBlocking, RedisCache::FormatName()));
  }

  void SetUpExternalCache(SystemRewriteOptions* options) override {
    options->set_redis_server(ServerSpec());
    // The production default (50 ms) is tuned for serving. Under sanitizer
    // instrumentation a short latency blip of the shared test server times
    // enough operations out to fail the test.
    options->set_redis_timeout_us(5000000);
  }

  const char* AsyncStatsName() override { return SystemCaches::kRedisAsync; }

  const char* BlockingStatsName() override {
    return SystemCaches::kRedisBlocking;
  }

  std::unique_ptr<CacheInterface> NewClient() override {
    auto client = std::make_unique<RedisCache>(
        ServerSpec().host, ServerSpec().port, thread_system_.get(),
        factory()->message_handler(), factory()->timer(),
        1000 /* reconnection_delay_ms */, 5000000 /* timeout_us */,
        factory()->statistics(), -1 /* database_index */, -1 /* ttl_sec */);
    client->StartUp();
    return client;
  }

 private:
  ExternalServerSpec server_spec_;
};

ADD_EXTERNAL_CACHE_TESTS(SystemCachesRedisCacheTest)

TEST_F(SystemCachesTest, FallbackLockManagerWhenShmDisabled) {
  // When use_shared_mem_locking is false, a ThreadSafeLockManager is used
  // as a fallback for single-process locking.
  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  PrepareWithConfig(options_.get());
  NamedLockManager* named_locks =
      system_caches_->GetLockManager(options_.get());
  EXPECT_TRUE(named_locks != nullptr);
  EXPECT_TRUE(dynamic_cast<ThreadSafeLockManager*>(named_locks) != nullptr);
}

TEST_F(SystemCachesTest, BasicShmLockManager) {
  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(true);
  options_->set_lru_cache_kb_per_process(100);
  PrepareWithConfig(options_.get());
  NamedLockManager* named_locks =
      system_caches_->GetLockManager(options_.get());
  EXPECT_TRUE(named_locks != nullptr);
  EXPECT_TRUE(dynamic_cast<SharedMemLockManager*>(named_locks) != nullptr);
}

TEST_F(SystemCachesTest, FileShare) {
  // [0], [1], share path, [2] doesn't.
  std::vector<SystemRewriteOptions*> configs;
  for (int i = 0; i < 3; ++i) {
    SystemRewriteOptions* config = options_->NewOptions();
    config->set_file_cache_path((i == 2) ? kCachePath : kAltCachePath);
    config->set_default_shared_memory_cache_kb(0);
    UseFastFileCache(config);
    system_caches_->RegisterConfig(config);
    configs.push_back(config);
  }
  system_caches_->RootInit();
  // pretend we fork here.
  system_caches_->ChildInit();

  std::vector<ServerContext*> servers;
  for (int i = 0; i < 3; ++i) {
    servers.push_back(SetupServerContext(configs[i]));
  }

  TestPut(servers[0]->metadata_cache(), "b", "value");
  TestGet(servers[0]->metadata_cache(), "b", CacheInterface::kAvailable,
          "value");
  TestGet(servers[1]->metadata_cache(), "b", CacheInterface::kAvailable,
          "value");
  TestGet(servers[2]->metadata_cache(), "b", CacheInterface::kNotFound, "");

  TestHttpPut(servers[0]->http_cache(), "http://b.org", "fragment", "value");
  TestHttpGet(servers[0]->http_cache(), "http://b.org", "fragment",
              kFoundResult, "value");
  TestHttpGet(servers[1]->http_cache(), "http://b.org", "fragment",
              kFoundResult, "value");
  TestHttpGet(servers[2]->http_cache(), "http://b.org", "fragment",
              kNotFoundResult, "");

  // Lock managers have similar sharing semantics
  std::unique_ptr<NamedLock> lock0(
      system_caches_->GetLockManager(configs[0])->CreateNamedLock("a"));
  std::unique_ptr<NamedLock> lock1(
      system_caches_->GetLockManager(configs[1])->CreateNamedLock("a"));
  std::unique_ptr<NamedLock> lock2(
      system_caches_->GetLockManager(configs[2])->CreateNamedLock("a"));
  NamedLockTester tester(thread_system_.get());
  EXPECT_TRUE(tester.TryLock(lock0.get()));
  EXPECT_FALSE(tester.TryLock(lock1.get()));
  EXPECT_TRUE(tester.TryLock(lock2.get()));
  lock0->Unlock();
  EXPECT_TRUE(tester.TryLock(lock1.get()));

  STLDeleteElements(&servers);
}

TEST_F(SystemCachesTest, ShmShare) {
  // For SHM metadata cache, sharing is based on explicit segment names/
  // [0], [1], share, [2] doesn't.
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kAltCachePath, kUsableMetadataCacheSize, &error_msg));

  std::vector<SystemRewriteOptions*> configs;
  for (int i = 0; i < 3; ++i) {
    SystemRewriteOptions* config = options_->NewOptions();
    config->set_file_cache_path((i == 2) ? kAltCachePath : kCachePath);
    UseFastFileCache(config);
    system_caches_->RegisterConfig(config);
    configs.push_back(config);
  }

  system_caches_->RootInit();
  // pretend we fork here.
  system_caches_->ChildInit();

  std::vector<ServerContext*> servers;
  for (int i = 0; i < 3; ++i) {
    servers.push_back(SetupServerContext(configs[i]));
    EXPECT_STREQ(
        Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                SmallTierFileCacheWithStats())),
        servers[i]->metadata_cache()->Name());
  }

  // This is only about metadata cache.
  TestPut(servers[0]->metadata_cache(), "b", "value");
  TestGet(servers[0]->metadata_cache(), "b", CacheInterface::kAvailable,
          "value");
  TestGet(servers[1]->metadata_cache(), "b", CacheInterface::kAvailable,
          "value");
  TestGet(servers[2]->metadata_cache(), "b", CacheInterface::kNotFound, "");

  STLDeleteElements(&servers);
}

TEST_F(SystemCachesTest, ShmDefault) {
  // Unless a cache is explicitly defined or the default is disabled with
  // set_default_shared_memory_cache_kb(0), use the default.  Shared memory
  // caches only write through to memcache, which we're not using here.
  //
  // [0] and [1] share the default, [2] has one separately configured.  All
  // three have different file cache paths.
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kAltCachePath2, kUsableMetadataCacheSize, &error_msg));

  std::vector<SystemRewriteOptions*> configs;
  const char* kPaths[] = {kCachePath, kAltCachePath, kAltCachePath2};
  for (auto& kPath : kPaths) {
    SystemRewriteOptions* config = options_->NewOptions();
    config->set_file_cache_path(kPath);
    UseFastFileCache(config);
    system_caches_->RegisterConfig(config);
    configs.push_back(config);
  }

  // No shm metadata cache was created for [0]'s kCachePath or [1]'s
  // kAltCachePath, only [2]'s kAltCachePath2.  So [0] and [1] will share the
  // default.

  system_caches_->RootInit();
  // pretend we fork here.
  system_caches_->ChildInit();

  std::vector<ServerContext*> servers;
  for (int i = 0; i < 3; ++i) {
    servers.push_back(SetupServerContext(configs[i]));
  }
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats())),
               servers[0]->metadata_cache()->Name());
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats())),
               servers[1]->metadata_cache()->Name());
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats())),
               servers[2]->metadata_cache()->Name());

  // This is only about metadata cache.
  TestPut(servers[0]->metadata_cache(), "b", "value");
  TestGet(servers[0]->metadata_cache(), "b", CacheInterface::kAvailable,
          "value");
  TestGet(servers[1]->metadata_cache(), "b", CacheInterface::kAvailable,
          "value");
  TestGet(servers[2]->metadata_cache(), "b", CacheInterface::kNotFound, "");

  STLDeleteElements(&servers);
}

// Regression test: metadata must survive a process restart.
//
// In the default configuration (shared-memory metadata cache, no external
// cache) small metadata used to live in shared memory only, so a restart threw
// it away and every resource was re-optimized on its first request afterwards.
// The metadata cache now writes through to the on-disk Cyclone cache, so
// entries persist.  We write a small value, restart with a fresh (empty)
// shared-memory segment while leaving the disk cache in place, and confirm the
// value is still readable -- which it can only be if it was written through to
// disk.  Under the old FallbackCache wiring this Get would return kNotFound.
//
// Note: metadata_l2 is the small-object-tier view of the Cyclone cache.  At
// kSmallTierActiveFileCacheKb the tier is active (the fixture's
// kFastFileCacheKb default is below the two-volume floor), so this exercises
// restart persistence through the small-tier view; SmallTierCacheSettings
// covers the below-floor fallback-to-default routing and
// MetadataSurvivesPayloadChurn covers churn survival.
TEST_F(SystemCachesTest, ShmMetadataPersistsAcrossRestart) {
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_clean_size_kb(kSmallTierActiveFileCacheKb);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options_.get());

  {
    std::unique_ptr<ServerContext> server_context(
        SetupServerContext(options_.release()));
    // Small enough to sit under the shm value cap -- exactly the case the old
    // FallbackCache kept in shared memory only.
    TestPut(server_context->metadata_cache(), "persist", "value");
    TestGet(server_context->metadata_cache(), "persist",
            CacheInterface::kAvailable, "value");
  }

  // Simulate a restart: shared memory comes back empty, but the on-disk Cyclone
  // cache at kCachePath is untouched.
  RestartPreservingDisk();

  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));
  std::unique_ptr<SystemRewriteOptions> options2(
      new SystemRewriteOptions(thread_system_.get()));
  options2->set_file_cache_path(kCachePath);
  // Same size, so the reopened volume keeps its geometry.
  options2->set_file_cache_clean_size_kb(kSmallTierActiveFileCacheKb);
  options2->set_use_shared_mem_locking(false);
  options2->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options2.get());

  std::unique_ptr<ServerContext> restarted(
      SetupServerContext(options2.release()));
  // Served from the persistent Cyclone cache even though shm started empty.
  TestGet(restarted->metadata_cache(), "persist", CacheInterface::kAvailable,
          "value");
}

// Regression test: page properties must survive a process restart.
//
// The property store shares the metadata cache's shm/Cyclone wiring, so it has
// the same failure mode: small property values used to live in shared memory
// only (FallbackCache) and were dropped on restart.  That data -- critical
// images/selectors, dom stats -- is beacon-derived, so unlike metadata it can't
// be recomputed locally; it only comes back once live traffic beacons again.
// The property store now writes through to the on-disk Cyclone cache.  We write
// a property, restart with a fresh (empty) shared-memory segment while leaving
// the disk cache in place, and confirm the property is still readable.  Under
// the old FallbackCache wiring the post-restart Read finds nothing.
//
// Note: like ShmMetadataPersistsAcrossRestart, the property store's L2 is the
// small-object-tier view, active at kSmallTierActiveFileCacheKb, so this
// exercises restart persistence through the small-tier view.
TEST_F(SystemCachesTest, PropertyCachePersistsAcrossRestart) {
  const char kPageUrl[] = "http://www.example.com/page.html";
  const char kOptionsHash[] = "hash";
  const char kCacheKeySuffix[] = "suffix";
  const char kPropertyName[] = "critical_images";
  const char kPropertyValue[] = "beacon-derived value";

  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_clean_size_kb(kSmallTierActiveFileCacheKb);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options_.get());

  {
    std::unique_ptr<ServerContext> server_context(
        SetupServerContext(options_.release()));
    // The property store gets its own shm/Cyclone write-through, separate from
    // the metadata cache's.
    EXPECT_STREQ(
        Pcache(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       SmallTierFileCacheWithStats()))),
        server_context->page_property_cache()->property_store()->Name());

    PropertyCache* pcache = server_context->page_property_cache();
    const PropertyCache::Cohort* cohort =
        pcache->GetCohort(RewriteDriver::kDomCohort);
    ASSERT_TRUE(cohort != nullptr);
    // Small enough to sit under the shm value cap -- exactly the case the old
    // FallbackCache kept in shared memory only.
    MockPropertyPage page(thread_system_.get(), pcache, kPageUrl, kOptionsHash,
                          kCacheKeySuffix);
    pcache->Read(&page);
    page.UpdateValue(cohort, kPropertyName, kPropertyValue);
    page.WriteCohort(cohort);
  }

  // Simulate a restart: shared memory comes back empty, but the on-disk Cyclone
  // cache at kCachePath is untouched.
  RestartPreservingDisk();

  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));
  std::unique_ptr<SystemRewriteOptions> options2(
      new SystemRewriteOptions(thread_system_.get()));
  options2->set_file_cache_path(kCachePath);
  // Same size, so the reopened volume keeps its geometry.
  options2->set_file_cache_clean_size_kb(kSmallTierActiveFileCacheKb);
  options2->set_use_shared_mem_locking(false);
  options2->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options2.get());

  std::unique_ptr<ServerContext> restarted(
      SetupServerContext(options2.release()));
  PropertyCache* pcache = restarted->page_property_cache();
  const PropertyCache::Cohort* cohort =
      pcache->GetCohort(RewriteDriver::kDomCohort);
  ASSERT_TRUE(cohort != nullptr);
  MockPropertyPage page(thread_system_.get(), pcache, kPageUrl, kOptionsHash,
                        kCacheKeySuffix);
  pcache->Read(&page);
  // Served from the persistent Cyclone cache even though shm started empty.
  EXPECT_TRUE(page.valid());
  PropertyValue* property = page.GetProperty(cohort, kPropertyName);
  ASSERT_TRUE(property != nullptr);
  EXPECT_TRUE(property->has_value());
  EXPECT_STREQ(kPropertyValue, property->value());
}

void SystemCachesExternalCacheTestBase::TestCacheShare() {
  if (SkipExternalCacheTests()) {
    return;
  }

  // Just share 3 clients for the same server (so we don't
  // need 2 servers for the test)

  std::vector<SystemRewriteOptions*> configs;
  for (int i = 0; i < 3; ++i) {
    SystemRewriteOptions* config = options_->NewOptions();
    config->set_file_cache_path(kCachePath);
    config->set_default_shared_memory_cache_kb(0);
    SetUpExternalCache(config);
    UseFastFileCache(config);
    system_caches_->RegisterConfig(config);
    configs.push_back(config);
  }

  system_caches_->RootInit();
  // pretend we fork here.
  system_caches_->ChildInit();

  std::vector<ServerContext*> servers;
  for (int i = 0; i < 3; ++i) {
    servers.push_back(SetupServerContext(configs[i]));
    EXPECT_STREQ(Compressed(AssembledAsyncCacheWithStats()),
                 servers[i]->metadata_cache()->Name());

    EXPECT_STREQ(Pcache(Compressed(AssembledBlockingCacheWithStats())),
                 servers[i]->page_property_cache()->property_store()->Name());
  }

  // Metadata + HTTP cache will end up shared. These keys reach the shared
  // memcached/redis servers, so they carry the per-process prefix like every
  // other server-backed key.
  GoogleString metadata_key = StrCat(SharedServerKeyPrefix(), "b");
  TestPut(servers[0]->metadata_cache(), metadata_key, "value");
  TestGet(servers[0]->metadata_cache(), metadata_key,
          CacheInterface::kAvailable, "value");
  TestGet(servers[1]->metadata_cache(), metadata_key,
          CacheInterface::kAvailable, "value");
  TestGet(servers[2]->metadata_cache(), metadata_key,
          CacheInterface::kAvailable, "value");

  GoogleString http_key = StrCat("http://b.org/", SharedServerKeyPrefix());
  TestHttpPut(servers[0]->http_cache(), http_key, "fragment", "value");
  TestHttpGet(servers[0]->http_cache(), http_key, "fragment",
              kFoundResult, "value");
  TestHttpGet(servers[1]->http_cache(), http_key, "fragment",
              kFoundResult, "value");
  TestHttpGet(servers[2]->http_cache(), http_key, "fragment",
              kFoundResult, "value");

  STLDeleteElements(&servers);
}

TEST_F(SystemCachesTest, CacheSettings) {
  // Make sure the cache path and hierarchy are set up correctly.
  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_clean_size_kb(1024);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(FileCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_STREQ(Pcache(Compressed(FileCacheWithStats())),
               server_context->page_property_cache()->property_store()->Name());

  CycloneCache* cache = dynamic_cast<CycloneCache*>(
      SkipWrappers(server_context->metadata_cache()));
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(1024 * 1024, cache->config().cache_size_bytes);
}

TEST_F(SystemCachesTest, LruCacheSettings) {
  // CycloneRamCacheKb -1 opts into the legacy coupling: Cyclone's RAM tier
  // is sized from lru_cache_kb_per_process. There is no separate
  // WriteThroughCache or LRUCache layer.
  options_->set_file_cache_path(kCachePath);
  options_->set_cyclone_ram_cache_kb(-1);
  options_->set_lru_cache_kb_per_process(1024);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());
  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));

  CycloneCache* cache = dynamic_cast<CycloneCache*>(
      SkipWrappers(server_context->metadata_cache()));
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(1024 * 1024, cache->config().ram_cache_size_bytes);
}

TEST_F(SystemCachesTest, RamTierDefaultsOff) {
  // By default (CycloneRamCacheKb 0) the RAM tier stays off even when
  // lru_cache_kb_per_process is set: reads come from the memory-mapped
  // volume, so a per-process RAM copy would only duplicate the OS page
  // cache.
  options_->set_file_cache_path(kCachePath);
  options_->set_lru_cache_kb_per_process(1024);
  options_->set_default_shared_memory_cache_kb(0);
  PrepareWithConfig(options_.get());
  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));

  CycloneCache* cache = dynamic_cast<CycloneCache*>(
      SkipWrappers(server_context->metadata_cache()));
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(0, cache->config().ram_cache_size_bytes);
}

TEST_F(SystemCachesTest, SmallTierCacheSettings) {
  // FileCacheSmallTierPercent must reach the Cyclone config.
  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_small_tier_percent(30);
  // Pin a cache size below the ~256 MB two-volume floor so the inactive-tier
  // assertion below is deterministic regardless of the product default.
  options_->set_file_cache_clean_size_kb(100 * 1024);  // 100 MB, below floor.
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  options_->set_default_shared_memory_cache_kb(0);
  SystemRewriteOptions* options = options_.get();
  PrepareWithConfig(options);

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  CycloneCache* cache = dynamic_cast<CycloneCache*>(
      system_caches_->GetCache(options)->cache_backend());
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(30, cache->config().small_tier_percent);
  // This cache is below the ~256 MB two-volume floor, so the tier itself stays
  // inactive and small-tier operations fall back to default routing inside
  // Cyclone even though the percent is set.
  EXPECT_FALSE(cache->small_tier_active());
}

TEST_F(SystemCachesTest, SmallTierPercentClampedHigh) {
  // There is no framework-level bounds validation on the directive, so
  // out-of-range values are clamped where the Cyclone config is built.
  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_small_tier_percent(200);  // Clamped to 50.
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  options_->set_default_shared_memory_cache_kb(0);
  SystemRewriteOptions* options = options_.get();
  PrepareWithConfig(options);

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  CycloneCache* cache = dynamic_cast<CycloneCache*>(
      system_caches_->GetCache(options)->cache_backend());
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(50, cache->config().small_tier_percent);
}

TEST_F(SystemCachesTest, SmallTierDisabledFallsBackToDefaultWiring) {
  // Negative values clamp to 0 == disabled: small_tier_file_cache() aliases
  // the default file cache, so the metadata cache composition reverts to the
  // plain "file_cache" stats label.
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_small_tier_percent(-7);  // Clamped to 0.
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  SystemRewriteOptions* options = options_.get();
  PrepareWithConfig(options);

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                       FileCacheWithStats())),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(
      Pcache(Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                     FileCacheWithStats()))),
      server_context->page_property_cache()->property_store()->Name());
  CycloneCache* cache = dynamic_cast<CycloneCache*>(
      system_caches_->GetCache(options)->cache_backend());
  ASSERT_TRUE(cache != nullptr);
  EXPECT_EQ(0, cache->config().small_tier_percent);
  EXPECT_FALSE(cache->small_tier_active());
}

// The reason the small tier exists: metadata and property-cache entries write
// through to Cyclone for restart-warmth, but when they share a volume with
// HTTP payloads, payload churn evicts them wholesale.  Size the cache so the
// small tier is ACTIVE, write metadata + a page property, churn HTTP payloads
// well past the default volume's capacity, and confirm the small entries are
// still served after a restart while the churned payloads were evicted.
//
// Sizing: the small volume floor is one 128 MB stripe (+64-byte header) and
// the default volume needs the same floor, so the fixture's
// kSmallTierActiveFileCacheKb (264 MB total) yields a ~128 MB small volume
// (10% of 264 MB is below the floor, so it gets the floor) and a ~136 MB
// default volume.  The volume files are created sparse, so the apparent
// 264 MB costs only what the churn actually writes (~200 MB).
TEST_F(SystemCachesTest, MetadataSurvivesPayloadChurn) {
  const char kPageUrl[] = "http://www.example.com/churn_page.html";
  const char kOptionsHash[] = "hash";
  const char kCacheKeySuffix[] = "suffix";
  const char kPropertyName[] = "critical_images";
  const char kPropertyValue[] = "beacon-derived value";
  const int kChurnEntries = 200;             // ~200 MB of payload churn,
  const int kChurnEntryBytes = 1024 * 1024;  // ~1.5x the default volume.

  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_file_cache_clean_size_kb(kSmallTierActiveFileCacheKb);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  SystemRewriteOptions* options = options_.get();
  PrepareWithConfig(options);

  GoogleString first_churn_url;
  {
    std::unique_ptr<ServerContext> server_context(
        SetupServerContext(options_.release()));
    // Metadata routes via the small tier...
    EXPECT_STREQ(
        Compressed(WriteThrough(Stats("shm_cache", "SharedMemCache<64>"),
                                SmallTierFileCacheWithStats())),
        server_context->metadata_cache()->Name());
    // ...and this cache is big enough that the tier is actually active
    // (physically separate volume), unlike the default-sized tests.
    CycloneCache* cyclone = dynamic_cast<CycloneCache*>(
        system_caches_->GetCache(options)->cache_backend());
    ASSERT_TRUE(cyclone != nullptr);
    ASSERT_TRUE(cyclone->small_tier_active());

    // The entries that must survive: a metadata entry and a page property.
    TestPut(server_context->metadata_cache(), "persist", "value");
    PropertyCache* pcache = server_context->page_property_cache();
    const PropertyCache::Cohort* cohort =
        pcache->GetCohort(RewriteDriver::kDomCohort);
    ASSERT_TRUE(cohort != nullptr);
    MockPropertyPage page(thread_system_.get(), pcache, kPageUrl, kOptionsHash,
                          kCacheKeySuffix);
    pcache->Read(&page);
    page.UpdateValue(cohort, kPropertyName, kPropertyValue);
    page.WriteCohort(cohort);

    // Churn: write far more (incompressible) HTTP payload than the default
    // volume can hold, forcing it to wrap and evict.  Reusing one payload
    // body across 200 URLs relies on Cyclone being key-addressed; under any
    // content-addressed/dedup store the identical bodies would collapse to
    // one entry and mask the wrap this test depends on.
    SimpleRandom random(new NullMutex);
    GoogleString payload = random.GenerateHighEntropyString(kChurnEntryBytes);
    for (int i = 0; i < kChurnEntries; ++i) {
      GoogleString url = StrCat("http://churn.example.com/payload_",
                                IntegerToString(i), ".bin");
      if (i == 0) {
        first_churn_url = url;
      }
      TestHttpPut(server_context->http_cache(), url, "fragment", payload);
    }
  }

  // Restart with an empty shared-memory segment: anything still readable now
  // comes from the on-disk volumes.  Same size and percent, so the volume
  // geometry guard keeps the existing files.
  RestartPreservingDisk();

  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));
  std::unique_ptr<SystemRewriteOptions> options2(
      new SystemRewriteOptions(thread_system_.get()));
  options2->set_file_cache_path(kCachePath);
  options2->set_file_cache_clean_size_kb(kSmallTierActiveFileCacheKb);
  options2->set_use_shared_mem_locking(false);
  options2->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options2.get());

  std::unique_ptr<ServerContext> restarted(
      SetupServerContext(options2.release()));

  // The churn really did overflow the default volume: its earliest payload
  // was evicted...
  TestHttpGet(restarted->http_cache(), first_churn_url, "fragment",
              kNotFoundResult, "");

  // ...but the metadata and property entries in the small volume survived.
  TestGet(restarted->metadata_cache(), "persist", CacheInterface::kAvailable,
          "value");
  PropertyCache* pcache = restarted->page_property_cache();
  const PropertyCache::Cohort* cohort =
      pcache->GetCohort(RewriteDriver::kDomCohort);
  ASSERT_TRUE(cohort != nullptr);
  MockPropertyPage page(thread_system_.get(), pcache, kPageUrl, kOptionsHash,
                        kCacheKeySuffix);
  pcache->Read(&page);
  EXPECT_TRUE(page.valid());
  PropertyValue* property = page.GetProperty(cohort, kPropertyName);
  ASSERT_TRUE(property != nullptr);
  EXPECT_TRUE(property->has_value());
  EXPECT_STREQ(kPropertyValue, property->value());
}

void SystemCachesExternalCacheTestBase::TestStatsStringMinimal() {
  if (SkipExternalCacheTests()) {
    return;
  }

  // The format is rather dependent on the implementation so we don't check
  // it, but we do care that it at least doesn't crash.
  GoogleString out;

  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  SetUpExternalCache(options_.get());
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));

  system_caches_->PrintCacheStats(
      static_cast<SystemCaches::StatFlags>(SystemCaches::kGlobalView |
                                           SystemCaches::kIncludeMemcached |
                                           SystemCaches::kIncludeRedis),
      &out);
}

TEST_F(SystemCachesTest, ShareIdenticalNoPurge) {
  options_->set_file_cache_path(kCachePath);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_EQ(path1, path2);
}

TEST_F(SystemCachesTest, ShareIdenticalPurge) {
  options_->set_file_cache_path(kCachePath);
  options_->set_enable_cache_purge(true);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  options2.set_enable_cache_purge(true);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_EQ(path1, path2);
}

TEST_F(SystemCachesTest, NoSharePurgeFlush) {
  options_->set_file_cache_path(kCachePath);
  options_->set_enable_cache_purge(true);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_NE(path1, path2);
}

TEST_F(SystemCachesTest, ShareIdenticalPurgeCustomPath) {
  options_->set_file_cache_path(kCachePath);
  options_->set_cache_flush_filename("f1");
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  options2.set_cache_flush_filename("f1");
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_EQ(path1, path2);
}

TEST_F(SystemCachesTest, NoShareVaryingPurgeCustomPath) {
  options_->set_file_cache_path(kCachePath);
  options_->set_cache_flush_filename("f1");
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  options2.set_cache_flush_filename("f2");
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_NE(path1, path2);
}

TEST_F(SystemCachesTest, ShareOnOff) {
  options_->set_file_cache_path(kCachePath);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  options2.set_enabled(RewriteOptions::kEnabledOff);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_EQ(path1, path2);
}

TEST_F(SystemCachesTest, ShareOnStandby) {
  options_->set_file_cache_path(kCachePath);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  options2.set_enabled(RewriteOptions::kEnabledStandby);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_EQ(path1, path2);
}

TEST_F(SystemCachesTest, NoShareOnUnplugged) {
  options_->set_file_cache_path("/a");
  options_->set_enabled(RewriteOptions::kEnabledUnplugged);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path("/b");
  options2.set_enabled(RewriteOptions::kEnabledUnplugged);
  options2.set_cache_flush_filename("f2");
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_EQ(path1, path2);  // All 'unplugged' caches are the same.
}

TEST_F(SystemCachesTest, ShareUnpluggedWithOtherMismatches) {
  options_->set_file_cache_path(kCachePath);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kCachePath);
  options2.set_enabled(RewriteOptions::kEnabledUnplugged);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_NE(path1, path2);
}

TEST_F(SystemCachesTest, FileCacheNoConflictTwoPaths) {
  options_->set_file_cache_path(kCachePath);
  SystemCachePath* path1 = system_caches_->GetCache(options_.get());
  SystemRewriteOptions options2(thread_system_.get());
  options2.set_file_cache_path(kAltCachePath);
  UseFastFileCache(&options2);
  SystemCachePath* path2 = system_caches_->GetCache(&options2);
  EXPECT_NE(path1, path2);
  EXPECT_EQ(0, message_handler()->MessagesOfType(kWarning));
}

// Several servers can use one FileCachePath with different sizes.  All of them
// then share a cache of the largest size that one of them sets, whatever the
// order they register in.
class SystemCachesSharedPathTest : public SystemCachesTest {
 protected:
  // All below the size at which a volume gets a second stripe, see
  // kFastFileCacheKb.
  static constexpr int64 kSmallKb = kFastFileCacheKb;
  static constexpr int64 kMediumKb = kFastFileCacheKb + 4 * 1024;
  static constexpr int64 kLargeKb = kFastFileCacheKb + 8 * 1024;

  // For MakeConfig: leaves the option at its default.
  static constexpr int kNotSet = -1;

  std::unique_ptr<SystemRewriteOptions> MakeConfig(StringPiece path,
                                                   int64 size_kb,
                                                   int small_tier_percent) {
    std::unique_ptr<SystemRewriteOptions> config(options_->NewOptions());
    config->set_file_cache_path(GoogleString(path));
    if (size_kb != kNotSet) {
      config->set_file_cache_clean_size_kb(size_kb);
    }
    if (small_tier_percent != kNotSet) {
      config->set_file_cache_small_tier_percent(small_tier_percent);
    }
    config->set_default_shared_memory_cache_kb(0);
    return config;
  }

  // Checks what the file cache that serves `config` was created with.
  void ExpectFileCache(SystemRewriteOptions* config, int64 size_kb,
                       int small_tier_percent) {
    CycloneCache* cache = system_caches_->GetCache(config)->cyclone_cache();
    ASSERT_TRUE(cache != nullptr);
    EXPECT_EQ(size_kb * 1024, cache->config().cache_size_bytes);
    EXPECT_EQ(small_tier_percent, cache->config().small_tier_percent);
  }

  int CountInLog(StringPiece text) {
    GoogleString log;
    StringWriter writer(&log);
    message_handler()->Dump(&writer);
    return CountSubstring(log, text);
  }

  // Part of every warning about one server that sets less than it gets, and of
  // the one about servers without a name.
  static constexpr char kRaised[] = "but the cache it shares";
  static constexpr char kRaisedUnnamed[] = "number of servers that set";
  static constexpr char kLate[] = "was not set up at server start";
};

TEST_F(SystemCachesSharedPathTest, LargestValuesWinInEveryOrder) {
  // The largest size and the largest percentage are on different servers.
  std::unique_ptr<SystemRewriteOptions> configs[] = {
      MakeConfig(kCachePath, kSmallKb, 5), MakeConfig(kCachePath, kLargeKb, 10),
      MakeConfig(kCachePath, kMediumKb, 30)};
  std::vector<int> order = {0, 1, 2};
  int rounds = 0;
  do {
    SCOPED_TRACE(StrCat("order ", order[0], order[1], order[2]));
    RestartPreservingDisk();
    for (int i : order) {
      system_caches_->RegisterConfig(configs[i].get(), StrCat("host", i));
    }
    system_caches_->RootInit();
    system_caches_->ChildInit();
    for (const auto& config : configs) {
      ExpectFileCache(config.get(), kLargeKb, 30);
    }
    // Each server is short of one of the values, or of both: one warning each.
    ++rounds;
    EXPECT_EQ(3 * rounds, CountInLog(kRaised));
    for (int i : order) {
      EXPECT_EQ(rounds, CountInLog(StrCat(": host", i, " sets ")));
    }
  } while (std::next_permutation(order.begin(), order.end()));
  EXPECT_EQ(6, rounds);
  // The options still say what each server was configured with.
  EXPECT_EQ(kSmallKb, configs[0]->file_cache_clean_size_kb());
  EXPECT_EQ(5, configs[0]->file_cache_small_tier_percent());
}

TEST_F(SystemCachesSharedPathTest, WarnsOncePerServerThatGetsMore) {
  auto small = MakeConfig(kCachePath, kSmallKb, 5);
  auto large = MakeConfig(kCachePath, kLargeKb, 10);
  auto also_large = MakeConfig(kCachePath, kLargeKb, 10);
  system_caches_->RegisterConfig(small.get(), "small.example");
  system_caches_->RegisterConfig(large.get(), "large.example");
  system_caches_->RegisterConfig(also_large.get(), "also-large.example");
  system_caches_->RootInit();
  EXPECT_EQ(1, CountInLog(kRaised));
  EXPECT_EQ(1, CountInLog(StrCat(
                   "FileCachePath ", kCachePath,
                   ": small.example sets FileCacheSizeKb ", kSmallKb,
                   " and FileCacheSmallTierPercent 5, but the cache it shares "
                   "with other servers uses the largest value set, "
                   "FileCacheSizeKb ",
                   kLargeKb, " and FileCacheSmallTierPercent 10.")));
}

// A value that a server sets beats the default of a server that does not, also
// when it is smaller, and for each of the two options on its own.
TEST_F(SystemCachesSharedPathTest, SetValueBeatsDefaultInBothOrders) {
  auto sets_size = MakeConfig(kCachePath, kSmallKb, kNotSet);
  auto sets_percent = MakeConfig(kCachePath, kNotSet, 5);
  ASSERT_GT(sets_percent->file_cache_clean_size_kb(), kSmallKb);
  ASSERT_GT(sets_size->file_cache_small_tier_percent(), 5);
  for (bool size_first : {true, false}) {
    SCOPED_TRACE(size_first);
    RestartPreservingDisk();
    system_caches_->RegisterConfig(
        size_first ? sets_size.get() : sets_percent.get(), "one");
    system_caches_->RegisterConfig(
        size_first ? sets_percent.get() : sets_size.get(), "two");
    system_caches_->RootInit();
    system_caches_->ChildInit();
    ExpectFileCache(sets_size.get(), kSmallKb, 5);
    ExpectFileCache(sets_percent.get(), kSmallKb, 5);
  }
  // A server that gets less than a default it did not set is not reported.
  EXPECT_EQ(0, CountInLog(kRaised));
}

// The usual setup: options at the top level, merged into every server.
TEST_F(SystemCachesSharedPathTest, InheritedValueCountsAsSet) {
  auto top_level = MakeConfig(kCachePath, kLargeKb, kNotSet);
  auto inherits = MakeConfig(kCachePath, kNotSet, kNotSet);
  auto overrides = MakeConfig(kCachePath, kSmallKb, kNotSet);
  std::unique_ptr<SystemRewriteOptions> servers[] = {
      std::unique_ptr<SystemRewriteOptions>(top_level->NewOptions()),
      std::unique_ptr<SystemRewriteOptions>(top_level->NewOptions())};
  servers[0]->Merge(*top_level);
  servers[0]->Merge(*inherits);
  servers[1]->Merge(*top_level);
  servers[1]->Merge(*overrides);
  EXPECT_TRUE(servers[0]->has_file_cache_clean_size_kb());
  EXPECT_FALSE(servers[0]->has_file_cache_small_tier_percent());
  system_caches_->RegisterConfig(servers[1].get(), "overrides.example");
  system_caches_->RegisterConfig(servers[0].get(), "inherits.example");
  system_caches_->RootInit();
  ExpectFileCache(servers[1].get(), kLargeKb, 10);
  EXPECT_EQ(1, CountInLog(kRaised));
  EXPECT_EQ(1, CountInLog(": overrides.example sets "));
}

TEST_F(SystemCachesSharedPathTest, SymlinkToTheDirectoryCountsAsTheDirectory) {
  const GoogleString link = StrCat(kAltCachePath, "link");
  std::filesystem::create_directory_symlink(kCachePath, link);
  auto direct = MakeConfig(kCachePath, kSmallKb, 10);
  auto linked = MakeConfig(link, kLargeKb, 10);
  system_caches_->RegisterConfig(direct.get());
  system_caches_->RegisterConfig(linked.get());
  system_caches_->RootInit();
  ExpectFileCache(direct.get(), kLargeKb, 10);
  ExpectFileCache(linked.get(), kLargeKb, 10);
}

// The size chosen for a directory still applies when the directory is created
// after RootInit().
TEST_F(SystemCachesSharedPathTest, DirectoryCreatedLaterKeepsItsSize) {
  const GoogleString path = StrCat(kCachePath, "later");
  auto small = MakeConfig(path, kSmallKb, 10);
  auto large = MakeConfig(path, kLargeKb, 10);
  system_caches_->RegisterConfig(small.get(), "small.example");
  system_caches_->RegisterConfig(large.get(), "large.example");
  system_caches_->RootInit();
  system_caches_->ChildInit();
  EXPECT_EQ(1, CountInLog(kRaised));

  std::filesystem::create_directories(path);
  auto purge = MakeConfig(path, kSmallKb, 10);
  purge->set_enable_cache_purge(true);
  ExpectFileCache(purge.get(), kLargeKb, 10);
}

TEST_F(SystemCachesSharedPathTest, OutOfRangePercentIsClampedBeforeComparing) {
  auto at_limit = MakeConfig(kCachePath, kSmallKb, 50);
  auto over_limit = MakeConfig(kCachePath, kSmallKb, 200);
  system_caches_->RegisterConfig(at_limit.get());
  system_caches_->RegisterConfig(over_limit.get());
  system_caches_->RootInit();
  ExpectFileCache(at_limit.get(), kSmallKb, 50);
  EXPECT_EQ(0, CountInLog(kRaisedUnnamed));
}

// Purge settings give a server its own SystemCachePath, but the volume files
// are in the same directory.
TEST_F(SystemCachesSharedPathTest, CachesInOneDirectoryGetOneSize) {
  auto flush = MakeConfig(kCachePath, kSmallKb, 10);
  auto purge = MakeConfig(kCachePath, kLargeKb, 10);
  purge->set_enable_cache_purge(true);
  // Another spelling of the directory (kCachePath ends in a slash).
  auto spelled = MakeConfig(StrCat(kCachePath, "."), kMediumKb, 10);
  system_caches_->RegisterConfig(flush.get());
  system_caches_->RegisterConfig(purge.get());
  system_caches_->RegisterConfig(spelled.get());
  system_caches_->RootInit();
  EXPECT_NE(system_caches_->GetCache(flush.get()),
            system_caches_->GetCache(purge.get()));
  EXPECT_NE(system_caches_->GetCache(flush.get()),
            system_caches_->GetCache(spelled.get()));
  ExpectFileCache(flush.get(), kLargeKb, 10);
  ExpectFileCache(purge.get(), kLargeKb, 10);
  ExpectFileCache(spelled.get(), kLargeKb, 10);
  // Servers without a name share one line.
  EXPECT_EQ(0, CountInLog(kRaised));
  EXPECT_EQ(1, CountInLog(kRaisedUnnamed));
  EXPECT_EQ(1, CountInLog("cache they share uses: 2."));
}

TEST_F(SystemCachesSharedPathTest, DifferentDirectoriesKeepTheirOwnSizes) {
  auto small = MakeConfig(kCachePath, kSmallKb, 5);
  auto large = MakeConfig(kAltCachePath, kLargeKb, 10);
  system_caches_->RegisterConfig(small.get());
  system_caches_->RegisterConfig(large.get());
  system_caches_->RootInit();
  ExpectFileCache(small.get(), kSmallKb, 5);
  ExpectFileCache(large.get(), kLargeKb, 10);
  EXPECT_EQ(0, CountInLog(kRaisedUnnamed));
  EXPECT_EQ(0, CountInLog(kLate));
}

// An unplugged server does not use its cache, so its size does not matter.
TEST_F(SystemCachesSharedPathTest, UnpluggedServerDoesNotCount) {
  auto unplugged = MakeConfig(kCachePath, kLargeKb, 30);
  unplugged->set_enabled(RewriteOptions::kEnabledUnplugged);
  auto small = MakeConfig(kCachePath, kSmallKb, 5);
  system_caches_->RegisterConfig(unplugged.get());
  system_caches_->RegisterConfig(small.get());
  system_caches_->RootInit();
  ExpectFileCache(small.get(), kSmallKb, 5);
  ExpectFileCache(unplugged.get(), kSmallKb, 5);
  EXPECT_EQ(0, CountInLog(kRaisedUnnamed));
}

// Setting up memcached looks up the file cache, for values that are too large
// for memcached.  That must not create the file cache before every size is
// known.  Nothing connects to the server before ChildInit().
TEST_F(SystemCachesSharedPathTest, MemcachedServerGetsTheSharedFileCache) {
  auto memcached = MakeConfig(kCachePath, kSmallKb, 10);
  ExternalClusterSpec cluster;
  cluster.servers.emplace_back("localhost", 11211);
  memcached->set_memcached_servers(cluster);
  auto large = MakeConfig(kCachePath, kLargeKb, 10);
  system_caches_->RegisterConfig(memcached.get());
  system_caches_->RegisterConfig(large.get());
  system_caches_->RootInit();
  EXPECT_EQ(system_caches_->GetCache(large.get()),
            system_caches_->GetCache(memcached.get()));
  ExpectFileCache(memcached.get(), kLargeKb, 10);
}

// Which old cache files a server start removes.
class SystemCachesOldFilesTest : public SystemCachesSharedPathTest {
 protected:
  static constexpr char kRemoved[] = "Removed old cache file ";

  // Starts with a cache of `size_kb`, stops, and returns its volume file.
  std::filesystem::path MakeVolume(int64 size_kb) {
    auto config = MakeConfig(kCachePath, size_kb, 0);
    system_caches_->RegisterConfig(config.get());
    system_caches_->RootInit();
    CycloneCache* cache =
        system_caches_->GetCache(config.get())->cyclone_cache();
    std::filesystem::path file;
    if (cache != nullptr) {
      const std::vector<std::filesystem::path> known = volumes_;
      for (const auto& entry :
           std::filesystem::directory_iterator(kCachePath)) {
        const bool is_volume =
            StringPiece(entry.path().filename().string())
                .starts_with("cyclone-");
        if (is_volume && std::find(known.begin(), known.end(), entry.path()) ==
                             known.end()) {
          file = entry.path();
          volumes_.push_back(file);
        }
      }
      cache->ShutDown();
    }
    RestartPreservingDisk();
    return file;
  }

  // The name the file would have in cache file format 9.
  static std::filesystem::path InFormat9(const std::filesystem::path& file) {
    const std::string name = file.filename().string();
    const size_t hash = name.rfind('-');
    return file.parent_path() / ("cyclone-9" + name.substr(hash));
  }

  static void MakeOld(const std::filesystem::path& file) {
    std::filesystem::last_write_time(
        file, std::filesystem::file_time_type::clock::now() -
                  std::chrono::hours(25));
  }

  // Starts with a cache of kLargeKb and leaves it running.
  void Start() {
    config_ = MakeConfig(kCachePath, kLargeKb, 0);
    system_caches_->RegisterConfig(config_.get());
    system_caches_->RootInit();
    ExpectFileCache(config_.get(), kLargeKb, 0);
  }

  std::unique_ptr<SystemRewriteOptions> config_;
  std::vector<std::filesystem::path> volumes_;
};

// Memcached and Redis have no files with a format in the name, so their keys
// have the same number: change the two together.
TEST_F(SystemCachesOldFilesTest, ExternalCachesHaveTheFormatOfTheFileCache) {
  const GoogleString name = MakeVolume(kLargeKb).filename().string();
  EXPECT_TRUE(StringPiece(name).starts_with(StrCat(
      "cyclone-",
      GoogleString(SystemCaches::kExternalCacheKeyPrefix).substr(1, 2), "-")))
      << name;
}

TEST_F(SystemCachesOldFilesTest, OtherFormatsAndOldUnusedFilesAreRemoved) {
  const std::filesystem::path written_today = MakeVolume(kSmallKb);
  const std::filesystem::path old = MakeVolume(kMediumKb);
  ASSERT_FALSE(written_today.empty());
  ASSERT_FALSE(old.empty());
  const std::filesystem::path other_format = InFormat9(written_today);
  std::filesystem::copy_file(written_today, other_format);
  const std::filesystem::path unrelated = StrCat(kCachePath, "/other-9.dat");
  std::filesystem::copy_file(written_today, unrelated);
  MakeOld(old);

  system_caches_->set_remove_old_cache_files(true);
  Start();
  EXPECT_FALSE(std::filesystem::exists(other_format));
  EXPECT_FALSE(std::filesystem::exists(old));
  // Perhaps another server's, which is not running at the moment.
  EXPECT_TRUE(std::filesystem::exists(written_today));
  EXPECT_TRUE(std::filesystem::exists(unrelated));
  EXPECT_EQ(2, CountInLog(kRemoved));
  EXPECT_EQ(1, CountInLog("another cache file format"));
  EXPECT_EQ(1, CountInLog("no server uses a cache of its size"));
}

TEST_F(SystemCachesOldFilesTest, NothingIsRemovedUnlessAskedFor) {
  const std::filesystem::path old = MakeVolume(kSmallKb);
  ASSERT_FALSE(old.empty());
  std::filesystem::copy_file(old, InFormat9(old));
  MakeOld(old);
  Start();
  EXPECT_TRUE(std::filesystem::exists(old));
  EXPECT_TRUE(std::filesystem::exists(InFormat9(old)));
  EXPECT_EQ(0, CountInLog(kRemoved));
}

TEST_F(SystemCachesOldFilesTest, APrivateDirectoryKeepsNoUnusedFile) {
  const std::filesystem::path written_today = MakeVolume(kSmallKb);
  ASSERT_FALSE(written_today.empty());
  system_caches_->AddPrivateCacheDirectory(kCachePath);
  Start();
  EXPECT_FALSE(std::filesystem::exists(written_today));
}

// Another server, or a worker that still runs after a reload.
TEST_F(SystemCachesOldFilesTest, AFileThatIsOpenIsKept) {
  const std::filesystem::path file = MakeVolume(kSmallKb);
  ASSERT_FALSE(file.empty());
  CycloneCache::Config config;
  config.cache_path = StrCat(kCachePath, "/cyclone.dat");
  config.cache_size_bytes = kSmallKb * 1024;
  CycloneCache other(config, factory()->statistics(), message_handler());
  ASSERT_TRUE(other.IsHealthy());
  MakeOld(file);
  system_caches_->AddPrivateCacheDirectory(kCachePath);
  Start();
  EXPECT_TRUE(std::filesystem::exists(file));
  EXPECT_EQ(0, CountInLog(kRemoved));
  other.ShutDown();
}

#ifndef _WIN32
// The cache that did not start could be the one a file belongs to.
TEST_F(SystemCachesOldFilesTest, UnusedFilesAreKeptWhenACacheDidNotStart) {
  const std::filesystem::path old = MakeVolume(kSmallKb);
  ASSERT_FALSE(old.empty());
  std::filesystem::copy_file(old, InFormat9(old));
  MakeOld(old);
  // The same directory by a name that leaves no room for a file name in it.
  GoogleString long_path = kCachePath;
  while (long_path.size() + 2 < PATH_MAX) {
    StrAppend(&long_path, "/.");
  }
  ASSERT_TRUE(std::filesystem::is_directory(long_path));
  auto fails = MakeConfig(long_path, kLargeKb, 0);
  fails->set_use_shared_mem_locking(false);
  system_caches_->RegisterConfig(fails.get());
  system_caches_->set_remove_old_cache_files(true);
  Start();
  ASSERT_TRUE(system_caches_->GetCache(fails.get())->cyclone_cache() ==
              nullptr);
  EXPECT_TRUE(std::filesystem::exists(old));
  // Files of another format are nobody's current file.
  EXPECT_FALSE(std::filesystem::exists(InFormat9(old)));
}
#endif

// The number of bytes has to fit in 63 bits.
TEST_F(SystemCachesSharedPathTest, OutOfRangeSizeIsReported) {
  constexpr int64 kMaxKb = SystemCachePath::FileCacheSize::kMaxSizeKb;
  auto negative = MakeConfig(kCachePath, -5, 0);
  // Not a directory: some filesystems would accept a file of this size.
  auto too_large = MakeConfig("/dev/null/cache", kMaxKb + 1, 0);
  system_caches_->RegisterConfig(negative.get());
  system_caches_->RegisterConfig(too_large.get());
  // Neither cache can start; the servers do, without a file cache.
  system_caches_->RootInit();
  EXPECT_EQ(1, CountInLog("FileCacheSizeKb -5 for FileCachePath"));
  EXPECT_EQ(1, CountInLog(StrCat("FileCacheSizeKb ", kMaxKb + 1, " for")));
  EXPECT_EQ(2, CountInLog("the file cache is off until the server is"));
}

TEST_F(SystemCachesSharedPathTest, CacheCreatedAfterRootInitIsReported) {
  auto small = MakeConfig(kCachePath, kSmallKb, 10);
  auto large = MakeConfig(kCachePath, kLargeKb, 10);
  system_caches_->RegisterConfig(small.get());
  system_caches_->RegisterConfig(large.get());
  system_caches_->RootInit();
  system_caches_->ChildInit();
  // Registered configurations find their caches.
  EXPECT_TRUE(system_caches_->GetLockManager(small.get()) != nullptr);
  ExpectFileCache(small.get(), kLargeKb, 10);
  EXPECT_EQ(0, CountInLog(kLate));

  // A directory RootInit() did not know: created with the config's own size.
  auto elsewhere = MakeConfig(kAltCachePath, kMediumKb, 10);
  ExpectFileCache(elsewhere.get(), kMediumKb, 10);
  EXPECT_EQ(1, CountInLog(kLate));
  // Reported when it is created, not on every use.
  ExpectFileCache(elsewhere.get(), kMediumKb, 10);
  EXPECT_EQ(1, CountInLog(kLate));

  // Another cache in a known directory joins the size chosen for it.
  auto purge = MakeConfig(kCachePath, kSmallKb, 10);
  purge->set_enable_cache_purge(true);
  ExpectFileCache(purge.get(), kLargeKb, 10);
  EXPECT_EQ(2, CountInLog(kLate));
}

// The cache listing carries each Cyclone cache file's sizes and wrap count as
// fields: on the whole-server listing every file, on a host's listing that
// host's own file.
TEST_F(SystemCachesTest, CacheListingCarriesTheCacheFileFields) {
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemCachePath* cache_path = server_context->cache_path();
  ASSERT_TRUE(cache_path != nullptr);
  const int64 configured =
      server_context->global_system_rewrite_options()
          ->file_cache_clean_size_kb() *
      1024;

  std::vector<CycloneCacheFileStats> own;
  system_caches_->CollectCachePathCycloneFileStats(cache_path, &own);
  ASSERT_EQ(1u, own.size());
  EXPECT_EQ(StrCat(kCachePath, "/cyclone.dat"), own[0].path);
  EXPECT_EQ(configured, own[0].stats.configured_size_bytes);
  EXPECT_EQ(0, own[0].stats.write_buffer_wraps);
  std::vector<CycloneCacheFileStats> all;
  system_caches_->CollectCycloneFileStats(&all);
  ASSERT_EQ(1u, all.size());
  EXPECT_EQ(own[0].path, all[0].path);
  std::vector<CycloneCacheFileStats> none;
  system_caches_->CollectCachePathCycloneFileStats(nullptr, &none);
  EXPECT_TRUE(none.empty());

  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  for (bool is_global : {true, false}) {
    StringAsyncFetch fetch(request_context);
    QueryParams no_params;
    server_context->admin_site()->PrintCaches(
        is_global, AdminSite::kPageSpeedAdmin, GoogleUrl(), no_params,
        server_context->global_system_rewrite_options(), cache_path, &fetch,
        system_caches_.get(), server_context->filesystem_metadata_cache(),
        server_context->http_cache(), server_context->metadata_cache(),
        server_context->page_property_cache(), server_context,
        false /* public_admin_access */, false /* request_is_local */);
    ASSERT_TRUE(fetch.done());
    const GoogleString& body = fetch.buffer();
    EXPECT_THAT(body, ::testing::HasSubstr(StrCat(
                          "\"cache_files\":[{\"path\":\"", kCachePath,
                          "/cyclone.dat\",\"configured_size_bytes\":",
                          Integer64ToString(configured))))
        << "global=" << is_global;
    EXPECT_THAT(body, ::testing::HasSubstr(",\"reported_size_bytes\":"));
    EXPECT_THAT(body, ::testing::HasSubstr(
                          ",\"write_buffer_wraps\":0,\"current_entries\":"));
    // The text block the listing printed before is still there.
    EXPECT_THAT(body, ::testing::HasSubstr("Write buffer wraps: 0"));
  }
}

// A public console's cache listing names each cache file by its last path
// component only, in the file fields and in the status text alike.
TEST_F(SystemCachesTest, PublicCacheListingShortensTheCacheFilePaths) {
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemCachePath* cache_path = server_context->cache_path();
  ASSERT_TRUE(cache_path != nullptr);
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  for (bool is_global : {true, false}) {
    StringAsyncFetch fetch(request_context);
    QueryParams no_params;
    server_context->admin_site()->PrintCaches(
        is_global, AdminSite::kPageSpeedAdmin, GoogleUrl(), no_params,
        server_context->global_system_rewrite_options(), cache_path, &fetch,
        system_caches_.get(), server_context->filesystem_metadata_cache(),
        server_context->http_cache(), server_context->metadata_cache(),
        server_context->page_property_cache(), server_context,
        true /* public_admin_access */, false /* request_is_local */);
    ASSERT_TRUE(fetch.done());
    const GoogleString& body = fetch.buffer();
    EXPECT_THAT(
        body, ::testing::HasSubstr("\"cache_files\":[{\"path\":\"\xE2\x80\xA6/"
                                   "cyclone.dat\",\"configured_size_bytes\":"))
        << "global=" << is_global;
    EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr(kCachePath)))
        << "global=" << is_global << ": " << body;
  }
}

TEST_F(SystemCachesTest, PurgeUrl) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemRewriteOptions* options =
      server_context->global_system_rewrite_options();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  StringAsyncFetch fetch(request_context);

  // Invalidate kUrl1 but leave kUrl2 intact.
  AdminSite* admin_site = server_context->admin_site();
  admin_site->PurgeHandler(kUrl1, server_context->cache_path(), &fetch);
  ASSERT_TRUE(fetch.done());
  ASSERT_TRUE(fetch.success());
  server_context->FlushCacheIfNecessary();

  // Make sure we can no longer fetch kUrl1, but we can still fetch kUrl2.
  ResponseHeaders headers;
  HTTPValue value;
  EXPECT_EQ(kNotFoundResult, HttpBlockingFindWithOptions(
                                 options, kUrl1, server_context->http_cache(),
                                 &value, &headers));
  EXPECT_EQ(kFoundResult, HttpBlockingFindWithOptions(
                              options, kUrl2, server_context->http_cache(),
                              &value, &headers));

  // Now set the global invalidation timestamp, and kUrl2 will now be invalid
  // as well.
  AdvanceTimeMs(1);
  fetch.Reset();
  admin_site->PurgeHandler("http://example.com/*", server_context->cache_path(),
                           &fetch);
  server_context->FlushCacheIfNecessary();
  AdvanceTimeMs(1);
  EXPECT_EQ(kNotFoundResult, HttpBlockingFindWithOptions(
                                 options, kUrl2, server_context->http_cache(),
                                 &value, &headers));
}

// The whole-server console looks up a URL of another site, whose cache path is
// its own.  That path was flushed before this process started, and the request
// for the console has made the process read the purges of the console's path.
TEST_F(SystemCachesTest, ALookupKnowsOfAPurgeBeforeTheSiteHasARequest) {
  std::unique_ptr<SystemRewriteOptions> other_options(options_->Clone());
  other_options->set_file_cache_path(kAltCachePath);
  other_options->set_enable_cache_purge(true);
  const GoogleString flush_file =
      FlushFile(other_options->cache_flush_settings());
  ASSERT_TRUE(file_system()->WriteFile(flush_file.c_str(), "",
                                       message_handler()));
  const int64 flush_ms =
      timer()->NowMs() / Timer::kSecondMs * Timer::kSecondMs;
  AdvanceTimeMs(Timer::kMinuteMs);

  options_->set_file_cache_path(kCachePath);
  options_->set_enable_cache_purge(true);
  system_caches_->RegisterConfig(other_options.get());
  PrepareWithConfig(options_.get());
  std::unique_ptr<SystemServerContext> serving(
      SetupServerContext(options_.release(), "a.example.com"));
  serving->PostInitHook();
  // The context goes before the cache paths, which the factory outlives.
  struct Factory : RewriteDriverFactory {
    using RewriteDriverFactory::TerminateServerContext;
  };
  auto terminate = [this](SystemServerContext* context) {
    (factory()->*(&Factory::TerminateServerContext))(context);
    delete context;
  };
  std::unique_ptr<SystemServerContext, decltype(terminate)> other(
      SetupServerContext(other_options.release(), "b.example.com"), terminate);
  factory()->InitServerContext(other.get());
  SystemServerContext::ConfiguredSite site;
  site.names.primary = "b.example.com";
  site.ports = {80};
  other->AddConfiguredSite(site);

  serving->FlushCacheIfNecessary();
  ASSERT_FALSE(other->global_options()->has_cache_invalidation_timestamp_ms());

  const GoogleUrl gurl(
      "http://a.example.com/pagespeed_global_admin/cache"
      "?url=http%3A%2F%2Fb.example.com%2Fa.css");
  QueryParams params;
  params.ParseFromUrl(gurl);
  StringAsyncFetch fetch(RequestContextPtr(
      RequestContext::NewTestRequestContext(thread_system_.get())));
  serving->admin_site()->PrintCaches(
      true /* is_global */, AdminSite::kPageSpeedAdmin, gurl, params,
      serving->global_system_rewrite_options(), serving->cache_path(), &fetch,
      system_caches_.get(), serving->filesystem_metadata_cache(),
      serving->http_cache(), serving->metadata_cache(),
      serving->page_property_cache(), serving.get(),
      false /* public_admin_access */, false /* request_is_local */);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_TRUE(fetch.done());
  EXPECT_THAT(fetch.buffer(), ::testing::HasSubstr("Metadata cache key:"));
  ASSERT_TRUE(other->global_options()->has_cache_invalidation_timestamp_ms());
  EXPECT_EQ(flush_ms, other->global_options()->cache_invalidation_timestamp());
}

// An evicted purge record raises the time before which the whole cache counts
// as purged.  Purges of single URLs do that only where a purge of the whole
// cache is allowed.
TEST_F(SystemCachesTest, SingleUrlPurgesDoNotEmptyACacheThatMayNotBeEmptied) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemRewriteOptions* site = server_context->global_system_rewrite_options();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  // Purges `count` other URLs with the purge method; returns the last status.
  int number = 0;
  GoogleString last_answer;
  auto purge = [&](int count, const RewriteOptions* directory) {
    int status = 0;
    for (int i = 0; i < count; ++i) {
      AdvanceTimeMs(1);
      StringAsyncFetch fetch(request_context);
      server_context->PurgeMethodRequest(
          StrCat("http://example.com/", GoogleString(900, 'x'),
                 IntegerToString(++number)),
          directory, &fetch);
      EXPECT_TRUE(fetch.done());
      status = fetch.response_headers()->status_code();
      last_answer = fetch.buffer();
    }
    server_context->FlushCacheIfNecessary();
    return status;
  };
  auto stored = [&] {
    ResponseHeaders headers;
    HTTPValue value;
    return HttpBlockingFindWithOptions(site, kUrl1,
                                       server_context->http_cache(), &value,
                                       &headers) == kFoundResult;
  };
  const int more_than_fit = RewriteOptions::kCachePurgeBytes / 900 + 2;

  site->ClearSignatureForTesting();
  site->set_block_purges(kBlockPurgeWhole);
  EXPECT_EQ(HttpStatus::kOK, purge(1, nullptr));
  EXPECT_EQ(HttpStatus::kUnavailable, purge(more_than_fit, nullptr));
  EXPECT_THAT(last_answer, ::testing::HasSubstr("\"success\":false"));
  EXPECT_THAT(last_answer, ::testing::HasSubstr("cache.flush"));
  EXPECT_TRUE(stored());

  // A directory opens the method for its own URLs, and no more than that.
  site->set_block_purges(kBlockPurgeMethod | kBlockPurgeWhole);
  std::unique_ptr<RewriteOptions> directory(site->Clone());
  SystemRewriteOptions::DynamicCast(directory.get())->set_block_purges(0);
  EXPECT_EQ(HttpStatus::kUnavailable, purge(1, directory.get()));
  EXPECT_TRUE(stored());

  // Without the setting the oldest record makes room, as before.
  site->set_block_purges(0);
  EXPECT_EQ(HttpStatus::kOK, purge(1, nullptr));
  EXPECT_FALSE(stored());
}

// Touching cache.flush empties the cache with EnableCachePurge on too, unless
// that file holds the purge record.
TEST_F(SystemCachesTest, TouchingTheFlushFileWithPurgingOn) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemRewriteOptions* options =
      server_context->global_system_rewrite_options();
  const GoogleString flush_file = server_context->cache_path()->flush_file();
  EXPECT_TRUE(strings::EndsWith(flush_file, "/cache.flush")) << flush_file;
  ResponseHeaders headers;
  HTTPValue value;
  server_context->FlushCacheIfNecessary();
  EXPECT_EQ(kFoundResult, HttpBlockingFindWithOptions(
                              options, kUrl1, server_context->http_cache(),
                              &value, &headers));

  ASSERT_TRUE(factory()->file_system()->WriteFile(flush_file.c_str(), "",
                                                  message_handler()));
  AdvanceTimeMs(6 * Timer::kSecondMs);
  server_context->FlushCacheIfNecessary();
  EXPECT_EQ(kNotFoundResult, HttpBlockingFindWithOptions(
                                 options, kUrl1, server_context->http_cache(),
                                 &value, &headers));
}

TEST_F(SystemCachesTest, ThePurgeRecordIsNeverAFlushFile) {
  options_->set_enable_cache_purge(true);
  options_->set_cache_flush_filename("cache.flush");
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  EXPECT_EQ("", server_context->cache_path()->flush_file());
  SystemRewriteOptions* options =
      server_context->global_system_rewrite_options();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  StringAsyncFetch fetch(request_context);
  server_context->admin_site()->PurgeHandler(
      kUrl1, server_context->cache_path(), &fetch);
  ASSERT_TRUE(fetch.success());
  AdvanceTimeMs(6 * Timer::kSecondMs);
  server_context->FlushCacheIfNecessary();
  ResponseHeaders headers;
  HTTPValue value;
  EXPECT_EQ(kNotFoundResult, HttpBlockingFindWithOptions(
                                 options, kUrl1, server_context->http_cache(),
                                 &value, &headers));
  EXPECT_EQ(kFoundResult, HttpBlockingFindWithOptions(
                              options, kUrl2, server_context->http_cache(),
                              &value, &headers));
}

// Records the admin purges it is given and answers with `outcome`.
class RecordingPurgeObserver : public DaemonHtmlPurgeObserver {
 public:
  explicit RecordingPurgeObserver(DaemonHtmlPurgeOutcome outcome)
      : outcome_(outcome) {}
  void OnAdminPurge(StringPiece url, bool global, int64 now_ms,
                    Done done) override {
    urls.emplace_back(url.data(), url.size());
    globals.push_back(global);
    done(outcome_, outcome_ == DaemonHtmlPurgeOutcome::kFailed
                       ? GoogleString("observer refused")
                       : GoogleString());
  }

  std::vector<GoogleString> urls;
  std::vector<bool> globals;

 private:
  DaemonHtmlPurgeOutcome outcome_;
};

TEST_F(SystemCachesTest, PurgeUrlAddsTheNormalisedForm) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemRewriteOptions* options =
      server_context->global_system_rewrite_options();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  StringAsyncFetch fetch(request_context);
  const int64 before_ms = timer()->NowMs() - 1;
  server_context->admin_site()->PurgeHandler(
      "http://EXAMPLE.com:80/b.css", server_context->cache_path(), &fetch);
  ASSERT_TRUE(fetch.done());
  EXPECT_THAT(fetch.buffer(), ::testing::HasSubstr("\"success\":true"));
  server_context->FlushCacheIfNecessary();
  EXPECT_FALSE(
      options->IsUrlCacheValid("http://EXAMPLE.com:80/b.css", before_ms, true));
  EXPECT_FALSE(
      options->IsUrlCacheValid("http://example.com/b.css", before_ms, true));
  EXPECT_TRUE(
      options->IsUrlCacheValid("http://example.com/c.css", before_ms, true));
}

TEST_F(SystemCachesTest, PurgeReachesEveryObserverAndFailsWithOne) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  RecordingPurgeObserver good(DaemonHtmlPurgeOutcome::kCleared);
  RecordingPurgeObserver bad(DaemonHtmlPurgeOutcome::kFailed);
  SystemCachePath* cache_path = server_context->cache_path();
  cache_path->AddPurgeObserver(&good);

  StringAsyncFetch url_fetch(request_context);
  server_context->admin_site()->PurgeHandler(kUrl1, cache_path, &url_fetch);
  ASSERT_TRUE(url_fetch.done());
  EXPECT_THAT(url_fetch.buffer(), ::testing::HasSubstr("\"success\":true"));
  ASSERT_EQ(1u, good.urls.size());
  EXPECT_EQ(kUrl1, good.urls[0]);
  EXPECT_FALSE(good.globals[0]);

  cache_path->AddPurgeObserver(&bad);
  StringAsyncFetch global_fetch(request_context);
  server_context->admin_site()->PurgeHandler("http://example.com/*", cache_path,
                                             &global_fetch);
  ASSERT_TRUE(global_fetch.done());
  EXPECT_THAT(global_fetch.buffer(), ::testing::HasSubstr("\"success\":false"));
  EXPECT_THAT(global_fetch.buffer(), ::testing::HasSubstr("observer refused"));
  ASSERT_EQ(2u, good.urls.size());
  EXPECT_TRUE(good.globals[1]);
  ASSERT_EQ(1u, bad.urls.size());
  EXPECT_TRUE(bad.globals[0]);

  cache_path->RemovePurgeObserver(&good);
  cache_path->RemovePurgeObserver(&bad);
  EXPECT_TRUE(cache_path->purge_observers().empty());
}

// A purge target ending in '*' is a purge of the whole cache, whatever comes
// before the star: observers hear each one as global.  Only a target without
// a trailing star is a single-URL purge.
TEST_F(SystemCachesTest, PurgeTargetEndingInStarIsGlobal) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  RecordingPurgeObserver observer(DaemonHtmlPurgeOutcome::kCleared);
  SystemCachePath* cache_path = server_context->cache_path();
  cache_path->AddPurgeObserver(&observer);

  const char* const kTargets[] = {"*", "https://example.com/*",
                                  "https://example.com/a*",
                                  "https://example.com/a.css"};
  for (const char* target : kTargets) {
    StringAsyncFetch fetch(request_context);
    server_context->admin_site()->PurgeHandler(target, cache_path, &fetch);
    ASSERT_TRUE(fetch.done()) << target;
    EXPECT_THAT(fetch.buffer(), ::testing::HasSubstr("\"success\":true"))
        << target;
  }
  ASSERT_EQ(4u, observer.globals.size());
  EXPECT_TRUE(observer.globals[0]);
  EXPECT_TRUE(observer.globals[1]);
  EXPECT_TRUE(observer.globals[2]);
  EXPECT_FALSE(observer.globals[3]);

  cache_path->RemovePurgeObserver(&observer);
}

// The purge answer says what was done: the purge-set write ("rewrite"),
// the strongest report of the HTML cache engines on the path
// ("optimizer_cache"), and whose cache path the URL's host is on.
TEST_F(SystemCachesTest, PurgeAnswerSaysWhatWasDone) {
  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  SystemCachePath* cache_path = server_context->cache_path();
  auto purge = [&](StringPiece url) {
    StringAsyncFetch fetch(request_context);
    server_context->admin_site()->PurgeHandler(url, cache_path, &fetch,
                                               system_caches_.get());
    EXPECT_TRUE(fetch.done()) << url;
    return fetch.buffer();
  };

  // No engine on the path.
  EXPECT_EQ(
      "{\"success\":true,\"message\":\"Purge successful\","
      "\"rewrite\":\"cleared\",\"optimizer_cache\":\"not_cleared\","
      "\"cache_path\":\"unknown\"}",
      purge(kUrl1));

  using O = DaemonHtmlPurgeOutcome;
  struct Case {
    std::vector<O> reports;
    const char* expected;
  };
  const Case kCases[] = {
      {{O::kNotCleared}, "not_cleared"},
      {{O::kNotCleared, O::kNoneStored}, "none_stored"},
      {{O::kNoneStored, O::kCleared, O::kNotCleared}, "cleared"},
      {{O::kCleared, O::kFailed, O::kNoneStored}, "failed"},
  };
  for (const Case& c : kCases) {
    std::vector<std::unique_ptr<RecordingPurgeObserver>> observers;
    for (O report : c.reports) {
      observers.push_back(std::make_unique<RecordingPurgeObserver>(report));
      cache_path->AddPurgeObserver(observers.back().get());
    }
    for (const char* target : {kUrl1, "http://example.com/*"}) {
      const GoogleString body = purge(target);
      EXPECT_THAT(body, ::testing::HasSubstr(StrCat(
                            "\"optimizer_cache\":\"", c.expected, "\"")))
          << target;
      EXPECT_THAT(body, ::testing::HasSubstr("\"rewrite\":\"cleared\""));
      const bool failed = StringPiece(c.expected) == "failed";
      EXPECT_THAT(body, ::testing::HasSubstr(failed ? "\"success\":false"
                                                    : "\"success\":true"))
          << target;
      if (failed) {
        EXPECT_THAT(body, ::testing::HasSubstr("observer refused"));
      }
    }
    for (const auto& observer : observers) {
      cache_path->RemovePurgeObserver(observer.get());
    }
  }
}

// A purge-set write that fails says so, whatever the engines did.
TEST_F(SystemCachesTest, PurgeAnswerSaysTheRewriteCacheFailed) {
  options_->set_enable_cache_purge(false);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  SystemCachePath* cache_path = server_context->cache_path();
  RecordingPurgeObserver observer(DaemonHtmlPurgeOutcome::kCleared);
  cache_path->AddPurgeObserver(&observer);
  StringAsyncFetch fetch(request_context);
  server_context->admin_site()->PurgeHandler(kUrl1, cache_path, &fetch);
  ASSERT_TRUE(fetch.done());
  EXPECT_THAT(fetch.buffer(), ::testing::HasSubstr("\"success\":false"));
  EXPECT_THAT(fetch.buffer(), ::testing::HasSubstr("\"rewrite\":\"failed\""));
  EXPECT_THAT(fetch.buffer(),
              ::testing::HasSubstr("\"optimizer_cache\":\"cleared\""));
  cache_path->RemovePurgeObserver(&observer);
}

// A sender of the PURGE method looks at the status, the console at the answer.
TEST_F(SystemCachesTest, APurgeThatIsNotRecordedIsNoSuccess) {
  // Changes what is written before it is read back, every time.
  class SpoilWrites {
   public:
    explicit SpoilWrites(MemFileSystem* files) : files_(files) { Arm(); }
    ~SpoilWrites() { files_->set_write_callback(nullptr); }
    void Spoil(const GoogleString& name) {
      NullMessageHandler handler;
      EXPECT_TRUE(files_->WriteFile(name.c_str(), "spoiled", &handler));
      Arm();
    }

   private:
    void Arm() {
      files_->set_write_callback(NewCallback(this, &SpoilWrites::Spoil));
    }
    MemFileSystem* files_;
  };

  options_->set_enable_cache_purge(true);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  server_context->PostInitHook();
  SystemCachePath* cache_path = server_context->cache_path();
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  for (const char* target : {kUrl1, "http://example.com/*"}) {
    SCOPED_TRACE(target);
    StringAsyncFetch good(request_context);
    server_context->PurgeMethodRequest(target, nullptr, &good);
    ASSERT_TRUE(good.done());
    EXPECT_EQ(HttpStatus::kOK, good.response_headers()->status_code());

    SpoilWrites spoil(file_system());
    StringAsyncFetch method(request_context);
    server_context->PurgeMethodRequest(target, nullptr, &method);
    ASSERT_TRUE(method.done());
    EXPECT_EQ(HttpStatus::kUnavailable,
              method.response_headers()->status_code());
    EXPECT_THAT(method.buffer(), ::testing::HasSubstr("\"success\":false"));
    EXPECT_THAT(method.buffer(), ::testing::HasSubstr("could not be written"));

    StringAsyncFetch console(request_context);
    server_context->admin_site()->PurgeHandler(target, cache_path, &console);
    ASSERT_TRUE(console.done());
    EXPECT_EQ(HttpStatus::kOK, console.response_headers()->status_code());
    EXPECT_THAT(console.buffer(), ::testing::HasSubstr("\"success\":false"));
  }

  // The same when the HTML cache could not do it.
  RecordingPurgeObserver observer(DaemonHtmlPurgeOutcome::kFailed);
  cache_path->AddPurgeObserver(&observer);
  StringAsyncFetch fetch(request_context);
  server_context->PurgeMethodRequest(kUrl1, nullptr, &fetch);
  ASSERT_TRUE(fetch.done());
  EXPECT_EQ(HttpStatus::kUnavailable, fetch.response_headers()->status_code());
  cache_path->RemovePurgeObserver(&observer);
}

// "cache_path" is decided by exact server names: a name of a server on the
// answering path is "this", one on another path "other", anything else
// "unknown".
TEST_F(SystemCachesTest, PurgeAnswerSaysWhoseCachePath) {
  SystemRewriteOptions* here = options_->NewOptions();
  here->set_file_cache_path(kCachePath);
  here->set_enable_cache_purge(true);
  SystemRewriteOptions* there = options_->NewOptions();
  there->set_file_cache_path(kAltCachePath);
  there->set_enable_cache_purge(true);
  system_caches_->RegisterConfig(here);
  system_caches_->RegisterConfig(there);
  system_caches_->RootInit();
  system_caches_->ChildInit();
  std::unique_ptr<SystemServerContext> a(
      SetupServerContext(here, "a.example", 0));
  std::unique_ptr<SystemServerContext> b(
      SetupServerContext(there, "b.example", 8080));
  a->PostInitHook();
  SystemCachePath* cache_path = a->cache_path();
  ASSERT_NE(cache_path, b->cache_path());
  RequestContextPtr request_context(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  auto cache_path_of = [&](StringPiece url, SystemCaches* caches) {
    StringAsyncFetch fetch(request_context);
    a->admin_site()->PurgeHandler(url, cache_path, &fetch, caches);
    EXPECT_TRUE(fetch.done()) << url;
    EXPECT_THAT(fetch.buffer(), ::testing::HasSubstr("\"success\":true"))
        << url;
    const GoogleString& body = fetch.buffer();
    const size_t at = body.find("\"cache_path\":\"");
    if (at == GoogleString::npos) return GoogleString("(none)");
    const size_t start = at + strlen("\"cache_path\":\"");
    return body.substr(start, body.find('"', start) - start);
  };
  SystemCaches* caches = system_caches_.get();
  EXPECT_EQ("this", cache_path_of("http://a.example/x.css", caches));
  // Without case and without a port.
  EXPECT_EQ("this", cache_path_of("http://A.Example:8080/x.css", caches));
  EXPECT_EQ("this", cache_path_of("https://a.example/*", caches));
  EXPECT_EQ("other", cache_path_of("http://b.example/x.css", caches));
  EXPECT_EQ("other", cache_path_of("http://b.example:8080/x.css", caches));
  // An alias, a host no server lists, a target with no host.
  EXPECT_EQ("unknown", cache_path_of("http://www.a.example/x.css", caches));
  EXPECT_EQ("unknown", cache_path_of("http://c.example/x.css", caches));
  EXPECT_EQ("unknown", cache_path_of("*", caches));
  // Without the caches object only the answering path is known.
  EXPECT_EQ("this", cache_path_of("http://a.example/x.css", nullptr));
  EXPECT_EQ("unknown", cache_path_of("http://b.example/x.css", nullptr));
}

TEST_F(SystemCachesTest, InvalidateWithPurgeDisabled) {
  options_->set_enable_cache_purge(false);
  SystemServerContext* server_context = PopulateCacheForPurgeTest();
  SystemRewriteOptions* options =
      server_context->global_system_rewrite_options();

  // touch cache.flush
  file_system()->WriteFile(StrCat(kCachePath, "cache.flush").c_str(), "",
                           message_handler());
  AdvanceTimeMs(1000);
  server_context->FlushCacheIfNecessary();

  // Make sure both kUrl1 and kUrl2 are invalidated from touching the file.
  ResponseHeaders headers;
  HTTPValue value;
  EXPECT_EQ(kNotFoundResult, HttpBlockingFindWithOptions(
                                 options, kUrl1, server_context->http_cache(),
                                 &value, &headers));
  EXPECT_EQ(kNotFoundResult, HttpBlockingFindWithOptions(
                                 options, kUrl2, server_context->http_cache(),
                                 &value, &headers));
}

TEST_F(SystemCachesTest, PrintCachePathStatsReportsOwnCacheOnly) {
  PopulateCacheForPurgeTest();
  SystemCachePath* cache_path = system_server_context_->cache_path();
  ASSERT_TRUE(cache_path != nullptr);
  GoogleString out;
  system_caches_->PrintCachePathStats(cache_path, &out);
  EXPECT_THAT(out, ::testing::HasSubstr("Cyclone cache"));
  EXPECT_THAT(out, ::testing::HasSubstr("statistics"));

  GoogleString empty;
  system_caches_->PrintCachePathStats(nullptr, &empty);
  EXPECT_TRUE(empty.empty());
}

TEST_F(SystemCachesTest, BrokenShmFallbackToThreadSafe) {
  // When shared memory fails, ThreadSafeLockManager is used as a fallback.
  BreakShm();
  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(true);
  options_->set_lru_cache_kb_per_process(100);
  PrepareWithConfig(options_.get());
  NamedLockManager* named_locks =
      system_caches_->GetLockManager(options_.get());
  // Falls back to ThreadSafeLockManager for single-process locking.
  EXPECT_TRUE(named_locks != nullptr);
  EXPECT_TRUE(dynamic_cast<ThreadSafeLockManager*>(named_locks) != nullptr);
}

TEST_F(SystemCachesTest, BrokenShmFallbackShmAndLru) {
  BreakShm();
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // We don't use the LRU when shm cache is on.
  EXPECT_STREQ(Compressed(FileCacheWithStats()),
               server_context->metadata_cache()->Name());
  // HTTP cache is unaffected.
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
}

TEST_F(SystemCachesTest, BrokenShmFallbackShmAndNoLru) {
  BreakShm();
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // We don't use the LRU when shm cache is on.
  EXPECT_STREQ(Compressed(FileCacheWithStats()),
               server_context->metadata_cache()->Name());
  // HTTP cache is unaffected.
  EXPECT_STREQ(HttpCache(FileCacheWithStats()),
               server_context->http_cache()->Name());
}

void SystemCachesExternalCacheTestBase::TestBrokenShmFallbackCacheLruShm() {
  if (SkipExternalCacheTests()) {
    return;
  }

  BreakShm();
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(100);
  SetUpExternalCache(options_.get());
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  // For metadata, we fallback to external cache behind shmcache.
  EXPECT_STREQ(Compressed(AssembledAsyncCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(AssembledAsyncCacheWithStats()),
               server_context->http_cache()->Name());
  EXPECT_STREQ(Pcache(Compressed(AssembledBlockingCacheWithStats())),
               server_context->page_property_cache()->property_store()->Name());
}

void SystemCachesExternalCacheTestBase::TestBrokenShmFallbackCacheShmNoLru() {
  if (SkipExternalCacheTests()) {
    return;
  }

  BreakShm();
  GoogleString error_msg;
  EXPECT_TRUE(system_caches_->CreateShmMetadataCache(
      kCachePath, kUsableMetadataCacheSize, &error_msg));

  options_->set_file_cache_path(kCachePath);
  options_->set_use_shared_mem_locking(false);
  options_->set_lru_cache_kb_per_process(0);
  SetUpExternalCache(options_.get());
  PrepareWithConfig(options_.get());

  std::unique_ptr<ServerContext> server_context(
      SetupServerContext(options_.release()));
  EXPECT_STREQ(Compressed(AssembledAsyncCacheWithStats()),
               server_context->metadata_cache()->Name());
  EXPECT_STREQ(HttpCache(AssembledAsyncCacheWithStats()),
               server_context->http_cache()->Name());
}

}  // namespace

}  // namespace net_instaweb

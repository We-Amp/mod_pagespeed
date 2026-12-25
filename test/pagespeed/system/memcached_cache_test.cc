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

// Unit-test the MemcachedCache (libmemcached) interface.

#include "pagespeed/system/memcached_cache.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <future>
#include <latch>
#include <memory>
#include <vector>

#include "apr_network_io.h"  // NOLINT
#include "base/logging.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/cache_interface.h"
#include "pagespeed/kernel/cache/cache_key_prepender.h"
#include "pagespeed/kernel/cache/fallback_cache.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/opt/http/cache_property_store.h"
#include "pagespeed/opt/http/property_cache.h"
#include "pagespeed/opt/http/property_store.h"
#include "pagespeed/system/external_server_spec.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_hasher.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/cache/cache_spammer.h"
#include "test/pagespeed/kernel/cache/cache_test_base.h"
#include "test/pagespeed/opt/http/mock_property_page.h"
#include "test/pagespeed/system/tcp_server_thread_for_testing.h"

namespace net_instaweb {

namespace {

const char kErrorBurstSize[] = "memcache_error_burst_size";
const char kTimeouts[] = "memcache_timeouts";
const int kTestValueSizeThreshold = 200;
const size_t kLRUCacheSize = 3 * kTestValueSizeThreshold;
const size_t kJustUnderThreshold = kTestValueSizeThreshold - 100;
const size_t kLargeWriteSize = kTestValueSizeThreshold + 1;
const size_t kHugeWriteSize = 2 * kTestValueSizeThreshold;

// A memcached server without any values. It writes down how many keys each
// group of lookups has; read that after the server is gone. The client sends
// quiet lookups, which get no answer for a missing key, and ends the group with
// a no-op, which gets one.
class CountingServerThread : public TcpServerThreadForTesting {
 public:
  CountingServerThread(ThreadSystem* thread_system, std::vector<int>* groups)
      : TcpServerThreadForTesting(0, "memcached_counting_server",
                                  thread_system),
        groups_(groups) {}
  ~CountingServerThread() override { ShutDown(); }

 private:
  static constexpr size_t kHeaderSize = 24;
  static constexpr char kGetWithKeyQuietly = 0x0d;
  static constexpr char kNoOp = 0x0a;

  void HandleClientConnection(apr_socket_t* sock) override {
    GoogleString input;
    int num_keys = 0;
    char buf[4096];
    apr_size_t size = sizeof(buf);
    while (apr_socket_recv(sock, buf, &size) == APR_SUCCESS) {
      input.append(buf, size);
      size = sizeof(buf);
      while (input.size() >= kHeaderSize) {
        // Bytes 8 to 11 are the size of what follows the header. All requests
        // here are small.
        const size_t request_size =
            kHeaderSize + static_cast<unsigned char>(input[11]);
        if (input.size() < request_size) {
          break;
        }
        const char opcode = input[1];
        if (opcode == kGetWithKeyQuietly) {
          ++num_keys;
        } else if (opcode == kNoOp) {
          groups_->push_back(num_keys);
          num_keys = 0;
          GoogleString reply(kHeaderSize, '\0');
          reply[0] = static_cast<char>(0x81);
          reply[1] = opcode;
          reply.replace(12, 4, input, 12, 4);  // The id of the request.
          apr_size_t reply_size = reply.size();
          apr_socket_send(sock, reply.data(), &reply_size);
        }
        input.erase(0, request_size);
      }
    }
    apr_socket_close(sock);
  }

  std::vector<int>* groups_;
};

// A port on this host where nothing answers: connections are refused, or with
// `listen` they are accepted and that is all.
class SilentPort {
 public:
  explicit SilentPort(bool listen) : fd_(socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    CHECK_EQ(0, bind(fd_, reinterpret_cast<sockaddr*>(&address), size));
    CHECK_EQ(0, getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &size));
    port_ = ntohs(address.sin_port);
    if (listen) {
      CHECK_EQ(0, ::listen(fd_, 100));
    }
  }
  ~SilentPort() { close(fd_); }
  SilentPort(const SilentPort&) = delete;
  SilentPort& operator=(const SilentPort&) = delete;

  ExternalServerSpec spec() const {
    return ExternalServerSpec("127.0.0.1", port_);
  }

 private:
  int fd_;
  int port_;
};

// Uses the cache again from its callback, which a callback may do. That runs in
// another thread, so that the test has a time limit.
class ReentrantCallback : public CacheInterface::Callback {
 public:
  explicit ReentrantCallback(CacheInterface* cache) : cache_(cache) {}

  void Done(CacheInterface::KeyState state) override {
    ++calls_;
    state_ = state;
    use_ = std::async(std::launch::async, [this]() {
      cache_->Put("from callback", SharedString("value"));
      CacheInterface::SynchronousCallback get;
      cache_->Get("from callback", &get);
      cache_->Delete("from callback");
    });
    could_use_ =
        use_.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
  }

  int calls_ = 0;
  bool could_use_ = false;
  CacheInterface::KeyState state_ = CacheInterface::kNotFound;

 private:
  CacheInterface* cache_;
  std::future<void> use_;  // Its destructor waits for the thread.
};

// Takes a while, on a mock clock.
class SlowCallback : public CacheInterface::Callback {
 public:
  explicit SlowCallback(MockTimer* timer) : timer_(timer) {}
  void Done(CacheInterface::KeyState state) override {
    state_ = state;
    timer_->AdvanceMs(10 * Timer::kSecondMs);
  }

  CacheInterface::KeyState state_ = CacheInterface::kNotFound;

 private:
  MockTimer* timer_;
};

}  // namespace

class MemcachedCacheTest : public CacheTestBase {
 protected:
  MemcachedCacheTest()
      : timer_(new NullMutex, MockTimer::kApr_5_2010_ms),
        lru_cache_(new LRUCache(kLRUCacheSize)),
        thread_system_(Platform::CreateThreadSystem()),
        statistics_(thread_system_.get()) {
    MemcachedCache::InitStats(&statistics_);
  }

  // Establishes a connection to a memcached instance on
  // $MEMCACHED_HOST:$MEMCACHED_PORT (defaulting to localhost).
  bool ConnectToMemcached(bool use_md5_hasher) {
    if (cluster_spec_.empty()) {
      const char* kPortString = getenv("MEMCACHED_PORT");
      int port;
      if (kPortString == nullptr || !StringToInt(kPortString, &port)) {
        LOG(ERROR) << "MemcachedCache tests are skipped because env var "
                   << "$MEMCACHED_PORT is not set.  Set that to the port "
                   << "number where memcached is running to enable the "
                   << "tests. ALL DATA ON THE SERVER WILL BE ERASED! See "
                   << "install/run_program_with_memcached.sh as a way to "
                   << "run separate instance of memcached for testing.";
        return false;
      }
      const char* host = getenv("MEMCACHED_HOST");
      if (host == nullptr) {
        host = "localhost";
      }
      cluster_spec_.servers = {ExternalServerSpec(host, port)};
    }
    Hasher* hasher = &mock_hasher_;
    if (use_md5_hasher) {
      hasher = &md5_hasher_;
    }
    servers_ = std::make_unique<MemcachedCache>(cluster_spec_, 5, hasher,
                                                &statistics_, &timer_,
                                                &handler_);
    // Prepend test name + timestamp to all keys for isolation between tests.
    const ::testing::TestInfo* const test_info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    PosixTimer timer;
    const GoogleString memcache_prefix =
        StrCat(test_info->test_suite_name(), ".", test_info->name(), "_",
               Integer64ToString(timer.NowUs()), "_");
    prefixed_memcache_ =
        std::make_unique<CacheKeyPrepender>(memcache_prefix, servers_.get());

    cache_ = std::make_unique<FallbackCache>(
        prefixed_memcache_.get(), lru_cache_.get(), kTestValueSizeThreshold,
        &handler_);

    GoogleString buf;
    return servers_->Connect() && servers_->GetStatus(&buf);
  }

  bool InitMemcachedOrSkip(bool use_md5_hasher) {
    bool initialized = ConnectToMemcached(use_md5_hasher);
    EXPECT_TRUE(initialized || cluster_spec_.empty())
        << "Please start memcached on " << cluster_spec_.ToString();
    return initialized;
  }

  // Looks up 100 keys that no server has.
  void LookUpManyMissingKeys() {
    auto* request = new CacheInterface::MultiGetRequest;
    std::vector<Callback*> callbacks;
    for (int i = 0; i < 100; ++i) {
      callbacks.push_back(AddCallback());
      request->push_back(CacheInterface::KeyCallback(
          StrCat("key", IntegerToString(i)), callbacks.back()));
    }
    servers_->MultiGet(request);
    for (Callback* callback : callbacks) {
      WaitAndCheckNotFound(callback);
    }
  }

  CacheInterface* Cache() override { return cache_.get(); }

  GoogleMessageHandler handler_;
  MD5Hasher md5_hasher_;
  MockHasher mock_hasher_;
  MockTimer timer_;
  std::unique_ptr<LRUCache> lru_cache_;
  std::unique_ptr<MemcachedCache> servers_;
  std::unique_ptr<CacheKeyPrepender> prefixed_memcache_;
  std::unique_ptr<FallbackCache> cache_;
  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats statistics_;
  ExternalClusterSpec cluster_spec_;
};

// Same flow over a unix domain socket.  $MEMCACHED_SOCKET names the socket of
// a memcached started with -s; the case skips when it is unset.
TEST_F(MemcachedCacheTest, PutGetDeleteOverUnixSocket) {
  const char* socket_path = getenv("MEMCACHED_SOCKET");
  if (socket_path == nullptr) {
    LOG(ERROR) << "Skipped: set $MEMCACHED_SOCKET to a memcached unix socket";
    return;
  }
  cluster_spec_.servers = {
      ExternalServerSpec(socket_path, ExternalServerSpec::kUnixSocketPort)};
  ASSERT_TRUE(InitMemcachedOrSkip(true));
  CheckPut("Name", "Value");
  CheckGet("Name", "Value");
  CheckNotFound("Another Name");
  CheckDelete("Name");
  CheckNotFound("Name");
}

// Simple flow of putting in an item, getting it, deleting it.
TEST_F(MemcachedCacheTest, PutGetDelete) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  CheckPut("Name", "Value");
  CheckGet("Name", "Value");
  CheckNotFound("Another Name");

  CheckPut("Name", "NewValue");
  CheckGet("Name", "NewValue");

  cache_->Delete("Name");
  CheckNotFound("Name");
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

TEST_F(MemcachedCacheTest, MultiGet) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  TestMultiGet();
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

// A batch that carries the same key twice must answer both requests from
// the key's result, whichever count the server returns it with: a single
// result satisfies both requests, and a repeated result answers no
// request twice.
TEST_F(MemcachedCacheTest, MultiGetWithDuplicatedKey) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  CheckPut(servers_.get(), "duplicated", "value");
  Callback* first = AddCallback();
  Callback* second = AddCallback();
  CacheInterface::MultiGetRequest* request =
      new CacheInterface::MultiGetRequest;
  request->push_back(CacheInterface::KeyCallback("duplicated", first));
  request->push_back(CacheInterface::KeyCallback("duplicated", second));
  servers_->MultiGet(request);
  WaitAndCheck(first, "value");
  WaitAndCheck(second, "value");
}

// Many keys are looked up in groups.
TEST_F(MemcachedCacheTest, MultiGetOfManyKeysIsSplitUp) {
  apr_initialize();
  std::vector<int> groups;
  auto server =
      std::make_unique<CountingServerThread>(thread_system_.get(), &groups);
  ASSERT_TRUE(server->Start());
  cluster_spec_.servers = {
      ExternalServerSpec("127.0.0.1", server->GetListeningPort())};
  servers_ = std::make_unique<MemcachedCache>(cluster_spec_, 5, &md5_hasher_,
                                              &statistics_, &timer_, &handler_);
  ASSERT_TRUE(servers_->Connect());

  LookUpManyMissingKeys();
  EXPECT_EQ(0, statistics_.GetUpDownCounter(kErrorBurstSize)->Get());

  servers_.reset();  // Closes the connection, which ends the server.
  server.reset();
  EXPECT_EQ((std::vector<int>{16, 16, 16, 16, 16, 16, 4}), groups);
}

// Without an answer, a lookup of many keys takes one timeout and counts as one
// error.
TEST_F(MemcachedCacheTest, MultiGetOfManyKeysStopsAtTimeout) {
  for (int num_servers : {1, 2}) {
    SCOPED_TRACE(num_servers);
    statistics_.Clear();
    std::vector<std::unique_ptr<SilentPort>> ports;
    cluster_spec_.servers.clear();
    for (int i = 0; i < num_servers; ++i) {
      ports.push_back(std::make_unique<SilentPort>(true));
      cluster_spec_.servers.push_back(ports.back()->spec());
    }
    PosixTimer timer;
    servers_ = std::make_unique<MemcachedCache>(
        cluster_spec_, 5, &md5_hasher_, &statistics_, &timer, &handler_);
    servers_->set_timeout_us(100 * 1000);
    ASSERT_TRUE(servers_->Connect());
    LookUpManyMissingKeys();
    EXPECT_EQ(1, statistics_.GetVariable(kTimeouts)->Get());
    EXPECT_EQ(1, statistics_.GetUpDownCounter(kErrorBurstSize)->Get());
    EXPECT_TRUE(servers_->IsHealthy());
    servers_.reset();
  }
}

// The time that callbacks take does not count as waiting for the servers.
TEST_F(MemcachedCacheTest, SlowCallbackIsNotATimeout) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  servers_->set_timeout_us(5 * Timer::kSecondUs);
  CheckPut(servers_.get(), "slow0", "value");
  CheckPut(servers_.get(), "slow99", "value");
  std::vector<std::unique_ptr<SlowCallback>> callbacks;
  auto* request = new CacheInterface::MultiGetRequest;
  for (int i = 0; i < 100; ++i) {
    callbacks.push_back(std::make_unique<SlowCallback>(&timer_));
    request->push_back(CacheInterface::KeyCallback(
        StrCat("slow", IntegerToString(i)), callbacks.back().get()));
  }
  servers_->MultiGet(request);
  EXPECT_EQ(CacheInterface::kAvailable, callbacks[0]->state_);
  EXPECT_EQ(CacheInterface::kNotFound, callbacks[1]->state_);
  EXPECT_EQ(CacheInterface::kAvailable, callbacks[99]->state_);
  EXPECT_EQ(0, statistics_.GetVariable(kTimeouts)->Get());
  EXPECT_EQ(0, statistics_.GetUpDownCounter(kErrorBurstSize)->Get());
}

// One lookup does not mark all servers as unhealthy when one of them refuses
// connections.
TEST_F(MemcachedCacheTest, MultiGetOfManyKeysWithOneServerDown) {
  SilentPort accepts(true);
  SilentPort refuses(false);
  cluster_spec_.servers = {accepts.spec(), refuses.spec()};
  servers_ = std::make_unique<MemcachedCache>(cluster_spec_, 5, &md5_hasher_,
                                              &statistics_, &timer_, &handler_);
  servers_->set_timeout_us(100 * 1000);
  ASSERT_TRUE(servers_->Connect());
  LookUpManyMissingKeys();
  EXPECT_EQ(1, statistics_.GetUpDownCounter(kErrorBurstSize)->Get());
  EXPECT_TRUE(servers_->IsHealthy());
}

// While the servers do not answer, operations of other threads wait for one
// timeout, and not for the timeouts of all operations before them.
TEST_F(MemcachedCacheTest, WaitsForOtherOperationsInTime) {
  SilentPort silent(true);
  cluster_spec_.servers = {silent.spec()};
  PosixTimer timer;
  servers_ = std::make_unique<MemcachedCache>(cluster_spec_, 5, &md5_hasher_,
                                              &statistics_, &timer, &handler_);
  servers_->set_timeout_us(Timer::kSecondUs);
  ASSERT_TRUE(servers_->Connect());

  constexpr int kNumThreads = 9;
  std::latch start(kNumThreads);
  std::vector<std::future<void>> operations;
  for (int i = 0; i < kNumThreads; ++i) {
    operations.push_back(std::async(std::launch::async, [this, i, &start]() {
      start.arrive_and_wait();
      if (i % 3 == 0) {
        CacheInterface::SynchronousCallback get;
        servers_->Get("key", &get);
        EXPECT_TRUE(get.called());
        EXPECT_EQ(CacheInterface::kNotFound, get.state());
      } else if (i % 3 == 1) {
        CacheInterface::SynchronousCallback get;
        auto* request = new CacheInterface::MultiGetRequest;
        request->push_back(CacheInterface::KeyCallback("key", &get));
        servers_->MultiGet(request);
        EXPECT_TRUE(get.called());
        EXPECT_EQ(CacheInterface::kNotFound, get.state());
      } else {
        servers_->Put("key", SharedString("value"));
      }
    }));
  }
  for (std::future<void>& operation : operations) {
    operation.get();
  }
  // Only the first operation got to the server, and perhaps one that was just
  // in time.
  EXPECT_LE(1, statistics_.GetUpDownCounter(kErrorBurstSize)->Get());
  EXPECT_GE(2, statistics_.GetUpDownCounter(kErrorBurstSize)->Get());
  EXPECT_LE(kNumThreads - 2, statistics_.GetVariable(kTimeouts)->Get());
}

// A timeout under a millisecond counts as one millisecond, and not as none: a
// lookup of missing keys is then not an error. A busy machine can miss that
// time now and then, but not every time.
TEST_F(MemcachedCacheTest, SmallTimeoutIsNotZero) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  servers_->set_timeout_us(500);
  bool in_time = false;
  for (int i = 0; i < 100 && !in_time; ++i) {
    statistics_.Clear();
    LookUpManyMissingKeys();
    in_time = statistics_.GetUpDownCounter(kErrorBurstSize)->Get() == 0;
  }
  EXPECT_TRUE(in_time);
}

TEST_F(MemcachedCacheTest, CallbackCanUseTheCache) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  CheckPut(servers_.get(), "name", "value");
  for (const char* key : {"name", "missing"}) {
    const CacheInterface::KeyState expected = StringPiece(key) == "name"
                                                  ? CacheInterface::kAvailable
                                                  : CacheInterface::kNotFound;
    ReentrantCallback get(servers_.get());
    servers_->Get(key, &get);
    EXPECT_EQ(1, get.calls_) << key;
    EXPECT_EQ(expected, get.state_) << key;
    EXPECT_TRUE(get.could_use_) << key;

    ReentrantCallback multi_get(servers_.get());
    CacheInterface::MultiGetRequest* request =
        new CacheInterface::MultiGetRequest;
    request->push_back(CacheInterface::KeyCallback(key, &multi_get));
    servers_->MultiGet(request);
    EXPECT_EQ(1, multi_get.calls_) << key;
    EXPECT_EQ(expected, multi_get.state_) << key;
    EXPECT_TRUE(multi_get.could_use_) << key;
  }
}

// The same for each of many keys, which are looked up in groups.
TEST_F(MemcachedCacheTest, CallbacksOfManyKeysCanUseTheCache) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  std::vector<std::unique_ptr<ReentrantCallback>> callbacks;
  auto* request = new CacheInterface::MultiGetRequest;
  for (int i = 0; i < 100; ++i) {
    const GoogleString key = StrCat("many", IntegerToString(i));
    if (i % 2 == 0) {
      CheckPut(servers_.get(), key, "value");
    }
    callbacks.push_back(std::make_unique<ReentrantCallback>(servers_.get()));
    request->push_back(CacheInterface::KeyCallback(key, callbacks[i].get()));
  }
  servers_->MultiGet(request);
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(1, callbacks[i]->calls_) << i;
    EXPECT_EQ(
        i % 2 == 0 ? CacheInterface::kAvailable : CacheInterface::kNotFound,
        callbacks[i]->state_)
        << i;
    EXPECT_TRUE(callbacks[i]->could_use_) << i;
  }
}

// The same while the servers count as unhealthy; needs no server.
TEST_F(MemcachedCacheTest, CallbackCanUseTheCacheWhenUnhealthy) {
  cluster_spec_.servers = {ExternalServerSpec("localhost", 99999)};
  ConnectToMemcached(true);
  servers_->ShutDown();
  ReentrantCallback get(servers_.get());
  servers_->Get("name", &get);
  EXPECT_EQ(1, get.calls_);
  EXPECT_TRUE(get.could_use_);

  ReentrantCallback multi_get(servers_.get());
  CacheInterface::MultiGetRequest* request =
      new CacheInterface::MultiGetRequest;
  request->push_back(CacheInterface::KeyCallback("name", &multi_get));
  servers_->MultiGet(request);
  EXPECT_EQ(1, multi_get.calls_);
  EXPECT_TRUE(multi_get.could_use_);
}

// The same after an error from the servers; needs no server either.
TEST_F(MemcachedCacheTest, CallbackCanUseTheCacheAfterError) {
  cluster_spec_.servers = {ExternalServerSpec("localhost", 99999)};
  ConnectToMemcached(true);
  EXPECT_TRUE(servers_->IsHealthy());
  ReentrantCallback get(servers_.get());
  servers_->Get("name", &get);
  EXPECT_EQ(1, get.calls_);
  EXPECT_EQ(CacheInterface::kNotFound, get.state_);
  EXPECT_TRUE(get.could_use_);

  statistics_.Clear();  // The callback had errors too.
  EXPECT_TRUE(servers_->IsHealthy());
  ReentrantCallback multi_get(servers_.get());
  CacheInterface::MultiGetRequest* request =
      new CacheInterface::MultiGetRequest;
  request->push_back(CacheInterface::KeyCallback("name", &multi_get));
  servers_->MultiGet(request);
  EXPECT_EQ(1, multi_get.calls_);
  EXPECT_EQ(CacheInterface::kNotFound, multi_get.state_);
  EXPECT_TRUE(multi_get.could_use_);
}

// The records of a page are read with one request, also when one of them is so
// large that it is kept in the fallback cache.
TEST_F(MemcachedCacheTest, PropertiesOfAPage) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  CachePropertyStore store("test/", cache_.get(), &timer_, &statistics_,
                           thread_system_.get());
  PropertyStoreGetCallback::InitStats(&statistics_);
  PropertyCache property_cache(&store, &timer_, &statistics_,
                               thread_system_.get());
  PropertyCache::CohortVector cohorts;
  for (const char* name : {"small", "missing", "large"}) {
    PropertyCache::InitCohortStats(name, &statistics_);
    cohorts.push_back(property_cache.AddCohort(name));
    store.AddCohort(name);
  }
  const GoogleString large_value(kLargeWriteSize, 'a');
  {
    MockPropertyPage page(thread_system_.get(), &property_cache, "url", "hash",
                          "suffix");
    property_cache.Read(&page);
    EXPECT_FALSE(page.valid());
    page.UpdateValue(cohorts[0], "property", "value");
    page.UpdateValue(cohorts[2], "property", large_value);
    page.WriteCohort(cohorts[0]);
    EXPECT_EQ(0, lru_cache_->size_bytes());
    page.WriteCohort(cohorts[2]);
    EXPECT_LT(kLargeWriteSize, lru_cache_->size_bytes());
  }
  MockPropertyPage page(thread_system_.get(), &property_cache, "url", "hash",
                        "suffix");
  property_cache.Read(&page);
  EXPECT_TRUE(page.valid());
  EXPECT_EQ(CacheInterface::kAvailable, page.GetCacheState(cohorts[0]));
  EXPECT_EQ(CacheInterface::kNotFound, page.GetCacheState(cohorts[1]));
  EXPECT_EQ(CacheInterface::kAvailable, page.GetCacheState(cohorts[2]));
  EXPECT_EQ("value", page.GetProperty(cohorts[0], "property")->value());
  EXPECT_EQ(large_value, page.GetProperty(cohorts[2], "property")->value());
}

TEST_F(MemcachedCacheTest, MultiGetWithoutServer) {
  cluster_spec_.servers = {ExternalServerSpec("localhost", 99999)};
  // libmemcached-awesome connects lazily, so Connect()+GetStatus() may not
  // detect unreachable servers. We verify by attempting an actual Put which
  // will fail to reach the server. If ConnectToMemcached returns false, great;
  // if it returns true, we proceed anyway — the MultiGet below will still
  // exercise the fallback path since the server is unreachable.
  ConnectToMemcached(true);

  Callback* n0 = AddCallback();
  Callback* not_found = AddCallback();
  Callback* n1 = AddCallback();
  IssueMultiGet(n0, "n0", not_found, "not_found", n1, "n1");
  WaitAndCheckNotFound(n0);
  WaitAndCheckNotFound(not_found);
  WaitAndCheckNotFound(n1);
}

TEST_F(MemcachedCacheTest, BasicInvalid) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  // Check that we honor callback veto on validity.
  CheckPut("nameA", "valueA");
  CheckPut("nameB", "valueB");
  CheckGet("nameA", "valueA");
  CheckGet("nameB", "valueB");
  set_invalid_value("valueA");
  CheckNotFound("nameA");
  CheckGet("nameB", "valueB");
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

TEST_F(MemcachedCacheTest, SizeTest) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  for (int x = 0; x < 10; ++x) {
    for (size_t i = kJustUnderThreshold / 2; i < kJustUnderThreshold - 10; ++i) {
      GoogleString value(i, 'a');
      GoogleString key = StrCat("big", IntegerToString(i));
      CheckPut(key, value);
      CheckGet(key, value);
    }
  }
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

TEST_F(MemcachedCacheTest, StatsTest) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  GoogleString buf;
  ASSERT_TRUE(servers_->GetStatus(&buf));
  const char* expected_host = getenv("MEMCACHED_HOST");
  if (expected_host == nullptr) {
    expected_host = "localhost";
  }
  EXPECT_TRUE(buf.find(StrCat("memcached server ", expected_host, ":")) !=
              GoogleString::npos);
  EXPECT_TRUE(buf.find(" pid ") != GoogleString::npos);
  EXPECT_TRUE(buf.find("\nbytes_read:") != GoogleString::npos);
  EXPECT_TRUE(buf.find("\ncurr_connections:") != GoogleString::npos);
  EXPECT_TRUE(buf.find("\ntotal_items:") != GoogleString::npos);
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

TEST_F(MemcachedCacheTest, HashCollision) {
  if (!InitMemcachedOrSkip(false)) {
    return;
  }
  CheckPut("N1", "V1");
  CheckGet("N1", "V1");

  // Since we are using a mock hasher, which always returns "0", the
  // put on "N2" will overwrite "N1" in memcached due to hash
  // collision.
  CheckPut("N2", "V2");
  CheckGet("N2", "V2");
  CheckNotFound("N1");
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

TEST_F(MemcachedCacheTest, JustUnderThreshold) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  const GoogleString kValue(kJustUnderThreshold, 'a');
  const char kKey[] = "just_under_threshold";
  CheckPut(kKey, kValue);
  CheckGet(kKey, kValue);
  EXPECT_EQ(0, lru_cache_->size_bytes()) << "fallback not used.";
}

// Basic operation with huge values, only one of which will fit
// in the fallback cache at a time.
TEST_F(MemcachedCacheTest, HugeValue) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  const GoogleString kValue(kHugeWriteSize, 'a');
  const char kKey1[] = "large1";
  CheckPut(kKey1, kValue);
  CheckGet(kKey1, kValue);
  EXPECT_LE(kHugeWriteSize, lru_cache_->size_bytes());

  // Now put in another large value, causing the 1st to get evicted from
  // the fallback cache.
  const char kKey2[] = "large2";
  CheckPut(kKey2, kValue);
  CheckGet(kKey2, kValue);
  CheckNotFound(kKey1);

  // Finally, delete the second value explicitly.
  CheckGet(kKey2, kValue);
  cache_->Delete(kKey2);
  CheckNotFound(kKey2);
}

TEST_F(MemcachedCacheTest, LargeValueMultiGet) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }
  const GoogleString kLargeValue1(kLargeWriteSize, 'a');
  const char kKey1[] = "large1";
  CheckPut(kKey1, kLargeValue1);
  CheckGet(kKey1, kLargeValue1);
  EXPECT_EQ(kLargeWriteSize + STATIC_STRLEN(kKey1), lru_cache_->size_bytes());

  const char kSmallKey[] = "small";
  const char kSmallValue[] = "value";
  CheckPut(kSmallKey, kSmallValue);

  const GoogleString kLargeValue2(kLargeWriteSize, 'b');
  const char kKey2[] = "large2";
  CheckPut(kKey2, kLargeValue2);
  CheckGet(kKey2, kLargeValue2);
  EXPECT_LE(2 * kLargeWriteSize, lru_cache_->size_bytes())
      << "Checks that both large values were written to the fallback cache";

  Callback* large1 = AddCallback();
  Callback* small = AddCallback();
  Callback* large2 = AddCallback();
  IssueMultiGet(large1, kKey1, small, kSmallKey, large2, kKey2);
  WaitAndCheck(large1, kLargeValue1);
  WaitAndCheck(small, "value");
  WaitAndCheck(large2, kLargeValue2);
}

TEST_F(MemcachedCacheTest, MultiServerFallback) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  // Make another connection to the same memcached, but with a different
  // fallback cache.
  LRUCache lru_cache2(kLRUCacheSize);
  FallbackCache mem_cache2(prefixed_memcache_.get(), &lru_cache2,
                           kTestValueSizeThreshold, &handler_);

  // Store a large object from server1, fetch from server2 — miss because
  // they do not share fallback caches.
  const GoogleString kLargeValue(kLargeWriteSize, 'a');
  const char kKey1[] = "large1";
  CheckPut(kKey1, kLargeValue);
  CheckGet(kKey1, kLargeValue);

  CheckNotFound(&mem_cache2, kKey1);

  CheckPut(&mem_cache2, kKey1, kLargeValue);
  CheckGet(&mem_cache2, kKey1, kLargeValue);
  CheckGet(cache_.get(), kKey1, kLargeValue);
}

TEST_F(MemcachedCacheTest, KeyOver64kDropped) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  const int kBigLruSize = 1000000;
  const int kThreshold = 200000;
  LRUCache lru_cache2(kLRUCacheSize);
  FallbackCache mem_cache2(prefixed_memcache_.get(), &lru_cache2, kThreshold,
                           &handler_);

  const GoogleString kKey(kBigLruSize, 'a');
  CheckPut(&mem_cache2, kKey, "value");
  CheckNotFound(&mem_cache2, kKey.c_str());
}

// Even keys that are over the *value* threshold can be stored in and
// retrieved from the fallback cache.
TEST_F(MemcachedCacheTest, LargeKeyOverThreshold) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  const GoogleString kKey(kLargeWriteSize, 'a');
  const char kValue[] = "value";
  CheckPut(kKey, kValue);
  CheckGet(kKey, kValue);
  EXPECT_EQ(kKey.size() + STATIC_STRLEN(kValue), lru_cache_->size_bytes());
}

TEST_F(MemcachedCacheTest, HealthCheck) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  const int kNumIters = 5;
  for (int i = 0; i < kNumIters; ++i) {
    for (int j = 0; j < MemcachedCache::kMaxErrorBurst; ++j) {
      EXPECT_TRUE(servers_->IsHealthy());
      servers_->RecordError();
    }
    EXPECT_FALSE(servers_->IsHealthy());
    timer_.AdvanceMs(MemcachedCache::kHealthCheckpointIntervalMs - 1);
    EXPECT_FALSE(servers_->IsHealthy());
    timer_.AdvanceMs(2);
  }
  EXPECT_TRUE(servers_->IsHealthy());
}

TEST_F(MemcachedCacheTest, ThreadSafe) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  GoogleString large_pattern(kLargeWriteSize, 'a');
  large_pattern += "%d";
  CacheSpammer::RunTests(5 /* num_threads */, 200 /* num_iters */,
                         10 /* num_inserts */, false, true,
                         large_pattern.c_str(), prefixed_memcache_.get(),
                         thread_system_.get());
}

// Tests that no time at all causes a simple Get to fail.
// This test is flaky on slow machines. Set $MEMCACHE_TIMEOUT_TEST to run it.
TEST_F(MemcachedCacheTest, ZeroTimeoutGet) {
  if (getenv("MEMCACHE_TIMEOUT_TEST") == nullptr) {
    LOG(WARNING) << "Skipping flaky test MemcachedCacheTest.ZeroTimeoutGet, "
                 << "set $MEMCACHE_TIMEOUT_TEST to run it";
    return;
  }

  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  CheckPut("Name", "Value");
  CheckGet("Name", "Value");

  servers_->set_timeout_us(0);
  CheckNotFound("Name");
  EXPECT_EQ(1, statistics_.GetVariable("memcache_timeouts")->Get());
}

TEST_F(MemcachedCacheTest, ZeroTimeoutPut) {
  if (getenv("MEMCACHE_TIMEOUT_TEST") == nullptr) {
    LOG(WARNING) << "Skipping flaky test MemcachedCacheTest.ZeroTimeoutPut, "
                 << "set $MEMCACHE_TIMEOUT_TEST to run it";
    return;
  }

  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  CheckPut("Name", "Value");
  CheckGet("Name", "Value");

  servers_->set_timeout_us(0);
  CheckPut("Name", "Value");
  EXPECT_EQ(1, statistics_.GetVariable("memcache_timeouts")->Get());
}

TEST_F(MemcachedCacheTest, ZeroTimeoutDelete) {
  if (getenv("MEMCACHE_TIMEOUT_TEST") == nullptr) {
    LOG(WARNING) << "Skipping flaky test MemcachedCacheTest.ZeroTimeoutDelete, "
                 << "set $MEMCACHE_TIMEOUT_TEST to run it";
    return;
  }

  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  CheckPut("Name", "Value");
  CheckGet("Name", "Value");

  servers_->set_timeout_us(0);
  CheckDelete("Name");
  EXPECT_EQ(1, statistics_.GetVariable("memcache_timeouts")->Get());
}

// Two following tests ensure no keys are leaked between tests through
// shared running Memcached server.
TEST_F(MemcachedCacheTest, TestsAreIsolated1) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  CheckNotFound("SomeKey");
  CheckPut("SomeKey", "SomeValue");
}

TEST_F(MemcachedCacheTest, TestsAreIsolated2) {
  if (!InitMemcachedOrSkip(true)) {
    return;
  }

  CheckNotFound("SomeKey");
  CheckPut("SomeKey", "SomeValue");
}

}  // namespace net_instaweb

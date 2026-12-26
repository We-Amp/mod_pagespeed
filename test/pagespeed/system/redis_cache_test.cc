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

// Unit-test the redis interface.

#include "pagespeed/system/redis_cache.h"

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "apr_network_io.h"  // NOLINT
#include "base/logging.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/external_server_spec.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/cache/cache_test_base.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"
#include "test/pagespeed/system/tcp_connection_for_testing.h"
#include "test/pagespeed/system/tcp_server_thread_for_testing.h"

namespace net_instaweb {

namespace {
static const int kReconnectionDelayMs = 10;
static const int kTimeoutUs = 100 * Timer::kMsUs;
// Operation timeout for the caches that talk to the real Redis server from
// the environment. A round trip to it (INFO in RedisCacheTest.GetStatus,
// say) can exceed the 100 ms kTimeoutUs on a loaded host or in a sanitizer
// build; the tight value is only needed by the scripted timeout tests.
static const int kRealServerTimeoutUs = 2 * Timer::kSecondUs;
// Operation timeout for the caches that talk to the in-process scripted
// servers, except in the cases that measure the timeout itself. The client
// deadline runs on the wall clock while each scripted server is a thread a
// loaded host can leave unscheduled for longer than kTimeoutUs. The client
// then gave up in the middle of the handshake and closed its socket, and the
// server's reply went to a closed peer (issue #899). With this deadline the
// client waits for the server's answer; a server that goes wrong still ends
// the case at once, because it closes the connection.
static const int kScriptedServerTimeoutUs = 10 * Timer::kSecondUs;
// Database index for the caches that talk to the in-process scripted
// servers: those servers assert that the startup handshake SELECTs
// database 0 (see kSelectRequest in the server threads below).
static const int kDatabaseIndex = 0;
// Databases for the real-server cases. The server from the environment is
// shared by every redis-backed test in the same Bazel invocation (the
// system_caches_test shards use database 0), so these cases get their own
// logical databases and the setup below flushes only those, never FLUSHALL
// (issue #262). A stock redis server provides 16 databases by default.
static const int kRealServerDatabaseIndex[] = {14, 15};
static const int kTTLSec = -1;
static const char kSomeKey[] = "SomeKey";
static const char kSomeValue[] = "SomeValue";
}  // namespace

using testing::HasSubstr;

// Answers each request it reads with the next scripted reply, in order,
// then closes the connection. The first request is the SELECT sent on
// connect.
class RedisScriptedServerThread : public TcpServerThreadForTesting {
 public:
  RedisScriptedServerThread(apr_port_t listen_port, ThreadSystem* thread_system,
                            std::vector<GoogleString> replies)
      : TcpServerThreadForTesting(listen_port, "redis_scripted_server",
                                  thread_system),
        replies_(std::move(replies)) {}

  ~RedisScriptedServerThread() override { ShutDown(); }

 private:
  void HandleClientConnection(apr_socket_t* sock) override {
    for (const GoogleString& reply : replies_) {
      char buf[4096];
      apr_size_t size = sizeof(buf);
      if (apr_socket_recv(sock, buf, &size) != APR_SUCCESS) {
        break;
      }
      for (size_t sent = 0; sent < reply.size();) {
        apr_size_t chunk = reply.size() - sent;
        if (apr_socket_send(sock, reply.data() + sent, &chunk) != APR_SUCCESS) {
          break;
        }
        sent += chunk;
      }
    }
    apr_socket_close(sock);
  }

  const std::vector<GoogleString> replies_;
};

// A scripted server that waits for a number of requests before each reply, so
// that it can tell requests sent together from requests that each wait for
// their own reply. It hangs up when it gets more requests than that.
class RedisBatchServerThread : public TcpServerThreadForTesting {
 public:
  struct Step {
    int num_requests;
    GoogleString reply;
    int delay_ms = 0;  // Before the reply.
  };

  RedisBatchServerThread(apr_port_t listen_port, ThreadSystem* thread_system,
                         std::vector<Step> steps)
      : TcpServerThreadForTesting(listen_port, "redis_batch_server",
                                  thread_system),
        steps_(std::move(steps)) {}

  ~RedisBatchServerThread() override { ShutDown(); }

 private:
  void HandleClientConnection(apr_socket_t* sock) override {
    int num_requests = 0;
    for (const Step& step : steps_) {
      while (num_requests < step.num_requests) {
        char buf[4096];
        apr_size_t size = sizeof(buf);
        if (apr_socket_recv(sock, buf, &size) != APR_SUCCESS) {
          apr_socket_close(sock);
          return;
        }
        // Each request is an array, and no test key has a '*' in it.
        num_requests += std::count(buf, buf + size, '*');
      }
      if (num_requests > step.num_requests) {
        break;  // More at once than expected: hang up.
      }
      num_requests -= step.num_requests;
      if (step.delay_ms > 0) {
        usleep(step.delay_ms * Timer::kMsUs);
      }
      apr_size_t size = step.reply.size();
      apr_socket_send(sock, step.reply.data(), &size);
    }
    apr_socket_close(sock);
  }

  const std::vector<Step> steps_;
};

// TODO(yeputons): refactor this class with MemcachedCacheTest, see details in
// memcached_cache_test.cc
class RedisCacheTest : public CacheTestBase {
 protected:
  RedisCacheTest()
      : thread_system_(Platform::CreateThreadSystem()),
        statistics_(thread_system_.get()),
        timer_(new NullMutex, 0),
        handler_(thread_system_->NewMutex()),
        redis_port_env_(0),
        redis_host_env_("localhost") {
    // The cache's timeout and error paths log through this handler; quiet
    // keeps those messages in memory so a log-file write cannot stall the
    // redis client thread past the timeout the operation tests measure
    // (issue #319).
    handler_.set_quiet();
    RedisCache::InitStats(&statistics_);
  }

  bool PrepareRedisOrSkip() {
    const char* portString = getenv("REDIS_PORT");
    int port;
    if (portString == nullptr || !StringToInt(portString, &port)) {
      LOG(ERROR) << "RedisCache tests are skipped because env var "
                 << "$REDIS_PORT is not set to an integer. Set that "
                 << "to the port number where redis is running to "
                 << "enable the tests. See install/run_program_with_redis.sh";
      return false;
    }

    redis_port_env_ = port;
    const char* hostString = getenv("REDIS_HOST");
    if (hostString != nullptr) {
      redis_host_env_ = hostString;
    }

    {
      TcpConnectionForTesting conn;
      CHECK(conn.Connect(redis_host_env_.c_str(), port))
          << "Cannot connect to Redis server";
      // Flush only the logical databases this binary's real-server cases
      // use. FLUSHALL would wipe every database on the shared server,
      // taking keys the other redis-backed tests in the same Bazel
      // invocation (system_caches_test) are still using (issue #262).
      for (int database : kRealServerDatabaseIndex) {
        conn.Send(StrCat("SELECT ", database, "\r\n"));
        CHECK_EQ("+OK\r\n", conn.ReadLineCrLf());
        conn.Send("FLUSHDB\r\n");
        CHECK_EQ("+OK\r\n", conn.ReadLineCrLf());
      }
    }
    return true;
  }

  void InitRedisWithCustomDatabaseIndex(const int database_index) {
    cache_.emplace_back(new RedisCache(
        redis_host_env_, redis_port_env_, thread_system_.get(), &handler_,
        &timer_, kReconnectionDelayMs, kRealServerTimeoutUs, &statistics_,
        database_index, kTTLSec));
    cache_.back()->StartUp();
  }

  void InitRedisWithCustomServer(int timeout_us = kScriptedServerTimeoutUs) {
    cache_.emplace_back(new RedisCache("localhost", custom_server_port_,
                                       thread_system_.get(), &handler_, &timer_,
                                       kReconnectionDelayMs, timeout_us,
                                       &statistics_, kDatabaseIndex, kTTLSec));
  }

  void InitRedisWithUnreachableServer() {
    // Try to connect to some definitely unreachable host.
    // 192.0.2.0/24 is reserved for documentation purposes in RFC5737 and no
    // machine should ever be routable in that subnet.
    cache_.emplace_back(new RedisCache("192.0.2.1", 12345, thread_system_.get(),
                                       &handler_, &timer_, kReconnectionDelayMs,
                                       kTimeoutUs, &statistics_,
                                       kDatabaseIndex, kTTLSec));
  }

  // Settings for the real-server authentication cases, from the environment:
  //   REDIS_AUTH_PORT           port of a server started with requirepass
  //   REDIS_AUTH_PASSWORD       that password
  //   REDIS_AUTH_USER           an ACL user on the same server
  //   REDIS_AUTH_USER_PASSWORD  that user's password
  //   REDIS_AUTH_SOCKET         unix socket path of the same server
  // Cases skip when REDIS_AUTH_PORT is unset.
  struct AuthEnv {
    int port = 0;
    GoogleString password, user, user_password, socket;
  };

  bool PrepareAuthOrSkip(AuthEnv* env) {
    const char* port = getenv("REDIS_AUTH_PORT");
    if (port == nullptr || !StringToInt(port, &env->port)) {
      LOG(ERROR) << "Redis authentication tests are skipped because "
                 << "$REDIS_AUTH_PORT is not set to an integer.";
      return false;
    }
    auto get = [](const char* name, GoogleString* out) {
      const char* v = getenv(name);
      if (v == nullptr) {
        LOG(ERROR) << "Redis authentication tests are skipped because $"
                   << name << " is not set.";
        return false;
      }
      *out = v;
      return true;
    };
    if (!get("REDIS_AUTH_PASSWORD", &env->password) ||
        !get("REDIS_AUTH_USER", &env->user) ||
        !get("REDIS_AUTH_USER_PASSWORD", &env->user_password)) {
      return false;
    }
    const char* socket = getenv("REDIS_AUTH_SOCKET");
    if (socket != nullptr) {
      env->socket = socket;
    }
    const char* host = getenv("REDIS_HOST");
    if (host != nullptr) {
      redis_host_env_ = host;
    }
    return true;
  }

  // Appends a cache for `host`:`port` that authenticates with the given
  // credentials, on a real-server database, and starts it.
  void InitRedisWithCredentials(const GoogleString& host, int port,
                                const GoogleString& user,
                                const GoogleString& password) {
    cache_.emplace_back(new RedisCache(
        host, port, thread_system_.get(), &handler_, &timer_,
        kReconnectionDelayMs, kRealServerTimeoutUs, &statistics_,
        kRealServerDatabaseIndex[0], kTTLSec));
    cache_.back()->SetCredentials(user, password);
    cache_.back()->StartUp();
  }

  static void SetUpTestCase() {
    // A write to a peer that has closed its end, by a scripted server or by
    // the client under test, must fail that write and so the one case, not
    // end the whole binary with SIGPIPE. Every server that hosts the cache
    // ignores SIGPIPE the same way.
    signal(SIGPIPE, SIG_IGN);
    apr_initialize();
    TcpServerThreadForTesting::PickListenPortOnce(&custom_server_port_);
    CHECK_NE(custom_server_port_, 0);
  }

  template <class ServerThread>
  bool StartCustomServer() {
    WaitForCustomServerShutdown();
    custom_server_ = std::make_unique<ServerThread>(custom_server_port_,
                                                    thread_system_.get());
    if (!custom_server_->Start()) {
      return false;
    }
    // Wait while server starts and check its port
    return custom_server_->GetListeningPort() == custom_server_port_;
  }

  void WaitForCustomServerShutdown() { custom_server_.reset(); }

  bool StartScriptedServer(std::vector<GoogleString> replies) {
    WaitForCustomServerShutdown();
    custom_server_ = std::make_unique<RedisScriptedServerThread>(
        custom_server_port_, thread_system_.get(), std::move(replies));
    if (!custom_server_->Start()) {
      return false;
    }
    return custom_server_->GetListeningPort() == custom_server_port_;
  }

  bool StartBatchServer(std::vector<RedisBatchServerThread::Step> steps) {
    WaitForCustomServerShutdown();
    custom_server_ = std::make_unique<RedisBatchServerThread>(
        custom_server_port_, thread_system_.get(), std::move(steps));
    if (!custom_server_->Start()) {
      return false;
    }
    return custom_server_->GetListeningPort() == custom_server_port_;
  }

  // Sends one GET to a scripted server that redirects it to a refusing
  // port and then answers the slot-mapping query with `cluster_slots`.
  void GetRedirectedThenMapped(const GoogleString& cluster_slots) {
    InitRedisWithCustomServer();
    ASSERT_TRUE(StartScriptedServer(
        {"+OK\r\n", "-MOVED 1 127.0.0.1:1\r\n", cluster_slots}));
    cache_[0]->StartUp();
    CheckNotFound(kSomeKey);
    WaitForCustomServerShutdown();
  }

  size_t ClusterMappingCount() {
    ScopedMutex lock(cache_[0]->cluster_map_lock_.get());
    return cache_[0]->cluster_mappings_.size();
  }

  size_t ConnectionCount() {
    ScopedMutex lock(cache_[0]->connections_lock_.get());
    return cache_[0]->connections_.size();
  }

  static size_t MaxClusterConnections() {
    return RedisCache::kMaxClusterConnections;
  }

  static void TearDownTestCase() { apr_terminate(); }

  CacheInterface* Cache() override { return cache_[0].get(); }

  ThreadSynchronizer* GetThreadSynchronizer() {
    return cache_[0]->GetThreadSynchronizerForTesting();
  }

  std::vector<std::unique_ptr<RedisCache>> cache_;
  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats statistics_;
  MockTimer timer_;
  MockMessageHandler handler_;

  std::unique_ptr<TcpServerThreadForTesting> custom_server_;
  static apr_port_t custom_server_port_;
  int redis_port_env_;
  GoogleString redis_host_env_;
};

apr_port_t RedisCacheTest::custom_server_port_ = 0;

// Simple flow of putting in an item, getting it, deleting it.
TEST_F(RedisCacheTest, PutGetDelete) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  CheckPut("Name", "Value");
  CheckGet("Name", "Value");
  CheckNotFound("Another Name");

  CheckPut("Name", "NewValue");
  CheckGet("Name", "NewValue");

  CheckDelete("Name");
  CheckNotFound("Name");

  // We're not running against redis cluster, so we don't expect to ever be
  // redirected, and we should never ask for cluster slots.
  EXPECT_EQ(0, cache_[0]->Redirections());
  EXPECT_EQ(0, cache_[0]->ClusterSlotsFetches());
}

// Make sure curly braces in keys aren't treated specially.
TEST_F(RedisCacheTest, CurlyBraces) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  CheckPut("{1}NameA", "Value1A");
  CheckPut("{2}NameB", "Value2B");
  CheckPut("{2}NameC", "Value2C");

  CheckGet("{1}NameA", "Value1A");
  CheckGet("{2}NameB", "Value2B");
  CheckGet("{2}NameC", "Value2C");
}

// And spaces
TEST_F(RedisCacheTest, Spaces) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  CheckPut("1 NameA", "Value1A");
  CheckPut("2 NameB", "Value2B");
  CheckPut("2 NameC", "Value2C");

  CheckGet("1 NameA", "Value1A");
  CheckGet("2 NameB", "Value2B");
  CheckGet("2 NameC", "Value2C");
}

TEST_F(RedisCacheTest, MultiGet) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);
  TestMultiGet();  // Test from CacheTestBase is just fine.
}

// The server answers only after it has all three requests.
TEST_F(RedisCacheTest, MultiGetIsOneRoundTrip) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(StartBatchServer(
      {{1, "+OK\r\n"}, {3, "$2\r\nv0\r\n$-1\r\n$2\r\nv1\r\n"}}));
  cache_[0]->StartUp();
  Callback* n0 = AddCallback();
  Callback* not_found = AddCallback();
  Callback* n1 = AddCallback();
  IssueMultiGet(n0, "n0", not_found, "not_found", n1, "n1");
  WaitAndCheck(n0, "v0");
  WaitAndCheckNotFound(not_found);
  WaitAndCheck(n1, "v1");
  WaitForCustomServerShutdown();
}

// The connection is lost after the first reply: that value is used, and the
// other keys are reported as not found.
TEST_F(RedisCacheTest, MultiGetLosesConnectionHalfway) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(StartBatchServer({{1, "+OK\r\n"}, {3, "$2\r\nv0\r\n"}}));
  cache_[0]->StartUp();
  Callback* n0 = AddCallback();
  Callback* n1 = AddCallback();
  Callback* n2 = AddCallback();
  IssueMultiGet(n0, "n0", n1, "n1", n2, "n2");
  WaitAndCheck(n0, "v0");
  WaitAndCheckNotFound(n1);
  WaitAndCheckNotFound(n2);
  WaitForCustomServerShutdown();
}

// An error for one key is not found for that key only, and the connection
// stays in use.
TEST_F(RedisCacheTest, MultiGetWithAnErrorForOneKey) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(
      StartBatchServer({{1, "+OK\r\n"},
                        {3, "$2\r\nv0\r\n-ERR no such luck\r\n$2\r\nv2\r\n"},
                        {1, "$2\r\nv3\r\n"}}));
  cache_[0]->StartUp();
  Callback* n0 = AddCallback();
  Callback* n1 = AddCallback();
  Callback* n2 = AddCallback();
  IssueMultiGet(n0, "n0", n1, "n1", n2, "n2");
  WaitAndCheck(n0, "v0");
  WaitAndCheckNotFound(n1);
  WaitAndCheck(n2, "v2");
  CheckGet("n3", "v3");
  WaitForCustomServerShutdown();
}

// A key that has moved to another server of a cluster is looked up again by
// itself, which follows redirections.
TEST_F(RedisCacheTest, MultiGetLooksUpAMovedKeyAgain) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(
      StartBatchServer({{1, "+OK\r\n"},
                        {3, "$2\r\nv0\r\n-MOVED 1 127.0.0.1:1\r\n$2\r\nv2\r\n"},
                        {1, "$2\r\nv1\r\n"}}));
  cache_[0]->StartUp();
  Callback* n0 = AddCallback();
  Callback* n1 = AddCallback();
  Callback* n2 = AddCallback();
  IssueMultiGet(n0, "n0", n1, "n1", n2, "n2");
  WaitAndCheck(n0, "v0");
  WaitAndCheck(n1, "v1");
  WaitAndCheck(n2, "v2");
  WaitForCustomServerShutdown();
}

// The slot mappings are fetched once for a batch, however many of its keys have
// moved. (The server that the keys moved to refuses connections.)
TEST_F(RedisCacheTest, MultiGetFetchesTheSlotMappingsOnce) {
  InitRedisWithCustomServer();
  const GoogleString moved = "-MOVED 1 127.0.0.1:1\r\n";
  ASSERT_TRUE(StartBatchServer(
      {{1, "+OK\r\n"},
       {3, StrCat(moved, moved, moved)},
       {1, moved},
       {1, "*1\r\n*3\r\n:0\r\n:16383\r\n*2\r\n$9\r\n127.0.0.1\r\n:1\r\n"}}));
  cache_[0]->StartUp();
  Callback* n0 = AddCallback();
  Callback* n1 = AddCallback();
  Callback* n2 = AddCallback();
  IssueMultiGet(n0, "n0", n1, "n1", n2, "n2");
  WaitAndCheckNotFound(n0);
  WaitAndCheckNotFound(n1);
  WaitAndCheckNotFound(n2);
  EXPECT_EQ(1, cache_[0]->ClusterSlotsFetches());
  EXPECT_EQ(1, cache_[0]->Redirections());
  WaitForCustomServerShutdown();
}

// The callbacks run in the order of the request and after the last result is in,
// that of a key that had to be looked up again included.
TEST_F(RedisCacheTest, MultiGetCallsBackInOrderWhenAllResultsAreIn) {
  struct OrderCallback : public CacheInterface::Callback {
    OrderCallback(RedisCache* cache, std::vector<GoogleString>* calls)
        : cache(cache), calls(calls) {}
    void Done(CacheInterface::KeyState state) override {
      calls->push_back(
          StrCat(state == CacheInterface::kAvailable ? value().Value() : "none",
                 " ", Integer64ToString(cache->ClusterSlotsFetches())));
    }
    RedisCache* cache;
    std::vector<GoogleString>* calls;
  };
  InitRedisWithCustomServer();
  const GoogleString moved = "-MOVED 1 127.0.0.1:1\r\n";
  ASSERT_TRUE(StartBatchServer(
      {{1, "+OK\r\n"},
       {3, StrCat("$2\r\nv0\r\n", moved, "$2\r\nv2\r\n")},
       {1, moved},
       {1, "*1\r\n*3\r\n:0\r\n:16383\r\n*2\r\n$9\r\n127.0.0.1\r\n:1\r\n"}}));
  cache_[0]->StartUp();
  std::vector<GoogleString> calls;
  OrderCallback n0(cache_[0].get(), &calls);
  OrderCallback n1(cache_[0].get(), &calls);
  OrderCallback n2(cache_[0].get(), &calls);
  auto* request = new CacheInterface::MultiGetRequest;
  request->push_back(CacheInterface::KeyCallback("n0", &n0));
  request->push_back(CacheInterface::KeyCallback("n1", &n1));
  request->push_back(CacheInterface::KeyCallback("n2", &n2));
  cache_[0]->MultiGet(request);
  EXPECT_EQ((std::vector<GoogleString>{"v0 1", "none 1", "v2 1"}), calls);
  WaitForCustomServerShutdown();
}

// Many keys are looked up in groups: the server gets the next group only after
// it has answered the one before.
TEST_F(RedisCacheTest, MultiGetOfManyKeysIsSplitUp) {
  const int kNumKeys = 100;
  const int kGroup = RedisCache::kMaxKeysPerRoundTrip;
  InitRedisWithCustomServer();
  std::vector<RedisBatchServerThread::Step> steps = {{1, "+OK\r\n"}};
  for (int first = 0; first < kNumKeys; first += kGroup) {
    const int size = std::min(kGroup, kNumKeys - first);
    GoogleString replies;
    for (int i = first; i < first + size; ++i) {
      const GoogleString value = StrCat("v", IntegerToString(i));
      StrAppend(&replies, "$", IntegerToString(value.size()), "\r\n", value,
                "\r\n");
    }
    steps.push_back({size, replies});
  }
  ASSERT_TRUE(StartBatchServer(steps));
  cache_[0]->StartUp();
  std::vector<Callback*> callbacks;
  auto* request = new CacheInterface::MultiGetRequest;
  for (int i = 0; i < kNumKeys; ++i) {
    callbacks.push_back(AddCallback());
    request->push_back(CacheInterface::KeyCallback(
        StrCat("k", IntegerToString(i)), callbacks[i]));
  }
  cache_[0]->MultiGet(request);
  for (int i = 0; i < kNumKeys; ++i) {
    WaitAndCheck(callbacks[i], StrCat("v", IntegerToString(i)));
  }
  WaitForCustomServerShutdown();
}

// The timeout is for each reply, not for the batch: a slow server that keeps
// answering is waited for.
TEST_F(RedisCacheTest, MultiGetWaitsForASlowServerThatAnswers) {
  InitRedisWithCustomServer(2 * Timer::kSecondUs);
  ASSERT_TRUE(StartBatchServer({{1, "+OK\r\n"},
                                {3, "$2\r\nv0\r\n", 800},
                                {0, "$2\r\nv1\r\n", 800},
                                {0, "$2\r\nv2\r\n", 800}}));
  cache_[0]->StartUp();
  Callback* n0 = AddCallback();
  Callback* n1 = AddCallback();
  Callback* n2 = AddCallback();
  IssueMultiGet(n0, "n0", n1, "n1", n2, "n2");
  WaitAndCheck(n0, "v0");
  WaitAndCheck(n1, "v1");
  WaitAndCheck(n2, "v2");
  WaitForCustomServerShutdown();
}

TEST_F(RedisCacheTest, BasicInvalid) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  // Check that we honor callback veto on validity.
  CheckPut("nameA", "valueA");
  CheckPut("nameB", "valueB");
  CheckGet("nameA", "valueA");
  CheckGet("nameB", "valueB");
  set_invalid_value("valueA");
  CheckNotFound("nameA");
  CheckGet("nameB", "valueB");
}

TEST_F(RedisCacheTest, GetStatus) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  GoogleString status;
  cache_[0]->GetStatus(&status);

  // Check that some reasonable info is present.
  EXPECT_THAT(status, HasSubstr(cache_[0]->ServerDescription()));
  EXPECT_THAT(status, HasSubstr("redis_version:"));
  EXPECT_THAT(status, HasSubstr("connected_clients:"));
  EXPECT_THAT(status, HasSubstr("tcp_port:"));
  EXPECT_THAT(status, HasSubstr("used_memory:"));
}

// Two following tests are identical and ensure that no keys are leaked between
// tests through shared running Redis server.
TEST_F(RedisCacheTest, TestsAreIsolated1) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  CheckNotFound(kSomeKey);
  CheckPut(kSomeKey, kSomeValue);
}

TEST_F(RedisCacheTest, TestsAreIsolated2) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  CheckNotFound(kSomeKey);
  CheckPut(kSomeKey, kSomeValue);
}

// Test to check multiple redis database(with different index)
TEST_F(RedisCacheTest, TestMultipleDatabases) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[1]);

  CheckPut("key1", "value1");
  // adding same key to second database
  CheckPut(cache_[1].get(), "key1", "value2");

  // checking key entries from databases
  CheckGet("key1", "value1");
  CheckGet(cache_[1].get(), "key1", "value2");

  CheckDelete("key1");

  // checking key deleted from first database
  CheckNotFound("key1");

  // check same key present in second database
  CheckGet(cache_[1].get(), "key1", "value2");
}

class RedisGetRespondingServerThread : public TcpServerThreadForTesting {
 public:
  RedisGetRespondingServerThread(apr_port_t listen_port,
                                 ThreadSystem* thread_system)
      : TcpServerThreadForTesting(listen_port, "redis_get_answering_server",
                                  thread_system) {}

  ~RedisGetRespondingServerThread() override { ShutDown(); }

 private:
  void HandleClientConnection(apr_socket_t* sock) override {
    // See http://redis.io/topics/protocol for details. Request is an array of
    // two bulk strings, answer for GET is a single bulk string.

    // during redis cache startup, Select database command is fired
    // being the first command, it is captured by the mock redis server
    static const char kSelectRequest[] =
        "*2\r\n"
        "$6\r\nSELECT\r\n"
        "$1\r\n0\r\n";
    static const char kSelectAnswer[] = "+OK\r\n";
    apr_size_t answer_size_select = STATIC_STRLEN(kSelectAnswer);

    char requestBuf[STATIC_STRLEN(kSelectRequest) + 1];
    apr_size_t recvSize = sizeof(requestBuf) - 1;

    apr_status_t status = apr_socket_recv(sock, requestBuf, &recvSize);
    EXPECT_EQ(STATIC_STRLEN(kSelectRequest), recvSize);
    requestBuf[recvSize] = 0;
    EXPECT_STREQ(kSelectRequest, requestBuf);
    if (status != APR_SUCCESS) {
      apr_socket_close(sock);
      return;
    }

    apr_socket_send(sock, kSelectAnswer, &answer_size_select);

    static const char kRequest[] =
        "*2\r\n"
        "$3\r\nGET\r\n"
        "$7\r\nSomeKey\r\n";
    static const char kAnswer[] = "$9\r\nSomeValue\r\n";
    apr_size_t answer_size = STATIC_STRLEN(kAnswer);

    char buf[STATIC_STRLEN(kRequest) + 1];
    apr_size_t size = sizeof(buf) - 1;

    status = apr_socket_recv(sock, buf, &size);
    EXPECT_EQ(STATIC_STRLEN(kRequest), size);
    buf[size] = 0;
    EXPECT_STREQ(kRequest, buf);
    if (status == APR_SUCCESS) {
      apr_socket_send(sock, kAnswer, &answer_size);
    }
    apr_socket_close(sock);
  }
};

TEST_F(RedisCacheTest, ReconnectsInstantly) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(StartCustomServer<RedisGetRespondingServerThread>());
  cache_[0]->StartUp();

  CheckGet(kSomeKey, kSomeValue);
  // Server closes connection after processing one request, but cache does not
  // know about that yet.
  WaitForCustomServerShutdown();
  EXPECT_TRUE(Cache()->IsHealthy());

  // Client should not reconnect as it learns about disconnection only when it
  // tries to run the command.
  ASSERT_TRUE(StartCustomServer<RedisGetRespondingServerThread>());
  CheckNotFound(kSomeKey);

  // First reconnection attempt should happen right away.
  EXPECT_TRUE(Cache()->IsHealthy());  // Allow reconnection.
  CheckGet(kSomeKey, kSomeValue);
}

TEST_F(RedisCacheTest, ReconnectsUntilSuccessWithTimeout) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(StartCustomServer<RedisGetRespondingServerThread>());
  cache_[0]->StartUp();

  CheckGet(kSomeKey, kSomeValue);
  // Server closes connection after processing one request, but cache does not
  // know about that yet.
  WaitForCustomServerShutdown();
  EXPECT_TRUE(Cache()->IsHealthy());

  // Let client know that we're disconnected by trying to read.
  CheckNotFound(kSomeKey);

  // Try to reconnect right away after failure.
  EXPECT_TRUE(Cache()->IsHealthy());  // Reconnection is allowed...
  CheckNotFound(kSomeKey);            // ...but it fails.

  // Second attempt, should not reconnect before timeout.
  ASSERT_TRUE(StartCustomServer<RedisGetRespondingServerThread>());
  timer_.AdvanceMs(kReconnectionDelayMs - 1);
  EXPECT_FALSE(Cache()->IsHealthy());  // Reconnection is not allowed.
  CheckNotFound(kSomeKey);

  // Should reconnect after timeout passes.
  timer_.AdvanceMs(1);
  EXPECT_TRUE(Cache()->IsHealthy());  // Reconnection is allowed.
  CheckGet(kSomeKey, kSomeValue);
}

// A write to a peer that has gone away fails that write with EPIPE, so the
// case that made it fails and the binary goes on (issue #899).
TEST_F(RedisCacheTest, WriteToAClosedPeerFailsOnlyThatWrite) {
  int fds[2];
  ASSERT_EQ(0, socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
  close(fds[1]);
  errno = 0;
  EXPECT_EQ(-1, write(fds[0], "x", 1));
  EXPECT_EQ(EPIPE, errno);
  close(fds[0]);
}

TEST_F(RedisCacheTest, ReconnectsIfStartUpFailed) {
  InitRedisWithCustomServer();
  cache_[0]->StartUp();

  // Client already knows that connection failed.
  EXPECT_FALSE(Cache()->IsHealthy());
  CheckNotFound(kSomeKey);

  // Should not reconnect before timeout.
  ASSERT_TRUE(StartCustomServer<RedisGetRespondingServerThread>());
  timer_.AdvanceMs(kReconnectionDelayMs - 1);
  EXPECT_FALSE(Cache()->IsHealthy());  // Reconnection is not allowed.
  CheckNotFound(kSomeKey);

  // Should reconnect after timeout passes.
  timer_.AdvanceMs(1);
  EXPECT_TRUE(Cache()->IsHealthy());  // Reconnection is allowed.
  CheckGet(kSomeKey, kSomeValue);
}

TEST_F(RedisCacheTest, DoesNotReconnectAfterShutdown) {
  if (!PrepareRedisOrSkip()) {
    return;
  }
  InitRedisWithCustomDatabaseIndex(kRealServerDatabaseIndex[0]);

  CheckPut(kSomeKey, kSomeValue);
  CheckGet(kSomeKey, kSomeValue);
  EXPECT_TRUE(Cache()->IsHealthy());

  Cache()->ShutDown();
  timer_.AdvanceMs(kReconnectionDelayMs);

  EXPECT_FALSE(Cache()->IsHealthy());  // Reconnection is not allowed.
  CheckNotFound(kSomeKey);
}

// One CLUSTER SLOTS entry: slots [start, end] served by host:port.
GoogleString ClusterSlotsEntry(const GoogleString& start,
                               const GoogleString& end,
                               const GoogleString& host,
                               const GoogleString& port) {
  return StrCat("*3\r\n:", start, "\r\n:", end, "\r\n*2\r\n$",
                IntegerToString(host.size()), "\r\n", host, "\r\n:", port,
                "\r\n");
}

TEST_F(RedisCacheTest, RedirectionToAnInvalidPortIsIgnored) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(StartScriptedServer({"+OK\r\n", "-MOVED 1 127.0.0.1:0\r\n"}));
  cache_[0]->StartUp();
  CheckNotFound(kSomeKey);
  EXPECT_EQ(1u, ConnectionCount());
}

TEST_F(RedisCacheTest, RedirectionToAnEmptyHostIsIgnored) {
  InitRedisWithCustomServer();
  ASSERT_TRUE(StartScriptedServer({"+OK\r\n", "-MOVED 1 :6379\r\n"}));
  cache_[0]->StartUp();
  CheckNotFound(kSomeKey);
  EXPECT_EQ(1u, ConnectionCount());
}

TEST_F(RedisCacheTest, ClusterSlotsWithAValidRangeIsUsed) {
  GetRedirectedThenMapped(
      StrCat("*1\r\n", ClusterSlotsEntry("0", "16383", "127.0.0.1", "2")));
  EXPECT_EQ(1u, ClusterMappingCount());
}

TEST_F(RedisCacheTest, ClusterSlotsWithAnOversizedSlotIsRejected) {
  // 2^32 + 5 would wrap to 5 in an int.
  GetRedirectedThenMapped(
      StrCat("*1\r\n", ClusterSlotsEntry("0", "4294967301", "127.0.0.1", "2")));
  EXPECT_EQ(0u, ClusterMappingCount());
}

TEST_F(RedisCacheTest, ClusterSlotsWithANegativeSlotIsRejected) {
  GetRedirectedThenMapped(
      StrCat("*1\r\n", ClusterSlotsEntry("-1", "5", "127.0.0.1", "2")));
  EXPECT_EQ(0u, ClusterMappingCount());
}

TEST_F(RedisCacheTest, ClusterSlotsWithPortZeroIsRejected) {
  GetRedirectedThenMapped(
      StrCat("*1\r\n", ClusterSlotsEntry("0", "5", "127.0.0.1", "0")));
  EXPECT_EQ(0u, ClusterMappingCount());
}

TEST_F(RedisCacheTest, ClusterSlotsWithAnOversizedPortIsRejected) {
  GetRedirectedThenMapped(
      StrCat("*1\r\n", ClusterSlotsEntry("0", "5", "127.0.0.1", "65536")));
  EXPECT_EQ(0u, ClusterMappingCount());
}

TEST_F(RedisCacheTest, ClusterSlotsWithAnEmptyHostIsRejected) {
  GetRedirectedThenMapped(
      StrCat("*1\r\n", ClusterSlotsEntry("0", "5", "", "2")));
  EXPECT_EQ(0u, ClusterMappingCount());
}

TEST_F(RedisCacheTest, ClusterConnectionsAreCapped) {
  // A slot mapping naming more servers than the cap: one slot each, every
  // one on its own port.
  const size_t servers = MaxClusterConnections() + 8;
  GoogleString reply = StrCat("*", IntegerToString(servers), "\r\n");
  for (size_t i = 0; i < servers; ++i) {
    const GoogleString slot = IntegerToString(i);
    StrAppend(&reply, ClusterSlotsEntry(slot, slot, "127.0.0.1",
                                        IntegerToString(20000 + i)));
  }
  GetRedirectedThenMapped(reply);
  EXPECT_LE(ConnectionCount(), MaxClusterConnections());
}

TEST_F(RedisCacheTest, RejectedClusterSlotsOpenNoConnections) {
  // A slot mapping naming as many servers as the cap does not fit next to
  // the two connections already open, so it is rejected as a whole.
  const size_t servers = MaxClusterConnections();
  GoogleString oversized = StrCat("*", IntegerToString(servers), "\r\n");
  for (size_t i = 0; i < servers; ++i) {
    const GoogleString slot = IntegerToString(i);
    StrAppend(&oversized, ClusterSlotsEntry(slot, slot, "127.0.0.1",
                                            IntegerToString(20000 + i)));
  }
  const GoogleString valid =
      StrCat("*1\r\n", ClusterSlotsEntry("0", "16383", "127.0.0.1", "2"));
  InitRedisWithCustomServer();
  ASSERT_TRUE(
      StartScriptedServer({"+OK\r\n", "-MOVED 1 127.0.0.1:1\r\n", oversized,
                           "-MOVED 1 127.0.0.1:1\r\n", valid}));
  cache_[0]->StartUp();
  CheckNotFound(kSomeKey);
  EXPECT_EQ(0u, ClusterMappingCount());
  // The main connection and the redirection target.
  EXPECT_EQ(2u, ConnectionCount());

  // A later valid mapping is still accepted.
  CheckNotFound(kSomeKey);
  WaitForCustomServerShutdown();
  EXPECT_EQ(1u, ClusterMappingCount());
  EXPECT_EQ(3u, ConnectionCount());
}

// The server takes the new connection of a client that reconnects, and never
// answers the SELECT on it. The operation gives up after its timeout, and the
// next one connects again.
TEST_F(RedisCacheTest, ReconnectsAfterATimeoutDuringDatabaseSelection) {
  const std::vector<GoogleString> kSelectThenValue = {
      "+OK\r\n", StrCat("$9\r\n", kSomeValue, "\r\n")};
  const int kSelectTimeoutUs = Timer::kSecondUs;
  InitRedisWithCustomServer(kSelectTimeoutUs);
  ASSERT_TRUE(StartScriptedServer(kSelectThenValue));
  cache_[0]->StartUp();
  CheckGet(kSomeKey, kSomeValue);

  // The server closed the connection; this request finds that out.
  // The second server waits for a second request before it answers, and the
  // client sends none before it has the answer to its SELECT.
  ASSERT_TRUE(StartBatchServer({{2, "+OK\r\n"}}));
  CheckNotFound(kSomeKey);
  EXPECT_TRUE(Cache()->IsHealthy());

  PosixTimer timer;
  const int64 started_at_us = timer.NowUs();
  CheckNotFound(kSomeKey);
  EXPECT_GE(timer.NowUs() - started_at_us,
            kSelectTimeoutUs - 20 * Timer::kMsUs);

  ASSERT_TRUE(StartScriptedServer(kSelectThenValue));
  EXPECT_TRUE(Cache()->IsHealthy());
  CheckGet(kSomeKey, kSomeValue);
}

// This server always waits until connection is received to avoid race
// condition between server destruction and accepting connection (like in
// ShutDownDuringConnection). Other servers do not do that because tests
// actually rely on their answers to client.
class RedisNotRespondingServerThread : public TcpServerThreadForTesting {
 public:
  RedisNotRespondingServerThread(apr_port_t listen_port,
                                 ThreadSystem* thread_system)
      : TcpServerThreadForTesting(listen_port, "redis_not_responding_server",
                                  thread_system),
        connection_received_(thread_system) {}

  ~RedisNotRespondingServerThread() override {
    connection_received_.Wait();
    ShutDown();
  }

 protected:
  void HandleClientConnection(apr_socket_t* sock) override {
    // Do nothing, socket will be closed in destructor
    connection_received_.Notify();
  }

 private:
  WorkerTestBase::SyncPoint connection_received_;
};

// This server always waits until connection is received to avoid race
// condition between server destruction and accepting connection (like in
// ShutDownDuringConnection). Other servers do not do that because tests
// actually rely on their answers to client.
class RedisNotRespondingOperationTimeoutServerThread
    : public TcpServerThreadForTesting {
 public:
  RedisNotRespondingOperationTimeoutServerThread(apr_port_t listen_port,
                                                 ThreadSystem* thread_system)
      : TcpServerThreadForTesting(listen_port, "redis_not_responding_server",
                                  thread_system),
        connection_received_(thread_system) {}

  ~RedisNotRespondingOperationTimeoutServerThread() override {
    connection_received_.Wait();
    ShutDown();
  }

 protected:
  void HandleClientConnection(apr_socket_t* sock) override {
    // Do nothing, socket will be closed in destructor

    // during redis cache startup, Select database command is fired
    // being the first command, it is captured by the mock redis server
    static const char kSelectRequest[] =
        "*2\r\n"
        "$6\r\nSELECT\r\n"
        "$1\r\n0\r\n";
    static const char kSelectAnswer[] = "+OK\r\n";
    apr_size_t answer_size_select = STATIC_STRLEN(kSelectAnswer);

    char requestBuf[STATIC_STRLEN(kSelectRequest) + 1];
    apr_size_t recvSize = sizeof(requestBuf) - 1;

    apr_socket_recv(sock, requestBuf, &recvSize);
    EXPECT_EQ(STATIC_STRLEN(kSelectRequest), recvSize);
    requestBuf[recvSize] = 0;
    EXPECT_STREQ(kSelectRequest, requestBuf);

    apr_socket_send(sock, kSelectAnswer, &answer_size_select);
    connection_received_.Notify();
  }

 private:
  WorkerTestBase::SyncPoint connection_received_;
};

// These constants are for timeout tests.
namespace {
// Experiments showed that I/O functions on Linux may sometimes time out
// slightly earlier than configured. It does not look like precision or
// rounding error; waking up recv() 2ms earlier has probability around 0.7%.
// That is partially leveraged by the fact that we have a bunch of code around
// I/O in RedisCache, but probability is still non-zero (0.05%). Probability
// of 1ms gap in RedisCacheOperationTimeouTest was around 5% at the time it was
// written. On a loaded shared host timer jitter is larger still (a 100ms
// timeout was measured at 93.5ms). The floor only guards against the operation
// returning early, so a generous allowance of 20ms costs nothing: the tests
// still fail if the operation returns well before its timeout.
const int kTimedOutOperationMinTimeUs = kTimeoutUs - 20 * Timer::kMsUs;

// Upper gap is bigger because taking more time than time out is expected.
// On top of that, a loaded CI host or a sanitizer build can stall the process
// for several hundred milliseconds inside the timed operation, so the old
// 50 ms allowance still flaked. A full second absorbs those stalls while the
// tests still fail if the operation hangs.
const int kTimedOutOperationMaxTimeUs = kTimeoutUs + Timer::kSecondUs;

// We want timeout to be significantly greater than measuring gap.
static_assert(kTimeoutUs >= 60 * Timer::kMsUs,
              "kTimeoutUs is smaller than measuring gap");
}  // namespace

TEST_F(RedisCacheTest, ConnectionTimeout) {
  InitRedisWithUnreachableServer();
  PosixTimer timer;
  int64 started_at_us = timer.NowUs();
  cache_[0]->StartUp();  // Should try to connect as well.
  int64 waited_for_us = timer.NowUs() - started_at_us;
  EXPECT_FALSE(cache_[0]->IsHealthy());
  EXPECT_GE(waited_for_us, kTimedOutOperationMinTimeUs);
  EXPECT_LE(waited_for_us, kTimedOutOperationMaxTimeUs);
}

class GetRequestThread : public ThreadSystem::Thread {
 public:
  GetRequestThread(CacheInterface* cache, ThreadSystem* system)
      : ThreadSystem::Thread(system, "get_request_thread",
                             ThreadSystem::kJoinable),
        cache_(cache),
        check_called_(false) {}

  void Run() override { cache_->Get(kSomeKey, &callback_); }

  void CheckLookupResult(CacheInterface::KeyState expected_state) {
    check_called_ = true;
    Join();
    EXPECT_TRUE(callback_.called());
    EXPECT_EQ(callback_.state(), expected_state);
    if (expected_state == CacheInterface::kAvailable) {
      EXPECT_STREQ(callback_.value().Value(), kSomeValue);
    }
  }

  ~GetRequestThread() override {
    EXPECT_TRUE(check_called_)
        << "CheckLookupResult() was not called on GetRequestThread";
  }

 private:
  CacheInterface* cache_;
  CacheInterface::SynchronousCallback callback_;
  bool check_called_;
};

TEST_F(RedisCacheTest, IsHealthyDoesNotBlock) {
  InitRedisWithCustomServer();
  StartCustomServer<RedisGetRespondingServerThread>();
  cache_[0]->StartUp();

  // enabling thread synchronizer after cache start up because
  // cache startup fires redis command to select redis database
  // and this execution interferes with the test thread synchronization
  GetThreadSynchronizer()->EnableForPrefix("RedisCommand.After");

  GetRequestThread thread(Cache(), thread_system_.get());
  ASSERT_TRUE(thread.Start());
  GetThreadSynchronizer()->Wait("RedisCommand.After.Signal");

  // Check that IsHealthy() returns even when operation is in progress.
  Cache()->IsHealthy();

  GetThreadSynchronizer()->Signal("RedisCommand.After.Wait");
  thread.CheckLookupResult(CacheInterface::kAvailable);
}

TEST_F(RedisCacheTest, ConnectionFastFail) {
  InitRedisWithCustomServer();
  StartCustomServer<RedisGetRespondingServerThread>();
  GetThreadSynchronizer()->EnableForPrefix("RedisConnect.After");
  cache_[0]->StartUp(/* connect_now */ false);

  EXPECT_TRUE(Cache()->IsHealthy());
  GetRequestThread thread(Cache(), thread_system_.get());
  ASSERT_TRUE(thread.Start());
  GetThreadSynchronizer()->Wait("RedisConnect.After.Signal");

  EXPECT_FALSE(Cache()->IsHealthy());  // Connection is in progress.

  // Check that Get() returns immediately. Two times becase first call may
  // theoretically override cache's state (real bug).
  for (int iter = 1; iter <= 2; iter++) {
    CheckNotFound(kSomeKey);
  }

  GetThreadSynchronizer()->Signal("RedisConnect.After.Wait");
  thread.CheckLookupResult(CacheInterface::kAvailable);

  // Now that thread is terminated, connection is established, cache should be
  // healthy again.
  EXPECT_TRUE(Cache()->IsHealthy());
}

TEST_F(RedisCacheTest, ShutDownDuringConnection) {
  InitRedisWithCustomServer();
  StartCustomServer<RedisNotRespondingServerThread>();
  GetThreadSynchronizer()->EnableForPrefix("RedisConnect.After");
  cache_[0]->StartUp(/* connect_now */ false);

  EXPECT_TRUE(Cache()->IsHealthy());
  GetRequestThread thread(Cache(), thread_system_.get());
  ASSERT_TRUE(thread.Start());
  GetThreadSynchronizer()->Wait("RedisConnect.After.Signal");

  Cache()->ShutDown();

  GetThreadSynchronizer()->Signal("RedisConnect.After.Wait");
  thread.CheckLookupResult(CacheInterface::kNotFound);

  // Cache potentially may want to reconnect, so we advance timer to ensure that
  // it does not want to.
  timer_.AdvanceMs(kReconnectionDelayMs);
  EXPECT_FALSE(Cache()->IsHealthy());
}

// All RedisCacheOperationTimeoutTests start with a cache connected to a server
// which accepts single connection and does not answer until test is finished.
// The test calls a single command. If the timeout handling is correct, it times
// out and the test terminates correctly. If the timeout handling is not
// correct, the test hangs.
class RedisCacheOperationTimeoutTest : public RedisCacheTest {
 protected:
  void SetUp() override {
    InitRedisWithCustomServer(kTimeoutUs);
    CHECK(StartCustomServer<RedisNotRespondingOperationTimeoutServerThread>());
    cache_[0]->StartUp();
  }

  // Times only the operation under test and checks that it did not return
  // before the operation timeout fired. There is deliberately no upper
  // bound: the client timeout itself fires on time (its error log line
  // proves it), but a loaded CI host can stall the process for seconds
  // before control returns here, and an upper bound billed those stalls to
  // the operation and flaked the test (issue #317). A genuinely hung
  // operation still trips Bazel's test timeout.
  template <class Operation>
  void CheckOperationTimesOut(Operation operation) {
    PosixTimer timer;
    int64 started_at_us = timer.NowUs();
    operation();
    int64 waited_for_us = timer.NowUs() - started_at_us;
    EXPECT_GE(waited_for_us, kTimedOutOperationMinTimeUs);
  }
};

TEST_F(RedisCacheOperationTimeoutTest, Get) {
  CheckOperationTimesOut([this] { CheckNotFound("Key"); });
}

TEST_F(RedisCacheOperationTimeoutTest, MultiGet) {
  CheckOperationTimesOut([this] {
    Callback* n0 = AddCallback();
    Callback* n1 = AddCallback();
    Callback* n2 = AddCallback();
    IssueMultiGet(n0, "n0", n1, "n1", n2, "n2");
    WaitAndCheckNotFound(n0);
    WaitAndCheckNotFound(n1);
    WaitAndCheckNotFound(n2);
  });
}

TEST_F(RedisCacheOperationTimeoutTest, Put) {
  CheckOperationTimesOut([this] { CheckPut("Key", "Value"); });
}

TEST_F(RedisCacheOperationTimeoutTest, Delete) {
  CheckOperationTimesOut([this] { CheckDelete("Key"); });
}

// Answers each connection like a server that requires AUTH: records the
// requests it reads, accepts AUTH and SELECT, answers one GET and closes.
class RedisAuthRecordingServerThread : public TcpServerThreadForTesting {
 public:
  RedisAuthRecordingServerThread(apr_port_t listen_port,
                                 ThreadSystem* thread_system,
                                 std::vector<std::vector<GoogleString>>* seen,
                                 std::mutex* seen_mutex)
      : TcpServerThreadForTesting(listen_port, "redis_auth_recording_server",
                                  thread_system),
        seen_(seen),
        seen_mutex_(seen_mutex) {}

  ~RedisAuthRecordingServerThread() override { ShutDown(); }

 private:
  void HandleClientConnection(apr_socket_t* sock) override {
    static const char* const kAnswers[] = {"+OK\r\n", "+OK\r\n",
                                           "$9\r\nSomeValue\r\n"};
    std::vector<GoogleString> requests;
    for (const char* answer : kAnswers) {
      char buf[4096];
      apr_size_t size = sizeof(buf);
      if (apr_socket_recv(sock, buf, &size) != APR_SUCCESS) {
        break;
      }
      requests.emplace_back(buf, size);
      apr_size_t answer_size = strlen(answer);
      apr_socket_send(sock, answer, &answer_size);
    }
    {
      std::lock_guard<std::mutex> lock(*seen_mutex_);
      seen_->push_back(std::move(requests));
    }
    apr_socket_close(sock);
  }

  std::vector<std::vector<GoogleString>>* seen_;
  std::mutex* seen_mutex_;
};

// Rejects every AUTH with -WRONGPASS and counts the connections it accepts.
class RedisAuthRejectingServerThread : public TcpServerThreadForTesting {
 public:
  RedisAuthRejectingServerThread(apr_port_t listen_port,
                                 ThreadSystem* thread_system,
                                 std::atomic<int>* connections)
      : TcpServerThreadForTesting(listen_port, "redis_auth_rejecting_server",
                                  thread_system),
        connections_(connections) {}

  ~RedisAuthRejectingServerThread() override { ShutDown(); }

 private:
  void HandleClientConnection(apr_socket_t* sock) override {
    static const char kAnswer[] =
        "-WRONGPASS invalid username-password pair or user is disabled.\r\n";
    char buf[4096];
    apr_size_t size = sizeof(buf);
    if (apr_socket_recv(sock, buf, &size) == APR_SUCCESS) {
      ++*connections_;
      apr_size_t answer_size = STATIC_STRLEN(kAnswer);
      apr_socket_send(sock, kAnswer, &answer_size);
    }
    apr_socket_close(sock);
  }

  std::atomic<int>* connections_;
};

TEST_F(RedisCacheTest, RejectedAuthIsNotFoundBacksOffAndDoesNotLogPassword) {
  const GoogleString password = "pw-rejected-3d9e";
  std::atomic<int> connections{0};
  cache_.emplace_back(new RedisCache(
      "localhost", custom_server_port_, thread_system_.get(), &handler_,
      &timer_, kReconnectionDelayMs, kScriptedServerTimeoutUs, &statistics_,
      kDatabaseIndex, kTTLSec));
  cache_[0]->SetCredentials("alice", password);
  custom_server_ = std::make_unique<RedisAuthRejectingServerThread>(
      custom_server_port_, thread_system_.get(), &connections);
  ASSERT_TRUE(custom_server_->Start());
  ASSERT_EQ(custom_server_port_, custom_server_->GetListeningPort());
  cache_[0]->StartUp();

  CheckNotFound(kSomeKey);
  EXPECT_EQ(1, connections.load());
  // Within the reconnection delay no further attempt is made: the server
  // is gone after one connection, so an attempt would log a connect error.
  const int messages_before = handler_.TotalMessages();
  CheckNotFound(kSomeKey);
  CheckNotFound(kSomeKey);
  EXPECT_EQ(1, connections.load());
  EXPECT_EQ(messages_before, handler_.TotalMessages());
  // After the delay exactly one more attempt happens (the scripted server
  // serves a single connection, so start a fresh one).
  WaitForCustomServerShutdown();
  custom_server_ = std::make_unique<RedisAuthRejectingServerThread>(
      custom_server_port_, thread_system_.get(), &connections);
  ASSERT_TRUE(custom_server_->Start());
  ASSERT_EQ(custom_server_port_, custom_server_->GetListeningPort());
  timer_.AdvanceMs(kReconnectionDelayMs + 1);
  CheckNotFound(kSomeKey);
  EXPECT_EQ(2, connections.load());

  GoogleString log;
  StringWriter writer(&log);
  handler_.Dump(&writer);
  EXPECT_THAT(log, HasSubstr("AUTH rejected"));
  EXPECT_THAT(log, ::testing::Not(HasSubstr(password)));
  WaitForCustomServerShutdown();
}

TEST_F(RedisCacheTest, AuthWithPassword) {
  AuthEnv env;
  if (!PrepareAuthOrSkip(&env)) {
    return;
  }
  InitRedisWithCredentials(redis_host_env_, env.port, "", env.password);
  CheckPut("AuthKey", "AuthValue");
  CheckGet("AuthKey", "AuthValue");
  CheckDelete("AuthKey");
  CheckNotFound("AuthKey");
}

TEST_F(RedisCacheTest, AuthWithAclUser) {
  AuthEnv env;
  if (!PrepareAuthOrSkip(&env)) {
    return;
  }
  InitRedisWithCredentials(redis_host_env_, env.port, env.user,
                           env.user_password);
  CheckPut("AclKey", "AclValue");
  CheckGet("AclKey", "AclValue");
  CheckDelete("AclKey");
}

TEST_F(RedisCacheTest, AuthWithWrongPasswordFailsAndDoesNotLogIt) {
  AuthEnv env;
  if (!PrepareAuthOrSkip(&env)) {
    return;
  }
  const GoogleString wrong = "not-the-password-0b1c";
  InitRedisWithCredentials(redis_host_env_, env.port, "", wrong);
  CheckPut("WrongKey", "WrongValue");
  CheckNotFound("WrongKey");
  EXPECT_GT(handler_.TotalMessages(), 0);
  GoogleString log;
  StringWriter writer(&log);
  handler_.Dump(&writer);
  EXPECT_THAT(log, HasSubstr("AUTH"));
  EXPECT_THAT(log, ::testing::Not(HasSubstr(wrong)));
  EXPECT_THAT(log, ::testing::Not(HasSubstr(env.password)));
}

TEST_F(RedisCacheTest, WithoutCredentialsAuthServerIsRefused) {
  AuthEnv env;
  if (!PrepareAuthOrSkip(&env)) {
    return;
  }
  InitRedisWithCredentials(redis_host_env_, env.port, "", "");
  CheckPut("NoAuthKey", "NoAuthValue");
  CheckNotFound("NoAuthKey");
}

TEST_F(RedisCacheTest, AuthOverUnixSocket) {
  AuthEnv env;
  if (!PrepareAuthOrSkip(&env)) {
    return;
  }
  if (env.socket.empty()) {
    LOG(ERROR) << "Skipped: $REDIS_AUTH_SOCKET is not set.";
    return;
  }
  InitRedisWithCredentials(env.socket, ExternalServerSpec::kUnixSocketPort,
                           env.user, env.user_password);
  EXPECT_EQ(StrCat("unix:", env.socket), cache_[0]->ServerDescription());
  CheckPut("SocketKey", "SocketValue");
  CheckGet("SocketKey", "SocketValue");
  CheckDelete("SocketKey");
}

TEST_F(RedisCacheTest, ReconnectAuthenticatesAgain) {
  std::vector<std::vector<GoogleString>> seen;
  std::mutex seen_mutex;
  cache_.emplace_back(new RedisCache(
      "localhost", custom_server_port_, thread_system_.get(), &handler_,
      &timer_, kReconnectionDelayMs, kScriptedServerTimeoutUs, &statistics_,
      kDatabaseIndex, kTTLSec));
  cache_[0]->SetCredentials("alice", "pw-4f2a");
  auto start_server = [&] {
    WaitForCustomServerShutdown();
    custom_server_ = std::make_unique<RedisAuthRecordingServerThread>(
        custom_server_port_, thread_system_.get(), &seen, &seen_mutex);
    ASSERT_TRUE(custom_server_->Start());
    ASSERT_EQ(custom_server_port_, custom_server_->GetListeningPort());
  };
  start_server();
  cache_[0]->StartUp();
  CheckGet(kSomeKey, kSomeValue);

  // The server closed the connection after one GET; the next request finds
  // that out, and the one after reconnects, which must authenticate again.
  WaitForCustomServerShutdown();
  start_server();
  CheckNotFound(kSomeKey);
  EXPECT_TRUE(Cache()->IsHealthy());
  CheckGet(kSomeKey, kSomeValue);
  WaitForCustomServerShutdown();

  std::lock_guard<std::mutex> lock(seen_mutex);
  ASSERT_EQ(2u, seen.size());
  for (const std::vector<GoogleString>& connection : seen) {
    ASSERT_GE(connection.size(), 2u);
    // Two-argument form, AUTH first, SELECT only after it.
    EXPECT_EQ(
        "*3\r\n$4\r\nAUTH\r\n$5\r\nalice\r\n$7\r\npw-4f2a\r\n", connection[0]);
    EXPECT_THAT(connection[1], HasSubstr("SELECT"));
  }
}

TEST_F(RedisCacheTest, PasswordOnlyAuthUsesSingleArgumentForm) {
  std::vector<std::vector<GoogleString>> seen;
  std::mutex seen_mutex;
  cache_.emplace_back(new RedisCache(
      "localhost", custom_server_port_, thread_system_.get(), &handler_,
      &timer_, kReconnectionDelayMs, kScriptedServerTimeoutUs, &statistics_,
      kDatabaseIndex, kTTLSec));
  cache_[0]->SetCredentials("", "pw-4f2a");
  custom_server_ = std::make_unique<RedisAuthRecordingServerThread>(
      custom_server_port_, thread_system_.get(), &seen, &seen_mutex);
  ASSERT_TRUE(custom_server_->Start());
  ASSERT_EQ(custom_server_port_, custom_server_->GetListeningPort());
  cache_[0]->StartUp();
  CheckGet(kSomeKey, kSomeValue);
  WaitForCustomServerShutdown();
  std::lock_guard<std::mutex> lock(seen_mutex);
  ASSERT_EQ(1u, seen.size());
  ASSERT_GE(seen[0].size(), 1u);
  EXPECT_EQ("*2\r\n$4\r\nAUTH\r\n$7\r\npw-4f2a\r\n", seen[0][0]);
}

// RedisTTLSec (archived upstream issue apache/incubator-pagespeed-mod#1704):
// with a TTL configured, a write sets that expiry on the key (SETEX), so
// Redis reports the keys as expiring. This covers the cache's own writes;
// the directive's parsing and hand-off to the cache are not exercised here.
TEST_F(RedisCacheTest, ConfiguredTtlIsSetOnEachWrite) {
  std::vector<std::vector<GoogleString>> seen;
  std::mutex seen_mutex;
  cache_.emplace_back(
      new RedisCache("localhost", custom_server_port_, thread_system_.get(),
                     &handler_, &timer_, kReconnectionDelayMs,
                     kScriptedServerTimeoutUs, &statistics_, kDatabaseIndex,
                     /* ttl_sec= */ 3600));
  custom_server_ = std::make_unique<RedisAuthRecordingServerThread>(
      custom_server_port_, thread_system_.get(), &seen, &seen_mutex);
  ASSERT_TRUE(custom_server_->Start());
  ASSERT_EQ(custom_server_port_, custom_server_->GetListeningPort());
  cache_[0]->StartUp();
  CheckPut(kSomeKey, kSomeValue);
  CheckGet(kSomeKey, kSomeValue);
  WaitForCustomServerShutdown();
  std::lock_guard<std::mutex> lock(seen_mutex);
  ASSERT_EQ(1u, seen.size());
  ASSERT_GE(seen[0].size(), 2u);
  EXPECT_THAT(seen[0][0], HasSubstr("SELECT"));
  EXPECT_EQ(
      "*4\r\n$5\r\nSETEX\r\n$7\r\nSomeKey\r\n$4\r\n3600\r\n"
      "$9\r\nSomeValue\r\n",
      seen[0][1]);
}

// Without RedisTTLSec a write sets no expiry, leaving eviction to the
// server's own policy.
TEST_F(RedisCacheTest, WithoutATtlAWriteSetsNoExpiry) {
  std::vector<std::vector<GoogleString>> seen;
  std::mutex seen_mutex;
  cache_.emplace_back(new RedisCache(
      "localhost", custom_server_port_, thread_system_.get(), &handler_,
      &timer_, kReconnectionDelayMs, kScriptedServerTimeoutUs, &statistics_,
      kDatabaseIndex, kTTLSec));
  custom_server_ = std::make_unique<RedisAuthRecordingServerThread>(
      custom_server_port_, thread_system_.get(), &seen, &seen_mutex);
  ASSERT_TRUE(custom_server_->Start());
  ASSERT_EQ(custom_server_port_, custom_server_->GetListeningPort());
  cache_[0]->StartUp();
  CheckPut(kSomeKey, kSomeValue);
  CheckGet(kSomeKey, kSomeValue);
  WaitForCustomServerShutdown();
  std::lock_guard<std::mutex> lock(seen_mutex);
  ASSERT_EQ(1u, seen.size());
  ASSERT_GE(seen[0].size(), 2u);
  EXPECT_EQ("*3\r\n$3\r\nSET\r\n$7\r\nSomeKey\r\n$9\r\nSomeValue\r\n",
            seen[0][1]);
}

}  // namespace net_instaweb

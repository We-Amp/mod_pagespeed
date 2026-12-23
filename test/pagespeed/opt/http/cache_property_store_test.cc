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

// Unit test for CachePropertyStore.

#include "pagespeed/opt/http/cache_property_store.h"

#include <cstddef>
#include <memory>

#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/callback.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/opt/http/abstract_property_store_get_callback.h"
#include "pagespeed/opt/http/property_cache.pb.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/opt/http/mock_property_page.h"

namespace net_instaweb {

namespace {

const size_t kMaxCacheSize = 200;
const char kCohortName1[] = "cohort1";
const char kCohortName2[] = "cohort2";
const char kUrl[] = "www.test.com/sample.html";
// The populated message the fixtures Put: one property, name prop1, body
// value1. The proto is LITE_RUNTIME, so it has no text format; the old
// fixtures parsed a text-format string with the wire parser and always
// stored an empty message.
PropertyCacheValues MakeParsableValues() {
  PropertyCacheValues values;
  PropertyValueProtobuf* property = values.add_value();
  property->set_name("prop1");
  property->set_body("value1");
  return values;
}
const char kNonParsableContent[] = "random";
const char kOptionsSignatureHash[] = "hash";
const char kCacheKeySuffix[] = "CacheKeySuffix";

}  // namespace

// Counts the lookups that reach the cache, one for each Get or MultiGet.
class RequestCountingCache : public LRUCache {
 public:
  explicit RequestCountingCache(size_t max_size) : LRUCache(max_size) {}

  void Get(const GoogleString& key, Callback* callback) override {
    ++num_requests_;
    LRUCache::Get(key, callback);
  }

  void MultiGet(MultiGetRequest* request) override {
    ++num_requests_;
    for (KeyCallback& key_callback : *request) {
      LRUCache::Get(key_callback.key, key_callback.callback);
    }
    delete request;
  }

  int num_requests() const { return num_requests_; }

 private:
  int num_requests_ = 0;
};

class CachePropertyStoreTest : public testing::Test {
 public:
  CachePropertyStoreTest()
      : lru_cache_(kMaxCacheSize),
        thread_system_(Platform::CreateThreadSystem()),
        stats_(thread_system_.get()),
        timer_(thread_system_->NewMutex(), MockTimer::kApr_5_2010_ms),
        cache_property_store_("test/", &lru_cache_, &timer_, &stats_,
                              thread_system_.get()),
        property_cache_(&cache_property_store_, &timer_, &stats_,
                        thread_system_.get()),
        num_callback_with_false_called_(0),
        num_callback_with_true_called_(0),
        cache_lookup_status_(false) {
    PropertyCache::InitCohortStats(kCohortName1, &stats_);
    PropertyStoreGetCallback::InitStats(&stats_);
    cohort_ = property_cache_.AddCohort(kCohortName1);
    cache_property_store_.AddCohort(kCohortName1);
    cohort_list_.push_back(cohort_);
  }

  void SetUp() override {
    page_ = std::make_unique<MockPropertyPage>(

        thread_system_.get(), &property_cache_, kUrl, kOptionsSignatureHash,
        kCacheKeySuffix);
    property_cache_.Read(page_.get());
  }

  void ResultCallback(bool result) {
    cache_lookup_status_ = result;
    if (result) {
      ++num_callback_with_true_called_;
    } else {
      ++num_callback_with_false_called_;
    }
  }

  bool ExecuteGet(PropertyPage* page) {
    AbstractPropertyStoreGetCallback* callback = nullptr;
    cache_property_store_.Get(
        kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohort_list_, page,
        NewCallback(this, &CachePropertyStoreTest::ResultCallback), &callback);
    callback->DeleteWhenDone();
    return cache_lookup_status_;
  }

 protected:
  LRUCache lru_cache_;
  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats stats_;
  MockTimer timer_;
  CachePropertyStore cache_property_store_;
  PropertyCache property_cache_;
  const PropertyCache::Cohort* cohort_;
  PropertyCache::CohortVector cohort_list_;
  std::unique_ptr<MockPropertyPage> page_;
  int num_callback_with_false_called_;
  int num_callback_with_true_called_;
  bool cache_lookup_status_;

 private:
  CachePropertyStoreTest(const CachePropertyStoreTest&) = delete;
  CachePropertyStoreTest& operator=(const CachePropertyStoreTest&) = delete;
};

TEST_F(CachePropertyStoreTest, TestNoResultAvailable) {
  EXPECT_FALSE(ExecuteGet(page_.get()));
  EXPECT_EQ(CacheInterface::kNotFound, page_->GetCacheState(cohort_));
  EXPECT_EQ(1, num_callback_with_false_called_);
  EXPECT_EQ(0, num_callback_with_true_called_);
}

TEST_F(CachePropertyStoreTest, TestResultAvailable) {
  PropertyCacheValues values = MakeParsableValues();
  cache_property_store_.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix,
                            cohort_, &values, nullptr);
  EXPECT_TRUE(ExecuteGet(page_.get()));
  EXPECT_EQ(CacheInterface::kAvailable, page_->GetCacheState(cohort_));
  // The stored property must round-trip: read it back and check its value.
  PropertyValue* property = page_->GetProperty(cohort_, "prop1");
  ASSERT_NE(nullptr, property);
  EXPECT_TRUE(property->has_value());
  EXPECT_EQ(GoogleString("value1"), property->value().as_string());
  EXPECT_EQ(0, num_callback_with_false_called_);
  EXPECT_EQ(1, num_callback_with_true_called_);
}

TEST_F(CachePropertyStoreTest, TestResultAvailableButNonParsable) {
  SharedString put_buffer(kNonParsableContent);
  lru_cache_.Put(cache_property_store_.CacheKey(kUrl, kOptionsSignatureHash,
                                                kCacheKeySuffix, cohort_),
                 put_buffer);
  EXPECT_FALSE(ExecuteGet(page_.get()));
  EXPECT_EQ(CacheInterface::kAvailable, page_->GetCacheState(cohort_));
  EXPECT_EQ(1, num_callback_with_false_called_);
  EXPECT_EQ(0, num_callback_with_true_called_);
}

TEST_F(CachePropertyStoreTest, TestMultipleCohorts) {
  PropertyCache::InitCohortStats(kCohortName2, &stats_);
  const PropertyCache::Cohort* cohort2 =
      property_cache_.AddCohort(kCohortName2);
  cache_property_store_.AddCohort(kCohortName2);
  MockPropertyPage page(thread_system_.get(), &property_cache_, kUrl,
                        kOptionsSignatureHash, kCacheKeySuffix);
  property_cache_.Read(&page);
  PropertyCacheValues values = MakeParsableValues();
  cohort_list_.push_back(cohort2);
  lru_cache_.ClearStats();
  EXPECT_FALSE(ExecuteGet(&page));

  EXPECT_EQ(0, lru_cache_.num_hits());
  EXPECT_EQ(2, lru_cache_.num_misses());
  EXPECT_EQ(0, lru_cache_.num_inserts());

  lru_cache_.ClearStats();
  // Insert the value for cohort1.
  cache_property_store_.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix,
                            cohort_, &values, nullptr);
  EXPECT_TRUE(ExecuteGet(&page));

  EXPECT_EQ(1, lru_cache_.num_hits());
  EXPECT_EQ(1, lru_cache_.num_misses());
  EXPECT_EQ(1, lru_cache_.num_inserts());

  lru_cache_.ClearStats();
  // Insert the value for cohort2.
  cache_property_store_.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix,
                            cohort2, &values, nullptr);
  EXPECT_TRUE(ExecuteGet(&page));

  EXPECT_EQ(2, lru_cache_.num_hits());
  EXPECT_EQ(0, lru_cache_.num_misses());
  EXPECT_EQ(1, lru_cache_.num_inserts());

  EXPECT_EQ(1, num_callback_with_false_called_);
  EXPECT_EQ(2, num_callback_with_true_called_);
}

TEST_F(CachePropertyStoreTest, TestMultipleCacheBackends) {
  // Create a second cache implementation.
  LRUCache second_cache(kMaxCacheSize);
  PropertyCache::InitCohortStats(kCohortName2, &stats_);
  const PropertyCache::Cohort* cohort2 =
      property_cache_.AddCohort(kCohortName2);
  cache_property_store_.AddCohortWithCache(kCohortName2, &second_cache);
  MockPropertyPage page(thread_system_.get(), &property_cache_, kUrl,
                        kOptionsSignatureHash, kCacheKeySuffix);
  property_cache_.Read(&page);
  PropertyCacheValues values = MakeParsableValues();
  lru_cache_.ClearStats();
  second_cache.ClearStats();
  // Insert the value for cohort1.
  cache_property_store_.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix,
                            cohort_, &values, nullptr);
  // Insert the value for cohort2.
  cache_property_store_.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix,
                            cohort2, &values, nullptr);
  cohort_list_.push_back(cohort2);
  // Get the value for cohort1 and cohort2.
  EXPECT_TRUE(ExecuteGet(&page));
  EXPECT_EQ(CacheInterface::kAvailable, page.GetCacheState(cohort_));
  EXPECT_EQ(CacheInterface::kAvailable, page.GetCacheState(cohort2));

  EXPECT_EQ(1, lru_cache_.num_hits());
  EXPECT_EQ(0, lru_cache_.num_misses());
  EXPECT_EQ(1, lru_cache_.num_inserts());

  EXPECT_EQ(1, second_cache.num_hits());
  EXPECT_EQ(0, second_cache.num_misses());
  EXPECT_EQ(1, second_cache.num_inserts());

  EXPECT_EQ(0, num_callback_with_false_called_);
  EXPECT_EQ(1, num_callback_with_true_called_);
}

// The cohorts of a page that are kept in one cache are read with one request,
// and the statistics of each cohort still count its own lookup.
TEST_F(CachePropertyStoreTest, CohortsInOneCacheAreReadTogether) {
  RequestCountingCache cache(10 * kMaxCacheSize);
  CachePropertyStore store("test/", &cache, &timer_, &stats_,
                           thread_system_.get());
  PropertyCache property_cache(&store, &timer_, &stats_, thread_system_.get());
  PropertyCache::InitCohortStats(kCohortName2, &stats_);
  PropertyCache::CohortVector cohorts;
  for (const char* name : {kCohortName1, kCohortName2}) {
    cohorts.push_back(property_cache.AddCohort(name));
    store.AddCohort(name);
  }
  PropertyCacheValues values = MakeParsableValues();
  store.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohorts[1], &values,
            nullptr);

  MockPropertyPage page(thread_system_.get(), &property_cache, kUrl,
                        kOptionsSignatureHash, kCacheKeySuffix);
  property_cache.Read(&page);

  EXPECT_EQ(1, cache.num_requests());
  EXPECT_TRUE(page.valid());
  EXPECT_EQ(CacheInterface::kNotFound, page.GetCacheState(cohorts[0]));
  EXPECT_EQ(CacheInterface::kAvailable, page.GetCacheState(cohorts[1]));
  // The fixture's own page has already looked up the first cohort once.
  const GoogleString stats1 = PropertyCache::GetStatsPrefix(kCohortName1);
  const GoogleString stats2 = PropertyCache::GetStatsPrefix(kCohortName2);
  EXPECT_EQ(2, stats_.GetVariable(StrCat(stats1, "_misses"))->Get());
  EXPECT_EQ(0, stats_.GetVariable(StrCat(stats1, "_hits"))->Get());
  EXPECT_EQ(0, stats_.GetVariable(StrCat(stats2, "_misses"))->Get());
  EXPECT_EQ(1, stats_.GetVariable(StrCat(stats2, "_hits"))->Get());
}

// Holds a request back until Release().
class HoldingCache : public LRUCache {
 public:
  explicit HoldingCache(size_t max_size) : LRUCache(max_size) {}

  void MultiGet(MultiGetRequest* request) override {
    ASSERT_TRUE(request_ == nullptr);
    request_.reset(request);
  }

  void Release() {
    std::unique_ptr<MultiGetRequest> request = std::move(request_);
    for (KeyCallback& key_callback : *request) {
      LRUCache::Get(key_callback.key, key_callback.callback);
    }
  }

 private:
  std::unique_ptr<MultiGetRequest> request_;
};

// Cohorts in different caches take one request to each of the two.
TEST_F(CachePropertyStoreTest, CohortsInTwoCachesTakeOneRequestEach) {
  RequestCountingCache cache1(10 * kMaxCacheSize);
  RequestCountingCache cache2(10 * kMaxCacheSize);
  CachePropertyStore store("test/", &cache1, &timer_, &stats_,
                           thread_system_.get());
  PropertyCache property_cache(&store, &timer_, &stats_, thread_system_.get());
  PropertyCache::InitCohortStats(kCohortName2, &stats_);
  PropertyCache::InitCohortStats("cohort3", &stats_);
  PropertyCache::CohortVector cohorts;
  for (const char* name : {kCohortName1, kCohortName2, "cohort3"}) {
    cohorts.push_back(property_cache.AddCohort(name));
  }
  store.AddCohort(kCohortName1);
  store.AddCohortWithCache(kCohortName2, &cache2);
  store.AddCohort("cohort3");
  PropertyCacheValues values = MakeParsableValues();
  store.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohorts[1], &values,
            nullptr);

  MockPropertyPage page(thread_system_.get(), &property_cache, kUrl,
                        kOptionsSignatureHash, kCacheKeySuffix);
  property_cache.Read(&page);

  EXPECT_EQ(1, cache1.num_requests());
  EXPECT_EQ(1, cache2.num_requests());
  EXPECT_TRUE(page.valid());
  EXPECT_EQ(CacheInterface::kNotFound, page.GetCacheState(cohorts[0]));
  EXPECT_EQ(CacheInterface::kAvailable, page.GetCacheState(cohorts[1]));
  EXPECT_EQ(CacheInterface::kNotFound, page.GetCacheState(cohorts[2]));
}

// A page that does not wait for the lookup any longer is called back once, and
// the results that arrive later do not touch it.
TEST_F(CachePropertyStoreTest, CancelledWhileTheRequestIsOut) {
  HoldingCache cache(10 * kMaxCacheSize);
  CachePropertyStore store("test/", &cache, &timer_, &stats_,
                           thread_system_.get());
  store.set_enable_get_cancellation(true);
  PropertyCache property_cache(&store, &timer_, &stats_, thread_system_.get());
  PropertyCache::InitCohortStats(kCohortName2, &stats_);
  PropertyCache::CohortVector cohorts;
  for (const char* name : {kCohortName1, kCohortName2}) {
    cohorts.push_back(property_cache.AddCohort(name));
    store.AddCohort(name);
  }
  PropertyCacheValues values = MakeParsableValues();
  store.Put(kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohorts[0], &values,
            nullptr);

  auto page = std::make_unique<MockPropertyPage>(
      thread_system_.get(), &property_cache, kUrl, kOptionsSignatureHash,
      kCacheKeySuffix);
  AbstractPropertyStoreGetCallback* callback = nullptr;
  store.Get(kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohorts, page.get(),
            NewCallback(this, &CachePropertyStoreTest::ResultCallback),
            &callback);
  EXPECT_EQ(0, num_callback_with_false_called_);
  callback->FastFinishLookup();
  EXPECT_EQ(1, num_callback_with_false_called_);
  callback->DeleteWhenDone();
  page.reset();

  cache.Release();
  EXPECT_EQ(1, num_callback_with_false_called_);
  EXPECT_EQ(0, num_callback_with_true_called_);
}

TEST_F(CachePropertyStoreTest, TestPropertyCacheKeyMethod) {
  GoogleString cache_key = cache_property_store_.CacheKey(
      kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohort_);
  GoogleString expected = StrCat("test/", kUrl, "_", kOptionsSignatureHash,
                                 kCacheKeySuffix, "@", cohort_->name());
  EXPECT_EQ(expected, cache_key);
}

TEST_F(CachePropertyStoreTest, TestPutHandlesNonNullCallback) {
  PropertyCacheValues values = MakeParsableValues();
  cache_property_store_.Put(
      kUrl, kOptionsSignatureHash, kCacheKeySuffix, cohort_, &values,
      NewCallback(this, &CachePropertyStoreTest::ResultCallback));
  EXPECT_EQ(0, num_callback_with_false_called_);
  EXPECT_EQ(1, num_callback_with_true_called_);
}

}  // namespace net_instaweb

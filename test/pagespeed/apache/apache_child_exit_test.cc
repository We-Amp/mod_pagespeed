// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Which end of a prefork child counts as one in the middle of a request, and
// that the module's pool cleanups free nothing then and free as usual
// otherwise. The signal itself: test/system/automatic/test_apache_child_exit.py.

#include "pagespeed/apache/apache_child_exit.h"

#include "apr_pools.h"
#include "pagespeed/apache/instaweb_context.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

struct Freed {
  explicit Freed(int* count) : count_(count) {}
  ~Freed() { ++*count_; }
  int* count_;
};

class ApacheChildExitTest : public testing::Test {
 protected:
  void SetUp() override {
    MockApache::Initialize();
    ApacheResetChildExitForTesting();
    ASSERT_EQ(APR_SUCCESS, apr_pool_create(&child_, nullptr));
    ApacheWatchPoolForTesting(child_);
    ASSERT_EQ(APR_SUCCESS, apr_pool_create(&request_.pool, child_));
    object_ = new Freed(&freed_);
    apr_pool_cleanup_register(request_.pool, object_, apache_cleanup<Freed>,
                              apr_pool_cleanup_null);
  }
  void TearDown() override {
    ApacheResetChildExitForTesting();
    MockApache::Terminate();
  }

  apr_pool_t* child_ = nullptr;
  request_rec request_ = {};
  Freed* object_ = nullptr;
  int freed_ = 0;
};

TEST_F(ApacheChildExitTest, EndInRequestFreesNothing) {
  ApacheCountRequestInProgress(&request_);
  EXPECT_FALSE(ApacheChildEndsInRequest());
  apr_pool_destroy(child_);
  EXPECT_TRUE(ApacheChildEndsInRequest());
  EXPECT_EQ(0, freed_);
  delete object_;
}

TEST_F(ApacheChildExitTest, FinishedRequestIsFreed) {
  ApacheCountRequestInProgress(&request_);
  apr_pool_destroy(request_.pool);
  EXPECT_EQ(1, freed_);
  apr_pool_destroy(child_);
  EXPECT_FALSE(ApacheChildEndsInRequest());
}

TEST_F(ApacheChildExitTest, OneOfTwoRequestsInProgress) {
  request_rec other = {};
  ASSERT_EQ(APR_SUCCESS, apr_pool_create(&other.pool, child_));
  ApacheCountRequestInProgress(&other);
  ApacheCountRequestInProgress(&request_);
  apr_pool_destroy(other.pool);
  apr_pool_destroy(child_);
  EXPECT_TRUE(ApacheChildEndsInRequest());
  EXPECT_EQ(0, freed_);
  delete object_;
}

}  // namespace
}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// An Apache admin request counts as made on the server itself only when the
// connection's peer and the request's client address are both loopback and
// the request was not forwarded by a proxy.

#include "pagespeed/apache/apache_admin_local_request.h"

#include <cstring>

#include "apr_pools.h"   // NOLINT
#include "apr_tables.h"  // NOLINT
#include "pagespeed/system/admin_local_request.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

class ApacheAdminLocalRequestTest : public testing::Test {
 protected:
  void SetUp() override {
    MockApache::Initialize();
    MockApache::PrepareRequest(&request_);
    memset(&connection_, 0, sizeof(connection_));
    request_.connection = &connection_;
  }

  void TearDown() override {
    MockApache::CleanupRequest(&request_);
    MockApache::Terminate();
  }

  // The connection's peer and the request's client address, as httpd and
  // mod_remoteip leave them.
  void Addresses(const char* peer, const char* settled) {
    connection_.client_ip = const_cast<char*>(peer);
    request_.useragent_ip = const_cast<char*>(settled);
  }

  request_rec request_;
  conn_rec connection_;
};

TEST_F(ApacheAdminLocalRequestTest, LoopbackPeerAndClientAddressIsLocal) {
  Addresses("127.0.0.1", "127.0.0.1");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
  Addresses("::1", "::1");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
}

TEST_F(ApacheAdminLocalRequestTest, ClientAddressNotLoopbackIsNotLocal) {
  // A visitor that a proxy on this host reports through mod_remoteip, and
  // the module's own fetch after its relabel.
  Addresses("127.0.0.1", "192.0.2.77");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  Addresses("127.0.0.1", "224.0.0.0");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
}

TEST_F(ApacheAdminLocalRequestTest, PeerNotLoopbackIsNotLocal) {
  // A client address taken from a header does not make a remote peer local.
  Addresses("192.0.2.77", "127.0.0.1");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
}

TEST_F(ApacheAdminLocalRequestTest, MissingAddressesAreNotLocal) {
  Addresses(nullptr, "127.0.0.1");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  Addresses("127.0.0.1", nullptr);
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  request_.connection = nullptr;
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
}

TEST_F(ApacheAdminLocalRequestTest, ForwardedRequestIsNotLocal) {
  Addresses("127.0.0.1", "127.0.0.1");
  for (const char* name : kProxyForwardingHeaders) {
    apr_table_clear(request_.headers_in);
    apr_table_set(request_.headers_in, name, "1");
    EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_)) << name;
  }
  apr_table_clear(request_.headers_in);
  apr_table_set(request_.headers_in, "x-forwarded-for", "127.0.0.1");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  apr_table_clear(request_.headers_in);
  apr_table_set(request_.headers_in, "X-Requested-With", "XMLHttpRequest");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
}

}  // namespace
}  // namespace net_instaweb

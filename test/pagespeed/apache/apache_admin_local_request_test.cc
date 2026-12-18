// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// An Apache admin request counts as made on the server itself only when the
// connection's peer and the request's client address are both loopback
// addresses and the request was not forwarded by a proxy.

#include "pagespeed/apache/apache_admin_local_request.h"

#include <cstring>

#include "apr_network_io.h"  // NOLINT
#include "apr_pools.h"       // NOLINT
#include "apr_tables.h"      // NOLINT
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

  apr_sockaddr_t* Addr(const char* ip) {
    if (ip == nullptr) return nullptr;
    apr_sockaddr_t* addr = nullptr;
    const apr_int32_t family = strchr(ip, ':') != nullptr ? APR_INET6 : APR_INET;
    EXPECT_EQ(APR_SUCCESS,
              apr_sockaddr_info_get(&addr, ip, family, 8080, 0, request_.pool))
        << ip;
    return addr;
  }

  // The connection's peer and the request's client address, as httpd and
  // mod_remoteip leave them.
  void Addresses(const char* peer, const char* settled) {
    connection_.client_addr = Addr(peer);
    request_.useragent_addr = Addr(settled);
  }

  request_rec request_;
  conn_rec connection_;
};

TEST_F(ApacheAdminLocalRequestTest, LoopbackPeerAndClientAddressIsLocal) {
  Addresses("127.0.0.1", "127.0.0.1");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
  Addresses("127.1.2.3", "127.0.0.1");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
#if APR_HAVE_IPV6
  Addresses("::1", "::1");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
  Addresses("::ffff:127.0.0.1", "::ffff:127.0.0.1");
  EXPECT_TRUE(ApacheAdminRequestIsLocal(&request_));
#endif
}

#if APR_HAVE_IPV6
TEST_F(ApacheAdminLocalRequestTest, IpvFourCompatibleAddressIsNotLocal) {
  // ::127.0.0.1 is the IPv6 address ::7f00:1, which is not loopback.
  Addresses("::127.0.0.1", "::127.0.0.1");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  Addresses("::127.0.0.1", "127.0.0.1");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  Addresses("127.0.0.1", "::127.0.0.1");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
}
#endif

TEST_F(ApacheAdminLocalRequestTest, ClientAddressNotLoopbackIsNotLocal) {
  Addresses("127.0.0.1", "192.0.2.77");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
  Addresses("127.0.0.1", "224.0.0.0");
  EXPECT_FALSE(ApacheAdminRequestIsLocal(&request_));
}

TEST_F(ApacheAdminLocalRequestTest, PeerNotLoopbackIsNotLocal) {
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

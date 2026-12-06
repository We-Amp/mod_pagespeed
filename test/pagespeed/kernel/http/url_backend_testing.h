// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Which URL parser this build of GoogleUrl uses, for tests whose expectations
// differ between the two (--//pagespeed/kernel/http:url_backend).  A test
// that names a difference also names the class of difference it is: an
// expectation that depends on the parser is written for both.

#ifndef TEST_PAGESPEED_KERNEL_HTTP_URL_BACKEND_TESTING_H_
#define TEST_PAGESPEED_KERNEL_HTTP_URL_BACKEND_TESTING_H_

namespace net_instaweb {

// True when this build's GoogleUrl parses with ada (url_backend=ada, the
// default), false for googleurl (url_backend=gurl).
bool UrlBackendIsAda();

}  // namespace net_instaweb

#endif  // TEST_PAGESPEED_KERNEL_HTTP_URL_BACKEND_TESTING_H_

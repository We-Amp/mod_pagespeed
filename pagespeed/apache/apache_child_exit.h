// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The end of a prefork child in the middle of a request.
//
// On "httpd -k stop" and "httpd -k restart" a prefork child gets SIGTERM or
// SIGHUP, and httpd ends it from the signal handler, on the thread that was
// serving a request: it destroys the child's pool, with the request's pool in
// it, and calls exit(). The interrupted code never goes on. This module's
// worker threads do, and use what that request gave them; a lock or the memory
// allocator can be held by the interrupted code.
//
// So the module then frees nothing and waits for nothing. Its pool cleanups
// return at once, and when every pool cleanup has run, those of other modules
// included, the process ends without running static destructors.
//
// Threaded MPMs join their request threads before the child ends, and "-k
// graceful" lets a child finish its request; neither gets here. "-k
// graceful-stop" does when GracefulShutdownTimeout runs out: httpd then sends
// SIGTERM. "httpd -X" serves requests in one process that handles these
// signals like a child, and ends the same way.

#ifndef PAGESPEED_APACHE_APACHE_CHILD_EXIT_H_
#define PAGESPEED_APACHE_APACHE_CHILD_EXIT_H_

#include "pagespeed/apache/apache_httpd_includes.h"

namespace net_instaweb {

// Counts `request` as in progress until its pool is destroyed. Called for every
// request httpd creates, before anything else can use it. That is before its
// request line is read, so a child that waits for the next request on an open
// connection counts too.
void ApacheCountRequestInProgress(request_rec* request);

// Called when a child starts, with its pool. Does nothing under a threaded MPM.
void ApacheWatchChildExit(apr_pool_t* child_pool);

// True once httpd destroys the child's pool while a request is in progress.
// Every pool cleanup and bucket destroy function of this module that can run
// in such a child, and that frees memory or waits for a thread, asks this first
// and then does nothing.
bool ApacheChildEndsInRequest();

// ApacheWatchChildExit for a pool, whatever the MPM; without the exit handler.
void ApacheWatchPoolForTesting(apr_pool_t* child_pool);
void ApacheResetChildExitForTesting();

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_APACHE_CHILD_EXIT_H_

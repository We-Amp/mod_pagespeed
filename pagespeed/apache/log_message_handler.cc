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

#include "pagespeed/apache/log_message_handler.h"

#include <unistd.h>

#include <limits>
#include <memory>
#include <string>
#include <tuple>

#include "base/logging.h"
#include "pagespeed/apache/apache_httpd_includes.h"
#include "pagespeed/apache/apache_logging_includes.h"

// Make sure we don't attempt to use LOG macros here, since doing so
// would cause us to go into an infinite log loop.
#undef LOG
#define LOG USING_LOG_HERE_WOULD_CAUSE_INFINITE_RECURSION

namespace net_instaweb {
namespace log_message_handler {

int GetApacheLogLevel(int severity) {
  switch (severity) {
    case logging::LOG_INFO:
      // Note: ap_log_perror only prints NOTICE and higher messages.
      // TODO(sligocki): Find some way to print these as INFO if we can.
      // return APLOG_INFO;
      return APLOG_NOTICE;
    case logging::LOG_WARNING:
      return APLOG_WARNING;
    case logging::LOG_ERROR:
      return APLOG_ERR;
    case logging::LOG_FATAL:
      return APLOG_ALERT;
    default:  // For VLOG()s, which carry negative severity.
      // Verbose diagnostics surface only when the server's LogLevel is
      // debug: LogMessageHandler gates emission on log_level_cutoff, which
      // AddServerConfig derives from the per-module Apache LogLevel, so at
      // the default LogLevel warn an APLOG_DEBUG entry is dropped.
      return APLOG_DEBUG;
  }
}

}  // namespace log_message_handler
}  // namespace net_instaweb

namespace {

apr_pool_t* log_pool = nullptr;

const int kMaxInt = std::numeric_limits<int>::max();
int log_level_cutoff = kMaxInt;
GoogleString* mod_pagespeed_version = nullptr;

bool LogMessageHandler(int severity, const char* file, int line,
                       const GoogleString& str) {
  const int this_log_level =
      net_instaweb::log_message_handler::GetApacheLogLevel(severity);
  GoogleString message(str);
  // Trim the newline off the end of the message string.
  if (!message.empty() && message.back() == '\n') {
    message.pop_back();
  }

  if (this_log_level <= log_level_cutoff || log_level_cutoff == kMaxInt) {
    ap_log_perror(APLOG_MARK, this_log_level, APR_SUCCESS, log_pool,
                  "[mod_pagespeed %s @%ld] %s",
                  (mod_pagespeed_version == nullptr)
                      ? ""
                      : mod_pagespeed_version->c_str(),
                  static_cast<long>(getpid()), message.c_str());
  }

  return true;
}

}  // namespace

namespace net_instaweb {

namespace log_message_handler {

class ApacheGLogSink : public PageSpeedGLogSink {
  void send(int severity, const char* full_filename, const char* base_filename,
            int line, const char* message, size_t message_len) override {
    LogMessageHandler(severity, base_filename, line,
                      std::string(message, message_len));
  }
};

std::unique_ptr<ApacheGLogSink> apache_glog_sink = nullptr;

void Install(apr_pool_t* pool) {
  log_pool = pool;
  apache_glog_sink = std::make_unique<ApacheGLogSink>();
  // Apache runs this on every configuration pass with the new pool. The
  // previous pass's pool cleanup (pagespeed_child_exit) shut logging down
  // for its teardown; the sink now points at a live pool, so route LOG()
  // through it again. Without this, every child forked after a start or
  // graceful restart wrote its LOG() output raw to stderr.
  // Keep this the last statement, after the sink swap above: restoring
  // earlier would let a LOG() reach the previous pass's stale sink.
  pagespeed_logging::RestoreLogging();
}

void ShutDown() {
  if (mod_pagespeed_version != nullptr) {
    delete mod_pagespeed_version;
    mod_pagespeed_version = nullptr;
  }
  // The sink is intentionally not destroyed here (unchanged behaviour).
  std::ignore = apache_glog_sink.release();
}

// What Google level of logs to display when Apache LogLevel is Debug.
// -2 means all VLOG(2) and higher will be displayed as INFOs
const int kDebugLogLevel = -2;

// TODO(sligocki): This is not thread-safe, do we care? Error case is when
// you have multiple server_rec's with different LogLevels which start-up
// simultaneously. In which case we might get a non-min global LogLevel
void AddServerConfig(const server_rec* server, const StringPiece& version) {
  // TODO(sligocki): Maybe use ap_log_error(server) if there is exactly one
  // server added?
  int curr_log_level_cutoff;
#if (AP_SERVER_MAJORVERSION_NUMBER == 2) && (AP_SERVER_MINORVERSION_NUMBER >= 4)
  // Apache 2.4 adds per-module log level configuration.
  curr_log_level_cutoff =
      ap_get_server_module_loglevel(server, APLOG_MODULE_INDEX);
#else
  curr_log_level_cutoff = server->loglevel;
#endif
  log_level_cutoff = std::min(curr_log_level_cutoff, log_level_cutoff);

  // Get VLOG(x) and above if LogLevel is set to Debug.
  if (log_level_cutoff >= APLOG_DEBUG) {
    apache_glog_sink->setMinLogLevel(kDebugLogLevel);
  }
  if (mod_pagespeed_version == nullptr) {
    mod_pagespeed_version = new GoogleString(version.as_string());
  } else {
    *mod_pagespeed_version = version.as_string();
  }
}

}  // namespace log_message_handler

}  // namespace net_instaweb

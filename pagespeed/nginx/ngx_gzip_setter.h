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

/*
 * NgxGZipSetter sets up gzip for pagespeed
 * with the following configuration:
 * gzip  on;
 * gzip_vary on;
 * gzip_types application/ecmascript;
 * gzip_types application/javascript;
 * gzip_types application/json;
 * gzip_types application/pdf;
 * gzip_types application/postscript;
 * gzip_types application/x-javascript;
 * gzip_types image/svg+xml;
 * gzip_types text/css;
 * gzip_types text/csv;
 * gzip_types text/javascript;
 * gzip_types text/plain;
 * gzip_types text/xml;
 * gzip_http_version 1.0;
 *
 * An explicit gzip_types, gzip_vary, gzip_proxied or gzip_http_version
 * anywhere in the nginx.conf rolls all of this back: the user decides what
 * the configuration will be.
 *
 * An explicit gzip directive alone says where compression is on or off, not
 * what it covers.  It rolls back everything but the type list, which stays
 * in the blocks with "pagespeed on".  gzip_vary, gzip_proxied and
 * gzip_http_version then keep nginx's defaults, so HTML behaves as without
 * the module; for the listed types the module decides per response
 * (ps_module_gzip_types_header_filter), and lets only stylesheets, scripts
 * and SVG images through: NgxGZipTypeAddedToGZipOn.
 *
 * It manipulates the configuration by manipulating ngx_flag_t
 * and ngx_uint_t settings directly and using the nginx setter for
 * gzip_http_types.
 * This is probably a safe way to do it. If this mechanism
 * changes all non nginx module setup & configuration will
 * fail.
 */

#ifndef NGX_GZIP_SETTER_H_
#define NGX_GZIP_SETTER_H_

extern "C" {
#include <ngx_config.h>
#include <ngx_core.h>
#include <ngx_http.h>
}

#include <vector>

#include "ngx_gzip_rollback.h"
#include "ngx_pagespeed.h"
#include "pagespeed/kernel/base/basictypes.h"

namespace net_instaweb {

// We need this class because configuration for gzip is in different modules, so
// just saving the command will not work.
class ngx_command_ctx {
 public:
  ngx_command_ctx() : command_(nullptr), module_(nullptr) {}
  void* GetConfPtr(ngx_conf_t* cf);
  char* GetModuleConfPtr(ngx_conf_t* cf);
  // Replaces the command's setter, and puts the original back.
  void Redirect(ngx_command_t* command, ngx_module_t* module,
                char* (*set)(ngx_conf_t*, ngx_command_t*, void*));
  void Restore();
  ngx_command_t* command_;
  ngx_module_t* module_;

 private:
  char* (*original_set_)(ngx_conf_t*, ngx_command_t*, void*) = nullptr;
};

enum gzs_enable_result {
  kEnableGZipOk,
  kEnableGZipPartial,
  kEnableGZipNotEnabled
};

class NgxGZipSetter {
  // The slots written in the current configuration cycle, reset by Init()
  // at the start of every cycle.
  NgxGZipRollbackLog rollback_log_;
  ngx_command_ctx gzip_command_;
  ngx_command_ctx gzip_http_types_command_;
  ngx_command_ctx gzip_proxied_command_;
  ngx_command_ctx gzip_vary_command_;
  ngx_command_ctx gzip_http_version_command_;
  // The configuration the record belongs to, null once it is gone.
  const ngx_cycle_t* cycle_ = nullptr;
  // Configurations with this module that still exist.  A reload reads the
  // new one while the old one is in use.
  int live_cycles_ = 0;

 public:
  NgxGZipSetter();
  ~NgxGZipSetter();
  void Init(ngx_conf_t* cf);
  // Runs when a configuration that called Init is destroyed.  After the last
  // one the server runs without this module: nginx gets its own directive
  // setters back.
  void EndCycle(const ngx_cycle_t* cycle);
  // Whether the configuration being read is the one the record belongs to.
  // A configuration without this module never calls Init, and must not
  // touch what was recorded for the one before it.
  bool IsReading(const ngx_conf_t* cf) const { return cf->cycle == cycle_; }

  void SetNgxConfFlag(ngx_conf_t* cf, ngx_command_ctx* command_ctx,
                      ngx_flag_t value);
  void SetNgxConfEnum(ngx_conf_t* cf, ngx_command_ctx* command_ctx,
                      ngx_uint_t value);
  void SetNgxConfBitmask(ngx_conf_t* cf, ngx_command_ctx* command_ctx,
                         ngx_uint_t value);
  void EnableGZipForLocation(ngx_conf_t* cf);
  gzs_enable_result SetGZipForLocation(ngx_conf_t* cf, bool value);
  void AddGZipHTTPTypes(ngx_conf_t* cf);
  // For an explicit gzip directive: keeps the type lists, rolls back the
  // rest.
  void KeepTypesOnly(ngx_conf_t* cf);
  void RollBackAndDisable(ngx_conf_t* cf);

  // Whether nginx's gzip directive is on in the block that serves r.
  bool GZipIsOn(ngx_http_request_t* r) const;

  bool enabled() { return rollback_log_.enabled(); }
  NgxGZipSetupMode mode() const { return rollback_log_.mode(); }

 private:
  NgxGZipSetter(const NgxGZipSetter&) = delete;
  NgxGZipSetter& operator=(const NgxGZipSetter&) = delete;
};

extern NgxGZipSetter g_gzip_setter;

// True when a response of this media type is one the server's compressor is
// handed under this module's own gzip setup.  `media_type` is the response's
// Content-Type VERBATIM, parameters ("; charset=utf-8") and case included:
// the match is nginx's own (ngx_http_test_content_type), parameters
// ignored, trailing blanks trimmed, case-insensitive, with "text/html"
// always true as the implied default.  The list is the same
// gzip_http_types array the setter installs -- a view of it, never a copy.
// It answers from the module's list even in a configuration where the
// setter never installed its list (the operator wrote `gzip on` and the
// setter rolled back): over-reporting there is the safe, widening
// direction.
bool NgxGZipSetterCompressesType(const char* media_type);

}  // namespace net_instaweb

#endif  // NGX_GZIP_SETTER_H_

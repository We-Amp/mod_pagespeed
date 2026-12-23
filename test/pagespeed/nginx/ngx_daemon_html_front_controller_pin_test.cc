// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Source pins for the HTML cache's handling of internal redirects in the
// nginx port and its nginx version floor.  The port cannot be linked into a
// unit test (see test/pagespeed/nginx/BUILD), so these read the source with
// its whitespace removed; comments are kept, so a pinned token may not
// appear in a comment either.  The behaviour is proven by the live rows
// live-fc-nginx-*; these pins guard the parts the lane's one nginx version
// cannot reach.

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

GoogleString ReadStripped() {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/nginx/ngx_pagespeed.cc");
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) out.push_back(c);
  }
  return out;
}

GoogleString Body(const GoogleString& src, const char* signature) {
  const size_t at = src.find(signature);
  if (at == GoogleString::npos) return "";
  const size_t open = src.find('{', at);
  int depth = 0;
  for (size_t i = open; i < src.size(); ++i) {
    if (src[i] == '{') {
      ++depth;
    } else if (src[i] == '}' && --depth == 0) {
      return src.substr(open, i + 1 - open);
    }
  }
  return "";
}

const char kServe[] =
    "ngx_int_tps_daemon_html_serve(ngx_http_request_t*r,ps_srv_conf_t*cfg_s,";

// Below nginx 1.13.10 nothing is served; that floor, and its warning, come
// after the engine and mode check, so a server block whose HTML cache is off
// never logs it.
TEST(NgxDaemonHtmlFrontControllerPinTest, ServeFloorAfterTheModeCheck) {
  const GoogleString serve = Body(ReadStripped(), kServe);
  ASSERT_FALSE(serve.empty());
  const size_t mode = serve.find(
      "engine->config().mode<DaemonHtmlMode::kServeVariants||"
      "!engine->config().agent_optimize){returnNGX_DECLINED;}");
  const size_t floor = serve.find("#if(nginx_version<NGINX_1_13_10)");
  ASSERT_NE(GoogleString::npos, mode);
  ASSERT_NE(GoogleString::npos, floor);
  EXPECT_LT(mode, floor);
  EXPECT_NE(GoogleString::npos, serve.find("returnNGX_DECLINED;#endif", floor));
}

// Below the same floor a recording never gets a store port: the response is
// only reported, so no entry stored there is served after an upgrade.
TEST(NgxDaemonHtmlFrontControllerPinTest, NothingStoredBelowTheServeFloor) {
  const GoogleString start =
      Body(ReadStripped(),
           "std::unique_ptr<DaemonHtmlRecording>ps_start_daemon_html_"
           "recording(");
  ASSERT_FALSE(start.empty());
  const size_t floor = start.find("#if(nginx_version<NGINX_1_13_10)");
  ASSERT_NE(GoogleString::npos, floor);
  const size_t cleared = start.find("store_port=nullptr;#endif", floor);
  const size_t record = start.find("engine->StartRecording(facts,store_port,");
  ASSERT_NE(GoogleString::npos, cleared);
  ASSERT_NE(GoogleString::npos, record);
  EXPECT_LT(cleared, record);
}

// The serve point reads the client's method and never runs for a
// post_action pass, which runs after the request was answered.
TEST(NgxDaemonHtmlFrontControllerPinTest, ServeGateReadsTheClientMethod) {
  const GoogleString serve = Body(ReadStripped(), kServe);
  ASSERT_FALSE(serve.empty());
  EXPECT_NE(GoogleString::npos,
            serve.find("constngx_uint_tmethod=ps_daemon_html_client_method(r,"
                       "nullptr);if(r!=r->main||r->post_action||"
                       "(method!=NGX_HTTP_GET&&method!=NGX_HTTP_HEAD)){"
                       "returnNGX_DECLINED;}"));
  EXPECT_EQ(GoogleString::npos, serve.find("r->method!=NGX_HTTP_GET"));
}

// The client slot is written on a first pass only, at POST_READ and again
// at the PRECONTENT handler, which alone marks it as one a later pass may be
// vouched from; a later pass takes its verdict at the same handler.
TEST(NgxDaemonHtmlFrontControllerPinTest, SlotWrittenOnTheFirstPassOnly) {
  const GoogleString src = ReadStripped();
  const GoogleString note =
      Body(src, "voidps_daemon_html_note_pass(ngx_http_request_t*r)");
  ASSERT_FALSE(note.empty());
  const size_t first = note.find("if(!r->internal){");
  const size_t write = note.find(
      "slot=ps_daemon_html_write_slot(r);if(slot!=nullptr)slot->first_pass_"
      "seen=true;");
  const size_t verdict = note.find("/*at_precontent=*/true");
  ASSERT_NE(GoogleString::npos, first);
  ASSERT_NE(GoogleString::npos, write);
  ASSERT_NE(GoogleString::npos, verdict);
  EXPECT_LT(first, write);
  EXPECT_LT(write, verdict);
  const GoogleString post_read = Body(
      src, "ngx_int_tps_daemon_html_post_read_handler(ngx_http_request_t*r)");
  ASSERT_FALSE(post_read.empty());
  EXPECT_NE(GoogleString::npos,
            post_read.find("if(r==r->main&&!r->internal){"));
  // Only a slot the PRECONTENT handler saw vouches for a later pass.
  const GoogleString cause =
      Body(src, "constchar*ps_daemon_html_pass_cause(ngx_http_request_t*r,");
  EXPECT_NE(GoogleString::npos,
            cause.find("if(slot==nullptr||!slot->first_pass_seen)return\"no_"
                       "first_pass\";"));
}

// AgentOptimize for the location: read in the one facts builder that the
// serve point and the store both use, from the location's options, so a
// location with AgentOptimize off neither serves nor stores (the engine
// reads DaemonHtmlRequestFacts::agent_optimize at both).  The live rows
// live-gate-agent-optimize-off-location proves the behaviour.
TEST(NgxDaemonHtmlFrontControllerPinTest, AgentOptimizeReadPerLocation) {
  const GoogleString src = ReadStripped();
  const GoogleString facts =
      Body(src, "voidps_daemon_html_request_facts(ngx_http_request_t*r,");
  ASSERT_FALSE(facts.empty());
  EXPECT_NE(GoogleString::npos,
            facts.find("constps_loc_conf_t*cfg_l=ps_get_loc_config(r);"
                       "constRewriteOptions*location_options=cfg_l!=nullptr&&"
                       "cfg_l->options!=nullptr?cfg_l->options:server_context->"
                       "global_options();facts->agent_optimize=location_"
                       "options->agent_optimize();facts->ignored_client_"
                       "directives=location_options->ignored_client_"
                       "directives();"));
  const GoogleString serve = Body(src, kServe);
  ASSERT_FALSE(serve.empty());
  EXPECT_NE(GoogleString::npos, serve.find("ps_daemon_html_request_facts(r,"));
  const GoogleString start =
      Body(src,
           "std::unique_ptr<DaemonHtmlRecording>ps_start_daemon_html_"
           "recording(");
  ASSERT_FALSE(start.empty());
  EXPECT_NE(GoogleString::npos, start.find("ps_daemon_html_request_facts(r,"));
  // Neither overwrites it afterwards.
  EXPECT_EQ(GoogleString::npos, serve.find("facts.agent_optimize="));
  EXPECT_EQ(GoogleString::npos, start.find("facts.agent_optimize="));
}

// DaemonHtmlCachePolicy: the server block's merge says when its rules
// replace the http block's, before the options are merged, and the rule
// that matched reaches the access log as $pagespeed_html_cache_rule.
TEST(NgxDaemonHtmlFrontControllerPinTest, PolicyMergeNoteAndRuleVariable) {
  const GoogleString src = ReadStripped();
  const GoogleString merge =
      Body(src, "char*ps_merge_srv_conf(ngx_conf_t*cf,void*parent,void*child)");
  ASSERT_FALSE(merge.empty());
  const size_t note = merge.find("DaemonHtmlPolicyMergeNote(");
  const size_t options =
      merge.find("ps_merge_options(parent_cfg_s->options,&cfg_s->options);");
  ASSERT_NE(GoogleString::npos, note);
  ASSERT_NE(GoogleString::npos, options);
  EXPECT_LT(note, options);
  EXPECT_NE(GoogleString::npos, merge.find("\"thehttpblock\",&note,&warning)"));
  EXPECT_NE(GoogleString::npos,
            merge.find("warning?NGX_LOG_WARN:NGX_LOG_INFO"));

  EXPECT_NE(GoogleString::npos,
            src.find("ngx_string(\"pagespeed_html_cache_rule\")"));
  EXPECT_NE(GoogleString::npos, src.find("html_cache_rule_var->get_handler="
                                         "ps_html_cache_rule_variable;"));
  // Two ports override NoteHtmlCacheRule, so each is found inside its class.
  // The serve port writes the request's slot itself.
  const char kNoteRule[] =
      "voidNoteHtmlCacheRule(constGoogleString&rule)override";
  const GoogleString serve_port =
      Body(src, "classNgxDaemonHtmlServePort:publicDaemonHtmlPort");
  ASSERT_FALSE(serve_port.empty());
  EXPECT_NE(GoogleString::npos,
            Body(serve_port, kNoteRule).find("slot->html_cache_rule=rule;"));

  // The store port forwards to note_rule, which the recording's start sets
  // to write the same slot.
  const GoogleString store_port =
      Body(src, "classNgxDaemonHtmlStorePort:publicDaemonHtmlPort");
  ASSERT_FALSE(store_port.empty());
  EXPECT_NE(GoogleString::npos,
            Body(store_port, kNoteRule).find("if(note_rule)note_rule(rule);"));
  const GoogleString start =
      Body(src,
           "std::unique_ptr<DaemonHtmlRecording>ps_start_daemon_html_"
           "recording(");
  ASSERT_FALSE(start.empty());
  EXPECT_NE(
      GoogleString::npos,
      Body(start, "state->store_port.note_rule=[r](constGoogleString&rule)")
          .find("slot->html_cache_rule=rule;"));
}

}  // namespace
}  // namespace net_instaweb

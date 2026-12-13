// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/iis_rewrite_options.h"
#include "net/instaweb/public/version.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/timer.h"

#include "pagespeed/kernel/base/circular_buffer.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "net/instaweb/rewriter/public/file_load_policy.h"

#include "pagespeed/kernel/base/stdio_file_system.h"

#include "pagespeed/iis/iis_message_handler.h"
#include "pagespeed/iis/iis_global_constants.h"
#include "pagespeed/iis/iis_rewrite_driver_factory.h"
#include "pagespeed/system/optimization_thread_policy.h"

namespace {
// Local helper: joins a vector of strings with a separator character.
GoogleString JoinString(const std::vector<std::string>& args, char sep) {
  GoogleString result;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) result.push_back(sep);
    result.append(args[i]);
  }
  return result;
}
}  // namespace


bool INFO_URLS_LOCAL_ONLY = true;

namespace net_instaweb {

	
namespace {

const char kStatisticsPath[] = "StatisticsPath";
const char kGlobalStatisticsPath[] = "GlobalStatisticsPath";
const char kConsolePath[] = "ConsolePath";
const char kMessagesPath[] = "MessagesPath";
const char kAdminPath[] = "AdminPath";
const char kGlobalAdminPath[] = "GlobalAdminPath";
const char kAutoCreateCachePath[] = "AutoCreateCachePath";
const char kAutoCreateLogDir[] = "AutoCreateLogDir";
const char kDaemonSocketPath[] = "DaemonSocketPath";
const char kDaemonVolumePath[] = "DaemonVolumePath";
const char kTreatProxiedRequestsAsLocal[] = "TreatProxiedRequestsAsLocal";
const char kDaemonServeHonorRequestFreshness[] =
    "DaemonServeHonorRequestFreshness";

// TODO(oschaaf): 1.9 -> use these options server only stuff below.

// These options are copied from mod_instaweb.cc, where APACHE_CONFIG_OPTIONX
// indicates that they can not be set at the directory/location level. They set
// options in the RewriteDriverFactory, so they're entirely global and do not
// appear in RewriteOptions.  They are not alphabetized on purpose, but rather
// left in the same order as in mod_instaweb.cc in case we end up needing to
// compare.
// TODO(oschaaf): this duplication is a short term solution.
const char* const server_only_options[] = {
  "FetcherTimeoutMs",
  "FetchProxy",
  "ForceCaching",
  "GeneratedFilePrefix",
  "ImgMaxRewritesAtOnce",
  "InheritVHostConfig",
  "InstallCrashHandler",
  "MessageBufferSize",
  "NumRewriteThreads",
  "NumExpensiveRewriteThreads",
  "StaticAssetPrefix",
  "TrackOriginalContentLength",
  "UsePerVHostStatistics",  // TODO(anupama): What to do about "No longer used"
  "BlockingRewriteRefererUrls",
  "CreateSharedMemoryMetadataCache",
  "LoadFromFile",
  "LoadFromFileMatch",
  "LoadFromFileRule",
  "LoadFromFileRuleMatch",
  "RulePackTrustKey",
  "UseNativeFetcher",
  "NativeFetcherMaxKeepaliveRequests"
};

// Options that can only be used in the main (http) option scope.
const char* const main_only_options[] = {
  "UseNativeFetcher",
  "NativeFetcherMaxKeepaliveRequests"
};

}  // namespace


RewriteOptions::Properties* IisRewriteOptions::iis_properties_ = nullptr;

IisRewriteOptions::IisRewriteOptions(ThreadSystem* thread_system) 
	: SystemRewriteOptions(thread_system) {
	
  Init();
}

void IisRewriteOptions::Init() {
  DCHECK(iis_properties_ != nullptr)
      << "Call IisRewriteOptions::Initialize() before construction";
  InitializeOptions(iis_properties_);
}

void IisRewriteOptions::AddProperties() {
	// IISpeed-specific options.
	add_iis_option(
		"/pagespeed_statistics", &IisRewriteOptions::statistics_path_, "nsp", kStatisticsPath,
		kServerScope, "Set the statistics path. Ex: /iispeed_statistics",
		false);
	add_iis_option(
		"/pagespeed_global_statistics", &IisRewriteOptions::global_statistics_path_, "ngsp",
		kGlobalStatisticsPath, kProcessScopeStrict,
		"Set the global statistics path. Ex: /iispeed_pagespeed_global_statistics",
		false);
	add_iis_option(
		"/pagespeed_console", &IisRewriteOptions::console_path_, "ncp", kConsolePath, kServerScope,
		"Set the console path. Ex: /pagespeed_console", false);
	add_iis_option(
		"/pagespeed_message", &IisRewriteOptions::messages_path_, "nmp", kMessagesPath,
		kServerScope, "Set the messages path.  Ex: /iispeed_message",
		false);
	add_iis_option(
		"/pagespeed_admin", &IisRewriteOptions::admin_path_, "nap", kAdminPath,
		kServerScope, "Set the admin path.  Ex: /pagespeed_admin", false);
	add_iis_option(
		"/pagespeed_global_admin", &IisRewriteOptions::global_admin_path_, "ngap", kGlobalAdminPath,
		kProcessScopeStrict, "Set the global admin path.  Ex: /pagespeed_global_admin",
		false);
	// Default-on auto-create of the per-site cache subdir
	// under either C:\ProgramData\We-Amp\PageSpeed\cache\ or
	// C:\ProgramData\We-Amp\IISWebSpeed\cache\ (hardcoded prefix scope
	// in the factory override). Operator opt-out via
	// `pagespeed AutoCreateCachePath off`.
	add_iis_option(
		true, &IisRewriteOptions::auto_create_cache_path_, "nacp",
		kAutoCreateCachePath, kProcessScopeStrict,
		"Auto-create the per-site cache subdirectory if missing (on|off, default on).",
		false);
	// Default-on auto-create of
	// the LogDir under either C:\ProgramData\We-Amp\PageSpeed\logs\ or
	// C:\ProgramData\We-Amp\IISWebSpeed\logs\ (hardcoded prefix scope
	// in the factory override). Operator opt-out via
	// `pagespeed AutoCreateLogDir off`. ACL grant on the conditional
	// suspenders leg is RX+W (no DELETE), narrower than the cache grant,
	// mirroring Product.wxs GrantLogAcl.
	add_iis_option(
		true, &IisRewriteOptions::auto_create_log_dir_, "nacl",
		kAutoCreateLogDir, kProcessScopeStrict,
		"Auto-create the LogDir if missing (on|off, default on).",
		false);
	// The two daemon path options.  The per-site daemon startup check
	// reads them when a site sets either: both set runs the check
	// against the daemon, one set alone is answered with the shared
	// half-configuration line and in-place optimization off, and with
	// either set the classic in-place recorder is not used.  Names, ids
	// and accessor spellings are identical to the Apache and nginx
	// ports, pinned across all three in
	// test/pagespeed/nginx/ngx_daemon_options_pin_test.cc.
	// kProcessScopeStrict is enforced by this port's parser in ONE place:
	// a directive above directory scope is refused inside a match block.
	// Nothing here merges by scope, and a per-site configuration file can
	// still set these two, so code that reads them must not assume
	// the value is the same for every site of the process.
	add_iis_option(
		"", &IisRewriteOptions::daemon_socket_path_, "dmsp",
		kDaemonSocketPath, kProcessScopeStrict,
		"Path of the optimizer worker's notification pipe. Set this "
		"together with DaemonVolumePath to have the module check the "
		"worker at startup; leave both unset to keep the classic "
		"in-place path. With either of the two set, the classic "
		"in-place recorder is not used. See docs/daemon-adapter-iis.md.",
		true);
	add_iis_option(
		"", &IisRewriteOptions::daemon_volume_path_, "dmvp",
		kDaemonVolumePath, kProcessScopeStrict,
		"Path of the optimizer worker's shared cache volume. Keep this "
		"on a DIFFERENT path from FileCachePath. Set this together "
		"with DaemonSocketPath to have the module check the worker at "
		"startup; leave both unset to keep the classic in-place path. "
		"With either of the two set, the classic in-place recorder is "
		"not used. See docs/daemon-adapter-iis.md.",
		true);
	// Name, id and default match the Apache and nginx ports, pinned in
	// test/pagespeed/nginx/ngx_daemon_options_pin_test.cc.
	add_iis_option(
		false, &IisRewriteOptions::daemon_serve_honor_request_freshness_, "dshrf",
		kDaemonServeHonorRequestFreshness, kServerScope,
		"Let a client's reload headers (Cache-Control: no-cache or max-age=0, "
		"or Pragma: no-cache without a Cache-Control) bypass the optimizer "
		"daemon's cached copy of a resource, so the origin's own bytes are "
		"sent. Default off: a reload is served from the cache.",
		true);
	// Like the Apache and nginx switches, it decides which stored bytes are
	// sent, not what the optimizer produces.
	iis_properties_->property(iis_properties_->size() - 1)
		->set_do_not_use_for_signature_computation(true);
	// Access control for the admin-style pages.  Default off: a request that
	// carries reverse-proxy forwarding headers is not local, however close
	// the proxy is.  Like the switch above, it decides who is served, not
	// what the optimizer produces.
	add_iis_option(
		false, &IisRewriteOptions::treat_proxied_requests_as_local_, "tprl",
		kTreatProxiedRequestsAsLocal, kServerScope,
		"Count a request relayed by a reverse proxy or tunnel on this server "
		"(one that carries forwarding headers such as X-Forwarded-For) as local "
		"for the admin, statistics, console and message pages and the "
		"diagnostic page. Default off: only direct local requests are local. "
		"Use AdminDomains and StatisticsDomains to allow named hosts instead.",
		true);
	iis_properties_->property(iis_properties_->size() - 1)
		->set_do_not_use_for_signature_computation(true);

	MergeSubclassProperties(iis_properties_);
	IisRewriteOptions dummy_config(nullptr);
  
  dummy_config.set_default_x_header_value(kModPagespeedVersion);
}

void IisRewriteOptions::Initialize() {
  if (Properties::Initialize(&iis_properties_)) {
    SystemRewriteOptions::Initialize();
    AddProperties();
  }
}

void IisRewriteOptions::Terminate() {
  if (Properties::Terminate(&iis_properties_)) {
    SystemRewriteOptions::Terminate();
  }
}

bool IisRewriteOptions::IsDirective(StringPiece config_directive,
                                    StringPiece compare_directive) {
  return StringCaseEqual(config_directive, compare_directive);
}

RewriteOptions::OptionScope IisRewriteOptions::GetOptionScope(
    StringPiece option_name) {
  size_t size = sizeof(main_only_options) / sizeof(char*);
  for (size_t i = 0; i < size; i++) {
    if (StringCaseEqual(main_only_options[i], option_name)) {
      return kProcessScopeStrict;
    }
  }

  size = sizeof(server_only_options) / sizeof(char*);
  for (size_t i = 0; i < size; i++) {
    if (StringCaseEqual(server_only_options[i], option_name)) {
      return kServerScope;
    }
  }

  for (OptionBaseVector::const_iterator it = all_options().begin();
       it != all_options().end(); ++it) {
    RewriteOptions::OptionBase* option = *it;
    if (StringCaseEqual(option->option_name(), option_name)) {
      // We treat kLegacyProcessScope as kProcessScopeStrict, matching the
      // nginx port.
      return option->scope() == kLegacyProcessScope ? kProcessScopeStrict
                                                    : option->scope();
    }
  }
  return kDirectoryScope;
}

RewriteOptions::OptionSettingResult IisRewriteOptions::ParseAndSetOptions0(
    StringPiece directive, GoogleString* msg, MessageHandler* handler) {
  if (IsDirective(directive, "diagnose")) {
	  // oschaaf: note that this turns on diagnose globally - which might not always make sense
	  // when it was configured at the server level.
    REDUCE_LOG=false;
  } else if (IsDirective(directive, "on")) {
	  set_enabled(EnabledEnum::kEnabledOn);
  } else if (IsDirective(directive, "off")) {
	  set_enabled(EnabledEnum::kEnabledOff);
  } else if (IsDirective(directive, "unplugged")) {
    set_enabled(RewriteOptions::kEnabledUnplugged);
  } else {
    return RewriteOptions::kOptionNameUnknown;
  }
  return RewriteOptions::kOptionOk;
}


RewriteOptions::OptionSettingResult
    IisRewriteOptions::ParseAndSetOptionFromName1(
        StringPiece name, StringPiece arg,
        GoogleString* msg, MessageHandler* handler) {
  // FileCachePath needs error checking.
  if (StringCaseEqual(name, "UseEventLog"))
  {
	  
	  if (StringCaseEqual(arg,"on"))
	  {
		logToEventLogSet=true;
		logToEventLog=true;	
	  }
	  else
      if (StringCaseEqual(arg,"off"))
	  {
		  logToEventLogSet=true;
		  logToEventLog=false;
	  }
	  else
	  {
		  *msg = "must be on or off";
		  return RewriteOptions::kOptionValueInvalid;
	  }
	  return RewriteOptions::kOptionOk;
  }
  else
  if (StringCaseEqual(name, kFileCachePath)) {
    // On Windows, paths start with a drive letter (e.g., "C:\..."), not "/".
    // Accept both forward-slash and drive-letter paths.
    if (!StringCaseStartsWith(arg, "/") &&
        !(arg.size() >= 2 && isalpha(static_cast<unsigned char>(arg[0])) && arg[1] == ':')) {
      *msg = "must start with a slash or drive letter";
      return RewriteOptions::kOptionValueInvalid;
    }
  }

  return SystemRewriteOptions::ParseAndSetOptionFromName1(
      name, arg, msg, handler);
}

bool IisRewriteOptions::SetBoolFlag(bool* v, StringPiece arg) {
  if (IsDirective(arg, "on")) {
	 *v=true;
	 return true;
  } else if (IsDirective(arg, "off")) {
	 *v=false;
	 return true;
  } 
  return false;
}

const char*
IisRewriteOptions::ParseAndSetOptions(
     std::vector<std::string> args, MessageHandler* handler, global_settings& global_config) {
  int n_args = args.size();
  if (n_args < 1) {
    // A directive line without an option name: report it, as for an unknown
    // option, and leave the options unchanged.
    handler->Message(kWarning, "Missing option name in a pagespeed directive");
    return "missing option name";
  }

  StringPiece directive = args[0];

  // Remove initial "ModPagespeed" if there is one.
  StringPiece mod_pagespeed("ModPagespeed");
  if (StringCaseStartsWith(directive, mod_pagespeed)) {
    directive.remove_prefix(mod_pagespeed.size());
  }

  GoogleString msg;
  OptionSettingResult result;
  if (n_args == 1) {
    result = ParseAndSetOptions0(directive, &msg, handler);
  } else if (n_args == 2) {
    StringPiece arg = args[1];
    if (IsDirective(directive, "UsePerVHostStatistics")) {
		// Not applied on IIS: every site has its own statistics, so there is
		// nothing to switch. Say so instead of ignoring the line silently.
		bool unused = false;
		if (!SetBoolFlag(&unused, arg)) {
			msg = "Failed to set UsePerVHostStatistics value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			handler->Message(kWarning, "UsePerVHostStatistics is not supported on IIS and has no effect; ignoring.");
			result = RewriteOptions::kOptionOk;
		}
    } /* else if (IsDirective(directive, "InstallCrashHandler")) {
		// Not applicable
    } */ else if (IsDirective(directive, "MessageBufferSize")) {
      int message_buffer_size;
      bool ok = StringToInt(arg.as_string(), &message_buffer_size);
      if (ok && message_buffer_size >= 0 &&
          message_buffer_size <= CircularBuffer::kMaxCapacity) {
		  global_config.message_buffer_size = message_buffer_size;
        result = RewriteOptions::kOptionOk;
      } else {
		msg = "Failed to set MessageBufferSize value";
        result = RewriteOptions::kOptionValueInvalid;
      }
    } else if (IsDirective(directive, "NumRewriteThreads") ||
               IsDirective(directive, "NumExpensiveRewriteThreads")) {
      // "auto" (and its alias 0) keeps the built-in size; a positive count
      // sets the pool size of the site, in each worker process.
      int count = 0;
      if (IsDirective(arg, "auto")) {
        result = RewriteOptions::kOptionOk;
      } else if (StringToInt(arg.as_string(), &count) && count >= 0) {
        result = RewriteOptions::kOptionOk;
        if (count > kMaxOptimizationThreadsPerPool) {
          // As on the other ports: a mistyped digit must not create
          // thousands of threads.
          handler->Message(kWarning,
              "'%s' was set to %d, which is far more threads than a site can use; using %d instead.",
              directive.as_string().c_str(), count, kMaxOptimizationThreadsPerPool);
          count = kMaxOptimizationThreadsPerPool;
        }
      } else {
        msg = directive.as_string() + " must be 'auto' or a whole number of 0 or more";
        result = RewriteOptions::kOptionValueInvalid;
      }
      if (result == RewriteOptions::kOptionOk) {
        if (IsDirective(directive, "NumRewriteThreads")) {
          global_config.num_rewrite_threads = count;
        } else {
          global_config.num_expensive_rewrite_threads = count;
        }
      }
    } else if (IsDirective(directive, "UseNativeFetcher")) {
		if (!SetBoolFlag(&global_config.use_native_fetcher,arg)) {
			msg = "Failed to set UseNativeFetcher value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			result = RewriteOptions::kOptionOk;
		}
    } else if (IsDirective(directive, "InfoUrlsLocalOnly")) {
		if (!SetBoolFlag(&INFO_URLS_LOCAL_ONLY, arg)) {
			msg = "Failed to set InfoUrlsLocalOnly value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			result = RewriteOptions::kOptionOk;
		}	
	}/* else if (IsDirective(directive, "RateLimitBackgroundFetches")) {
		if (!SetBoolFlag(&global_config.rate_limit_background_fetches, arg)) {
			msg = "Failed to set RateLimitBackgroundFetches value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			result = RewriteOptions::kOptionOk;
		}	
    }  else if (IsDirective(directive, "ForceCaching")) {
		if (!SetBoolFlag(&global_config.force_caching, arg)) {
			msg = "Failed to set ForceCaching value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			result = RewriteOptions::kOptionOk;
		}	
    } else if (IsDirective(directive, "ListOutstandingUrlsOnError")) {
		if (!SetBoolFlag(&global_config.list_outstanding_urls_on_error, arg)) {
			msg = "Failed to set ListOutstandingUrlsOnError value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			result = RewriteOptions::kOptionOk;
		}	
    } else if (IsDirective(directive, "TrackOriginalContentLength")) {
		if (!SetBoolFlag(&global_config.track_original_content_length, arg)) {
			msg = "Failed to set TrackOriginalContentLength value";
			result = RewriteOptions::kOptionValueInvalid;
		} else {
			result = RewriteOptions::kOptionOk;
		}	
    } */else {
      result = ParseAndSetOptionFromName1(directive, args[1], &msg, handler);
    }
  } else if (n_args == 3) {
    if (StringCaseEqual(directive, "CreateSharedMemoryMetadataCache")) {
      int64 kb = 0;
      if (!StringToInt64(args[2], &kb) || kb < 0) {
        result = RewriteOptions::kOptionValueInvalid;
        msg = "size_kb must be a positive 64-bit integer";
      } else {
		  // Not applied on IIS: the module does not create a shared-memory
		  // metadata cache. Say so instead of ignoring the line silently.
		  handler->Message(kWarning, "CreateSharedMemoryMetadataCache is not supported on IIS and has no effect; ignoring.");
		  result = kOptionOk;
      }
    } else {
      result = ParseAndSetOptionFromName2(directive, args[1], args[2],
                                          &msg, handler);
    }
  } else if (n_args == 4) {
    result = ParseAndSetOptionFromName3(
        directive, args[1], args[2], args[3], &msg, handler);
  } else {
    // A DaemonHtmlCachePolicy line this long is refused, and the refusal
    // recorded, so the site's HTML cache stays closed rather than run with
    // a rule missing (RewriteOptions::daemon_html_cache_policy_refused).
    if (StringCaseEqual(directive, kDaemonHtmlCachePolicy)) {
      GoogleString rest;
      for (int i = 1; i < n_args; ++i) {
        StrAppend(&rest, i > 1 ? " " : "", args[i]);
      }
      RefuseDaemonHtmlCachePolicy(
          rest,
          "takes a path pattern and a key list; separate keys with commas "
          "and no spaces");
      handler->Message(kWarning, "Error handling config line [%s]: [%s]",
                       JoinString(args, ' ').c_str(),
                       daemon_html_cache_policy_refused().c_str());
      return nullptr;
    }
    // Too many arguments for any option; a deprecated name still gets its
    // deprecation warning.
    if (IsDeprecatedOptionName(directive)) {
      handler->Message(kWarning,
                       "pagespeed %s is deprecated and has no effect; please "
                       "remove it from your configuration",
                       directive.as_string().c_str());
      return nullptr;
    }
    return "unknown option";
  }

  // A DaemonHtmlCachePolicy line refused for any reason, the bare name
  // among them, closes the site's HTML cache (a refusal the option parser
  // recorded already is kept: only the first is).
  if (result != RewriteOptions::kOptionOk &&
      StringCaseEqual(directive, kDaemonHtmlCachePolicy)) {
    GoogleString rest;
    for (int i = 1; i < n_args; ++i) {
      StrAppend(&rest, i > 1 ? " " : "", args[i]);
    }
    RefuseDaemonHtmlCachePolicy(
        rest, msg.empty() ? GoogleString("takes a path pattern and a key list")
                          : msg);
  }

  // A name that was once a valid option is accepted as a no-op, with the
  // same deprecation warning as nginx.
  if (result == RewriteOptions::kOptionNameUnknown &&
      IsDeprecatedOptionName(directive)) {
    handler->Message(kWarning,
                     "pagespeed %s is deprecated and has no effect; please "
                     "remove it from your configuration",
                     directive.as_string().c_str());
    return nullptr;
  }

  if (msg.size()) {
		handler->Message(kWarning, "Error handling config line [%s]: [%s]", JoinString(args, ' ').c_str(), msg.c_str());
  }

  switch (result) {
    case RewriteOptions::kOptionOk:
      return nullptr;
    case RewriteOptions::kOptionNameUnknown:
		handler->Message(kWarning, "%s", JoinString(args, ' ').c_str());
      return "unknown option";
    case RewriteOptions::kOptionValueInvalid: {
		handler->Message(kWarning, "%s", JoinString(args, ' ').c_str());
      return "Invalid value";
    }
  }

  CHECK(false);
  return nullptr;
}

IisRewriteOptions* IisRewriteOptions::Clone() const {
  IisRewriteOptions* options = new IisRewriteOptions(this->thread_system());
  options->Merge(*this);
  return options;
}


}  // namespace net_instaweb
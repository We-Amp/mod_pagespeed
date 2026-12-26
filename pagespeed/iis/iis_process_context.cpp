// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/iis_process_context.h"
#include "pagespeed/iis/iis_daemon_check.h"
#include "pagespeed/iis/iis_deferred_release.h"

#include <sddl.h>      // ConvertSidToStringSidW
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>       // std::once_flag, std::call_once
#include <vector>

#include "pagespeed/automatic/proxy_fetch.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/iis/iis_rewrite_driver_factory.h"
#include "pagespeed/iis/iis_message_handler.h"
#include "pagespeed/iis/iis_global_constants.h"
#include "pagespeed/iis/iis_rewrite_options.h"
//#include "win_thread/win_thread_system.h"
#include "pagespeed/kernel/base/stdio_file_system.h"

#include "pagespeed/system/daemon_html_path_rules.h"
#include "pagespeed/system/system_caches.h"
#include "pagespeed/system/site_cache_fragment.h"
#include "pagespeed/system/system_thread_system.h"

#include "pagespeed/iis/iis_misc.h"

#include "pagespeed/iis/log_message_handler.h"
#include "pagespeed/iis/iis_configuration.h"
#include "pagespeed/iis/iis_server_context.h"

#include "pagespeed/kernel/base/atomic_int32.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"

namespace net_instaweb {

extern std::string modulePath;

namespace {

// Format a Win32 GetLastError() code into a human-readable message,
// stripping trailing CRLF. Falls back to "win32 error <N>" on failure
// so callers always get a non-empty string suitable for an error page.
GoogleString Win32ErrorString(DWORD code) {
	LPSTR buf = nullptr;
	DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER
		| FORMAT_MESSAGE_FROM_SYSTEM
		| FORMAT_MESSAGE_IGNORE_INSERTS;
	DWORD len = FormatMessageA(flags, nullptr, code,
		MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
		reinterpret_cast<LPSTR>(&buf), 0, nullptr);
	if (len == 0 || buf == nullptr) {
		return StrCat("win32 error ", IntegerToString(static_cast<int>(code)));
	}
	GoogleString out(buf, len);
	LocalFree(buf);
	// Strip trailing whitespace / CRLF that FormatMessage appends.
	while (!out.empty() &&
		   (out.back() == '\r' || out.back() == '\n' ||
		    out.back() == ' '  || out.back() == '.')) {
		out.pop_back();
	}
	if (out.empty()) {
		return StrCat("win32 error ", IntegerToString(static_cast<int>(code)));
	}
	return out;
}

// Resolve the current process's identity in DOMAIN\Name form (e.g.
// "IIS APPPOOL\DefaultAppPool", "NT AUTHORITY\NETWORK SERVICE") for
// inclusion in the diagnostic error page, AND capture the worker
// SID bytes for later ACL construction. Falls back to
// S-1-5-... SID string form if LookupAccountSid fails (rare; e.g.
// the SID is well-known but the local SAM can't translate it under
// restricted app-pool tokens), and to "(unknown)" if even the SID
// conversion fails. On total failure |sid_out| is left empty and
// downstream auto-create code must skip the conditional ACL grant
// and fall through to the diagnostic page.
//
// Uses OpenProcessToken+CloseHandle rather than the Win8+
// GetCurrentProcessToken pseudo-handle so this compiles cleanly
// against the project's _WIN32_WINNT=0x0601 (Windows 7) baseline
// declared in .bazelrc.
GoogleString ResolveWorkerIdentity(std::vector<BYTE>* sid_out) {
	if (sid_out != nullptr) sid_out->clear();
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		return "(unknown)";
	}
	DWORD needed = 0;
	GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
	if (needed == 0) { CloseHandle(token); return "(unknown)"; }
	std::vector<BYTE> token_buf(needed);
	if (!GetTokenInformation(token, TokenUser, token_buf.data(), needed, &needed)) {
		CloseHandle(token);
		return "(unknown)";
	}
	PSID sid = reinterpret_cast<TOKEN_USER*>(token_buf.data())->User.Sid;

	// Copy out the SID bytes BEFORE CloseHandle. The SID lives inside
	// token_buf; we want a self-contained buffer where PSID = &buf[0]
	// is a valid SID and survives token_buf going out of scope. The
	// caller owns sid_out — we just copy in.
	if (sid_out != nullptr && IsValidSid(sid)) {
		DWORD sid_len = GetLengthSid(sid);
		if (sid_len > 0) {
			sid_out->resize(sid_len);
			if (!CopySid(sid_len, sid_out->data(), sid)) {
				sid_out->clear();
			}
		}
	}
	CloseHandle(token);

	WCHAR name[256];
	WCHAR domain[256];
	DWORD nlen = 256;
	DWORD dlen = 256;
	SID_NAME_USE use;
	if (LookupAccountSidW(nullptr, sid, name, &nlen, domain, &dlen, &use)) {
		std::wstring full;
		if (dlen > 0 && domain[0] != L'\0') {
			full.assign(domain);
			full.push_back(L'\\');
		}
		full.append(name);
		return ws2s(full);
	}

	LPWSTR sid_str = nullptr;
	if (ConvertSidToStringSidW(sid, &sid_str) && sid_str != nullptr) {
		GoogleString out = ws2s(sid_str);
		LocalFree(sid_str);
		return out;
	}
	return "(unknown)";
}

}  // namespace


// When this worker process started, in epoch milliseconds; 0 if Windows does
// not tell.
static int64 WorkerProcessStartMs() {
	FILETIME created, exited, kernel, user;
	if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
		return 0;
	}
	ULARGE_INTEGER ticks;
	ticks.LowPart = created.dwLowDateTime;
	ticks.HighPart = created.dwHighDateTime;
	// From 100 ns since 1601 to ms since 1970.
	return static_cast<int64>((ticks.QuadPart - 116444736000000000ULL) / 10000);
}

// How often this process built the state of a site before: an edit of the
// site's configuration builds it again in the same process.
static int64 NextSiteGeneration(const GoogleString& site_app_id) {
	static std::mutex mutex;
	static std::map<GoogleString, int64> generations;
	std::lock_guard<std::mutex> lock(mutex);
	return generations[site_app_id]++;
}

// Gate the "AutoCreateCachePath: on|off" INFO line so it
// fires once per process, not once per site. IisProcessContext is
// per-site (constructed in iis_module_factory.cpp per site_app_id), but
// the AutoCreateCachePath directive is process-scope (kProcessScopeStrict
// in the property registration) and the diagnostic line is operational
// noise on multi-site hosts otherwise.
static std::once_flag g_auto_create_log_once;

ProcessContext* IisProcessContext::PSOL_PROCESS_CONTEXT = nullptr;

IisProcessContext::IisProcessContext(
	const GoogleString& site_app_id,
	HTTP_MODULE_ID module_id, 
	DWORD page_size, 
	IisRewriteOptions* root_options,
	std::wstring app_pool_name,
	global_settings settings
	)
	: site_app_id_(site_app_id),
	module_id_(module_id)
	, message_handler_( new GoogleMessageHandler() ) // TODO(oschaaf): want IisMessageHandler here.
	, page_size_(page_size)
	, root_options_(root_options)
	, app_pool_name_(app_pool_name)
	, settings_(settings)
	, ok_(true)

{
	stopped_.set_value(0);
	reference_count_=1;
	// Resolve the IIS worker identity once at construction. It does not
	// change for the lifetime of the process, and we want it available
	// even on early init-failure paths that bail before GetServerContext.
	// We also capture the worker SID bytes here (before any CloseHandle
	// on the worker token in ResolveWorkerIdentity) so the factory's
	// EnsureDirectoryWritable can build an ACE without re-resolving via
	// the locale-fragile LookupAccountNameW path under restricted AppPool
	// tokens.
	app_pool_identity_ = ResolveWorkerIdentity(&worker_sid_buf_);
}

IisServerContext* IisProcessContext::GetServerContext(const GoogleString& site_app_id, const char * hostname,
	unsigned int port, const char * config_path, uint32_t site_id,
	const GoogleString& site_name_utf8)
{
	// Serialize the whole one-time init. Before this lock, two
	// request threads hitting a fresh worker could BOTH see driver_factory_
	// == NULL, both construct a factory + mutex (clobbering each other's
	// members mid-init: thread A's later driver_factory_-> calls resolve to
	// B's factory, whose pending-init list does not contain A's server
	// context), and publish a ServerContext whose decoding_driver_ was never
	// initialized -- AV in IsPagespeedResource ~6s after worker start. The
	// unlocked else-branch read of server_context_ had the same hole.
	std::lock_guard<std::mutex> init_lock(init_mutex_);

	if (!ok_) {
		// A prior (or concurrent, now-completed) initialization attempt
		// failed after our caller's ok() check. Not a programming error --
		// under recycle stress this is a routine lost race, so surface NULL
		// (the caller renders the diagnostic page) instead of CHECK-failing,
		// which fail-fasted the whole worker (the 0xc0000409 ucrtbase
		// fail-fast cluster seen under recycle stress).
		return nullptr;
	}

	if (driver_factory_ == nullptr) {
		auto ts = new SystemThreadSystem();
		server_context_mutex_ = ts->NewMutex();
		driver_factory_ = new IisRewriteDriverFactory(this, app_pool_name_, ts, new InProcessSharedMem(ts));
		driver_factory_->Init();
	} else {
		// Might be NULL from a previous attempt.
		return server_context_;
	}
	//DebugBreak();
	ScopedMutex lock(server_context_mutex_);

	if (server_context_ == nullptr)
	{
		IisServerContext* server_context;
		std::list<std::string> paths;
		paths.push_back(config_path);
		std::map<std::string,std::string> input;

		std::string foopath("/");
		input["path"]=std::string(foopath.data(),foopath.length());
		input["fullpath"]=std::string(foopath.data(),foopath.length());
		input["hostname"]=std::string(hostname);
		input["config"]=std::string("base");		 
		
		ConfigFactory *cf = new ConfigFactory();
		IisRewriteOptions * options = new IisRewriteOptions(driver_factory_->thread_system());
		cf->GetConfig(paths, input, *options, driver_factory_->message_handler(), settings());
		delete cf;
		if (!logToEventLogSet) 
		logToEventLog=false; // the options parser will have set logToEventLogSet
		// A configuration has now been read in this process: whatever
		// `logToEventLog` says from here on is the directive's value, and a
		// site that never mentioned it has the default, off.
		logToEventLogParsed=true;

		message_handler_->Message( kInfo, "create server context");

		server_context = driver_factory_->MakeIisServerContext(site_app_id, port);
		IisRewriteOptions* server_options = root_options_->Clone();
		
		// A cache directory named by the site's own file can be another site's
		// too, in another worker process.
		server_context->set_server_wide_block_purges(root_options_->block_purges());
		server_context->set_cache_path_may_be_shared(
			!options->file_cache_path().empty());

		// If we have not file cache path, we postfix it with site-id here to make it unique accross sites
		// to ensure we don't overwrite shmem snapshats as different sites/processes dump them.
		if (options->file_cache_path().empty() && !root_options_->file_cache_path().empty()) {
			GoogleString server_cache_path = StrCat(root_options_->file_cache_path(), "/", site_app_id);
			options->set_file_cache_path(server_cache_path);
			// Only this site uses that directory, so its cache files of
			// another format or size are of no use to anyone.  A path set in
			// the site's own configuration can be shared; nothing is removed
			// there.
			driver_factory_->caches()->AddPrivateCacheDirectory(server_cache_path);
		}

		// A site file that sets any DaemonHtmlCachePolicy rule replaces the
		// rules of the global file: say so once, a warning when an inherited
		// off rule no longer applies.
		{
			GoogleString note;
			bool warning = false;
			if (DaemonHtmlPolicyMergeNote(
					root_options_->daemon_html_cache_policy(),
					options->daemon_html_cache_policy(),
					options->daemon_html_cache_policy_was_set(),
					StrCat("IIS site ", site_app_id_),
					"the global configuration", &note, &warning)) {
				message_handler_->Message(warning ? kWarning : kInfo, "%s",
					note.c_str());
			}
		}
		server_options->Merge(*options);
		delete options;
		
		server_context->global_options()->Merge(*server_options);
		delete server_options;	

		// oschaaf: beware: do not remove the line below - global_options() needs to be called!
		server_context->global_options();
		// A site without a CacheFragment of its own gets its own keyspace,
		// named by its IIS site id and name, before the caches are set up.
		site_id_ = site_id;
		if (server_context->global_options()->cache_fragment().empty()) {
			server_context->global_options()->set_cache_fragment(
				DeriveIisSiteCacheFragment(site_id, site_name_utf8));
		}
		std::vector<SystemServerContext*> server_contexts;
		server_contexts.push_back(server_context);
		GoogleString error_message;
		int error_index = -1;
		Statistics* global_statistics = nullptr;
		driver_factory_->set_server_lifetime(
			WorkerProcessStartMs(), NextSiteGeneration(site_app_id));
		// PostConfig starts the file cache, which does not make its own
		// directory: without this, the first worker process of a new site
		// runs without a disk cache.  The outcome is used below, after the
		// checks that come first.
		const GoogleString new_cache_path =
			server_context->global_system_rewrite_options()->file_cache_path();
		const IisRewriteOptions* site_options =
			dynamic_cast<IisRewriteOptions*>(server_context->global_options());
		const bool auto_create_cache_dir =
			(site_options == nullptr || site_options->auto_create_cache_path()) &&
			driver_factory_->IsPathInAutoCreatePrefix(new_cache_path);
		GoogleString cache_dir_error;
		const bool cache_dir_ready = auto_create_cache_dir &&
			driver_factory_->EnsureDirectoryWritable(new_cache_path, &cache_dir_error);
		driver_factory_->PostConfig(
			server_contexts, &error_message, &error_index, &global_statistics);
		if (error_index != -1) {
			driver_factory_->message_handler()->Message(
				kError, "IIS WebSpeed is not enabled. %s", error_message.c_str());
			// Capture the PostConfig failure for the diagnostic error page.
			// Note: ok_ stays true on this path because the legacy code did
			// not mark the process context as failed here — it just returns
			// NULL and lets the caller (CreateRequestContext → http_module)
			// fall through to the local-only error page. We only annotate.
			init_failure_kind_ = InitFailureKind::kPostConfigFailed;
			init_error_message_ = error_message;
			return nullptr;
		}
		if (global_statistics == nullptr) {
			IisRewriteDriverFactory::InitStats(driver_factory_->statistics());
		}
		driver_factory_->SetServerContextMessageHandler(server_context);
		driver_factory_->RootInit();
		driver_factory_->ChildInit();
		driver_factory_->ReportPoolSizes();

		// The daemon startup check.  Engages when the site set EITHER
		// daemon option -- one alone is the shared half-configuration
		// mistake, answered with one line and in-place optimization off,
		// before any library loads, exactly as on the Apache port; with
		// both unset the gate function below touches nothing at all (no
		// adapter object, no library load, no log line, no event-log
		// entry).  The process-wide registry owns one adapter per
		// distinct (library, socket, volume) triple for the life of the
		// process: the client library is never unloaded, so reusing the
		// adapter across this context's rebuilds keeps the loader
		// reference count and the handle count flat.  A configuration
		// edit that leaves the paths unchanged does not re-probe, so
		// every verdict, the split included, lives until the process
		// ends -- with one exception: a daemon that was not running when
		// this site first started in a worker process is looked for
		// again by the serving accessor (at most once per retry
		// interval), so the worker picks it up without a pool recycle
		// once it answers.  Every verdict except the split leaves the
		// site serving normally.
		{
			IisRewriteOptions* daemon_options =
				dynamic_cast<IisRewriteOptions*>(server_context->global_options());
			if (daemon_options != nullptr) {
				IisDaemonCheckRegistry::Result daemon = CheckSite(
					daemon_options->daemon_socket_path(),
					daemon_options->daemon_volume_path(),
					driver_factory_->message_handler());
				daemon_handler_registered_ = (daemon.adapter != nullptr);
				server_context->set_daemon_adapter(daemon.adapter);
				if (daemon.adapter != nullptr) {
					// Removed again in Shutdown: the adapter outlives the
					// factory that owns the statistics.
					volume_state_adapter_ = daemon.adapter;
					daemon.adapter->PublishVolumeState(
						driver_factory_->statistics(),
						daemon_options->in_place_rewriting_enabled());
				}
				if (daemon.split) {
					init_failure_kind_ = InitFailureKind::kDaemonVolumeSplit;
					failed_init_path_ =
						daemon_options->daemon_volume_path();
					ok_ = false;
					driver_factory_->ShutDown();
					return nullptr;
				}
			}
		}
		// A purge reaches the optimizer's copies of this site's files from
		// the first request on, whatever the HTML cache does.
		server_context->InitDaemonFilePurgeFence(site_id);

		// Verify the cache path is configured, exists, and is writable by the
		// worker identity. Each failure mode populates init_failure_kind_ +
		// init_error_message_ + failed_init_path_ (set on failure paths
		// only; renamed from failed_cache_path_ when LogDir auto-create
		// landed, since LogDir
		// failures now use the same member) so the
		// local-only error page in
		// IisHttpModule::OnResolveRequestCache can render an actionable
		// diagnostic (which path, which identity, which OS error) and a stable
		// X-Pagespeed-Init-Status response header for CI / test fixtures
		// to match on without scraping the page body.
		auto cache_path = server_context->global_system_rewrite_options()->file_cache_path();
		IisRewriteOptions* effective_options =
			dynamic_cast<IisRewriteOptions*>(server_context->global_options());

		// Case 1: no FileCachePath at all. This is the classic "module
		// loaded but pagespeed.config missing or empty" symptom.
		if (cache_path.empty()) {
			init_failure_kind_ = InitFailureKind::kCachePathEmpty;
			failed_init_path_ = cache_path;
			driver_factory_->message_handler()->Message(kError,
				"FileCachePath is empty in pagespeed.config");
			ok_ = false;
			driver_factory_->ShutDown();
			return nullptr;
		}

		// Emit the AutoCreateCachePath status once per
		// process (this IisProcessContext is per-site; the directive is
		// process-scope). The std::call_once gate ensures multi-site
		// hosts get one line not N.
		std::call_once(g_auto_create_log_once, [&]() {
			const bool on = effective_options != nullptr
				? effective_options->auto_create_cache_path()
				: true;
			driver_factory_->message_handler()->Message(kInfo,
				"AutoCreateCachePath: %s", on ? "on" : "off");
		});

		// When AutoCreateCachePath is on
		// (default) AND the path passes the hardcoded prefix guardrail
		// (PageSpeed\cache\ OR IISWebSpeed\cache\), the factory's
		// mkdir+probe+conditional-ACL sequence ran before PostConfig. On success,
		// the directory exists and is writable — skip the legacy
		// existence check and proceed to the post-create write probe.
		// On failure, surface kCachePathCreateFailed with the
		// underlying Win32 error. If AutoCreateCachePath is off OR
		// the path is out-of-prefix, fall through to the legacy
		// existence check (which sets kCachePathMissing; its
		// diagnostic copy surfaces the prefix rationale).
		//
		// Prefix gating runs HERE via IsPathInAutoCreatePrefix() — not
		// inside EnsureDirectoryWritable — so the dispatch can no
		// longer be silently re-routed by a future edit to a
		// stringly-typed error message.
		if (auto_create_cache_dir && !cache_dir_ready) {
			init_failure_kind_ = InitFailureKind::kCachePathCreateFailed;
			init_error_message_ = cache_dir_error;
			failed_init_path_ = cache_path;
			driver_factory_->message_handler()->Message(kError,
				"Auto-create of FileCachePath failed: %s (identity: %s) - %s",
				cache_path.c_str(), app_pool_identity_.c_str(),
				cache_dir_error.c_str());
			ok_ = false;
			driver_factory_->ShutDown();
			return nullptr;
		}

		// Case 2: path is set but does not resolve to a directory. Distinct
		// from "not writable" because the operator remedy differs: create
		// the directory (and grant ACLs) rather than just grant ACLs.
		// Skipped when auto-create above already created+probed the dir.
		if (!cache_dir_ready) {
			DWORD attrs = GetFileAttributesA(cache_path.c_str());
			if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
				init_failure_kind_ = InitFailureKind::kCachePathMissing;
				DWORD gle = GetLastError();
				init_error_message_ = Win32ErrorString(gle);
				failed_init_path_ = cache_path;
				driver_factory_->message_handler()->Message(kError,
					"FileCachePath does not exist or is not a directory: %s (%s)",
					cache_path.c_str(), init_error_message_.c_str());
				ok_ = false;
				driver_factory_->ShutDown();
				return nullptr;
			}
		}

		// Case 3: directory exists but is not writable by the worker. Use
		// the existing OpenTempFile probe (real-world I/O including any
		// AV/EDR filter-driver interference, not just ACL inspection).
		// Note: when auto-create succeeded above, the factory already
		// ran an OpenTempFile probe; this second probe is a
		// belt-and-braces re-check and costs microseconds in the
		// common case.
		bool cache_path_ok = false;
		GoogleString last_io_error;
		{
			GoogleString tc = cache_path;
			if (tc[0] == '/' && tc[tc.size() - 1] != '/') {
				tc += "/";
			} else if (tc[tc.size() - 1] != '\\') {
				tc += "\\";
			}
			auto tempfile = driver_factory_->file_system()->OpenTempFile(
				tc, driver_factory_->message_handler());
			if (tempfile) {
				cache_path_ok = true;
				GoogleString fn = tempfile->filename();
				if (tempfile->Write("test", driver_factory_->message_handler())) {
					if (!tempfile->Flush(driver_factory_->message_handler())) {
						// Capture Win32 error code BEFORE any subsequent
						// I/O (Close, RemoveFile, even the next branch's
						// Close-failed assignment) clobbers GetLastError().
						last_io_error = Win32ErrorString(GetLastError());
						cache_path_ok = false;
					}
				} else {
					last_io_error = Win32ErrorString(GetLastError());
					cache_path_ok = false;
				}
				if (!driver_factory_->file_system()->Close(
					    tempfile, driver_factory_->message_handler())) {
					// Only overwrite last_io_error if we don't already have
					// one from Write/Flush above; the earliest failure is
					// the most diagnostic.
					if (last_io_error.empty()) {
						last_io_error = Win32ErrorString(GetLastError());
					}
					cache_path_ok = false;
				}
				driver_factory_->file_system()->RemoveFile(
					fn.c_str(), driver_factory_->message_handler());
			} else {
				// Best-effort: OpenTempFile didn't go through GetLastError(),
				// but it's the most likely source if anything was logged.
				last_io_error = Win32ErrorString(GetLastError());
			}
		}

		if (!cache_path_ok) {
			init_failure_kind_ = InitFailureKind::kCachePathUnwritable;
			init_error_message_ = last_io_error.empty()
				? GoogleString("write probe failed")
				: last_io_error;
			failed_init_path_ = cache_path;
			driver_factory_->message_handler()->Message(kError,
				"Server context cache path not writeable: %s (identity: %s)",
				cache_path.c_str(), app_pool_identity_.c_str());
			ok_ = false;
			driver_factory_->ShutDown();
			return nullptr;
		}

		// LogDir auto-create.
		// Parallel structure to the cache path block above; deliberately
		// placed AFTER cache succeeds so cache failures (the louder,
		// trial-customer-visible class) render their dedicated
		// diagnostic page first. Gated on:
		//   - LogDir non-empty (pre-existing module behaviour leaves
		//     LogDir empty in some configurations — nothing to create)
		//   - AutoCreateLogDir = on (default; opt-out per directive)
		//   - LogDir in one of the canonical logs prefixes
		//     (PageSpeed\logs\ or IISWebSpeed\logs\) — out-of-prefix
		//     LogDir values are operator-customized and we leave them
		//     untouched, preserving the behaviour from before LogDir
		//     auto-create existed.
		// ACL grant on the conditional suspenders leg is RX+W (no
		// DELETE), mirroring Product.wxs GrantLogAcl — workers append
		// to logs but admin owns rotation.
		auto log_dir = server_context->global_system_rewrite_options()->log_dir();
		const bool auto_create_log_on = effective_options != nullptr
			? effective_options->auto_create_log_dir()
			: true;
		if (!log_dir.empty() && auto_create_log_on &&
		    driver_factory_->IsLogDirInAutoCreatePrefix(log_dir)) {
			GoogleString log_err;
			if (!driver_factory_->EnsureDirectoryWritable(
				    log_dir, &log_err,
				    driver_factory_->LogDirAclMask())) {
				init_failure_kind_ = InitFailureKind::kLogDirCreateFailed;
				init_error_message_ = log_err;
				failed_init_path_ = log_dir;
				driver_factory_->message_handler()->Message(kError,
					"Auto-create of LogDir failed: %s (identity: %s) - %s",
					log_dir.c_str(), app_pool_identity_.c_str(),
					log_err.c_str());
				ok_ = false;
				driver_factory_->ShutDown();
				return nullptr;
			}
		}

		fetch_factory_ = new ProxyFetchFactory(server_context);
		server_context->set_fetch_factory(fetch_factory_);
		driver_factory_->StartThreads();
		server_context_ = server_context;
	}
	return server_context_;
}

namespace {

// The process-wide release thread. Deliberately leaked: a static whose
// destructor joins a thread would run at DLL unload under the loader lock.
// IisModuleFactory::Terminate drains and joins it explicitly instead.
DeferredReleaseQueue* ReleaseQueue() {
	static DeferredReleaseQueue* queue = new DeferredReleaseQueue;
	return queue;
}

}  // namespace

// Stops the background threads of every site of `factory`, which use its timer,
// message handlers and statistics.  False when one is still at work after about
// two seconds, shared by all sites: a thread that hangs in a file operation
// must not hold up the release queue for ever.
static bool StopBackgroundWork(IisRewriteDriverFactory* factory)
{
	// Collected first: the visit holds a factory lock.
	std::vector<IisServerContext*> sites;
	factory->ForEachServerContext([&sites](ServerContext* server_context) {
		// Every server context of this factory is one
		// (MakeIisServerContext).
		sites.push_back(static_cast<IisServerContext*>(server_context));
	});
	const auto deadline =
		std::chrono::steady_clock::now() + std::chrono::seconds(2);
	bool stopped = true;
	for (IisServerContext* site : sites) {
		// Every site is asked, also after one that did not stop.
		if (!site->StopBackgroundWork(deadline)) stopped = false;
	}
	return stopped;
}

// Threading rule (issue 313): the final shutdown of a site state runs on a
// thread that is not one of its own pool threads and holds no request or
// factory lock, as the other ports do at process exit.
// Set when the module stops, just before the release thread is drained and
// joined.  A site state whose last reference goes after that is left as it
// is: nothing is shut down any more.
static std::atomic<bool> module_stopped(false);

void IisProcessContext::ReleaseLast(IisProcessContext* context)
{
	if (module_stopped.load()) {
		return;
	}
	ReleaseQueue()->Post([context] {
		context->Shutdown();
		delete context;
	});
}

void IisProcessContext::DrainDeferredReleases()
{
	module_stopped.store(true);
	ReleaseQueue()->StopAndDrain();
}

void IisProcessContext::Shutdown()
{
	// TODO: looks like barrierincrement has become unnessecary
	if (stopped_.BarrierIncrement(1) == 1)
	{
		// server_context_mutex_ is created lazily by the first
		// GetServerContext call; a context whose site never served a request
		// reaches Shutdown with it still NULL.
		if (server_context_mutex_ != nullptr) server_context_mutex_->Lock();
		message_handler_->Message( net_instaweb::kInfo, "delete driver factory");
	
		if (driver_factory_ != nullptr)
		{
			// The process-wide registry's adapters outlive this context:
			// a configuration edit deletes the factory (and with it the
			// handler) while the adapters stay, so the handler this
			// context registered with the registry comes out again
			// before the delete.
			if (daemon_handler_registered_)
			{
				IisDaemonCheckRegistry::Get()->UnregisterSiteHandler(
					driver_factory_->message_handler());
				daemon_handler_registered_ = false;
			}
			if (volume_state_adapter_ != nullptr)
			{
				volume_state_adapter_->RemoveVolumeStateStatistics(
					driver_factory_->statistics());
				volume_state_adapter_ = nullptr;
			}
			// The factory frees its statistics before its server contexts, so
			// their background threads stop first.
			if (StopBackgroundWork(driver_factory_))
			{
				delete driver_factory_;
			}
			else
			{
				// A thread is still at work and may use anything the factory
				// or its server contexts own.  All of it is shut down and
				// then left in memory until the worker process ends: one
				// site's configuration, statistics and in-memory caches, and
				// only for a configuration change that meets a thread that
				// hangs.
				message_handler_->Message(net_instaweb::kWarning,
					"A background thread of a replaced site configuration did "
					"not stop in time; its memory is kept until the worker "
					"process ends.");
				driver_factory_->ShutDown();
			}
			driver_factory_ = nullptr;
		}
		if ( fetch_factory_ != nullptr ) {
			message_handler_->Message( net_instaweb::kInfo, "delete fetch factory");
			delete fetch_factory_;
			fetch_factory_ = nullptr;
		}
		if (root_options_ != nullptr)
		{
			delete root_options_;
			root_options_ = nullptr;
		}


		message_handler_->Message(kInfo, "Iis Process Context terminated");
		delete message_handler_;
		message_handler_ = nullptr;


		if (server_context_mutex_ != nullptr) {
			server_context_mutex_->Unlock();
			delete server_context_mutex_;
			server_context_mutex_= nullptr;
		}
	}
}

IisProcessContext::~IisProcessContext() 
{
}	

}                                                                     


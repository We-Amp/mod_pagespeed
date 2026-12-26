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

#include "net/instaweb/rewriter/public/rewrite_options.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/experiment_util.h"
#include "net/instaweb/rewriter/public/file_load_policy.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/base64_util.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/null_rw_lock.h"
#include "pagespeed/kernel/base/stl_util.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/time_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "pagespeed/kernel/http/user_agent_matcher.h"
#include "pagespeed/system/daemon_html_path_rules.h"

namespace net_instaweb {

// Option names.
// TODO(matterbury): Evaluate these filters to check which ones aren't global,
// rather are (say) Apache specific, and move them out.
// TODO(jmarantz): Use consistent naming from semantic_type.h for all option
// names that reference css/styles/js/scripts etc. such as CssPreserveUrls.
const char RewriteOptions::kAddOptionsToUrls[] = "AddOptionsToUrls";
const char RewriteOptions::kAgentOptimize[] = "AgentOptimize";
const char RewriteOptions::kAcceptInvalidSignatures[] =
    "AcceptInvalidSignatures";
const char RewriteOptions::kAccessControlAllowOrigins[] =
    "AccessControlAllowOrigins";
const char RewriteOptions::kAllowAllRequestOptions[] = "AllowAllRequestOptions";
const char RewriteOptions::kAllowLoggingUrlsInLogRecord[] =
    "AllowLoggingUrlsInLogRecord";
const char RewriteOptions::kAllowOptionsToBeSetByCookies[] =
    "AllowOptionsToBeSetByCookies";
const char RewriteOptions::kAlwaysRewriteCss[] = "AlwaysRewriteCss";
const char RewriteOptions::kAmpLinkPattern[] = "AmpLinkPattern";
const char RewriteOptions::kAnalyticsID[] = "AnalyticsID";
const char RewriteOptions::kAvoidRenamingIntrospectiveJavascript[] =
    "AvoidRenamingIntrospectiveJavascript";
const char RewriteOptions::kAwaitPcacheLookup[] = "AwaitPcacheLookup";
const char RewriteOptions::kBeaconReinstrumentTimeSec[] =
    "BeaconReinstrumentTimeSec";
const char RewriteOptions::kBeaconUrl[] = "BeaconUrl";
const char RewriteOptions::kCacheFragment[] = "CacheFragment";
const char RewriteOptions::kCacheSmallImagesUnrewritten[] =
    "CacheSmallImagesUnrewritten";
const char RewriteOptions::kClientDomainRewrite[] = "ClientDomainRewrite";
const char RewriteOptions::kCombineAcrossPaths[] = "CombineAcrossPaths";
const char RewriteOptions::kCompressMetadataCache[] = "CompressMetadataCache";
const char RewriteOptions::kContentExperimentID[] = "ContentExperimentID";
const char RewriteOptions::kContentExperimentVariantID[] =
    "ContentExperimentVariantID";
const char RewriteOptions::kCriticalCssAboveTheFoldOnly[] =
    "CriticalCssAboveTheFoldOnly";
const char RewriteOptions::kCriticalImagesBeaconEnabled[] =
    "CriticalImagesBeaconEnabled";
const char RewriteOptions::kCssFlattenMaxBytes[] = "CssFlattenMaxBytes";
const char RewriteOptions::kCssImageInlineMaxBytes[] = "CssImageInlineMaxBytes";
const char RewriteOptions::kCssInlineMaxBytes[] = "CssInlineMaxBytes";
const char RewriteOptions::kCssOutlineMinBytes[] = "CssOutlineMinBytes";
const char RewriteOptions::kCssParseMaxBytes[] = "CssParseMaxBytes";
const char RewriteOptions::kCssPreserveURLs[] = "CssPreserveURLs";
const char RewriteOptions::kDebugOutputMaxBytes[] = "DebugOutputMaxBytes";
const char RewriteOptions::kDefaultCacheHtml[] = "DefaultCacheHtml";
const char RewriteOptions::kDisableRewriteOnNoTransform[] =
    "DisableRewriteOnNoTransform";
const char RewriteOptions::kDisableBackgroundFetchesForBots[] =
    "DisableBackgroundFetchesForBots";
const char RewriteOptions::kDocumentImageInlineMaxBytes[] =
    "DocumentImageInlineMaxBytes";
const char RewriteOptions::kDomainRewriteCookies[] = "DomainRewriteCookies";
const char RewriteOptions::kDomainRewriteHyperlinks[] =
    "DomainRewriteHyperlinks";
const char RewriteOptions::kDomainShardCount[] = "DomainShardCount";
const char RewriteOptions::kDownstreamCachePurgeMethod[] =
    "DownstreamCachePurgeMethod";
const char RewriteOptions::kDownstreamCacheRebeaconingKey[] =
    "DownstreamCacheRebeaconingKey";
const char RewriteOptions::kDownstreamCacheRewrittenPercentageThreshold[] =
    "DownstreamCacheRewrittenPercentageThreshold";
const char RewriteOptions::kEnableAggressiveRewritersForMobile[] =
    "EnableAggressiveRewritersForMobile";
const char RewriteOptions::kEnableDeferJsExperimental[] =
    "EnableDeferJsExperimental";
const char RewriteOptions::kEnableCachePurge[] = "EnableCachePurge";
const char RewriteOptions::kEnableExtendedInstrumentation[] =
    "EnableExtendedInstrumentation";
const char RewriteOptions::kEnableLazyLoadHighResImages[] =
    "EnableLazyLoadHighResImages";
const char RewriteOptions::kEnablePrioritizingScripts[] =
    "EnablePrioritizingScripts";
const char RewriteOptions::kEnabled[] = "EnableRewriting";
const char RewriteOptions::kEnrollExperiment[] = "EnrollExperiment";
const char RewriteOptions::kExperimentCookieDurationMs[] =
    "ExperimentCookieDurationMs";
const char RewriteOptions::kExperimentSlot[] = "ExperimentSlot";
const char RewriteOptions::kFetcherProxy[] = "FetchProxy";
const char RewriteOptions::kFinderPropertiesCacheExpirationTimeMs[] =
    "FinderPropertiesCacheExpirationTimeMs";
const char RewriteOptions::kFinderPropertiesCacheRefreshTimeMs[] =
    "FinderPropertiesCacheRefreshTimeMs";
const char RewriteOptions::kFlushBufferLimitBytes[] = "FlushBufferLimitBytes";
const char RewriteOptions::kFlushHtml[] = "FlushHtml";
const char RewriteOptions::kFollowFlushes[] = "FollowFlushes";
const char RewriteOptions::kForbidAllDisabledFilters[] =
    "ForbidAllDisabledFilters";
const char RewriteOptions::kGoogleFontCssInlineMaxBytes[] =
    "GoogleFontCssInlineMaxBytes";
const char RewriteOptions::kHideRefererUsingMeta[] = "HideRefererUsingMeta";
const char RewriteOptions::kHttpCacheCompressionLevel[] =
    "HttpCacheCompressionLevel";
const char RewriteOptions::kHonorCsp[] = "HonorCsp";
const char RewriteOptions::kIdleFlushTimeMs[] = "IdleFlushTimeMs";
const char RewriteOptions::kImageInlineMaxBytes[] = "ImageInlineMaxBytes";
const char RewriteOptions::kImageJpegNumProgressiveScans[] =
    "ImageJpegNumProgressiveScans";
const char RewriteOptions::kImageJpegNumProgressiveScansForSmallScreens[] =
    "ImageJpegNumProgressiveScansForSmallScreens";
const char RewriteOptions::kImageJpegRecompressionQuality[] =
    "JpegRecompressionQuality";
const char RewriteOptions::kImageJpegRecompressionQualityForSmallScreens[] =
    "JpegRecompressionQualityForSmallScreens";
const char RewriteOptions::kImageJpegQualityForSaveData[] =
    "JpegQualityForSaveData";
const char RewriteOptions::kImageLimitOptimizedPercent[] =
    "ImageLimitOptimizedPercent";
const char RewriteOptions::kImageLimitRenderedAreaPercent[] =
    "ImageLimitRenderedAreaPercent";
const char RewriteOptions::kImageLimitResizeAreaPercent[] =
    "ImageLimitResizeAreaPercent";
const char RewriteOptions::kImageMaxRewritesAtOnce[] = "ImageMaxRewritesAtOnce";
const char RewriteOptions::kImagePreserveURLs[] = "ImagePreserveURLs";
const char RewriteOptions::kImageResizeTargetDensityPercent[] =
    "ImageResizeTargetDensityPercent";
const char RewriteOptions::kImageProvenanceCarry[] = "ImageProvenanceCarry";
const char RewriteOptions::kImageRecompressionQuality[] =
    "ImageRecompressionQuality";
const char RewriteOptions::kImageResolutionLimitBytes[] =
    "ImageResolutionLimitBytes";
const char RewriteOptions::kImageWebpRecompressionQuality[] =
    "WebpRecompressionQuality";
const char RewriteOptions::kImageWebpRecompressionQualityForSmallScreens[] =
    "WebpRecompressionQualityForSmallScreens";
const char RewriteOptions::kImageWebpAnimatedRecompressionQuality[] =
    "WebpAnimatedRecompressionQuality";
const char RewriteOptions::kImageWebpQualityForSaveData[] =
    "WebpQualityForSaveData";
const char RewriteOptions::kImageWebpTimeoutMs[] = "WebpTimeoutMs";
const char RewriteOptions::kImageMaxAnimatedFrames[] = "ImageMaxAnimatedFrames";
const char RewriteOptions::kImageAvifRecompressionQuality[] =
    "AvifRecompressionQuality";
const char RewriteOptions::kImageAvifRecompressionQualityForSmallScreens[] =
    "AvifRecompressionQualityForSmallScreens";
const char RewriteOptions::kImageAvifAnimatedRecompressionQuality[] =
    "AvifAnimatedRecompressionQuality";
const char RewriteOptions::kImageAvifQualityForSaveData[] =
    "AvifQualityForSaveData";
const char RewriteOptions::kImageAvifTimeoutMs[] = "AvifTimeoutMs";
const char RewriteOptions::kImplicitCacheTtlMs[] = "ImplicitCacheTtlMs";
const char RewriteOptions::kInPlaceResourceOptimization[] =
    "InPlaceResourceOptimization";
const char RewriteOptions::kInPlaceSMaxAgeSec[] = "InPlaceSMaxAgeSec";
const char RewriteOptions::kInPlaceWaitForOptimized[] =
    "InPlaceWaitForOptimized";
const char RewriteOptions::kInPlacePreemptiveRewriteCss[] =
    "InPlacePreemptiveRewriteCss";
const char RewriteOptions::kInPlacePreemptiveRewriteCssImages[] =
    "InPlacePreemptiveRewriteCssImages";
const char RewriteOptions::kInPlacePreemptiveRewriteImages[] =
    "InPlacePreemptiveRewriteImages";
const char RewriteOptions::kInPlacePreemptiveRewriteJavascript[] =
    "InPlacePreemptiveRewriteJavascript";
const char RewriteOptions::kIgnoreClientDirectives[] = "IgnoreClientDirectives";
const char RewriteOptions::kInPlaceCorsGuard[] = "InPlaceCorsGuard";
const char RewriteOptions::kInPlaceRewriteDeadlineMs[] =
    "InPlaceRewriteDeadlineMs";
const char RewriteOptions::kIncreaseSpeedTracking[] = "IncreaseSpeedTracking";
const char RewriteOptions::kInlineOnlyCriticalImages[] =
    "InlineOnlyCriticalImages";
const char RewriteOptions::kJsInlineMaxBytes[] = "JsInlineMaxBytes";
const char RewriteOptions::kJsOutlineMinBytes[] = "JsOutlineMinBytes";
const char RewriteOptions::kJsPreserveURLs[] = "JsPreserveURLs";
const char RewriteOptions::kLazyloadImagesAfterOnload[] =
    "LazyloadImagesAfterOnload";
const char RewriteOptions::kLazyloadImagesBlankUrl[] = "LazyloadImagesBlankUrl";
const char RewriteOptions::kLazyloadImagesMode[] = "LazyloadImagesMode";
const char RewriteOptions::kLazyloadImagesSkipFirst[] =
    "LazyloadImagesSkipFirst";
const char RewriteOptions::kLoadFromFileCacheTtlMs[] = "LoadFromFileCacheTtlMs";
const char RewriteOptions::kLogBackgroundRewrite[] = "LogBackgroundRewrite";
const char RewriteOptions::kLogMobilizationSamples[] = "LogMobilizationSamples";
const char RewriteOptions::kLogRewriteTiming[] = "LogRewriteTiming";
const char RewriteOptions::kLogUrlIndices[] = "LogUrlIndices";
const char RewriteOptions::kLowercaseHtmlNames[] = "LowercaseHtmlNames";
const char RewriteOptions::kMaxCacheableResponseContentLength[] =
    "MaxCacheableContentLength";
const char RewriteOptions::kMaxCombinedCssBytes[] = "MaxCombinedCssBytes";
const char RewriteOptions::kMaxCombinedJsBytes[] = "MaxCombinedJsBytes";
const char RewriteOptions::kMaxHtmlCacheTimeMs[] = "MaxHtmlCacheTimeMs";
const char RewriteOptions::kMaxHtmlParseBytes[] = "MaxHtmlParseBytes";
const char RewriteOptions::kMaxImageSizeLowResolutionBytes[] =
    "MaxImageSizeLowResolutionBytes";
const char RewriteOptions::kMaxInlinedPreviewImagesIndex[] =
    "MaxInlinedPreviewImagesIndex";
const char RewriteOptions::kMaxLowResImageSizeBytes[] =
    "MaxLowResImageSizeBytes";
const char RewriteOptions::kMaxLowResToHighResImageSizePercentage[] =
    "MaxLowResToHighResImageSizePercentage";
const char RewriteOptions::kMaxRewriteInfoLogSize[] = "MaxRewriteInfoLogSize";
const char RewriteOptions::kMaxUrlSegmentSize[] = "MaxSegmentLength";
const char RewriteOptions::kMaxUrlSize[] = "MaxUrlSize";
const char RewriteOptions::kMetadataCacheStalenessThresholdMs[] =
    "MetadataCacheStalenessThresholdMs";
const char RewriteOptions::kMinImageSizeLowResolutionBytes[] =
    "MinImageSizeLowResolutionBytes";
const char RewriteOptions::kMinResourceCacheTimeToRewriteMs[] =
    "MinResourceCacheTimeToRewriteMs";
const char RewriteOptions::kModifyCachingHeaders[] = "ModifyCachingHeaders";
const char RewriteOptions::kNoop[] = "Noop";
const char RewriteOptions::kNoTransformOptimizedImages[] =
    "NoTransformOptimizedImages";
const char RewriteOptions::kNonCacheablesForCachePartialHtml[] =
    "NonCacheablesForCachePartialHtml";
const char RewriteOptions::kObliviousPagespeedUrls[] = "ObliviousPagespeedUrls";
const char RewriteOptions::kOptionCookiesDurationMs[] =
    "OptionCookiesDurationMs";
const char RewriteOptions::kOverrideCachingTtlMs[] = "OverrideCachingTtlMs";
const char RewriteOptions::kPngLossyFallbackMaxSizePercent[] =
    "PngLossyFallbackMaxSizePercent";
const char RewriteOptions::kPngLossyFallbackMinBytesPerMegapixel[] =
    "PngLossyFallbackMinBytesPerMegapixel";
const char RewriteOptions::kPreserveImageProvenance[] =
    "PreserveImageProvenance";
const char RewriteOptions::kPreserveSubresourceHints[] =
    "PreserveSubresourceHints";
const char RewriteOptions::kPreserveUrlRelativity[] = "PreserveUrlRelativity";
const char RewriteOptions::kPrivateNotVaryForIE[] = "PrivateNotVaryForIE";
const char RewriteOptions::kPubliclyCacheMismatchedHashesExperimental[] =
    "PubliclyCacheMismatchedHashesExperimental";
const char RewriteOptions::kProactivelyFreshenUserFacingRequest[] =
    "ProactivelyFreshenUserFacingRequest";
const char RewriteOptions::kProactiveResourceFreshening[] =
    "ProactiveResourceFreshening";
const char RewriteOptions::kProgressiveJpegMinBytes[] =
    "ProgressiveJpegMinBytes";
const char RewriteOptions::kRejectBlacklisted[] = "RejectBlacklisted";
const char RewriteOptions::kRejectBlacklistedStatusCode[] =
    "RejectBlacklistedStatusCode";
const char RewriteOptions::kReportUnloadTime[] = "ReportUnloadTime";
const char RewriteOptions::kRespectVary[] = "RespectVary";
const char RewriteOptions::kRespectXForwardedProto[] = "RespectXForwardedProto";
const char RewriteOptions::kResponsiveImageDensities[] =
    "ResponsiveImageDensities";
const char RewriteOptions::kRewriteDeadlineMs[] = "RewriteDeadlinePerFlushMs";
const char RewriteOptions::kRewriteLevel[] = "RewriteLevel";
const char RewriteOptions::kRewriteDataSrcset[] = "RewriteDataSrcset";
const char RewriteOptions::kRewritePictureSources[] = "RewritePictureSources";
const char RewriteOptions::kRewriteRandomDropPercentage[] =
    "RewriteRandomDropPercentage";
const char RewriteOptions::kRewriteUncacheableResources[] =
    "RewriteUncacheableResources";
const char RewriteOptions::kRulePackFile[] = "RulePackFile";
const char RewriteOptions::kRulePackMode[] = "RulePackMode";
const char RewriteOptions::kAgentClassCounters[] = "AgentClassCounters";
const char RewriteOptions::kDaemonHtmlCache[] = "DaemonHtmlCache";
const char RewriteOptions::kDaemonHtmlCacheAgentDefaultMaxAge[] =
    "DaemonHtmlCacheAgentDefaultMaxAge";
const char RewriteOptions::kDaemonHtmlCacheCredentialed[] =
    "DaemonHtmlCacheCredentialed";
const char RewriteOptions::kDaemonHtmlCacheGrace[] = "DaemonHtmlCacheGrace";
const char RewriteOptions::kDaemonHtmlCacheIgnoreCookie[] =
    "DaemonHtmlCacheIgnoreCookie";
const char RewriteOptions::kDaemonHtmlCacheIgnoreCookies[] =
    "DaemonHtmlCacheIgnoreCookies";
const char RewriteOptions::kDaemonHtmlCacheMaxAge[] = "DaemonHtmlCacheMaxAge";
const char RewriteOptions::kDaemonHtmlCachePolicy[] = "DaemonHtmlCachePolicy";
const char RewriteOptions::kDaemonHtmlCachePolicyRefused[] =
    "DaemonHtmlCachePolicyRefused";
const char RewriteOptions::kDaemonHtmlCacheServeScope[] =
    "DaemonHtmlCacheServeScope";
const char RewriteOptions::kDaemonHtmlMaxBytes[] = "DaemonHtmlMaxBytes";
const char RewriteOptions::kRulePackRequireSigned[] = "RulePackRequireSigned";
const char RewriteOptions::kRulePackTrustKey[] = "RulePackTrustKey";
const char RewriteOptions::kRunningExperiment[] = "RunExperiment";
const char RewriteOptions::kServeStaleIfFetchError[] = "ServeStaleIfFetchError";
const char RewriteOptions::kServeStaleWhileRevalidateThresholdSec[] =
    "ServeStaleWhileRevalidateThresholdSec";
const char RewriteOptions::kServeXhrAccessControlHeaders[] =
    "ServeXhrAccessControlHeaders";
const char RewriteOptions::kStickyQueryParameters[] = "StickyQueryParameters";
const char RewriteOptions::kSupportNoScriptEnabled[] = "SupportNoScriptEnabled";
const char
    RewriteOptions::kTestOnlyPrioritizeCriticalCssDontApplyOriginalCss[] =
        "TestOnlyPrioritizeCriticalCssDontApplyOriginalCss";
const char RewriteOptions::kUseBlankImageForInlinePreview[] =
    "UseBlankImageForInlinePreview";
const char RewriteOptions::kUseExperimentalJsMinifier[] =
    "UseExperimentalJsMinifier";
const char RewriteOptions::kUseFallbackPropertyCacheValues[] =
    "UseFallbackPropertyCacheValues";
const char RewriteOptions::kUseImageScanlineApi[] = "UseImageScanlineApi";
const char RewriteOptions::kDetectHydratedPages[] = "DetectHydratedPages";
const char RewriteOptions::kExposeVersionInHeaders[] = "ExposeVersionInHeaders";
const char RewriteOptions::kXModPagespeedHeaderValue[] = "XHeaderValue";
const char RewriteOptions::kXPsaBlockingRewrite[] = "BlockingRewriteKey";

const char RewriteOptions::kAllow[] = "Allow";
const char RewriteOptions::kAllowVaryOn[] = "AllowVaryOn";
const char RewriteOptions::kBlockingRewriteRefererUrls[] =
    "BlockingRewriteRefererUrls";
const char RewriteOptions::kDisableFilters[] = "DisableFilters";
const char RewriteOptions::kDisallow[] = "Disallow";
const char RewriteOptions::kDomain[] = "Domain";
const char RewriteOptions::kDownstreamCachePurgeLocationPrefix[] =
    "DownstreamCachePurgeLocationPrefix";
const char RewriteOptions::kEnableFilters[] = "EnableFilters";
const char RewriteOptions::kExperimentVariable[] = "ExperimentVariable";
const char RewriteOptions::kExperimentSpec[] = "ExperimentSpec";
const char RewriteOptions::kForbidFilters[] = "ForbidFilters";
const char RewriteOptions::kInlineResourcesWithoutExplicitAuthorization[] =
    "InlineResourcesWithoutExplicitAuthorization";
const char RewriteOptions::kRetainComment[] = "RetainComment";
const char RewriteOptions::kPermitIdsForCssCombining[] =
    "PermitIdsForCssCombining";
const char RewriteOptions::kAddResourceHeader[] = "AddResourceHeader";
const char RewriteOptions::kCustomFetchHeader[] = "CustomFetchHeader";
const char RewriteOptions::kLoadFromFile[] = "LoadFromFile";
const char RewriteOptions::kLoadFromFileMatch[] = "LoadFromFileMatch";
const char RewriteOptions::kLoadFromFileRule[] = "LoadFromFileRule";
const char RewriteOptions::kLoadFromFileRuleMatch[] = "LoadFromFileRuleMatch";
const char RewriteOptions::kMapOriginDomain[] = "MapOriginDomain";
const char RewriteOptions::kMapRewriteDomain[] = "MapRewriteDomain";
const char RewriteOptions::kMapProxyDomain[] = "MapProxyDomain";
const char RewriteOptions::kShardDomain[] = "ShardDomain";
const char RewriteOptions::kUrlValuedAttribute[] = "UrlValuedAttribute";
const char RewriteOptions::kLibrary[] = "Library";
const char RewriteOptions::kCacheFlushFilename[] = "CacheFlushFilename";
const char RewriteOptions::kCacheFlushPollIntervalSec[] =
    "CacheFlushPollIntervalSec";
const char RewriteOptions::kCycloneZeroCopy[] = "CycloneZeroCopy";
const char RewriteOptions::kCycloneZeroCopyServe[] = "CycloneZeroCopyServe";
const char RewriteOptions::kCycloneRamCacheKb[] = "CycloneRamCacheKb";
const char RewriteOptions::kAsyncMetadataL2Writes[] = "AsyncMetadataL2Writes";
const char RewriteOptions::kFetchHttps[] = "FetchHttps";
const char RewriteOptions::kFetcherTimeOutMs[] = "FetcherTimeOutMs";
const char RewriteOptions::kNegativeDeadlineFetchWaitMs[] =
    "NegativeDeadlineFetchWaitMs";
const char RewriteOptions::kFileCacheCleanSizeKb[] = "FileCacheSizeKb";
const char RewriteOptions::kFileCachePath[] = "FileCachePath";
const char RewriteOptions::kFileCacheSmallTierPercent[] =
    "FileCacheSmallTierPercent";
const char RewriteOptions::kLogDir[] = "LogDir";
const char RewriteOptions::kLruCacheByteLimit[] = "LRUCacheByteLimit";
const char RewriteOptions::kLruCacheKbPerProcess[] = "LRUCacheKbPerProcess";
const char RewriteOptions::kMemcachedServers[] = "MemcachedServers";
const char RewriteOptions::kMemcachedThreads[] = "MemcachedThreads";
const char RewriteOptions::kMemcachedTimeoutUs[] = "MemcachedTimeoutUs";
const char RewriteOptions::kProxySuffix[] = "ProxySuffix";
const char RewriteOptions::kRateLimitBackgroundFetches[] =
    "RateLimitBackgroundFetches";
const char RewriteOptions::kRemoteConfigurationUrl[] = "RemoteConfigurationUrl";
const char RewriteOptions::kRemoteConfigurationTimeoutMs[] =
    "RemoteConfigurationTimeoutMs";
const char RewriteOptions::kRequestOptionOverride[] = "RequestOptionOverride";
const char RewriteOptions::kServeWebpToAnyAgent[] =
    "ServeRewrittenWebpUrlsToAnyAgent";
const char RewriteOptions::kServeAvifToAnyAgent[] =
    "ServeRewrittenAvifUrlsToAnyAgent";
const char RewriteOptions::kSlurpDirectory[] = "SlurpDirectory";
const char RewriteOptions::kSlurpFlushLimit[] = "SlurpFlushLimit";
const char RewriteOptions::kSlurpReadOnly[] = "SlurpReadOnly";
const char RewriteOptions::kSslCertDirectory[] = "SslCertDirectory";
const char RewriteOptions::kSslCertFile[] = "SslCertFile";
const char RewriteOptions::kStatisticsEnabled[] = "Statistics";
const char RewriteOptions::kStatisticsLoggingChartsCSS[] =
    "StatisticsLoggingChartsCSS";
const char RewriteOptions::kStatisticsLoggingChartsJS[] =
    "StatisticsLoggingChartsJS";
const char RewriteOptions::kStatisticsLoggingEnabled[] = "StatisticsLogging";
const char RewriteOptions::kStatisticsLoggingIntervalMs[] =
    "StatisticsLoggingIntervalMs";
const char RewriteOptions::kStatisticsLoggingMaxFileSizeKb[] =
    "StatisticsLoggingMaxFileSizeKb";
const char RewriteOptions::kTestProxy[] = "TestProxy";
const char RewriteOptions::kTestProxySlurp[] = "TestProxySlurp";
const char RewriteOptions::kUrlSigningKey[] = "UrlSigningKey";
const char RewriteOptions::kUseAnalyticsJs[] = "UseAnalyticsJs";
const char RewriteOptions::kUseSharedMemLocking[] = "SharedMemoryLocks";
const char RewriteOptions::kNullOption[] = "";

// RewriteFilter prefixes
const char RewriteOptions::kCacheExtenderId[] = "ce";
const char RewriteOptions::kCssCombinerId[] = "cc";
const char RewriteOptions::kCssFilterId[] = "cf";
const char RewriteOptions::kCssImportFlattenerId[] = "if";
const char RewriteOptions::kCssInlineId[] = "ci";
const char RewriteOptions::kGoogleFontCssInlineId[] = "gf";
const char RewriteOptions::kImageCombineId[] = "is";
const char RewriteOptions::kImageCompressionId[] = "ic";
const char RewriteOptions::kInPlaceRewriteId[] = "aj";  // Comes from ajax.
const char RewriteOptions::kJavascriptCombinerId[] = "jc";
const char RewriteOptions::kJavascriptMinId[] = "jm";
const char RewriteOptions::kJavascriptMinSourceMapId[] = "sm";
const char RewriteOptions::kJavascriptInlineId[] = "ji";
const char RewriteOptions::kLocalStorageCacheId[] = "ls";
const char RewriteOptions::kPrioritizeCriticalCssId[] = "pr";

// TODO(jmarantz): consider merging this threshold with the image-inlining
// threshold, which is currently defaulting at 2000, so we have a single
// byte-count threshold, above which inlined resources get outlined, and
// below which outlined resources get inlined.
//
// TODO(jmarantz): user-agent-specific selection of inline threshold so that
// mobile phones are more prone to inlining.
//
// Further notes; jmaessen says:
//
// I suspect we do not want these bounds to match, and inlining for
// images is a bit more complicated because base64 encoding inflates
// the byte count of data: urls.  This is a non-issue for other
// resources (there may be some weirdness with iframes I haven't
// thought about...).
//
// jmarantz says:
//
// One thing we could do, if we believe they should be conceptually
// merged, is in image_rewrite_filter you could apply the
// base64-bloat-factor before comparing against the threshold.  Then
// we could use one number if we like that idea.
//
// jmaessen: For the moment, there's a separate threshold for image inline.
const int64 RewriteOptions::kDefaultCssInlineMaxBytes = 2048;
const int64 RewriteOptions::kDefaultCssFlattenMaxBytes = 1024000;
const int64 RewriteOptions::kDefaultCssImageInlineMaxBytes = 0;
const int64 RewriteOptions::kDefaultCssOutlineMinBytes = 3000;
// Parsing a stylesheet costs many times its size in memory, so the CSS
// rewriter leaves larger ones alone.
const int64 RewriteOptions::kDefaultCssParseMaxBytes = 2 << 20;
// Font Service CSS runs ~6-15K for one or two families and up to ~40K for
// heavy multi-subset embeds; 48K admits real responses with headroom.
const int64 RewriteOptions::kDefaultGoogleFontCssInlineMaxBytes =
    static_cast<const int64>(48 * 1024);
const int64 RewriteOptions::kDefaultImageInlineMaxBytes = 3072;
const int64 RewriteOptions::kDefaultDocumentImageInlineMaxBytes = 4 << 20;
const int64 RewriteOptions::kDefaultDebugOutputMaxBytes = 1 << 20;
const int64 RewriteOptions::kDefaultJsInlineMaxBytes = 2048;
const int64 RewriteOptions::kDefaultJsOutlineMinBytes = 3000;
const int64 RewriteOptions::kDefaultProgressiveJpegMinBytes = 10240;

const int64 RewriteOptions::kDefaultMaxHtmlCacheTimeMs = 0;
const int64 RewriteOptions::kDefaultMaxHtmlParseBytes = -1;
const int64 RewriteOptions::kDefaultMinResourceCacheTimeToRewriteMs = 0;

const int64 RewriteOptions::kDefaultFlushBufferLimitBytes =
    static_cast<const int64>(100 * 1024);
const int64 RewriteOptions::kDefaultIdleFlushTimeMs = 10;
const int64 RewriteOptions::kDefaultImplicitCacheTtlMs = 5 * Timer::kMinuteMs;
const int64 RewriteOptions::kDefaultLoadFromFileCacheTtlMs =
    5 * Timer::kMinuteMs;
const int64 RewriteOptions::kDefaultMetadataInputErrorsCacheTtlMs =
    5 * Timer::kMinuteMs;

const int64 RewriteOptions::kDefaultPrioritizeVisibleContentCacheTimeMs =
    30 * Timer::kMinuteMs;  // 30 mins.

// Limit on concurrent ongoing image rewrites.
// TODO(jmaessen): Determine a sane default for this value.
const int RewriteOptions::kDefaultImageMaxRewritesAtOnce = 8;

// IE limits URL size overall to about 2k characters.  See
// http://support.microsoft.com/kb/208427/EN-US
const int RewriteOptions::kDefaultMaxUrlSize = 2083;

// Quality that needs to be used while recompressing any image type.
// If set to -1, we use source image quality parameters, and is lossless.
const int64 RewriteOptions::kDefaultImageRecompressQuality = 85;

// Jpeg quality that needs to be used while recompressing. If set to -1, we
// use the value of image_recompress_quality.
const int64 RewriteOptions::kDefaultImageJpegRecompressQuality = -1;
const int64 RewriteOptions::kDefaultImageJpegRecompressQualityForSmallScreens =
    70;
// TODO(huibao): Determine proper value for kDefaultImageJpegQualityForSaveData.
const int64 RewriteOptions::kDefaultImageJpegQualityForSaveData = 50;

// Number of scans to output for jpeg images when using progressive mode. If set
// to -1, we retain all scans of a progressive jpeg.
const int64 RewriteOptions::kDefaultImageJpegNumProgressiveScans = -1;

// Percentage savings in order to retain rewritten images; these default
// to 100% so that we always attempt to resize downsized images, and
// unconditionally retain images if they save any bytes at all.
const int RewriteOptions::kDefaultImageLimitOptimizedPercent = 100;
const int RewriteOptions::kDefaultImageLimitResizeAreaPercent = 100;
// Resized images keep the displayed size. 200 keeps up to twice that, for
// high-density screens, at about double the image bytes for 1x visitors.
const int RewriteOptions::kDefaultImageResizeTargetDensityPercent = 100;

// Percentage limit on image wxh reduction for the rendered dimensions to be
// stored in the property cache. This is kept at default 95 after
// some experiments."
const int RewriteOptions::kDefaultImageLimitRenderedAreaPercent = 95;

// Sets limit for image optimization to 32MB.
const int64 RewriteOptions::kDefaultImageResolutionLimitBytes =
    static_cast<const int64>(32 * 1024 * 1024);

// WebP quality that needs to be used while recompressing. If set to -1, we
// use source image quality parameters.
const int64 RewriteOptions::kDefaultImageWebpRecompressQuality = 80;
const int64 RewriteOptions::kDefaultImageWebpRecompressQualityForSmallScreens =
    70;
const int64 RewriteOptions::kDefaultImageWebpAnimatedRecompressQuality = 70;
const int64 RewriteOptions::kDefaultImageWebpQualityForSaveData = 50;

// Timeout, in ms, for all WebP conversion attempts for each source
// image. If negative, does not time out. Positive by default, as for AVIF
// below.
const int64 RewriteOptions::kDefaultImageWebpTimeoutMs = 5000;
// Animations with more frames than this are served unconverted. 0 or a
// negative value disables the cap.
const int64 RewriteOptions::kDefaultImageMaxAnimatedFrames = 200;

// The PNG lossy fallback is off (0) by default. When enabled, the lossy WebP
// trial runs for a lossless WebP of at least 250000 bytes per megapixel
// (2 bits per pixel).
const int64 RewriteOptions::kDefaultPngLossyFallbackMaxSizePercent = 0;
const int64 RewriteOptions::kDefaultPngLossyFallbackMinBytesPerMegapixel =
    250000;

// AVIF quality defaults. -1 falls back to
// ImageRecompressionQuality, mirroring the WebP defaults; the encode-side
// default (~50-60 from the Stream 0 spike) is applied in image.cc when the
// resolved quality is left at the codec default.
const int64 RewriteOptions::kDefaultImageAvifRecompressQuality = 60;
const int64 RewriteOptions::kDefaultImageAvifRecompressQualityForSmallScreens =
    50;
const int64 RewriteOptions::kDefaultImageAvifAnimatedRecompressQuality = 50;
const int64 RewriteOptions::kDefaultImageAvifQualityForSaveData = 45;
// AV1 still-image encode is materially slower than WebP; a positive default
// timeout keeps a slow encode from pinning a worker (the progress hook aborts
// at frame boundaries). Tunable via AvifTimeoutMs.
const int64 RewriteOptions::kDefaultImageAvifTimeoutMs = 5000;

const int64 RewriteOptions::kDefaultMaxCacheableResponseContentLength =
    16777216;  // 16 MB in bytes

// See http://github.com/apache/incubator-pagespeed-mod/issues/9.  By
// default, Apache evidently limits each URL path segment (between /)
// to about 256 characters.  This is not a fundamental URL limitation
// but is Apache specific.  Ben Noordhuis has provided a workaround
// of hooking map_to_storage to skip the directory-mapping phase in
// Apache.  See http://github.com/apache/incubator-pagespeed-mod/issues/176
const int RewriteOptions::kDefaultMaxUrlSegmentSize = 1024;

// Expiration limit for cookies that set PageSpeed options: 10 minutes.
const int64 RewriteOptions::kDefaultOptionCookiesDurationMs =
    static_cast<const int64>(10 * 60 * 1000);

#ifdef NDEBUG
const int RewriteOptions::kDefaultRewriteDeadlineMs = 10;
#else
const int RewriteOptions::kDefaultRewriteDeadlineMs = 20;
#endif
[[maybe_unused]] const int kValgrindWaitForRewriteMs = 1000;
const int RewriteOptions::kDefaultPropertyCacheHttpStatusStabilityThreshold = 5;
// The one place that says how long a fetch waits when the rewrite deadline is
// negative. See RewriteContext::NegativeDeadlineFetchWaitMs().
const int RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs = 1000;

const int RewriteOptions::kDefaultMaxRewriteInfoLogSize = 150;

const char RewriteOptions::kDefaultBeaconUrl[] = "/mod_pagespeed_beacon";

const int RewriteOptions::kDefaultMaxInlinedPreviewImagesIndex = -1;
const int64 RewriteOptions::kDefaultMinImageSizeLowResolutionBytes =
    static_cast<const int64>(3 * 1024);
const int64 RewriteOptions::kDefaultMaxImageSizeLowResolutionBytes =
    static_cast<const int64>(1 * 1024 * 1024);  // 1 MB.

const int64 RewriteOptions::kDefaultMaxCombinedCssBytes = -1;  // No size limit
// Setting the limit on combined js resource to -1 will bypass the size check.
const int64 RewriteOptions::kDefaultMaxCombinedJsBytes =
    static_cast<const int64>(90 * 1024);
const int64 RewriteOptions::kDefaultExperimentCookieDurationMs = Timer::kWeekMs;
const int64 RewriteOptions::kDefaultFinderPropertiesCacheExpirationTimeMs =
    2 * Timer::kHourMs;
const int64 RewriteOptions::kDefaultFinderPropertiesCacheRefreshTimeMs =
    (3 * Timer::kHourMs) / 2;
const int64 RewriteOptions::kDefaultMetadataCacheStalenessThresholdMs = 0;
const char RewriteOptions::kDefaultDownstreamCachePurgeMethod[] = "PURGE";
const int64
    RewriteOptions::kDefaultDownstreamCacheRewrittenPercentageThreshold = 95;
const int RewriteOptions::kDefaultExperimentTrafficPercent = 50;
const int RewriteOptions::kDefaultExperimentSlot = 1;

// An empty default key indicates that the blocking rewrite feature is disabled.
const char RewriteOptions::kDefaultBlockingRewriteKey[] = "";

const char RewriteOptions::kRejectedRequestUrlKeyName[] = "RejectedUrl";

// Allow all the declared shards.
const int RewriteOptions::kDefaultDomainShardCount = 0;

// By default, rebeacon every 5 seconds in high frequency mode. This will be
// multiplied by kLowFreqBeaconMult in critical_finder_support_util.h to
// determine the low frequency rebeacon time.
const int RewriteOptions::kDefaultBeaconReinstrumentTimeSec = 5;

// By default, all images are inline-previewed irrespective of size.
const int64 RewriteOptions::kDefaultMaxLowResImageSizeBytes = -1;

// By default, all images are inline-previewed, as long as the low-res size is
// lesser than the full-res size.
const int RewriteOptions::kDefaultMaxLowResToFullResImageSizePercentage = 100;

const double RewriteOptions::kDefaultResponsiveImageDensities[] = {1.5, 2.0,
                                                                   3.0};

const RewriteOptions::FilterEnumToIdAndNameEntry*
    RewriteOptions::filter_id_to_enum_array_[RewriteOptions::kEndOfFilters];

RewriteOptions::PropertyNameMap* RewriteOptions::option_name_to_property_map_ =
    nullptr;

const RewriteOptions::PropertyBase**
    RewriteOptions::option_id_to_property_array_ = nullptr;

RewriteOptions::Properties* RewriteOptions::properties_ = nullptr;
RewriteOptions::Properties* RewriteOptions::all_properties_ = nullptr;
RewriteOptions::Properties* RewriteOptions::deprecated_properties_ = nullptr;

namespace {

// When you change this, remember to update the documentation:
//    doc/en/speed/pagespeed/module/config_filters.html
// The documentation there includes the filter groups
// "rewrite_images", "extend_cache", and "rewrite_javascript", which
// expand to multiple filters, all of which need to be listed here.
// config_filters.html both includes lists of filters in each group
// and, redundantly, a table of all filters with one-liner
// documentation and which groups they are in.
const RewriteOptions::Filter kCoreFilterSet[] = {
    RewriteOptions::kAddHead,
    RewriteOptions::kCombineCss,
    RewriteOptions::kCombineJavascript,
    RewriteOptions::kConvertGifToPng,           // rewrite_images
    RewriteOptions::kConvertJpegToProgressive,  // rewrite_images
    RewriteOptions::kConvertJpegToWebp,         // rewrite_images
    RewriteOptions::kConvertMetaTags,
    RewriteOptions::kConvertPngToJpeg,       // rewrite_images
    RewriteOptions::kConvertToWebpLossless,  // rewrite_images
    RewriteOptions::kExtendCacheCss,         // extend_cache
    RewriteOptions::kExtendCacheImages,      // extend_cache
    RewriteOptions::kExtendCacheScripts,     // extend_cache
    RewriteOptions::kFallbackRewriteCssUrls,
    RewriteOptions::kFlattenCssImports,
    RewriteOptions::kInlineCss,
    RewriteOptions::kInlineImages,  // rewrite_images
    RewriteOptions::kInlineImportToLink,
    RewriteOptions::kInlineJavascript,
    RewriteOptions::kJpegSubsampling,  // rewrite_images
    RewriteOptions::kRecompressJpeg,   // rewrite_images
    RewriteOptions::kRecompressPng,    // rewrite_images
    RewriteOptions::kRecompressWebp,   // rewrite_images
    RewriteOptions::kResizeImages,     // rewrite_images
    RewriteOptions::kRewriteCss,
    RewriteOptions::kRewriteJavascriptExternal,  // rewrite_javascript
    RewriteOptions::kRewriteJavascriptInline,    // rewrite_javascript
    RewriteOptions::kRewriteStyleAttributesWithUrl,
    RewriteOptions::kStripImageColorProfile,  // rewrite_images
    RewriteOptions::kStripImageMetaData,      // rewrite_images
};

// The bandwidth-reduction filters exclude any filter that may modify
// URLs (combine, cache-extend, inline, outline).  Note also that turning
// on this level enables "preserve" mode which has the effect of
// making combine_css et al turn itself off.
//
// When you change this, remember to update the documentation:
//    doc/en/speed/pagespeed/module/config_filters.html
// The documentation there includes the filter groups "rewrite_images" and
// "extend_cache" which expand to multiple filters, all of which need to be
// listed here.  config_filters.html both includes lists of filters in each
// group and, redundantly, a table of all filters with one-liner documentation
// and  which groups they are in.
const RewriteOptions::Filter kOptimizeForBandwidthFilterSet[] = {
    RewriteOptions::kConvertGifToPng,           // rewrite_images
    RewriteOptions::kConvertJpegToProgressive,  // rewrite_images
    RewriteOptions::kConvertJpegToWebp,         // rewrite_images
    RewriteOptions::kConvertPngToJpeg,          // rewrite_images
    // kInPlaceOptimizeForBrowser is retired: in-place optimization is
    // request-independent, so the filter has no consumers.  The name is still
    // accepted (with a warning) for config compatibility.
    RewriteOptions::kJpegSubsampling,  // rewrite_images
    RewriteOptions::kRecompressJpeg,   // rewrite_images
    RewriteOptions::kRecompressPng,    // rewrite_images
    RewriteOptions::kRecompressWebp,   // rewrite_images
    RewriteOptions::kRewriteCss,
    RewriteOptions::kRewriteJavascriptExternal,  // rewrite_javascript
    RewriteOptions::kRewriteJavascriptInline,    // rewrite_javascript
    RewriteOptions::kStripImageColorProfile,     // rewrite_images
    RewriteOptions::kStripImageMetaData,         // rewrite_images
};

// Note: all Core filters are Test filters as well.  For maintainability,
// this is managed in the c++ switch statement.
const RewriteOptions::Filter kTestFilterSet[] = {
    RewriteOptions::kConvertJpegToWebp,
    RewriteOptions::kDebug,
    RewriteOptions::kDeferJavascript,
    RewriteOptions::kDelayImages,  // AKA inline_preview_images
    RewriteOptions::kIncludeJsSourceMaps,
    RewriteOptions::kInsertAmpLink,
    RewriteOptions::kInsertGA,
    RewriteOptions::kInsertImageDimensions,
    RewriteOptions::kLazyloadImages,
    RewriteOptions::kLeftTrimUrls,
    RewriteOptions::kPrioritizeCriticalCss,
    RewriteOptions::kResizeToRenderedImageDimensions,
    RewriteOptions::kResponsiveImages,
    RewriteOptions::kRewriteDomains,
    RewriteOptions::kSpriteImages,
};

// Note: These filters should not be included even if the level is "All".
const RewriteOptions::Filter kDangerousFilterSet[] = {
    RewriteOptions::kCachePartialHtmlDeprecated,
    RewriteOptions::kCanonicalizeJavascriptLibraries,
    RewriteOptions::kComputeVisibleTextDeprecated,
    RewriteOptions::kDeferIframeDeprecated,
    RewriteOptions::kDeterministicJs,  // used for measurement
    RewriteOptions::kDisableJavascript,
    RewriteOptions::kDivStructureDeprecated,
    RewriteOptions::kExperimentCollectMobImageInfo,
    RewriteOptions::kExplicitCloseTagsDeprecated,
    RewriteOptions::kFixReflows,
    RewriteOptions::kFlushSubresourcesDeprecated,
    RewriteOptions::kLocalStorageCache,
    RewriteOptions::kMakeGoogleAnalyticsAsyncDeprecated,
    RewriteOptions::kMobilize,
    RewriteOptions::kMobilizePrecomputeDeprecated,
    // Applies an operator-written rule pack; only ever on by name.
    RewriteOptions::kRulePacks,
    RewriteOptions::kSplitHtmlDeprecated,
    RewriteOptions::kSplitHtmlHelperDeprecated,
    RewriteOptions::kStripScripts,
};

// List of filters whose correct behavior requires script execution.
// NOTE: Modify the
// SupportNoscriptFilter::IsAnyFilterRequiringScriptExecutionEnabled() method
// if you update this list.
const RewriteOptions::Filter kRequiresScriptExecutionFilterSet[] = {
    RewriteOptions::kDedupInlinedImages, RewriteOptions::kDeferJavascript,
    RewriteOptions::kDelayImages,        RewriteOptions::kLazyloadImages,
    RewriteOptions::kLocalStorageCache,  RewriteOptions::kMobilize,
    // We do not include kPrioritizeVisibleContent since we do not want to
    // attach SupportNoscriptFilter in the case of blink pcache miss
    // pass-through, since this response will not have any custom script
    // inserted. Do the various critical css filters belong here?  Arguably not,
    // since even if we transform a page based on beacon results we'll enclose
    // the necessary in a noscript block and the page will still load / function
    // normally.
};

// List of filters that require a 'head' element to exist.
const RewriteOptions::Filter kAddHeadFilters[] = {
    RewriteOptions::kAddBaseTag,
    RewriteOptions::kAddHead,
    RewriteOptions::kAddInstrumentation,
    RewriteOptions::kCombineHeads,
    RewriteOptions::kDeterministicJs,
    RewriteOptions::kHandleNoscriptRedirect,
    RewriteOptions::kMoveCssAboveScripts,
    RewriteOptions::kMoveCssToHead,
};

// List of filters which are essential for mobilizing webpages, i.e., for
// making webpages designed for desktop computers look good on mobile devices.
//
// TODO(huibao): Once rewrite levels can be combined, move kRewriteCss and
// kRewriteDomains (and kDomainRewriteHyperlinks Option) into a proxy mode.
const RewriteOptions::Filter kMobilizeFilterSet[] = {
    // Turn on rewrite_css in order to rewrite hyper-links in CSS.
    RewriteOptions::kRewriteCss,
    RewriteOptions::kRewriteDomains,
};

// Array of mappings from Filter enum to corresponding filter id and name,
// used to map an enum value to id/name, and also used to initialize the
// reverse map from id to enum. Although the filter_enum field is not strictly
// necessary (because it equals the entry's index in the array), it is here so
// we can check during initialization that the array has been set up correctly.
//
// MUST be updated whenever a new Filter value is added and the new entry
// MUST be inserted in Filter enum order.
const RewriteOptions::FilterEnumToIdAndNameEntry
    kFilterVectorStaticInitializer[] = {
        {RewriteOptions::kAddBaseTag, "ab", "Add Base Tag"},
        {RewriteOptions::kAddHead, "ah", "Add Head"},
        {RewriteOptions::kAddIds, "ad", "Add Ids"},
        {RewriteOptions::kAddInstrumentation, "ai", "Add Instrumentation"},
        {RewriteOptions::kComputeStatistics, "ca", "Compute HTML statistics"},
        {RewriteOptions::kCachePartialHtmlDeprecated, "ct", "Deprecated."},
        {RewriteOptions::kCanonicalizeJavascriptLibraries, "ij",
         "Canonicalize Javascript library URLs"},
        {RewriteOptions::kCollapseWhitespace, "cw", "Collapse Whitespace"},
        {RewriteOptions::kCombineCss, RewriteOptions::kCssCombinerId,
         "Combine Css"},
        {RewriteOptions::kCombineHeads, "ch", "Combine Heads"},
        {RewriteOptions::kCombineJavascript,
         RewriteOptions::kJavascriptCombinerId, "Combine Javascript"},
        {RewriteOptions::kComputeCriticalCss, "bc",
         "Background Compute Critical css"},
        {RewriteOptions::kComputeVisibleTextDeprecated, "bp", "Deprecated."},
        {RewriteOptions::kConvertGifToPng, "gp", "Convert Gif to Png"},
        {RewriteOptions::kConvertJpegToProgressive, "jp",
         "Convert Jpeg to Progressive"},
        {RewriteOptions::kConvertJpegToWebp, "jw", "Convert Jpeg To Webp"},
        {RewriteOptions::kConvertMetaTags, "mc", "Convert Meta Tags"},
        {RewriteOptions::kConvertPngToJpeg, "pj", "Convert Png to Jpeg"},
        {RewriteOptions::kConvertToWebpAnimated, "wa",
         "Convert animated images to WebP"},
        {RewriteOptions::kConvertToWebpLossless, "ws",
         "When converting images to WebP, prefer lossless conversions"},
        {RewriteOptions::kConvertJpegToAvif, "ja", "Convert Jpeg To Avif"},
        {RewriteOptions::kConvertToAvifLossless, "al",
         "When converting images to Avif, prefer lossless conversions"},
        {RewriteOptions::kConvertToAvifAnimated, "am",
         "Convert animated images to Avif"},
        {RewriteOptions::kDebug, "db", "Debug"},
        {RewriteOptions::kDecodeRewrittenUrls, "du", "Decode Rewritten URLs"},
        {RewriteOptions::kDedupInlinedImages, "dd", "Dedup Inlined Images"},
        {RewriteOptions::kDeferIframeDeprecated, "df", "Deprecated."},
        {RewriteOptions::kDeferJavascript, "dj", "Defer Javascript"},
        {RewriteOptions::kDelayImages, "di", "Delay Images"},
        {RewriteOptions::kDeterministicJs, "mj", "Deterministic Js"},
        {RewriteOptions::kDisableJavascript, "jd",
         "Disables scripts by placing them inside noscript tags"},
        {RewriteOptions::kDivStructureDeprecated, "ds", "Deprecated."},
        {RewriteOptions::kElideAttributes, "ea", "Elide Attributes"},
        {RewriteOptions::kExperimentCollectMobImageInfo, "xi",
         "Experiment: collect image info to help mobilization"},
        {RewriteOptions::kExperimentHttp2, "x2",
         "Experiment: http2-specific features in development"},
        {RewriteOptions::kExplicitCloseTagsDeprecated, "xc", "Deprecated."},
        {RewriteOptions::kExtendCacheCss, "ec", "Cache Extend Css"},
        {RewriteOptions::kExtendCacheImages, "ei", "Cache Extend Images"},
        {RewriteOptions::kExtendCachePdfs, "ep", "Cache Extend PDFs"},
        {RewriteOptions::kExtendCacheScripts, "es", "Cache Extend Scripts"},
        {RewriteOptions::kFallbackRewriteCssUrls, "fc",
         "Fallback Rewrite Css "},
        {RewriteOptions::kFixReflows, "fr", "Fix Reflows"},
        {RewriteOptions::kFlattenCssImports,
         RewriteOptions::kCssImportFlattenerId, "Flatten CSS Imports"},
        {RewriteOptions::kFlushSubresourcesDeprecated, "fs", "Deprecated."},
        {RewriteOptions::kHandleNoscriptRedirect, "hn",
         "Handles Noscript Redirects"},
        {RewriteOptions::kHintPreloadSubresources, "hpsr",
         "Hint Preload of Subresources"},
        {RewriteOptions::kHtmlWriterFilter, "hw", "Flushes html"},
        {RewriteOptions::kIncludeJsSourceMaps,
         RewriteOptions::kJavascriptMinSourceMapId, "Include JS Source Maps"},
        {RewriteOptions::kInlineCss, RewriteOptions::kCssInlineId,
         "Inline Css"},
        {RewriteOptions::kInlineGoogleFontCss,
         RewriteOptions::kGoogleFontCssInlineId, "Inline Google Font CSS"},
        {RewriteOptions::kInlineImages, "ii", "Inline Images"},
        {RewriteOptions::kInlineImportToLink, "il", "Inline @import to Link"},
        {RewriteOptions::kInlineJavascript, RewriteOptions::kJavascriptInlineId,
         "Inline Javascript"},
        {RewriteOptions::kInPlaceOptimizeForBrowser, "io",
         "In-place optimize for browser"},
        {RewriteOptions::kInsertAmpLink, "ial", "Insert AMP link"},
        {RewriteOptions::kInsertDnsPrefetch, "idp", "Insert DNS Prefetch"},
        {RewriteOptions::kInsertGA, "ig", "Insert Google Analytics"},
        {RewriteOptions::kInsertImageDimensions, "id",
         "Insert Image Dimensions"},
        {RewriteOptions::kInsertSpeculationRules, "isr",
         "Insert Speculation Rules"},
        {RewriteOptions::kJpegSubsampling, "js", "Jpeg Subsampling"},
        {RewriteOptions::kLazyloadImages, "ll", "Lazyload Images"},
        {RewriteOptions::kLeftTrimUrls, "tu", "Left Trim Urls"},
        {RewriteOptions::kLocalStorageCache,
         RewriteOptions::kLocalStorageCacheId, "Local Storage Cache"},
        {RewriteOptions::kMakeGoogleAnalyticsAsyncDeprecated, "ga",
         "Deprecated."},
        {RewriteOptions::kMakeShowAdsAsync, "gaa",
         "Convert showads.js use to async adsbygoogle.js"},
        {RewriteOptions::kMobilize, "mob", "Mobilize Webpage"},
        {RewriteOptions::kMobilizePrecomputeDeprecated, "mob_precompute",
         "Deprecated."},
        {RewriteOptions::kMoveCssAboveScripts, "cj", "Move Css Above Scripts"},
        {RewriteOptions::kMoveCssToHead, "cm", "Move Css To Head"},
        {RewriteOptions::kOutlineCss, "co", "Outline Css"},
        {RewriteOptions::kOutlineJavascript, "jo", "Outline Javascript"},
        {RewriteOptions::kPedantic, "pc", "Add pedantic types"},
        {RewriteOptions::kPrioritizeCriticalCss,
         RewriteOptions::kPrioritizeCriticalCssId, "Prioritize Critical Css"},
        {RewriteOptions::kPrioritizeCriticalImages, "pci",
         "Prioritize Critical Images"},
        {RewriteOptions::kRecompressJpeg, "rj", "Recompress Jpeg"},
        {RewriteOptions::kRecompressPng, "rp", "Recompress Png"},
        {RewriteOptions::kRecompressWebp, "rw", "Recompress Webp"},
        {RewriteOptions::kRecompressAvif, "ra", "Recompress Avif"},
        {RewriteOptions::kRemoveComments, "rc", "Remove Comments"},
        {RewriteOptions::kRemoveQuotes, "rq", "Remove Quotes"},
        {RewriteOptions::kResizeImages, "ri", "Resize Images"},
        {RewriteOptions::kResizeMobileImages, "rm", "Resize Mobile Images"},
        {RewriteOptions::kResizeToRenderedImageDimensions, "ir",
         "Resize to Rendered Image Dimensions"},
        {RewriteOptions::kResponsiveImages, "rx", "Responsive Images"},
        {RewriteOptions::kResponsiveImagesZoom, "rz", "Responsive Images Zoom"},
        {RewriteOptions::kRewriteCss, RewriteOptions::kCssFilterId,
         "Rewrite Css"},
        {RewriteOptions::kRewriteDomains, "rd", "Rewrite Domains"},
        {RewriteOptions::kRewriteJavascriptExternal,
         RewriteOptions::kJavascriptMinId, "Rewrite External Javascript"},
        {RewriteOptions::kRewriteJavascriptInline, "jj",
         "Rewrite Inline Javascript"},
        {RewriteOptions::kRewriteStyleAttributes, "cs",
         "Rewrite Style Attributes"},
        {RewriteOptions::kRewriteStyleAttributesWithUrl, "cu",
         "Rewrite Style Attributes With Url"},
        {RewriteOptions::kRulePacks, "rpk", "Rule Packs"},
        {RewriteOptions::kSplitHtmlDeprecated, "sh", "Deprecated."},
        {RewriteOptions::kSplitHtmlHelperDeprecated, "se", "Deprecated."},
        {RewriteOptions::kSpriteImages, RewriteOptions::kImageCombineId,
         "Sprite Images"},
        {RewriteOptions::kStripImageColorProfile, "cp",
         "Strip Image Color Profiles"},
        {RewriteOptions::kStripImageMetaData, "md", "Strip Image Meta Data"},
        {RewriteOptions::kStripScripts, "ss", "Strip Scripts"},
};

const RewriteOptions::Filter kImagePreserveUrlDisabledFilters[] = {
    // TODO(jkarlin): Remove kResizeImages from the forbid list and allow image
    // squashing prefetching in HTML path (but don't allow resizing based on
    // HTML attributes).
    RewriteOptions::kDelayImages,
    RewriteOptions::kExtendCacheImages,
    RewriteOptions::kInlineImages,
    RewriteOptions::kLazyloadImages,
    RewriteOptions::kResizeImages,
    RewriteOptions::kResizeToRenderedImageDimensions,
    RewriteOptions::kResponsiveImages,
    RewriteOptions::kSpriteImages};

const RewriteOptions::Filter kJsPreserveUrlDisabledFilters[] = {
    RewriteOptions::kCanonicalizeJavascriptLibraries,
    RewriteOptions::kCombineJavascript,
    RewriteOptions::kDeferJavascript,
    RewriteOptions::kExtendCacheScripts,
    RewriteOptions::kInlineJavascript,
    RewriteOptions::kOutlineJavascript};

const RewriteOptions::Filter kCssPreserveUrlDisabledFilters[] = {
    RewriteOptions::kCombineCss,         RewriteOptions::kExtendCacheCss,
    RewriteOptions::kInlineCss,          RewriteOptions::kInlineGoogleFontCss,
    RewriteOptions::kInlineImportToLink, RewriteOptions::kLeftTrimUrls,
    RewriteOptions::kOutlineCss};

#ifndef NDEBUG
void CheckFilterSetOrdering(const RewriteOptions::Filter* filters, int num) {
  for (int i = 1; i < num; ++i) {
    DCHECK_GT(filters[i], filters[i - 1]);
  }
}
#endif

// Table of properties for each filter to make it faster to check whether the
// a filter is a member of a rewrite level or needs to be disabled when a
// configuration is set to preserve resource URLs.  The table is initialized
// once in RewriteOptions::Initialize.
struct FilterProperties {
  uint8 level_core : 1;
  uint8 level_optimize_for_bandwidth : 1;
  uint8 level_mobilize : 1;
  uint8 level_test : 1;
  uint8 level_dangerous : 1;
  uint8 preserve_image_urls : 1;
  uint8 preserve_js_urls : 1;
  uint8 preserve_css_urls : 1;
};
FilterProperties filter_properties[RewriteOptions::kEndOfFilters];

bool IsInSet(const RewriteOptions::Filter* filters, int num,
             RewriteOptions::Filter filter) {
  const RewriteOptions::Filter* end = filters + num;
  return std::binary_search(filters, end, filter);
}

// Strips the "ets=" query param (if present) from the end of url and strips all
// query params from url and assigns to url_no_query_param.
void StripBeaconUrlQueryParam(GoogleString* url,
                              GoogleString* url_no_query_param) {
  if (StringPiece(*url).ends_with("ets=")) {
    // Strip "ets=", and also the ? or & separator in front of it, but only if
    // that separator is actually present -- otherwise strip just "ets=".
    size_t ets_pos = url->size() - STATIC_STRLEN("ets=");
    if (ets_pos > 0 &&
        ((*url)[ets_pos - 1] == '?' || (*url)[ets_pos - 1] == '&')) {
      url->resize(ets_pos - 1);
    } else {
      url->resize(ets_pos);
    }
  }

  StringPieceVector url_split;
  SplitStringUsingSubstr(*url, "?", &url_split);
  url_split[0].CopyToString(url_no_query_param);
}

// Maps the deprecated options to the new names.
struct RenamedOptionMap {
  static bool LessThan(const RenamedOptionMap& option_map, StringPiece arg) {
    return StringCaseCompare(option_map.deprecated_option_name, arg) < 0;
  }

  const char* deprecated_option_name;
  const char* new_option_name;
};

const RenamedOptionMap kRenamedOptionNameData[] = {
    {"ImageWebpRecompressionQuality", "WebpRecompressionQuality"},
    {"ImageWebpRecompressionQualityForSmallScreens",
     "WebpRecompressionQualityForSmallScreens"}};

// Will be initialized to a sorted list of headers not allowed in
// AddResourceHeader.
const StringPieceVector* fixed_resource_headers = nullptr;
bool http_header_separators[256] = {false};

}  // namespace

const char* RewriteOptions::FilterName(Filter filter) {
  int i = static_cast<int>(filter);
  int n = std::size(kFilterVectorStaticInitializer);
  if (i >= 0 && i < n) {
    return kFilterVectorStaticInitializer[i].filter_name;
  }
  LOG(DFATAL) << "Unknown filter: " << filter;
  return "Unknown Filter";
}

const char* RewriteOptions::FilterId(Filter filter) {
  int i = static_cast<int>(filter);
  int n = std::size(kFilterVectorStaticInitializer);
  if (i >= 0 && i < n) {
    return kFilterVectorStaticInitializer[i].filter_id;
  }
  LOG(DFATAL) << "Unknown filter code: " << filter;
  return "UF";
}

int RewriteOptions::NumFilterIds() {
  return std::size(kFilterVectorStaticInitializer);
}

bool RewriteOptions::ParseRewriteLevel(const StringPiece& in,
                                       RewriteLevel* out) {
  bool ret = false;
  if (!in.empty()) {
    if (StringCaseEqual(in, "CoreFilters")) {
      *out = kCoreFilters;
      ret = true;
    } else if (StringCaseEqual(in, "PassThrough")) {
      *out = kPassThrough;
      ret = true;
    } else if (StringCaseEqual(in, "OptimizeForBandwidth")) {
      *out = kOptimizeForBandwidth;
      ret = true;
    } else if (StringCaseEqual(in, "MobilizeFilters")) {
      *out = kMobilizeFilters;
      ret = true;
    } else if (StringCaseEqual(in, "TestingCoreFilters")) {
      *out = kTestingCoreFilters;
      ret = true;
    } else if (StringCaseEqual(in, "AllFilters")) {
      *out = kAllFilters;
      ret = true;
    }
  }
  return ret;
}

bool RewriteOptions::ParseInlineUnauthorizedResourceType(
    const StringPiece& in, ResourceCategorySet* out) {
  // Examples:
  // InlineResourcesWithoutExplicitAuthorization Script,Stylesheet
  // InlineResourcesWithoutExplicitAuthorization Stylesheet
  // InlineResourcesWithoutExplicitAuthorization off
  StringPieceVector resource_types;
  SplitStringPieceToVector(in, ",", &resource_types, true);
  for (auto resource_type : resource_types) {
    semantic_type::Category category;
    if (StringCaseEqual(resource_type, "off")) {
      out->clear();
    } else if (!semantic_type::ParseCategory(resource_type, &category)) {
      // Invalid resource category.
      return false;
    } else {
      out->insert(category);
    }
  }
  return true;
}

bool RewriteOptions::ParseBeaconUrl(const StringPiece& in, BeaconUrl* out) {
  StringPieceVector urls;
  SplitStringPieceToVector(in, " ", &urls, true);

  if (urls.size() > 2 || urls.size() < 1) {
    return false;
  }
  urls[0].CopyToString(&out->http);
  if (urls.size() == 2) {
    urls[1].CopyToString(&out->https);
  } else if (urls[0].starts_with("http:")) {
    out->https.clear();
    StrAppend(&out->https, "https:", urls[0].substr(STATIC_STRLEN("http:")));
  } else {
    urls[0].CopyToString(&out->https);
  }

  // We used to require that the query param end with "ets=", but no longer
  // do, so strip it if it's present. We also assign http_in and https_in to the
  // beacon URL stripped of their query params, if any are present.
  StripBeaconUrlQueryParam(&out->http, &out->http_in);
  StripBeaconUrlQueryParam(&out->https, &out->https_in);

  return true;
}

bool RewriteOptions::ParseFromString(StringPiece in, Color* color) {
  // We just handle #aabbcc syntax.
  if (in.length() != 7 || in[0] != '#') {
    return false;
  }
  for (int i = 1; i < 7; ++i) {
    if (!IsHexDigit(in[i])) {
      return false;
    }
  }
  uint32 r = 0, g = 0, b = 0;
  AccumulateHexValue(in[1], &r);
  AccumulateHexValue(in[2], &r);
  AccumulateHexValue(in[3], &g);
  AccumulateHexValue(in[4], &g);
  AccumulateHexValue(in[5], &b);
  AccumulateHexValue(in[6], &b);
  color->r = static_cast<unsigned char>(r);
  color->g = static_cast<unsigned char>(g);
  color->b = static_cast<unsigned char>(b);
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece in, MobTheme* theme) {
  StringPieceVector args;
  SplitStringPieceToVector(in, " ", &args, true);
  if (args.size() != 2 && args.size() != 3) {
    return false;
  }

  if (!ParseFromString(args[0], &theme->background_color) ||
      !ParseFromString(args[1], &theme->foreground_color)) {
    return false;
  }
  if (args.size() == 3) {
    args[2].CopyToString(&theme->logo_url);
  }
  return true;
}

bool RewriteOptions::ImageOptimizationEnabled() const {
  return (this->Enabled(RewriteOptions::kRecompressJpeg) ||
          this->Enabled(RewriteOptions::kRecompressPng) ||
          this->Enabled(RewriteOptions::kRecompressWebp) ||
          this->Enabled(RewriteOptions::kConvertGifToPng) ||
          this->Enabled(RewriteOptions::kConvertJpegToProgressive) ||
          this->Enabled(RewriteOptions::kConvertPngToJpeg) ||
          this->Enabled(RewriteOptions::kConvertJpegToWebp) ||
          this->Enabled(RewriteOptions::kConvertToWebpAnimated) ||
          this->Enabled(RewriteOptions::kConvertToWebpLossless) ||
          this->Enabled(RewriteOptions::kRecompressAvif) ||
          this->Enabled(RewriteOptions::kConvertJpegToAvif) ||
          this->Enabled(RewriteOptions::kConvertToAvifAnimated) ||
          this->Enabled(RewriteOptions::kConvertToAvifLossless));
}

bool RewriteOptions::ImageRewriteFilterInHtmlChain() const {
  const bool any_image_filter =
      Enabled(kConvertJpegToProgressive) || ImageOptimizationEnabled() ||
      Enabled(kResizeImages) || Enabled(kResizeToRenderedImageDimensions) ||
      Enabled(kInlineImages) || Enabled(kInsertImageDimensions) ||
      Enabled(kJpegSubsampling) || Enabled(kStripImageColorProfile) ||
      Enabled(kStripImageMetaData) || Enabled(kDelayImages);
  // AddFilters only applies to the HTML rewrite path, so when IPRO
  // preemptive rewrites are disabled and URLs are preserved the image filter
  // stays out of the chain.
  return any_image_filter &&
         (!image_preserve_urls() || in_place_preemptive_rewrite_images());
}

bool RewriteOptions::ImageUrlsCanChangeInHtml() const {
  return !image_preserve_urls() || Enabled(kResizeImages) ||
         Enabled(kResizeToRenderedImageDimensions) || Enabled(kInlineImages);
}

RewriteOptions::RewriteOptions(ThreadSystem* thread_system)
    : modified_(false),
      frozen_(false),
      purge_set_(PurgeSet(kCachePurgeBytes)),
      initialized_options_(0),
      options_uniqueness_checked_(false),
      need_to_store_experiment_data_(false),
      experiment_id_(experiment::kExperimentNotSet),
      experiment_percent_(0),
      signature_(),
      hasher_(kHashBytes),
      thread_system_(thread_system) {
  cache_purge_mutex_ = std::make_unique<NullRWLock>();

  DCHECK(properties_ != nullptr)
      << "Call RewriteOptions::Initialize() before construction";

  // Sanity-checks -- will be active only when compiled for debug.
#ifndef NDEBUG
  CheckFilterSetOrdering(kCoreFilterSet, std::size(kCoreFilterSet));
  CheckFilterSetOrdering(kOptimizeForBandwidthFilterSet,
                         std::size(kOptimizeForBandwidthFilterSet));
  CheckFilterSetOrdering(kMobilizeFilterSet, std::size(kMobilizeFilterSet));
  CheckFilterSetOrdering(kTestFilterSet, std::size(kTestFilterSet));
  CheckFilterSetOrdering(kDangerousFilterSet, std::size(kDangerousFilterSet));
  CheckFilterSetOrdering(kImagePreserveUrlDisabledFilters,
                         std::size(kImagePreserveUrlDisabledFilters));
  CheckFilterSetOrdering(kJsPreserveUrlDisabledFilters,
                         std::size(kJsPreserveUrlDisabledFilters));
  CheckFilterSetOrdering(kCssPreserveUrlDisabledFilters,
                         std::size(kCssPreserveUrlDisabledFilters));
  CheckFilterSetOrdering(kAddHeadFilters, std::size(kAddHeadFilters));

  // Ensure that all filters have unique IDs.
  StringSet id_set;
  for (int i = 0; i < static_cast<int>(kEndOfFilters); ++i) {
    Filter filter = static_cast<Filter>(i);
    const char* id = FilterId(filter);
    std::pair<StringSet::iterator, bool> insertion = id_set.insert(id);
    DCHECK(insertion.second) << "Duplicate RewriteOption filter id: " << id;
  }

  // We can't check options uniqueness until additional extra
  // options are added by subclasses.  We could do this in the
  // destructor I suppose, but we defer it till ComputeSignature.
#endif

  InitializeOptions(properties_);

  // Enable HtmlWriterFilter by default.
  EnableFilter(kHtmlWriterFilter);
}

// static
void RewriteOptions::AddProperties() {
  // TODO(jmarantz): move the help text to #defines or maybe const char[] in
  // .h file so that rewrite_gflags.cc can reference the same strings in
  // ABSL_FLAG declarations.
  //
  //
  // Note: there are two functions used for registering properties here,
  // AddBaseProperty() and AddRequestProperty().  AddRequestProperty()
  // is kind of a hack for stuffing request-specific data into the RewriteOption
  // object.  Those options should probably be changed to be fields in the
  // recently-added RequestContext.
  //
  // AddBaseProperty() is for user-settable options.  The last argument
  // is a help-string.  The presence of a help-string enables the option
  // for mod_pagespeed, and serves as the error message if there is a
  // syntax error specifying the option in pagespeed.conf.
  //
  // There are four sorts of options which pass in NULL for the help-string
  // 1. Options that should be enabled in mod_pagespeed but we haven't
  //    written the help-string or added HTML documentation yet.  These
  //    will be flagged with:
  //    // TODO(jmarantz): write help & doc for mod_pagespeed.
  // 2. Options which are experimental and temporary and are not ready for
  //    permanent support in mod_pagespeed.  These will be marked:
  //    // TODO(jmarantz): eliminate experiment or document.
  // 3. Options which are not applicable to mod_pagespeed, e.g. those that
  //    support features not yet in mod_pagespeed, or have an alternate solution
  //    (populating the cache invalidation timestamp).
  //    These are marked as:
  //    // Not applicable for mod_pagespeed.
  // 4. Options which should be in mod_pagespeed but need a bit more
  //    implementation before they are ready.  Marked as:
  //    // TODO(jmarantz): implement for mod_pagespeed.
  // Table-driven registration of standard AddBaseProperty() calls.
  // The table is split into segments to preserve registration order with
  // interleaved non-table calls.  See rewrite_options_properties.inc.
#include "net/instaweb/rewriter/rewrite_options_properties.inc"
#define REGISTER_OPTION(default_val, member, id, name, scope, help, safe)      \
  AddBaseProperty(default_val, &RewriteOptions::member, id, name, scope, help, \
                  safe);

  // Segment 1: kPassThrough through modify_caching_headers_.
  REWRITE_OPTION_PROPERTIES_SEGMENT_1(REGISTER_OPTION)

  // This is not Plain Old Data, so we initialize it here.
  const RewriteOptions::BeaconUrl kDefaultBeaconUrls = {
      kDefaultBeaconUrl, kDefaultBeaconUrl, kDefaultBeaconUrl,
      kDefaultBeaconUrl};
  AddBaseProperty(kDefaultBeaconUrls, &RewriteOptions::beacon_url_, "bu",
                  kBeaconUrl, kDirectoryScope,
                  "URL for beacon callback injected by add_instrumentation.",
                  false);

  // Segment 2: lazyload_images_after_onload_ through
  // enable_prioritizing_scripts_.
  REWRITE_OPTION_PROPERTIES_SEGMENT_2(REGISTER_OPTION)

  AddRequestProperty("", &RewriteOptions::pre_connect_url_, "pcu", true);
  AddRequestProperty(
      kDefaultPropertyCacheHttpStatusStabilityThreshold,
      &RewriteOptions::property_cache_http_status_stability_threshold_,
      "pchsst", false);

  // Segment 3: max_rewrite_info_log_size_ through
  // downstream_cache_rewritten_percentage_threshold_.
  REWRITE_OPTION_PROPERTIES_SEGMENT_3(REGISTER_OPTION)

  AddRequestProperty(kDefaultMetadataInputErrorsCacheTtlMs,
                     &RewriteOptions::metadata_input_errors_cache_ttl_ms_,
                     "mect", true);
  AddRequestProperty(false, &RewriteOptions::override_ie_document_mode_, "oidm",
                     true);

  // Segment 4: amp_link_pattern_ through option_cookies_duration_ms_.
  REWRITE_OPTION_PROPERTIES_SEGMENT_4(REGISTER_OPTION)

#undef REGISTER_OPTION

  // Options that hold a key or credential: their values never appear in
  // OptionsToString().  A new secret-bearing option is flagged the same way,
  // right after it is registered.
  MarkOptionSecret(properties_, kUrlSigningKey);
  MarkOptionSecret(properties_, kXPsaBlockingRewrite);
  MarkOptionSecret(properties_, kDownstreamCacheRebeaconingKey);
  // Tokens that grant access to request-time option overrides.
  MarkOptionSecret(properties_, kRequestOptionOverride);
  MarkOptionSecret(properties_, kStickyQueryParameters);

  // Mirrors serve_rewritten_webp_urls_to_any_agent_ (registered in
  // rewrite_options_properties.inc). Registered here as an explicit
  // AddBaseProperty call -- alongside the other non-table registrations below --
  // because the generated properties table (.inc) is owned by another track;
  // this keeps the AVIF option self-contained to rewrite_options.{h,cc}. Gates
  // the client-independent ".avif" levels in
  // ImageUrlEncoder::SetAvifCapability.
  AddBaseProperty(true,
                  &RewriteOptions::serve_rewritten_avif_urls_to_any_agent_,
                  "saaa", kServeAvifToAnyAgent, kDirectoryScope,
                  "Serve rewritten .avif images to any user-agent", true);

  ResponsiveDensities default_densities;
  default_densities.assign(kDefaultResponsiveImageDensities,
                           kDefaultResponsiveImageDensities +
                               std::size(kDefaultResponsiveImageDensities));
  AddBaseProperty(default_densities,
                  &RewriteOptions::responsive_image_densities_, "rid",
                  kResponsiveImageDensities, kDirectoryScope,
                  "Comma separated list of screen densities to target with "
                  "ResponsiveImageFilter srcsets.",
                  true);

  // Retired option, registered as an ignored free-form string so that a
  // configuration file that still sets it continues to load on every port.
  // (An unregistered directive name is a fatal config error on Apache and
  // nginx.)  In-place optimization no longer produces browser-dependent bytes,
  // so there is nothing left to vary on.  Directory scope (it was query scope
  // when it did something): an ignored option must not be settable from a
  // query param, and it is excluded from the signature below, so neither a
  // config file that still carries it nor a request that smuggles it in can
  // mint a fresh metadata-cache partition.
  // Server-wide only. The decision it allows is made per response and changes
  // only which filters run on that HTML, never a resource or its cache entry:
  // excluded from the signature.
  AddBaseProperty(
      true, &RewriteOptions::detect_hydrated_pages_, "dhyd",
      kDetectHydratedPages, kProcessScopeStrict,
      "Keep stylesheet and script URLs and inline styles unchanged on pages a "
      "client-side framework will hydrate. Server-wide only.",
      true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  // Server-wide only. It feeds a response header, never cached content or
  // URLs, so enabling it must not move any host to a new metadata-cache
  // partition: excluded from the signature.
  AddBaseProperty(
      false, &RewriteOptions::expose_version_in_headers_, "eveh",
      kExposeVersionInHeaders, kProcessScopeStrict,
      "Report the product version in the X-Mod-Pagespeed / X-Page-Speed "
      "response header instead of the generic value \"on\". Server-wide "
      "only; an explicit XHeaderValue still wins.",
      true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  AddBaseProperty(
      "", &RewriteOptions::allow_vary_on_deprecated_, "avo", kAllowVaryOn,
      kDirectoryScope,
      "Deprecated and ignored: it no longer affects in-place optimization. "
      "With the optimizer worker attached, in-place images are served in the "
      "format the request's Accept header selects, with Vary: Accept.",
      true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  // Retired option, same treatment as AllowVaryOn above: its value is never
  // read, so it must not participate in signature computation -- a config
  // still carrying the directive converges onto the same metadata partition
  // as a default config.  Registered here rather than in
  // rewrite_options_properties.inc because it needs the post-registration
  // signature tweak.
  AddBaseProperty(
      true, &RewriteOptions::private_not_vary_for_ie_, "pnvie",
      kPrivateNotVaryForIE, kDirectoryScope,
      "Deprecated and ignored: in-place optimized resources are no longer "
      "downgraded to Cache-Control: private for Internet Explorer. With the "
      "optimizer worker attached, in-place images vary by the request's "
      "Accept header and carry Vary: Accept.",
      true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  // The rule_packs filter. Server scope: a per-directory configuration (such
  // as .htaccess on a shared host) must not point the server process at
  // another file; per-directory off is DisableFilters rule_packs. Neither
  // value is part of the signature: they change HTML only, which is never
  // cached, and the filter reads both for every document.
  AddBaseProperty(kDefaultIgnoredClientDirectives,
                  &RewriteOptions::ignore_client_directives_, "icd",
                  kIgnoreClientDirectives, kConfigFileScope,
                  "Which wishes in a client's Cache-Control and Pragma are "
                  "ignored: none, all, or a list of reload-html, "
                  "reload-files and no-transform. Default reload-files.",
                  true);
  // It decides which stored bytes a request gets, not what is produced.
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(GoogleString(), &RewriteOptions::rule_pack_file_, "rpkf",
                  kRulePackFile, kServerScope,
                  "Path of the rule pack file the rule_packs filter applies.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(kRulePackModeReport, &RewriteOptions::rule_pack_mode_, "rpkm",
                  kRulePackMode, kServerScope,
                  "Mode of the rule_packs filter: report (default) records "
                  "what the rules would do; enforce lets enforcing rules "
                  "change the page.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  // Neither of these changes what the optimizer produces, so they stay out of
  // the configuration signature: turning the report on must not re-key any
  // cached work.
  AddBaseProperty(kDaemonHtmlCacheOff, &RewriteOptions::daemon_html_cache_,
                  "dhc", kDaemonHtmlCache, kServerScope,
                  "The HTML cache (experimental): off (default); "
                  "report-only, the safe first step, which counts and logs "
                  "whether each HTML response could be stored and changes "
                  "nothing else, and does nothing at all unless the "
                  "optimizer library publishes the HTML store policy (C API "
                  "1.12); serve-variants, which "
                  "stores HTML pages to serve their Markdown copies; or "
                  "serve-cached-html, which also answers HTML requests "
                  "from the stored page on Apache and nginx (on IIS it "
                  "serves the Markdown copies as serve-variants does). "
                  "Both serving modes need an optimizer library with C API "
                  "1.15 and run as report-only with an older one. Envoy "
                  "has no HTML cache: no mode stores, serves or changes a "
                  "response there; the serving modes only count "
                  "daemon_html_unavailable.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  // The settings of the serve-cached-html mode and the credentialed policy,
  // read by the HTML cache engine.  Not part of the signature, like
  // DaemonHtmlCache.
  AddBaseProperty(kDaemonHtmlCacheServeScopeAgents,
                  &RewriteOptions::daemon_html_cache_serve_scope_, "dhcss",
                  kDaemonHtmlCacheServeScope, kServerScope,
                  "Which requests DaemonHtmlCache serve-cached-html "
                  "(experimental) serves a stored page to: agents (default) "
                  "or all. Applies to the stored-page answer, which Apache "
                  "and nginx give.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(int64{3600}, &RewriteOptions::daemon_html_cache_max_age_,
                  "dhcma", kDaemonHtmlCacheMaxAge, kServerScope,
                  "The longest a page stored by DaemonHtmlCache "
                  "serve-cached-html (experimental) is served, fresh or "
                  "within DaemonHtmlCacheGrace, in seconds, 0 to 86400 "
                  "(default 3600; 0 means no cap). It only shortens the "
                  "lifetime the origin gives a page, never extends it, and "
                  "bounds a grace answer of the stored page and of its "
                  "Markdown copy alike. Applies to the stored-page answer, "
                  "which Apache and nginx give.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(int64{0},
                  &RewriteOptions::daemon_html_cache_agent_default_max_age_,
                  "dhcadma", kDaemonHtmlCacheAgentDefaultMaxAge, kServerScope,
                  "The lifetime, in seconds, 0 to 86400 (default 0, off), "
                  "that DaemonHtmlCache (experimental) stores a page with "
                  "when neither the origin nor the server configuration "
                  "sent any caching header (no Cache-Control or targeted "
                  "Cache-Control such as CDN-Cache-Control, Edge-Control, "
                  "Expires, Pragma, Surrogate-Control or X-Accel-Expires; "
                  "an ETag or Last-Modified alone counts as none), "
                  "for a request without credentials or a blocking cookie. "
                  "Such a page is answered only to agents under "
                  "DaemonHtmlCacheServeScope agents, never under all, and "
                  "never past DaemonHtmlCacheMaxAge, grace included. Every "
                  "other refusal "
                  "still applies. Safe only when such pages are the same "
                  "for every anonymous visitor. Needs optimizer C API 1.15.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(kDaemonHtmlCacheGraceAuto,
                  &RewriteOptions::daemon_html_cache_grace_, "dhcg",
                  kDaemonHtmlCacheGrace, kServerScope,
                  "How long, in seconds, 0 to 86400, a page stored by "
                  "DaemonHtmlCache serve-cached-html (experimental) may "
                  "still be answered past its lifetime while a later "
                  "request refreshes it from the origin; no effect in "
                  "another mode. On IIS, which answers Markdown copies "
                  "only, the grace window also applies under "
                  "serve-variants. Never past "
                  "DaemonHtmlCacheMaxAge, never "
                  "for a page whose origin says must-revalidate, "
                  "proxy-revalidate or no-cache, never past the origin's own "
                  "stale-while-revalidate, and never for a request that "
                  "sends max-age or min-fresh. Default: 3600 under "
                  "DaemonHtmlCacheServeScope agents, 0 under all, and 0 for "
                  "pages stored under DaemonHtmlCacheAgentDefaultMaxAge. 0 "
                  "turns it off. Needs optimizer C API 1.18; with an older "
                  "library only fresh pages are answered.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(kDaemonHtmlCacheCredentialedAnonymousOnly,
                  &RewriteOptions::daemon_html_cache_credentialed_, "dhccr",
                  kDaemonHtmlCacheCredentialed, kServerScope,
                  "Whether DaemonHtmlCache (experimental) stores and serves "
                  "a page for a request with a cookie: anonymous-only "
                  "(default) or "
                  "explicit-public. Needs optimizer C API 1.15.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(true, &RewriteOptions::daemon_html_cache_ignore_cookies_,
                  "dhcics", kDaemonHtmlCacheIgnoreCookies, kServerScope,
                  "Whether DaemonHtmlCache (experimental) ignores the "
                  "built-in list of analytics cookies (default on): a "
                  "request whose every "
                  "cookie is on the list in force is stored and served as "
                  "anonymous. Needs optimizer C API 1.15; with an older "
                  "library every cookie counts as a cookie.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(GoogleString(),
                  &RewriteOptions::daemon_html_cache_ignore_cookie_, "dhcic",
                  kDaemonHtmlCacheIgnoreCookie, kServerScope,
                  "A cookie name, or a prefix ending in *, that "
                  "DaemonHtmlCache (experimental) also ignores; one per "
                  "line, repeatable. "
                  "An addition that is * alone, too short a prefix, or a "
                  "well-known session cookie name such as PHPSESSID is "
                  "refused when the configuration "
                  "is read (on IIS: logged as an error, and the site's "
                  "HTML cache runs report-only). Some other session cookie "
                  "names, such as sid, are accepted with a warning and have "
                  "no effect. Any other cookie you name is ignored, so do "
                  "not name a session cookie of your own application. "
                  "Needs optimizer C API "
                  "1.15; with an older "
                  "library every cookie counts as a cookie.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  // Not safe to print: a rule's pattern names a path the operator may keep
  // to themselves, so it never goes into a page's debug output.  No help
  // text here: a rule takes two arguments (ParseAndSetOptionFromName2), so
  // Apache registers it from its hand-written table
  // (apache_directive_table.h), which carries the help, and not as the
  // one-argument directive every option with help text becomes.
  AddBaseProperty(GoogleString(), &RewriteOptions::daemon_html_cache_policy_,
                  "dhcp", kDaemonHtmlCachePolicy, kServerScope, nullptr, false);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  // No help text, so no server registers it as a directive: set by the
  // DaemonHtmlCachePolicy lines that are refused (see
  // daemon_html_cache_policy_refused()).  Its value quotes the refused line.
  AddBaseProperty(GoogleString(),
                  &RewriteOptions::daemon_html_cache_policy_refused_, "dhcpr",
                  kDaemonHtmlCachePolicyRefused, kServerScope, nullptr, false);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(int64{5} * 1024 * 1024,
                  &RewriteOptions::daemon_html_max_bytes_, "dhmb",
                  kDaemonHtmlMaxBytes, kServerScope,
                  "Largest HTML body DaemonHtmlCache (experimental) "
                  "considers storable, in bytes. Values above 16 MiB count "
                  "as 16 MiB.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  // Counting only, so it stays out of the signature like DaemonHtmlCache.
  AddBaseProperty(true, &RewriteOptions::agent_class_counters_, "dhacc",
                  kAgentClassCounters, kServerScope,
                  "Count HTML page responses and Markdown answers by agent "
                  "class (signed agent, known AI agent, other) in the "
                  "daemon_html_agent_class_* statistics: on (default) or "
                  "off. Independent of DaemonHtmlCache: counting needs no "
                  "optimizer and copies no response.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
  AddBaseProperty(false, &RewriteOptions::rule_pack_require_signed_, "rpkrs",
                  kRulePackRequireSigned, kServerScope,
                  "Refuse rule packs that are not signed with a key listed by "
                  "RulePackTrustKey.",
                  true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  // Test-only, so no enum.
  AddRequestProperty(false,
                     &RewriteOptions::test_instant_fetch_rewrite_deadline_,
                     "tifrwd", false);
  // We need to exclude this test-only option from signature, since we may need
  // to change it in the middle of tests.
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  AddBaseProperty(
      0, &RewriteOptions::noop_, "noop", kNoop, kQueryScope,
      "Meaningless integer option for browser cache-busting in query-params",
      true);
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  // The legacy JavaScript minifier was removed; this option is kept
  // registered -- with the same name, id and scope -- so that configurations
  // that still carry the directive keep parsing on every port and via remote
  // config.  Its value is never read.  Registered here rather than in
  // rewrite_options_properties.inc because it needs the post-registration
  // signature tweak below.
  AddBaseProperty(true, &RewriteOptions::use_experimental_js_minifier_, "uejsm",
                  kUseExperimentalJsMinifier, kDirectoryScope,
                  "Deprecated and ignored: the legacy JavaScript minifier was "
                  "removed; the tokenizer-based minifier is the only "
                  "JavaScript minifier",
                  true);
  // Load-bearing.  If this no-op option stayed in the signature, a config
  // carrying the directive would keep its pre-removal metadata-cache key and
  // keep emitting the rewritten URLs the removed minifier produced.  Excluding
  // it converges such a config onto the same metadata partition as a default
  // config, so its JavaScript is re-minified once after the upgrade.
  properties_->property(properties_->size() - 1)
      ->set_do_not_use_for_signature_computation(true);

  // Some options are removed, but we recognize their names for backwards
  // compatibility with config files that still have them.
  AddDeprecatedProperty("MaxPrefetchJsElements", kDirectoryScope);
  AddDeprecatedProperty("DistributeFetches", kServerScope);
  AddDeprecatedProperty("DistributedRewriteKey", kServerScope);
  AddDeprecatedProperty("DistributedRewriteServers", kServerScope);
  AddDeprecatedProperty("DistributedRewriteTimeoutMs", kServerScope);
  AddDeprecatedProperty("FileCacheInodeLimit", kServerScope);
  AddDeprecatedProperty("FileCacheCleanIntervalMs", kServerScope);
  // No need for DistributableFilters, since nothing actually registered it with
  // the hosting server.

  // Recently sriharis@ excluded a variety of options from
  // signature-computation which makes sense from the perspective
  // of metadata cache, however it makes Signature() useless for
  // determining equivalence of RewriteOptions.  This equivalence
  // is needed in ServerContext::NewRewriteDriver to determine
  // whether the drivers in the freelist are still applicable, or
  // whether options have changed.
  //
  // So we need to either compute two signatures: one for equivalence
  // and one for metadata cache key, or just use the more comprehensive
  // one for metadata_cache.  We should determine whether we are getting
  // spurious cache fragmentation before investing in computing two
  // signatures.
  //
  // Commenting these out for now.
  //
  // In particular, ProxyInterfaceTest.AjaxRewritingForCss will fail
  // if we don't let in_place_rewriting_enabled_ affect the signature.
  //
  // TODO(jmarantz): consider whether there's any measurable benefit
  // from excluding these options from the signature.  If there is,
  // make 2 signatures: one for equivalence & one for metadata cache
  // keys.  If not, just remove the DoNotUseForSignatureComputation
  // infrastructure.
  //
  // in_place_rewriting_enabled_.DoNotUseForSignatureComputation();
  // log_background_rewrites_.DoNotUseForSignatureComputation();
  // log_rewrite_timing_.DoNotUseForSignatureComputation();
  // log_url_indices_.DoNotUseForSignatureComputation();
  // serve_stale_if_fetch_error_.DoNotUseForSignatureComputation();
  // enable_defer_js_experimental_.DoNotUseForSignatureComputation();
  // default_cache_html_.DoNotUseForSignatureComputation();
  // lazyload_images_after_onload_.DoNotUseForSignatureComputation();
  // ga_id_.DoNotUseForSignatureComputation();
  // increase_speed_tracking_.DoNotUseForSignatureComputation();
  // running_experiment_.DoNotUseForSignatureComputation();
  // x_header_value_.DoNotUseForSignatureComputation();
  // blocking_fetch_timeout_ms_.DoNotUseForSignatureComputation();
}  // NOLINT  (large function)

RewriteOptions::~RewriteOptions() {
  STLDeleteElements(&resource_headers_);
  STLDeleteElements(&custom_fetch_headers_);
  STLDeleteElements(&experiment_specs_);
  STLDeleteElements(&url_cache_invalidation_entries_);
  STLDeleteValues(&rejected_request_map_);
}  // NOLINT

void RewriteOptions::InitializeOptions(const Properties* properties) {
  all_options_.resize(all_properties_->size());

  // Note that we reserve space in all_options_ for all RewriteOptions
  // and subclass properties, but we initialize only the options
  // corresponding to the ones passed into this method, whether from
  // RewriteOptions or a subclass.
  //
  // This is because the member variables for the subclass properties
  // have not been constructed yet, so copying default values into
  // them would crash (at least the strings).  So we rely on subclass
  // constructors to initialize their own options by calling
  // InitializeOptions on their own property sets as well.
  for (int i = 0, n = properties->size(); i < n; ++i) {
    const PropertyBase* property = properties->property(i);
    property->InitializeOption(this);
  }
  initialized_options_ += properties->size();
}

RewriteOptions::OptionBase::~OptionBase() {}

RewriteOptions::Properties::Properties()
    : initialization_count_(1), owns_properties_(true) {}

RewriteOptions::Properties::~Properties() {
  if (owns_properties_) {
    STLDeleteElements(&property_vector_);
  }
}

RewriteOptions::PropertyBase::~PropertyBase() {}

bool RewriteOptions::Properties::Initialize(Properties** properties_handle) {
  Properties* properties = *properties_handle;
  if (properties == nullptr) {
    *properties_handle = new Properties;
    return true;
  }
  ++(properties->initialization_count_);
  return false;
}

void RewriteOptions::Properties::Merge(Properties* properties) {
  // We merge all subclass properties up into RewriteOptions::all_properties_.
  //   RewriteOptions::properties_.owns_properties_ is true.
  //   RewriteOptions::all_properties_.owns_properties_ is false.
  DCHECK(properties->owns_properties_);
  owns_properties_ = false;
  property_vector_.reserve(size() + properties->size());
  property_vector_.insert(property_vector_.end(),
                          properties->property_vector_.begin(),
                          properties->property_vector_.end());
  std::sort(property_vector_.begin(), property_vector_.end(),
            RewriteOptions::PropertyLessThanByOptionName);
  for (int i = 0, n = property_vector_.size(); i < n; ++i) {
    property_vector_[i]->set_index(i);
  }
}

bool RewriteOptions::Properties::Terminate(Properties** properties_handle) {
  Properties* properties = *properties_handle;
  DCHECK_GT(properties->initialization_count_, 0);
  if (--(properties->initialization_count_) == 0) {
    delete properties;
    *properties_handle = nullptr;
    return true;
  }
  return false;
}

bool RewriteOptions::Initialize() {
  if (Properties::Initialize(&properties_)) {
    Properties::Initialize(&all_properties_);
    Properties::Initialize(&deprecated_properties_);
    AddProperties();
    InitFilterIdToEnumArray();
    all_properties_->Merge(properties_);
    InitOptionIdToPropertyArray();
    InitOptionNameToPropertyArray();
    InitFixedResourceHeaders();

    for (int f = 0; f < static_cast<int>(RewriteOptions::kEndOfFilters); ++f) {
      RewriteOptions::Filter filter = static_cast<RewriteOptions::Filter>(f);
      FilterProperties* property = &filter_properties[f];
      property->level_core =
          IsInSet(kCoreFilterSet, std::size(kCoreFilterSet), filter);
      property->level_optimize_for_bandwidth =
          IsInSet(kOptimizeForBandwidthFilterSet,
                  std::size(kOptimizeForBandwidthFilterSet), filter);
      property->level_mobilize =
          IsInSet(kMobilizeFilterSet, std::size(kMobilizeFilterSet), filter);
      property->level_test =
          IsInSet(kTestFilterSet, std::size(kTestFilterSet), filter);
      property->level_dangerous =
          IsInSet(kDangerousFilterSet, std::size(kDangerousFilterSet), filter);
      property->preserve_js_urls =
          IsInSet(kJsPreserveUrlDisabledFilters,
                  std::size(kJsPreserveUrlDisabledFilters), filter);
      property->preserve_css_urls =
          IsInSet(kCssPreserveUrlDisabledFilters,
                  std::size(kCssPreserveUrlDisabledFilters), filter);
      property->preserve_image_urls =
          IsInSet(kImagePreserveUrlDisabledFilters,
                  std::size(kImagePreserveUrlDisabledFilters), filter);
    }

    return true;
  }
  return false;
}

void RewriteOptions::InitFilterIdToEnumArray() {
  // Sanity-checks -- will be active only when compiled for debug.
#ifndef NDEBUG
  // The forward map must have an entry for every Filter enum value except
  // the sentinel (kEndOfFilters) and they must be in order.
  DCHECK_EQ(std::size(kFilterVectorStaticInitializer),
            static_cast<size_t>(kEndOfFilters));
  for (int i = 0, n = std::size(kFilterVectorStaticInitializer); i < n; ++i) {
    DCHECK_EQ(i,
              static_cast<int>(kFilterVectorStaticInitializer[i].filter_enum));
  }
  // The reverse map must have the same number of elements as the forward map.
  DCHECK_EQ(std::size(kFilterVectorStaticInitializer),
            std::size(filter_id_to_enum_array_));
#endif
  // Initialize the reverse map.
  for (int i = 0, n = std::size(kFilterVectorStaticInitializer); i < n; ++i) {
    filter_id_to_enum_array_[i] = &kFilterVectorStaticInitializer[i];
  }
  std::sort(filter_id_to_enum_array_,
            filter_id_to_enum_array_ + std::size(filter_id_to_enum_array_),
            RewriteOptions::FilterEnumToIdAndNameEntryLessThanById);
}

struct RewriteOptions::OptionIdCompare {
  bool operator()(const PropertyBase* a, StringPiece b) const {
    return StringCaseCompare(a->id(), b) < 0;
  }
  bool operator()(StringPiece a, const PropertyBase* b) const {
    return StringCaseCompare(a, b->id()) < 0;
  }
  bool operator()(const PropertyBase* a, const PropertyBase* b) const {
    return StringCaseCompare(a->id(), b->id()) < 0;
  }
};

void RewriteOptions::InitOptionIdToPropertyArray() {
  // This method is called first by Initialize, when base properties are
  // added, then zero or more times when subclass properties are added by
  // MergeSubclassProperties (e.g. by ApacheConfig::AddProperties).
  delete[] option_id_to_property_array_;
  option_id_to_property_array_ =
      new const PropertyBase*[all_properties_->size()];
  for (int i = 0, n = all_properties_->size(); i < n; ++i) {
    option_id_to_property_array_[i] = all_properties_->property(i);
  }
  std::sort(option_id_to_property_array_,
            option_id_to_property_array_ + all_properties_->size(),
            OptionIdCompare());
}

void RewriteOptions::InitOptionNameToPropertyArray() {
  // This method is called first by Initialize, when base properties are
  // added, then zero or more times when subclass properties are added by
  // MergeSubclassProperties (e.g. by ApacheConfig::AddProperties).
  delete option_name_to_property_map_;
  option_name_to_property_map_ = new PropertyNameMap;
  for (int i = 0, n = all_properties_->size(); i < n; ++i) {
    PropertyBase* prop = all_properties_->property(i);
    StringPiece name(prop->option_name());
    if (!name.empty()) {
      option_name_to_property_map_->insert(
          PropertyNameMap::value_type(name, prop));
    }
  }
}

void RewriteOptions::InitFixedResourceHeaders() {
  StringPieceVector* tmp = new StringPieceVector();
  tmp->push_back(HttpAttributes::kAcceptRanges);
  tmp->push_back(HttpAttributes::kCacheControl);
  tmp->push_back(HttpAttributes::kContentEncoding);
  tmp->push_back(HttpAttributes::kContentLength);
  tmp->push_back(HttpAttributes::kContentType);
  tmp->push_back(HttpAttributes::kDate);
  tmp->push_back(HttpAttributes::kEtag);
  tmp->push_back(HttpAttributes::kExpires);
  tmp->push_back(HttpAttributes::kLastModified);
  tmp->push_back(HttpAttributes::kLink);
  tmp->push_back(HttpAttributes::kServer);
  tmp->push_back(HttpAttributes::kVary);
  fixed_resource_headers = tmp;

  // From <https://www.ietf.org/rfc/rfc2616.txt>
  // token          = 1*<any CHAR except CTLs or separators>
  // separators     = "(" | ")" | "<" | ">" | "@"
  //                      | "," | ";" | ":" | "\" | <">
  //                      | "/" | "[" | "]" | "?" | "="
  //                      | "{" | "}" | SP | HT
  const GoogleString separators("()<>@,;:\\\"/[]?={} \t");
  for (char separator : separators) {
    http_header_separators[static_cast<unsigned char>(separator)] = true;
  }
}

bool RewriteOptions::Terminate() {
  if (fixed_resource_headers != nullptr) {
    delete fixed_resource_headers;
    fixed_resource_headers = nullptr;
  }
  if (Properties::Terminate(&properties_)) {
    DCHECK(option_id_to_property_array_ != nullptr);
    delete[] option_id_to_property_array_;
    option_id_to_property_array_ = nullptr;
    DCHECK(option_name_to_property_map_ != nullptr);
    option_name_to_property_map_->clear();
    delete option_name_to_property_map_;
    option_name_to_property_map_ = nullptr;
    Properties::Terminate(&all_properties_);
    Properties::Terminate(&deprecated_properties_);
    return true;
  }
  return false;
}

void RewriteOptions::MergeSubclassProperties(Properties* properties) {
  all_properties_->Merge(properties);
  InitOptionIdToPropertyArray();
  InitOptionNameToPropertyArray();
}

bool RewriteOptions::SetExperimentState(int id) {
  experiment_id_ = id;
  return SetupExperimentRewriters();
}

void RewriteOptions::SetExperimentStateStr(
    const StringPiece& experiment_index) {
  if (experiment_index.length() == 1) {
    int index = experiment_index[0] - 'a';
    int n_experiment_specs = experiment_specs_.size();
    if (0 <= index && index < n_experiment_specs) {
      SetExperimentState(experiment_specs_[index]->id());
    }
  }
  // Ignore any calls with an invalid index-string.  When experiments are ended
  // a previously valid index string may become invalid.  For example, if a
  // webmaster were running an a/b/c test and now is running an a/b test, a
  // visitor refreshing an old image opened in a separate tab on the 'c' branch
  // of the experiment needs to get some version of that image and not an error.
  // Perhaps more commonly, a webmaster might manually copy a url from pagespeed
  // output to somewhere else on their site at a time an experiment was active,
  // and it would be bad to break that resource link when the experiment ended.
}

GoogleString RewriteOptions::GetExperimentStateStr() const {
  // Don't look at more than 26 experiment_specs because we use lowercase a-z.
  // While this is an arbitrary limit, it's much higher than webmasters are
  // likely to run into in practice.  Most of the time people will be running
  // a/b or a/b/c tests, and an a/b/c/d/.../y/z test would be unwieldy and
  // difficult to interpret.  If this does turn out to be needed we can switch
  // to base64 to get 64-way tests, and more than one character experiment index
  // strings would also be possible.
  for (int i = 0, n = experiment_specs_.size(); i < n && i < 26; ++i) {
    if (experiment_specs_[i]->id() == experiment_id_) {
      return GoogleString(1, static_cast<char>('a' + i));
    }
  }
  return "";
}

void RewriteOptions::DisallowTroublesomeResources() {
  // http://github.com/apache/incubator-pagespeed-mod/issues/38
  Disallow("*js_tinyMCE*");  // js_tinyMCE.js
  // Official tinyMCE URLs: tiny_mce.js, tiny_mce_src.js, tiny_mce_gzip.php, ...
  Disallow("*tiny_mce*");
  // I've also seen tinymce.js
  Disallow("*tinymce*");

  // http://github.com/apache/incubator-pagespeed-mod/issues/352
  Disallow("*scriptaculous.js*");

  // http://github.com/apache/incubator-pagespeed-mod/issues/186
  // ckeditor.js, ckeditor_basic.js, ckeditor_basic_source.js, ...
  Disallow("*ckeditor*");

  // https://github.com/apache/incubator-pagespeed-mod/issues/1405
  Disallow("*/wp-admin/*");

  // http://github.com/apache/incubator-pagespeed-mod/issues/207
  // jquery-ui-1.8.2.custom.min.js, jquery-1.4.4.min.js, jquery.fancybox-...
  //
  // TODO(sligocki): Is jquery actually a problem? Perhaps specific
  // jquery libraries (like tiny MCE). Investigate before disabling.
  // Disallow("*jquery*");

  // http://github.com/apache/incubator-pagespeed-mod/issues/216
  // Appears to be an issue with old version of jsminify.
  // Disallow("*swfobject*");  // swfobject.js

  // TODO(sligocki): Add disallow for the JS broken in:
  // http://github.com/apache/incubator-pagespeed-mod/issues/142
  // Not clear which JS file is broken and proxying is not working correctly.

  // Disable lazyload_images if there is another known lazyloader present.
  DisableLazyloadForClassName("*dfcg*");
  DisableLazyloadForClassName("*lazy*");
  DisableLazyloadForClassName("*nivo*");
  DisableLazyloadForClassName("*slider*");
}

// Note: this is not called by default in mod_pagespeed.
void RewriteOptions::DisallowResourcesForProxy() {
  Disallow("*://l.yimg.com/*");
  Disallow("*store.yahoo.net/*");

  // Changing the url breaks the simpleviewer flash-based slideshow gallery due
  // to cross domain policy violations.
  Disallow("*simpleviewer.js*");

  // Disable resources that are already being shared across multiple sites and
  // have strong CDN support (ie they are already cheap to fetch and are also
  // very likely to reside in the browser cache from visits to another site).
  // We keep these patterns as specific as possible while avoiding internal
  // wildcards.  Note that all of these urls have query parameters in long-tail
  // requests.
  // Do allow these to be inlined; if they're small enough it can be better to
  // inline them then fetch them from cache, and they're not always in cache.
  // TODO(jmaessen): Consider setting up the blacklist by domain name and using
  // regexps only after a match has been found.  Alternatively, since we're
  // setting up a binary choice here, consider using RE2 to make the yes/no
  // decision.
  AllowOnlyWhenInlining("*//ajax.googleapis.com/ajax/libs/*.js*");
  AllowOnlyWhenInlining("*//pagead2.googlesyndication.com/pagead/show_ads.js*");
  AllowOnlyWhenInlining(
      "*//partner.googleadservices.com/gampad/google_service.js*");
  AllowOnlyWhenInlining("*//platform.twitter.com/widgets.js*");
  AllowOnlyWhenInlining("*//s7.addthis.com/js/250/addthis_widget.js*");
  AllowOnlyWhenInlining("*//www.google.com/coop/cse/brand*");
  AllowOnlyWhenInlining("*//www.google-analytics.com/urchin.js*");
  AllowOnlyWhenInlining("*//www.googleadservices.com/pagead/conversion.js*");
  AllowOnlyWhenInlining("*connect.facebook.net/*");
}

bool RewriteOptions::EnableFiltersByCommaSeparatedList(
    const StringPiece& filters, MessageHandler* handler) {
  return AddCommaSeparatedListToFilterSetState(filters, &enabled_filters_,
                                               handler, true /* enabling */);
}

bool RewriteOptions::DisableFiltersByCommaSeparatedList(
    const StringPiece& filters, MessageHandler* handler) {
  return AddCommaSeparatedListToFilterSetState(filters, &disabled_filters_,
                                               handler, false /* enabling */);
}

bool RewriteOptions::ForbidFiltersByCommaSeparatedList(
    const StringPiece& filters, MessageHandler* handler) {
  return AddCommaSeparatedListToFilterSetState(filters, &forbidden_filters_,
                                               handler, false /* enabling */);
}

void RewriteOptions::DisableAllFilters() {
  DCHECK(!frozen_);
  modified_ = true;
  enabled_filters_.clear();
  SetRewriteLevel(RewriteOptions::kPassThrough);
  disabled_filters_.SetAll();
}

void RewriteOptions::DisableAllFiltersNotExplicitlyEnabled() {
  modified_ |= disabled_filters_.MergeInverted(enabled_filters_);
}

void RewriteOptions::EnableFilter(Filter filter) {
  DCHECK(!frozen_);
  modified_ |= enabled_filters_.Insert(filter);
}

void RewriteOptions::SoftEnableFilterForTesting(Filter filter) {
  // If we're already in 'all filters mode', then just enable the specified
  // filter.
  if (level_.value() == RewriteOptions::kAllFilters) {
    disabled_filters_.Erase(filter);
    forbidden_filters_.Erase(filter);
  } else {
    // Keep track of any filters that were enabled already.
    RewriteOptions::FilterSet already_enabled;
    already_enabled.Insert(filter);
    for (int i = 0; i < RewriteOptions::kEndOfFilters; ++i) {
      RewriteOptions::Filter filter = static_cast<RewriteOptions::Filter>(i);
      if (Enabled(filter)) {
        already_enabled.Insert(filter);
      }
    }

    SetRewriteLevel(RewriteOptions::kAllFilters);
    for (int i = 0; i < RewriteOptions::kEndOfFilters; ++i) {
      RewriteOptions::Filter filter = static_cast<RewriteOptions::Filter>(i);
      if (!already_enabled.IsSet(filter)) {
        DisableFilter(filter);
      }
    }
  }
}

void RewriteOptions::ForceEnableFilter(Filter filter) {
  DCHECK(!frozen_);

  // insert into set of enabled filters.
  modified_ |= enabled_filters_.Insert(filter);

  // remove from set of disabled filters.
  modified_ |= disabled_filters_.Erase(filter);

  // remove from set of forbidden filters.
  modified_ |= forbidden_filters_.Erase(filter);
}

void RewriteOptions::EnableExtendCacheFilters() {
  EnableFilter(kExtendCacheCss);
  EnableFilter(kExtendCacheImages);
  EnableFilter(kExtendCacheScripts);
  // Doesn't enable kExtendCachePdfs.
}

void RewriteOptions::DisableFilter(Filter filter) {
  DCHECK(!frozen_);
  modified_ |= disabled_filters_.Insert(filter);
}

void RewriteOptions::ForbidFilter(Filter filter) {
  DCHECK(!frozen_);
  modified_ |= forbidden_filters_.Insert(filter);
}

void RewriteOptions::EnableFilters(
    const RewriteOptions::FilterSet& filter_set) {
  modified_ |= enabled_filters_.Merge(filter_set);
}

void RewriteOptions::DisableFilters(
    const RewriteOptions::FilterSet& filter_set) {
  modified_ |= disabled_filters_.Merge(filter_set);
}

void RewriteOptions::ForbidFilters(
    const RewriteOptions::FilterSet& filter_set) {
  modified_ |= forbidden_filters_.Merge(filter_set);
}

void RewriteOptions::ClearFilters() {
  DCHECK(!frozen_);
  modified_ = true;
  enabled_filters_.clear();
  disabled_filters_.clear();
  // Forbidden filters are left alone: a forbid is the operator's limit, not a
  // filter choice, so resetting the filter choices (as an experiment arm
  // does) must not lift it.

  // Re-enable HtmlWriterFilter by default.
  EnableFilter(kHtmlWriterFilter);
}

bool RewriteOptions::AddCommaSeparatedListToFilterSetState(
    const StringPiece& filters, FilterSet* set, MessageHandler* handler,
    bool enabling) {
  DCHECK(!frozen_);
  size_t prev_set_size = set->size();
  bool ret = AddCommaSeparatedListToFilterSet(filters, set, handler, enabling);
  modified_ |= (set->size() != prev_set_size);
  return ret;
}

bool RewriteOptions::AddCommaSeparatedListToFilterSet(
    const StringPiece& filters, FilterSet* set, MessageHandler* handler,
    bool enabling) {
  StringPieceVector names;
  SplitStringPieceToVector(filters, ",", &names, true);
  bool ret = true;
  for (auto name : names) {
    ret &= AddByNameToFilterSet(name, set, handler, enabling);
  }
  return ret;
}

bool RewriteOptions::AdjustFiltersByCommaSeparatedList(
    const StringPiece& filters, MessageHandler* handler) {
  return AdjustFiltersByCommaSeparatedList(
      filters, false /* core_filters_only */, handler);
}

bool RewriteOptions::IsCoreFilter(Filter filter) {
  return IsInSet(kCoreFilterSet, std::size(kCoreFilterSet), filter);
}

bool RewriteOptions::AdjustFiltersByCommaSeparatedList(
    const StringPiece& filters, bool core_filters_only,
    MessageHandler* handler) {
  DCHECK(!frozen_);
  StringPieceVector names;
  SplitStringPieceToVector(filters, ",", &names, true);
  bool ret = true;
  size_t sets_size_sum_before =
      (enabled_filters_.size() + disabled_filters_.size());

  // Enables the named filter or filter group.  With 'core_filters_only', a
  // filter outside the core set is skipped: the name is still valid.
  auto enable_by_name = [this, core_filters_only, handler](StringPiece name) {
    if (!core_filters_only) {
      return AddByNameToFilterSet(name, &enabled_filters_, handler,
                                  true /* enabling */);
    }
    FilterSet named;
    bool valid =
        AddByNameToFilterSet(name, &named, handler, true /* enabling */);
    for (int i = 0; i < kEndOfFilters; ++i) {
      Filter filter = static_cast<Filter>(i);
      if (named.IsSet(filter) && IsCoreFilter(filter)) {
        enabled_filters_.Insert(filter);
      }
    }
    return valid;
  };

  // Default to false unless no filters are specified.
  // "PageSpeedFilters=" -> disable all filters.
  bool non_incremental = names.empty();
  for (auto& name : names) {
    StringPiece& option = name;
    TrimWhitespace(&option);
    if (!option.empty()) {
      if (option[0] == '-') {
        option.remove_prefix(1);
        ret &= AddByNameToFilterSet(name, &disabled_filters_, handler,
                                    false /* enabling */);
      } else if (option[0] == '+') {
        option.remove_prefix(1);
        ret &= enable_by_name(name);
      } else {
        // No prefix means: reset to pass-through mode prior to
        // applying any of the filters.  +a,-b,+c" will just add
        // a and c and remove b to current default config, but
        // "+a,-b,+c,d" will just run with filters a, c and d.
        ret &= enable_by_name(name);
        non_incremental = true;
      }
    }
  }

  if (non_incremental) {
    SetRewriteLevel(RewriteOptions::kPassThrough);
    DisableAllFiltersNotExplicitlyEnabled();
    modified_ = true;
  } else {
    // TODO(jmarantz): this modified_ computation for query-params doesn't
    // work as we'd like in RewriteQueryTest.NoChangesShouldNotModify.  See
    // a more detailed TODO there.
    size_t sets_size_sum_after =
        (enabled_filters_.size() + disabled_filters_.size());
    modified_ |= (sets_size_sum_before != sets_size_sum_after);
  }
  return ret;
}

namespace {

// Deprecation warnings for no-op filters fire once per filter name per
// process.  Server-level configuration is parsed once per process anyway,
// but .htaccess files and PageSpeedFilters query parameters are re-parsed on
// every request, and a warning per request would grow the error log and the
// message history in proportion to traffic.  ResetDeprecatedFilterWarnings()
// clears the latch when a configuration load completes, so a server-level
// deprecated filter warns once per load, not only once per process.
std::mutex* DeprecatedFilterWarningMutex() {
  static std::mutex* mutex = new std::mutex;
  return mutex;
}

std::set<RewriteOptions::Filter>* WarnedDeprecatedFilters() {
  static auto* warned = new std::set<RewriteOptions::Filter>;
  return warned;
}

// True the first time this filter is asked about in this process.
bool ShouldWarnDeprecatedFilter(RewriteOptions::Filter filter) {
  std::lock_guard<std::mutex> lock(*DeprecatedFilterWarningMutex());
  return WarnedDeprecatedFilters()->insert(filter).second;
}

// The deprecated filters whose names are still accepted, with the warning
// each gets when it is enabled.  The one list of them: the option parser
// warns from it and the offline config linter reports from it.
const struct {
  RewriteOptions::Filter filter;
  const char* note;
} kDeprecatedFilterNotes[] = {
    // The standalone "defer_iframe" filter was never wired up to anything:
    // DeferIframeFilter is an integral part of defer_javascript and
    // disable_javascript, and enabling it on its own only set a bit that
    // nothing read.
    {RewriteOptions::kDeferIframeDeprecated,
     "Filter 'defer_iframe' is deprecated and has no effect; iframe "
     "deferral is built into 'defer_javascript'."},
    {RewriteOptions::kDivStructureDeprecated,
     "Filter 'div_structure' is deprecated and has no effect."},
    {RewriteOptions::kExplicitCloseTagsDeprecated,
     "Filter 'explicit_close_tags' is deprecated and has no effect."},
    {RewriteOptions::kFlushSubresourcesDeprecated,
     "Filter 'flush_subresources' is deprecated and has no effect; "
     "the flush-early flow it fed was removed."},
    {RewriteOptions::kInsertGA,
     "Filter 'insert_ga' is deprecated and has no effect: it "
     "targeted Universal Analytics, which was discontinued in July "
     "2023. Use your own analytics snippet."},
    {RewriteOptions::kExperimentHttp2,
     "Filter 'experiment_http2' is deprecated and has no visible effect: "
     "it only collected dependency data that nothing uses. Remove it from "
     "your configuration."},
    {RewriteOptions::kInPlaceOptimizeForBrowser,
     "Filter 'in_place_optimize_for_browser' is deprecated and has "
     "no effect; image format negotiation at the original URL is "
     "controlled by the optimizer worker, not this filter."},
    {RewriteOptions::kLocalStorageCache,
     "Filter 'local_storage_cache' is deprecated and has no effect: "
     "it is retired, and no cookie or script is added to pages."},
    {RewriteOptions::kMobilize,
     "Filter 'mobilize' is deprecated and has no effect."},
    {RewriteOptions::kMobilizePrecomputeDeprecated,
     "Filter 'mobilize_precompute' is deprecated and has no "
     "effect."},
    {RewriteOptions::kSplitHtmlDeprecated,
     "Filter 'split_html' is deprecated and has no effect."},
    {RewriteOptions::kSplitHtmlHelperDeprecated,
     "Filter 'split_html_helper' is deprecated and has no effect."},
    // A Universal-Analytics-era filter.
    {RewriteOptions::kMakeGoogleAnalyticsAsyncDeprecated,
     "make_google_analytics_async is deprecated and is now a no-op: it "
     "rewrote the synchronous ga.js snippet, which Universal Analytics' "
     "shutdown made obsolete."},
};

}  // namespace

bool RewriteOptions::AddByNameToFilterSet(const StringPiece& option,
                                          FilterSet* set,
                                          MessageHandler* handler,
                                          bool enabling) {
  bool ret = true;
  Filter filter = LookupFilter(option);
  if (filter == kEndOfFilters) {
    // Handle a compound filter name.  This is much less common, so we don't
    // have any special infrastructure for it; just code.
    // WARNING: Be careful if you add things here; the filters you add
    // here will be invokable by outside people, so they better not crash
    // if that happens!
    if (option == "rewrite_images") {
      // Every filter here needs to be listed in kCoreFilterSet as well.
      // Note: the AVIF conversion filters (kConvertJpegToAvif,
      // kConvertToAvifLossless, kConvertToAvifAnimated, kRecompressAvif) are
      // deliberately NOT part of rewrite_images (or kCoreFilterSet) for their
      // 1.15 introduction: AVIF encoding is far more CPU-expensive than WebP,
      // so it is opt-in only — enable the individual filters explicitly.
      // Do not add them back here without an explicit cost-profile decision.
      set->Insert(kConvertGifToPng);
      set->Insert(kConvertJpegToProgressive);
      set->Insert(kConvertJpegToWebp);
      set->Insert(kConvertPngToJpeg);
      set->Insert(kConvertToWebpLossless);
      set->Insert(kInlineImages);
      set->Insert(kJpegSubsampling);
      set->Insert(kRecompressJpeg);
      set->Insert(kRecompressPng);
      set->Insert(kRecompressWebp);
      set->Insert(kResizeImages);
      set->Insert(kStripImageColorProfile);
      set->Insert(kStripImageMetaData);
    } else if (option == "recompress_images") {
      // Every filter here needs to be listed under "rewrite_images" as well.
      set->Insert(kConvertGifToPng);
      set->Insert(kConvertJpegToProgressive);
      set->Insert(kConvertJpegToWebp);
      set->Insert(kConvertPngToJpeg);
      set->Insert(kJpegSubsampling);
      set->Insert(kRecompressJpeg);
      set->Insert(kRecompressPng);
      set->Insert(kRecompressWebp);
      set->Insert(kStripImageColorProfile);
      set->Insert(kStripImageMetaData);
    } else if (option == "extend_cache") {
      // Every filter here needs to be listed in kCoreFilterSet as well.
      set->Insert(kExtendCacheCss);
      set->Insert(kExtendCacheImages);
      set->Insert(kExtendCacheScripts);
    } else if (option == "rewrite_javascript") {
      // Every filter here needs to be listed in kCoreFilterSet and
      // kOptimizeForBandwidthFilterSet.  Note that kRewriteJavascriptExternal
      // makes sense in OptimizeForBandwidth because we start rewriting
      // external JS files when we parse them in HTML, so that they are ready
      // in cache for the IPRO request, even though we will not mutate the
      // URLs in HTML.
      set->Insert(kRewriteJavascriptExternal);
      set->Insert(kRewriteJavascriptInline);
    } else if (option == "testing") {
      for (int i = 0, n = std::size(kTestFilterSet); i < n; ++i) {
        set->Insert(kTestFilterSet[i]);
      }
      for (int i = 0, n = std::size(kCoreFilterSet); i < n; ++i) {
        set->Insert(kCoreFilterSet[i]);
      }
    } else if (option == "core") {
      for (int i = 0, n = std::size(kCoreFilterSet); i < n; ++i) {
        set->Insert(kCoreFilterSet[i]);
      }
    } else {
      if (handler != nullptr) {
        // The name may come from a request: escape it so that it stays
        // within this one log message.
        handler->Message(kWarning, "Invalid filter name: %s",
                         CEscape(option).c_str());
      }
      ret = false;
    }
  } else {
    // Deprecated no-op filters: the names stay accepted for config
    // compatibility, but nothing reads the bits they set. Warn the operator
    // that they have no effect — but only when enabling: disabling or
    // forbidding is what the warning recommends, so those mentions stay
    // silent.
    if (enabling && handler != nullptr) {
      const char* note = DeprecatedFilterNote(filter);
      if (note != nullptr && ShouldWarnDeprecatedFilter(filter)) {
        handler->Message(kWarning, "%s", note);
      }
    }
    set->Insert(filter);
    // kResizeMobileImages requires kDelayImages.
    if (filter == kResizeMobileImages) {
      set->Insert(kDelayImages);
    }
  }
  return ret;
}

const char* RewriteOptions::DeprecatedFilterNote(Filter filter) {
  for (const auto& deprecated : kDeprecatedFilterNotes) {
    if (deprecated.filter == filter) {
      return deprecated.note;
    }
  }
  return nullptr;
}

// Forget which deprecated filters have already been warned about: the next
// configuration load (or the next test) starts from a clean latch.
void RewriteOptions::ResetDeprecatedFilterWarnings() {
  std::lock_guard<std::mutex> lock(*DeprecatedFilterWarningMutex());
  WarnedDeprecatedFilters()->clear();
}

bool RewriteOptions::AddCommaSeparatedListToOptionSet(
    const StringPiece& options, OptionSet* set, MessageHandler* handler) {
  StringPieceVector option_vector;
  bool ret = true;
  SplitStringPieceToVector(options, ",", &option_vector, true);
  for (auto option : option_vector) {
    StringPieceVector single_option_and_value;
    SplitStringPieceToVector(option, "=", &single_option_and_value, true);
    if (single_option_and_value.size() == 2) {
      set->insert(OptionStringPair(single_option_and_value[0].as_string(),
                                   single_option_and_value[1].as_string()));
    } else {
      ret = false;
    }
  }
  return ret;
}

RewriteOptions::Filter RewriteOptions::LookupFilterById(
    const StringPiece& filter_id) {
  GoogleString key(filter_id.data(), filter_id.size());

  FilterEnumToIdAndNameEntry entry;
  entry.filter_enum = kEndOfFilters;
  entry.filter_id = key.c_str();
  entry.filter_name = "";
  const FilterEnumToIdAndNameEntry** it = std::lower_bound(
      filter_id_to_enum_array_,
      filter_id_to_enum_array_ + std::size(filter_id_to_enum_array_), &entry,
      RewriteOptions::FilterEnumToIdAndNameEntryLessThanById);
  // We use lower_bound because it's O(log n) so relatively efficient. It
  // returns a pointer to the entry whose id is >= filter_id; if filter_id is
  // higher than all ids then 'it' will point past the end, otherwise we have
  // to check that the ids actually match.
  if (it == filter_id_to_enum_array_ + std::size(filter_id_to_enum_array_) ||
      filter_id != (*it)->filter_id) {
    return kEndOfFilters;
  }
  return (*it)->filter_enum;
}

const RewriteOptions::PropertyBase* RewriteOptions::LookupOptionById(
    StringPiece option_id) {
  const PropertyBase** end =
      option_id_to_property_array_ + all_properties_->size();
  const PropertyBase** it = std::lower_bound(option_id_to_property_array_, end,
                                             option_id, OptionIdCompare());
  // We use lower_bound because it's O(log n) so relatively efficient, but
  // we must double-check its result as it doesn't guarantee an exact match.
  // Note that std::binary_search provides an exact match but only a bool
  // result and not the actual object we were searching for.
  return ((it == end || option_id != (*it)->id()) ? nullptr : *it);
}

const RewriteOptions::PropertyBase* RewriteOptions::LookupOptionByName(
    StringPiece option_name) {
  // There are many options without a name, and it doesn't make sense to
  // find "the one" with an empty name, so short-circuit that early.
  if (option_name.empty()) {
    return nullptr;
  }
  PropertyNameMap::iterator end = option_name_to_property_map_->end(),
                            pos = option_name_to_property_map_->find(
                                GetEffectiveOptionName(option_name));
  return (pos == end ? nullptr : pos->second);
}

const StringPiece RewriteOptions::LookupOptionNameById(StringPiece option_id) {
  const PropertyBase* option = LookupOptionById(option_id);
  return (option == nullptr ? StringPiece() : option->option_name());
}

bool RewriteOptions::IsValidOptionName(StringPiece name) {
  return (LookupOptionByName(name) != nullptr);
}

bool RewriteOptions::IsDeprecatedOptionName(StringPiece option_name) {
  // If this ever becomes hot, we should make a proper index, rather than
  // using a Properties object to store these.
  for (int i = 0, n = deprecated_properties_->size(); i < n; ++i) {
    if (StringCaseEqual(option_name,
                        deprecated_properties_->property(i)->option_name())) {
      return true;
    }
  }
  return false;
}

bool RewriteOptions::ExperimentSpec::RemoveServerWideChoices() {
  const size_t size = filter_options_.size();
  for (auto it = filter_options_.begin(); it != filter_options_.end();) {
    it = IsServerWideChoice(it->first) ? filter_options_.erase(it) : ++it;
  }
  return filter_options_.size() != size;
}

bool RewriteOptions::IsServerWideChoice(StringPiece option_name) {
  return StringCaseEqual(option_name, kCacheFragment) ||
         StringCaseEqual(option_name, kDownstreamCachePurgeLocationPrefix) ||
         StringCaseEqual(option_name, kProxySuffix) ||
         StringCaseEqual(option_name, kRemoteConfigurationUrl);
}

bool RewriteOptions::SetOptionsFromName(const OptionSet& option_set,
                                        MessageHandler* handler) {
  bool ret = true;
  for (const auto& name_value : option_set) {
    // The set is the options= component of an ExperimentSpec, a
    // directory-scope directive (.htaccess, a location block, a remote
    // configuration line), so it may set only what a directory-scope
    // directive may set.
    GoogleString error_detail;
    OptionSettingResult result = SetOptionFromNameInternal(
        name_value.first, name_value.second, kDirectoryScope /* max_scope */,
        &error_detail);
    GoogleString msg;
    if (result == kOptionNameUnknown && !error_detail.empty()) {
      // Known option, wider scope: say so rather than "not found".
      msg = error_detail;
    } else {
      FormatSetOptionMessage(result, name_value.first, name_value.second,
                             error_detail, &msg);
    }
    if (result != kOptionOk) {
      handler->Message(kWarning, "Failed to set %s to %s (%s)",
                       name_value.first.c_str(), name_value.second.c_str(),
                       msg.c_str());
      ret = false;
    }
  }
  return ret;
}

RewriteOptions::OptionSettingResult RewriteOptions::SetOptionFromName(
    StringPiece name, StringPiece value, GoogleString* msg) {
  GoogleString error_detail;
  OptionSettingResult result = SetOptionFromNameInternal(
      name, value, RewriteOptions::kProcessScopeStrict /* max_scope*/,
      &error_detail);
  return FormatSetOptionMessage(result, name, value, error_detail, msg);
}

RewriteOptions::OptionSettingResult RewriteOptions::SetOptionFromName(
    StringPiece name, StringPiece value) {
  GoogleString error_detail;
  return SetOptionFromNameInternal(
      name, value, RewriteOptions::kProcessScopeStrict /* max_scope */,
      &error_detail);
}

RewriteOptions::OptionSettingResult RewriteOptions::SetOptionFromQuery(
    StringPiece name, StringPiece value) {
  GoogleString error_detail;
  return SetOptionFromNameInternal(
      name, value, RewriteOptions::kQueryScope /* max_scope */, &error_detail);
}

RewriteOptions::OptionSettingResult RewriteOptions::SetOptionFromRemoteConfig(
    StringPiece name, StringPiece value) {
  GoogleString error_detail;
  return SetOptionFromNameInternal(name, value, RewriteOptions::kDirectoryScope,
                                   &error_detail);
}

RewriteOptions::OptionSettingResult RewriteOptions::SetOptionFromUrlSegment(
    StringPiece name, StringPiece value) {
  GoogleString error_detail;
  return SetOptionFromNameInternal(name, value, RewriteOptions::kDirectoryScope,
                                   &error_detail);
}

RewriteOptions::OptionSettingResult RewriteOptions::FormatSetOptionMessage(
    OptionSettingResult result, StringPiece name, StringPiece value,
    StringPiece error_detail, GoogleString* msg) {
  if (!IsValidOptionName(name)) {
    // Not a mapped option.
    absl::StrAppendFormat(msg, "Option %s not mapped.",
                          name.as_string().c_str());
    return kOptionNameUnknown;
  }
  switch (result) {
    case kOptionNameUnknown:
      absl::StrAppendFormat(msg, "Option %s not found.",
                            name.as_string().c_str());
      break;
    case kOptionValueInvalid:
      absl::StrAppendFormat(msg, "Cannot set option %s to %s. %s",
                            name.as_string().c_str(), value.as_string().c_str(),
                            error_detail.as_string().c_str());
      break;
    default:
      break;
  }
  return result;
}

namespace {

// Config-parity: directives that require markdown RENDERING. These are
// 2.0-only (1.1 has no headless browser). 1.1 rejects them at config-parse time
// with a helpful message rather than silently ignoring them, so a config that
// is shared with — or ported from — 2.0 fails loudly on all four 1.1 ports
// identically. The set tracks 2.0's render layer; extend it as 2.0 names render
// directives (the names below are anticipated, pending 2.0 alignment).
const char* const kRenderOnlyDirectiveNames[] = {
    "AgentMarkdownRender",
    "AgentRenderTimeout",
    "AgentRenderAllowHosts",
};

bool IsRenderOnlyDirectiveName(StringPiece name) {
  for (const char* d : kRenderOnlyDirectiveNames) {
    if (StringCaseEqual(name, d)) {
      return true;
    }
  }
  return false;
}

}  // namespace

namespace {

// When the parser warns about a deprecated option.
enum class DeprecatedWhen {
  kWhenSet,         // whenever it is set, before its value is parsed
  kWhenAccepted,    // once its value has been accepted
  kByDomainLawyer,  // warned by the domain lawyer when the mapping is added
};

// The retired options that are still registered so that an existing
// configuration keeps loading, with the warning each gets: the one list of
// them.  The option parser warns from it and the offline config linter
// reports from it.  The message is "'<name>'" followed by the note.
const struct {
  const char* name;
  DeprecatedWhen when;
  const char* note;
} kDeprecatedOptionNotes[] = {
    {RewriteOptions::kAllowVaryOn, DeprecatedWhen::kWhenSet,
     " is deprecated and ignored: in-place optimization no longer produces "
     "browser-dependent output, so it never emits a Vary header.  Please "
     "remove it from your configuration."},
    {RewriteOptions::kPrivateNotVaryForIE, DeprecatedWhen::kWhenSet,
     " is deprecated and ignored: in-place optimization no longer produces "
     "browser-dependent output, so it never emits a Vary header.  Please "
     "remove it from your configuration."},
    {RewriteOptions::kAnalyticsID, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: it only configured the insert_ga filter, "
     "which no longer has any effect. Remove the directive."},
    {RewriteOptions::kLogMobilizationSamples, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: the mobilize filter it served has been "
     "removed. Remove the directive."},
    {RewriteOptions::kUseAnalyticsJs, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: it only configured the insert_ga filter, "
     "which no longer has any effect. Remove the directive."},
    {RewriteOptions::kContentExperimentID, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: it only configured the insert_ga filter, "
     "which no longer has any effect. Remove the directive."},
    {RewriteOptions::kContentExperimentVariantID, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: it only configured the insert_ga filter, "
     "which no longer has any effect. Remove the directive."},
    {RewriteOptions::kIncreaseSpeedTracking, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: it only configured the insert_ga filter, "
     "which no longer has any effect. Remove the directive."},
    // Either value warns: with the legacy minifier gone, 'on' is as
    // meaningless as 'off'.
    {RewriteOptions::kUseExperimentalJsMinifier, DeprecatedWhen::kWhenAccepted,
     ": the legacy JavaScript minifier has been removed; the option is "
     "deprecated and ignored. Remove the directive."},
    {RewriteOptions::kExperimentVariable, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: it only configured the insert_ga filter, "
     "which no longer has any effect. Remove the directive."},
    {RewriteOptions::kDomainShardCount, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: nothing reads it any more. Remove the "
     "directive."},
    {RewriteOptions::kExperimentSlot, DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: nothing reads it any more. Remove the "
     "directive."},
    {RewriteOptions::kFinderPropertiesCacheRefreshTimeMs,
     DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: nothing reads it any more. Remove the "
     "directive."},
    {RewriteOptions::kNonCacheablesForCachePartialHtml,
     DeprecatedWhen::kWhenAccepted,
     " is deprecated and ignored: nothing reads it any more. Remove the "
     "directive."},
    // Still honored, not ignored.  The warning names the mapping, so
    // DomainLawyer::AddShard logs it (deduped per mapping) from
    // DomainLawyer::ShardDeprecationMessage; the entry is here so the
    // offline config linter reports it by its rule id.
    {RewriteOptions::kShardDomain, DeprecatedWhen::kByDomainLawyer, ""},
};

void WarnDeprecatedOption(StringPiece name, DeprecatedWhen when,
                          MessageHandler* handler) {
  if (handler == nullptr) {
    return;
  }
  for (const auto& deprecated : kDeprecatedOptionNotes) {
    if (deprecated.when == when && StringCaseEqual(name, deprecated.name)) {
      handler->Message(kWarning, "'%s'%s", name.as_string().c_str(),
                       deprecated.note);
      return;
    }
  }
}

}  // namespace

const std::vector<RewriteOptions::RemovedOption>&
RewriteOptions::RemovedOptions() {
  static const std::vector<RemovedOption>* removed =
      new std::vector<RemovedOption>{};
  return *removed;
}

bool RewriteOptions::DeprecatedOptionMessage(StringPiece name, StringPiece arg1,
                                             StringPiece arg2,
                                             GoogleString* message) {
  for (const auto& deprecated : kDeprecatedOptionNotes) {
    if (deprecated.when == DeprecatedWhen::kByDomainLawyer &&
        StringCaseEqual(name, deprecated.name)) {
      // ShardDomain with an empty list is the documented way to switch
      // sharding off: nothing is sharded, nothing is warned.
      if (arg2.empty()) {
        return false;
      }
      *message = DomainLawyer::ShardDeprecationMessage(arg1, arg2);
      return true;
    }
  }
  return false;
}

bool RewriteOptions::DeprecatedOptionMessage(StringPiece name,
                                             GoogleString* message) {
  for (const auto& deprecated : kDeprecatedOptionNotes) {
    if (deprecated.when != DeprecatedWhen::kByDomainLawyer &&
        StringCaseEqual(name, deprecated.name)) {
      *message = StrCat("'", name, "'", deprecated.note);
      return true;
    }
  }
  return false;
}

namespace {
std::atomic<RewriteOptions::DaemonHtmlIgnoreCookieCheck>
    daemon_html_ignore_cookie_check{nullptr};
}  // namespace

void RewriteOptions::SetDaemonHtmlIgnoreCookieCheck(
    DaemonHtmlIgnoreCookieCheck check) {
  daemon_html_ignore_cookie_check.store(check, std::memory_order_release);
}

void RewriteOptions::RefuseDaemonHtmlCachePolicy(StringPiece line,
                                                 StringPiece reason) {
  if (!daemon_html_cache_policy_refused_.value().empty()) return;
  set_option(StrCat(line, ": ", reason), &daemon_html_cache_policy_refused_);
}

bool RewriteOptions::AddDaemonHtmlCachePolicy(StringPiece pattern,
                                              StringPiece keys,
                                              GoogleString* msg) {
  const GoogleString line = StrCat(pattern, " ", keys);
  // Each line adds a rule; the first line of a scope replaces the inherited
  // list, as DaemonHtmlCacheIgnoreCookie does.
  const GoogleString rules = daemon_html_cache_policy_.was_set()
                                 ? daemon_html_cache_policy_.value()
                                 : GoogleString();
  GoogleString reason;
  DaemonHtmlPathRule rule;
  if (DaemonHtmlPathRuleCount(rules) >= DaemonHtmlPathRule::kMaxRules) {
    reason =
        StrCat("at most ",
               IntegerToString(static_cast<int>(DaemonHtmlPathRule::kMaxRules)),
               " rules per server or virtual host");
  } else if (!ParseDaemonHtmlPathRule(pattern, keys, &rule, &reason)) {
    // The reason is set.
  } else {
    set_option(
        StrCat(rules, rules.empty() ? "" : " ", rule.pattern, " ", rule.keys),
        &daemon_html_cache_policy_);
    return true;
  }
  RefuseDaemonHtmlCachePolicy(line, reason);
  *msg = StrCat(kDaemonHtmlCachePolicy, " ", line, ": ", reason);
  return false;
}

bool RewriteOptions::IsValidDaemonHtmlCacheIgnoreCookie(StringPiece value) {
  if (value.empty()) return false;
  if (value.ends_with("*")) value.remove_suffix(1);
  // An RFC 6265 cookie name: a token.  A '*' may only end a prefix.
  for (char c : value) {
    if (c <= ' ' || c >= 0x7f) return false;
    if (StringPiece("()<>@,;:\\\"/[]?={}*").find(c) != StringPiece::npos) {
      return false;
    }
  }
  return true;
}

RewriteOptions::OptionSettingResult RewriteOptions::ParseAndSetOptionFromName1(
    StringPiece name, StringPiece arg, GoogleString* msg,
    MessageHandler* handler) {
  // Retired directives are still registered so that an existing configuration
  // file keeps loading, but tell the operator they now do nothing.
  WarnDeprecatedOption(name, DeprecatedWhen::kWhenSet, handler);
  // Parse and set with the equvalent of "query = false".
  return ParseAndSetOptionFromNameWithScope(
      name, arg, RewriteOptions::kProcessScopeStrict, msg, handler);
}

RewriteOptions::OptionSettingResult
RewriteOptions::ParseAndSetOptionFromNameWithScope(
    StringPiece name, StringPiece arg, RewriteOptions::OptionScope max_scope,
    GoogleString* msg, MessageHandler* handler) {
  GoogleString error_detail;
  OptionSettingResult result =
      SetOptionFromNameInternal(name, arg, max_scope, &error_detail);
  if (result != RewriteOptions::kOptionNameUnknown) {
    if (result == RewriteOptions::kOptionOk) {
      WarnDeprecatedOption(name, DeprecatedWhen::kWhenAccepted, handler);
    }
    return FormatSetOptionMessage(result, name, arg, error_detail, msg);
  }

  // Assume all goes well; if not, set result accordingly.
  result = RewriteOptions::kOptionOk;
  NullMessageHandler null_handler;

  // Avoid adding more options like this.  All new options should be set via
  // RewriteOptions::AddProperty.  If you have to add one here, also add it to
  // compile_scripts in ngx_rewrite_options.cc.
  // TODO(matterbury): use a hash map for faster lookup/switching.
  if (StringCaseEqual(name, kAllow)) {
    Allow(arg);
  } else if (StringCaseEqual(name, kDisableFilters)) {
    if (!DisableFiltersByCommaSeparatedList(arg, handler)) {
      *msg = "Failed to disable some filters.";
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kDisallow)) {
    Disallow(arg);
  } else if (StringCaseEqual(name, kDomain)) {
    WriteableDomainLawyer()->AddDomain(arg, handler);
  } else if (StringCaseEqual(name, kProxySuffix)) {
    WriteableDomainLawyer()->set_proxy_suffix(arg.as_string());
  } else if (StringCaseEqual(name, kDownstreamCachePurgeLocationPrefix)) {
    GoogleUrl gurl(arg);
    if (gurl.IsWebValid()) {
      // The host:port location where purge requests are to be sent should
      // be made "known" to the DomainLawyer so that when the
      // LoopbackRouteFetcher tries to send the request, it does not consider
      // this an invalid domain.
      WriteableDomainLawyer()->AddKnownDomain(gurl.HostAndPort(), handler);
      set_downstream_cache_purge_location_prefix(arg);
    } else {
      *msg = "Downstream cache purge location prefix is invalid.";
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kEnableFilters)) {
    if (!EnableFiltersByCommaSeparatedList(arg, handler)) {
      *msg = "Failed to enable some filters.";
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kExperimentVariable)) {
    int slot;
    if (!StringToInt(arg, &slot) || slot < 1 || slot > 5) {
      *msg = "must be an integer between 1 and 5";
      result = RewriteOptions::kOptionValueInvalid;
    } else {
      set_experiment_ga_slot(slot);
      WarnDeprecatedOption(name, DeprecatedWhen::kWhenAccepted, handler);
    }
  } else if (StringCaseEqual(name, kExperimentSpec) &&
             max_scope < kServerScope &&
             ExperimentSpec(arg, this, &null_handler)
                 .has_alternate_origin_domains()) {
    // alternate_origin_domain= changes where resources are fetched from, like
    // MapOriginDomain, so a directory-level source (an .htaccess file, a
    // remote configuration line) may not set it.
    *msg = "alternate_origin_domain is not allowed at directory scope";
    result = RewriteOptions::kOptionValueInvalid;
  } else if (StringCaseEqual(name, kExperimentSpec)) {
    ExperimentSpec* spec = AddExperimentSpec(arg, handler);
    if (spec == nullptr) {
      *msg = "not a valid experiment spec";
      result = RewriteOptions::kOptionValueInvalid;
    } else {
      // To test the validity of options in the experiment spec we have to apply
      // them to a RewriteOptions.  Try to apply them now, so if there are
      // configuration errors we can report them early instead of on each
      // request.
      std::unique_ptr<RewriteOptions> clone(Clone());
      if (!clone->SetOptionsFromName(spec->filter_options(), handler)) {
        *msg = "experiment spec has invalid options= component";
        result = RewriteOptions::kOptionValueInvalid;
      } else if (max_scope < kServerScope && spec->RemoveServerWideChoices()) {
        // Accepted, so that a configuration that has it keeps working.
        *msg =
            "options= names an option that has no effect in an experiment at "
            "directory scope; it belongs in the server configuration";
      }
    }
  } else if (StringCaseEqual(name, kForbidFilters)) {
    if (!ForbidFiltersByCommaSeparatedList(arg, handler)) {
      *msg = "Failed to forbid some filters.";
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kRetainComment)) {
    RetainComment(arg);
  } else if (StringCaseEqual(name, kBlockingRewriteRefererUrls)) {
    EnableBlockingRewriteForRefererUrlPattern(arg);
  } else if (StringCaseEqual(name, kPermitIdsForCssCombining)) {
    AddCssCombiningWildcard(arg);
  } else if (IsRenderOnlyDirectiveName(name)) {
    // Config-parity: render-only directives are 2.0-only. Reject loudly
    // so a shared/ported config fails at parse time instead of silently no-op.
    *msg = StrCat("Directive '", name,
                  "' requires markdown rendering, which is unavailable in "
                  "mod_pagespeed (no headless browser). Use the optimizer "
                  "worker.");
    result = RewriteOptions::kOptionValueInvalid;
  } else {
    result = RewriteOptions::kOptionNameUnknown;
  }
  return result;
}

RewriteOptions::OptionSettingResult RewriteOptions::ParseAndSetOptionFromName2(
    StringPiece name, StringPiece arg1, StringPiece arg2, GoogleString* msg,
    MessageHandler* handler) {
  // Assume all goes well; if not, set result accordingly.
  OptionSettingResult result = RewriteOptions::kOptionOk;

  // TODO(matterbury): use a hash map for faster lookup/switching.
  if (StringCaseEqual(name, kAddResourceHeader)) {
    if (!ValidateAndAddResourceHeader(arg1, arg2, msg)) {
      return RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kCustomFetchHeader)) {
    AddCustomFetchHeader(arg1, arg2);
  } else if (StringCaseEqual(name, kRulePackTrustKey)) {
    if (!AddRulePackTrustKey(arg1, arg2, msg)) {
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kDaemonHtmlCachePolicy)) {
    if (!AddDaemonHtmlCachePolicy(arg1, arg2, msg)) {
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kLoadFromFile)) {
    file_load_policy()->Associate(arg1, arg2);
  } else if (StringCaseEqual(name, kLoadFromFileMatch)) {
    if (!file_load_policy()->AssociateRegexp(arg1, arg2, msg)) {
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kLoadFromFileRule) ||
             StringCaseEqual(name, kLoadFromFileRuleMatch)) {
    bool is_regexp = StringCaseEqual(name, kLoadFromFileRuleMatch);
    bool allow;
    if (StringCaseEqual(arg1, "Allow")) {
      allow = true;
    } else if (StringCaseEqual(arg1, "Disallow")) {
      allow = false;
    } else {
      *msg = "Argument 1 must be either 'Allow' or 'Disallow'";
      return RewriteOptions::kOptionValueInvalid;
    }
    if (!file_load_policy()->AddRule(arg2.as_string(), is_regexp, allow, msg)) {
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kMapOriginDomain)) {
    WriteableDomainLawyer()->AddOriginDomainMapping(arg1, arg2, "", handler);
  } else if (StringCaseEqual(name, kMapProxyDomain)) {
    WriteableDomainLawyer()->AddProxyDomainMapping(arg1, arg2, "", handler);
  } else if (StringCaseEqual(name, kMapRewriteDomain)) {
    WriteableDomainLawyer()->AddRewriteDomainMapping(arg1, arg2, handler);
  } else if (StringCaseEqual(name, kShardDomain)) {
    if (!arg2.empty()) {
      // We allow people to put:
      //   pagespeed ShardDomain domain_to_shard "";
      // because we want people to be able to use script variables in nginx to
      // disable domain sharding with spdy/http2.
      // See pagespeed/module/https_support#h2_configuration_nginx
      WriteableDomainLawyer()->AddShard(arg1, arg2, handler);
    }
  } else {
    result = RewriteOptions::kOptionNameUnknown;
  }
  return result;
}

RewriteOptions::OptionSettingResult RewriteOptions::ParseAndSetOptionFromName3(
    StringPiece name, StringPiece arg1, StringPiece arg2, StringPiece arg3,
    GoogleString* msg, MessageHandler* handler) {
  // Assume all goes well; if not, set result accordingly.
  OptionSettingResult result = RewriteOptions::kOptionOk;
  if (StringCaseEqual(name, kUrlValuedAttribute)) {
    // Examples:
    //   UrlValuedAttribute span src Hyperlink
    //     - <span src=...> indicates a hyperlink
    //   UrlValuedAttribute hr imgsrc Image
    //     - <hr image=...> indicates an image resource
    semantic_type::Category category;
    if (!semantic_type::ParseCategory(arg3, &category)) {
      *msg = StrCat("Invalid resource category: ", arg3);
      result = RewriteOptions::kOptionValueInvalid;
    } else {
      AddUrlValuedAttribute(arg1, arg2, category);
    }
  } else if (StringCaseEqual(name, kDaemonHtmlCachePolicy)) {
    // An unquoted key list with a space in it: one spelling only.
    const GoogleString line = StrCat(arg1, " ", arg2, " ", arg3);
    const GoogleString reason =
        "separate keys with commas and no spaces, for example "
        "default-max-age=600,grace=86400";
    RefuseDaemonHtmlCachePolicy(line, reason);
    *msg = StrCat(kDaemonHtmlCachePolicy, ": ", reason);
    result = RewriteOptions::kOptionValueInvalid;
  } else if (StringCaseEqual(name, kLibrary)) {
    // Library bytes md5 canonical_url
    // Examples:
    //   Library 43567 5giEj_jl-Ag5G8 http://www.example.com/url.js
    int64 bytes;
    if (!StringToInt64(arg1, &bytes) || bytes < 0) {
      *msg = "Library size must be a positive 64-bit integer";
      result = RewriteOptions::kOptionValueInvalid;
    } else if (!RegisterLibrary(bytes, arg2, arg3)) {
      *msg = StrCat("Format is size md5 url; bad md5 ", arg2, " or URL ", arg3);
      result = RewriteOptions::kOptionValueInvalid;
    }
  } else if (StringCaseEqual(name, kMapOriginDomain)) {
    WriteableDomainLawyer()->AddOriginDomainMapping(arg1, arg2, arg3, handler);
  } else if (StringCaseEqual(name, kMapProxyDomain)) {
    WriteableDomainLawyer()->AddProxyDomainMapping(arg1, arg2, arg3, handler);
  } else {
    result = RewriteOptions::kOptionNameUnknown;
  }
  return result;
}

StringPiece RewriteOptions::GetEffectiveOptionName(StringPiece name) {
  StringPiece effective_name = name;
  const RenamedOptionMap* end =
      kRenamedOptionNameData + std::size(kRenamedOptionNameData);
  const RenamedOptionMap* entry = std::lower_bound(
      kRenamedOptionNameData, end, name, &RenamedOptionMap::LessThan);
  if ((entry != end) && StringCaseEqual(name, entry->deprecated_option_name)) {
    effective_name = entry->new_option_name;
  }
  return effective_name;
}

RewriteOptions::OptionSettingResult RewriteOptions::SetOptionFromNameInternal(
    StringPiece name, StringPiece value, RewriteOptions::OptionScope max_scope,
    GoogleString* error_detail) {
  if (!IsValidOptionName(name)) {
    return kOptionNameUnknown;
  }
  StringPiece effective_name = GetEffectiveOptionName(name);
  OptionBaseVector::iterator it =
      std::lower_bound(all_options_.begin(), all_options_.end(), effective_name,
                       RewriteOptions::OptionNameLessThanArg);
  if (it != all_options_.end()) {
    OptionBase* option = *it;
    if (StringCaseEqual(effective_name, option->option_name())) {
      if (option->scope() > max_scope) {
        StrAppend(error_detail, "Option ", name,
                  " cannot be set. Maximum allowed scope is ",
                  ScopeEnumToString(max_scope));
        return kOptionNameUnknown;
      } else if (option == &rule_pack_file_) {
        return AddRulePackFile(value, error_detail) ? kOptionOk
                                                    : kOptionValueInvalid;
      } else if (option == &daemon_html_cache_max_age_) {
        int64 seconds = 0;
        if (!StringToInt64(value, &seconds) || seconds < 0 ||
            seconds > kDaemonHtmlCacheMaxAgeLimitS) {
          StrAppend(error_detail, kDaemonHtmlCacheMaxAge,
                    " takes a number of seconds from 0 to ",
                    Integer64ToString(kDaemonHtmlCacheMaxAgeLimitS));
          return kOptionValueInvalid;
        }
        set_option(seconds, &daemon_html_cache_max_age_);
        return kOptionOk;
      } else if (option == &daemon_html_cache_agent_default_max_age_) {
        int64 seconds = 0;
        if (!StringToInt64(value, &seconds) || seconds < 0 ||
            seconds > kDaemonHtmlCacheMaxAgeLimitS) {
          StrAppend(error_detail, kDaemonHtmlCacheAgentDefaultMaxAge,
                    " takes a number of seconds from 0 to ",
                    Integer64ToString(kDaemonHtmlCacheMaxAgeLimitS));
          return kOptionValueInvalid;
        }
        set_option(seconds, &daemon_html_cache_agent_default_max_age_);
        return kOptionOk;
      } else if (option == &daemon_html_cache_grace_) {
        // Auto (-1) is the default only: a line names a number of seconds.
        int64 seconds = 0;
        if (!StringToInt64(value, &seconds) || seconds < 0 ||
            seconds > kDaemonHtmlCacheMaxAgeLimitS) {
          StrAppend(error_detail, kDaemonHtmlCacheGrace,
                    " takes a number of seconds from 0 to ",
                    Integer64ToString(kDaemonHtmlCacheMaxAgeLimitS));
          return kOptionValueInvalid;
        }
        set_option(seconds, &daemon_html_cache_grace_);
        return kOptionOk;
      } else if (option == &daemon_html_cache_policy_) {
        // A rule is two arguments (ParseAndSetOptionFromName2).
        const GoogleString reason =
            StrCat("takes a path pattern and a key list, for example ",
                   kDaemonHtmlCachePolicy, " /cart* off");
        RefuseDaemonHtmlCachePolicy(value, reason);
        StrAppend(error_detail, kDaemonHtmlCachePolicy, " ", reason);
        return kOptionValueInvalid;
      } else if (option == &daemon_html_cache_ignore_cookie_) {
        if (!IsValidDaemonHtmlCacheIgnoreCookie(value)) {
          StrAppend(error_detail, kDaemonHtmlCacheIgnoreCookie,
                    " takes one cookie name, or a prefix ending in *");
          return kOptionValueInvalid;
        }
        // The optimizer library's guard, when the server can reach it: an
        // addition that would ignore a session cookie never loads.
        const DaemonHtmlIgnoreCookieCheck check =
            daemon_html_ignore_cookie_check.load(std::memory_order_acquire);
        GoogleString refused;
        if (check != nullptr && !check(value, &refused)) {
          StrAppend(error_detail, refused);
          return kOptionValueInvalid;
        }
        // Repeatable: each line adds a name, once.  The first line of a
        // scope replaces the inherited list, as with RulePackFile.
        GoogleString names = daemon_html_cache_ignore_cookie_.was_set()
                                 ? daemon_html_cache_ignore_cookie_.value()
                                 : GoogleString();
        StringPieceVector existing;
        SplitStringPieceToVector(names, " ", &existing, true);
        for (StringPiece listed : existing) {
          if (listed == value) {
            set_option(names, &daemon_html_cache_ignore_cookie_);
            return kOptionOk;
          }
        }
        if (!names.empty()) names += " ";
        StrAppend(&names, value);
        set_option(names, &daemon_html_cache_ignore_cookie_);
        return kOptionOk;
      } else if (!option->SetFromString(value, error_detail)) {
        return kOptionValueInvalid;
      } else {
        return kOptionOk;
      }
    }
  }
  return kOptionNameUnknown;
}

bool RewriteOptions::OptionValue(StringPiece name, const char** id,
                                 bool* was_set, GoogleString* value) const {
  OptionBaseVector::const_iterator it =
      std::lower_bound(all_options_.begin(), all_options_.end(), name,
                       RewriteOptions::OptionNameLessThanArg);
  if (it != all_options_.end()) {
    OptionBase* option = *it;
    if (StringCaseEqual(name, option->option_name())) {
      *value = option->ToString();
      *id = option->id();
      *was_set = option->was_set();
      return true;
    }
  }
  return false;
}

bool RewriteOptions::OptionDefault(StringPiece name,
                                   GoogleString* value) const {
  OptionBaseVector::const_iterator it =
      std::lower_bound(all_options_.begin(), all_options_.end(), name,
                       RewriteOptions::OptionNameLessThanArg);
  if (it == all_options_.end() ||
      !StringCaseEqual(name, (*it)->option_name())) {
    return false;
  }
  *value = (*it)->DefaultToString();
  return true;
}

bool RewriteOptions::SetOptionFromNameAndLog(StringPiece name,
                                             StringPiece value,
                                             MessageHandler* handler) {
  GoogleString msg;
  OptionSettingResult result = SetOptionFromName(name, value, &msg);
  if (result == kOptionOk) {
    return true;
  } else {
    handler->MessageS(kWarning, msg);
    return false;
  }
}

bool RewriteOptions::ParseFromString(StringPiece value_string, bool* value) {
  // How are bools passed in the string?  I am assuming "true"/"false" or
  // "on"/"off".
  if (StringCaseEqual(value_string, "true") ||
      StringCaseEqual(value_string, "on")) {
    *value = true;
  } else if (StringCaseEqual(value_string, "false") ||
             StringCaseEqual(value_string, "off")) {
    *value = false;
  } else {
    // value_string is not "true"/"false" or "on"/"off".  Return a parse
    // error.
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     EnabledEnum* value) {
  bool bool_value;
  if (ParseFromString(value_string, &bool_value)) {
    *value = bool_value ? kEnabledOn : kEnabledOff;
  } else if (StringCaseEqual(value_string, "unplugged")) {
    *value = kEnabledUnplugged;
  } else if (StringCaseEqual(value_string, "standby")) {
    *value = kEnabledStandby;
  } else {
    // value_string is not "true"/"false" or "on"/"off"/"unplugged".
    // Return a parse error.
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     LazyloadImagesMode* value) {
  if (StringCaseEqual(value_string, "auto")) {
    *value = kLazyloadImagesModeAuto;
  } else if (StringCaseEqual(value_string, "native")) {
    *value = kLazyloadImagesModeNative;
  } else if (StringCaseEqual(value_string, "js")) {
    *value = kLazyloadImagesModeJs;
  } else {
    // value_string is not one of "auto"/"native"/"js". Return a parse error.
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     DaemonHtmlCacheMode* value) {
  if (StringCaseEqual(value_string, "off")) {
    *value = kDaemonHtmlCacheOff;
  } else if (StringCaseEqual(value_string, "report-only")) {
    *value = kDaemonHtmlCacheReportOnly;
  } else if (StringCaseEqual(value_string, "serve-variants")) {
    *value = kDaemonHtmlCacheServeVariants;
  } else if (StringCaseEqual(value_string, "serve-cached-html")) {
    *value = kDaemonHtmlCacheServeCachedHtml;
  } else {
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     DaemonHtmlCacheServeScope* value) {
  if (StringCaseEqual(value_string, "agents")) {
    *value = kDaemonHtmlCacheServeScopeAgents;
  } else if (StringCaseEqual(value_string, "all")) {
    *value = kDaemonHtmlCacheServeScopeAll;
  } else {
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     DaemonHtmlCacheCredentialed* value) {
  if (StringCaseEqual(value_string, "anonymous-only")) {
    *value = kDaemonHtmlCacheCredentialedAnonymousOnly;
  } else if (StringCaseEqual(value_string, "explicit-public")) {
    *value = kDaemonHtmlCacheCredentialedExplicitPublic;
  } else {
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     RulePackMode* value) {
  if (StringCaseEqual(value_string, "report")) {
    *value = kRulePackModeReport;
  } else if (StringCaseEqual(value_string, "enforce")) {
    *value = kRulePackModeEnforce;
  } else {
    // Anything else is a configuration error, so that a misspelled
    // "enforce" cannot silently mean report (or the reverse).
    return false;
  }
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     ResponsiveDensities* value) {
  // Temp vector so that we don't return any densities if there's an error.
  std::vector<double> ret;
  StringPieceVector density_strs;
  // Ignores empty strings.
  SplitStringUsingSubstr(value_string, ",", &density_strs);
  if (density_strs.size() == 0) {
    // TODO(sligocki): Return error_message instead of directly logging message.
    LOG(ERROR) << "ResponsiveImageDensities: Must not be empty list.";
    return false;
  }
  for (auto density_str : density_strs) {
    double density;
    if (!ParseFromString(density_str, &density)) {
      LOG(ERROR) << "ResponsiveImageDensities: Cannot parse number: "
                 << density_str;
      return false;
    } else if (density <= 0) {
      LOG(ERROR) << "ResponsiveImageDensities: Must be > 0. Invalid number: "
                 << density_str;
      return false;
    } else {  // Valid
      ret.push_back(density);
    }
  }
  value->swap(ret);
  std::sort(value->begin(), value->end());
  return true;
}

bool RewriteOptions::ParseFromString(StringPiece value_string,
                                     protobuf::MessageLite* proto) {
  return ParseProtoFromStringPiece(value_string, proto);
}

bool RewriteOptions::Enabled(Filter filter) const {
  // Enforce a hierarchy of configuration precedence:
  // a. Explicit forbid is permanent all the way down the hierarchy and
  //    cannot be overridden
  // b. "lower level" configs (vhost, query-params, subdirectories) override
  //    higher level -- this takes place in Merge.
  // c. explicit filter setting overrides preserve
  // d. preserve overrides rewrite-level
  //
  // TODO(jmarantz): add doc explaining this.

  // Explicitly disabled filters always lose, independent of level & preserve.
  if (disabled_filters_.IsSet(filter) || forbidden_filters_.IsSet(filter)) {
    return false;
  }

  // Explicitly enabled filters always win, independent of preserve.
  if (enabled_filters_.IsSet(filter)) {
    return true;
  }

  FilterProperties properties = filter_properties[filter];
  if (css_preserve_urls() && properties.preserve_css_urls) {
    return false;
  }
  if (js_preserve_urls() && properties.preserve_js_urls) {
    return false;
  }
  if (image_preserve_urls() && properties.preserve_image_urls) {
    return false;
  }

  switch (level_.value()) {
    case kTestingCoreFilters:
      if (properties.level_test) {
        return true;
      }
      FALLTHROUGH_INTENDED;
    case kCoreFilters:
      if (properties.level_core) {
        return true;
      }
      break;
    case kOptimizeForBandwidth:
      if (properties.level_optimize_for_bandwidth) {
        return true;
      }
      break;
    case kMobilizeFilters:
      if (properties.level_mobilize) {
        return true;
      }
      break;
    case kAllFilters:
      if (!properties.level_dangerous) {
        return true;
      }
      break;
    case kPassThrough:
      break;
  }
  return false;
}

bool RewriteOptions::Forbidden(Filter filter) const {
  return (forbidden_filters_.IsSet(filter) ||
          (forbid_all_disabled_filters() && disabled_filters_.IsSet(filter)));
}

namespace {

// Rewritten-resource URLs carry the compound filter ids "ce"
// (RewriteOptions::kCacheExtenderId, shared by all cache-extension filters)
// and "ic" (RewriteOptions::kImageCompressionId, shared by the
// image-optimization filters).  These ids deliberately have no entry in the
// filter id table, so LookupFilterById resolves them to kEndOfFilters.  A
// compound id counts as forbidden only when every filter that can produce
// its URLs is forbidden: the URL namespace carries no per-subtype
// information, so forbidding a single subtype cannot revoke just that
// subtype's URLs without also breaking the still-allowed subtypes.
// Generation of new URLs stops immediately via the per-filter Enabled()
// checks regardless.
const RewriteOptions::Filter kCacheExtenderIdFilters[] = {
    RewriteOptions::kExtendCacheCss, RewriteOptions::kExtendCacheImages,
    RewriteOptions::kExtendCachePdfs, RewriteOptions::kExtendCacheScripts};

// Must stay in sync with ImageRewriteFilter::kRelatedFilters.
const RewriteOptions::Filter kImageCompressionIdFilters[] = {
    RewriteOptions::kConvertGifToPng,
    RewriteOptions::kConvertJpegToProgressive,
    RewriteOptions::kConvertJpegToWebp,
    RewriteOptions::kConvertPngToJpeg,
    RewriteOptions::kConvertToWebpAnimated,
    RewriteOptions::kConvertToWebpLossless,
    RewriteOptions::kConvertJpegToAvif,
    RewriteOptions::kConvertToAvifLossless,
    RewriteOptions::kConvertToAvifAnimated,
    RewriteOptions::kJpegSubsampling,
    RewriteOptions::kRecompressJpeg,
    RewriteOptions::kRecompressPng,
    RewriteOptions::kRecompressWebp,
    RewriteOptions::kRecompressAvif,
    RewriteOptions::kResizeImages,
    RewriteOptions::kResizeMobileImages,
    RewriteOptions::kStripImageColorProfile,
    RewriteOptions::kStripImageMetaData};

bool AllFiltersForbidden(const RewriteOptions& options,
                         const RewriteOptions::Filter* filters, int num) {
  for (int i = 0; i < num; ++i) {
    if (!options.Forbidden(filters[i])) {
      return false;
    }
  }
  return true;
}

}  // namespace

bool RewriteOptions::Forbidden(StringPiece filter_id) const {
  // It's forbidden if it's expressly forbidden or if it's disabled and all
  //  disabled filters are forbidden.
  RewriteOptions::Filter filter = RewriteOptions::LookupFilterById(filter_id);
  if (filter != kEndOfFilters) {
    return Forbidden(filter);
  }
  // The compound resource ids are not indexed as single filters; each is
  // forbidden only once every filter that can produce its URLs is forbidden.
  if (filter_id == kCacheExtenderId) {
    return AllFiltersForbidden(*this, kCacheExtenderIdFilters,
                               std::size(kCacheExtenderIdFilters));
  }
  if (filter_id == kImageCompressionId) {
    return AllFiltersForbidden(*this, kImageCompressionIdFilters,
                               std::size(kImageCompressionIdFilters));
  }
  return false;
}

bool RewriteOptions::HasRejectedHeader(
    const StringPiece& header_name,
    const RequestHeaders* request_headers) const {
  ConstStringStarVector header_values;
  if (request_headers->Lookup(header_name, &header_values)) {
    for (auto& header_value : header_values) {
      if (IsRejectedRequest(header_name, *header_value)) {
        return true;
      }
    }
  }
  return false;
}

bool RewriteOptions::IsRequestDeclined(
    const GoogleString& url, const RequestHeaders* request_headers) const {
  if (IsRejectedUrl(url) ||
      HasRejectedHeader(HttpAttributes::kUserAgent, request_headers) ||
      HasRejectedHeader(HttpAttributes::kXForwardedFor, request_headers)) {
    return true;
  }

  return false;
}

int64 RewriteOptions::ImageInlineMaxBytes() const {
  if (Enabled(kInlineImages)) {
    return image_inline_max_bytes_.value();
  } else {
    return 0;
  }
}

void RewriteOptions::set_image_inline_max_bytes(int64 x) {
  set_option(x, &image_inline_max_bytes_);
  if (!css_image_inline_max_bytes_.was_set() &&
      x > css_image_inline_max_bytes_.value()) {
    // Make sure css_image_inline_max_bytes is at least image_inline_max_bytes
    // if it has not been explicitly configured.
    css_image_inline_max_bytes_.set(x);
  }
}

int64 RewriteOptions::CssImageInlineMaxBytes() const {
  if (Enabled(kInlineImages)) {
    return css_image_inline_max_bytes_.value();
  } else {
    return 0;
  }
}

int64 RewriteOptions::MaxImageInlineMaxBytes() const {
  return std::max(ImageInlineMaxBytes(), CssImageInlineMaxBytes());
}

void RewriteOptions::LimitSizeThresholdsTo(const RewriteOptions& ceiling) {
  // A request value is replaced by the configured one when it is larger, and
  // also when it is negative: the inline filters store their threshold in a
  // size_t, where a negative value becomes the largest size there is. For
  // CssFlattenMaxBytes any value <= 0 means unlimited, so a request may not
  // send zero either while the configuration sets a positive bound.
  auto limit = [](Option<int64>* mine, const Option<int64>& cap,
                  bool zero_is_unlimited) {
    if (!mine->was_set()) {
      return;
    }
    const int64 value = mine->value();
    if (value > cap.value() || value < 0 ||
        (zero_is_unlimited && value == 0 && cap.value() > 0)) {
      mine->set(cap.value());
    }
  };
  limit(&image_inline_max_bytes_, ceiling.image_inline_max_bytes_, false);
  limit(&css_image_inline_max_bytes_, ceiling.css_image_inline_max_bytes_,
        false);
  limit(&css_inline_max_bytes_, ceiling.css_inline_max_bytes_, false);
  limit(&js_inline_max_bytes_, ceiling.js_inline_max_bytes_, false);
  limit(&google_font_css_inline_max_bytes_,
        ceiling.google_font_css_inline_max_bytes_, false);
  limit(&css_flatten_max_bytes_, ceiling.css_flatten_max_bytes_, true);
  // A zero document budget inlines no image, so it only lowers the bound.
  limit(&document_image_inline_max_bytes_,
        ceiling.document_image_inline_max_bytes_, false);
}

void RewriteOptions::MergeRequestOptions(
    const RewriteOptions& request_options) {
  const EnabledEnum configured = enabled_.value();
  Merge(request_options);
  if ((configured == kEnabledUnplugged && !unplugged()) ||
      (configured == kEnabledOff && enabled())) {
    set_enabled(configured);
  }
}

void RewriteOptions::LimitWorkBound(Option<int64>* mine, int64 bound,
                                    bool zero_or_less_is_unlimited) {
  const int64 value = mine->value();
  if (zero_or_less_is_unlimited) {
    if (bound > 0 && (value <= 0 || value > bound)) {
      mine->set(bound);
    }
  } else if (value > bound) {
    mine->set(bound);
  }
}

void RewriteOptions::LimitWorkBoundsTo(const RewriteOptions& ceiling) {
  LimitWorkBound(&css_parse_max_bytes_, ceiling.css_parse_max_bytes(), true);
  LimitWorkBound(&debug_output_max_bytes_, ceiling.debug_output_max_bytes(),
                 true);
  LimitWorkBound(&max_html_parse_bytes_, ceiling.max_html_parse_bytes(), true);
  // Zero or less admits no image at all, so it only tightens.
  LimitWorkBound(&image_resolution_limit_bytes_,
                 ceiling.image_resolution_limit_bytes(), false);
}

void RewriteOptions::GetEnabledFiltersRequiringScriptExecution(
    RewriteOptions::FilterVector* filters) const {
  for (RewriteOptions::Filter filter : kRequiresScriptExecutionFilterSet) {
    if (Enabled(filter)) {
      filters->push_back(filter);
    }
  }
}

void RewriteOptions::DisableFiltersRequiringScriptExecution() {
  for (RewriteOptions::Filter filter : kRequiresScriptExecutionFilterSet) {
    DisableFilter(filter);
  }
}

void RewriteOptions::DisableFiltersThatCantRunInAjax() {
  DisableFiltersRequiringScriptExecution();
  for (RewriteOptions::Filter filter : kAddHeadFilters) {
    DisableFilter(filter);
  }

  // Note that kPrioritizeCriticalCss does not require script execution for
  // correct behavior because it adds its own <noscript> block.  This is better
  // than a noscript-redirect, which is what we need to do for filters that
  // require JS to run for the page to render correctly.  But we still need
  // to disable it for ajax requests because it's fundamentally a whole-page
  // optimization.
  DisableFilter(RewriteOptions::kPrioritizeCriticalCss);

  // Don't modify URLs for ajax requests, in case they are relative.
  //
  // TODO(jmarantz): would be better to enable rewriting of absolute URLs but
  // disable rewriting of relative URLs.
  set_css_preserve_urls(true);
  set_image_preserve_urls(true);
  set_js_preserve_urls(true);
}

bool RewriteOptions::RequiresAddHead() const {
  for (RewriteOptions::Filter filter : kAddHeadFilters) {
    if (Enabled(filter)) {
      return true;
    }
  }
  return false;
}

DomainLawyer* RewriteOptions::WriteableDomainLawyer() {
  Modify();
  return domain_lawyer_.MakeWriteable();
}

JavascriptLibraryIdentification*
RewriteOptions::WriteableJavascriptLibraryIdentification() {
  Modify();
  return javascript_library_identification_.MakeWriteable();
}

void RewriteOptions::Merge(const RewriteOptions& src) {
  DCHECK(!frozen_);
  // UpdateCachePurgeSet unfreezes src, marks it modified on its own thread
  // and freezes it again, all under this lock, and its purge set is merged
  // under it below. Read the rest of what it writes under the lock too, or a
  // merge on another thread sees src half way.
  bool modify;
  {
    ThreadSystem::ScopedReader read_lock(src.cache_purge_mutex_.get());
#ifndef NDEBUG
    CHECK(src.MergeOK());  // DCHECK outside of the #ifndef does not link.
#endif
    modify = src.modified_;
  }

  // Options that already forbid all disabled filters accept no merge that
  // turns on a filter not on before it, whether through the enabled set, a
  // higher rewrite level or a dropped preserve option: remember what is on.
  const bool forbid_all_latched = forbid_all_disabled_filters();
  FilterSet enabled_before_merge;
  if (forbid_all_latched) {
    for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
      Filter filter = static_cast<Filter>(i);
      if (Enabled(filter)) {
        enabled_before_merge.Insert(filter);
      }
    }
  }

  DCHECK_EQ(all_options_.size(), src.all_options_.size());
  DCHECK_EQ(initialized_options_, src.initialized_options_);
  DCHECK_EQ(initialized_options_, all_options_.size());

  // In the case of conflicts between extend_cache and preserve, remember
  // which one should win before we merge the individual options and filters.
  MergeOverride override_css = ComputeMergeOverride(
      kExtendCacheCss, src.css_preserve_urls_, css_preserve_urls_, src);
  MergeOverride override_images = ComputeMergeOverride(
      kExtendCacheImages, src.image_preserve_urls_, image_preserve_urls_, src);
  MergeOverride override_scripts = ComputeMergeOverride(
      kExtendCacheScripts, src.js_preserve_urls_, js_preserve_urls_, src);

  // If this.forbid_all_disabled_filters() is true
  // but src.forbid_all_disabled_filters() is false,
  // the default merging logic will set it false in the result, but we need
  // to toggle the value: once it's set it has to stay set.
  bool new_forbid_all_disabled =
      (forbid_all_disabled_filters() || src.forbid_all_disabled_filters());

  // If ForbidAllDisabledFilters is turned on, it means no-one can enable a
  // filter that isn't already enabled, meaning the filters enabled in 'src'
  // cannot be enabled in 'this'.
  if (!forbid_all_disabled_filters()) {
    // Enabled filters in src override disabled filters in this.
    disabled_filters_.EraseSet(src.enabled_filters_);
  }

  modify |= enabled_filters_.Merge(src.enabled_filters_);
  modify |= disabled_filters_.Merge(src.disabled_filters_);

  // Clean up enabled filters list to make debugging easier.
  enabled_filters_.EraseSet(disabled_filters_);

  // Forbidden filters strictly merge, with no exclusions.  E.g. You can never
  // enable a filter in an .htaccess file that was forbidden above.
  modify |= forbidden_filters_.Merge(src.forbidden_filters_);

  enabled_filters_.EraseSet(forbidden_filters_);

  experiment_id_ = src.experiment_id_;
  for (auto experiment_spec : src.experiment_specs_) {
    ExperimentSpec* spec = experiment_spec->Clone();
    InsertExperimentSpecInVector(spec);
  }

  if (src.downstream_cache_purge_location_prefix_.was_set()) {
    set_downstream_cache_purge_location_prefix(
        src.downstream_cache_purge_location_prefix());
  }
  for (auto nv : src.resource_headers_) {
    AddResourceHeader(nv->name, nv->value);
  }
  for (auto nv : src.custom_fetch_headers_) {
    AddCustomFetchHeader(nv->name, nv->value);
  }
  // A source that set RulePackFile replaces the list here; the generic option
  // merge does the same for the first entry (rule_pack_file_).
  if (src.rule_pack_files_set_here_ || !src.rule_pack_files_.empty()) {
    rule_pack_files_ = src.rule_pack_files_;
  }
  // A source key replaces the key of the same id here, or is inserted in
  // order: a virtual host's key overrides a global one. The per-scope limit
  // does not apply to the merged list.
  for (const pagespeed::packs::TrustKey& key : src.rule_pack_trust_keys_) {
    auto it = std::lower_bound(
        rule_pack_trust_keys_.begin(), rule_pack_trust_keys_.end(), key.key_id,
        [](const pagespeed::packs::TrustKey& k, const std::string& id) {
          return k.key_id < id;
        });
    if (it != rule_pack_trust_keys_.end() && it->key_id == key.key_id) {
      it->public_key = key.public_key;
    } else {
      rule_pack_trust_keys_.insert(it, key);
    }
  }

  for (int i = 0, n = src.num_url_valued_attributes(); i < n; ++i) {
    StringPiece element;
    StringPiece attribute;
    semantic_type::Category category;
    src.UrlValuedAttribute(i, &element, &attribute, &category);
    AddUrlValuedAttribute(element, attribute, category);
  }

  // Note that from the perspective of this class, we can be merging
  // RewriteOptions subclasses & superclasses, so don't read anything
  // that doesn't exist.  However this is almost certainly the wrong
  // thing to do -- we should ensure that within a system all the
  // RewriteOptions that are instantiated are the same sublcass, so
  // DCHECK that they have the same number of options.
  DCHECK_EQ(all_options_.size(), src.all_options_.size());
  size_t options_to_merge =
      std::min(all_options_.size(), src.all_options_.size());
  for (size_t i = 0; i < options_to_merge; ++i) {
    all_options_[i]->Merge(src.all_options_[i]);
  }

  FastWildcardGroupMap::const_iterator it = src.rejected_request_map_.begin();
  for (; it != src.rejected_request_map_.end(); ++it) {
    std::pair<FastWildcardGroupMap::iterator, bool> insert_result =
        rejected_request_map_.insert(std::make_pair(
            it->first, static_cast<FastWildcardGroup*>(nullptr)));
    if (insert_result.second) {
      insert_result.first->second = new FastWildcardGroup;
    }
    insert_result.first->second->AppendFrom(*it->second);
  }

  domain_lawyer_.MergeOrShare(src.domain_lawyer_);
  javascript_library_identification_.MergeOrShare(
      src.javascript_library_identification_);
  {
    ScopedMutex this_lock(cache_purge_mutex_.get());
    // Only read, also by other threads that merge from the same options.
    ThreadSystem::ScopedReader src_lock(src.cache_purge_mutex_.get());
    purge_set_.MergeOrShare(src.purge_set_);
  }

  file_load_policy_.Merge(src.file_load_policy_);
  allow_resources_.MergeOrShare(src.allow_resources_);
  allow_when_inlining_resources_.MergeOrShare(
      src.allow_when_inlining_resources_);
  retain_comments_.MergeOrShare(src.retain_comments_);
  lazyload_enabled_classes_.MergeOrShare(src.lazyload_enabled_classes_);
  css_combining_permitted_ids_.MergeOrShare(src.css_combining_permitted_ids_);
  blocking_rewrite_referer_urls_.MergeOrShare(
      src.blocking_rewrite_referer_urls_);
  override_caching_wildcard_.MergeOrShare(src.override_caching_wildcard_);

  // Merge url_cache_invalidation_entries_ so that increasing order of timestamp
  // is preserved (assuming this.url_cache_invalidation_entries_ and
  // src.url_cache_invalidation_entries_ are both ordered).
  int original_size = url_cache_invalidation_entries_.size();
  // Append copies of src's url cache invalidation entries to this.
  for (auto entry : src.url_cache_invalidation_entries_) {
    url_cache_invalidation_entries_.push_back(entry->Clone());
  }
  // Now url_cache_invalidation_entries_ consists of two ordered ranges: [begin,
  // begin+original_size) and [begin+original_size, end).  Hence we can use
  // inplace_merge.
  std::inplace_merge(url_cache_invalidation_entries_.begin(),
                     url_cache_invalidation_entries_.begin() + original_size,
                     url_cache_invalidation_entries_.end(),
                     RewriteOptions::CompareUrlCacheInvalidationEntry);

  // If either side has forbidden all disabled filters then the result must
  // too. This is required to prevent subdirectories from turning it off when
  // a parent directory has turned it on (by mod_instaweb.cc/merge_dir_config).
  if (forbid_all_disabled_filters_.was_set() ||
      src.forbid_all_disabled_filters_.was_set()) {
    set_forbid_all_disabled_filters(new_forbid_all_disabled);
  }

  ApplyMergeOverride(override_css, kExtendCacheCss, &css_preserve_urls_);
  ApplyMergeOverride(override_images, kExtendCacheImages,
                     &image_preserve_urls_);
  ApplyMergeOverride(override_scripts, kExtendCacheScripts, &js_preserve_urls_);

  // Refuse every filter this merge would have turned on. Recording it as
  // disabled keeps it off, and forbidden, through later merges too.
  if (forbid_all_latched) {
    for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
      Filter filter = static_cast<Filter>(i);
      if (!enabled_before_merge.IsSet(filter) && Enabled(filter)) {
        enabled_filters_.Erase(filter);
        disabled_filters_.Insert(filter);
        modify = true;
      }
    }
  }

  if (modify) {
    Modify();
  }
}

void RewriteOptions::MergeOnlyProcessScopeOptions(const RewriteOptions& src) {
  DCHECK(!frozen_);
#ifndef NDEBUG  // MergeOK is only around in CHECK-enabled builds.
  {
    // As in Merge: src's state is read under the lock its updates hold.
    ThreadSystem::ScopedReader read_lock(src.cache_purge_mutex_.get());
    CHECK(src.MergeOK());
  }
#endif

  DCHECK_EQ(all_options_.size(), src.all_options_.size());
  DCHECK_EQ(initialized_options_, src.initialized_options_);
  DCHECK_EQ(initialized_options_, all_options_.size());

  size_t options_to_merge =
      std::min(all_options_.size(), src.all_options_.size());
  for (size_t i = 0; i < options_to_merge; ++i) {
    OptionScope scope = all_options_[i]->scope();
    if (scope == kLegacyProcessScope || scope == kProcessScopeStrict) {
      all_options_[i]->Merge(src.all_options_[i]);
    }
  }

  Modify();
}

RewriteOptions* RewriteOptions::Clone() const {
  RewriteOptions* options = NewOptions();
  options->Merge(*this);
  options->ClearFrozenAndModified();
  return options;
}

RewriteOptions* RewriteOptions::NewOptions() const {
  return new RewriteOptions(thread_system_);
}

GoogleString RewriteOptions::OptionSignature(const GoogleString& x,
                                             const Hasher* hasher) {
  return hasher->Hash(x);
}

GoogleString RewriteOptions::OptionSignature(const ResourceCategorySet& x,
                                             const Hasher* hasher) {
  return hasher->Hash(ToString(x));
}

GoogleString RewriteOptions::OptionSignature(RewriteLevel level,
                                             const Hasher* hasher) {
  switch (level) {
    case kPassThrough:
      return "p";
    case kCoreFilters:
      return "c";
    case kOptimizeForBandwidth:
      return "b";
    case kMobilizeFilters:
      return "m";
    case kTestingCoreFilters:
      return "t";
    case kAllFilters:
      return "a";
  }
  return "?";
}

GoogleString RewriteOptions::OptionSignature(const BeaconUrl& beacon_url,
                                             const Hasher* hasher) {
  return hasher->Hash(ToString(beacon_url));
}

GoogleString RewriteOptions::OptionSignature(const MobTheme& theme,
                                             const Hasher* hasher) {
  GoogleString to_hash;
  to_hash.push_back(theme.background_color.r);
  to_hash.push_back(theme.background_color.g);
  to_hash.push_back(theme.background_color.b);
  to_hash.push_back(theme.foreground_color.r);
  to_hash.push_back(theme.foreground_color.g);
  to_hash.push_back(theme.foreground_color.b);
  to_hash.append(theme.logo_url);
  return hasher->Hash(to_hash);
}

GoogleString RewriteOptions::OptionSignature(
    const ResponsiveDensities& densities, const Hasher* hasher) {
  return hasher->Hash(ToString(densities));
}

GoogleString RewriteOptions::OptionSignature(const protobuf::MessageLite& proto,
                                             const Hasher* hasher) {
  return hasher->Hash(ToString(proto));
}

void RewriteOptions::DisableIfNotExplictlyEnabled(Filter filter) {
  if (!enabled_filters_.IsSet(filter)) {
    disabled_filters_.Insert(filter);
  }
}

RewriteOptions::MergeOverride RewriteOptions::ComputeMergeOverride(
    Filter filter, const Option<bool>& src_preserve_option,
    const Option<bool>& preserve_option, const RewriteOptions& src) {
  // Note: the order of the if and else-if matter. if both this and
  // src have filter enabled and preserve_options set, then the filter
  // would actually be disabled.
  if (src.Enabled(filter) && preserve_option.value()) {
    return kDisablePreserve;
  } else if (Enabled(filter) && src_preserve_option.value()) {
    return kDisableFilter;
  }
  return kNoAction;
}

void RewriteOptions::ApplyMergeOverride(MergeOverride merge_override,
                                        Filter filter,
                                        Option<bool>* preserve_option) {
  switch (merge_override) {
    case kNoAction:
      break;
    case kDisablePreserve:
      if (preserve_option->was_set()) {
        preserve_option->set(false);
      }
      break;
    case kDisableFilter:
      enabled_filters_.Erase(filter);
      disabled_filters_.Insert(filter);
      break;
  }
}

void RewriteOptions::Freeze() {
  if (!frozen_) {
    frozen_ = true;
    signature_.clear();
  }
}

void RewriteOptions::ComputeSignature() {
  // Lock-discipline fix: ComputeSignatureLockHeld() writes `signature_`
  // (and toggles `options_uniqueness_checked_` under DEBUG); acquiring the
  // cache_purge_mutex_ shared here races writers on `signature_`. The
  // sibling write-path callers at UpdateCacheInvalidationTimestampMs /
  // UpdateCachePurgeSet already hold the lock exclusive when calling
  // ComputeSignatureLockHeld(); align this entry point with them. The
  // header annotation on ComputeSignatureLockHeld is updated to
  // EXCLUSIVE_LOCKS_REQUIRED in lockstep so clang's thread-safety
  // analyzer reflects the actual contract.
  ScopedMutex write_lock(cache_purge_mutex_.get());
  ComputeSignatureLockHeld();
}

void RewriteOptions::ComputeSignatureLockHeld() {
  if (frozen_) {
    return;
  }
#ifndef NDEBUG
  if (!options_uniqueness_checked_) {
    options_uniqueness_checked_ = true;
    StringSet id_set;
    for (auto& all_option : all_options_) {
      const char* id = all_option->id();
      std::pair<StringSet::iterator, bool> insertion = id_set.insert(id);
      DCHECK(insertion.second) << "Duplicate RewriteOption option id: " << id;
    }
  }
#endif

  signature_ = IntegerToString(kOptionsVersion);
  for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
    Filter filter = static_cast<Filter>(i);
    // Ignore the debug filter when computing signatures.  Note that we still
    // must have kDebug be considered in IsEqual though.
    if ((filter != kDebug) && Enabled(filter)) {
      StrAppend(&signature_, "_", FilterId(filter));
    }
  }
  signature_ += "O";
  for (auto option : all_options_) {
    // Keep the signature relatively short by only including options
    // with values overridden from the default.
    if (option->is_used_for_signature_computation() && option->was_set()) {
      StrAppend(&signature_, option->id(), ":", option->Signature(hasher()),
                "_");
    }
  }
  if (javascript_library_identification() != nullptr) {
    StrAppend(&signature_, "LI:");
    javascript_library_identification()->AppendSignature(&signature_);
    StrAppend(&signature_, "_");
  }
  StrAppend(&signature_, domain_lawyer_->Signature(), "_");
  StrAppend(&signature_, "AR:", allow_resources_->Signature(), "_");
  StrAppend(&signature_, "AWIR:", allow_when_inlining_resources_->Signature(),
            "_");
  StrAppend(&signature_, "RC:", retain_comments_->Signature(), "_");
  StrAppend(&signature_, "LDC:", lazyload_enabled_classes_->Signature(), "_");
  StrAppend(&signature_, "CCPI:", css_combining_permitted_ids_->Signature(),
            "_");
  StrAppend(&signature_, "BRRU:", blocking_rewrite_referer_urls_->Signature(),
            "_");
  StrAppend(&signature_, "UCI:");
  for (const auto& entry_ptr : url_cache_invalidation_entries_) {
    if (!entry_ptr->ignores_metadata_and_pcache) {
      StrAppend(&signature_, entry_ptr->ComputeSignature(), "|");
    }
  }

  // We do not include the PurgeSet signature, but that is included in
  // RewriteOptions::IsEqual.
  //
  // TODO(jmarantz): Remove the global invalidation timestamp from the
  // signature and add explicit timestamp checking where needed, such
  // as pcache lookups.  Note that it is already included in HTTPCache
  // lookups.
  StrAppend(&signature_, "GTS:",
            Integer64ToString(purge_set_->global_invalidation_timestamp_ms()),
            "_");

  // rejected_request_map_ is not added to rewrite options signature as this
  // should not affect rewriting and metadata or property cache lookups.
  StrAppend(&signature_, "OC:", override_caching_wildcard_->Signature(), "_");

  StrAppend(&signature_, SubclassSignatureLockHeld());

  frozen_ = true;

  // TODO(jmarantz): Incorporate signature from file_load_policy.  However, the
  // changes made here make our system strictly more correct than it was before,
  // using an ad-hoc signature in css_filter.cc.
}

bool RewriteOptions::ClearSignatureWithCaution() {
  bool recompute_signature = frozen_;
  frozen_ = false;
#ifndef NDEBUG
  last_thread_id_.reset();
#endif
  signature_.clear();
  return recompute_signature;
}

bool RewriteOptions::IsEqual(const RewriteOptions& that) const {
  // signature() checks that each side is frozen, under that side's lock: a
  // purge-set update unfreezes and refreezes the server's options under it.
  if (signature() != that.signature()) {
    return false;
  }

  // kDebug is excluded from the signature but we better not exclude it
  // from IsEqual.
  if (Enabled(kDebug) != that.Enabled(kDebug)) {
    return false;
  }

  // TODO(jmarantz): move more stuff out of the signature() and into the
  // IsEqual function.  We might also want to make a second signature so
  // that IsEqual is not too slow.
  //
  // TODO(jmarantz): consider making a second signature for the
  // PurgeSet and other stuff that we exclude for
  // the RewriteOptions::signature.
  {
    ThreadSystem::ScopedReader read_lock(cache_purge_mutex_.get());
    ThreadSystem::ScopedReader read_lock2(that.cache_purge_mutex_.get());
    return purge_set_->Equals(*that.purge_set_);
  }
}

GoogleString RewriteOptions::ToString(const ResourceCategorySet& x) {
  GoogleString result = "";
  const char* delim = "";
  for (auto entry : x) {
    StrAppend(&result, delim, semantic_type::GetCategoryString(entry));
    delim = ",";
  }
  return result;
}

GoogleString RewriteOptions::ToString(RewriteLevel level) {
  switch (level) {
    case kPassThrough:
      return "Pass Through";
    case kOptimizeForBandwidth:
      return "Optimize For Bandwidth";
    case kCoreFilters:
      return "Core Filters";
    case kMobilizeFilters:
      return "Mobilize Filters";
    case kTestingCoreFilters:
      return "Testing Core Filters";
    case kAllFilters:
      return "All Filters";
  }
  return "?";
}

GoogleString RewriteOptions::ToString(LazyloadImagesMode mode) {
  switch (mode) {
    case kLazyloadImagesModeAuto:
      return "auto";
    case kLazyloadImagesModeNative:
      return "native";
    case kLazyloadImagesModeJs:
      return "js";
  }
  return "?";
}

GoogleString RewriteOptions::ToString(DaemonHtmlCacheMode mode) {
  switch (mode) {
    case kDaemonHtmlCacheOff:
      return "off";
    case kDaemonHtmlCacheReportOnly:
      return "report-only";
    case kDaemonHtmlCacheServeVariants:
      return "serve-variants";
    case kDaemonHtmlCacheServeCachedHtml:
      return "serve-cached-html";
  }
  return "?";
}

GoogleString RewriteOptions::ToString(DaemonHtmlCacheServeScope scope) {
  switch (scope) {
    case kDaemonHtmlCacheServeScopeAgents:
      return "agents";
    case kDaemonHtmlCacheServeScopeAll:
      return "all";
  }
  return "?";
}

GoogleString RewriteOptions::ToString(DaemonHtmlCacheCredentialed policy) {
  switch (policy) {
    case kDaemonHtmlCacheCredentialedAnonymousOnly:
      return "anonymous-only";
    case kDaemonHtmlCacheCredentialedExplicitPublic:
      return "explicit-public";
  }
  return "?";
}

GoogleString RewriteOptions::ToString(RulePackMode mode) {
  switch (mode) {
    case kRulePackModeReport:
      return "report";
    case kRulePackModeEnforce:
      return "enforce";
  }
  return "?";
}

GoogleString RewriteOptions::ToString(const BeaconUrl& beacon_url) {
  GoogleString result = beacon_url.http;
  if (beacon_url.http != beacon_url.https) {
    StrAppend(&result, " ", beacon_url.https);
  }
  return result;
}

GoogleString RewriteOptions::ToString(const MobTheme& theme) {
  return StrCat(ToString(theme.background_color), " ",
                ToString(theme.foreground_color), " ", theme.logo_url);
}

GoogleString RewriteOptions::ToString(const Color& color) {
  return absl::StrFormat("#%02x%02x%02x", static_cast<int>(color.r),
                         static_cast<int>(color.g), static_cast<int>(color.b));
}

GoogleString RewriteOptions::ToString(const ResponsiveDensities& densities) {
  GoogleString result = "";
  const char* delim = "";
  for (double density : densities) {
    // 4 digits of precision seems like plenty. Note: hashing doubles is
    // generally not a good idea. But in this case we are only parsing the
    // doubles from config and never performing any arithmetic, so hashing
    // should be alright.
    StrAppend(&result, delim, absl::StrFormat("%.4g", density));
    delim = ",";
  }
  return result;
}

GoogleString RewriteOptions::ToString(const protobuf::MessageLite& proto) {
  return proto.SerializeAsString();
}

GoogleString RewriteOptions::FilterSetToString(
    const FilterSet& filter_set) const {
  GoogleString output;
  for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
    Filter filter = static_cast<Filter>(i);
    if (filter_set.IsSet(filter)) {
      StrAppend(&output, FilterId(filter), "\t", FilterName(filter), "\n");
    }
  }
  return output;
}

GoogleString RewriteOptions::EnabledFiltersToString() const {
  GoogleString output;
  for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
    Filter filter = static_cast<Filter>(i);
    if (Enabled(filter)) {
      StrAppend(&output, FilterId(filter), "\t", FilterName(filter), "\n");
    }
  }
  return output;
}

GoogleString RewriteOptions::SafeEnabledOptionsToString() const {
  GoogleString output;
  for (auto option : all_options_) {
    if (option->was_set() && option->property()->safe_to_print()) {
      GoogleString name_and_id =
          StrCat(option->option_name(), " (", option->id(), ") ");
      StrAppend(&output, name_and_id, option->ToString(), "\n");
    }
  }
  return output;
}

const char RewriteOptions::kRedactedValue[] = "***";

void RewriteOptions::MarkOptionSecret(Properties* properties,
                                      StringPiece option_name) {
  for (int i = 0, n = properties->size(); i < n; ++i) {
    PropertyBase* property = properties->property(i);
    if (property->option_name() == option_name) {
      property->set_secret(true);
      return;
    }
  }
  LOG(DFATAL) << "MarkOptionSecret: no such option: " << option_name;
}

GoogleString RewriteOptions::OptionsToString() const {
  GoogleString output;
  StrAppend(&output, "Version: ", IntegerToString(kOptionsVersion), ": ");

  switch (enabled_.value()) {
    case kEnabledOff:
      StrAppend(&output, "off\n\n");
      break;
    case kEnabledOn:
      StrAppend(&output, "on\n\n");
      break;
    case kEnabledUnplugged:
      StrAppend(&output, "unplugged\n\n");
      break;
    case kEnabledStandby:
      StrAppend(&output, "standby\n\n");
      break;
  }
  output += "Filters\n";
  for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
    Filter filter = static_cast<Filter>(i);
    if (Enabled(filter)) {
      StrAppend(&output, FilterId(filter), "\t", FilterName(filter), "\n");
    }
  }

  // Print the options.  Use two passes so we can line up the values, given that
  // the names have different widths.
  output += "\nOptions\n";
  StringVector names, values;
  int max_width = 0;
  for (auto option : all_options_) {
    // Only including options with values overridden from the default.
    if (option->was_set()) {
      GoogleString name_and_id =
          StrCat(option->option_name(), " (", option->id(), ")");
      max_width = std::max(max_width, static_cast<int>(name_and_id.size()));
      names.push_back(name_and_id);
      values.push_back(option->is_secret() ? GoogleString(kRedactedValue)
                                           : option->ToString());
    }
  }
  for (int i = 0, n = values.size(); i < n; ++i) {
    GoogleString spaces(max_width - names[i].size() + 2, ' ');
    StrAppend(&output, "  ", names[i], spaces, values[i], "\n");
  }

  output += "\nDomain Lawyer\n";
  StrAppend(&output, domain_lawyer_->ToString("  "));
  // The proxy suffix and the caching wildcards below end without a newline;
  // end each section with one so the next line starts on its own.
  if (!output.empty() && output.back() != '\n') {
    output += "\n";
  }
  // TODO(mmohabey): Incorporate ToString() from the file_load_policy,
  // allow_resources, and retain_comments.

  if (!url_cache_invalidation_entries_.empty()) {
    StrAppend(&output, "\nURL cache invalidation entries\n");
    for (auto entry : url_cache_invalidation_entries_) {
      StrAppend(&output, "  ", entry->ToString(), "\n");
    }
  }

  if (rejected_request_map_.size() > 0) {
    StrAppend(&output, "\nRejected request map\n");
    FastWildcardGroupMap::const_iterator it = rejected_request_map_.begin();
    for (; it != rejected_request_map_.end(); ++it) {
      StrAppend(&output, " ", it->first, " ", it->second->Signature(), "\n");
    }
  }
  GoogleString override_caching_wildcard_string(
      override_caching_wildcard_->Signature());
  if (!override_caching_wildcard_string.empty()) {
    StrAppend(&output, "\nOverride caching wildcards\n",
              override_caching_wildcard_string, "\n");
  }

  for (auto spec : experiment_specs_) {
    StrAppend(&output, "Experiment ", spec->ToString(), "\n");
  }

  {
    // SRWLock-safety: read directly off purge_set_ under one shared lock.
    //
    // Previously this block called has_cache_invalidation_timestamp_ms() and
    // cache_invalidation_timestamp(), both of which acquire the same
    // cache_purge_mutex_ in shared mode. Windows SRWLocks are NOT recursive
    // (see MSDN AcquireSRWLockShared): a thread that already holds a shared
    // lock and reacquires it shared again may deadlock and, more relevantly
    // here, will be flagged by AppVerifier's SRWLock provider with
    // STATUS_BREAKPOINT. With manifests unregistered on the runner that
    // breakpoint surfaces as a swallowed SEH exception, abandoning the
    // /pagespeed_admin/config response (HTTP.SYS logs
    // Connection_Abandoned_By_ReqQueue).
    ThreadSystem::ScopedReader read_lock(cache_purge_mutex_.get());
    if (purge_set_->has_global_invalidation_timestamp_ms()) {
      int64 cache_invalidation_ms =
          purge_set_->global_invalidation_timestamp_ms();
      GoogleString time_string;
      if ((cache_invalidation_ms > 0) &&
          ConvertTimeToString(cache_invalidation_ms, &time_string)) {
        StrAppend(&output, "\nInvalidation Timestamp: ", time_string, " (",
                  Integer64ToString(cache_invalidation_ms), ")\n");
      }
    } else {
      StrAppend(&output, "\nInvalidation Timestamp: (none)");
    }
  }

  return output;
}

GoogleString RewriteOptions::ExperimentSpec::QuoteHostPort(
    const GoogleString& in) {
  if (in.find(':') != GoogleString::npos) {
    return StrCat("\"", in, "\"");
  }
  return in;
}

GoogleString RewriteOptions::ExperimentSpec::ToString() const {
  GoogleString out;
  StrAppend(&out, "id=", IntegerToString(id_));
  if (ga_variable_slot_ != kDefaultExperimentSlot) {
    StrAppend(&out, ";slot=", IntegerToString(ga_variable_slot_));
  }
  if (!ga_id_.empty()) {
    StrAppend(&out, ";ga=", ga_id_);
  }
  StrAppend(&out, ";percent=", IntegerToString(percent_));
  if (rewrite_level_ != kPassThrough) {
    StrAppend(&out, ";level=", RewriteOptions::ToString(rewrite_level_));
  }

  if (use_default_) {
    StrAppend(&out, ";default");
  }

  // TODO(jefftk): Put these in the form "rewrite_images" instead of "ri".
  const char* sep = ";enabled=";
  for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
    Filter filter = static_cast<Filter>(i);
    if (enabled_filters_.IsSet(filter)) {
      StrAppend(&out, sep, FilterId(filter));
      sep = ",";
    }
  }

  sep = ";disabled=";
  for (int i = kFirstFilter; i != kEndOfFilters; ++i) {
    Filter filter = static_cast<Filter>(i);
    if (disabled_filters_.IsSet(filter)) {
      StrAppend(&out, sep, FilterId(filter));
      sep = ",";
    }
  }

  sep = ";options=";
  for (const auto& filter_option : filter_options_) {
    StrAppend(&out, sep, filter_option.first, "=", filter_option.second);
    sep = ",";
  }

  if (matches_device_types_.get() != nullptr) {
    StrAppend(&out, ";matches_device_type=");
    sep = "";
    if ((*matches_device_types_)[UserAgentMatcher::kDesktop]) {
      StrAppend(&out, sep, "desktop");
      sep = ",";
    }
    if ((*matches_device_types_)[UserAgentMatcher::kTablet]) {
      StrAppend(&out, sep, "tablet");
      sep = ",";
    }
    if ((*matches_device_types_)[UserAgentMatcher::kMobile]) {
      StrAppend(&out, sep, "mobile");
      sep = ",";
    }
  }

  for (const auto& spec : alternate_origin_domains_) {
    StringVector quoted_serving_domains = spec.serving_domains;
    for (auto& quoted_serving_domain : quoted_serving_domains) {
      quoted_serving_domain = QuoteHostPort(quoted_serving_domain);
    }

    StrAppend(&out, ";alternate_origin_domain=",
              JoinCollection(quoted_serving_domains, ","), ":",
              QuoteHostPort(spec.origin_domain));

    if (!spec.host_header.empty()) {
      StrAppend(&out, ":", QuoteHostPort(spec.host_header));
    }
  }

  return out;
}

GoogleString RewriteOptions::ToExperimentString() const {
  // Only add the experiment id if we're running this experiment.
  if (GetExperimentSpec(experiment_id_) != nullptr) {
    return absl::StrFormat("Experiment: %d", experiment_id_);
  }
  return GoogleString();
}

GoogleString RewriteOptions::ToExperimentDebugString() const {
  GoogleString output = ToExperimentString();
  if (!output.empty()) {
    output += "; ";
  }
  if (!running_experiment()) {
    output += "off; ";
  } else if (experiment_id_ == experiment::kExperimentNotSet) {
    output += "not set; ";
  } else if (experiment_id_ == experiment::kNoExperiment) {
    output += "no experiment; ";
  } else {
    ExperimentSpec* spec = GetExperimentSpec(experiment_id_);
    if (spec != nullptr) {
      output += spec->ToString();
    }
  }
  return output;
}

void RewriteOptions::Modify() {
  DCHECK(!frozen_);
  modified_ = true;

  // The data in last_thread_id_ is currently only examined in DCHECKs so
  // there's no need to pay the cost of populating it in production.
#ifndef NDEBUG
  if (thread_system_ != nullptr) {
    if (last_thread_id_.get() == nullptr) {
      last_thread_id_.reset(thread_system_->GetThreadId());
    } else {
      DCHECK(ModificationOK());
    }
  }
#endif
}

// These method implementations are only in debug builds for asserting that
// the usage patterns are safe.  In fact we don't even have last_thread_id_
// compiled into the class in non-debug compiles.
#ifndef NDEBUG
bool RewriteOptions::ModificationOK() const {
  return ((last_thread_id_.get() == nullptr) ||
          (last_thread_id_->IsCurrentThread()));
}

bool RewriteOptions::MergeOK() const {
  if (frozen_) {
    return true;
  }
  if (last_thread_id_.get() == nullptr) {
    return true;
  }
  return last_thread_id_->IsCurrentThread();
}
#endif

bool RewriteOptions::ValidateConfiguredHttpHeader(const GoogleString& name,
                                                  const GoogleString& value,
                                                  GoogleString* error_message) {
  DCHECK(error_message != nullptr);

  if (error_message == nullptr) {
    return false;
  }

  // Reject empty field names. Empty field-values are acceptable.
  // Impose a max length of 1024 on both field-name and field-value.
  if (name.size() == 0) {
    *error_message = "Empty field name not allowed";
    return false;
  }
  if (name.size() > 1024) {
    *error_message = "Field name too long";
    return false;
  }
  if (value.size() > 1024) {
    *error_message = "Field value too long";
    return false;
  }

  for (char c : name) {
    if (!IsNonControlAscii(c)) {
      *error_message =
          StrCat("Invalid character in field name: ", GoogleString(1, c));
      return false;
    }
    if (http_header_separators[static_cast<unsigned char>(c)]) {
      *error_message =
          StrCat("Separator found in field name: ", GoogleString(1, c));
      return false;
    }
  }

  for (char ch : value) {
    // Formally the value may have any OCTET except CNTL, but including LWS.
    // But in practice I think this is fair enough for our use case:
    if (!IsNonControlAscii(ch)) {
      *error_message =
          StrCat("Invalid character in field value: ", GoogleString(1, ch));
      return false;
    }
  }

  return true;
}

bool RewriteOptions::ValidateAndAddResourceHeader(const StringPiece& name,
                                                  const StringPiece& value,
                                                  GoogleString* error_message) {
  GoogleString gs_name;
  GoogleString gs_value;

  // Trim our input of whitespace, as we don't want any interpretation of that
  // (especially header folding), and it probably was not intentionally
  // configured like that anyway.
  TrimWhitespace(name, &gs_name);
  TrimWhitespace(value, &gs_value);

  if (ValidateConfiguredHttpHeader(gs_name, gs_value, error_message)) {
    // We don't allow overwriting hop-by-hop headers like Connection.
    StringPieceVector hbh = HttpAttributes::SortedHopByHopHeaders();
    StringCompareInsensitive compare;
    if (std::binary_search(&hbh[0], &hbh[0] + hbh.size(), gs_name, compare)) {
      *error_message = StrCat("Rejecting hop by hop header '", name, " '");
      return false;
    }

    // We don't allow overwriting of headers we compute, like Cache-Control.
    // In addition, there's a few other headers that should not be allowed
    // so reject those fields as well:
    const StringPiece* start = &fixed_resource_headers->at(0);
    if (std::binary_search(start, start + fixed_resource_headers->size(),
                           gs_name, compare)) {
      *error_message = StrCat("Rejecting header '", name, " '");
      return false;
    }

    // Arbitrary limit of adding 20 headers
    if (resource_headers_.size() >= 20) {
      *error_message = "Too many AddResourceHeader directives (max: 20)";
      return false;
    }
    AddResourceHeader(gs_name, gs_value);
    return true;
  }
  return false;
}

void RewriteOptions::AddResourceHeader(const StringPiece& name,
                                       const StringPiece& value) {
  resource_headers_.push_back(new NameValue(name, value));
}

// TODO(oschaaf): should AddCustomFetchHeader have validations as well?
void RewriteOptions::AddCustomFetchHeader(const StringPiece& name,
                                          const StringPiece& value) {
  custom_fetch_headers_.push_back(new NameValue(name, value));
}

namespace {

// Lexical normalisation for the duplicate check only: separators collapsed,
// "." and ".." resolved, no file-system access. A backslash is a separator
// only in a Windows-style path (drive letter or UNC prefix).
std::string NormalizePackPath(StringPiece path) {
  std::string p(path.data(), path.size());
  const bool windows = (p.size() >= 2 && p[1] == ':') ||
                       (p.size() >= 2 && p[0] == '\\' && p[1] == '\\');
  if (windows) std::replace(p.begin(), p.end(), '\\', '/');
  const bool absolute = !p.empty() && p[0] == '/';
  std::vector<std::string> parts;
  size_t pos = 0;
  while (pos <= p.size()) {
    size_t next = p.find('/', pos);
    if (next == std::string::npos) next = p.size();
    std::string part = p.substr(pos, next - pos);
    pos = next + 1;
    if (part.empty() || part == ".") continue;
    if (part == "..") {
      if (!parts.empty() && parts.back() != "..") {
        parts.pop_back();
        continue;
      }
      if (absolute) continue;
    }
    parts.push_back(part);
  }
  std::string out = absolute ? "/" : "";
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += "/";
    out += parts[i];
  }
  return out;
}

}  // namespace

bool RewriteOptions::AddRulePackFile(StringPiece path, GoogleString* msg) {
  if (!rule_pack_files_set_here_) {
    // First line of this scope: it replaces anything inherited.
    rule_pack_files_set_here_ = true;
    rule_pack_files_.clear();
  }
  if (path.empty()) {
    // An empty value clears the list, as it always cleared the single path.
    rule_pack_files_.clear();
    set_option(GoogleString(), &rule_pack_file_);
    return true;
  }
  const std::string key = NormalizePackPath(path);
  for (const GoogleString& existing : rule_pack_files_) {
    if (NormalizePackPath(existing) == key) return true;
  }
  if (rule_pack_files_.size() >= kMaxRulePackFiles) {
    *msg = StrCat("RulePackFile: at most ", IntegerToString(kMaxRulePackFiles),
                  " rule pack files per configuration scope");
    return false;
  }
  rule_pack_files_.push_back(GoogleString(path));
  set_option(rule_pack_files_.front(), &rule_pack_file_);
  return true;
}

bool RewriteOptions::AddRulePackTrustKey(StringPiece key_id, StringPiece base64,
                                         GoogleString* msg) {
  if (!pagespeed::packs::IsValidKeyId(
          std::string_view(key_id.data(), key_id.size()))) {
    *msg = "RulePackTrustKey: the key id must match [a-z0-9-]{1,64}";
    return false;
  }
  const std::optional<std::string> key = pagespeed::packs::DecodeTrustKey(
      std::string_view(base64.data(), base64.size()));
  if (!key.has_value()) {
    *msg =
        "RulePackTrustKey: the public key must be the base64 of 32 bytes (44 "
        "characters)";
    return false;
  }
  auto it = std::lower_bound(
      rule_pack_trust_keys_.begin(), rule_pack_trust_keys_.end(), key_id,
      [](const pagespeed::packs::TrustKey& k, StringPiece id) {
        return StringPiece(k.key_id) < id;
      });
  if (it != rule_pack_trust_keys_.end() && StringPiece(it->key_id) == key_id) {
    if (it->public_key == *key) return true;
    *msg = StrCat("RulePackTrustKey: key id \"", key_id,
                  "\" is already set to another key");
    return false;
  }
  if (rule_pack_trust_keys_set_here_ >=
      pagespeed::packs::kMaxTrustKeysPerScope) {
    *msg = "RulePackTrustKey: at most 16 keys";
    return false;
  }
  ++rule_pack_trust_keys_set_here_;
  rule_pack_trust_keys_.insert(
      it, pagespeed::packs::TrustKey{std::string(key_id), *key});
  return true;
}

// We expect experiment_specs_.size() to be small (not more than 2 or 3)
// so there is no need to optimize this.
RewriteOptions::ExperimentSpec* RewriteOptions::GetExperimentSpec(
    int id) const {
  for (auto experiment_spec : experiment_specs_) {
    if (experiment_spec->id() == id) {
      return experiment_spec;
    }
  }
  return nullptr;
}

bool RewriteOptions::AvailableExperimentId(int id) {
  if (id < 0 || id == experiment::kExperimentNotSet ||
      id == experiment::kNoExperiment) {
    return false;
  }
  return (GetExperimentSpec(id) == nullptr);
}

RewriteOptions::ExperimentSpec* RewriteOptions::AddExperimentSpec(
    const StringPiece& spec, MessageHandler* handler) {
  ExperimentSpec* f_spec = new ExperimentSpec(spec, this, handler);
  if (!InsertExperimentSpecInVector(f_spec)) {
    return nullptr;  // InsertExperimentSpecInVector deletes f_spec on failure.
  }
  return f_spec;
}

bool RewriteOptions::InsertExperimentSpecInVector(ExperimentSpec* spec) {
  // See RewriteOptions::GetExperimentStateStr for why we can't have more than
  // 26.
  if (!AvailableExperimentId(spec->id()) || spec->percent() < 0 ||
      experiment_percent_ + spec->percent() > 100 ||
      experiment_specs_.size() + 1 > 26) {
    delete spec;
    return false;
  }
  experiment_specs_.push_back(spec);
  experiment_percent_ += spec->percent();
  return true;
}

// Always enable add_head, add_instrumentation, and HtmlWriter.  This is
// considered a "no-filter" base for experiments.  Experiments do variant
// assignment only; reporting is bring-your-own analytics (the insert_ga
// filter is a deprecated no-op).
// Note: add_instrumentation needs add_head.
bool RewriteOptions::SetupExperimentRewriters() {
  // Don't change anything if we're not in an experiment or have some
  // unset id.
  if (experiment_id_ == experiment::kExperimentNotSet ||
      experiment_id_ == experiment::kNoExperiment) {
    return true;
  }
  // Control: just make sure that the necessary stuff is on.
  // Do NOT try to set up things to look like the ExperimentSpec
  // for this id: it doesn't match the rewrite options.
  ExperimentSpec* spec = GetExperimentSpec(experiment_id_);
  if (spec == nullptr) {
    return false;
  }

  if (!spec->ga_id().empty()) {
    set_ga_id(spec->ga_id());
  }

  set_experiment_ga_slot(spec->slot());

  // 'default' means keep the current filters, otherwise clear them -and- set
  // the level. Note that we cannot set the level if 'default' is on because
  // the default level is PassThrough which breaks the idea of 'default'.
  if (!spec->use_default()) {
    // ForbidAllDisabledFilters forbids the filters disabled at this point;
    // make those forbids explicit so that clearing the filter choices below
    // cannot lift them.
    if (forbid_all_disabled_filters()) {
      ForbidFilters(disabled_filters_);
    }
    ClearFilters();
    SetRewriteLevel(spec->rewrite_level());
  }
  EnableFilters(spec->enabled_filters());
  DisableFilters(spec->disabled_filters());
  // ClearFilters() keeps the forbidden filters, so the arm's level and
  // filters cannot enable a filter the configuration forbade.
  // We need these for the experiment to work properly.
  SetRequiredExperimentFilters();
  // Options were already checked during config parsing.  A spec can come
  // from a directory-level source (an .htaccess file, a remote
  // configuration line), so its arm may tighten the work bounds of the
  // configuration it runs under but not loosen them.
  const int64 css_parse_max_bytes = css_parse_max_bytes_.value();
  const int64 debug_output_max_bytes = debug_output_max_bytes_.value();
  const int64 max_html_parse_bytes = max_html_parse_bytes_.value();
  const int64 image_resolution_limit_bytes =
      image_resolution_limit_bytes_.value();
  NullMessageHandler null_message_handler;
  SetOptionsFromName(spec->filter_options(), &null_message_handler);
  LimitWorkBound(&css_parse_max_bytes_, css_parse_max_bytes, true);
  LimitWorkBound(&debug_output_max_bytes_, debug_output_max_bytes, true);
  LimitWorkBound(&max_html_parse_bytes_, max_html_parse_bytes, true);
  LimitWorkBound(&image_resolution_limit_bytes_, image_resolution_limit_bytes,
                 false);
  spec->ApplyAlternateOriginsToDomainLawyer(WriteableDomainLawyer(),
                                            &null_message_handler);
  return true;
}

void RewriteOptions::SetRequiredExperimentFilters() {
  ForceEnableFilter(RewriteOptions::kAddHead);
  ForceEnableFilter(RewriteOptions::kAddInstrumentation);
  ForceEnableFilter(RewriteOptions::kComputeStatistics);
  ForceEnableFilter(RewriteOptions::kHtmlWriterFilter);
}

RewriteOptions::ExperimentSpec::ExperimentSpec(const StringPiece& spec,
                                               const RewriteOptions* options,
                                               MessageHandler* handler)
    : id_(experiment::kExperimentNotSet),
      ga_id_(options->ga_id()),
      ga_variable_slot_(options->experiment_ga_slot()),
      percent_(-1),
      rewrite_level_(kPassThrough),
      use_default_(false) {
  Initialize(spec, handler);
}

RewriteOptions::ExperimentSpec::ExperimentSpec(int id)
    : id_(id),
      ga_id_(""),
      ga_variable_slot_(kDefaultExperimentSlot),
      percent_(-1),
      rewrite_level_(kPassThrough),
      use_default_(false) {}

RewriteOptions::ExperimentSpec::~ExperimentSpec() {}

void RewriteOptions::ExperimentSpec::Merge(const ExperimentSpec& spec) {
  enabled_filters_.Merge(spec.enabled_filters_);
  disabled_filters_.Merge(spec.disabled_filters_);
  for (const auto& filter_option : spec.filter_options_) {
    filter_options_.insert(filter_option);
  }
  ga_id_ = spec.ga_id_;
  ga_variable_slot_ = spec.ga_variable_slot_;
  percent_ = spec.percent_;
  rewrite_level_ = spec.rewrite_level_;
  use_default_ = spec.use_default_;
  if (spec.matches_device_types_.get() != nullptr) {
    matches_device_types_ =
        std::make_unique<DeviceTypeBitSet>(*spec.matches_device_types_);
  }
  if (!spec.alternate_origin_domains_.empty()) {
    alternate_origin_domains_ = spec.alternate_origin_domains_;
  }
}

RewriteOptions::ExperimentSpec* RewriteOptions::ExperimentSpec::Clone() {
  ExperimentSpec* ret = new ExperimentSpec(id_);
  ret->Merge(*this);
  return ret;
}

// Options are written in the form:
// ExperimentSpec 'id= 2; percent= 20; RewriteLevel= CoreFilters;
// enable= resize_images; disable = is; inline_css = 25556; ga=UA-233842-1'
void RewriteOptions::ExperimentSpec::Initialize(const StringPiece& spec,
                                                MessageHandler* handler) {
  StringPieceVector spec_pieces;
  SplitStringPieceToVector(spec, ";", &spec_pieces, true);
  for (auto piece : spec_pieces) {
    TrimWhitespace(&piece);
    if (StringCaseStartsWith(piece, "id")) {
      StringPiece id = PieceAfterEquals(piece);
      if (id.length() > 0 && !StringToInt(id, &id_)) {
        // If we failed to turn this string into an int, then
        // set the id_ to kExperimentNotSet so we don't end up adding
        // in this spec.
        id_ = experiment::kExperimentNotSet;
      }
    } else if (StringCaseEqual(piece, "default")) {
      // "Default" means use whatever RewriteOptions are.
      use_default_ = true;
    } else if (StringCaseStartsWith(piece, "percent")) {
      StringPiece percent = PieceAfterEquals(piece);
      StringToInt(percent, &percent_);
    } else if (StringCaseStartsWith(piece, "ga")) {
      StringPiece ga = PieceAfterEquals(piece);
      if (ga.length() > 0) {
        ga_id_ = GoogleString(ga.data(), ga.length());
        if (handler != nullptr) {
          handler->Message(
              kWarning,
              "Experiment spec 'ga=' component is deprecated and ignored: it "
              "only configured the insert_ga filter, which no longer has any "
              "effect. Use your own analytics for experiment reporting.");
        }
      }
    } else if (StringCaseStartsWith(piece, "slot")) {
      StringPiece slot = PieceAfterEquals(piece);
      int stored_id = ga_variable_slot_;
      StringToInt(slot, &ga_variable_slot_);
      // Valid custom variable slots are 1-5 inclusive.
      if (ga_variable_slot_ < 1 || ga_variable_slot_ > 5) {
        LOG(INFO) << "Invalid custom variable slot.";
        ga_variable_slot_ = stored_id;
      }
    } else if (StringCaseStartsWith(piece, "level")) {
      StringPiece level = PieceAfterEquals(piece);
      if (level.length() > 0) {
        ParseRewriteLevel(level, &rewrite_level_);
      }
    } else if (StringCaseStartsWith(piece, "enable")) {
      StringPiece enabled = PieceAfterEquals(piece);
      if (enabled.length() > 0) {
        AddCommaSeparatedListToFilterSet(enabled, &enabled_filters_, handler,
                                         true /* enabling */);
      }
    } else if (StringCaseStartsWith(piece, "disable")) {
      StringPiece disabled = PieceAfterEquals(piece);
      if (disabled.length() > 0) {
        AddCommaSeparatedListToFilterSet(disabled, &disabled_filters_, handler,
                                         false /* enabling */);
      }
    } else if (StringCaseStartsWith(piece, "options")) {
      StringPiece options = PieceAfterEquals(piece);
      if (options.length() > 0) {
        AddCommaSeparatedListToOptionSet(options, &filter_options_, handler);
      }
    } else if (StringCaseStartsWith(piece, "matches_device_type")) {
      matches_device_types_ = std::make_unique<DeviceTypeBitSet>();
      ParseDeviceTypeBitSet(PieceAfterEquals(piece),
                            matches_device_types_.get(), handler);
    } else if (StringCaseStartsWith(piece, "alternate_origin_domain=")) {
      alternate_origin_domains_.push_back(AlternateOriginDomainSpec());
      if (!ParseAlternateOriginDomain(PieceAfterEquals(piece),
                                      &alternate_origin_domains_.back(),
                                      handler)) {
        handler->Message(kWarning,
                         "Ignoring invalid alternate_origin_domain: '%s'",
                         piece.as_string().c_str());
        alternate_origin_domains_.pop_back();
      }
    } else {
      handler->Message(kWarning, "Skipping unknown experiment setting: %s",
                       piece.as_string().c_str());
    }
  }
}

void RewriteOptions::ExperimentSpec::CombineQuotedHostPort(
    StringPieceVector* vec, size_t first_pos,
    GoogleString* combined_container) {
  if (first_pos + 1 >= vec->size()) {
    return;
  }

  StringPiece& a = (*vec)[first_pos];
  StringPiece& b = (*vec)[first_pos + 1];

  if (a.starts_with("\"") && b.ends_with("\"")) {
    a.remove_prefix(1);
    b.remove_suffix(1);
    *combined_container = a.as_string() + ":" + b.as_string();
    (*vec)[first_pos] = StringPiece(*combined_container);
    vec->erase(vec->begin() + first_pos + 1);
  }
}

bool RewriteOptions::ExperimentSpec::LooksLikeValidHost(
    const StringPiece& host_str) {
  StringPieceVector host_components;
  SplitStringPieceToVector(host_str, ":", &host_components, false);

  if (host_components.empty() || host_components.size() > 2) {
    return false;
  }

  // host_components[0] is the host component. Just check it contains
  // a non-numeric, so we know it's not empty or a stray port number.
  if (host_components[0].find_first_not_of("1234567890") == StringPiece::npos) {
    return false;
  }

  // host_components[1] is the port, which may not be present. Check it is
  // non-empty and contains only numbers.
  if (host_components.size() > 1 &&
      (host_components[1].empty() || host_components[1].find_first_not_of(
                                         "1234567890") != GoogleString::npos)) {
    return false;
  }

  return true;
}

bool RewriteOptions::ExperimentSpec::ParseAlternateOriginDomain(
    const StringPiece& in, AlternateOriginDomainSpec* out,
    MessageHandler* handler) {
  // Input format: serving_domain[,...]:alt_origin_domain[:host_header]
  // alt_origin_domain and host_header can include a port, in which case
  // they must be quoted:
  // serving_domain:"alt_origin_domain:port":"host_header:port".
  // A *single* serving_domain may have a port added in the same fashion.

  StringPieceVector args_str;
  SplitStringPieceToVector(in, ":", &args_str, false);

  // serving_domain can be a comma separated list, however this code that deals
  // with unescaping only allows a single quoted host:port in that field. Fixing
  // that properly is too much work for a feature only required by tests.
  GoogleString serving_combined_container;
  if (args_str.size() >= 2) {
    CombineQuotedHostPort(&args_str, 0, &serving_combined_container);
  }

  GoogleString ref_combined_container;
  if (args_str.size() >= 3) {
    CombineQuotedHostPort(&args_str, 1, &ref_combined_container);
  }

  GoogleString host_combined_container;
  if (args_str.size() >= 4) {
    CombineQuotedHostPort(&args_str, 2, &host_combined_container);
  }

  if (args_str.size() < 2 || args_str.size() > 3) {
    handler->Message(
        kWarning, "Incorrect number of arguments for alternate_origin_domain");
    return false;
  }

  out->serving_domains.clear();
  out->origin_domain = args_str[1].as_string();
  if (args_str.size() > 2) {
    out->host_header = args_str[2].as_string();
  } else {
    out->host_header.clear();
  }

  // We now attempt to configure a DomainLaywer with the supplied arguments.
  // If there is a problem, we want to find out now (ie: parse time) and
  // not when we later try and configure a DomainLawyer for real.
  // We also check for non-numeric in the headers, since that's likely a stray
  // port number and a valid hostname must contain a non-numeric.

  DomainLawyer lawyer;
  // origin_domain cannot be empty or the lawyer will be very unhappy.
  if (!LooksLikeValidHost(out->origin_domain) ||
      !lawyer.AddTwoProtocolOriginDomainMapping(out->origin_domain, "good.com",
                                                "", handler)) {
    handler->Message(kWarning, "Invalid origin domain: '%s'",
                     out->origin_domain.c_str());
    // This breaks *everything* else below, so we have to early exit.
    return false;
  }

  lawyer.Clear();
  if (!out->host_header.empty() &&
      (!LooksLikeValidHost(out->host_header) ||
       !lawyer.AddTwoProtocolOriginDomainMapping(out->origin_domain, "good.com",
                                                 out->host_header, handler))) {
    handler->Message(kWarning, "Invalid host header: '%s'",
                     out->host_header.c_str());
    return false;
  }

  StringPieceVector serving_domains;
  SplitStringPieceToVector(args_str[0], ",", &serving_domains, true);

  lawyer.Clear();

  for (auto serving_domain : serving_domains) {
    if (LooksLikeValidHost(serving_domain) &&
        lawyer.AddTwoProtocolOriginDomainMapping(
            out->origin_domain, serving_domain, out->host_header, handler)) {
      out->serving_domains.push_back(serving_domain.as_string());
    } else {
      handler->Message(kWarning, "Invalid serving domain: '%s'",
                       serving_domain.as_string().c_str());
    }
  }

  return !out->serving_domains.empty();
}

bool RewriteOptions::ExperimentSpec::ParseDeviceTypeBitSet(
    const StringPiece& in, ExperimentSpec::DeviceTypeBitSet* out,
    MessageHandler* handler) {
  bool success = false;

  StringPieceVector devices;
  SplitStringPieceToVector(in, ",", &devices, true);

  for (auto device : devices) {
    UserAgentMatcher::DeviceType device_type =
        UserAgentMatcher::kEndOfDeviceType;

    if (device == "desktop") {
      device_type = UserAgentMatcher::kDesktop;
    } else if (device == "mobile") {
      device_type = UserAgentMatcher::kMobile;
    } else if (device == "tablet") {
      device_type = UserAgentMatcher::kTablet;
    }

    if (device_type != UserAgentMatcher::kEndOfDeviceType) {
      out->set(device_type, true);
      success = true;
    } else {
      handler->Message(kWarning, "Skipping unknown device type: %s",
                       device.as_string().c_str());
    }
  }

  return success;
}

bool RewriteOptions::ExperimentSpec::matches_device_type(
    UserAgentMatcher::DeviceType type) const {
  // It would be nice to use matches_device_types_->size() for the second
  // if clause. Unfortunately, matches_device_types_ might be NULL and
  // size is not static, despite it being a template paramater.
  if (type < 0 || type >= UserAgentMatcher::kEndOfDeviceType) {
    LOG(DFATAL) << "DeviceType out of range: " << type;
    return false;
  }

  // If no device_type filter has been specified, this will match all devices.
  if (matches_device_types_.get() == nullptr) {
    return true;
  }

  return (*matches_device_types_)[type];
}

void RewriteOptions::ExperimentSpec::ApplyAlternateOriginsToDomainLawyer(
    DomainLawyer* lawyer, MessageHandler* handler) const {
  for (const auto& alt_spec : alternate_origin_domains_) {
    for (StringVector::const_iterator j = alt_spec.serving_domains.begin();
         j != alt_spec.serving_domains.end(); ++j) {
      const GoogleString& serving_domain = *j;

      lawyer->AddTwoProtocolOriginDomainMapping(alt_spec.origin_domain,
                                                serving_domain,
                                                alt_spec.host_header, handler);
    }
  }
}

void RewriteOptions::AddInlineUnauthorizedResourceType(
    semantic_type::Category category) {
  inline_unauthorized_resource_types_.mutable_value().insert(category);
}

bool RewriteOptions::HasInlineUnauthorizedResourceType(
    semantic_type::Category category) const {
  return inline_unauthorized_resource_types_.value().find(category) !=
         inline_unauthorized_resource_types_.value().end();
}

void RewriteOptions::ClearInlineUnauthorizedResourceTypes() {
  inline_unauthorized_resource_types_.mutable_value().clear();
}

void RewriteOptions::set_inline_unauthorized_resource_types(
    const ResourceCategorySet& x) {
  set_option(x, &inline_unauthorized_resource_types_);
}

void RewriteOptions::AddUrlValuedAttribute(const StringPiece& element,
                                           const StringPiece& attribute,
                                           semantic_type::Category category) {
  if (url_valued_attributes_ == nullptr) {
    url_valued_attributes_ =
        std::make_unique<std::vector<ElementAttributeCategory>>();
  }
  ElementAttributeCategory eac;
  element.CopyToString(&eac.element);
  attribute.CopyToString(&eac.attribute);
  eac.category = category;
  url_valued_attributes_->push_back(eac);
}

void RewriteOptions::UrlValuedAttribute(
    int index, StringPiece* element, StringPiece* attribute,
    semantic_type::Category* category) const {
  const ElementAttributeCategory& eac = (*url_valued_attributes_)[index];
  *element = StringPiece(eac.element);
  *attribute = StringPiece(eac.attribute);
  *category = eac.category;
}

bool RewriteOptions::IsUrlCacheValidIgnoringGlobal(StringPiece url,
                                                   int64 time_ms) const {
  ThreadSystem::ScopedReader read_lock(cache_purge_mutex_.get());
  const PurgeSet& purge_set = *purge_set_;
  return EveryUrlSpelling(url, [&purge_set, time_ms](StringPiece spelling) {
    return purge_set.IsValidIgnoringGlobal(spelling.as_string(), time_ms);
  });
}

bool RewriteOptions::IsUrlCacheValid(StringPiece url, int64 time_ms,
                                     bool search_wildcards) const {
  return EveryUrlSpelling(url, [&](StringPiece spelling) {
    return IsUrlSpellingCacheValid(spelling, time_ms, search_wildcards);
  });
}

bool RewriteOptions::IsUrlSpellingCacheValid(StringPiece url, int64 time_ms,
                                             bool search_wildcards) const {
  {
    ThreadSystem::ScopedReader read_lock(cache_purge_mutex_.get());
    if (!purge_set_->IsValid(url.as_string(), time_ms)) {
      return false;
    }
  }

  if (!search_wildcards) {
    return true;
  }

  // Check legacy wildcards.  Hopefully there aren't any or this may be
  // quite slow.
  int i = 0;
  int n = url_cache_invalidation_entries_.size();
  while (i < n && time_ms > url_cache_invalidation_entries_[i]->timestamp_ms) {
    ++i;
  }
  // Now all entries from 0 to i-1 have timestamp less than time_ms and hence
  // cannot invalidate a url cached at time_ms.
  // TODO(sriharis):  Should we use binary search instead of the above loop?
  // Probably does not make sense as long as the following while loop is there.

  // Once FastWildcardGroup is in, we should check if it makes sense to make a
  // FastWildcardGroup of Wildcards from position i to n-1, and Match against
  // it.
  while (i < n) {
    if (url_cache_invalidation_entries_[i]->url_pattern.Match(url)) {
      return false;
    }
    ++i;
  }
  return true;
}

void RewriteOptions::PurgeUrl(StringPiece url, int64 timestamp_ms) {
  ScopedMutex lock(cache_purge_mutex_.get());
  // Note that in this API, we do not handle failure due to moving
  // backwards in time.  This API is used for collecting purge-records
  // from a database, and not for handling PURGE http requests.  That
  // is handled in ../apache/instaweb_handler.cc, handle_purge_request().
  purge_set_.MakeWriteable()->Put(url.as_string(), timestamp_ms);
}

void RewriteOptions::AddUrlCacheInvalidationEntry(
    StringPiece url_pattern, int64 timestamp_ms,
    bool ignores_metadata_and_pcache) {
  if (enable_cache_purge() && !ignores_metadata_and_pcache &&
      (url_pattern.find('*') == StringPiece::npos)) {
    // We could use Wildcard::IsSimple but let's define ? to mean in this
    // context a literal '?' because query-params are way more common than
    // single-char matching.
    PurgeUrl(url_pattern, timestamp_ms);
  } else {
    if (!url_cache_invalidation_entries_.empty()) {
      // Check that this Add preserves the invariant that
      // url_cache_invalidation_entries_ is sorted on timestamp_ms.
      if (url_cache_invalidation_entries_.back()->timestamp_ms > timestamp_ms) {
        LOG(DFATAL) << "Timestamp " << timestamp_ms << " is less than the last "
                    << "timestamp already added: "
                    << url_cache_invalidation_entries_.back()->timestamp_ms;
        return;
      }
    }
    url_cache_invalidation_entries_.push_back(new UrlCacheInvalidationEntry(
        url_pattern, timestamp_ms, ignores_metadata_and_pcache));
  }
}

bool RewriteOptions::UpdateCacheInvalidationTimestampMs(int64 timestamp_ms) {
  ScopedMutex lock(cache_purge_mutex_.get());
  DCHECK_LT(0, timestamp_ms);
  bool ret = false;
  if (purge_set_->global_invalidation_timestamp_ms() < timestamp_ms) {
    bool recompute_signature = ClearSignatureWithCaution();
    ret = purge_set_.MakeWriteable()->UpdateGlobalInvalidationTimestampMs(
        timestamp_ms);
    Modify();
    if (recompute_signature) {
      signature_.clear();
      ComputeSignatureLockHeld();
    }
  }
  return ret;
}

int64 RewriteOptions::cache_invalidation_timestamp() const {
  ThreadSystem::ScopedReader lock(cache_purge_mutex_.get());
  DCHECK(purge_set_->has_global_invalidation_timestamp_ms());
  return purge_set_->global_invalidation_timestamp_ms();
}

bool RewriteOptions::has_cache_invalidation_timestamp_ms() const {
  ThreadSystem::ScopedReader lock(cache_purge_mutex_.get());
  return purge_set_->has_global_invalidation_timestamp_ms();
}

bool RewriteOptions::UpdateCachePurgeSet(
    const CopyOnWrite<PurgeSet>& purge_set) {
  bool ret = false;
  ScopedMutex lock(cache_purge_mutex_.get());
  if (purge_set_.get() != purge_set.get()) {
    bool recompute_signature = ClearSignatureWithCaution();
    purge_set_ = purge_set;
    Modify();
    if (recompute_signature) {
      signature_.clear();
      ComputeSignatureLockHeld();
    }
    ret = true;
  }
  return ret;
}

CopyOnWrite<PurgeSet> RewriteOptions::purge_set() const {
  ThreadSystem::ScopedReader lock(cache_purge_mutex_.get());
  return purge_set_;
}

GoogleString RewriteOptions::PurgeSetString() const {
  ScopedMutex lock(cache_purge_mutex_.get());
  return purge_set_->ToString();
}

bool RewriteOptions::IsUrlCacheInvalidationEntriesSorted() const {
  for (int i = 0, n = url_cache_invalidation_entries_.size(); i < n - 1; ++i) {
    if (url_cache_invalidation_entries_[i]->timestamp_ms >
        url_cache_invalidation_entries_[i + 1]->timestamp_ms) {
      return false;
    }
  }
  return true;
}

HttpOptions RewriteOptions::ComputeHttpOptions() const {
  HttpOptions options;
  options.respect_vary = respect_vary();
  options.implicit_cache_ttl_ms = implicit_cache_ttl_ms();
  options.ipro_cors_guard = in_place_cors_guard();
  return options;
}

bool RewriteOptions::NeedsDependenciesCohort() const {
  return Enabled(kExperimentHttp2) || Enabled(kHintPreloadSubresources);
}

bool RewriteOptions::CacheFragmentOption::SetFromString(
    StringPiece value, GoogleString* error_detail) {
  // The main thing here is that the fragment not contain '/' (the separator
  // used by HTTPCache) or '.' (so that a fragment can't be confused for a Host:
  // header) but use a whitelist to be on the safe side.
  //
  // This has security implications.  If you could set the fragment to
  // "good.com" when running "evil.com" you could posion good.com's cache.  See
  // the comment at the top of http_cache.h.
  for (int i = 0, n = value.length(); i < n; ++i) {
    const char c = value.data()[i];
    if (!IsAsciiAlphaNumeric(c) && c != '-' && c != '_') {
      *error_detail =
          ("A CacheFragment must be only letters, numbers, "
           "underscores and hyphens.  Found '");
      *error_detail += c;
      *error_detail += "'.";
      return false;
    }
  }
  set(value.as_string());
  return true;
}

GoogleString RewriteOptions::ScopeEnumToString(OptionScope scope) {
  switch (scope) {
    case kQueryScope:
      return "Query";
    case kDirectoryScope:
      return "Directory";
    case kConfigFileScope:
      return "Config file";
    case kServerScope:
      return "Server";
    case kLegacyProcessScope:
      return "Process";
    case kProcessScopeStrict:
      return "Process Strict";
    default:
      return "Unknown";
  }
}

bool RewriteOptions::CheckLevelSpecificOption(
    RewriteLevel rewrite_level, const Option<bool>& option) const {
  if (option.was_set() || (level() != rewrite_level)) {
    return option.value();
  }
  return true;
}

int64 RewriteOptions::ImageJpegQuality() const {
  int64 quality = image_jpeg_recompress_quality_.value();
  if (quality < 0) {
    quality = image_recompress_quality_.value();
  }
  return quality;
}

int64 RewriteOptions::ImageJpegQualityForSmallScreen() const {
  int64 quality = image_jpeg_recompress_quality_for_small_screens_.value();
  if (quality < 0) {
    quality = ImageJpegQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageJpegQualityForSaveData() const {
  int64 quality = image_jpeg_quality_for_save_data_.value();
  if (quality < 0) {
    quality = ImageJpegQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageWebpQuality() const {
  int64 quality = image_webp_recompress_quality_.value();
  if (quality < 0) {
    quality = image_recompress_quality_.value();
  }
  return quality;
}

int64 RewriteOptions::ImageWebpQualityForSmallScreen() const {
  int64 quality = image_webp_recompress_quality_for_small_screens_.value();
  if (quality < 0) {
    quality = ImageWebpQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageWebpQualityForSaveData() const {
  int64 quality = image_webp_quality_for_save_data_.value();
  if (quality < 0) {
    quality = ImageWebpQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageWebpAnimatedQuality() const {
  int64 quality = image_webp_animated_recompress_quality_.value();
  if (quality < 0) {
    quality = ImageWebpQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageAvifQuality() const {
  int64 quality = image_avif_recompress_quality_.value();
  if (quality < 0) {
    quality = image_recompress_quality_.value();
  }
  return quality;
}

int64 RewriteOptions::ImageAvifQualityForSmallScreen() const {
  int64 quality = image_avif_recompress_quality_for_small_screens_.value();
  if (quality < 0) {
    quality = ImageAvifQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageAvifQualityForSaveData() const {
  int64 quality = image_avif_quality_for_save_data_.value();
  if (quality < 0) {
    quality = ImageAvifQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageAvifAnimatedQuality() const {
  int64 quality = image_avif_animated_recompress_quality_.value();
  if (quality < 0) {
    quality = ImageAvifQuality();
  }
  return quality;
}

int64 RewriteOptions::ImageJpegNumProgressiveScansForSmallScreen() const {
  int64 num = image_jpeg_num_progressive_scans_for_small_screens_.value();
  if (num < 0) {
    num = image_jpeg_num_progressive_scans_.value();
  }
  return num;
}

bool RewriteOptions::HasValidSmallScreenQualities() const {
  return (ImageWebpQualityForSmallScreen() != ImageWebpQuality() ||
          ImageJpegQualityForSmallScreen() != ImageJpegQuality());
}

bool RewriteOptions::HasValidSaveDataQualities() const {
  return (ImageWebpQualityForSaveData() != ImageWebpQuality() ||
          ImageJpegQualityForSaveData() != ImageJpegQuality());
}

}  // namespace net_instaweb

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

#ifndef PAGESPEED_SYSTEM_DAEMON_SERVE_ARM_H_
#define PAGESPEED_SYSTEM_DAEMON_SERVE_ARM_H_

#include <cstddef>
#include <cstdint>
#include <mutex>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_purge_check.h"

namespace net_instaweb {

// ---------------------------------------------------------------------------
// The serve arm: what this module may hand back for one request from the
// optimizer daemon's shared cache, and the response state that goes with it.
//
// IT IS A DIRECT ALTERNATE READ, NOT AN ADAPTER UNDER THE CLASSIC CACHE.  The
// classic in-place path answers a request by looking in this module's own
// HTTPCache and then repairing the headers of whatever it found
// (FetchTryFallback / FixFetchFallbackHeaders).  Neither runs here, and that
// is a design property rather than an omission: those two exist to reconcile
// a stored REWRITE with the resource it was derived from, and on this
// substrate the stored thing is the optimizer's variant, whose validators and
// freshness this module composes from the ORIGIN STATE the peer stored beside
// it.  Routing this through the classic pair would mint a second, disagreeing
// answer to every question the peer already answers.
//
// THE THREE OUTCOMES, and they are deliberately not two.  A variant serve and
// an original serve are both serves, but they are different SERVE CLASSES and
// carry different `Vary`; and a fall-through is not a failure -- it is the
// substrate declining, and the request then goes out by the ordinary
// (non-in-place) path exactly as if this module were not installed.
//
// WHAT IS NOT HERE, and why:
//
//   * NO OPTION-CONTEXT / SIGNATURE AXIS.  Selection is (key, format
//     capability).  A serve-side signature parameter would file this
//     request's read under a configuration namespace, and the ruled design
//     files everything under the default one -- so a signature here would
//     look for entries nothing writes.  The retained 4-argument
//     ComposeKeyPreNormalized overload stays unused for the same reason.
//   * NO `stale-while-revalidate` SYNTHESIS.  A synthesized SWR emitted from
//     an origin authorises downstream staleness the origin never permitted.
//     The peer's Cache-Control builder is asked in its SAFE mode, which
//     cannot synthesize one.
//   * NO SECOND RFC 9111.  Freshness and the emitted `Cache-Control` are the
//     peer's own, over the origin state it stored; this module supplies
//     scalars and a clock.
// ---------------------------------------------------------------------------

enum class DaemonServeVerdict {
  // A worker-produced variant, selected on (key, format capability).
  kServeOptimized,

  // The durable ORIGINAL, read by exact id.  Origin bytes, from cache.
  kServeOriginal,

  // Nothing servable.  The request goes out by the plain, non-in-place path.
  kFallThrough,
};

// Why the arm decided what it decided.  A stable identifier rather than a
// sentence, because it is asserted on.  Never null.
namespace daemon_serve_reason {
inline constexpr char kOptimizedVariant[] = "optimized-variant";
inline constexpr char kDurableOriginal[] = "durable-original";
// No entry of any class for this key.  A cold URL, or one this module never
// recorded.
inline constexpr char kNoEntry[] = "no-entry";
// The URL is not in the canonical subset this module can name an entry with,
// so a read would ask for a key nothing writes.  The record arm applies the
// same restriction to what it stores; see UrlIsKeySafe.
inline constexpr char kUrlNotKeySafe[] = "url-not-key-safe";
// The URL is one this module's own rewriting produced.
inline constexpr char kRewrittenUrlShape[] = "rewritten-url-shape";
// Entries exist, but none whose image format this request advertises, and no
// durable original either.
inline constexpr char kNoCompatibleVariant[] = "no-compatible-variant";
// The entry the peer selected is stored pre-compressed in an encoding this
// arm will not label.  See ServeEncodingIsServable.
inline constexpr char kEncodingNotServable[] = "encoding-not-servable";
// The entry exists and is past its freshness, or the client demanded
// revalidation.  Falling through re-fetches from the origin, which is the
// revalidation.
inline constexpr char kNeedsRevalidation[] = "needs-revalidation";
// The read failed for a reason that is not absence.
inline constexpr char kReadFailed[] = "read-failed";
// The durable original for this key is marked as having carried an origin
// header no serve from the entry can reproduce, so serving from the substrate
// at all would drop it.  D6.4 rule 6's fall-through, and it has its OWN reason
// for a reason: `no-entry` is what a genuinely cold key reports, and the two
// are opposite conditions -- one is a URL nobody has recorded, the other is a
// URL that was recorded, was optimized, and is being declined on purpose.
// Collapsed into one reason the counter partition would say a substrate that
// is working exactly as ruled looks like an empty cache.
inline constexpr char kOriginHeadersNotReproducible[] =
    "origin-headers-not-reproducible";
// The arm could not run: no bound library, no volume handle.  DISTINCT from
// kNoEntry on purpose -- a substrate that cannot be read at all and a key
// that is genuinely cold look identical in a counter and are opposite in what
// an operator should do about them.
inline constexpr char kSubstrateUnavailable[] = "substrate-unavailable";
// The entry is HTML.  On the 1.1 ports the daemon serves no HTML, whatever
// the configuration: the module's own filter chain rewrites every HTML
// response, so there is one HTML rewriter per response.  Its own reason, not
// `no-entry`: the entry exists (possibly stale, from an earlier store) and is
// being declined on purpose.
inline constexpr char kHtmlClassicChain[] = "html-classic-chain";
// The request carries no site id (IsSiteId).  Nothing is read: an entry of
// the optimizer worker may be served only under the site that admitted the
// request, and without one there is no keyspace to read.
inline constexpr char kNoSiteId[] = "no-site-id";
// The request carries `Origin`: a cross-origin CORS request (a web font, a
// `crossorigin` or module script, a fetch()).  Nothing this arm serves carries
// the `Access-Control-Allow-Origin` such a request needs -- an origin that
// sends one has its durable original marked (kOriginHeadersNotReproducible)
// -- so the request goes out by the plain path, where the server answers it
// with its own CORS headers.  See DaemonServeReader::set_cors_guard.
inline constexpr char kCorsRequest[] = "cors-request";
// The entry, an optimized copy or the durable original, was stored at or
// before an admin purge that covers its URL (DaemonPurgeCheck).  The request
// goes to the origin, as for an entry past its lifetime; what the origin
// answers is recorded again under a new stamp.
inline constexpr char kPurged[] = "purged";
}  // namespace daemon_serve_reason

// Everything the arm reads about the request.  Every StringPiece is borrowed
// for the duration of the call.
//
// THE FIVE CAPABILITY FIELDS ARE REQUEST HEADERS AND NOTHING ELSE.  They are
// the four the peer's classifier takes and the client hint its front end
// applies on top (ApplySecChDprHint), they are read off the client's
// request, and no configuration value reaches them -- see the invariant
// pinned in daemon_serve_arm_test.cc.  A capability mask that a
// RewriteOptions value could move would make the entry this arm selects a
// function of server configuration, which is the one thing the shared cache's
// key cannot express.
struct DaemonServeRequest {
  StringPiece url;  // Path form; see UrlIsKeySafe.
  StringPiece hostname;
  StringPiece scheme;

  // The site of the server block, virtual host or IIS site that admitted the
  // request: SiteIdFromServerFragment of its SERVER-scope fragment, never of
  // a fragment from per-directory or per-request options, and never anything
  // the client sent.  Every read is made in its keyspace and every
  // notification names it; a request without a site id is declined
  // (daemon_serve_reason::kNoSiteId) before any read.  Borrowed: the port
  // holds the string for as long as the request is served.
  StringPiece site;

  StringPiece accept;
  StringPiece user_agent;
  StringPiece save_data;
  StringPiece accept_encoding;
  // The `Sec-CH-DPR` client hint, applied to the classifier's answer by
  // ApplySecChDprHint.
  StringPiece sec_ch_dpr;

  // The client's conditionals, verbatim.
  //
  // `if_none_match` is matched ONLY against the validator this arm derives;
  // see ServeDerivedValidatorMatches.
  //
  // `if_modified_since` is IGNORED whenever `if_none_match` is non-empty
  // (RFC 9110 13.1.3: a recipient MUST ignore If-Modified-Since if the
  // request contains an If-None-Match header field), valid or not.  When it
  // is evaluated it is matched ONLY on the ORIGIN plane, and therefore
  // only against a response this arm is emitting the origin's own
  // `Last-Modified` on -- i.e. a durable-original serve.  An optimized
  // variant carries no `Last-Modified` (it is not the representation the
  // origin's validator describes), so a client that sends one for a variant
  // is holding a validator for different bytes and gets the full response.
  // Advertising a validator and then ignoring a conditional over it is the
  // asymmetry this field closes.
  StringPiece if_none_match;
  StringPiece if_modified_since;

  // The request's `Cache-Control` and `Pragma` field values, verbatim, with
  // repeated lines comma-joined by the port.  The arm decides what they mean
  // (DecideClientDirectives, with the reader's
  // set_ignored_client_directives), so the three ports cannot drift apart.  Empty when the request carries no such field.
  StringPiece cache_control;
  StringPiece pragma;

  // The request's `Origin` field value, verbatim; empty when the request
  // carries none.  Not a capability field: it selects nothing, it only
  // decides whether the arm may answer at all (daemon_serve_reason::
  // kCorsRequest).
  StringPiece origin;

  // The request's `Sec-Fetch-Site` field value, verbatim, read only together
  // with `origin` (RequestIsSameOrigin).  A port that cannot vouch for the two
  // fields -- it dropped request headers, or either one came more than once
  // and it holds only one of them -- leaves this empty, and the request is
  // then a cross-origin one.
  StringPiece sec_fetch_site;
};

// Whether a request that carries `Origin` is one the browser made to the
// page's own origin.  Browsers send `Origin` there too, for module scripts,
// web fonts and `crossorigin` elements, and do no CORS check on the answer.
//
// BOTH HALVES ARE NEEDED.  Only the browser knows the URL it asked for: a CDN
// that rewrites `Host`, or a TLS proxy in front, can make a cross-origin
// request's `Origin` equal to the URL seen here.  `Sec-Fetch-Site`, which page
// scripts cannot set, states the browser's own answer, and must be exactly
// `same-origin`.  The comparison is the guard for an intermediary that adds
// that field itself.
//
// `scheme` and `host_and_port` are the request URL's, as parsed.  The host is
// compared without case and a default port is dropped on both sides.  `null`,
// a list, or anything after the port is not equal to any parsed host.
bool RequestIsSameOrigin(StringPiece scheme, StringPiece host_and_port,
                         StringPiece origin, StringPiece sec_fetch_site);

// The arm's answer, plus the response state a serving seam has to emit.
//
// `body` borrows from the DaemonServeReader that produced this decision and
// is valid only while that object is alive and has not been asked for another
// selection.
struct DaemonServeDecision {
  DaemonServeVerdict verdict = DaemonServeVerdict::kFallThrough;
  const char* reason = daemon_serve_reason::kNoEntry;

  // Exactly one serve class per response, in the peer's numbering.  Written
  // through the peer's serve-stats recorder; see DaemonServeStats.
  int serve_class = kPsServeClassOriginalCold;

  // The request asked for a reload, which IgnoreClientDirectives says to
  // ignore: without that it would have gone to the origin.  Only on a serve.
  bool client_reload_ignored = false;

  // What the request classified as, and what was selected.  Reported so a
  // harness can grade the selection without asking this module what it
  // believes.
  //
  // `client_mask` is the peer classifier's own answer over this request's
  // headers, unmodified.  `selection_mask` is the mask the read was actually
  // taken at -- the same thing with the transfer-encoding field normalized to
  // identity, unless the reader's switch for the stored compressed copies is
  // on and the request lists the classifier's coding plainly; see
  // ServeSelectionMask.  Both are reported because
  // collapsing them would hide the one place this arm deviates from the
  // client's stated capabilities, and that deviation is load-bearing.
  uint32_t client_mask = 0;
  uint32_t selection_mask = 0;
  bool selected = false;
  uint8_t alternate_id = 0;
  uint32_t stored_mask = 0;
  uint8_t stored_flags = 0;
  bool worker_processed = false;

  // The ORIGIN length recorded on the served entry, or 0 when the entry
  // records none.  Half of the serve-hit accounting gate, with
  // `worker_processed`: the peer's serve-stats recorder counts a hit only
  // against a real origin length (the saving is measured against it), and 0
  // is "not recorded", never "the origin sent nothing".
  uint32_t origin_content_length = 0;
  // The origin bytes encoded the way the selected entry is served, when the
  // entry records it (see DaemonAbi::ReadEncodedOriginLength); the saving is
  // split against it.  encoded_origin_known is false for an entry written
  // before it existed and for a daemon that cannot report it.
  uint64_t encoded_origin_length = 0;
  bool encoded_origin_known = false;

  // The peer's content-type class of the entry being served, in the kPsContent*
  // numbering.  Carried because a fallback re-notify names it; distinct from
  // `content_type` below, which is the media-type FIELD this response emits.
  int ps_content_type = 0;

  // FALLBACK HIT: an optimized variant WAS served, but it is not the variant
  // this client's capability mask names -- the stored mask differs from the
  // mask the selection was taken at on at least one of the viewport, density
  // or Save-Data axes, or on the image-format axis WHEN THE SERVED ENTRY IS
  // AN IMAGE (the field describes an image format; for every other content
  // class the comparison excludes it on both sides).  Only ever set on a
  // kServeOptimized verdict; on every other outcome the field stays false
  // and means nothing.
  //
  // THE COMPARISON IS AGAINST `selection_mask`, NOT `client_mask`, and that is
  // deliberate rather than a shorthand.  This arm normalizes the
  // transfer-encoding field to identity before selecting (see
  // ServeMaskWithIdentityEncoding), so the classifier's raw answer differs from
  // every stored mask this arm will serve on the encoding axis for EVERY real
  // browser, permanently and by design.  The image-format field gets the same
  // treatment for content it does not describe: a stylesheet or script
  // variant is stored with the format field at original while a browser's
  // selection mask carries a format, so comparing it for them would fire on
  // every stylesheet and script serve, for ever.  Compared against
  // `client_mask`, or with the format field included for non-image content,
  // the predicate would be permanent per-request traffic over an axis the
  // worker does not need to be asked about -- it derives the compressed
  // siblings of any variant itself.  Compared against the mask the read was
  // taken at, with the format field excluded where it is not a fact, the
  // predicate names exactly the axes the worker can converge the family on,
  // and it self-terminates: once the client's variant exists, the selection
  // returns it and the masks compare equal.
  //
  // Consumed by the serving seam, which answers it with ONE worker re-notify;
  // see DaemonServeFallbackRenotify.
  bool fallback_hit = false;

  // This response carries the shortened lifetime of an image made for another
  // device (kServeDeviceFallbackMaxAgeSeconds).  Narrower than `fallback_hit`,
  // which also covers the format axis and non-image content.  A port whose
  // server can replace `Cache-Control` after this arm composed it must put
  // this response's field back.
  bool device_fallback_lifetime = false;

  // AGE-EXPIRED VARIANT: a SELECTED VARIANT was declined on freshness --
  // verdict revalidate or stale-retired -- and the peer's freshness evaluator
  // says the entry is stale because its AGE exceeded the effective lifetime
  // (`expired_by_age`), not because the client demanded revalidation and not
  // because the origin said `no-cache`.  Only ever set on a kFallThrough
  // verdict taken on the negotiated path; on every other outcome the field
  // stays false and means nothing.
  //
  // WHY THIS ONE DECLINE IS SINGLED OUT, of all the fall-throughs above.  A
  // fall-through re-fetches from the origin and re-records it, and the record
  // arm then notifies the worker -- but the worker's processed-set dedup
  // answers that notification "already processed, skipping", because the URL
  // was optimized once and nothing in the expiry lifecycle clears the entry.
  // The result is permanent: the stored variant ages past its lifetime once,
  // is declined on freshness on EVERY later request, and the plain
  // notification that would rebuild it is swallowed every time.  The
  // worker's heal for exactly this transition exists -- the origin-refreshed
  // sentinel (kOriginRefreshedSentinel), which purges the stale variant set,
  // clears dedup and rebuilds -- and this flag is what tells the seam the
  // decline it just took is the one that sentinel is for.
  //
  // THE DISTINCTION IS THE PEER'S, AND IT IS LOAD-BEARING.  The peer
  // guarantees `expired_by_age` false for a client force-revalidate and for
  // origin `no-cache` content, both of which yield the same revalidate
  // verdict: the first is the client asking, the second is permanent by
  // definition, and neither means the stored variants are outdated.  Ungated,
  // any anonymous client could purge a URL's entire optimized variant set
  // with a plain reload (Cache-Control: max-age=0).  Both guarantees are
  // pinned in daemon_serve_arm_test.cc.
  //
  // Consumed by the serving seam, which answers it with the origin-refreshed
  // sentinel; see DaemonServeOriginRefreshedNotify.
  bool stale_variant_expired_by_age = false;

  // LOST OPTIMIZED COPY: the durable original was served, and the entry says
  // the optimizer HAS optimized this URL -- it holds the optimizer's gzip
  // copy of an optimized copy that is itself no longer there.  Only ever set
  // on a kServeOriginal verdict, for a stylesheet or a script, by a reader
  // that was given a limiter (set_heal_notify_limiter); on every other
  // outcome the field stays false and means nothing.
  //
  // WHY THIS SERVE IS SINGLED OUT.  Serving the durable original is the
  // ordinary answer for a URL the optimizer has not got to yet, and for one
  // it looked at and left alone.  Neither needs anyone to ask again: the
  // first converges by the record -> notify path, the second is finished.
  // A URL whose optimized copy has gone missing is neither.  Its entry still
  // looks optimized -- the compressed siblings are there -- so nothing
  // re-records it and nothing notifies, and every request is answered with
  // origin bytes until the stored original expires.
  //
  // HOW A LOSS IS TOLD FROM A VERDICT, which is the whole difficulty: for a
  // stylesheet or script that is already minimal the optimizer stores gzip
  // and brotli copies OF THE ORIGINAL and no optimized copy, and that entry
  // has exactly the same alternates.  The gzip copy decides it.  A gzip
  // stream ends with the length of what it compresses, and every copy the
  // optimizer writes records the original's length; equal means the copies
  // are of the original (nothing was due), smaller means they are of an
  // optimized copy (which is missing).  An entry without a gzip copy is not
  // decided here and is not asked for.
  //
  // Consumed by the serving seam, which answers it with ONE ordinary
  // notification; see DaemonServeLostCopyNotify.
  bool lost_optimized_copy = false;

  // ORIGINAL-ONLY FAMILY: the durable original was served and the cache holds
  // no variant of any kind for the URL (as opposed to variants that exist
  // but are not selectable for this request).  Only ever set on a
  // kServeOriginal verdict.  Counted by RecordDaemonServeCounters so an
  // operator can see how many serves are answered from an original-only
  // entry; a count that stays high while the worker is healthy means the
  // worker is not producing variants for those URLs.  Never set for an
  // original the origin marked `no-transform`: no variant is due for it.
  bool original_only_family = false;

  // The same serve, when the reader's limiter admitted a new ask for the URL
  // in this window: the seam sends ONE ordinary notification
  // (DaemonServeLostCopyNotify).  This is the recovery for an original that
  // was recorded while the worker was down -- the record-time notification
  // was lost and an exact hit on the original never re-notifies.  A reader
  // with no limiter never sets it, and neither does a decision whose lost
  // copy flag already carries the ask.  Rate limited per URL, so a hot URL
  // costs the worker one message per window; a worker that has already
  // processed the URL answers its own dedup.
  bool renotify_original_only = false;

  // THE TWO DISJOINT REASONS `Vary: Accept` CAN BE OWED, kept apart rather
  // than folded into the boolean below.  They are different facts about the
  // response and only one of them is about anything this module did, so a
  // single flag would make an origin's own negotiation indistinguishable
  // from ours -- and the second is the clause whose omission is the
  // composed-negotiation defect.
  //
  //   negotiated: THIS ARM chose the bytes from the client's `Accept`.
  //   origin_declared: the ORIGIN negotiates on `Accept` itself, recorded on
  //     the entry at store time because on a hit its `Vary` is gone.
  bool vary_accept_negotiated = false;
  bool vary_accept_origin_declared = false;
  bool emit_vary_accept = false;

  // EVERY REQUEST HEADER THE IMAGE SELECTION READ: THIS ARM chose an image
  // variant by the whole capability mask, whose format comes from `Accept`,
  // viewport and density from `User-Agent`, density from `Sec-CH-DPR` when
  // sent, and Save-Data from `Save-Data` -- kPsImageSelectionVary.  Set on
  // the same negotiated image serves as `vary_accept_negotiated`, the 304
  // included, and on an image answered with its durable original: the
  // statement follows the URL, which stays negotiable, not the bytes sent.
  // Never on a stylesheet or script: a variant is stored at one device
  // class.
  //
  // WHY THE HEADERS AND NOT A NORMALIZED DEVICE-CLASS KEY.  `User-Agent` is
  // a wide key for a shared cache, but the class is computed here, after
  // any cache in front of this server has already looked its key up; a
  // response field naming a header this server derives would key on
  // something no client sends.  A cache that wants the narrower key has to
  // compute the class itself, at its own edge, and key on that.
  bool vary_image_selection = false;

  // The request carried `Origin` and was answered because it came from the
  // page's own origin (RequestIsSameOrigin).  The answer has no
  // Access-Control-Allow-Origin and says `Vary: Origin`: a browser keeps one
  // HTTP cache for all origins of a site, and without it another origin of
  // that site would be handed this copy and block it.  Never set for a
  // request without `Origin`.
  bool vary_origin = false;

  // The derived, WEAK validator for the bytes being served, and whether one
  // of the client's conditionals matched.  Empty when nothing is served,
  // and empty when the stored entry carries no content identity, for which
  // no validator is minted (see `ServeDerivedETag`).
  //
  // `not_modified` is set by `If-None-Match` against the derived tag on any
  // serve, and by `If-Modified-Since` against the origin's `Last-Modified` on
  // an ORIGINAL serve -- each on the plane whose validator this response
  // actually carries.
  GoogleString etag;
  bool not_modified = false;

  // The coding the served bytes are STORED in, as the `Content-Encoding`
  // token a seam emits: "gzip", "br", or EMPTY for bytes that are not coded.
  //
  // READ OFF THE STORED MASK of the entry being served, never off the
  // request: the label has to describe the bytes, and only the entry knows
  // what they are.  Static storage.  Set on every composed decision -- the
  // 304 included, whose `Vary` must be its 200's -- and empty on every
  // fall-through and on every identity or durable-original serve.  Only a
  // reader whose switch is on can produce a non-empty one.
  StringPiece content_encoding;

  // The emitted `Cache-Control`, built by the peer from the stored origin
  // state.
  GoogleString cache_control;

  // The emitted media type, and it DESCRIBES THE BYTES rather than reporting
  // the origin's field.  For an image whose served bytes are a format this
  // module can name, it is that format; everywhere else -- a non-image
  // entry, a format the sniff does not name -- it is the origin's
  // `Content-Type` carried verbatim, which is what that field is right for.
  // See ServeMediaTypeForServedBytes for why the served bytes and the mask's
  // format field are not the same question.
  GoogleString content_type;

  // How old the entry is NOW, in seconds, as the peer's freshness evaluator
  // computed it.
  //
  // EMITTED AS `Age` ON EVERY HIT, and not optional.  What goes out is a
  // `Cache-Control` carrying the entry's full remaining lifetime; a cache
  // downstream that is told `max-age=600` and not told the response is
  // already 500 seconds old will keep it for 1100 (RFC 9111 s5.1: a cache
  // that has the information MUST send `Age`).  The peer's own front end
  // emits it on every hit path for the same reason.  The value was already
  // being computed here and discarded.
  uint32_t age_seconds = 0;

  // The origin's `Last-Modified`, in seconds, or 0 when none was recorded.
  // ON THE ORIGIN PLANE, and therefore NOT emitted on an optimized serve:
  // reported here so a seam can put it on an ORIGINAL serve, where it is the
  // origin's own bytes and the validator is truthful.
  uint32_t origin_last_modified = 0;

  StringPiece body;
};

// The longest lifetime a downstream cache is given for an image variant served
// to a client whose viewport, density or Save-Data value it was not made for.
// The client's own variant is usually written within seconds, and from then on
// a cache must not keep answering with this one.  A short lifetime rather than
// an uncacheable response: when the client's own variant takes long or never
// comes, a cache that does not read `Age` (nginx proxy_cache) still absorbs
// the traffic and revalidates once a minute.  `Age` is sent as it is, so a
// cache that reads it (Varnish) finds a stand-in from an entry older than
// this already stale and passes such requests through; that costs it hits,
// never correctness.
inline constexpr uint32_t kServeDeviceFallbackMaxAgeSeconds = 60;

class RewriteStats;

// Moves the per-class split of the daemon-serve counter for one ANSWERED
// request.  `ps_content_type` is the peer's kPsContent* numbering
// (daemon_abi.h).  No-op for a null stats pointer.  css, js, image and
// other each move their own counter; html and anything unrecognized move
// nothing -- the caller's total already counted the request.
void RecordDaemonServedClass(RewriteStats* stats, int ps_content_type);

// What a port did with one answered request, as far as the size statistics
// need it.  Plain values the port already has; nothing is built for it.
struct DaemonServeSent {
  // The request is a GET.
  bool get_request = false;
  // The whole body went out with a 200: false for a 304 and for a HEAD.
  bool body_sent = false;
  // The size of that body.
  size_t body_size = 0;
  // The request has a Range header.  The port writes the whole body and the
  // server cuts it down afterwards, so the size above is not what went out.
  bool range_request = false;
  // The request's User-Agent (DaemonServeRequest::user_agent).  Borrowed.
  StringPiece user_agent;
};

// Counts one ANSWERED in-place request on the serve leg.  An optimized
// serve moves ipro_daemon_served and its per-class split; a durable-original
// serve (origin bytes from the volume) moves ipro_daemon_served_original
// only.  Exactly one of the two per answered request, 200/304/HEAD alike.
// No-op for a null stats pointer.  Never called with a kFallThrough
// decision: the ports return before counting a served request.
//
// It also adds the sizes of an optimized image, stylesheet or script whose
// body was sent to ipro_daemon_served_{image,css,js}_original_bytes and
// ..._optimized_bytes: what the response was made from, and the body sent.
// The rule is here, and not in the ports, so that they cannot differ:
//   - only an optimized serve of an entry the optimizer produced that
//     records the origin's length (0 means "not recorded");
//   - only a GET whose whole body went out, without a Range header and
//     without the module's own marker in the User-Agent
//     (ServedSavings::RecordOptimizerCacheServe);
//   - like is compared with like.  A body sent uncompressed is measured
//     against the origin's uncompressed length.  A stored compressed copy is
//     measured against the origin's size in that same compression when the
//     entry records it (0 is "not recorded" there too), and is not counted
//     when it does not: measuring it
//     against the uncompressed origin would credit the compression to the
//     optimization.
// A response is counted when it is handed to the server for sending, so one
// whose send fails afterwards is still counted.  At most two additions, no
// cache read and no allocation.
void RecordDaemonServeCounters(RewriteStats* stats,
                               const DaemonServeDecision& decision,
                               const DaemonServeSent& sent);

// ---------------------------------------------------------------------------
// The pure half.  No I/O, no peer handle: every rule below is testable
// without a cache, a socket or a server.
// ---------------------------------------------------------------------------

// The image-format and transfer-encoding fields of a capability mask.
uint32_t ServeImageFormat(uint32_t mask);
uint32_t ServeTransferEncoding(uint32_t mask);

// The alternate id a capability mask names: the mask's low byte.
uint8_t ServeAlternateIdForMask(uint32_t mask);

// True when `id` is in the peer's SENTINEL space: every sentinel id carries
// the reserved viewport value in bits 2-3, and no capability vector ever
// does.  The durable-originals class (kPsSentinelOriginal, 0x0C) is one of
// these.
//
// WHY THIS MODULE NEEDS THE PREDICATE FOR ITSELF rather than inheriting the
// peer's: a selection read cannot hand back a sentinel entry, but that guard
// lives in the peer's SELECTOR -- it skips the sentinel space outright and
// scores a stored sentinel id at zero -- not in anything that validates the
// mask on the way in.  The by-id retry bypasses all of that: it names ids
// DIRECTLY, derived from a mask this module normalized itself
// (ServeMaskWithIdentityEncoding touches only the encoding field).  A
// selection mask that ever carried viewport==3 would make the retry's
// format-normalized candidate land exactly on 0x0C -- the durable original's
// id -- and the retry would hand back ORIGIN BYTES as an optimized variant:
// kServeOptimized, the negotiated `Vary: Accept`, and the wrong serve class,
// all off one reserved value no classifier produces today.  Unreachable now
// by the peer's classifier invariant is exactly the class of reasoning a
// guard should not rest on (see the #747 review round), so the retry refuses
// sentinel ids by name instead of by reachability.
bool ServeAlternateIdIsSentinel(uint8_t alternate_id);

// `mask` with its image-format field forced to kOriginal.
uint32_t ServeMaskWithOriginalFormat(uint32_t mask);

// `mask` with its transfer-encoding field forced to identity.
//
// THIS IS APPLIED TO THE MASK THE SELECTION IS TAKEN AT, and it is a
// correctness fix rather than a tuning knob.  A real browser sends
// `Accept-Encoding: gzip, deflate, br`, so the peer's classifier returns a
// mask whose encoding field is brotli -- and the peer's scorer then prefers
// the stored BROTLI variant (an exact encoding match, +60) over its identity
// sibling (+5).  This arm cannot emit pre-compressed bytes (see
// ServeEncodingIsServable), so without normalization every request from every
// real browser is handed a variant this arm must refuse, and the URL falls
// back to the durable ORIGINAL: unoptimized bytes, served to the entire
// population this substrate exists for, with the fall-through counter never
// moving because a serve did happen.
//
// Normalizing at SELECTION time instead of refusing after the fact makes the
// peer do the right thing with no second scorer here: with the client's
// encoding field at identity, a stored non-identity variant is HARD
// disqualified by the peer's own rule (mismatched non-identity encoding
// scores 0), so the identity sibling is what comes back.  That sibling exists
// in the family for exactly this reason.
//
// The mask REPORTED for the request is still the classifier's own answer;
// only the mask the read is taken at is normalized, and both travel in the
// decision so a harness can see the difference.
//
// WITH THE READER'S SWITCH ON this normalization is skipped for a coding the
// request lists plainly, and the peer then returns the stored coded sibling
// when there is one and the identity sibling when there is not -- the same
// arithmetic, with identity as the floor.  See ServeSelectionMask.
uint32_t ServeMaskWithIdentityEncoding(uint32_t mask);

// True when a stored variant's image format is one this request advertised.
//
// THIS WAS THE DISQUALIFY THE PEER'S SCORER DID NOT HAVE, AND AT THE CURRENT
// PIN IT IS DEFENSE IN DEPTH.  The history is what makes the current state
// legible.  The peer's ScoreAlternate used to award nothing for a format
// mismatch and yet not refuse one: a variant matching on viewport, density,
// Save-Data and encoding still scored 200, so for a client that advertised
// WebP and a URL with only an AVIF variant, `ps_cache_read_best` returned the
// AVIF one and serving it emitted bytes in a format the client never said it
// could decode. The peer's own fix (a later release) hard-disqualifies a
// mismatched RASTER format in the scorer, so at the pinned daemon a family of
// WebP and AVIF variants no longer hands this module an AVIF one for a client
// that advertised neither -- with no compatible member it now selects nothing,
// and the arm falls through to the by-id read below. kSvg is the case the fix
// does NOT cover, deliberately: the peer awards a stored SVG variant its
// universal bonus whatever the client's format is, so an SVG variant still
// arrives here and is still refused by this predicate. That regime is what the
// retry below exists for.
//
// THE CHECK STAYS, and not out of caution.  Three reasons, none of which
// depend on the defect: the peer's scoring is not published contract and can
// move again in either direction, without this module noticing; the by-id
// retry a few lines down bypasses the scorer entirely, so it is the one path
// where an unservable entry can still arrive and the only thing that refuses
// it is this predicate; and a module that emits bytes a client cannot decode
// fails silently, which is the failure class worth paying a redundant check
// for.  What DID change is where its discriminating power is demonstrated:
// the serve-arm unit suite, whose stand-in reproduces the pre-fix scorer on
// purpose, rather than the parity rig, where the peer's fix now makes the
// branch unreachable.
//
// The rule is exact match, or the ORIGINAL format.  It is deliberately not
// "anything the client could probably handle": the mask records ONE format --
// the best the client advertised -- so "advertised WebP too" is not a fact
// this module has, and inferring it would be a second Accept parser
// disagreeing with the peer's in the cases nobody tests.  The original format
// is always servable because it is the format the origin sent for a URL the
// client asked for.  kSvg is never servable, because the mask cannot express
// a client that advertised it (the peer derives kSvg from nothing a client
// sends), and a serve loss is the correct cost of that.
//
// COMPLETENESS, and the arithmetic has TWO regimes rather than one.
//
// Among ordinary variants the refusal costs almost nothing, and at the pinned
// peer it is unreachable by them: a format-EXACT variant scores at least 1000
// while an incompatible one is hard-disqualified to 0, so the selection
// returns the compatible one whenever an exact one exists and returns nothing
// at all when it does not.  (Before the peer's fix an incompatible one capped
// at 200, which was still a losing score against an exact match -- the regime
// below is where that mattered.)
//
// kSvg IS THE EXCEPTION, and it is why this arm retries by id rather than
// simply falling through.  The peer's scorer awards a stored SVG variant
// +1200 UNIVERSALLY -- independent of the client's format -- plus the
// viewport, density and Save-Data bonuses unconditionally, so an SVG variant
// scores up to ~1400 and outranks every sibling in the family.  A refusal
// with no recovery would therefore make EVERY optimized variant of a
// vectorized URL unreachable: the WebP and AVIF siblings exist, are perfectly
// servable, and would never be returned.  So on a refusal the arm reads by
// exact id -- first the request's own (format-and-encoding) id, then its
// format-normalized one -- and both of those reads are reachable in exactly
// this case.
//
// SVG variants are worker-produced only and are not built by default; the
// optimizer builds them under its own vectorization mode. That makes this a
// configuration-reachable regime rather than a hypothetical one, which is the
// honest way to state it: rare, off by default, and catastrophic for the URLs
// it does apply to.
//
// What the refusal used to cost, after both retries: an ORIGINAL-format
// variant at some THIRD id -- a different viewport, say -- could score as
// little as 105 and lose to an incompatible variant at 200, so the arm
// refused what it was handed although a servable entry existed.  Recovering
// that from here would need a module-side re-selection over the whole
// alternate set, i.e. a second implementation of the peer's selector.  It is
// not needed: the peer's fix for the missing disqualify removes the case at
// the source, because an incompatible variant now scores 0 and cannot outrank
// the ORIGINAL-format one at 105.
bool ServeFormatIsAdvertised(uint32_t client_mask, uint32_t stored_mask);

// The media type that describes the BYTES being served, or an EMPTY piece
// when this module has nothing better to say than the origin's own field.
//
// WHY THE DECISION CANNOT JUST CARRY THE ORIGIN'S FIELD, which is what it
// used to do.  That field is right for an ORIGINAL serve and for a
// same-format re-encode, and it stops being right the moment the alternate
// handed back is in a different image format from the one the origin sent --
// which is the entire point of the format axis.  Three of three corpus image
// units served as an AVIF variant went out labelled `image/png`, and the same
// URL under `Accept: image/webp` returned RIFF/WEBP bytes, also labelled
// `image/png`.  The negotiation was correct on both halves -- the served
// format was one the request advertised, `Vary: Accept` was stamped -- and
// the response was still undecodable in the consumer, because a client
// decodes by the media type and a shared cache stores the mislabelling with
// it.
//
// WHY THE ANSWER IS THE BYTES AND NOT THE MASK'S FORMAT FIELD, which is the
// obvious source and is WRONG.  That field names the format slot a variant
// was derived FOR, not the format its content is in, and the two come apart
// in a case the corpus has seven of: the peer stores the ORIGINAL bytes in a
// converted-format slot when the conversion does not pay for itself (an
// animated GIF among them), so an entry at the AVIF id can hold GIF.  Reading
// the mask mislabels every one of those -- the same defect this rule exists
// to close, in the opposite direction, on responses that were correct before.
// It is not a peer bug: pick-smaller is the peer's own rule, and nothing in
// the ABI reports a stored entry's actual format.  The bytes do, they are
// already in hand, and they are what the client will decode.
//
// SNIFFED THE SAME WAY THE WIRE IS READ: the four raster formats this arm can
// serve, by their leading bytes.  Anything else -- an ICO, an SVG, a format
// this list does not name -- returns empty and the origin's field stands,
// which is the right answer for exactly those: the origin named a type this
// module cannot second-guess.
//
// EMPTY IS RETURNED, NOT THE ORIGIN'S FIELD, so the caller keeps the
// distinction between "this module can describe these bytes" and "the
// origin's answer stands".
StringPiece ServeMediaTypeForServedBytes(int ps_content_type, StringPiece body);

// True when a stored variant's transfer encoding is one this arm will emit.
//
// ONLY IDENTITY, and this is a correctness floor rather than caution.  A
// stored gzip or brotli variant is pre-compressed bytes; emitting them
// requires a `Content-Encoding` on the response, and the seams this arm
// serves through compress (or do not) downstream of it, by their own
// configuration.  An arm that handed compressed bytes to a seam that did not
// label them would produce a response no client can decode -- silently, and
// only for clients that advertised the encoding.
//
// WHAT THIS COSTS, corrected: it is a FLOOR and not the working path, and
// saying it "costs one optimized serve" was wrong in the way that matters.
// Every real browser advertises brotli, so on the naive path this refusal
// fired for the ENTIRE client population and each of those requests fell back
// to the unoptimized durable original -- a serve, so the fall-through counter
// never moved and nothing looked wrong.  The fix is upstream of the refusal:
// the selection mask is normalized to identity, so the peer disqualifies
// pre-compressed variants itself and returns the identity sibling.  Reaching
// this predicate at all now means a by-id read produced something the peer's
// own scoring would not have, and the cost is genuinely one serve.
//
// THIS IS THE SWITCH-OFF RULE, and it stays the rule for every reader whose
// switch is off.  The four-argument overload below is the one the arm asks.
bool ServeEncodingIsServable(uint32_t stored_mask);

// The `Content-Encoding` tokens for the two stored codings.
inline constexpr char kServeContentEncodingGzip[] = "gzip";
inline constexpr char kServeContentEncodingBrotli[] = "br";

// The `Content-Encoding` token for a stored mask's transfer-encoding field:
// "gzip", "br", or EMPTY for identity -- and empty for the reserved value,
// which names no coding and is never served.  The token comes from the
// ENTRY, never from the request: it labels bytes, and only the entry knows
// what its bytes are.
StringPiece ServeContentEncodingToken(uint32_t stored_mask);

// True when `accept_encoding` lists `coding` by NAME with a weight above
// zero, and false otherwise -- including for every input this module cannot
// read with certainty.
//
// A SECOND READING OF THE HEADER, deliberately, and only ever a narrowing
// one.  The peer's classifier answers one coding per request and is the
// source of the selection; this check decides whether this module may LABEL
// bytes with that coding, which is the one place a wrong answer is
// undecodable bytes on the wire.  The classifier at the current pin reads
// `br;q=0;level=5` and `br;q=00` as accepting brotli and a lone `*` as
// brotli; none of those is a client that said it decodes brotli by name.
// Every disagreement therefore resolves to identity, which every client
// decodes and which is exactly what this module served before it could
// serve anything else.
//
// The rule: a comma-separated element whose name (trimmed, case-insensitive)
// equals `coding`; if it carries a `q` parameter, that parameter must be an
// RFC 9110 qvalue -- "0" with up to three decimals, or "1" with up to three
// zero decimals -- above zero.  Any malformed or zero weight on an element
// for `coding` makes the whole answer false, wherever else the coding is
// listed.  The weight is the parameter whose name is `q` (case-insensitive);
// RFC 9110 allows whitespace around the `;` before it but none around its
// `=`, so `q =0`, `q\t=1`, a bare `q` and a `q=` without a qvalue are all
// malformed weights, and refused.  The wildcard `*` never counts.
bool ServeAcceptEncodingAdvertises(StringPiece accept_encoding,
                                   StringPiece coding);

// True for the content classes a stored coded copy may be served for:
// stylesheets, scripts and images.  HTML stays uncoded: the ports' HTML
// paths read response bodies, and they inflate gzip and deflate only.
bool ServeEncodedContentClass(int ps_content_type);

// The mask the selection is taken at.
//
// Switch OFF: the classifier's answer with the transfer-encoding field
// normalized to identity, exactly as before; see
// ServeMaskWithIdentityEncoding.  Switch ON: the classifier's answer
// unchanged when its coding is gzip or brotli AND the request lists that
// coding plainly (ServeAcceptEncodingAdvertises); otherwise the same
// identity normalization.  No other axis is touched in either case.
uint32_t ServeSelectionMask(uint32_t client_mask, StringPiece accept_encoding,
                            bool serve_stored_encodings);

// True when a stored entry's coding may go out for this selection.
//
// Identity, always.  A coded copy only with the switch on, only in the
// coding the selection kept -- which is the coding the request listed --
// and only for the classes ServeEncodedContentClass names.  An IMAGE only
// from the original-format slot: the served media type is corrected by
// sniffing the body (ServeMediaTypeForServedBytes), which cannot see
// through a content coding, so a coded copy in a converted-format slot
// would go out under the origin's media type.  The worker writes coded
// image copies for SVG only, and an SVG URL's copies sit in that slot.
// Anything else is refused, and the by-id retry then reaches the identity
// sibling.
bool ServeEncodingIsServable(uint32_t stored_mask, uint32_t selection_mask,
                             int ps_content_type, bool serve_stored_encodings);

// The largest body httpd's compressor passes through UNCOMPRESSED, and
// therefore the largest body it says nothing about `Accept-Encoding` for.
//
// MIRRORED, NOT BOUND, exactly like the peer mask layout in daemon_abi.h,
// and stated as one because a mirror is a weaker guarantee than a binding.
// mod_deflate skips a response it can already see is smaller than what
// compressing it would ADD -- the gzip header (10), the gzip trailer (8),
// and 50 bytes it budgets for the `Content-Encoding` and `Vary` fields and
// the ETag suffix it appends -- and it takes that shortcut BEFORE the line
// that states the axis.  So a body of 68 bytes or less goes out with no
// `Vary: Accept-Encoding` at all, and one of 69 bytes goes out with it.
//
// THE SHORTCUT ONLY REACHES A RESPONSE WHOSE WHOLE BODY IS ALREADY IN HAND,
// which is what makes it visible on this path and not on the classic one:
// this seam writes the entry's bytes in one go, the compressor sees the end
// of the response on its first call and takes the measurement; a streaming
// serve hands it the first buckets with no end in sight, the shortcut is
// skipped and the axis is stated whatever the length turns out to be.
inline constexpr size_t kServeCompressorPassThroughBytes = 68;

// The media type the serving layer's compressor will be given for this
// response, which is the one the `Vary` composition has to be asked about.
//
// NOT THE REQUEST'S INHERITED TYPE, and the difference is load-bearing on
// exactly the responses this arm exists for.  The 200 leg writes the response
// headers before it attaches the compressor, and writing a `Content-Type` is
// what sets the request's own -- so the attach tests the DECISION's string
// whenever the decision has one.  A substrate serving a format-converted
// variant is where the two disagree, and they can disagree about whether the
// compressor is attached at all: a stylesheet is handed to it, a converted
// image is not.  Asking about the inherited type would state the encoding
// axis for a response the compressor never sees, or omit it for one it does.
//
// `request_media_type` -- the serving layer's own type for this request, and
// null is an ordinary value -- is the answer only where the decision carries
// none, which is exactly the case no `Content-Type` is written for either, so
// the compressor really does see the inherited one.
const char* ServeCompressorMediaType(const DaemonServeDecision& decision,
                                     const char* request_media_type);

// The `Vary` field value for one serve from this substrate, composed in ONE
// PLACE FOR BOTH LEGS of the response.  Empty means emit no `Vary` at all.
//
// THE DEFECT THE SINGLE CALL SITE EXISTS TO PREVENT, because it is not
// hypothetical: the two legs used to compose this field independently and
// disagreed on the wire.  A 200 carried `Vary: Accept, Accept-Encoding` --
// `Accept` from this arm, `Accept-Encoding` from the compressor the serving
// seam hands the body to -- and the 304 that revalidated it, same URL, same
// entry, same validator, seconds later, carried `Vary: Accept`.  A cache
// updates its stored response's header fields from a 304 (RFC 9111 4.3.4),
// so a cache that had stored the 200 under a key including the encoding
// dimension was then told the response varies on `Accept` alone and could
// afterwards hand it to a client whose encoding capabilities differ.  The
// direction of that loss is the dangerous one: NARROWING a cache key after
// the fact, not widening it.
//
// `handed_to_compressor` is whether the serving seam will pass THIS
// response's body to the compressor -- a question about the media type
// being served, which is the seam's to answer and not this module's.
//
// WHY THE ENCODING TOKEN IS COMPOSED HERE ONLY ON THE 304 LEG.  On the 200
// leg the compressor is the emitter and stamps the token itself; composing
// a second copy here would put two emitters on one field, which is the
// condition a duplicated token is the symptom of and which no set-based
// reader of the response can see.  On the 304 leg there is no body, the
// compressor takes its pass-through shortcut on a zero-length response and
// states nothing, and this is the only emitter left.  So the token is
// composed against the SAME two facts the compressor decides on -- the
// media type, and the length of the representation being revalidated -- and
// the two legs agree by construction rather than by coincidence.
//
// WHAT THIS DOES NOT REPRODUCE, stated rather than left to be discovered.
// The compressor has SEVERAL early-outs that all sit in front of the line
// that states the axis, and every one of them suppresses the token on the
// 200 while this composition still states it on the 304.  Known members, and
// the list is explicitly PARTIAL -- it is the suppressors visible in the
// compressor's decision preamble at the time of writing, not a proof that
// there are no others:
//
//   * a DIFFERENT compressor on the response (a second output filter, a
//     front proxy) or this one turned off per request (`no-gzip`,
//     `gzip-only-text/html`);
//   * an existing content encoding.  THIS ONE IS REACHABLE, and the earlier
//     claim that it was not was simply wrong: the compressor reads the
//     request's own `Content-Encoding` -- which a suffix mapping
//     (`AddEncoding`) sets from the URL, with nothing to do with what this
//     arm stored -- and the error-header table beside it.
//     ServeEncodingIsServable governs the TRANSFER ENCODING OF THE STORED
//     VARIANT, which is a different question and does not close this one;
//   * compression already applied at the transport layer;
//   * a subrequest, a `204`, or a response carrying a `Content-Range`.
//
// THE DIRECTION OF EVERY ONE OF THEM IS THE SAFE ONE: the 200 says nothing
// about the encoding axis and the 304 says the response varies on it, so a
// cache updating its stored headers from the 304 WIDENS its key.  That costs
// a cache split; it cannot serve one client's representation to another,
// which is what the narrowing direction this composition exists to close
// does.
GoogleString ServeVaryFieldValue(const DaemonServeDecision& decision,
                                 bool handed_to_compressor);

// The request-header tokens of the `Vary` field that the SELECTION owes,
// without the encoding axis: kPsImageSelectionVary when
// `vary_image_selection`, else "Accept" when `emit_vary_accept`, else empty;
// then "Origin" when `vary_origin`.  Every port's composition starts from this (Apache
// through ServeVaryFieldValue, nginx through ServeVaryFieldValueOnBothLegs,
// IIS in ComposeIisServeResponse), so the set the response names is the set
// the classifier read on every port.
//
// THE RULE, stated once.  An image variant is selected by exactly the
// headers kPsImageSelectionVary names -- the four the peer's classifier
// (DaemonAbi::Classify) reads less `Accept-Encoding`, which never moves an
// image selection because image variants are stored uncoded, plus
// `Sec-CH-DPR` (ApplySecChDprHint) -- and a negotiated image serve names
// exactly those.  The encoding token is the per-leg compositions' business.
// A non-image serve and a durable original name none of them, unless the
// origin itself declared `Accept`.  The list is the peer's, so a cache in
// front of this server keys a response as it would one from the peer's own
// front end; tools/ci/check_image_selection_vary.py fails when they drift.
GoogleString ServeVarySelectionTokens(const DaemonServeDecision& decision);

// The `Vary` field value for a port whose compressor's eligibility cannot be
// read from the arm, composed ONCE and stated on BOTH legs of the response.
//
// WHY THIS EXISTS NEXT TO THE PER-LEG COMPOSITION ABOVE.  The per-leg shape
// is only sound when the arm can mirror the compressor's decision exactly --
// the media type AND the body-length floor the compressor states the
// encoding axis for.  On nginx neither is reachable: the compressor is the
// core gzip header filter, which decides AFTER this module has composed its
// headers, and its eligibility rules -- `gzip_min_length` (default 20, not
// the per-leg composition's mirrored 68), the configured `gzip_types`,
// `gzip_vary`, an operator override of any of them -- cannot be consulted or
// influenced from here. Every case the mirror cannot see narrows the key on one
// leg against the other, and narrowing is the dangerous direction (see above).
//
// So this composition states the encoding token on both legs whenever the
// served media type is compressible, with NO size floor: the 200 and the
// 304 carry the same token set by construction, independent of anything an
// operator can configure.  The port keeps the server from stating the token
// a second time on a gzip-eligible 200 -- on nginx the module's filter that
// runs after the compressor withdraws the compressor's own `Vary` stamp
// whenever the module's value already lists the token -- so the response
// carries ONE `Vary` line on either leg.
//
// `compressible_media_type` is the caller's answer for the SERVED media type
// (the decision's own, else the serving layer's), as the port defines
// compressibility -- on nginx: named by ContentType::IsCompressible() or
// present in the module's own gzip_types list.
//
// ONE ACCEPTED RESIDUAL, stated rather than left to be discovered: an
// operator-written `gzip_types` can still name a type this predicate does
// not, and the 200 then carries the server's token while the 304 states
// none.  Chasing the operator's additions would reintroduce the mirroring
// this shape exists to avoid, so it is left: the only narrowing left is one
// the operator asked for by hand.
GoogleString ServeVaryFieldValueOnBothLegs(const DaemonServeDecision& decision,
                                           bool compressible_media_type);

// The weak validator for a cache-HIT response.
//
// THE SHAPE IS THE OPTIMIZER'S, byte for byte, and it has to be: the same
// URL may be served by this module on one host and by the optimizer's own
// front stage on another, and a client that revalidates across them must not
// be handed two different tags for the same representation.  What goes into
// it -- the full capability mask, the entry's flag byte, a 64-bit identity of
// the SOURCE content, and the served length -- is what makes the tag
// per-REPRESENTATION rather than per-URL: two encodings of one source differ
// in the mask, and an entry stored with the origin-negotiates marker must not
// validate against one stored without it, because the two are served under
// different cache keying.
//
// `origin_html_hash` is the entry's stamped 32-byte source binding, or null
// when it carries none; `origin_etag` and `origin_last_modified` are the
// origin's own validators as stored.  When none of the three is present the
// result is EMPTY.  Nothing then ties a validator to the content: a tag
// built from the mask, the flags and the length alone would keep confirming
// a client's copy of bytes that changed, re-optimized to the same length.
// No tag means no validator, and a conditional request is answered with a
// full response, never a 304.
//
// The result is always WEAK (`W/`), and never the origin's own tag: this
// module cannot promise byte-identity across re-optimizations of one source,
// and stamping an origin validator on optimized bytes would put two planes'
// validators on one representation.
GoogleString ServeDerivedETag(uint32_t full_mask, uint8_t flags,
                              const uint8_t* origin_html_hash,
                              StringPiece origin_etag,
                              uint32_t origin_last_modified,
                              size_t body_length);

// The validator for the one serve that emits the ORIGIN's own bytes (the
// durable original, read by id): the origin's stored ETag in weak form --
// `W/` plus the opaque tag, whatever weakness marker it carried (a
// lower-case `w/` names the same weak tag and is normalised).  Empty when
// the origin sent no ETag, and empty when what it sent is not a
// well-formed entity-tag (an unquoted value): the header this arm emits is
// always valid, and quoting the unquoted bytes would mint a validator the
// origin itself would not confirm.  The origin's `Last-Modified` is
// emitted on that serve and `If-Modified-Since` answers conditionals over
// it.  Weak because this
// module cannot promise the optimizer will not have a variant for the URL
// on the next request: a strong tag would let a client skip revalidating
// exactly when the answer is about to change planes.
GoogleString ServeOriginPlaneETag(StringPiece origin_etag);

// True when the client's `If-None-Match` is satisfied by the validator THIS
// ARM derived (RFC 9110 13.1.2), so the serve answers 304.
//
// The field is `*` or a comma-separated list of entity tags.  The list is
// split on commas OUTSIDE quotes only: etagc includes the comma, so a tag
// such as "v1,gz" is one member.  A member is an optional `W/` and a quoted
// opaque tag; a member that is not well formed (unquoted, unterminated) is
// ignored and never invalidates the others.  Members are compared, under the
// weak comparison RFC 9110 requires for GET, against `derived` and against
// nothing else -- never against the origin's stored ETag on the other plane.
//
// `*` as the WHOLE field value is satisfied whenever a representation is
// being served, even one that carries no validator (`derived` empty): RFC
// 9110 makes the condition false when a current representation exists.  The
// caller asks only after selection, freshness and the declines, so there is
// one.  A `*` inside a list is malformed and ignored.
bool ServeDerivedValidatorMatches(StringPiece if_none_match,
                                  StringPiece derived);

// True when the client's `If-Modified-Since` says it already has the
// representation stored at `origin_last_modified` (a Unix timestamp).
//
// ORIGIN PLANE ONLY, and the caller is responsible for asking it only where
// this arm is emitting `Last-Modified` -- see DaemonServeRequest.  An
// unparseable date is not a match: RFC 9110 requires an invalid
// `If-Modified-Since` to be ignored, and ignoring it means serving the
// response, never a 304.
bool ServeOriginDateIsUnmodified(StringPiece if_modified_since,
                                 uint32_t origin_last_modified);

// Whether the request's own freshness directives ask for a forced reload.
// Consulted only when the reader's set_ignored_client_directives leaves
// reload-files out.
//
// Directives are parsed, not searched for: the field is split on commas
// outside quotes, names compare case-insensitively, and an argument may be a
// token or a quoted string.  True for `no-cache` and for `max-age=0` (any
// spelling of zero: `0`, `00`, `"0"`).  `Pragma: no-cache` counts only when
// the request carries no `Cache-Control` field (RFC 7234 5.4).  `max-age`
// above zero, `min-fresh` and `max-stale` are request preferences or
// permissions this arm does not act on: it never serves a stale entry, and
// the optimizer's own front end ignores them as well.
bool ServeRequestForcesRevalidation(StringPiece cache_control,
                                    StringPiece pragma);

// ---------------------------------------------------------------------------
// The I/O half.
// ---------------------------------------------------------------------------

// How often this process looks for a lost optimized copy of one URL, and how
// often it asks the optimizer for one it found.
//
// TWO QUESTIONS, TWO TABLES, and the split is what keeps a busy server from
// silencing a URL that really lost its copy:
//
//   ShouldLook  -- "has this URL been looked at during the last
//                  kIntervalSeconds?"  Asked on every durable-original serve
//                  of a stylesheet or script, lost or not, so it sees every
//                  URL the server has.  It only saves work: answering "yes,
//                  look" too often costs one extra read, never a missed one.
//   AdmitAsk    -- "has the optimizer been asked for this URL during the
//                  last kIntervalSeconds?"  Entered ONLY after a look found
//                  the copy lost, so nothing but lost URLs can occupy it.
//
// FIXED SIZE, NO SWEEP.  Each table is kSlots entries of a 64-bit hash of the
// URL and a second.  A URL has exactly two places it can sit in (one pair,
// picked by its hash); a URL that is not remembered takes an empty place of
// its pair or else replaces the entry that has been there longer.  Every
// operation is two reads and one write under a mutex.  Memory never grows
// with the number or length of URLs, and no URL text is stored.
//
// WHAT OTHER URLS CAN AND CANNOT DO TO A URL.
//   * Push it out.  Three or more URLs live in one pair: the oldest is
//     forgotten, and is then looked at, or asked for, again before its
//     window ran out.  MORE looks or asks, bounded by the request rate and
//     absorbed by the optimizer's own per-URL window; so "once per window"
//     is the normal case, not a guarantee.
//   * Be taken for it.  Only a URL with the SAME 64-bit hash is treated as
//     the same URL, and would hold a look or an ask back while its own
//     window is live.  The hash is SipHash-2-4 under a 128-bit key drawn
//     once per process and never shown to anyone: without the key such a
//     URL cannot be constructed, and two given URLs coincide by chance once
//     in 2^64.  A hash that merely mixed a seed in would not do -- pairs of
//     URLs that collide under every seed can be built for it.
// There is no other way for one URL to affect another: no state in which a
// URL is refused because other URLs are busy.
//
// The URL is hashed as the cache names it (UrlKey), so the spellings of one
// entry's host are one URL here too.  A clock that stepped backwards admits:
// a window is never extended by a clock change.
//
// Thread-safe.  One instance per process (ProcessDaemonHealNotifyLimiter);
// tests construct their own with a fixed key.
class DaemonHealNotifyLimiter {
 public:
  static constexpr int64 kIntervalSeconds = 10;
  // Entries per table: kSlots / 2 pairs.
  static constexpr size_t kSlots = 1024;

  // Draws the hash key from the system's random source.
  DaemonHealNotifyLimiter();
  // A fixed key, for tests that need the same placement on every run.
  explicit DaemonHealNotifyLimiter(uint64 test_key);
  DaemonHealNotifyLimiter(const DaemonHealNotifyLimiter&) = delete;
  DaemonHealNotifyLimiter& operator=(const DaemonHealNotifyLimiter&) = delete;

  // The URL as this limiter knows it: the keyed hash of the site, scheme,
  // host and path, with the host taken the way the cache key takes it
  // (letters lowercased, one trailing dot and a default port dropped).  The
  // same URL in two sites is two keys, as it is two entries.  Allocates
  // nothing.
  uint64 UrlKey(StringPiece site, StringPiece scheme, StringPiece hostname,
                StringPiece url) const;

  // True when the URL has not been looked at during the last
  // kIntervalSeconds (as far as its places remember), and records the look.
  bool ShouldLookKey(uint64 url_key, int64 now_seconds);

  // True when the optimizer has not been asked for the URL during the last
  // kIntervalSeconds (as far as its places remember), and records the ask.
  // Call it only for a URL whose optimized copy was found lost.
  bool AdmitAskKey(uint64 url_key, int64 now_seconds);

  // The same two questions for a URL given as text, hashed exactly as
  // written ("<site>\nscheme://host/path", the host already in the cache's
  // form).
  bool ShouldLook(StringPiece key, int64 now_seconds);
  bool AdmitAsk(StringPiece key, int64 now_seconds);

 private:
  struct Slot {
    uint64 key_hash = 0;
    int64 second = 0;
    bool used = false;
  };

  uint64 Hash(StringPiece key) const;
  // The one operation both tables share; mutex_ must be held.
  static bool Take(Slot* table, uint64 key_hash, int64 now_seconds);

  uint64 key0_ = 0;
  uint64 key1_ = 0;
  std::mutex mutex_;
  Slot looked_[kSlots];
  Slot asked_[kSlots];
};

// The limiter every serving seam of this process shares.  Never destroyed.
DaemonHealNotifyLimiter* ProcessDaemonHealNotifyLimiter();

// Reads the shared cache for one request and composes the response state.
//
// Holds the peer's read result for as long as it lives, because the served
// bytes borrow from it.  One instance serves one request.
class DaemonServeReader {
 public:
  // Neither `abi` nor `cache` is owned; both must outlive this object.
  // `cache` may be null, which yields a fall-through and is not an error.
  DaemonServeReader(const DaemonAbi* abi, void* cache);
  ~DaemonServeReader();

  DaemonServeReader(const DaemonServeReader&) = delete;
  DaemonServeReader& operator=(const DaemonServeReader&) = delete;

  // Selects, composes and returns the decision.  `now_seconds` is the
  // serving clock.  Call once.
  DaemonServeDecision Serve(const DaemonServeRequest& request,
                            int64 now_seconds);

  // Whether this reader may hand out the optimizer's STORED compressed
  // copies -- the gzip and brotli siblings it writes next to each optimized
  // stylesheet, script and image.  Off unless a seam turns it on from its
  // port's directive, before Serve().  A reader setting rather than a
  // request field on purpose: the request's capability fields are request
  // headers and nothing else, and this switch moves only the coding the
  // bytes go out in, which the response labels.
  void set_serve_stored_encodings(bool on) { serve_stored_encodings_ = on; }

  // The client directives that change nothing here, a mask of
  // ClientDirectiveBit (IgnoreClientDirectives, for the location or directory
  // of the request).  With reload-files in it, which is the default, a request
  // that asks for a forced reload (see ServeRequestForcesRevalidation) is
  // served from the optimizer's cache like any other, which is also how the
  // optimizer's own front end treats a resource by default.  Without it, such
  // a request falls through to the origin.
  void set_ignored_client_directives(int mask) {
    ignored_client_directives_ = mask;
  }

  // Whether a request carrying `Origin` falls through rather than being
  // answered with a copy that has no `Access-Control-Allow-Origin`
  // (daemon_serve_reason::kCorsRequest).  On unless a seam turns it off from
  // InPlaceCorsGuard, the switch the classic in-place path obeys for the same
  // decision.
  void set_cors_guard(bool on) { cors_guard_ = on; }

  // What tells this reader that an admin purge covers an entry: an entry
  // stored at or before the purge falls through (daemon_serve_reason::
  // kPurged), whether it is an optimized copy or the durable original.
  // Borrowed; must outlive the reader.  Unset, no entry is checked.
  void set_purge_fence(DaemonPurgeCheck* fence) { purge_fence_ = fence; }

  // The answer must be the durable original, as when the origin says
  // `no-transform`: no variant is looked for and none is asked for.
  void set_original_only(bool original_only) { original_only_ = original_only; }

  // Lets this reader recognise a lost optimized copy while it serves the
  // durable original (DaemonServeDecision::lost_optimized_copy).  Borrowed;
  // must outlive the reader.  Unset -- the default, and every port that has
  // not opted in -- the reader makes no extra read and never reports one.
  void set_heal_notify_limiter(DaemonHealNotifyLimiter* limiter) {
    heal_limiter_ = limiter;
  }

 private:
  // Frees whatever read result is held.
  void Release();

  // Reads one entry, replacing whatever is held.  Returns the peer's status.
  int ReadBest(const DaemonServeRequest& request, uint32_t mask);
  int ReadById(const DaemonServeRequest& request, uint8_t alternate_id);

  // Reads the durable original by id and hands back its WHOLE flags byte
  // through `*flags`.  Returns the peer's read status and holds nothing
  // afterwards; `*flags` is zero on any status but kPsOk.
  //
  // THE BYTE IS THE ORIGIN'S STATEMENTS ABOUT THIS URL, and every one of them
  // is a property of the entry the writer stamped rather than of whatever the
  // arm ends up serving.  Two consumers, and both need this read rather than
  // the held result:
  //
  //   kPsFlagOriginHeadersNotReproducible -- the decline.  Read here and
  //     nowhere else, structurally: the optimizer's variants are built with a
  //     clear flags byte whatever the original's state, so a check taken on a
  //     SELECTION result reads clear for every marked URL and reports a
  //     permanent, silent all-clear.
  //   kPsFlagOriginVariesAccept -- clause (ii) of the `Vary` biconditional.
  //     The SAME hazard, and it bit once: sourced from the held result, an
  //     optimized serve of a non-image entry read the variant's clear byte and
  //     dropped the origin's `Vary: Accept` -- silently, on exactly the class
  //     the record arm now admits BECAUSE the serve arm reproduces that header.
  //
  // The by-id reads in RetryByExactId are VARIANT ids and are deliberately not
  // a flag source for either.
  //
  // IT IS TAKEN BEFORE THE SELECTION, and it has to be.  A marked URL must be
  // declined whether or not an optimized variant exists for it -- the variant
  // is precisely the thing that would have been served with the origin's other
  // headers missing -- so the question cannot wait until the arm knows what it
  // would otherwise have served.  The selection replaces whatever result is
  // held, so the answer cannot be carried forward in the held result either.
  //
  // The status is returned so the caller can reuse it: a key with no durable
  // original is not asked twice.  What remains is one extra read on the path
  // that ends up SERVING the original, which is the honest cost of asking a
  // question about one entry before reading another -- and it is now paying
  // for two answers rather than one.
  // `cc_flags` is the original's kPsCcOrigin* word, read for `no-transform`.
  int ProbeOriginalFlags(const DaemonServeRequest& request, uint8_t* flags,
                         uint16_t* cc_flags);

  // After a refusal, asks for a servable variant BY NAME rather than by
  // score.  Returns kPsOk with a usable entry held, or kPsErrNotFound with
  // nothing held.  See the kSvg discussion on ServeFormatIsAdvertised.
  // `uncoded_only`: the floor refused the selected coded copy for its
  // content class, so no coded id is worth a read.
  int RetryByExactId(const DaemonServeRequest& request,
                     DaemonServeDecision* decision, bool uncoded_only = false);

  // Fills the response state from the held result.
  //
  // `original_flags` is the DURABLE ORIGINAL's flags byte, from the by-id
  // probe, and it is a separate parameter rather than a read off the held
  // result because on an optimized serve the held result is a VARIANT and a
  // variant's flags byte is clear by construction.  Everything else here is a
  // property of the entry being served; the origin's own statements are
  // properties of the entry the writer stamped, and only one of the two is in
  // `result_` at a time.  Passed rather than cached in a member so that its
  // provenance is visible at both call sites and cannot go stale.
  void Compose(const DaemonServeRequest& request, int64 now_seconds,
               bool negotiated, uint8_t original_flags,
               DaemonServeDecision* decision);

  // Whether the entry behind a durable-original serve holds the optimizer's
  // gzip copy of an optimized copy that is itself absent, AND the optimizer
  // has not been asked for this URL during the current window.  Reads
  // through the peer independently of the held result, so the served body
  // is untouched.  The read is a real one: it counts as a hit on the gzip
  // copy and pays its checksum, normally once per URL per window per process
  // (DaemonHealNotifyLimiter::ShouldLookKey).  See DaemonServeDecision.
  //
  // `no_worker_copy_seen`, when given, is set true only when the gzip look
  // RAN and found no optimizer-written copy: the evidence that a stylesheet
  // or script really is original-only.  A look the limiter skipped, a read
  // error, or a worker-written copy (a lost copy, or already-minimal
  // content) leaves it false.
  bool LostOptimizedCopy(const DaemonServeRequest& request,
                         const DaemonServeDecision& decision, int64 now_seconds,
                         bool* no_worker_copy_seen = nullptr) const;

  const DaemonAbi* abi_;
  void* cache_;
  void* result_ = nullptr;
  bool serve_stored_encodings_ = false;
  int ignored_client_directives_ = kDefaultIgnoredClientDirectives;
  bool cors_guard_ = true;
  DaemonHealNotifyLimiter* heal_limiter_ = nullptr;
  DaemonPurgeCheck* purge_fence_ = nullptr;
  bool original_only_ = false;
};

// The peer's serve-stats mmap, opened lazily and held for the process.
//
// LAZILY, because the worker is the sole CREATOR of that file and a server
// that starts first would otherwise decide once, at startup, that there is no
// serve-stats surface and never look again.  Opened, never created: a front
// end that created one would author a second file the worker does not write.
//
// EXACTLY ONE CLASS PER RESPONSE.  The peer's recorder partitions serves into
// five disjoint classes and counts a value that is not one of them in a
// separate "unrecognised" total, so a double call for one response does not
// error -- it silently breaks the partition the counters exist to provide.
// Record() is therefore called once, from the one place that knows the whole
// response's outcome.
//
// BACK-PRESSURE IS OBSERVE-ONLY AT THIS REVISION, and the shape says so: the
// peer's back-pressure channel here is PS_SERVE_FLAG_NOTIFY_SUPPRESSED, which
// reports that a front end's OWN cooldown or dedup suppressed a request it
// would otherwise have made.  This arm has no such cooldown, so it has
// nothing truthful to report on that channel and always passes
// kPsServeFlagNone.  Nothing in this module branches on back-pressure.
class DaemonServeStats {
 public:
  // Neither `abi` nor the path is owned; `abi` must outlive this object.
  DaemonServeStats(const DaemonAbi* abi, StringPiece cache_path);
  ~DaemonServeStats();

  DaemonServeStats(const DaemonServeStats&) = delete;
  DaemonServeStats& operator=(const DaemonServeStats&) = delete;

  // Records ONE classified serve.  A no-op while the worker has not created
  // the file, which is an ordinary state and not an error.
  //
  // Thread-safe; the open happens once per object however many threads race
  // for it.
  void Record(int serve_class);

  // Records ONE worker-processed serve HIT: the per-type original/optimized
  // byte totals and the hit count, with the SVG-served counter answered from
  // `mask` (0 skips it).  The GATE is the caller's -- serve class
  // kPsServeClassOptimized, a worker-produced entry, a recorded origin
  // content length; this object owns the open, not the verdict.  Same
  // absent-file terms and threading as Record().
  void RecordHit(int content_type, uint64_t original_bytes,
                 uint64_t optimized_bytes, uint32_t mask);

  // The same, attributed to `host` -- the host the response was served for
  // -- where the installed optimizer takes one (see
  // DaemonAbi::ServeStatsRecordHitForHost).  An empty host, or an optimizer
  // from before per-host serve savings, records exactly what the form above
  // records.  One record per call either way.
  void RecordHit(int content_type, uint64_t original_bytes,
                 uint64_t optimized_bytes, uint32_t mask, StringPiece host);

  // The same, also accounted in the split of the saving into what the served
  // encoding saved and what the rewrite saved, against `encoded_origin_bytes`
  // (the entry's recorded encoded origin size).  An optimizer from before the
  // split records exactly what the host form records.  One record per call.
  void RecordHitSplit(int content_type, uint64_t original_bytes,
                      uint64_t encoded_origin_bytes, uint64_t optimized_bytes,
                      uint32_t mask, StringPiece host);

  // Whether the mmap is currently open.  Test seam and evidence only.
  bool open() const { return handle_ != nullptr; }

 private:
  // How many recorded serves pass between attempts to open a file that is
  // not there yet.
  //
  // A LATCH WOULD BE WRONG HERE, and the failure is silent.  The worker is
  // the sole CREATOR of the serve-stats file, and a server that came up
  // first would decide once, on its first serve, that there is no such
  // surface -- and then never look again for the life of the process, so a
  // worker that started a second later would show zero serves for ever.
  // Retrying on EVERY serve is the other extreme: an open syscall per
  // request for as long as the worker is down.
  static constexpr int kReopenInterval = 64;

  // The lazy open, shared by both recorders.  mutex_ must be held.
  bool EnsureOpenLocked();

  const DaemonAbi* abi_;
  const GoogleString cache_path_;
  std::mutex mutex_;
  void* handle_ = nullptr;
  int since_attempt_ = 0;
  bool attempted_ = false;
};

class DaemonAdapter;
class Variable;

// The ONE place in this tree from which a serving seam may construct a
// daemon-side serve reader -- the counterpart of the record arm's factory,
// and held to the same rule: nullptr is returned WITHOUT constructing a
// reader first and discarding it.
//
// Returns nullptr unless the adapter's health says the daemon owns the
// in-place cache for this server AND this process has a usable handle on its
// volume.  The caller owns the returned reader; the served bytes borrow from
// it, so it must outlive the response.
//
// WHICH FACTORY FOR WHICH PORT.  MakeDaemonServeReaderIfReady obtains the
// handle through RecordCacheForRequest(), which returns the published handle
// without taking the lock and, when no handle is open, performs the open
// only if it wins a try-lock; a caller that loses it goes to the origin
// instead of waiting.  That is right for a port whose request thread may
// do the open itself (Apache and IIS).  MakeDaemonServeReaderIfOpen obtains
// it through
// RecordCacheIfOpen(), which never opens, never waits, and logs nothing when
// there is no handle: the only choice for a caller that must not block, like
// nginx's event-loop thread.  The open itself stays with RecordCache(); such
// a port primes it from a worker thread and reads the handle here.
//
// The returned reader BORROWS the handle; nothing in it keeps the handle
// open.  The handle is READ here, not leased: a port that closes it
// explicitly (the adapter's CloseRecordCache) must do so after the last
// reader is destroyed AND with no call to this factory able to be in flight
// -- a close that races the factory hands the next reader a closed handle.
// On a single-threaded port both follow from closing on the same thread,
// after the last request.  A read result must be released before the cache
// it came from is closed (daemon_abi.h), and
// DaemonServeReader::~DaemonServeReader is what releases it.
DaemonServeReader* MakeDaemonServeReaderIfReady(DaemonAdapter* adapter);

DaemonServeReader* MakeDaemonServeReaderIfOpen(DaemonAdapter* adapter);

// Number of daemon serve readers this process has ever CONSTRUCTED.
//
// The counterpart of the two recorders' counters, and for the same reason:
// it is the only way to assert that a seam did NOT build one, as opposed to
// building one and not using it.  Monotonic; never reset.
int64 DaemonServeReadersConstructed();

// Answers a FALLBACK HIT with one notification to the worker, so the family
// converges on the axes the fallback was taken on.  Returns true exactly when
// a notification was sent.
//
// WHY THIS EXISTS.  A fallback hit is SERVED -- the client gets an optimized
// variant, and nothing about the response is wrong.  But a serve records
// nothing, and recording is this substrate's only other way of asking the
// worker for anything, so without this call the family's viewport, density
// and Save-Data convergence would depend on a cache MISS that may never
// come: every request at the missing axes is answered by the fallback, for
// ever.  The peer's own front end re-notifies on exactly this condition; this
// arm's version is the same ask through the same ABI.
//
// FIRE-AND-FORGET, ONCE, WITH NO RETRY.  A delivery failure costs this
// request's convergence and nothing else -- the next fallback hit asks again,
// and the worker's dedup absorbs asks for variants it already has or is
// already building.  The mask sent is the RAW client mask, as the classifier
// answered over this request's headers: the value the record arm notifies at
// and the peer's own front end sends.  The worker normalizes it for dedup
// (the viewport, density and Save-Data axes survive that normalization), so
// sending the selection mask instead would only hide what the client actually
// advertised.
//
// TWO SUPPRESSIONS, and both are structural rather than tuning:
//
//   THE 0x04 GATE.  No re-notify when the durable original carries
//   kPsFlagOriginVariesAccept -- read here off
//   `decision.vary_accept_origin_declared`, which IS that probed bit (see
//   ProbeOriginalFlags: the byte is already read per request for the `Vary`
//   biconditional, so this gate costs no I/O).  At the current pin such URLs
//   never acquire a variant family, so every re-notify would be a request for
//   work the worker will never do -- permanent per-request notify traffic,
//   the regime the peer needed its own production fix for on its front end.
//
//   THE SVG CARVE-OUT, INHERITED AND ALREADY UNREACHABLE.  The peer's front
//   end suppresses its re-notify for a stored SVG variant, because SVG is
//   derived from nothing a client sends and therefore mismatches EVERY raster
//   client's mask -- a permanently unmatchable variant class would re-notify
//   on every request for ever.  That regime cannot arise on this arm: a
//   format the request did not advertise is refused by
//   ServeFormatIsAdvertised and recovered by exact id, so a stored SVG mask
//   can never be the mask this arm serves and the permanent-mismatch loop has
//   no serve to hang on.  THE SAME RULE NOW HOLDS BY CONSTRUCTION on the
//   comparison itself: the image-format field is excluded from it, on both
//   sides, for non-image content -- a stylesheet or script serve is compared
//   without the field (see fallback_hit), so the permanent-mismatch regime
//   the carve-out exists for cannot arise through that axis either.
//   INHERITANCE WATCH: any FUTURE peer variant class -- or a future content
//   class whose stored mask carries a field that class's clients never name,
//   or a NEW content-class value for image-like content, which this
//   comparison would treat as non-image and so stop converging on format --
//   changes that arithmetic and must be evaluated against this site and the
//   fallback comparison before it is inherited.
//
// `option_context` / `option_signature` are the resolved configuration's name,
// computed as the record arm computes it; an empty pair SKIPS the notify,
// mirroring the record gate's kNoOptionContext outcome -- a notification with
// no context would be processed under the default one, which is the outcome
// the context exists to prevent.
//
// `notified` and `notify_failed` are the seam's two counters, and they move
// on SEND OUTCOMES ONLY: `notified` when the worker accepted the datagram,
// `notify_failed` when it did not.  A suppression -- the gate, an unnameable
// context, a non-fallback decision -- moves NEITHER, which is what keeps the
// pair readable at rollout: permanent fallback traffic with `notified` flat
// and `notify_failed` climbing is a dead socket, and permanent traffic with
// neither moving is a suppression, and the two are opposite problems.  Either
// pointer may be null.  The return value is exactly "a notification was
// sent", so `notified` and a true return move together.
bool DaemonServeFallbackRenotify(const DaemonAbi& abi, StringPiece socket_path,
                                 const DaemonServeRequest& request,
                                 const DaemonServeDecision& decision,
                                 StringPiece option_context,
                                 StringPiece option_signature,
                                 Variable* notified, Variable* notify_failed);

// Answers an AGE-EXPIRED VARIANT fall-through with the origin-refreshed
// sentinel, so the worker purges the URL's stale variant set and clears the
// dedup entry that would otherwise swallow every later notification.
// Returns true exactly when a notification was sent.
//
// WHY THIS EXISTS.  The fall-through the flag marks is not an ordinary miss:
// entries EXIST for the URL -- it was recorded, optimized, and served -- but
// the selected variant aged past its effective freshness lifetime, so this
// arm declines it and the request re-fetches from the origin.  That
// re-fetch is recorded and the record arm notifies the worker, and there
// the loop closes the wrong way: the worker's processed-set dedup answers
// "already processed, skipping", because the URL was optimized once and
// nothing in the expiry lifecycle clears the dedup entry.  Declined on
// every request, swallowed on every notification: the URL regresses to
// origin-serving one freshness lifetime after optimization, permanently.
// The sentinel is the worker's heal for exactly this transition --
// it purges the stale variant set, clears dedup, rate-limits per URL and
// inline-rebuilds.
//
// THE SENTINEL IS FIRE-AND-FORGET, and EITHER arrival order converges -- no
// ordering between the purge and the in-flight re-record is assumed or
// needed.  If the purge lands first, the re-record then stores the fresh
// durable original and its plain notify, no longer dedup-blocked, triggers
// the rebuild.  If the re-record commits first and the purge deletes the
// fresh durable original along with the stale set, the URL is simply cold:
// no dedup entry is re-added for it (the worker's processed set populates
// only on successful variant writes), so the next request misses, re-records
// and re-notifies, and the rebuild happens then.  Bounded in both orders,
// and in neither can a stale variant be republished: the purge is the only
// event that clears the dedup entry, and everything recorded after it is a
// fresh original.
//
// SENT FOR AN ACCEPT-NEGOTIATING ORIGIN TOO, deliberately -- unlike the
// fallback re-notify, there is NO kPsFlagOriginVariesAccept suppression
// here.  The sentinel is the only thing that purges a URL's stale variant
// set, and a URL optimized BEFORE its origin started sending `Vary: Accept`
// holds exactly such a set; withholding the sentinel would strand it for
// ever.  What the worker does AFTER the purge is not claimed for this
// sender: its decline-to-rebuild check reads the marker at the identity id,
// and this module's marker lives on the durable original (0x0C), so the
// purge-only outcome the peer's own front stage relies on does not engage
// here without the companion worker change.  The purge is still the right
// ask on this side: it destroys the stale set, and clause (ii) of this arm's
// `Vary` biconditional puts the origin's `Vary: Accept` back on every serve
// of the URL -- off the durable original's marker -- which is what makes
// serving whatever is rebuilt from the fresh original correct on the
// negotiation axis.
//
// FIRE-AND-FORGET, ONCE, WITH NO RETRY, and rate-limited at the WORKER per
// URL rather than here: a delivery failure costs this request's heal and
// nothing else -- the next age-expired fall-through asks again, and a
// re-sent sentinel for an already-purged URL is absorbed by the worker's
// own rate limiter.
//
// TWO SUPPRESSIONS, both structural.  A decision that is not a flagged
// fall-through sends nothing -- an exact or fallback serve needs no purge,
// and every other fall-through (a cold key, a client force-revalidate,
// origin `no-cache`) has the ordinary record -> notify path to converge on
// or no outdated variants to purge.  And the option-context gate is the
// same both-halves-or-neither one the record gate and the fallback
// re-notify apply: an empty pair SKIPS the notify, because a notification
// with no context would be processed under the default one.
//
// `notified` and `notify_failed` are the seam's two counters, on the same
// terms as the fallback pair's: they move on SEND OUTCOMES ONLY, a
// suppression moves neither, and the return value is exactly "a
// notification was sent".  Either pointer may be null.
bool DaemonServeOriginRefreshedNotify(
    const DaemonAbi& abi, StringPiece socket_path,
    const DaemonServeRequest& request, const DaemonServeDecision& decision,
    StringPiece option_context, StringPiece option_signature,
    Variable* notified, Variable* notify_failed);

// Asks the worker to optimize a URL again after the arm served its durable
// original and found that the optimized copy has gone missing
// (DaemonServeDecision::lost_optimized_copy).
//
// AN ORDINARY NOTIFICATION, on the fallback re-notify's terms: the client's
// raw mask, the entry's content class, both halves of the option context or
// nothing, fire and forget, no retry.  Nothing about the response changes:
// the original has already been served.  The worker decides what to do with
// it; one that predates this notification's purpose treats it as a repeat
// and drops it, which is harmless.
//
// The rate limit is NOT here: it is taken when the decision is made, so that
// a decision carrying the flag is already one the limiter admitted.  Returns
// true iff a notification was sent; `notified` and `notify_failed` move on
// SEND OUTCOMES ONLY, exactly as the two pairs above.  Either may be null.
bool DaemonServeLostCopyNotify(const DaemonAbi& abi, StringPiece socket_path,
                               const DaemonServeRequest& request,
                               const DaemonServeDecision& decision,
                               StringPiece option_context,
                               StringPiece option_signature, Variable* notified,
                               Variable* notify_failed);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_SERVE_ARM_H_

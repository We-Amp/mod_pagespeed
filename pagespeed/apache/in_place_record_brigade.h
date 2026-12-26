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

#ifndef PAGESPEED_APACHE_IN_PLACE_RECORD_BRIGADE_H_
#define PAGESPEED_APACHE_IN_PLACE_RECORD_BRIGADE_H_

#include <functional>

#include "apr_buckets.h"  // NOLINT

namespace net_instaweb {

class IproRecorder;

// What the in-place filters of one response share, in the request's pool.
struct InPlaceRecording {
  // Null once the recorder is finished and deleted.
  IproRecorder* recorder;
  // Whether the recorder was offered the response's headers.
  bool headers_offered;
};

// The body walk of the in-place recording filter: feeds the content of one
// brigade to `recording->recorder`, without passing the brigade on or changing
// which buckets it holds (beyond what reading a bucket does to it).
//
// `offer_preliminary_headers` runs once per response, at its first bucket
// other than EOS, so the recorder can decide from the headers before any body
// byte is read.  That bucket can be a FLUSH without any data: mod_proxy sends
// one when the origin's headers arrive ahead of its body.  The headers must
// not be read later than that, because once a brigade has passed mod_deflate,
// they state a compression that the bytes seen here do not have.
//
// The walk stops at EOS, and as soon as the recorder no longer wants the
// body (IproRecorder::wants_body): a response it will not record -- HTML,
// decided at the headers, above all -- costs no bucket reads, so a FILE
// bucket is not turned into heap buckets holding the whole file.  An ERROR
// bucket, seen while the walk runs, fails the recording.
//
// Returns APR_SUCCESS, or the status of a bucket read that failed, after
// failing the recording; the caller logs it and returns it.
apr_status_t FeedBrigadeToInPlaceRecorder(
    apr_bucket_brigade* bb, InPlaceRecording* recording,
    const std::function<void()>& offer_preliminary_headers);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_IN_PLACE_RECORD_BRIGADE_H_

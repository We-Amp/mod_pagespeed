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

#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>

#include "base/logging.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/abstract_shared_mem.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/util/statistics_logger.h"

namespace net_instaweb {

namespace {

// Default number of buckets for histogram, refers to stats/histogram.
const int kDefaultNumBuckets = 500;

// We always allocate 2 extra buckets, one for values below the specified
// range, and one for values above.
const int kOutOfBoundsCatcherBuckets = 2;

// Default upper bound of values in histogram. Can be reset by SetMaxValue().
const double kMaxValue = 5000;
const char kStatisticsObjName[] = "statistics";

// Variable name for the timestamp used to decide whether we should dump
// statistics.
const char kTimestampVariable[] = "timestamp_";

// Bucket layout of SetTwoDigitBuckets, counted without the catcher buckets:
// buckets 0..99 are [0, 1) .. [99, 100), then each power of ten up has 90
// buckets that are two significant digits wide.
const int kTwoDigitUnitBuckets = 100;
const int kTwoDigitBucketsPerDecade = 90;
const int kTwoDigitMinPower = 2;
const int kTwoDigitMaxPower = 15;  // Whole numbers stay exact in a double.

int TwoDigitNumBuckets(int max_power_of_ten) {
  return kTwoDigitUnitBuckets +
         kTwoDigitBucketsPerDecade * (max_power_of_ten - kTwoDigitMinPower);
}

// Index of the bucket for a value that is at least 0 and below the upper
// bound.
int TwoDigitBucketIndex(double value) {
  if (value < kTwoDigitUnitBuckets) {
    return static_cast<int>(value);
  }
  double scale = 10;
  int base = kTwoDigitUnitBuckets;
  while (value >= scale * 100) {
    scale *= 10;
    base += kTwoDigitBucketsPerDecade;
  }
  return base + static_cast<int>(value / scale) - 10;
}

// Lower bound of a bucket; for the index one past the last bucket this is the
// upper bound of the range.
double TwoDigitBucketStart(int index) {
  if (index < kTwoDigitUnitBuckets) {
    return index;
  }
  const int above = index - kTwoDigitUnitBuckets;
  double scale = 10;
  for (int i = above / kTwoDigitBucketsPerDecade; i > 0; --i) {
    scale *= 10;
  }
  return (10 + above % kTwoDigitBucketsPerDecade) * scale;
}

}  // namespace

// Our shared memory storage format is an array of (mutex, int64).
SharedMemVariable::SharedMemVariable(StringPiece name, Statistics* stats)
    : name_(name.as_string()), value_ptr_(nullptr) {}

SharedMemStatistics::Var* SharedMemStatistics::NewVariable(StringPiece name) {
  if (frozen_) {
    LOG(ERROR) << "Cannot add variable " << name
               << " after SharedMemStatistics is frozen!";
    return nullptr;
  }
  return new Var(name, this);
}

SharedMemStatistics::UpDown* SharedMemStatistics::NewUpDownCounter(
    StringPiece name) {
  if (frozen_) {
    LOG(ERROR) << "Cannot add up/down counter " << name
               << " after SharedMemStatistics is frozen!";
    return nullptr;
  }
  return new UpDown(name, this);
}

SharedMemStatistics::Hist* SharedMemStatistics::NewHistogram(StringPiece name) {
  if (frozen_) {
    LOG(ERROR) << "Cannot add histogram " << name
               << " after SharedMemStatistics is frozen!";
    return nullptr;
  }
  return new Hist(name, this);
}

int64 SharedMemVariable::GetLockHeld() const { return *value_ptr_; }

int64 SharedMemVariable::SetReturningPreviousValueLockHeld(int64 new_value) {
  int64 previous_value = *value_ptr_;
  *value_ptr_ = new_value;
  return previous_value;
}

void SharedMemVariable::AttachTo(AbstractSharedMemSegment* segment,
                                 size_t offset,
                                 MessageHandler* message_handler) {
  mutex_.reset(segment->AttachToSharedMutex(offset));
  if (mutex_.get() == nullptr) {
    message_handler->Message(
        kError, "Unable to attach to mutex for statistics variable %s",
        name_.c_str());
  }

  value_ptr_ = reinterpret_cast<volatile int64*>(segment->Base() + offset +
                                                 segment->SharedMutexSize());
}

void SharedMemVariable::Reset() { mutex_.reset(); }

AbstractMutex* SharedMemVariable::mutex() const { return mutex_.get(); }

SharedMemHistogram::SharedMemHistogram(StringPiece name, Statistics* stats)
    : num_buckets_(kDefaultNumBuckets + kOutOfBoundsCatcherBuckets),
      two_digit_max_power_(0),
      buffer_(nullptr) {}

SharedMemHistogram::~SharedMemHistogram() {}

void SharedMemHistogram::Init() {
  if (buffer_ == nullptr) {
    return;
  }

  ScopedMutex hold_lock(mutex_.get());
  buffer_->enable_negative_ = false;
  buffer_->min_value_ = 0;
  buffer_->max_value_ =
      two_digit_max_power_ != 0
          ? TwoDigitBucketStart(num_buckets_ - kOutOfBoundsCatcherBuckets)
          : kMaxValue;
  ClearInternal();
}

void SharedMemHistogram::DCheckRanges() const {
  DCHECK_LT(buffer_->min_value_, buffer_->max_value_);
}

void SharedMemHistogram::AttachTo(AbstractSharedMemSegment* segment,
                                  size_t offset,
                                  MessageHandler* message_handler) {
  mutex_.reset(segment->AttachToSharedMutex(offset));
  if (mutex_.get() == nullptr) {
    message_handler->Message(
        kError, "Unable to attach to mutex for statistics histogram");
    Reset();
    return;
  }
  buffer_ = reinterpret_cast<HistogramBody*>(
      const_cast<char*>(segment->Base() + offset + segment->SharedMutexSize()));
}

void SharedMemHistogram::Reset() {
  mutex_ = std::make_unique<NullMutex>();
  buffer_ = nullptr;
}

int SharedMemHistogram::FindBucket(double value) {
  DCHECK(buffer_ != nullptr);
  // We add +1 in most of these case here to skip the leftmost catcher bucket.
  // (The one exception is when using index_zero, which already included the
  //  offset).
  if (two_digit_max_power_ != 0) {
    return 1 + TwoDigitBucketIndex(value);
  }
  if (buffer_->enable_negative_) {
    if (value > 0) {
      // When value > 0 and bucket_->max_value_ = +Inf,
      // value - (-bucket_->max_value) will cause overflow.
      int index_zero = FindBucket(0);
      double lower_bound = BucketStart(index_zero);
      double diff = value - lower_bound;
      return index_zero + diff / BucketWidth();
    } else {
      return 1 + (value - (-buffer_->max_value_)) / BucketWidth();
    }
  } else {
    return 1 + (value - buffer_->min_value_) / BucketWidth();
  }
}

void SharedMemHistogram::Add(double value) {
  // A value that is not a number has no bucket and would turn the sum, and
  // with it the average, into not-a-number as well, so it is not recorded.
  if (buffer_ == nullptr || std::isnan(value)) {
    return;
  }
  ScopedMutex hold_lock(mutex_.get());
  // See if we should put the value in one of the out-of-bounds catcher buckets,
  // in which case we will change index from -1.
  int index = -1;
  if (buffer_->enable_negative_) {
    // If negative buckets is enabled, the minimum value in-range in Histogram
    // is -buffer_->max_value_.
    if (value < -buffer_->max_value_) {
      index = 0;
    } else if (value >= buffer_->max_value_) {
      index = num_buckets_ - 1;
    }
  } else {
    if (value < buffer_->min_value_) {
      index = 0;
    } else if (value >= buffer_->max_value_) {
      index = num_buckets_ - 1;
    }
  }

  if (index == -1) {
    // Not clearly edge buckets, so compute the value's position.
    index = FindBucket(value);
  }

  if (index < 0 || index >= num_buckets_) {
    LOG(ERROR) << "Invalid bucket index found for" << value;
    return;
  }
  buffer_->values_[index]++;
  // Update actual min & max values;
  if (buffer_->count_ == 0) {
    buffer_->min_ = value;
    buffer_->max_ = value;
  } else if (value < buffer_->min_) {
    buffer_->min_ = value;
  } else if (value > buffer_->max_) {
    buffer_->max_ = value;
  }
  buffer_->count_++;
  buffer_->sum_ += value;
  buffer_->sum_of_squares_ += value * value;
}

void SharedMemHistogram::Clear() {
  if (buffer_ == nullptr) {
    return;
  }

  ScopedMutex hold_lock(mutex_.get());
  ClearInternal();
}

void SharedMemHistogram::ClearInternal() {
  // Throw away data.
  buffer_->min_ = 0;
  buffer_->max_ = 0;
  buffer_->count_ = 0;
  buffer_->sum_ = 0;
  buffer_->sum_of_squares_ = 0;
  for (int i = 0; i < num_buckets_; ++i) {
    buffer_->values_[i] = 0;
  }
}

int SharedMemHistogram::NumBuckets() { return num_buckets_; }

void SharedMemHistogram::EnableNegativeBuckets() {
  if (buffer_ == nullptr || two_digit_max_power_ != 0) {
    return;
  }
  DCHECK_EQ(0, buffer_->min_value_) << "Cannot call EnableNegativeBuckets and"
                                       "SetMinValue on the same histogram.";

  ScopedMutex hold_lock(mutex_.get());
  if (!buffer_->enable_negative_) {
    buffer_->enable_negative_ = true;
    ClearInternal();
  }
}

void SharedMemHistogram::SetMinValue(double value) {
  if (buffer_ == nullptr || two_digit_max_power_ != 0) {
    return;
  }
  DCHECK_EQ(false, buffer_->enable_negative_)
      << "Cannot call"
         "EnableNegativeBuckets and SetMinValue on the same histogram.";
  DCHECK_LT(value, buffer_->max_value_)
      << "Lower-bound of a histogram "
         "should be smaller than its upper-bound.";

  ScopedMutex hold_lock(mutex_.get());
  if (buffer_->min_value_ != value) {
    buffer_->min_value_ = value;
    ClearInternal();
  }
}

void SharedMemHistogram::SetMaxValue(double value) {
  if (buffer_ == nullptr || two_digit_max_power_ != 0) {
    return;
  }
  DCHECK_LT(0, value) << "Upper-bound of a histogram should be larger than 0.";
  DCHECK_LT(buffer_->min_value_, value) << "Upper-bound of a histogram should "
                                           "be larger than its lower-bound.";
  ScopedMutex hold_lock(mutex_.get());
  if (buffer_->max_value_ != value) {
    buffer_->max_value_ = value;
    ClearInternal();
  }
}

void SharedMemHistogram::SetSuggestedNumBuckets(int i) {
  DCHECK_GT(i, 0) << "Number of buckets should be larger than 0";
  if (two_digit_max_power_ != 0) {
    return;
  }
  num_buckets_ = i + kOutOfBoundsCatcherBuckets;
}

void SharedMemHistogram::SetTwoDigitBuckets(int max_power_of_ten) {
  max_power_of_ten =
      std::clamp(max_power_of_ten, kTwoDigitMinPower, kTwoDigitMaxPower);
  if (buffer_ != nullptr) {
    // Already attached to shared memory sized for the current layout. This
    // happens when the same setup runs again on a histogram that has it. A
    // different layout cannot be applied any more.
    if (two_digit_max_power_ != max_power_of_ten) {
      LOG(WARNING) << "Histogram bucket layout not changed: "
                   << "SetTwoDigitBuckets(" << max_power_of_ten
                   << ") was called after the histogram was set up with "
                   << two_digit_max_power_
                   << "; call it right after AddHistogram()";
    }
    return;
  }
  two_digit_max_power_ = max_power_of_ten;
  num_buckets_ =
      TwoDigitNumBuckets(max_power_of_ten) + kOutOfBoundsCatcherBuckets;
}

double SharedMemHistogram::AverageInternal() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  if (buffer_->count_ == 0) {
    return 0.0;
  }
  return buffer_->sum_ / buffer_->count_;
}

// Return estimated value that is larger than perc% of all data.
// e.g. Percentile(50) is the median. Percentile(99) is the value larger than
// 99% of the data.
//
// The estimate never leaves the range of the recorded values: it is at least
// Minimum() and at most Maximum().
double SharedMemHistogram::PercentileInternal(const double perc) {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  if (buffer_->count_ == 0 || perc < 0) {
    return 0.0;
  }
  // Floor of count_below is the number of values below the percentile.
  // We are indeed looking for the next value in histogram.
  const double count_below = floor(buffer_->count_ * perc / 100);
  if (count_below >= buffer_->count_) {
    // Nothing recorded is larger than every value.
    return buffer_->max_;
  }
  // Find the bucket that holds the (count_below + 1)th smallest value. Empty
  // buckets are skipped, so the estimate comes from a bucket that has values.
  double count = 0;
  int i = 0;
  for (; i < num_buckets_ - 1; ++i) {
    if (count + buffer_->values_[i] > count_below) {
      break;
    }
    count += buffer_->values_[i];
  }
  const double in_bucket = buffer_->values_[i];
  if (in_bucket <= 0) {
    // The bucket counts and count_ disagree; stay inside the recorded range.
    return buffer_->max_;
  }
  // We do not have a trace of all values, so we spread the values of bucket i
  // evenly over the part of it that can hold values at all: the bucket narrowed
  // by the smallest and largest value recorded. This also gives the two
  // catcher buckets, which have no bound of their own, a finite range.
  const double bucket_start = BucketStart(i);
  const double bucket_limit = BucketStart(i + 1);
  const bool has_min = buffer_->min_ >= bucket_start;
  const bool has_max = buffer_->max_ < bucket_limit;
  const double lo = has_min ? buffer_->min_ : bucket_start;
  const double hi = has_max ? buffer_->max_ : bucket_limit;
  if (hi <= lo) {
    // A bucket bound is computed and can be off by a rounding step, so lo is
    // limited to the recorded range here as well.
    return std::clamp(lo, buffer_->min_, buffer_->max_);
  }
  // Rank of the wanted value among those in bucket i, from 1 to in_bucket.
  const double rank = count_below + 1 - count;
  // Bucket bounds include their start, so the first value of a bucket is put
  // at lo; that is exact for whole-number values in buckets one unit wide.
  // Where the largest value recorded is in this bucket, the last value is
  // known to sit at hi.
  double fraction;
  if (!has_max) {
    fraction = (rank - 1) / in_bucket;
  } else if (!has_min) {
    fraction = rank / in_bucket;
  } else {
    fraction = in_bucket > 1 ? (rank - 1) / (in_bucket - 1) : 0;
  }
  return std::clamp(lo + fraction * (hi - lo), buffer_->min_, buffer_->max_);
}

double SharedMemHistogram::StandardDeviationInternal() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  if (buffer_->count_ == 0) {
    return 0.0;
  }
  const double v = (buffer_->sum_of_squares_ * buffer_->count_ -
                    buffer_->sum_ * buffer_->sum_) /
                   (buffer_->count_ * buffer_->count_);
  if (v < buffer_->sum_of_squares_ * std::numeric_limits<double>::epsilon()) {
    return 0.0;
  }
  return std::sqrt(v);
}

double SharedMemHistogram::CountInternal() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  return buffer_->count_;
}

double SharedMemHistogram::SumInternal() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  return buffer_->sum_;
}

double SharedMemHistogram::MaximumInternal() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  return buffer_->max_;
}

double SharedMemHistogram::MinimumInternal() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  return buffer_->min_;
}

double SharedMemHistogram::BucketStart(int index) {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  DCHECK(index >= 0 && index <= num_buckets_)
      << "Queried index is out of boundary.";
  if (index == num_buckets_) {
    // BucketLimit(i) = BucketStart(i+1).
    // Bucket index goes from 0 to num_buckets -1.
    // BucketLimit(num_buckets - 1) = BucketStart(num_buckets),
    // and BucketLimit(num_buckets - 1) is +infinity as we make our
    // outermost buckets catch everything that would otherwise fall out
    // of range.
    return std::numeric_limits<double>::infinity();
  }
  if (index == 0) {
    return -std::numeric_limits<double>::infinity();
  }

  index -= 1;  // Skip over the left out-of-bounds catcher bucket.

  if (two_digit_max_power_ != 0) {
    return TwoDigitBucketStart(index);
  }
  if (buffer_->enable_negative_) {
    // should not use (max - min) / buckets, in case max = + Inf.
    return (index * BucketWidth() + -buffer_->max_value_);
  }
  return (buffer_->min_value_ + index * BucketWidth());
}

double SharedMemHistogram::BucketCount(int index) {
  if (buffer_ == nullptr) {
    return -1.0;
  }

  if (index < 0 || index >= num_buckets_) {
    return -1.0;
  }
  return buffer_->values_[index];
}

double SharedMemHistogram::BucketWidth() {
  if (buffer_ == nullptr) {
    return -1.0;
  }
  double max = buffer_->max_value_;
  double min = buffer_->min_value_;
  double bucket_width = 0;

  if (buffer_->enable_negative_) {
    bucket_width = max * 2 / (num_buckets_ - kOutOfBoundsCatcherBuckets);
  } else {
    bucket_width = (max - min) / (num_buckets_ - kOutOfBoundsCatcherBuckets);
  }
  DCHECK_NE(0, bucket_width);
  return bucket_width;
}

SharedMemStatistics::SharedMemStatistics(
    int64 logging_interval_ms, int64 max_logfile_size_kb,
    const StringPiece& logging_file, bool logging,
    const GoogleString& filename_prefix, AbstractSharedMem* shm_runtime,
    MessageHandler* message_handler, FileSystem* file_system, Timer* timer)
    : shm_runtime_(shm_runtime),
      filename_prefix_(filename_prefix),
      frozen_(false) {
  if (logging) {
    if (logging_file.size() > 0) {
      SharedMemVariable* timestamp_impl =
          AddVariable(kTimestampVariable)->impl();
      console_logger_ = std::make_unique<StatisticsLogger>(
          logging_interval_ms, max_logfile_size_kb, logging_file,
          timestamp_impl, message_handler, this, file_system, timer);
    } else {
      message_handler->Message(
          kError,
          "Error: a statistics log file name is required if "
          "StatisticsLogging is enabled; set LogDir.");
    }
  }
}

SharedMemStatistics::~SharedMemStatistics() {}

void SharedMemStatistics::UpdateConsoleLogIfRequired() {
  if (console_logger_ != nullptr) {
    console_logger_->UpdateAndDumpIfRequired();
  }
}

bool SharedMemStatistics::InitMutexes(size_t per_var,
                                      MessageHandler* message_handler) {
  size_t pos = 0;
  for (size_t i = 0; i < variables_size(); ++i, pos += per_var) {
    Variable* var = variables(i);
    if (!segment_->InitializeSharedMutex(pos, message_handler)) {
      message_handler->Message(
          kError, "Unable to create mutex for statistics variable %s",
          var->GetName().as_string().c_str());
      return false;
    }
  }
  for (size_t i = 0; i < up_down_size(); ++i, pos += per_var) {
    UpDownCounter* var = up_downs(i);
    if (!segment_->InitializeSharedMutex(pos, message_handler)) {
      message_handler->Message(
          kError, "Unable to create mutex for statistics variable %s",
          var->GetName().as_string().c_str());
      return false;
    }
  }
  for (size_t i = 0; i < histograms_size();) {
    if (!segment_->InitializeSharedMutex(pos, message_handler)) {
      message_handler->Message(
          kError, "Unable to create mutex for statistics histogram %s",
          histogram_names(i).c_str());
      return false;
    }
    SharedMemHistogram* hist = histograms(i);
    pos += hist->AllocationSize(shm_runtime_);
    i++;
  }
  return true;
}

bool SharedMemStatistics::Init(bool parent, MessageHandler* message_handler) {
  frozen_ = true;

  // Compute size of shared memory
  size_t per_var = shm_runtime_->SharedMutexSize() + sizeof(int64);
  size_t total = (variables_size() + up_down_size()) * per_var;
  for (size_t i = 0; i < histograms_size(); ++i) {
    SharedMemHistogram* hist = histograms(i);
    total += hist->AllocationSize(shm_runtime_);
  }
  bool ok = true;
  if (parent) {
    // In root process -> initialize shared memory.
    segment_.reset(
        shm_runtime_->CreateSegment(SegmentName(), total, message_handler));
    ok = (segment_.get() != nullptr);

    // Init the locks
    if (ok) {
      if (!InitMutexes(per_var, message_handler)) {
        // We had a segment but could not make some mutex. In this case,
        // we can't predict what would happen if the child process tried
        // to touch messed up mutexes. Accordingly, we blow away the
        // segment.
        segment_.reset(nullptr);
        shm_runtime_->DestroySegment(SegmentName(), message_handler);
      }
    }
  } else {
    // Child -> attach to existing segment
    segment_.reset(
        shm_runtime_->AttachToSegment(SegmentName(), total, message_handler));
    ok = (segment_.get() != nullptr);
  }

  if (!ok) {
    message_handler->Message(kWarning,
                             "Problem during shared memory setup; "
                             "statistics functionality unavailable.");
  }

  // Now make the variable objects actually point to the right things.
  size_t pos = 0;
  for (size_t i = 0; i < variables_size(); ++i, pos += per_var) {
    if (ok) {
      variables(i)->impl()->AttachTo(segment_.get(), pos, message_handler);
    } else {
      variables(i)->impl()->Reset();
    }
  }
  // Now make the up_down_counter objects actually point to the right things.
  for (size_t i = 0; i < up_down_size(); ++i, pos += per_var) {
    if (ok) {
      up_downs(i)->impl()->AttachTo(segment_.get(), pos, message_handler);
    } else {
      up_downs(i)->impl()->Reset();
    }
  }
  // Initialize Histogram buffers.
  for (size_t i = 0; i < histograms_size();) {
    SharedMemHistogram* hist = histograms(i);
    if (ok) {
      hist->AttachTo(segment_.get(), pos, message_handler);
      if (parent) {
        hist->Init();
      }
      // Either because they were just initialized or because this is a child
      // init and they were initialized in the parent, the histogram's min and
      // max should be set sensibly by this point.
      hist->DCheckRanges();
    } else {
      hist->Reset();
    }
    pos += hist->AllocationSize(shm_runtime_);
    i++;
  }

  if (console_logger_.get() != nullptr) {
    console_logger_->Init();
  }

  return ok;
}

void SharedMemStatistics::GlobalCleanup(MessageHandler* message_handler) {
  if (segment_.get() != nullptr) {
    shm_runtime_->DestroySegment(SegmentName(), message_handler);
  }
}

void SharedMemStatistics::GlobalCleanup(AbstractSharedMem* shm_runtime,
                                        const GoogleString& segment_name,
                                        MessageHandler* message_handler) {
  shm_runtime->DestroySegment(segment_name, message_handler);
}

GoogleString SharedMemStatistics::SegmentName() const {
  return StrCat(filename_prefix_, kStatisticsObjName);
}

}  // namespace net_instaweb

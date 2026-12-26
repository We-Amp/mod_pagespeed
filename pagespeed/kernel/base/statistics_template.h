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

#ifndef PAGESPEED_KERNEL_BASE_STATISTICS_TEMPLATE_H_
#define PAGESPEED_KERNEL_BASE_STATISTICS_TEMPLATE_H_

#include <algorithm>
#include <cstddef>
#include <map>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stl_util.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/writer.h"

namespace net_instaweb {
class MessageHandler;

// This class makes it easier to define new Statistics implementations
// by providing a templatized implementation of variable registration and
// management.
template <class Var, class UpDown, class Hist, class TimedVar>
class StatisticsTemplate : public Statistics {
 public:
  StatisticsTemplate() {}
  ~StatisticsTemplate() override {
    STLDeleteContainerPointers(variables_.begin(), variables_.end());
    STLDeleteContainerPointers(up_downs_.begin(), up_downs_.end());
    STLDeleteContainerPointers(histograms_.begin(), histograms_.end());
    STLDeleteContainerPointers(timed_vars_.begin(), timed_vars_.end());
  }

  // Implementations of Statistics API --- see base class docs for
  // description.
  Var* AddVariable(const StringPiece& name) override {
    Var* var = FindVariable(name);
    if (var == nullptr) {
      var = NewVariable(name);
      variables_.push_back(var);
      variable_names_.push_back(name.as_string());
      variable_map_[name.as_string()] = var;
    }
    return var;
  }

  UpDown* AddUpDownCounter(const StringPiece& name) override {
    UpDown* var = FindUpDownCounter(name);
    if (var == nullptr) {
      var = NewUpDownCounter(name);
      up_downs_.push_back(var);
      up_down_names_.push_back(name.as_string());
      up_down_map_[name.as_string()] = var;
    }
    return var;
  }

  UpDown* AddGlobalUpDownCounter(const StringPiece& name) override {
    UpDown* var = FindUpDownCounter(name);
    if (var == nullptr) {
      var = NewGlobalUpDownCounter(name);
      up_downs_.push_back(var);
      up_down_names_.push_back(name.as_string());
      up_down_map_[name.as_string()] = var;
    }
    return var;
  }

  Var* FindVariable(const StringPiece& name) const override {
    typename VarMap::const_iterator p = variable_map_.find(name.as_string());
    Var* var = nullptr;
    if (p != variable_map_.end()) {
      var = p->second;
    }
    return var;
  }

  UpDown* FindUpDownCounter(const StringPiece& name) const override {
    typename UpDownMap::const_iterator p = up_down_map_.find(name.as_string());
    UpDown* var = nullptr;
    if (p != up_down_map_.end()) {
      var = p->second;
    }
    return var;
  }

  Hist* AddHistogram(const StringPiece& name) override {
    Hist* hist = FindHistogram(name);
    if (hist == nullptr) {
      hist = NewHistogram(name);
      histograms_.push_back(hist);
      histogram_names_.push_back(name.as_string());
      histogram_map_[name.as_string()] = hist;
    }
    return hist;
  }

  Hist* FindHistogram(const StringPiece& name) const override {
    typename HistMap::const_iterator p = histogram_map_.find(name.as_string());
    Hist* hist = nullptr;
    if (p != histogram_map_.end()) {
      hist = p->second;
    }
    return hist;
  }

  TimedVar* AddTimedVariable(const StringPiece& name,
                             const StringPiece& group) override {
    TimedVar* timedvar = FindTimedVariable(name);
    if (timedvar == nullptr) {
      timedvar = NewTimedVariable(name);
      timed_vars_.push_back(timedvar);
      timed_var_map_[name.as_string()] = timedvar;
      timed_var_group_map_[group.as_string()].push_back(name.as_string());
    }
    return timedvar;
  }

  TimedVar* FindTimedVariable(const StringPiece& name) const override {
    typename TimedVarMap::const_iterator p =
        timed_var_map_.find(name.as_string());
    TimedVar* timedvar = nullptr;
    if (p != timed_var_map_.end()) {
      timedvar = p->second;
    }
    return timedvar;
  }

  const StringVector& HistogramNames() override { return histogram_names_; }

  const std::map<GoogleString, StringVector>& TimedVariableMap() override {
    return timed_var_group_map_;
  }

  void Dump(Writer* writer, MessageHandler* message_handler) override {
    int longest_string = 0;
    for (int i = 0, n = variables_.size(); i < n; ++i) {
      const GoogleString& var_name = variable_names_[i];
      int length_number = Integer64ToString(variables_[i]->Get()).size();
      int length_name = var_name.size();
      longest_string = std::max(longest_string, length_name + length_number);
    }
    for (int i = 0, n = up_downs_.size(); i < n; ++i) {
      const GoogleString& up_down_name = up_down_names_[i];
      int length_number = Integer64ToString(up_downs_[i]->Get()).size();
      int length_name = up_down_name.size();
      longest_string = std::max(longest_string, length_name + length_number);
    }

    GoogleString spaces_buffer = GoogleString(longest_string, ' ');
    StringPiece spaces(spaces_buffer);
    for (int i = 0, n = variables_.size(); i < n; ++i) {
      const GoogleString& var_name = variable_names_[i];
      GoogleString var_as_str = Integer64ToString(variables_[i]->Get());
      writer->Write(var_name, message_handler);
      writer->Write(": ", message_handler);
      int num_spaces = longest_string - var_name.size() - var_as_str.size();
      writer->Write(spaces.substr(0, num_spaces), message_handler);
      writer->Write(var_as_str, message_handler);
      writer->Write("\n", message_handler);
    }
    for (int i = 0, n = up_downs_.size(); i < n; ++i) {
      const GoogleString& up_down_name = up_down_names_[i];
      GoogleString up_down_as_str = Integer64ToString(up_downs_[i]->Get());
      writer->Write(up_down_name, message_handler);
      writer->Write(": ", message_handler);
      int num_spaces =
          longest_string - up_down_name.size() - up_down_as_str.size();
      writer->Write(spaces.substr(0, num_spaces), message_handler);
      writer->Write(up_down_as_str, message_handler);
      writer->Write("\n", message_handler);
    }
  }

  // The string written to the writer will be like this:
  // {"variables": {"cache_hits": 10,"cache_misses": 5,...}, "maxlength": 50,
  //  "timed_variables": {"num_rewrites_executed": 42,...},   // when any exist
  //  "gauges": ["inflight_requests",...],
  //  "server_wide": ["file_cache_hits",...],  // when ReadsWholeServer() any
  //  "scope": "vhost", "host": "example.com:8080",
  //  "timestamp_ms": 1727197200000}
  void DumpJson(StringPiece scope, StringPiece host, int64 now_ms,
                Writer* writer, MessageHandler* message_handler) override {
    int longest_string = 0;
    // One comma rule across both loops: an entry is preceded by a comma iff
    // it is not the first. (The old code prefixed every up/down entry with a
    // comma, which produced invalid JSON when there were no plain variables.)
    bool first = true;
    writer->Write("{\"variables\": {", message_handler);
    for (int i = 0, n = variables_.size(); i < n; ++i) {
      const GoogleString& var_name = variable_names_[i];
      GoogleString var_as_str = Integer64ToString(variables_[i]->Get());
      int length_name = var_name.size();
      int length_number = var_as_str.size();
      longest_string = std::max(longest_string, length_name + length_number);
      writer->Write(StrCat(first ? "\"" : ",\"", JsonEscape(var_name),
                           "\": ", var_as_str),
                    message_handler);
      first = false;
    }
    for (int i = 0, n = up_downs_.size(); i < n; ++i) {
      const GoogleString& up_down_name = up_down_names_[i];
      GoogleString up_down_as_str = Integer64ToString(up_downs_[i]->Get());
      int length_name = up_down_name.size();
      int length_number = up_down_as_str.size();
      longest_string = std::max(longest_string, length_name + length_number);
      writer->Write(StrCat(first ? "\"" : ",\"", JsonEscape(up_down_name),
                           "\": ", up_down_as_str),
                    message_handler);
      first = false;
    }
    writer->Write("}, \"maxlength\": ", message_handler);
    writer->Write(Integer64ToString(longest_string), message_handler);
    if (!timed_var_map_.empty()) {
      writer->Write(", \"timed_variables\": {", message_handler);
      bool first_timed = true;
      for (typename TimedVarMap::const_iterator iter = timed_var_map_.begin();
           iter != timed_var_map_.end(); ++iter) {
        if (!first_timed) {
          writer->Write(",", message_handler);
        }
        first_timed = false;
        writer->Write(
            StrCat("\"", JsonEscape(iter->first), "\": ",
                   Integer64ToString(iter->second->Get(TimedVariable::START))),
            message_handler);
      }
      writer->Write("}", message_handler);
    }
    // The gauges: names of the up/down counters (levels, not counters).
    writer->Write(", \"gauges\": [", message_handler);
    for (int i = 0, n = up_down_names_.size(); i < n; ++i) {
      writer->Write(
          StrCat(i == 0 ? "\"" : ",\"", JsonEscape(up_down_names_[i]), "\""),
          message_handler);
    }
    writer->Write("]", message_handler);
    // The values that are the whole server's in the view of one host.
    const char* separator = ", \"server_wide\": [";
    for (const StringVector* names : {&variable_names_, &up_down_names_}) {
      for (const GoogleString& name : *names) {
        if (ReadsWholeServer(name)) {
          writer->Write(StrCat(separator, "\"", JsonEscape(name), "\""),
                        message_handler);
          separator = ",";
        }
      }
    }
    if (*separator == ',' && separator[1] == '\0') {
      writer->Write("]", message_handler);
    }
    writer->Write(
        StrCat(", \"scope\": \"", JsonEscape(scope), "\", \"host\": \"",
               JsonEscape(host),
               "\", \"timestamp_ms\": ", Integer64ToString(now_ms), "}"),
        message_handler);
  }

  void Clear() override {
    for (int i = 0, n = variables_.size(); i < n; ++i) {
      Variable* var = variables_[i];
      var->Clear();
    }
    for (int i = 0, n = up_downs_.size(); i < n; ++i) {
      UpDownCounter* var = up_downs_[i];
      var->Clear();
    }
    for (int i = 0, n = histograms_.size(); i < n; ++i) {
      Histogram* hist = histograms_[i];
      hist->Clear();
    }
    for (int i = 0, n = timed_vars_.size(); i < n; ++i) {
      TimedVariable* timedvar = timed_vars_[i];
      timedvar->Clear();
    }
  }

 protected:
  // Interface to subclass.
  virtual Var* NewVariable(StringPiece name) = 0;

  // Interface to subclass.
  virtual UpDown* NewUpDownCounter(StringPiece name) = 0;

  // Default implementation just calls NewUpDownCounter
  virtual UpDown* NewGlobalUpDownCounter(StringPiece name) {
    return NewUpDownCounter(name);
  }

  virtual Hist* NewHistogram(StringPiece name) = 0;
  virtual TimedVar* NewTimedVariable(StringPiece name) = 0;

  size_t variables_size() const { return variables_.size(); }
  Var* variables(size_t pos) { return variables_.at(pos); }

  size_t up_down_size() const { return up_downs_.size(); }
  UpDown* up_downs(size_t pos) { return up_downs_.at(pos); }

  size_t histograms_size() const { return histograms_.size(); }
  Hist* histograms(size_t pos) { return histograms_.at(pos); }

  const GoogleString& histogram_names(size_t pos) const {
    return histogram_names_.at(pos);
  }

 private:
  using VarVector = std::vector<Var*>;
  using VarMap = std::map<GoogleString, Var*>;
  using UpDownVector = std::vector<UpDown*>;
  using UpDownMap = std::map<GoogleString, UpDown*>;
  using HistVector = std::vector<Hist*>;
  using HistMap = std::map<GoogleString, Hist*>;

  using TimedVarVector = std::vector<TimedVar*>;
  using TimedVarMap = std::map<GoogleString, TimedVar*>;
  VarVector variables_;
  VarMap variable_map_;
  UpDownVector up_downs_;
  UpDownMap up_down_map_;
  HistVector histograms_;
  HistMap histogram_map_;
  TimedVarVector timed_vars_;
  TimedVarMap timed_var_map_;
  // map between group and names of stats.
  std::map<GoogleString, StringVector> timed_var_group_map_;
  StringVector variable_names_;
  StringVector up_down_names_;
  StringVector histogram_names_;

  StatisticsTemplate(const StatisticsTemplate&) = delete;
  StatisticsTemplate& operator=(const StatisticsTemplate&) = delete;
};

// Helper class to create Variable interface implementations given a
// helper implementation class Impl.  Note that the same Impl class
// can be used for UpDownTemplate, but Variable will not provide a
// Set method, and will DCHECK-fail on negative increments.
//
// class Impl must define methods:
//      Impl(StringPiece name, Statistics* stats);
//      int64 Get();
//      StringPiece GetName();
//      int64 AddHelper(int64 delta);
//      void Clear();
// See ../util/simple_stats.h, class SimpleStatsVariable, for an example
// of an Impl class.
template <class Impl>
class VarTemplate : public Variable {
 public:
  VarTemplate(StringPiece name, Statistics* stats) : impl_(name, stats) {}
  ~VarTemplate() override {}
  int64 Get() const override { return impl_.Get(); }
  StringPiece GetName() const override { return impl_.GetName(); }
  int64 AddHelper(int64 delta) override { return impl_.AddHelper(delta); }
  void Clear() override { impl_.Set(0); }

  Impl* impl() { return &impl_; }

 private:
  Impl impl_;

  VarTemplate(const VarTemplate&) = delete;
  VarTemplate& operator=(const VarTemplate&) = delete;
};

// Helper class to create UpDownCounter interface implementations given a
// helper implementation class Impl.  Note that the same Impl class
// can be used for VarTemplate, but UpDownCounter provides a
// Set method, and will not DCHECK-fail on negative increments.
template <class Impl>
class UpDownTemplate : public UpDownCounter {
 public:
  UpDownTemplate(StringPiece name, Statistics* stats) : impl_(name, stats) {}
  ~UpDownTemplate() override {}
  int64 Get() const override { return impl_.Get(); }
  StringPiece GetName() const override { return impl_.GetName(); }
  void Set(int64 value) override { impl_.Set(value); }
  int64 AddHelper(int64 delta) override { return impl_.AddHelper(delta); }
  virtual void Clear() { impl_.Set(0); }

  Impl* impl() { return &impl_; }

 private:
  Impl impl_;

  UpDownTemplate(const UpDownTemplate&) = delete;
  UpDownTemplate& operator=(const UpDownTemplate&) = delete;
};

// A specialization of StatisticsTemplate for implementations where the
// Variable and UpDownCounter implementations can share a common Impl.
template <class Impl,                       // See example in VarTemplate
          class HistC = CountHistogram,     // Histogram
          class TVarC = FakeTimedVariable>  // TimeDVariable
class ScalarStatisticsTemplate
    : public StatisticsTemplate<VarTemplate<Impl>, UpDownTemplate<Impl>, HistC,
                                TVarC> {
 public:
  // Add typedefs for template class args to make them visible to subclasses.
  using Var = VarTemplate<Impl>;
  using UpDown = UpDownTemplate<Impl>;
  using Hist = HistC;
  using TVar = TVarC;

  ScalarStatisticsTemplate() {}
  ~ScalarStatisticsTemplate() override {}

 protected:
  Var* NewVariable(StringPiece name) override { return new Var(name, this); }

  UpDown* NewUpDownCounter(StringPiece name) override {
    return new UpDown(name, this);
  }

  TVar* NewTimedVariable(StringPiece name) override {
    return new TVar(name, this);
  }
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_BASE_STATISTICS_TEMPLATE_H_

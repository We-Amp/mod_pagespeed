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

#include "pagespeed/system/query_mask.h"

#include <algorithm>
#include <cstddef>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

namespace {

const char kMaskedQueryValue[] = "***";

bool IsAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// The length of the "name=" that may be shown of one part of a query, or 0
// when the part is not clearly a name and a value.
size_t ShownQueryNameLength(StringPiece part) {
  constexpr size_t kMaxNameLength = 32;
  const size_t equals = part.find('=');
  if (equals == StringPiece::npos || equals == 0 || equals > kMaxNameLength) {
    return 0;
  }
  // "abc=" and "abc==" may be one value that ends in padding.
  if (equals + 1 == part.size() || part[equals + 1] == '=') return 0;
  if (!IsAlpha(part[0]) && part[0] != '_') return 0;
  const StringPiece other_name_chars("_-.~[]");
  for (const char c : part.substr(0, equals)) {
    if (!IsAlpha(c) && !(c >= '0' && c <= '9') &&
        other_name_chars.find(c) == StringPiece::npos) {
      return 0;
    }
  }
  return equals + 1;
}

// Appends the masked form of `query`, the text after the '?'.
void AppendMaskedQuery(StringPiece query, GoogleString* out) {
  while (!query.empty()) {
    const size_t end = query.find_first_of("&;");
    const StringPiece part = query.substr(0, end);
    if (!part.empty()) {
      StrAppend(out, part.substr(0, ShownQueryNameLength(part)),
                kMaskedQueryValue);
    }
    if (end == StringPiece::npos) break;
    out->push_back(query[end]);
    query.remove_prefix(end + 1);
  }
}

bool EndsQueryInText(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  return u <= ' ' || u == 0x7f || c == '"' || c == '<' || c == '>';
}

constexpr char kSchemeEnd[] = "://";

// The length of the user name and password that `rest`, the text after the
// "://" of a URL, starts with; 0 when it has none.
size_t UserInfoLength(StringPiece rest) {
  size_t end = 0;
  while (end < rest.size() && !EndsQueryInText(rest[end]) && rest[end] != '/' &&
         rest[end] != '?' && rest[end] != '#') {
    ++end;
  }
  const size_t at = rest.substr(0, end).rfind('@');
  return at == StringPiece::npos ? 0 : at;
}

}  // namespace

GoogleString MaskQueryValues(StringPiece url) {
  const size_t query = url.find('?');
  if (query == StringPiece::npos) return url.as_string();
  GoogleString out = url.substr(0, query + 1).as_string();
  AppendMaskedQuery(url.substr(query + 1), &out);
  return out;
}

GoogleString MaskQueryValuesInText(StringPiece text, size_t* bytes_searched) {
  size_t searched = 0;
  auto find = [&](StringPiece what, size_t from) {
    const size_t at = text.find(what, from);
    searched += std::min(at, text.size()) - from;
    return at;
  };
  GoogleString out;
  out.reserve(text.size());
  size_t done = 0;  // What is before this has been copied or masked.
  size_t query = find("?", 0);
  size_t scheme = find(kSchemeEnd, 0);
  while (true) {
    // Each stays right until the text up to it has been handled.
    if (query < done) query = find("?", done);
    if (scheme < done) scheme = find(kSchemeEnd, done);
    if (scheme < query) {
      const size_t host = scheme + STATIC_STRLEN(kSchemeEnd);
      StrAppend(&out, text.substr(done, host - done));
      done = host;
      if (const size_t user_info = UserInfoLength(text.substr(done));
          user_info > 0) {
        StrAppend(&out, kMaskedQueryValue);
        done += user_info;
      }
      continue;
    }
    if (query == StringPiece::npos) break;
    StrAppend(&out, text.substr(done, query + 1 - done));
    done = query + 1;
    size_t end = done;
    while (end < text.size() && !EndsQueryInText(text[end])) ++end;
    AppendMaskedQuery(text.substr(done, end - done), &out);
    done = end;
  }
  StrAppend(&out, text.substr(done));
  if (bytes_searched != nullptr) *bytes_searched = searched;
  return out;
}

GoogleString MaskUrlSecretsInConfig(StringPiece config) {
  GoogleString out;
  out.reserve(config.size());
  while (true) {
    const size_t colon = config.find(kSchemeEnd);
    if (colon == StringPiece::npos) break;
    // The scheme may have been copied already, as the end of the URL before it.
    StrAppend(&out, config.substr(0, colon));
    const bool is_http =
        StringCaseEndsWith(out, "http") || StringCaseEndsWith(out, "https");
    out += kSchemeEnd;
    config.remove_prefix(colon + STATIC_STRLEN(kSchemeEnd));

    if (const size_t user_info = UserInfoLength(config); user_info > 0) {
      StrAppend(&out, kMaskedQueryValue);
      config.remove_prefix(user_info);
    }

    // Up to the query, or to the next URL in a list.
    bool is_pattern = false;
    size_t end = 0;
    while (end < config.size() && !EndsQueryInText(config[end]) &&
           config[end] != '?' &&
           !strings::StartsWith(config.substr(end), kSchemeEnd)) {
      is_pattern = is_pattern || config[end] == '*';
      ++end;
    }
    if (!is_http || is_pattern || end == config.size() || config[end] != '?') {
      StrAppend(&out, config.substr(0, end));
      config.remove_prefix(end);
      continue;
    }
    StrAppend(&out, config.substr(0, end + 1));
    config.remove_prefix(end + 1);
    end = 0;
    while (end < config.size() && !EndsQueryInText(config[end])) ++end;
    AppendMaskedQuery(config.substr(0, end), &out);
    config.remove_prefix(end);
  }
  StrAppend(&out, config);
  return out;
}

}  // namespace net_instaweb

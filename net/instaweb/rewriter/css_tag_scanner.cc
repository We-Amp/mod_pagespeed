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

#include "net/instaweb/rewriter/public/css_tag_scanner.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/css_util.h"
#include "net/instaweb/rewriter/public/domain_rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/url_left_trim_filter.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/http/google_url.h"
#include "third_party/css_parser/src/webutil/css/tostring.h"

namespace {
const char kTextCss[] = "text/css";
}

namespace net_instaweb {

CssTagScanner::Transformer::~Transformer() {}

const char CssTagScanner::kStylesheet[] = "stylesheet";
const char CssTagScanner::kAlternate[] = "alternate";
const char CssTagScanner::kUriValue[] = "url(";

CssTagScanner::CssTagScanner(Transformer* transformer, MessageHandler* handler)
    : transformer_(transformer), handler_(handler) {}

bool CssTagScanner::ParseCssElement(HtmlElement* element,
                                    HtmlElement::Attribute** href,
                                    const char** media,
                                    StringPieceVector* nonstandard_attributes) {
  *media = "";
  *href = nullptr;
  if (element->keyword() != HtmlName::kLink) {
    return false;
  }
  // We must have all attributes rel='stylesheet' href='name.css'; and if
  // there is a type, it must be type='text/css'. These can be in any order.
  HtmlElement::AttributeList* attrs = element->mutable_attributes();
  bool has_href = false, has_rel_stylesheet = false;
  for (auto& attr : *attrs) {
    switch (attr.keyword()) {
      case HtmlName::kHref:
        if (has_href || attr.decoding_error()) {
          // Duplicate or undecipherable href.
          return false;
        }
        *href = &attr;
        has_href = true;
        break;
      case HtmlName::kRel: {
        StringPiece rel(attr.DecodedValueOrNull());
        TrimWhitespace(&rel);
        if (!StringCaseEqual(rel, kStylesheet)) {
          // rel=something_else.  Abort.  Includes alternate stylesheets.
          return false;
        }
        has_rel_stylesheet = true;
        break;
      }
      case HtmlName::kMedia:
        *media = attr.DecodedValueOrNull();
        if (*media == nullptr) {
          // No value (media rather than media=), or decoding error
          return false;
        }
        break;
      case HtmlName::kType: {
        // If we see this, it must be type=text/css.  This attribute is not
        // required.
        StringPiece type(attr.DecodedValueOrNull());
        TrimWhitespace(&type);
        if (!StringCaseEqual(type, kTextCss)) {
          return false;
        }
        break;
      }
      case HtmlName::kTitle:
      case HtmlName::kDataPagespeedNoTransform:
      case HtmlName::kPagespeedNoTransform:
        // title= is here because it indicates a default stylesheet among
        // alternatives.  See:
        // http://www.w3.org/TR/REC-html40/present/styles.html#h-14.3.1
        // We don't alter a link for which data-pagespeed-no-transform is set.
        return false;
      default:
        // Other tags are assumed to be harmless noise; if that is not the case
        // for a particular filter, it should be detected within that filter
        // (examples: extra tags are rejected in css_combine_filter, but they're
        // preserved by css_inline_filter).
        if (nonstandard_attributes != nullptr) {
          nonstandard_attributes->push_back(attr.name_str());
        }
        break;
    }
  }

  // we require both 'href=...' and 'rel=stylesheet'.
  return (has_rel_stylesheet && has_href);
}

namespace {

// Removes the first character from *in, and puts it into *c.
// Returns true if successful
inline bool PopFirst(StringPiece* in, char* c) {
  if (!in->empty()) {
    *c = (*in)[0];
    in->remove_prefix(1);
    return true;
  } else {
    return false;
  }
}

// Since we handle incomplete input, in some cases we may not have enough of it
// available to accept or reject a construct --- in which case the routines
// will return kLexInterrupted.
enum LexResult : std::uint8_t { kLexNo, kLexYes, kLexInterrupted };

// If in starts with expected, returns kLexYes and consumes it.
inline LexResult EatLiteral(CssTagScanner::InputPortion input_kind,
                            StringPiece expected, StringPiece* in) {
  if (in->starts_with(expected)) {
    in->remove_prefix(expected.size());
    return kLexYes;
  }

  if (input_kind == CssTagScanner::kInputIncludesEnd) {
    return kLexNo;
  }

  if (in->size() >= expected.size()) {
    return kLexNo;
  }

  // This is conservative: we may already see a difference at this point.
  return kLexInterrupted;
}

// Like EatLiteral, but matches expected case-insensitively (expected must be
// lowercase). CSS functional notation and @-keywords are case-insensitive.
inline LexResult EatLiteralNoCase(CssTagScanner::InputPortion input_kind,
                                  StringPiece expected, StringPiece* in) {
  if (StringCaseStartsWith(*in, expected)) {
    in->remove_prefix(expected.size());
    return kLexYes;
  }

  if (input_kind == CssTagScanner::kInputIncludesEnd) {
    return kLexNo;
  }

  if (in->size() >= expected.size()) {
    return kLexNo;
  }

  // This is conservative: we may already see a difference at this point.
  return kLexInterrupted;
}

// Whether c, unless it is escaped, makes a url( token without quotes invalid.
inline bool IsInvalidInUnquotedUrl(char c) {
  return c == '"' || c == '\'' || c == '(' || c == 0x7f ||
         (static_cast<unsigned char>(c) < 0x20 && !IsHtmlSpace(c));
}

// Extract string- or identifier-like content from CSS until reaching the
// given terminator (which will not be included in the output), handling simple
// escapes along the way. If is_string is true, will also permit escaped line
// continuations. Returns whether the content could be successfully extracted;
// if is_string is false, that includes that it has no character which makes an
// unquoted URL invalid.
//
// *in is updated to have either the whole token or up to first clear error
// consumed.
LexResult CssExtractUntil(bool is_string,
                          CssTagScanner::InputPortion input_kind, char term,
                          StringPiece* in, GoogleString* out,
                          bool* found_term) {
  *found_term = false;

  StringPiece original_input = *in;

  char c;
  out->clear();
  while (PopFirst(in, &c)) {
    if (c == term) {
      *found_term = true;
      return kLexYes;
    } else if (c == '\\') {
      // See if it's an escape we recognize. We need to evaluate the
      // escape since they will get escaped again on output.
      // TODO(morlovich): handle hex escapes here as well. For now we just match
      // the non-whitespace stuff we ourselves produce.
      char escape_val;
      if (PopFirst(in, &escape_val)) {
        switch (escape_val) {
          case ',':
          case '\"':
          case '\'':
          case '\\':
          case '(':
          case ')':
            out->push_back(escape_val);
            break;
          case '\n':
          case '\r':
          case '\f':
            // \ before newline in strings simply disappears; for everything
            // else we fallthrough to below.
            if (is_string) {
              if (escape_val == '\r') {
                // CR+LF.
                EatLiteral(input_kind, "\n", in);
              }
              break;
            }
            FALLTHROUGH_INTENDED;
          default:
            // We are in more than a bit of trouble here: we can't accurately
            // parse everything (we don't have good enough encoding handling
            // here to represent unicode, at least), and we can't just pass it
            // through since GoogleUrl will turn \ into /, so we fail to match.
            return kLexNo;
        }
      } else {
        // We have \ but not what's afterwards.
        if (input_kind == CssTagScanner::kInputIncludesEnd) {
          // end of input -> this is messed up, not what we expect.
          return kLexNo;
        } else {
          // \ may be continued on in next chunk. Will need to retry
          // once it's available.
          *in = original_input;
          return kLexInterrupted;
        }
      }
    } else {
      if (!is_string && IsHtmlSpace(c)) {
        // Whitespace is not generally permitted in url() payload, but can
        // come before closing ).
        int i = 0;
        const int n = in->size();
        for (; i < n; ++i) {
          char ahead = (*in)[i];

          // IsHtmlSpace is, in a pleasant surprise, also appropriate for CSS.
          // (Don't worry, JS has a totally different idea of what's whitespace
          //  to keep things interesting).
          if (IsHtmlSpace(ahead)) {
            continue;
          }
          if (ahead == term) {
            // Got closing character --- skip ahead to it, and accumulate
            // whitespace.
            StrAppend(out, in->substr(0, i));
            in->remove_prefix(i);
            break;
          } else {
            // Some other character. Bail out.
            *in = StringPiece(in->data() - 1, in->size() + 1);
            return kLexYes;
          }
        }
        if (i == n) {
          // Only whitespace remains; skip it all at once rather than
          // rescanning it for every whitespace character popped.
          in->remove_prefix(n);
        }
      } else if (c == '\n' || c == '\r' || c == '\f') {
        // Strings tokens can't have unescaped newlines, so we are done here.
        // We do need to pop-back the line terminator, though.
        // (Newlines in URL tokens are handed in the case above, with other
        //  whitespace).
        *in = StringPiece(in->data() - 1, in->size() + 1);
        break;
      } else if (!is_string && IsInvalidInUnquotedUrl(c)) {
        // Escaping it on output would make the URL valid.
        return kLexNo;
      } else {
        // Normal character.
        out->push_back(c);
      }
    }
  }

  // We got to the end of *in without seeing a closing terminator.
  if (input_kind == CssTagScanner::kInputDoesNotIncludeEnd) {
    // This is a streaming parse and there may be more bytes coming in
    // ==> one of them may be the closing terminator, so we don't know.
    *in = original_input;
    return kLexInterrupted;
  }

  // Lex as an unclosed literal, serialization will retain that, and we will
  // let the browser's CSS parser's error recovery figure out what to do.
  return kLexYes;
}

// Tries to extract a string from current position into out.
// If successful, *quote_out will contain its delimeter, and *found_term
// will say whether the trailing terminator was present.
// If there is a string but we can not decode it, returns kLexNo and leaves *in
// at the opening quote, so the caller can step over the whole token.
LexResult CssExtractString(CssTagScanner::InputPortion input_kind,
                           StringPiece* in, GoogleString* out, char* quote_out,
                           bool* found_term) {
  if (in->starts_with("'") || in->starts_with("\"")) {
    const StringPiece original_input = *in;
    *quote_out = (*in)[0];
    in->remove_prefix(1);
    LexResult result =
        CssExtractUntil(true, input_kind, *quote_out, in, out, found_term);
    if (result == kLexNo) {
      *in = original_input;
    }
    return result;
  } else {
    if (in->empty() && input_kind == CssTagScanner::kInputDoesNotIncludeEnd) {
      // Empty chunk of streaming input -> can't tell if string or not?
      return kLexInterrupted;
    }
    return kLexNo;
  }
}

// Consumes the rest of a string token whose opening quote has already been
// consumed, without decoding it: we only need to know where it ends. As in
// CssExtractUntil, \ takes the next character (or CR LF) with it, and an
// unescaped newline ends the string.
LexResult CssSkipString(CssTagScanner::InputPortion input_kind, char quote,
                        StringPiece* in) {
  char c;
  while (PopFirst(in, &c)) {
    if (c == quote || c == '\n' || c == '\r' || c == '\f') {
      return kLexYes;
    } else if (c == '\\') {
      if (PopFirst(in, &c) && c == '\r') {
        EatLiteral(input_kind, "\n", in);
      }
    }
  }
  // The closing quote may be in the next chunk of streaming input; otherwise
  // the string is simply unclosed.
  if (input_kind == CssTagScanner::kInputDoesNotIncludeEnd) {
    return kLexInterrupted;
  }
  return kLexYes;
}

// Consumes the rest of a comment whose opening "/*" has already been consumed.
LexResult CssSkipComment(CssTagScanner::InputPortion input_kind,
                         StringPiece* in) {
  const size_t end = in->find("*/");
  if (end != StringPiece::npos) {
    in->remove_prefix(end + 2);
    return kLexYes;
  }
  if (input_kind == CssTagScanner::kInputDoesNotIncludeEnd) {
    return kLexInterrupted;
  }
  // An unclosed comment extends to the end of the input.
  in->remove_prefix(in->size());
  return kLexYes;
}

// Consumes the rest of an unquoted url( token that we do not understand, or
// that is not valid, up to and including the closing ')'. Quotes and comment
// openers mean nothing in it.
LexResult CssSkipUrl(CssTagScanner::InputPortion input_kind, StringPiece* in) {
  char c;
  while (PopFirst(in, &c)) {
    if (c == ')') {
      return kLexYes;
    } else if (c == '\\') {
      PopFirst(in, &c);
    }
  }
  return input_kind == CssTagScanner::kInputDoesNotIncludeEnd ? kLexInterrupted
                                                              : kLexYes;
}

// Consumes the rest of an escape whose \ has already been consumed: one
// character, or up to six hex digits and one white space character.
LexResult CssSkipEscape(CssTagScanner::InputPortion input_kind,
                        StringPiece* in) {
  size_t size = 0;
  while (size < in->size() && size < 6 && IsHexDigit((*in)[size])) {
    ++size;
  }
  if (size == 0) {
    size = 1;
  } else if (size < in->size() && IsHtmlSpace((*in)[size])) {
    size +=
        (*in)[size] == '\r' && in->substr(size + 1).starts_with("\n") ? 2 : 1;
  }
  if (size >= in->size() &&
      input_kind == CssTagScanner::kInputDoesNotIncludeEnd) {
    return kLexInterrupted;
  }
  in->remove_prefix(std::min(size, in->size()));
  return kLexYes;
}

// Whether c can be part of a CSS name. An escape can be too.
bool IsCssNameChar(char c) {
  return IsAsciiAlphaNumeric(c) || c == '-' || c == '_' ||
         static_cast<unsigned char>(c) >= 0x80;
}

bool WriteRange(const char* out_begin, const char* out_end, Writer* writer,
                MessageHandler* handler) {
  if (out_end > out_begin) {
    return writer->Write(StringPiece(out_begin, out_end - out_begin), handler);
  } else {
    return true;
  }
}

}  // namespace

void CssTagScanner::SerializeUrlUse(UrlKind kind, const GoogleString& url,
                                    bool is_quoted, bool have_term_quote,
                                    char quote, bool have_term_paren,
                                    Writer* writer, bool* ok) {
  DCHECK(kind != kNone);

  if (kind == kImport) {
    *ok = *ok && writer->Write("@import ", handler_);
  } else {
    *ok = *ok && writer->Write("url(", handler_);
  }

  if (is_quoted) {
    *ok = *ok && writer->Write(StringPiece(&quote, 1), handler_);
  }
  *ok = *ok && writer->Write(Css::EscapeUrl(url), handler_);
  if (have_term_quote) {
    *ok = *ok && writer->Write(StringPiece(&quote, 1), handler_);
  }

  if (have_term_paren) {
    *ok = *ok && writer->Write(")", handler_);
  }
}

bool CssTagScanner::TransformUrlsStreaming(
    StringPiece contents, CssTagScanner::InputPortion input_portion,
    Writer* writer) {
  bool ok = true;

  GoogleString concat_buffer;
  if (!reparse_.empty()) {
    concat_buffer = StrCat(reparse_, contents);
    contents = concat_buffer;
    reparse_.clear();
  }

  // Keeps track of which portion of input we should write out in
  // the next output batch. This an iterator-style interval, i.e.
  // [out_begin, out_end)
  const char* out_begin = contents.data();
  const char* out_end = contents.data();

  char c;
  GoogleString url;
  // The difference between remaining and *reparse_out is that remaining is
  // updated in the middle of processing, and is committed to *reparse_out only
  // when an entire chunk has been understood. This means when we are streaming
  // incrementally, unparsed can be retained until the next chunk.
  StringPiece remaining = contents;
  StringPiece reparse_candidate = remaining;
  while (PopFirst(&remaining, &c)) {
    UrlKind have_url = kNone;
    bool is_quoted = false;
    bool have_term_quote = false;
    bool have_term_paren = false;
    char quote = '?';
    // Whether what follows c, or the token that starts with it, continues a
    // name.
    bool in_name = IsCssNameChar(c) || c == '#' || c == '@';

    if (c == '@') {
      // See if we are at an @import. We provisionally set an
      // end point for batch write to exclude the @, so if we
      // write out with transformed URL, we should start with
      // @import.
      switch (EatLiteralNoCase(input_portion, "import", &remaining)) {
        case kLexYes: {
          in_name = remaining.empty() || IsCssNameChar(remaining[0]);
          TrimLeadingWhitespace(&remaining);
          // The code here handles @import "foo" and @import 'foo';
          // for @import url(... we simply pass the @import through and let
          // the code that handles url( below take care of it.
          LexResult url_argument = CssExtractString(
              input_portion, &remaining, &url, &quote, &have_term_quote);
          if (url_argument == kLexYes) {
            have_url = kImport;
            is_quoted = true;
          } else if (url_argument == kLexInterrupted) {
            reparse_candidate.CopyToString(&reparse_);
            return ok && WriteRange(out_begin, out_end, writer, handler_);
          }
          break;
        }
        case kLexInterrupted:
          reparse_candidate.CopyToString(&reparse_);
          return ok && WriteRange(out_begin, out_end, writer, handler_);
        case kLexNo:
          break;
      }
    } else if ((c == 'u' || c == 'U') && !in_name_) {
      // See if we are at url(. Also provisionally set an
      // end point for batch write to exclude the u, so if we
      // write out with transformed URL, we should start with
      // url(
      GoogleString wrapped_url;
      switch (EatLiteralNoCase(input_portion, "rl(", &remaining)) {
        case kLexYes: {
          in_name = false;
          TrimLeadingWhitespace(&remaining);
          // Note if we have a quoted URL inside url(), it needs to be
          // parsed as such.
          LexResult quoted_url_argument = CssExtractString(
              input_portion, &remaining, &url, &quote, &have_term_quote);
          if (quoted_url_argument == kLexYes && !have_term_quote &&
              !remaining.empty()) {
            // A newline ended the string, which makes it invalid. Leave it
            // alone: without that newline it would not end there.
          } else if (quoted_url_argument == kLexYes) {
            TrimLeadingWhitespace(&remaining);
            switch (EatLiteral(input_portion, ")", &remaining)) {
              case kLexYes:
                have_url = kUrl;
                is_quoted = true;
                have_term_paren = true;
                break;
              case kLexInterrupted:
                reparse_candidate.CopyToString(&reparse_);
                return ok && WriteRange(out_begin, out_end, writer, handler_);
              case kLexNo:
                break;
            }
          } else if (quoted_url_argument == kLexInterrupted) {
            reparse_candidate.CopyToString(&reparse_);
            return ok && WriteRange(out_begin, out_end, writer, handler_);
          } else if (!remaining.starts_with("'") &&
                     !remaining.starts_with("\"")) {
            // No quoted argument. (A quoted argument we could not decode is
            // left alone, and is stepped over like any other string.)
            LexResult unquoted_url_argument =
                CssExtractUntil(false, input_portion, ')', &remaining,
                                &wrapped_url, &have_term_paren);
            if (unquoted_url_argument == kLexYes &&
                (have_term_paren || remaining.empty())) {
              TrimWhitespace(wrapped_url, &url);
              have_url = kUrl;
            } else if (unquoted_url_argument != kLexInterrupted) {
              unquoted_url_argument = CssSkipUrl(input_portion, &remaining);
            }
            if (unquoted_url_argument == kLexInterrupted) {
              reparse_candidate.CopyToString(&reparse_);
              return ok && WriteRange(out_begin, out_end, writer, handler_);
            }
          }
          break;
        }
        case kLexInterrupted:
          reparse_candidate.CopyToString(&reparse_);
          return ok && WriteRange(out_begin, out_end, writer, handler_);
        case kLexNo:
          break;
      }
    } else if (c == '"' || c == '\'') {
      // A string that is not the argument of @import or url(. What looks like
      // a URL use inside it is just text: lexing a URL out of it would run
      // past its closing quote.
      if (CssSkipString(input_portion, c, &remaining) == kLexInterrupted) {
        reparse_candidate.CopyToString(&reparse_);
        return ok && WriteRange(out_begin, out_end, writer, handler_);
      }
    } else if (c == '/') {
      // Likewise for comments, which may also hold unpaired quotes.
      LexResult comment = EatLiteral(input_portion, "*", &remaining);
      if (comment == kLexYes) {
        comment = CssSkipComment(input_portion, &remaining);
      }
      if (comment == kLexInterrupted) {
        reparse_candidate.CopyToString(&reparse_);
        return ok && WriteRange(out_begin, out_end, writer, handler_);
      }
    } else if (c == '\\') {
      // An escaped character does not start anything, notably not a string. It
      // can be part of a name, unless it is a newline.
      in_name = !remaining.starts_with("\n") && !remaining.starts_with("\r") &&
                !remaining.starts_with("\f");
      if (CssSkipEscape(input_portion, &remaining) == kLexInterrupted) {
        reparse_candidate.CopyToString(&reparse_);
        return ok && WriteRange(out_begin, out_end, writer, handler_);
      }
    }

    if (have_url != kNone) {
      // See if we actually have to do something. If the transformer
      // wants to leave the URL alone, we will just pass the bytes through.
      switch (transformer_->Transform(&url)) {
        case Transformer::kSuccess: {
          // Write out the buffered up part of input.
          ok = ok && WriteRange(out_begin, out_end, writer, handler_);

          SerializeUrlUse(have_url, url, is_quoted, have_term_quote, quote,
                          have_term_paren, writer, &ok);

          // Begin accumulating input again starting from next byte.
          out_begin = remaining.data();
          break;
        }
        case Transformer::kFailure: {
          // We could not transform URL, fail fast.
          handler_->Message(kWarning, "Transform failed for url %s",
                            url.c_str());
          return false;
        }
        case Transformer::kNoChange: {
          break;
        }
      }
    }

    // remaining.data() points to the next byte to read, which is exactly
    // right after the last byte we want to output.
    out_end = remaining.data();
    reparse_candidate = remaining;
    in_name_ = in_name;
  }

  // Write out whatever got buffered at the end.
  ok = ok && WriteRange(out_begin, out_end, writer, handler_);

  return ok;
}

bool CssTagScanner::TransformUrls(StringPiece contents, Writer* writer,
                                  Transformer* transformer,
                                  MessageHandler* handler) {
  CssTagScanner scanner(transformer, handler);
  return scanner.TransformUrlsStreaming(contents, kInputIncludesEnd, writer);
}

bool CssTagScanner::HasImport(const StringPiece& contents,
                              MessageHandler* handler) {
  // Search for case insensitive @import.
  size_t pos = -1;  // So that pos + 1 == 0 below.
  const StringPiece kImport("import");
  while ((pos = contents.find("@", pos + 1)) != StringPiece::npos) {
    // Rest is everything past the @ (non-inclusive).
    StringPiece rest = contents.substr(pos + 1);
    if (StringCaseStartsWith(rest, kImport)) {
      return true;
    }
  }
  return false;
}

namespace {

bool IsCssIdentChar(char c) {
  return IsAsciiAlphaNumeric(c) || c == '-' || c == '_' ||
         static_cast<unsigned char>(c) >= 0x80;
}

// Reads the at-keyword name at the start of *rest, decoding CSS escapes and
// lowering ASCII letters, and removes it from *rest. A non-ASCII character
// (written or escaped) is kept as a byte that matches no ASCII name. Only
// names up to max_size matter to the caller: reading stops after
// max_size + 1 characters, which is enough to tell a longer name apart.
GoogleString ConsumeAtKeywordName(StringPiece* rest, size_t max_size) {
  GoogleString name;
  while (!rest->empty() && name.size() <= max_size) {
    char c = (*rest)[0];
    if (c == '\\') {
      if (rest->size() < 2 || (*rest)[1] == '\n') {
        break;  // Not a valid escape: the name ends here.
      }
      rest->remove_prefix(1);
      int value = 0;
      int digits = 0;
      while (digits < 6 && !rest->empty() && IsHexDigit((*rest)[0])) {
        char h = (*rest)[0];
        value = value * 16 +
                (IsDecimalDigit(h) ? h - '0' : LowerChar(h) - 'a' + 10);
        rest->remove_prefix(1);
        ++digits;
      }
      if (digits > 0) {
        // One whitespace ends a hex escape; CR LF counts as one.
        if (rest->starts_with("\r\n")) {
          rest->remove_prefix(2);
        } else if (!rest->empty() && IsHtmlSpace((*rest)[0])) {
          rest->remove_prefix(1);
        }
        name.push_back(value < 0x80 ? LowerChar(static_cast<char>(value))
                                    : '\x80');
      } else {
        name.push_back(LowerChar((*rest)[0]));
        rest->remove_prefix(1);
      }
    } else if (IsCssIdentChar(c)) {
      name.push_back(LowerChar(c));
      rest->remove_prefix(1);
    } else {
      break;
    }
  }
  return name;
}

}  // namespace

bool CssTagScanner::HasParentScopedRule(const StringPiece& contents) {
  return HasParentScopedRuleWithMemoLimit(contents, kParentScopedRuleMemoLimit,
                                          nullptr);
}

bool CssTagScanner::HasParentScopedRuleWithMemoLimit(
    const StringPiece& contents, size_t memo_limit, size_t* memo_bytes) {
  const StringPiece kScope("scope");
  const size_t npos = StringPiece::npos;
  // Two memos keep this linear on input such as "@scope /*@scope /*...":
  // where the last search for a comment end started and what it found, and
  // one bit for each position just after a comment end that a walk went
  // through. A walk from a given position always stops at the same place,
  // and a walk that stops anywhere but at a "(" ends the scan, so a set bit
  // means the walk from there reaches a "(". The bits are allocated once,
  // for the positions from the first one needed up to the end of the text,
  // but for no more than memo_limit positions; a walk past them makes the
  // scan answer true. The limit counts from the first comment skipped, so on
  // a style over 8 MiB a walk that gets further than that past it answers
  // true even for a rule with a scope-start selector (conservative: the
  // stylesheet stays in place).
  size_t comment_search_from = npos;
  size_t comment_end = npos;
  std::vector<uint64_t> reaches_paren;
  bool memo_allocated = false;
  size_t memo_base = 0;
  size_t memo_positions = 0;
  if (memo_bytes != nullptr) {
    *memo_bytes = 0;
  }
  size_t pos = -1;  // So that pos + 1 == 0 below.
  while ((pos = contents.find("@", pos + 1)) != npos) {
    StringPiece name_and_rest = contents.substr(pos + 1);
    // The name is decoded, so an escaped "@\73 cope" counts, and "@scoped"
    // and the like are other at-rules.
    if (ConsumeAtKeywordName(&name_and_rest, kScope.size()) != kScope) {
      continue;
    }
    // Skip whitespace and comments. Anything but the "(" that opens a
    // scope-start selector ("{", "to", the end of the text) means the rule
    // has none.
    size_t at = contents.size() - name_and_rest.size();
    bool joined_earlier_walk = false;
    for (;;) {
      while (at < contents.size() && IsHtmlSpace(contents[at])) {
        ++at;
      }
      if (contents.substr(at, 2) != "/*") {
        break;
      }
      const size_t from = at + 2;
      // A search that started at or before 'from' and ended at or after it
      // found the first comment end from 'from' too.
      if (comment_search_from == npos || from < comment_search_from ||
          from > comment_end) {
        comment_search_from = from;
        comment_end = contents.find("*/", from);
      }
      if (comment_end == npos) {
        return true;  // An unclosed comment: there is no "(" after it.
      }
      at = comment_end + 2;
      if (!memo_allocated) {
        memo_allocated = true;
        memo_base = at;
        memo_positions = std::min(contents.size() - at + 1, memo_limit);
        reaches_paren.assign((memo_positions + 63) / 64, 0);
        if (memo_bytes != nullptr) {
          *memo_bytes = reaches_paren.size() * sizeof(uint64_t);
        }
      }
      // Walks reach positions in increasing order, and a later @scope starts
      // after an earlier one, so 'at' is not below memo_base; if it were, the
      // difference would wrap around and be past the memo too.
      const size_t index = at - memo_base;
      if (index >= memo_positions) {
        return true;  // Past the memo: answer conservatively.
      }
      uint64_t& word = reaches_paren[index / 64];
      const uint64_t bit = uint64_t{1} << (index % 64);
      if ((word & bit) != 0) {
        joined_earlier_walk = true;  // An earlier walk went on from here.
        break;
      }
      // Set now; if this walk does not reach a "(", the scan ends below.
      word |= bit;
    }
    if (!joined_earlier_walk &&
        (at >= contents.size() || contents[at] != '(')) {
      return true;
    }
  }
  return false;
}

namespace {

bool IsCssNewline(char c) { return c == '\n' || c == '\r' || c == '\f'; }

// Whether css starts with an escape: a backslash and anything but a newline.
bool StartsCssEscape(StringPiece css) {
  return css.size() >= 2 && css[0] == '\\' && !IsCssNewline(css[1]);
}

// Whether css starts with an identifier (as after the '@' of an at-keyword).
bool StartsCssIdent(StringPiece css) {
  if (css.starts_with("--")) {
    return true;
  }
  if (css.starts_with("-")) {
    css.remove_prefix(1);
  }
  return StartsCssEscape(css) ||
         (!css.empty() && css[0] != '-' && !IsDecimalDigit(css[0]) &&
          IsCssIdentChar(css[0]));
}

// Removes the quoted string at the start of *css. A newline ends a string too
// and is left in place. Returns false if the text ends first.
bool SkipCssStringToken(StringPiece* css) {
  const char quote = (*css)[0];
  size_t i = 1;
  while (i < css->size()) {
    const char c = (*css)[i];
    if (c == quote || IsCssNewline(c)) {
      css->remove_prefix(c == quote ? i + 1 : i);
      return true;
    }
    if (c == '\\') {
      // CR LF is one newline.
      i += css->substr(i + 1).starts_with("\r\n") ? 3 : 2;
    } else {
      ++i;
    }
  }
  return false;
}

// Removes the rest of an unquoted url( token, or of a malformed one, from the
// start of *css: both end at the first ')' that is not escaped. Returns false
// if the text ends first.
bool SkipCssUrlToken(StringPiece* css) {
  size_t i = 0;
  while (i < css->size()) {
    if ((*css)[i] == ')') {
      css->remove_prefix(i + 1);
      return true;
    }
    i += StartsCssEscape(css->substr(i)) ? 2 : 1;
  }
  return false;
}

}  // namespace

bool CssTagScanner::EndsBetweenRules(StringPiece css) {
  const size_t kWholeName = StringPiece::npos;
  enum { kBetweenRules, kInAtRule, kInQualifiedRule } state = kBetweenRules;
  // The closing characters of the open blocks, outermost first.
  GoogleString closers;
  while (!css.empty()) {
    const char c = css[0];
    if (IsHtmlSpace(c)) {
      css.remove_prefix(1);
      continue;
    }
    if (css.starts_with("/*")) {
      const size_t end = css.find("*/", 2);
      if (end == StringPiece::npos) {
        return false;
      }
      css.remove_prefix(end + 2);
      continue;
    }
    if (state == kBetweenRules) {
      // Ignored here, and an ordinary token everywhere else.
      if (css.starts_with("<!--")) {
        css.remove_prefix(4);
        continue;
      }
      if (css.starts_with("-->")) {
        css.remove_prefix(3);
        continue;
      }
      state = (c == '@' && StartsCssIdent(css.substr(1))) ? kInAtRule
                                                          : kInQualifiedRule;
    }
    if (c == '"' || c == '\'') {
      if (!SkipCssStringToken(&css)) {
        return false;
      }
    } else if (c == '@' || c == '#') {
      // The name that follows is not a url( function.
      css.remove_prefix(1);
      ConsumeAtKeywordName(&css, kWholeName);
    } else if (IsCssIdentChar(c) || StartsCssEscape(css)) {
      if (ConsumeAtKeywordName(&css, kWholeName) == "url" &&
          css.starts_with("(")) {
        StringPiece argument = css.substr(1);
        while (!argument.empty() && IsHtmlSpace(argument[0])) {
          argument.remove_prefix(1);
        }
        // With a quoted argument it is an ordinary function.
        if (!argument.starts_with("\"") && !argument.starts_with("'")) {
          css = argument;
          if (!SkipCssUrlToken(&css)) {
            return false;
          }
        }
      }
    } else {
      css.remove_prefix(1);
      if (c == '(') {
        closers.push_back(')');
      } else if (c == '[') {
        closers.push_back(']');
      } else if (c == '{') {
        closers.push_back('}');
      } else if (!closers.empty()) {
        if (c == closers.back()) {
          closers.pop_back();
          if (closers.empty() && c == '}') {
            state = kBetweenRules;  // The block of the rule.
          }
        }
      } else if (c == ';' && state == kInAtRule) {
        state = kBetweenRules;
      }
    }
  }
  return state == kBetweenRules;
}

bool CssTagScanner::HasUrl(const StringPiece& contents) {
  return (FindIgnoreCase(contents, CssTagScanner::kUriValue) !=
          StringPiece::npos);
}

bool CssTagScanner::IsStylesheetOrAlternate(
    const StringPiece& attribute_value) {
  StringPieceVector values;
  SplitStringPieceToVector(attribute_value, " ", &values, true);
  for (auto value : values) {
    if (StringCaseEqual(value, kStylesheet)) {
      return true;
    }
  }
  return false;
}

bool CssTagScanner::IsAlternateStylesheet(const StringPiece& attribute_value) {
  bool has_stylesheet = false;
  bool has_alternate = false;
  StringPieceVector values;
  SplitStringPieceToVector(attribute_value, " ", &values, true);
  for (auto value : values) {
    if (StringCaseEqual(value, kStylesheet)) {
      has_stylesheet = true;
    } else if (StringCaseEqual(value, kAlternate)) {
      has_alternate = true;
    }
  }

  return has_stylesheet && has_alternate;
}

RewriteDomainTransformer::RewriteDomainTransformer(
    const GoogleUrl* old_base_url, const GoogleUrl* new_base_url,
    const ServerContext* server_context, const RewriteOptions* options,
    MessageHandler* handler)
    : old_base_url_(old_base_url),
      new_base_url_(new_base_url),
      server_context_(server_context),
      options_(options),
      handler_(handler),
      trim_urls_(true) {}

RewriteDomainTransformer::~RewriteDomainTransformer() {}

CssTagScanner::Transformer::TransformStatus RewriteDomainTransformer::Transform(
    GoogleString* str) {
  // A fragment-only reference such as url(#clip) names an element of the
  // document that uses the stylesheet, wherever the stylesheet is served
  // from, so it stays as written.
  if (css_util::IsReferenceToDocument(*str)) {
    return kNoChange;
  }
  GoogleString rewritten;  // Result of rewriting domain.
  GoogleString out;        // Result after trimming.
  if (DomainRewriteFilter::Rewrite(*str, *old_base_url_, server_context_,
                                   options_, true, /* apply_sharding */
                                   true,           /* apply_domain_suffix */
                                   &rewritten) == DomainRewriteFilter::kFail) {
    return kFailure;
  }
  // Note: Even if Rewrite() returned kDomainUnchanged, it will still absolutify
  // the URL into rewritten. We may return kSuccess if that URL does not get
  // re-trimmed to the original string.

  // Note: Because of complications with sharding, we cannot trim
  // sharded resources against the final sharded domain of the CSS file.
  // Specifically, that final domain depends upon the precise text of that
  // we are altering here.
  if (!trim_urls_ ||
      !UrlLeftTrimFilter::Trim(*new_base_url_, rewritten, &out, handler_)) {
    // If we couldn't trim rewritten -> out, just copy it (swap is optimization)
    out.swap(rewritten);
  }

  if (out == *str) {
    return kNoChange;
  } else {
    str->swap(out);
    return kSuccess;
  }
}

}  // namespace net_instaweb

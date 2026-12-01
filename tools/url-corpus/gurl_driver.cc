// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// URL corpus driver for googleurl (tools/url-corpus/generate.py builds and
// runs it for the module's reference column).
//
// Same protocol as ada_driver.cc: reads "<has_base> <base_hex> <input_hex>"
// per line and writes "V <spec_hex>" for a valid result or "I -" for an
// invalid one. With a base, the input is resolved the way GURL::Resolve does
// it; an invalid base gives an invalid result.

#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include "url/gurl.h"

namespace {

int HexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::optional<std::string> FromHex(std::string_view hex) {
  std::string out;
  if (hex == "-") return out;
  if (hex.size() % 2 != 0) return std::nullopt;
  for (size_t i = 0; i < hex.size(); i += 2) {
    const int hi = HexValue(hex[i]);
    const int lo = HexValue(hex[i + 1]);
    if (hi < 0 || lo < 0) return std::nullopt;
    out.push_back(static_cast<char>(hi * 16 + lo));
  }
  return out;
}

std::string ToHex(std::string_view bytes) {
  static constexpr char kDigits[] = "0123456789abcdef";
  if (bytes.empty()) return "-";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const char c : bytes) {
    const auto b = static_cast<unsigned char>(c);
    out.push_back(kDigits[b >> 4]);
    out.push_back(kDigits[b & 0xf]);
  }
  return out;
}

}  // namespace

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    const size_t sp1 = line.find(' ');
    const size_t sp2 = sp1 == std::string::npos ? sp1 : line.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return 2;
    const std::string_view view(line);
    const bool has_base = view.substr(0, sp1) == "1";
    const auto base = FromHex(view.substr(sp1 + 1, sp2 - sp1 - 1));
    const auto input = FromHex(view.substr(sp2 + 1));
    if (!base || !input) return 2;

    const GURL url = has_base ? GURL(*base).Resolve(*input) : GURL(*input);
    if (url.is_valid()) {
      std::cout << "V " << ToHex(url.spec()) << "\n";
    } else {
      std::cout << "I -\n";
    }
  }
  return 0;
}

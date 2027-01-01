//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/query/trigram.h"

#include <algorithm>
#include <cstdio>

#include "fintan/unicode/utf8.h"

namespace fintan::query {

namespace {

char fold_byte(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

void describe_into(const TrigramQuery& plan, std::string& out) {
  if (plan.op == TrigramQuery::Op::all) {
    out += "all";
    return;
  }
  out += plan.op == TrigramQuery::Op::all_of ? "and(" : "or(";
  bool first = true;
  const auto comma = [&] {
    if (!first) out += ", ";
    first = false;
  };
  for (const std::uint32_t t : plan.trigrams) {
    comma();
    for (const int shift : {16, 8, 0}) {
      const auto byte = static_cast<unsigned char>((t >> shift) & 0xFF);
      if (byte >= 0x20 && byte < 0x7F) {
        out += static_cast<char>(byte);
      } else {
        char hex[5];
        std::snprintf(hex, sizeof hex, "\\x%02X", byte);
        out += hex;
      }
    }
  }
  for (const auto& sub : plan.subs) {
    comma();
    describe_into(sub, out);
  }
  out += ")";
}

void merge_trigrams(std::vector<std::uint32_t>& into, const std::vector<std::uint32_t>& more) {
  std::vector<std::uint32_t> out;
  std::set_union(into.begin(), into.end(), more.begin(), more.end(), std::back_inserter(out));
  into = std::move(out);
}

}  // namespace

std::uint32_t trigram(char a, char b, char c) {
  return (static_cast<std::uint32_t>(static_cast<unsigned char>(fold_byte(a))) << 16) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(fold_byte(b))) << 8) | static_cast<unsigned char>(fold_byte(c));
}

std::vector<std::uint32_t> trigrams(std::string_view value) {
  std::vector<std::uint32_t> out;
  if (value.size() < 3) return out;
  out.reserve(value.size() - 2);
  for (std::size_t i = 0; i + 2 < value.size(); ++i) out.push_back(trigram(value[i], value[i + 1], value[i + 2]));
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

bool accepts(const TrigramQuery& plan, const std::vector<std::uint32_t>& held) {
  const auto has = [&](std::uint32_t t) { return std::binary_search(held.begin(), held.end(), t); };
  switch (plan.op) {
    case TrigramQuery::Op::all:
      return true;
    case TrigramQuery::Op::all_of:
      return std::all_of(plan.trigrams.begin(), plan.trigrams.end(), has) &&
             std::all_of(plan.subs.begin(), plan.subs.end(), [&](const TrigramQuery& sub) { return accepts(sub, held); });
    case TrigramQuery::Op::any_of:
      return std::any_of(plan.trigrams.begin(), plan.trigrams.end(), has) ||
             std::any_of(plan.subs.begin(), plan.subs.end(), [&](const TrigramQuery& sub) { return accepts(sub, held); });
  }
  return true;
}

std::string describe(const TrigramQuery& plan) {
  std::string out;
  describe_into(plan, out);
  return out;
}

std::string fold_ascii(std::string_view bytes) {
  std::string out(bytes);
  for (char& c : out) c = fold_byte(c);
  return out;
}

TrigramQuery contains(std::string_view bytes) {
  TrigramQuery out;
  if (bytes.size() < 3) return out;
  out.op = TrigramQuery::Op::all_of;
  out.trigrams = trigrams(bytes);
  return out;
}

TrigramQuery both(TrigramQuery a, TrigramQuery b) {
  if (a.op == TrigramQuery::Op::all) return b;
  if (b.op == TrigramQuery::Op::all) return a;
  TrigramQuery out;
  out.op = TrigramQuery::Op::all_of;
  for (auto* side : {&a, &b}) {
    if (side->op == TrigramQuery::Op::all_of) {
      merge_trigrams(out.trigrams, side->trigrams);
      for (auto& sub : side->subs) out.subs.push_back(std::move(sub));
    } else if (side->trigrams.size() == 1 && side->subs.empty()) {
      merge_trigrams(out.trigrams, side->trigrams);
    } else {
      out.subs.push_back(std::move(*side));
    }
  }
  if (out.subs.empty() && out.trigrams.empty()) out.op = TrigramQuery::Op::all;
  return out;
}

TrigramQuery either(TrigramQuery a, TrigramQuery b) {
  if (a.op == TrigramQuery::Op::all || b.op == TrigramQuery::Op::all) return {};
  TrigramQuery out;
  out.op = TrigramQuery::Op::any_of;
  for (auto* side : {&a, &b}) {
    if (side->op == TrigramQuery::Op::any_of) {
      merge_trigrams(out.trigrams, side->trigrams);
      for (auto& sub : side->subs) out.subs.push_back(std::move(sub));
    } else if (side->trigrams.size() == 1 && side->subs.empty()) {
      merge_trigrams(out.trigrams, side->trigrams);
    } else {
      out.subs.push_back(std::move(*side));
    }
  }
  return out;
}

TrigramQuery plan_term(std::string_view value) { return contains(value); }

TrigramQuery plan_prefix(std::string_view prefix) { return contains(prefix); }

TrigramQuery plan_wildcard(std::string_view pattern) {
  // Each run of literal code points between wild ones must appear in the value, as its bytes. The replacement character
  // is wild here: the matcher reads it for any byte that is not UTF-8, which has other bytes in the value.
  TrigramQuery plan;
  std::string run;
  const std::u32string decoded = unicode::decode_utf8(pattern);
  for (std::size_t i = 0; i < decoded.size(); ++i) {
    char32_t c = decoded[i];
    if (c == U'\\' && i + 1 < decoded.size()) {
      c = decoded[++i];
    } else if (c == U'*' || c == U'?' || c == kReplacement) {
      plan = both(std::move(plan), contains(run));
      run.clear();
      continue;
    }
    run += unicode::encode_utf8(std::u32string(1, c));
  }
  return both(std::move(plan), contains(run));
}

bool proven_by_trigrams(std::string_view pattern, bool case_insensitive) {
  std::size_t at = 0;
  const auto stars = [&] {
    const std::size_t from = at;
    while (at < pattern.size() && pattern[at] == '*') ++at;
    return at - from;
  };
  if (stars() == 0) return false;
  if (at == pattern.size()) return true;
  std::string run;
  for (; at < pattern.size() && pattern[at] != '*'; ++at) {
    char c = pattern[at];
    if (c == '?') return false;
    if (c == '\\' && at + 1 < pattern.size()) c = pattern[++at];
    if (static_cast<unsigned char>(c) >= 0x80) return false;
    run += c;
  }
  if (run.size() != 3 || stars() == 0 || at != pattern.size()) return false;
  return case_insensitive || std::none_of(run.begin(), run.end(), [](char c) { return fold_byte(c) >= 'a' && fold_byte(c) <= 'z'; });
}

}  // namespace fintan::query

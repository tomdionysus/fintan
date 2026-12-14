//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/unicode/word_break.h"

#include <algorithm>

#include "fintan/unicode/ucd.h"

namespace fintan::unicode {
namespace {

using WB = WordBreak;

// What no rule from WB5 on names: the start or end of the text, and a run of Extend, Format or ZWJ that WB4 left
// standing because it follows a newline or the start.
constexpr WB kNone = WB::Other;

bool ignorable(WB p) { return p == WB::Extend || p == WB::Format || p == WB::ZWJ; }
bool newline(WB p) { return p == WB::Newline || p == WB::CR || p == WB::LF; }
bool ahletter(WB p) { return p == WB::ALetter || p == WB::Hebrew_Letter; }
bool midnumletq(WB p) { return p == WB::MidNumLet || p == WB::Single_Quote; }

class Breaker {
 public:
  explicit Breaker(std::u32string_view text) : _text(text), _p(text.size()) {
    for (std::size_t i = 0; i < text.size(); ++i) _p[i] = word_break(text[i]);
  }

  // Whether there is a boundary between i - 1 and i, for 0 < i < size.
  bool breaks(std::size_t i) const {
    const WB left = _p[i - 1];
    const WB right = _p[i];
    if (left == WB::CR && right == WB::LF) return false;                   // WB3
    if (newline(left) || newline(right)) return true;                      // WB3a, WB3b
    if (left == WB::ZWJ && extended_pictographic(_text[i])) return false;  // WB3c
    if (left == WB::WSegSpace && right == WB::WSegSpace) return false;     // WB3d
    if (ignorable(right)) return false;                                    // WB4

    // From here on, by WB4, each character carries the Extend, Format and ZWJ after it: L and LL are the characters
    // before the boundary with those skipped, R and RR the characters after it.
    const std::size_t l = before(i);
    const WB L = at(l);
    const WB LL = l == kEnd ? kNone : at(before(l));
    const WB R = right;
    const WB RR = at(after(i));

    if (ahletter(L) && ahletter(R)) return false;                                                                                // WB5
    if (ahletter(L) && (R == WB::MidLetter || midnumletq(R)) && ahletter(RR)) return false;                                      // WB6
    if (ahletter(LL) && (L == WB::MidLetter || midnumletq(L)) && ahletter(R)) return false;                                      // WB7
    if (L == WB::Hebrew_Letter && R == WB::Single_Quote) return false;                                                           // WB7a
    if (L == WB::Hebrew_Letter && R == WB::Double_Quote && RR == WB::Hebrew_Letter) return false;                                // WB7b
    if (LL == WB::Hebrew_Letter && L == WB::Double_Quote && R == WB::Hebrew_Letter) return false;                                // WB7c
    if (L == WB::Numeric && R == WB::Numeric) return false;                                                                      // WB8
    if (ahletter(L) && R == WB::Numeric) return false;                                                                           // WB9
    if (L == WB::Numeric && ahletter(R)) return false;                                                                           // WB10
    if (LL == WB::Numeric && (L == WB::MidNum || midnumletq(L)) && R == WB::Numeric) return false;                               // WB11
    if (L == WB::Numeric && (R == WB::MidNum || midnumletq(R)) && RR == WB::Numeric) return false;                               // WB12
    if (L == WB::Katakana && R == WB::Katakana) return false;                                                                    // WB13
    if ((ahletter(L) || L == WB::Numeric || L == WB::Katakana || L == WB::ExtendNumLet) && R == WB::ExtendNumLet) return false;  // WB13a
    if (L == WB::ExtendNumLet && (ahletter(R) || R == WB::Numeric || R == WB::Katakana)) return false;                           // WB13b
    if (L == WB::Regional_Indicator && R == WB::Regional_Indicator) {
      // WB15, WB16: regional indicators pair from the start of their run.
      std::size_t run = 0;
      for (std::size_t k = l; k != kEnd && at(k) == WB::Regional_Indicator; k = before(k)) ++run;
      return run % 2 == 0;
    }
    return true;  // WB999
  }

 private:
  static constexpr std::size_t kEnd = static_cast<std::size_t>(-1);

  WB at(std::size_t k) const { return k == kEnd ? kNone : _p[k]; }

  // The character before position i, skipping what WB4 attaches to it; kEnd at the start. A run of Extend, Format or
  // ZWJ at the start of the text or after a newline stands as itself, and no later rule names it.
  std::size_t before(std::size_t i) const {
    if (i == 0) return kEnd;
    std::size_t k = i - 1;
    while (ignorable(_p[k])) {
      if (k == 0 || newline(_p[k - 1])) return kStanding;
      --k;
    }
    return k;
  }

  // The character after the one at i, skipping what WB4 attaches to it; kEnd at the end.
  std::size_t after(std::size_t i) const {
    std::size_t k = i + 1;
    while (k < _p.size() && ignorable(_p[k])) ++k;
    return k < _p.size() ? k : kEnd;
  }

  // Stands for a run WB4 left alone: it names no property any rule from WB5 on matches, and has nothing before it.
  static constexpr std::size_t kStanding = kEnd;

  std::u32string_view _text;
  std::vector<WB> _p;
};

}  // namespace

std::vector<std::size_t> word_boundaries(std::u32string_view text) {
  std::vector<std::size_t> out{0};  // WB1
  if (text.empty()) return out;
  const Breaker breaker(text);
  for (std::size_t i = 1; i < text.size(); ++i)
    if (breaker.breaks(i)) out.push_back(i);
  out.push_back(text.size());  // WB2
  return out;
}

std::vector<Segment> words(std::u32string_view text) {
  std::vector<Segment> out;
  const auto boundaries = word_boundaries(text);
  for (std::size_t b = 1; b < boundaries.size(); ++b) {
    const auto begin = text.begin() + static_cast<std::ptrdiff_t>(boundaries[b - 1]);
    const auto end = text.begin() + static_cast<std::ptrdiff_t>(boundaries[b]);
    if (std::any_of(begin, end, letter_or_number)) out.push_back({boundaries[b - 1], boundaries[b]});
  }
  return out;
}

}  // namespace fintan::unicode

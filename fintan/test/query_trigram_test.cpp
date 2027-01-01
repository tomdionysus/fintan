//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/query/term_match.h"
#include "fintan/query/trigram.h"

// The trigram plan of a wildcard field's queries: every value the matcher accepts holds trigrams the plan accepts, so
// narrowing by the plan loses nothing, and a useful plan turns away values that cannot match.

using fintan::query::accepts;
using fintan::query::CompiledRegexp;
using fintan::query::describe;
using fintan::query::plan_prefix;
using fintan::query::plan_term;
using fintan::query::plan_wildcard;
using fintan::query::trigram;
using fintan::query::TrigramQuery;
using fintan::query::trigrams;
using fintan::query::wildcard_matches;

namespace {

bool admits(const TrigramQuery& plan, const std::string& value) { return accepts(plan, trigrams(value)); }

}  // namespace

TEST(Trigram, AValueGivesItsDistinctByteTrigramsAsciiFoldedAscending) {
  EXPECT_EQ(trigrams("AbcD"), (std::vector<std::uint32_t>{trigram('a', 'b', 'c'), trigram('b', 'c', 'd')}));
  EXPECT_EQ(trigrams("aaaa"), (std::vector<std::uint32_t>{trigram('a', 'a', 'a')}));
  EXPECT_TRUE(trigrams("ab").empty());
  EXPECT_TRUE(trigrams("").empty());
  EXPECT_EQ(trigrams("\xFF\xFE"
                     "A"),
            (std::vector<std::uint32_t>{trigram('\xFF', '\xFE', 'a')}));  // not UTF-8: bytes
  EXPECT_EQ(trigram('a', 'b', 'c'), 0x616263u);
}

TEST(Trigram, APlanWithNoTrigramAdmitsEveryValue) {
  EXPECT_EQ(plan_wildcard("*ab*").op, TrigramQuery::Op::all);
  EXPECT_EQ(plan_wildcard("*").op, TrigramQuery::Op::all);
  EXPECT_EQ(CompiledRegexp("ab").plan().op, TrigramQuery::Op::all);
  EXPECT_EQ(CompiledRegexp(".*").plan().op, TrigramQuery::Op::all);
  EXPECT_EQ(CompiledRegexp(".*(abcd|e).*").plan().op, TrigramQuery::Op::all) << describe(CompiledRegexp(".*(abcd|e).*").plan());
  EXPECT_TRUE(admits(plan_wildcard("*ab*"), ""));
}

TEST(Trigram, AWildcardNeedsTheTrigramsOfItsLiteralRuns) {
  const auto plan = plan_wildcard("*->load(*");
  EXPECT_TRUE(admits(plan, "x->load(y)"));
  EXPECT_TRUE(admits(plan, "X->LOAD(Y)"));  // trigrams are folded: the check decides the case
  EXPECT_FALSE(admits(plan, "x->lod(y)"));
  EXPECT_FALSE(admits(plan_wildcard("*abc|def*"), "abc def"));  // a literal bar is a byte like any other
  EXPECT_TRUE(admits(plan_wildcard("*abc|def*"), "abc|def"));
  EXPECT_FALSE(admits(plan_wildcard("*ab\\*cd*"), "abxcd"));
}

TEST(Trigram, ATermAndAPrefixNeedTheirTrigrams) {
  EXPECT_TRUE(admits(plan_term("Hello"), "hello"));
  EXPECT_FALSE(admits(plan_term("Hello"), "help"));
  EXPECT_TRUE(admits(plan_prefix("int main"), "int main(void)"));
  EXPECT_FALSE(admits(plan_prefix("int main"), "int mian"));
}

TEST(Trigram, ARegexpNeedsWhatEveryMatchHolds) {
  const auto plan = CompiledRegexp(".*fo.*ba[rz].*").plan();
  EXPECT_TRUE(admits(plan, "fo bar"));
  EXPECT_TRUE(admits(plan, "fo baz"));
  EXPECT_FALSE(admits(plan, "fo qux")) << describe(plan);
  const auto either = CompiledRegexp(".*(open|close)_file.*").plan();
  EXPECT_TRUE(admits(either, "close_file(f)"));
  EXPECT_FALSE(admits(either, "remove_file(f)")) << describe(either);
  EXPECT_FALSE(admits(CompiledRegexp("abc(d)+e").plan(), "abc"));
  EXPECT_TRUE(admits(CompiledRegexp("abc(d)?e", true).plan(), "ABCE"));
}

TEST(Trigram, ALongValueWithoutABreakIsPlannedAndChecked) {
  std::string value(20000, 'q');
  value += "needle";
  EXPECT_TRUE(admits(plan_wildcard("*needle*"), value));
  EXPECT_TRUE(wildcard_matches("*needle*", value));
  EXPECT_FALSE(admits(plan_wildcard("*nettle*"), value));
}

TEST(Trigram, CaseInsensitiveNonAsciiPlansAsItMatches) {
  const std::string upper = "caf\xC3\x89";  // E acute, upper case
  const std::string lower = "caf\xC3\xA9";
  EXPECT_TRUE(admits(plan_wildcard("*" + lower + "*"), lower));
  EXPECT_FALSE(admits(plan_wildcard("*" + lower + "*"), upper));  // never folded, so never matched
  EXPECT_FALSE(wildcard_matches("*" + lower + "*", upper, true));
}

// The property: for drawn patterns and values over a small alphabet, whatever the matcher accepts the plan admits.
TEST(Trigram, ThePlanAdmitsEveryValueTheMatcherAccepts) {
  std::mt19937 draw(20261231);
  const std::string letters = "abAB|";
  const auto pick = [&](std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(draw); };
  const auto value_of = [&] {
    std::string value;
    for (std::size_t i = pick(12); i > 0; --i) value += letters[pick(letters.size())];
    return value;
  };
  const auto wildcard_of = [&] {
    std::string pattern;
    for (std::size_t i = pick(8) + 1; i > 0; --i) {
      const std::size_t c = pick(8);
      pattern += c == 0 ? "*" : c == 1 ? "?" : c == 2 ? "\\|" : std::string(1, letters[pick(4)]);
    }
    return pattern;
  };
  std::function<std::string(int)> regexp_of = [&](int depth) {
    std::string pattern;
    for (std::size_t i = pick(4) + 1; i > 0; --i) {
      const std::size_t c = pick(depth > 0 ? 10 : 7);
      std::string atom = c == 0 ? "." : c == 1 ? "[ab]" : c == 2 ? "[^a]" : std::string(1, letters[pick(4)]);
      if (c >= 7) atom = "(" + regexp_of(depth - 1) + (pick(2) ? "|" + regexp_of(depth - 1) : "") + ")";
      const std::size_t r = pick(8);
      atom += r == 0 ? "*" : r == 1 ? "+" : r == 2 ? "?" : r == 3 ? "{2}" : r == 4 ? "{1,3}" : "";
      pattern += atom;
    }
    return pattern;
  };
  std::size_t matched = 0;
  for (int round = 0; round < 4000; ++round) {
    const bool folding = pick(2) == 1;
    const std::string wildcard = wildcard_of();
    const std::string regexp = regexp_of(2);
    const CompiledRegexp compiled(regexp, folding);
    for (int v = 0; v < 8; ++v) {
      const std::string value = value_of();
      if (wildcard_matches(wildcard, value, folding)) {
        ++matched;
        ASSERT_TRUE(admits(plan_wildcard(wildcard), value)) << wildcard << " on " << value << ": " << describe(plan_wildcard(wildcard));
      }
      if (compiled.matches(value)) {
        ++matched;
        ASSERT_TRUE(admits(compiled.plan(), value)) << regexp << " on " << value << ": " << describe(compiled.plan());
      }
    }
  }
  EXPECT_GT(matched, 2000u);  // the draw matches often enough to prove something
}

TEST(Trigram, TheReplacementCharacterIsNeverPlannedAsItself) {
  const std::string broken =
      "ab\xFF"
      "cd";  // the matcher reads the 0xFF as U+FFFD
  ASSERT_TRUE(
      wildcard_matches("*b\xEF\xBF\xBD"
                       "c*",
                       broken));
  EXPECT_TRUE(admits(plan_wildcard("*b\xEF\xBF\xBD"
                                   "c*"),
                     broken));
  ASSERT_TRUE(CompiledRegexp(".*b\xEF\xBF\xBD"
                             "c.*")
                  .matches(broken));
  EXPECT_TRUE(admits(CompiledRegexp(".*b\xEF\xBF\xBD"
                                    "c.*")
                         .plan(),
                     broken));
}

// From the definition: the candidates are the matches only for stars alone, or stars around one run of three ASCII
// bytes; and a run with a letter only when either case matches, since a trigram is folded.
TEST(Trigram, ALeafOfThreeBytesBetweenStarsIsProvenByItsTrigram) {
  using fintan::query::proven_by_trigrams;
  EXPECT_TRUE(proven_by_trigrams("*", false));
  EXPECT_TRUE(proven_by_trigrams("***", true));
  EXPECT_FALSE(proven_by_trigrams("", true));  // the empty value alone
  EXPECT_TRUE(proven_by_trigrams("*abc*", true));
  EXPECT_FALSE(proven_by_trigrams("*abc*", false));  // the trigram holds ABC too
  EXPECT_FALSE(proven_by_trigrams("*1;Z*", false));
  EXPECT_TRUE(proven_by_trigrams("*(1;*", false));     // no letter, so no other case
  EXPECT_TRUE(proven_by_trigrams("**a\\*b**", true));  // an escaped star is a byte of the run
  EXPECT_FALSE(proven_by_trigrams("abc*", true));      // held at an end
  EXPECT_FALSE(proven_by_trigrams("*abc", true));
  EXPECT_FALSE(proven_by_trigrams("*ab*", true));    // under three bytes, every document is a candidate
  EXPECT_FALSE(proven_by_trigrams("*abcd*", true));  // its two trigrams may stand apart
  EXPECT_FALSE(proven_by_trigrams("*a?c*", true));
  EXPECT_FALSE(proven_by_trigrams("*abc*def*", true));
  EXPECT_FALSE(proven_by_trigrams("*\xe2\x82\xac*", true));  // not ASCII
}

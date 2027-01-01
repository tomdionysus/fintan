//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

#include "fintan/query/term_match.h"

// Wildcards, regexps and edit distance, each on code points and against the whole term.

using fintan::query::CompiledRegexp;
using fintan::query::wildcard_matches;
using fintan::query::within_edits;

TEST(TermMatch, AWildcardStarIsAnyRunAndAQuestionMarkOneCodePoint) {
  EXPECT_TRUE(wildcard_matches("f*x", "fox"));
  EXPECT_TRUE(wildcard_matches("f*x", "fx"));
  EXPECT_TRUE(wildcard_matches("f*x", "foobarx"));
  EXPECT_FALSE(wildcard_matches("f*x", "foxy"));
  EXPECT_TRUE(wildcard_matches("f?x", "fox"));
  EXPECT_FALSE(wildcard_matches("f?x", "fx"));
  EXPECT_TRUE(wildcard_matches("*", ""));
  EXPECT_TRUE(wildcard_matches("caf?", "caf\xC3\xA9"));  // one code point, two bytes
  EXPECT_FALSE(wildcard_matches("caf??", "caf\xC3\xA9"));
  EXPECT_TRUE(wildcard_matches("*a*b*a*", "xxaxxbxxaxx"));
  EXPECT_FALSE(wildcard_matches("*a*b*a*", "xxaxxbxx"));
}

// The edges of a pattern of plain bytes and stars: its ends are anchored and do not overlap, its runs are found in
// order, and bytes that are not UTF-8 in the value stand between them like any other.
TEST(TermMatch, AWildcardOfPlainRunsIsAnchoredAtItsEnds) {
  using fintan::query::wildcard_matches;
  EXPECT_FALSE(wildcard_matches("a*a", "a"));
  EXPECT_TRUE(wildcard_matches("a*a", "aa"));
  EXPECT_TRUE(wildcard_matches("ab*", "abx"));
  EXPECT_FALSE(wildcard_matches("ab*", "xab"));
  EXPECT_TRUE(wildcard_matches("*ab", "xab"));
  EXPECT_FALSE(wildcard_matches("*ab", "abx"));
  EXPECT_TRUE(wildcard_matches("a*b*c", "a-b-b-c"));
  EXPECT_FALSE(wildcard_matches("a*bc*b", "a-bc"));
  EXPECT_TRUE(wildcard_matches("a*c",
                               "a\xff\xfe"
                               "c"));
  EXPECT_TRUE(wildcard_matches("*MAIN*", "bytes \xff then main", true));
  EXPECT_FALSE(wildcard_matches("*MAIN*", "bytes \xff then main"));
  EXPECT_TRUE(wildcard_matches("**", ""));
  EXPECT_FALSE(wildcard_matches("*a**b*", "b a"));
}

TEST(TermMatch, AWildcardEscapeIsLiteral) {
  EXPECT_TRUE(wildcard_matches("a\\*", "a*"));
  EXPECT_FALSE(wildcard_matches("a\\*", "ab"));
  EXPECT_TRUE(wildcard_matches("a\\?", "a?"));
  EXPECT_FALSE(wildcard_matches("a\\?", "ab"));
}

TEST(TermMatch, AWildcardPastTheBoundIsRefused) {
  EXPECT_NO_THROW(wildcard_matches(std::string(fintan::query::kMaxPatternBytes, '*'), "x"));
  EXPECT_THROW(wildcard_matches(std::string(fintan::query::kMaxPatternBytes + 1, '*'), "x"), std::invalid_argument);
}

TEST(TermMatch, ARegexpMatchesTheWholeTerm) {
  EXPECT_TRUE(CompiledRegexp("fo+x").matches("fox"));
  EXPECT_TRUE(CompiledRegexp("fo+x").matches("fooox"));
  EXPECT_FALSE(CompiledRegexp("fo+x").matches("fx"));
  EXPECT_FALSE(CompiledRegexp("ox").matches("fox"));
  EXPECT_FALSE(CompiledRegexp("fo").matches("fox"));
  EXPECT_TRUE(CompiledRegexp("f.x").matches("fax"));
  EXPECT_TRUE(CompiledRegexp(".").matches("\xC3\xA9"));
  EXPECT_FALSE(CompiledRegexp("..").matches("\xC3\xA9"));
  EXPECT_TRUE(CompiledRegexp("").matches(""));
  EXPECT_FALSE(CompiledRegexp("").matches("a"));
  EXPECT_TRUE(CompiledRegexp("a?b").matches("b"));
  EXPECT_TRUE(CompiledRegexp("a*").matches(""));
  EXPECT_TRUE(CompiledRegexp("a+*").matches("aaa"));  // a repetition may repeat, as in Lucene
}

TEST(TermMatch, ARegexpHasGroupsAlternationAndClasses) {
  const CompiledRegexp alternation("(ab|cd)e");
  EXPECT_TRUE(alternation.matches("abe"));
  EXPECT_TRUE(alternation.matches("cde"));
  EXPECT_FALSE(alternation.matches("ade"));
  EXPECT_TRUE(CompiledRegexp("a|").matches(""));
  const CompiledRegexp range("[a-c]+");
  EXPECT_TRUE(range.matches("abcab"));
  EXPECT_FALSE(range.matches("abd"));
  const CompiledRegexp negated("[^a-c]");
  EXPECT_TRUE(negated.matches("d"));
  EXPECT_TRUE(negated.matches("\xC3\xA9"));
  EXPECT_FALSE(negated.matches("a"));
  EXPECT_TRUE(CompiledRegexp("[-x]").matches("-"));
  EXPECT_TRUE(CompiledRegexp("[\\]]").matches("]"));
  EXPECT_TRUE(CompiledRegexp("a\\.b").matches("a.b"));
  EXPECT_FALSE(CompiledRegexp("a\\.b").matches("axb"));
}

TEST(TermMatch, ARegexpCountsRepetitions) {
  const CompiledRegexp between("a{2,3}");
  EXPECT_FALSE(between.matches("a"));
  EXPECT_TRUE(between.matches("aa"));
  EXPECT_TRUE(between.matches("aaa"));
  EXPECT_FALSE(between.matches("aaaa"));
  EXPECT_TRUE(CompiledRegexp("a{2}").matches("aa"));
  EXPECT_FALSE(CompiledRegexp("a{2}").matches("aaa"));
  EXPECT_TRUE(CompiledRegexp("a{2,}").matches("aaaaa"));
  EXPECT_FALSE(CompiledRegexp("a{2,}").matches("a"));
  EXPECT_TRUE(CompiledRegexp("(ab){2}").matches("abab"));
}

TEST(TermMatch, ARegexpThatWouldBacktrackRunsInLinearTime) {
  // Exponential for a backtracking matcher; the automaton is linear in the term.
  EXPECT_FALSE(CompiledRegexp("(a*)*b").matches(std::string(5000, 'a') + "c"));
  EXPECT_TRUE(CompiledRegexp("(a|aa)*").matches(std::string(5000, 'a')));
}

TEST(TermMatch, AMalformedOrUnsupportedRegexpIsRefused) {
  for (const char* pattern : {"(ab", "ab)", "[ab", "[]", "a{3,2}", "a{", "a{x}", "*a", "a\\", "a~b", "a&b", "@", "<1-5>", "#", "\"ab\""}) {
    EXPECT_THROW(CompiledRegexp{pattern}, std::invalid_argument) << pattern;
  }
  EXPECT_NO_THROW(CompiledRegexp("a{1000}"));
  EXPECT_THROW(CompiledRegexp("a{1001}"), std::invalid_argument);
  EXPECT_THROW(CompiledRegexp("(a{1000}){1000}"), std::invalid_argument);  // past the states
  EXPECT_THROW(CompiledRegexp(std::string(fintan::query::kMaxPatternBytes + 1, 'a')), std::invalid_argument);
}

TEST(TermMatch, EditsCountInsertionsDeletionsSubstitutionsAndSwaps) {
  EXPECT_TRUE(within_edits("fox", "fox", 0));
  EXPECT_FALSE(within_edits("fox", "fax", 0));
  EXPECT_TRUE(within_edits("fox", "fax", 1));
  EXPECT_TRUE(within_edits("fox", "fo", 1));
  EXPECT_TRUE(within_edits("fox", "foxes", 2));
  EXPECT_FALSE(within_edits("fox", "foxess", 2));
  EXPECT_TRUE(within_edits("", "ab", 2));
  EXPECT_TRUE(within_edits("fox", "fxo", 1));
  EXPECT_FALSE(within_edits("fox", "fxo", 1, false));
  EXPECT_TRUE(within_edits("fox", "fxo", 2, false));
  EXPECT_TRUE(within_edits("caf\xC3\xA9", "cafe", 1));  // code points, not bytes
  EXPECT_FALSE(within_edits("abcdef", "badcfe", 2));    // three swaps
  EXPECT_THROW(within_edits("a", "b", 3), std::invalid_argument);
}

TEST(TermMatch, AWildcardCaseInsensitiveFoldsAsciiOnly) {
  EXPECT_FALSE(wildcard_matches("*FOO*", "xfooy"));
  EXPECT_TRUE(wildcard_matches("*FOO*", "xfooy", true));
  EXPECT_TRUE(wildcard_matches("a?C", "AbC", true));
  EXPECT_TRUE(wildcard_matches("\\*X", "*x", true));
  EXPECT_FALSE(wildcard_matches("\xC3\x89", "\xC3\xA9", true));  // E and e acute: not ASCII, so not folded
  EXPECT_FALSE(wildcard_matches("*foo*", "xfoby", true));
}

TEST(TermMatch, ARegexpCaseInsensitiveFoldsAsciiOnly) {
  EXPECT_FALSE(CompiledRegexp("fo+BAR").matches("FOOBar"));
  EXPECT_TRUE(CompiledRegexp("fo+BAR", true).matches("FOOBar"));
  EXPECT_TRUE(CompiledRegexp("[b-d]x", true).matches("cX"));
  EXPECT_FALSE(CompiledRegexp("[b-d]x", true).matches("CX"));  // Lucene 9 folds single characters, not ranges
  EXPECT_TRUE(CompiledRegexp("[bd]x", true).matches("DX"));
  EXPECT_FALSE(CompiledRegexp("[^a]", true).matches("A"));  // the class folds before it is negated
  EXPECT_TRUE(CompiledRegexp("[^a]", true).matches("b"));
  EXPECT_FALSE(CompiledRegexp("\xC3\x89", true).matches("\xC3\xA9"));
}

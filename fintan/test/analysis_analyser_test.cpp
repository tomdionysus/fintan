//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/analysis/analyser.h"
#include "fintan/unicode/normalize.h"
#include "fintan/unicode/utf8.h"

// The analyser: words, their positions and byte offsets, folding, stemming and edge n-grams.

using fintan::analysis::analyse;
using fintan::analysis::analyse_keyword;
using fintan::analysis::AnalyserOptions;
using fintan::analysis::EdgeNgrams;
using fintan::analysis::Stemming;
using fintan::analysis::Token;

namespace {

std::vector<std::string> terms(const std::vector<Token>& tokens) {
  std::vector<std::string> out;
  for (const auto& token : tokens) out.push_back(token.term);
  return out;
}

void expect_token(const Token& token, const std::string& term, std::uint32_t position, std::size_t begin, std::size_t end) {
  EXPECT_EQ(token.term, term);
  EXPECT_EQ(token.position, position) << term;
  EXPECT_EQ(token.begin, begin) << term;
  EXPECT_EQ(token.end, end) << term;
}

}  // namespace

TEST(Analyser, WordsAreFoldedAndNumberedWithTheirByteOffsets) {
  const auto tokens = analyse("Hello, World!", {});
  ASSERT_EQ(tokens.size(), 2u);
  expect_token(tokens[0], "hello", 0, 0, 5);
  expect_token(tokens[1], "world", 1, 7, 12);
}

TEST(Analyser, OffsetsCountBytesAndFoldingIsFullCaseFolding) {
  // "Straße Café": the sharp s folds to "ss"; each non-ASCII letter is two bytes.
  const auto tokens = analyse(
      "Stra\xC3\x9F"
      "e Caf\xC3\xA9",
      {});
  ASSERT_EQ(tokens.size(), 2u);
  expect_token(tokens[0], "strasse", 0, 0, 7);
  expect_token(tokens[1], "caf\xC3\xA9", 1, 8, 13);
}

TEST(Analyser, CanonicallyEquivalentSpellingsGiveOneTerm) {
  // e with a combining acute, and the precomposed e acute.
  EXPECT_EQ(terms(analyse("cafe\xCC\x81", {})), terms(analyse("caf\xC3\xA9", {})));
  AnalyserOptions unfolded;
  unfolded.fold = false;
  EXPECT_EQ(terms(analyse("Cafe\xCC\x81", unfolded)), std::vector<std::string>{"Caf\xC3\xA9"});
}

TEST(Analyser, NumbersAndIdeographsAreWordsAsUax29Says) {
  EXPECT_EQ(terms(analyse("pi is 3.14, not 1,000", {})), (std::vector<std::string>{"pi", "is", "3.14", "not", "1,000"}));
  // Two Han ideographs are two words.
  EXPECT_EQ(terms(analyse("\xE4\xB8\xAD\xE6\x96\x87", {})), (std::vector<std::string>{"\xE4\xB8\xAD", "\xE6\x96\x87"}));
}

TEST(Analyser, IllFormedBytesAreNoWordAndOffsetsStillCountTheBytes) {
  const auto tokens = analyse(
      "ab\xFF"
      "cd \xE2\x82",
      {});
  ASSERT_EQ(tokens.size(), 2u);
  expect_token(tokens[0], "ab", 0, 0, 2);
  expect_token(tokens[1], "cd", 1, 3, 5);
}

TEST(Analyser, EmptyAndWordlessTextsGiveNoTokens) {
  EXPECT_TRUE(analyse("", {}).empty());
  EXPECT_TRUE(analyse(" ,.;! ", {}).empty());
}

TEST(Analyser, EnglishStemmingStemsTheFoldedWord) {
  AnalyserOptions english;
  english.stemming = Stemming::kEnglish;
  EXPECT_EQ(terms(analyse("Running DOGS generously", english)), (std::vector<std::string>{"run", "dog", "generous"}));
}

TEST(Analyser, EdgeNgramsFollowTheWholeTermAtItsPosition) {
  AnalyserOptions grams;
  grams.edge_ngrams = EdgeNgrams{2, 4};
  const auto tokens = analyse("a Search", grams);
  ASSERT_EQ(terms(tokens), (std::vector<std::string>{"a", "search", "se", "sea", "sear"}));
  EXPECT_EQ(tokens[0].position, 0u);
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    EXPECT_EQ(tokens[i].position, 1u);
    EXPECT_EQ(tokens[i].begin, 2u);
    EXPECT_EQ(tokens[i].end, 8u);
  }
}

TEST(Analyser, EdgeNgramsCountCodePointsAndGramTheStem) {
  AnalyserOptions grams;
  grams.edge_ngrams = EdgeNgrams{1, 3};
  EXPECT_EQ(terms(analyse("\xC3\xA9t\xC3\xA9", grams)), (std::vector<std::string>{"\xC3\xA9t\xC3\xA9", "\xC3\xA9", "\xC3\xA9t"}));
  grams.stemming = Stemming::kEnglish;
  grams.edge_ngrams = EdgeNgrams{2, 2};
  EXPECT_EQ(terms(analyse("runs", grams)), (std::vector<std::string>{"run", "ru"}));
}

// A word longer than max_token_length is cut into pieces, each a word at its own position, as Elasticsearch's
// tokenizers cut it.
TEST(Analyser, AWordPastTheTokenLengthIsCutIntoPieces) {
  const auto tokens = analyse("x " + std::string(300, 'a') + " y", {});
  ASSERT_EQ(tokens.size(), 4u);
  expect_token(tokens[0], "x", 0, 0, 1);
  expect_token(tokens[1], std::string(255, 'a'), 1, 2, 257);
  expect_token(tokens[2], std::string(45, 'a'), 2, 257, 302);
  expect_token(tokens[3], "y", 3, 303, 304);
}

// The length counts UTF-16 code units, as Lucene's does, and a piece ends only between code points: a word of letters
// outside the BMP, two units each, is cut after 127 of them.
TEST(Analyser, PiecesCountUtf16UnitsAndEndBetweenCodePoints) {
  std::string deseret;  // U+10428, a lowercase letter, 4 bytes of UTF-8 and 2 units of UTF-16
  for (int i = 0; i < 200; ++i) deseret += "\xF0\x90\x90\xA8";
  auto tokens = analyse(deseret, {});
  ASSERT_EQ(tokens.size(), 2u);
  expect_token(tokens[0], deseret.substr(0, 127 * 4), 0, 0, 127 * 4);
  expect_token(tokens[1], deseret.substr(127 * 4), 1, 127 * 4, 200 * 4);
  std::string acute;  // U+00E9, 2 bytes and 1 unit
  for (int i = 0; i < 300; ++i) acute += "\xC3\xA9";
  tokens = analyse(acute, {});
  ASSERT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].term, acute.substr(0, 255 * 2));
  EXPECT_EQ(tokens[1].term, acute.substr(255 * 2));
}

TEST(Analyser, TheTokenLengthIsTheAnalysersOwn) {
  AnalyserOptions five;
  five.max_token_length = 5;
  const auto tokens = analyse("abcdefghijk lm", five);
  EXPECT_EQ(terms(tokens), (std::vector<std::string>{"abcde", "fghij", "k", "lm"}));
  EXPECT_EQ(tokens[3].position, 3u);
}

// Folding can lengthen a piece. A piece whose term passes kMaxTermBytes is refused, as Lucene refuses an immense term:
// never cut short.
TEST(Analyser, APiecePastTheTermBoundIsAnImmenseTerm) {
  AnalyserOptions longest;
  longest.max_token_length = fintan::analysis::kMaxTokenLength;
  const auto tokens = analyse(std::string(fintan::analysis::kMaxTermBytes, 'a'), longest);
  ASSERT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].term.size(), fintan::analysis::kMaxTermBytes);
  EXPECT_THROW(analyse(std::string(fintan::analysis::kMaxTermBytes + 1, 'a'), longest), fintan::analysis::ImmenseTerm);
  // U+0149 is 2 bytes and folds to 3 (U+02BC, n): 11,000 of them are 22,000 bytes that fold to 33,000.
  std::string apostrophe_n;
  for (int i = 0; i < 11000; ++i) apostrophe_n += "\xC5\x89";
  EXPECT_THROW(analyse(apostrophe_n, longest), fintan::analysis::ImmenseTerm);
  longest.fold = false;
  EXPECT_EQ(analyse(apostrophe_n, longest).size(), 1u);
}

// kMaxBytesPerUnit bounds the bytes a code point's term takes per UTF-16 unit, folded or not, over every code point;
// so a piece of the default length always fits the term bound, and only a longer one need be checked.
TEST(Analyser, AFullPieceOfTheDefaultLengthAlwaysFits) {
  std::size_t most = 0;
  for (char32_t point = 0; point <= 0x10FFFF; ++point) {
    if (point >= 0xD800 && point <= 0xDFFF) continue;
    const std::u32string one(1, point);
    // The decomposed form bounds what composition gives back.
    const auto folded = fintan::unicode::encode_utf8(fintan::unicode::nfkd(fintan::unicode::nfkc_casefold(one))).size();
    const auto kept = fintan::unicode::encode_utf8(fintan::unicode::nfd(one)).size();
    const std::size_t units = point > 0xFFFF ? 2 : 1;
    most = std::max(most, (std::max(folded, kept) + units - 1) / units);
  }
  EXPECT_EQ(most, fintan::analysis::kMaxBytesPerUnit);
  EXPECT_LE(fintan::analysis::kDefaultTokenLength * fintan::analysis::kMaxBytesPerUnit, fintan::analysis::kMaxTermBytes);
}

TEST(Analyser, OptionsNoAnalyserCanHaveAreRefused) {
  for (const auto& grams : {EdgeNgrams{0, 2}, EdgeNgrams{3, 2}, EdgeNgrams{1, fintan::analysis::kMaxEdgeNgram + 1}}) {
    AnalyserOptions options;
    options.edge_ngrams = grams;
    EXPECT_THROW(fintan::analysis::validate(options), std::invalid_argument);
    EXPECT_THROW(analyse("text", options), std::invalid_argument);
  }
  AnalyserOptions widest;
  widest.edge_ngrams = EdgeNgrams{1, fintan::analysis::kMaxEdgeNgram};
  EXPECT_NO_THROW(fintan::analysis::validate(widest));
  // max_token_length is 1 to 1,048,576, as Elasticsearch takes it.
  for (const std::size_t length : {std::size_t{0}, fintan::analysis::kMaxTokenLength + 1}) {
    AnalyserOptions options;
    options.max_token_length = length;
    EXPECT_THROW(fintan::analysis::validate(options), std::invalid_argument) << length;
  }
  for (const std::size_t length : {std::size_t{1}, fintan::analysis::kMaxTokenLength}) {
    AnalyserOptions options;
    options.max_token_length = length;
    EXPECT_NO_THROW(fintan::analysis::validate(options)) << length;
  }
}

TEST(Analyser, AKeywordIsOneTermFoldedOrExact) {
  EXPECT_EQ(analyse_keyword("Hello World", true), "hello world");
  EXPECT_EQ(analyse_keyword("Hello World", false), "Hello World");
  EXPECT_EQ(analyse_keyword("", true), "");
  EXPECT_EQ(analyse_keyword("STRA\xC3\x9F"
                            "E",
                            true),
            "strasse");
}

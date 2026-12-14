//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/analysis/analyser.h"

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

TEST(Analyser, AWordPastTheTermBoundGivesNoTermButKeepsItsPosition) {
  const std::string text = "x " + std::string(fintan::analysis::kMaxTermBytes + 1, 'a') + " y " + std::string(fintan::analysis::kMaxTermBytes, 'b');
  const auto tokens = analyse(text, {});
  ASSERT_EQ(tokens.size(), 3u);
  EXPECT_EQ(tokens[0].position, 0u);
  EXPECT_EQ(tokens[1].term, "y");
  EXPECT_EQ(tokens[1].position, 2u);
  EXPECT_EQ(tokens[2].term.size(), fintan::analysis::kMaxTermBytes);
  EXPECT_EQ(tokens[2].position, 3u);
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

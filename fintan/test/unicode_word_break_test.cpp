//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/unicode/word_break.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include "fintan/unicode/utf8.h"
#include "source_tree.h"

// Word boundaries by UAX #29, checked against all of WordBreakTest.txt, and the words between them: the segments that
// hold a letter or a number.

using fintan::unicode::decode_utf8;
using fintan::unicode::word_boundaries;
using fintan::unicode::words;

namespace {

std::string hex(std::u32string_view text) {
  std::ostringstream out;
  out << std::hex << std::uppercase;
  for (const char32_t c : text) out << static_cast<std::uint32_t>(c) << ' ';
  return out.str();
}

std::string positions(const std::vector<std::size_t>& at) {
  std::string out;
  for (const auto position : at) out += std::to_string(position) + ' ';
  return out;
}

std::vector<std::u32string> words_of(std::u32string_view text) {
  std::vector<std::u32string> out;
  for (const auto& word : words(text)) out.emplace_back(text.substr(word.begin, word.end - word.begin));
  return out;
}

}  // namespace

TEST(WordBreak, EveryCaseOfWordBreakTestHolds) {
  std::istringstream lines(fintan::test::read_file(std::filesystem::path(FINTAN_SOURCE_DIR) / "fintan/unicode/data/WordBreakTest.txt"));
  std::string line;
  int cases = 0;
  int failures = 0;
  for (int number = 1; std::getline(lines, line); ++number) {
    line = line.substr(0, line.find('#'));
    if (line.empty()) continue;
    // Code points in hex between the marks: a break opportunity (U+00F7) or none (U+00D7), in UTF-8 here.
    std::u32string text;
    std::vector<std::size_t> want;
    std::istringstream tokens(line);
    std::string token;
    while (tokens >> token) {
      if (token == "\xC3\xB7")
        want.push_back(text.size());
      else if (token != "\xC3\x97")
        text.push_back(static_cast<char32_t>(std::stoul(token, nullptr, 16)));
    }
    ++cases;
    const auto got = word_boundaries(text);
    if (got != want && ++failures <= 20)
      ADD_FAILURE() << "line " << number << ": " << hex(text) << "breaks at " << positions(got) << "; want " << positions(want);
  }
  EXPECT_GT(cases, 1900) << "WordBreakTest.txt was not read";
  EXPECT_EQ(failures, 0);
}

TEST(WordBreak, AnEmptyTextHasOneBoundaryAndNoWords) {
  EXPECT_EQ(word_boundaries(U""), std::vector<std::size_t>{0});
  EXPECT_TRUE(words(U"").empty());
}

TEST(WordBreak, WordsAreTheSegmentsHoldingALetterOrANumber) {
  // UAX #29's own example, less the punctuation and spaces between the words.
  EXPECT_EQ(words_of(decode_utf8("The quick (\xE2\x80\x9C"
                                 "brown\xE2\x80\x9D) fox can\xE2\x80\x99t jump 32.3 feet, right?")),
            (std::vector<std::u32string>{U"The", U"quick", U"brown", U"fox", U"can\u2019t", U"jump", U"32.3", U"feet", U"right"}));
  // Each ideograph is a word of its own; an e-mail address keeps its local part and its dotted domain.
  EXPECT_EQ(words_of(U"\u4e2d\u6587 tom@example.com"), (std::vector<std::u32string>{U"\u4e2d", U"\u6587", U"tom", U"example.com"}));
  // Emoji and symbols are segments but not words.
  EXPECT_EQ(words_of(U"\U0001F600 + 1"), (std::vector<std::u32string>{U"1"}));
}

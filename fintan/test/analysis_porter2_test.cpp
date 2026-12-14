//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <filesystem>
#include <sstream>
#include <string>

#include "fintan/analysis/porter2.h"
#include "source_tree.h"

// The English stemmer against Snowball's own vocabulary: each word of voc.txt stems to the same line of output.txt.

using fintan::analysis::stem_english;

TEST(Porter2, EveryWordOfSnowballsVocabularyStemsAsSnowballDoes) {
  const std::filesystem::path data = std::filesystem::path(FINTAN_SOURCE_DIR) / "fintan/analysis/data";
  std::istringstream words(fintan::test::read_file(data / "voc.txt"));
  std::istringstream stems(fintan::test::read_file(data / "output.txt"));
  std::string word, stem;
  int cases = 0, failures = 0;
  while (std::getline(words, word) && std::getline(stems, stem)) {
    ++cases;
    const auto got = stem_english(word);
    if (got != stem && ++failures <= 30) ADD_FAILURE() << word << " stems to " << got << "; want " << stem;
  }
  EXPECT_GT(cases, 40000) << "the vocabulary was not read";
  EXPECT_EQ(failures, 0);
}

TEST(Porter2, ShortWordsAndTheExceptionsStandAsTheyAre) {
  EXPECT_EQ(stem_english(""), "");
  EXPECT_EQ(stem_english("a"), "a");
  EXPECT_EQ(stem_english("news"), "news");
  EXPECT_EQ(stem_english("skies"), "sky");
  EXPECT_EQ(stem_english("generously"), "generous");
}

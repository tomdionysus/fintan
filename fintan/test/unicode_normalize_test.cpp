//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include "fintan/unicode/normalize.h"
#include "source_tree.h"

// The four normalization forms by UAX #15, checked against all of NormalizationTest.txt, and NFKC_Casefold by UAX #44,
// the folding every text field is indexed under.

using namespace fintan::unicode;

namespace {

std::string data_file(const char* name) { return fintan::test::read_file(std::filesystem::path(FINTAN_SOURCE_DIR) / "fintan/unicode/data" / name); }

std::u32string hex_sequence(const std::string& field) {
  std::istringstream in(field);
  std::u32string out;
  std::string token;
  while (in >> token) out.push_back(static_cast<char32_t>(std::stoul(token, nullptr, 16)));
  return out;
}

std::string hex(std::u32string_view text) {
  std::ostringstream out;
  out << std::hex << std::uppercase;
  for (const char32_t c : text) out << static_cast<std::uint32_t>(c) << ' ';
  return out.str();
}

bool scalar(char32_t c) { return c < 0xD800 || (c > 0xDFFF && c <= 0x10FFFF); }

struct Case {
  int line;
  std::u32string c[5];
};

struct Conformance {
  std::vector<Case> cases;
  std::vector<std::uint8_t> in_part1;  // by code point: listed as c1 in part 1 (bytes: GCC 14 misreads vector<bool>'s fill)
};

Conformance conformance() {
  Conformance out;
  out.in_part1.assign(0x110000, 0);
  std::istringstream lines(data_file("NormalizationTest.txt"));
  std::string line;
  bool part1 = false;
  for (int number = 1; std::getline(lines, line); ++number) {
    if (line.empty() || line[0] == '#') continue;
    if (line[0] == '@') {
      part1 = line.rfind("@Part1", 0) == 0;
      continue;
    }
    Case each{number, {}};
    std::istringstream fields(line.substr(0, line.find('#')));
    for (auto& column : each.c) {
      std::string field;
      std::getline(fields, field, ';');
      column = hex_sequence(field);
    }
    if (part1 && each.c[0].size() == 1) out.in_part1[each.c[0][0]] = 1;
    out.cases.push_back(std::move(each));
  }
  return out;
}

}  // namespace

TEST(Normalize, EveryCaseOfNormalizationTestHolds) {
  const auto suite = conformance();
  ASSERT_GT(suite.cases.size(), 20000u) << "NormalizationTest.txt was not read";
  int failures = 0;
  for (const auto& each : suite.cases) {
    const auto& c = each.c;
    const auto check = [&](const char* form, const std::u32string& got, const std::u32string& want, int column) {
      if (got == want || ++failures > 20) return;
      ADD_FAILURE() << "line " << each.line << ": " << form << "(c" << column + 1 << ") is " << hex(got) << "; want " << hex(want);
    };
    for (int i = 0; i < 3; ++i) check("NFC", nfc(c[i]), c[1], i);
    for (int i = 3; i < 5; ++i) check("NFC", nfc(c[i]), c[3], i);
    for (int i = 0; i < 3; ++i) check("NFD", nfd(c[i]), c[2], i);
    for (int i = 3; i < 5; ++i) check("NFD", nfd(c[i]), c[4], i);
    for (int i = 0; i < 5; ++i) check("NFKC", nfkc(c[i]), c[3], i);
    for (int i = 0; i < 5; ++i) check("NFKD", nfkd(c[i]), c[4], i);
  }
  EXPECT_EQ(failures, 0);
}

TEST(Normalize, EveryCodePointNotInPartOneIsItsOwnFormInAllFour) {
  const auto suite = conformance();
  int failures = 0;
  for (char32_t c = 0; c <= 0x10FFFF; ++c) {
    if (!scalar(c) || suite.in_part1[c]) continue;
    const std::u32string one(1, c);
    if (nfc(one) == one && nfd(one) == one && nfkc(one) == one && nfkd(one) == one) continue;
    if (++failures <= 20) ADD_FAILURE() << "U+" << hex(one) << "changes under normalization";
  }
  EXPECT_EQ(failures, 0);
}

TEST(Normalize, CaseFoldingFoldsCaseCompatibilityAndIgnorables) {
  EXPECT_EQ(nfkc_casefold(U"Stra\u00dfe"), U"strasse");                    // sharp s folds to ss
  EXPECT_EQ(nfkc_casefold(U"\ufb01le"), U"file");                          // the fi ligature is two letters
  EXPECT_EQ(nfkc_casefold(U"\u216b"), U"xii");                             // ROMAN NUMERAL TWELVE
  EXPECT_EQ(nfkc_casefold(U"\uff21\uff22"), U"ab");                        // fullwidth letters
  EXPECT_EQ(nfkc_casefold(U"co\u00adop"), U"coop");                        // SOFT HYPHEN is default ignorable
  EXPECT_EQ(nfkc_casefold(U"\u212b"), U"\u00e5");                          // ANGSTROM SIGN is a with ring, composed
  EXPECT_EQ(nfkc_casefold(U"A\u030a"), U"\u00e5");                         // as is A with a combining ring
  EXPECT_EQ(nfkc_casefold(U"\u03a3\u03b1\u03c2"), U"\u03c3\u03b1\u03c3");  // both sigmas fold to the medial
  EXPECT_EQ(nfkc_casefold(U"\u01c5"), U"d\u017e");                         // DZ WITH CARON, title case
  EXPECT_EQ(nfkc_casefold(U"\u4e2d\u6587"), U"\u4e2d\u6587");              // no case, unchanged
  EXPECT_EQ(nfkc_casefold(U""), U"");
}

TEST(Normalize, CaseFoldingIsIdempotentOnEveryCodePoint) {
  int failures = 0;
  for (char32_t c = 0; c <= 0x10FFFF; ++c) {
    if (!scalar(c)) continue;
    const auto once = nfkc_casefold(std::u32string(1, c));
    if (nfkc_casefold(once) == once) continue;
    if (++failures <= 20) ADD_FAILURE() << "U+" << hex(std::u32string(1, c)) << "folds to " << hex(once) << "which folds again";
  }
  EXPECT_EQ(failures, 0);
}

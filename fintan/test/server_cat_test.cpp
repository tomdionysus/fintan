//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

#include "server/cat.h"

// The _cat tables as text and as JSON: which columns, in what order and how aligned, the rows' order, and sizes.

using fintan::server::cat_columns;
using fintan::server::cat_help;
using fintan::server::cat_json;
using fintan::server::cat_sort;
using fintan::server::cat_text;
using fintan::server::CatColumn;
using fintan::server::CatOptions;
using fintan::server::CatTable;
namespace json = dannan::json;

namespace {

CatTable table() {
  using Kind = CatColumn::Kind;
  return {.columns = {{.name = "index", .aliases = {"i", "idx"}, .description = "index name"},
                      {.name = "docs.count", .aliases = {"dc"}, .description = "available docs", .kind = Kind::number},
                      {.name = "docs.deleted", .aliases = {"dd"}, .description = "deleted docs", .kind = Kind::number, .shown = false},
                      {.name = "store.size", .aliases = {"ss"}, .description = "store size", .kind = Kind::bytes}},
          .rows = {{std::string("logs"), std::uint64_t{9}, std::uint64_t{1}, std::uint64_t{1536}},
                   {std::string("a"), std::uint64_t{10}, std::uint64_t{0}, std::uint64_t{100}},
                   {std::string("mail"), {}, {}, {}}}};
}

std::string size_of(std::uint64_t bytes, const std::string& unit = "") {
  return cat_text({.columns = {{.name = "s", .aliases = {}, .description = "", .kind = CatColumn::Kind::bytes}}, .rows = {{bytes}}},
                  {.headings = false, .columns = {}, .sort = {}, .bytes = unit});
}

}  // namespace

TEST(ServerCat, AlignsTextToTheLeftAndNumbersToTheRight) {
  EXPECT_EQ(cat_text(table(), {}),
            "logs  9 1.5kb\n"
            "a    10  100b\n"
            "mail         \n");
  EXPECT_EQ(cat_text(table(), {.headings = true, .columns = {}, .sort = {}, .bytes = {}}),
            "index docs.count store.size\n"
            "logs           9      1.5kb\n"
            "a             10       100b\n"
            "mail                       \n");
  // A last column of text is not padded, and a character of several bytes is one wide.
  CatTable names{.columns = {{.name = "a", .aliases = {}, .description = ""}, {.name = "b", .aliases = {}, .description = ""}},
                 .rows = {{std::string("\xc3\xa9"), std::string("long")}, {std::string("xy"), std::string("z")}}};
  EXPECT_EQ(cat_text(names, {}), "\xc3\xa9  long\nxy z\n");
}

TEST(ServerCat, GivesTheColumnsAskedInTheirOrder) {
  const auto with = [](const std::string& h) { return cat_text(table(), {.headings = true, .columns = cat_columns(h), .sort = {}, .bytes = "b"}); };
  EXPECT_EQ(with("dc,i"), "docs.count index\n         9 logs\n        10 a\n           mail\n");
  EXPECT_EQ(with("docs.*").substr(0, 24), "docs.count docs.deleted\n");
  EXPECT_EQ(with("i,nonsense,index,*").substr(0, 41), "index docs.count docs.deleted store.size\n");
  EXPECT_EQ(with("nonsense"), "");
}

TEST(ServerCat, SortsRowsByValueWithBlanksLast) {
  const auto by = [](const std::string& s) {
    const CatOptions options{.headings = false, .columns = {"index"}, .sort = cat_sort(s), .bytes = {}};
    return cat_text(table(), options);
  };
  EXPECT_EQ(by("index"), "a\nlogs\nmail\n");
  EXPECT_EQ(by("i:desc"), "mail\nlogs\na\n");
  EXPECT_EQ(by("dc"), "logs\na\nmail\n");
  EXPECT_EQ(by("dc:desc"), "a\nlogs\nmail\n");
  EXPECT_EQ(by("ss:asc,index"), "a\nlogs\nmail\n");
  EXPECT_THROW(by("nonsense"), std::invalid_argument);
  EXPECT_THROW(by("index:up"), std::invalid_argument);
}

TEST(ServerCat, WritesSizesInTheBestUnitOrTheOneAsked) {
  EXPECT_EQ(size_of(0), "0b\n");
  EXPECT_EQ(size_of(1023), "1023b\n");
  EXPECT_EQ(size_of(1024), "1kb\n");
  EXPECT_EQ(size_of(2047), "1.9kb\n");
  EXPECT_EQ(size_of(5 * 1024 * 1024), "5mb\n");
  EXPECT_EQ(size_of(UINT64_MAX), "16383.9pb\n");
  EXPECT_EQ(size_of(2047, "b"), "2047\n");
  EXPECT_EQ(size_of(2047, "kb"), "1\n");
  EXPECT_THROW(size_of(1, "stone"), std::invalid_argument);
}

TEST(ServerCat, GivesJsonAsStringsAndNulls) {
  const CatOptions options{.headings = true, .columns = {"i", "dc", "ss"}, .sort = {{"index", false}}, .bytes = {}};
  EXPECT_EQ(json::value(cat_json(table(), options)), *json::parse(R"([{"index": "a", "docs.count": "10", "store.size": "100b"},
    {"index": "logs", "docs.count": "9", "store.size": "1.5kb"}, {"index": "mail", "docs.count": null, "store.size": null}])"));
  EXPECT_EQ(cat_json({.columns = table().columns, .rows = {}}, {}), json::array());
}

TEST(ServerCat, TellsItsColumns) {
  EXPECT_EQ(cat_help(table()),
            "index        | i,idx | index name\n"
            "docs.count   | dc    | available docs\n"
            "docs.deleted | dd    | deleted docs\n"
            "store.size   | ss    | store size\n");
}

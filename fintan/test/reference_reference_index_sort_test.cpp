//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/reference/reference_index.h"

// The reference index's order: sort keys, the id that ends every order, the window and the cursor.

using fintan::query::Bool;
using fintan::query::Cursor;
using fintan::query::Match;
using fintan::query::Query;
using fintan::query::Request;
using fintan::query::SortKey;
using fintan::query::SortValue;
using fintan::reference::ReferenceIndex;
using fintan::reference::Results;
using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;

namespace {

Field field(std::string name, FieldType type) {
  Field out;
  out.name = std::move(name);
  out.type = type;
  return out;
}

// a: size 30, tag Beta, sent 3000; b: size 10, tag alpha; c: sizes 20 and 40, tag gamma; d: no size, tag alpha;
// e: size 10, no tag.
ReferenceIndex sample() {
  Field tag = field("tag", FieldType::kKeyword);
  tag.fold_keyword = true;
  ReferenceIndex index(Schema({field("body", FieldType::kText), tag, field("size", FieldType::kNumber), field("sent", FieldType::kTime)}));
  index.put(Document{"a", 1, {{"size", 30.0}, {"tag", std::string("Beta")}, {"sent", Time{3000}}, {"body", std::string("fox")}}});
  index.put(Document{"b", 1, {{"size", 10.0}, {"tag", std::string("alpha")}, {"body", std::string("fox fox")}}});
  index.put(Document{"c", 1, {{"size", 20.0}, {"size", 40.0}, {"tag", std::string("gamma")}}});
  index.put(Document{"d", 1, {{"tag", std::string("alpha")}, {"body", std::string("fox and more words")}}});
  index.put(Document{"e", 1, {{"size", 10.0}}});
  return index;
}

Request all(std::vector<SortKey> sort) {
  Request request;
  request.query = Query{Bool{}};
  request.sort = std::move(sort);
  return request;
}

SortKey key(std::string name, bool ascending, bool missing_first = false) { return SortKey{std::move(name), ascending, missing_first}; }

std::vector<std::string> ids(const Results& results) {
  std::vector<std::string> out;
  for (const auto& hit : results.hits) out.push_back(hit.id);
  return out;
}

}  // namespace

TEST(ReferenceIndexSort, ANumberSortsByValueThenIdWithMissingLast) {
  const ReferenceIndex index = sample();
  EXPECT_EQ(ids(index.search(all({key("size", true)}))), (std::vector<std::string>{"b", "e", "c", "a", "d"}));
  // Descending by each document's greatest value; missing is still last.
  EXPECT_EQ(ids(index.search(all({key("size", false)}))), (std::vector<std::string>{"c", "a", "b", "e", "d"}));
  EXPECT_EQ(ids(index.search(all({key("size", true, true)}))), (std::vector<std::string>{"d", "b", "e", "c", "a"}));
  EXPECT_EQ(ids(index.search(all({key("sent", false)}))), (std::vector<std::string>{"a", "b", "c", "d", "e"}));
}

TEST(ReferenceIndexSort, AKeywordSortsByItsIndexedTerm) {
  const ReferenceIndex index = sample();
  EXPECT_EQ(ids(index.search(all({key("tag", true)}))), (std::vector<std::string>{"b", "d", "a", "c", "e"}));  // "Beta" folded
  EXPECT_EQ(ids(index.search(all({key("tag", true), key("size", true, true)}))), (std::vector<std::string>{"d", "b", "a", "c", "e"}));
  EXPECT_EQ(ids(index.search(all({key("nowhere", true)}))), (std::vector<std::string>{"a", "b", "c", "d", "e"}));
}

TEST(ReferenceIndexSort, HitsCarryTheirSortValues) {
  const ReferenceIndex index = sample();
  const auto results = index.search(all({key("size", true), key("tag", false)}));
  ASSERT_EQ(results.hits.size(), 5u);
  EXPECT_EQ(results.hits[0].sort, (std::vector<SortValue>{10.0, std::string("alpha")}));
  EXPECT_EQ(results.hits[1].sort, (std::vector<SortValue>{10.0, SortValue{}}));
  EXPECT_EQ(results.hits[4].sort, (std::vector<SortValue>{SortValue{}, std::string("alpha")}));
}

TEST(ReferenceIndexSort, WithNoKeysTheScoreOrdersAndIsTheSortValue) {
  const ReferenceIndex index = sample();
  Request request;
  request.query = Query{Match{"body", "fox"}};
  const auto results = index.search(request);
  ASSERT_EQ(ids(results), (std::vector<std::string>{"b", "a", "d"}));
  ASSERT_EQ(results.hits[0].sort.size(), 1u);
  EXPECT_EQ(results.hits[0].sort[0], SortValue{results.hits[0].score});
  request.sort = {key("", false)};
  EXPECT_EQ(ids(index.search(request)), (std::vector<std::string>{"b", "a", "d"}));
  request.sort = {key("", true)};
  EXPECT_EQ(ids(index.search(request)), (std::vector<std::string>{"d", "a", "b"}));
}

TEST(ReferenceIndexSort, ACursorPagesThroughTheOrder) {
  const ReferenceIndex index = sample();
  Request request = all({key("size", true)});
  request.size = 2;
  std::vector<std::vector<std::string>> pages;
  for (int i = 0; i < 4; ++i) {
    const auto results = index.search(request);
    EXPECT_EQ(results.total, 5u);
    pages.push_back(ids(results));
    if (results.hits.empty()) break;
    request.search_after = Cursor{results.hits.back().sort, results.hits.back().id};
  }
  EXPECT_EQ(pages, (std::vector<std::vector<std::string>>{{"b", "e"}, {"c", "a"}, {"d"}, {}}));
}

TEST(ReferenceIndexSort, TheWindowAndTheCursorAreBounded) {
  const ReferenceIndex index = sample();
  Request request = all({key("size", true)});
  request.from = fintan::query::kMaxResultWindow - 10;
  request.size = 10;
  EXPECT_NO_THROW(index.search(request));
  request.size = 11;
  EXPECT_THROW(index.search(request), std::invalid_argument);

  request.from = 0;
  request.search_after = Cursor{{10.0}, "b"};
  request.size = fintan::query::kMaxResultWindow + 1;
  EXPECT_THROW(index.search(request), std::invalid_argument);
  request.size = 2;
  request.from = 1;
  EXPECT_THROW(index.search(request), std::invalid_argument);  // a cursor takes no from
  request.from = 0;
  request.search_after = Cursor{{10.0, 1.0}, "b"};
  EXPECT_THROW(index.search(request), std::invalid_argument);  // one value per key

  EXPECT_THROW(index.search(all({key("body", true)})), std::invalid_argument);
}

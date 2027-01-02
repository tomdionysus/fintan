//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "fintan/schema/document.h"
#include "server/mapping.h"
#include "server/merge.h"
#include "server/search.h"

// Several indexes' results merged into one answer: the order and window, the totals, each aggregation, and the cursor
// each index is given for a page.

using fintan::server::EsError;
using fintan::server::Mapping;
using fintan::server::merge_results;
using fintan::server::parse_mapping;
using fintan::server::parse_search;
using fintan::server::SearchedIndex;
namespace json = dannan::json;
namespace query = fintan::query;

namespace {

json::value parsed(std::string_view text) {
  auto value = json::parse(text);
  EXPECT_TRUE(value) << text;
  return value ? *value : json::value();
}

// A mapping of one field, "f"; none for an empty type.
Mapping typed(const std::string& type) { return type.empty() ? Mapping{} : parse_mapping(parsed(R"({"properties": {"f": {"type": ")" + type + R"("}}})")); }

SearchedIndex part(const std::string& index, std::string_view body, const std::string& type, query::Results results = {}) {
  return {.index = index, .search = parse_search(parsed(body), typed(type), index), .results = std::move(results)};
}

std::vector<std::string> order(const std::vector<SearchedIndex>& parts, std::size_t from, std::size_t size) {
  std::vector<std::string> out;
  for (const auto& [at, hit] : merge_results(parts, from, size).hits) out.push_back(parts[at].index + "/" + hit.id);
  return out;
}

using Names = std::vector<std::string>;
using Buckets = std::vector<query::Bucket>;

query::Results aggregated(std::variant<Buckets, query::Stats> value) {
  query::Results out;
  out.aggregations.push_back({.name = "x", .value = std::move(value)});
  return out;
}

std::vector<std::pair<query::SortValue, std::size_t>> pairs(const query::AggregationResult& result) {
  std::vector<std::pair<query::SortValue, std::size_t>> out;
  for (const auto& bucket : std::get<Buckets>(result.value)) out.emplace_back(bucket.key, bucket.count);
  return out;
}

using Pairs = std::vector<std::pair<query::SortValue, std::size_t>>;

std::string refused(const std::vector<SearchedIndex>& parts) {
  try {
    merge_results(parts, 0, 10);
  } catch (const EsError& e) {
    return e.type();
  }
  return "<taken>";
}

}  // namespace

TEST(ServerMerge, OrdersByScoreThenIndexThenId) {
  query::Results a{.total = 7, .hits = {{.id = "2", .score = 3, .sort = {3.0}}, {.id = "9", .score = 1, .sort = {1.0}}}, .aggregations = {}};
  query::Results b{.total = 4, .hits = {{.id = "1", .score = 3, .sort = {3.0}}, {.id = "3", .score = 2, .sort = {2.0}}}, .aggregations = {}};
  const std::vector<SearchedIndex> parts{part("a", "{}", "", a), part("b", "{}", "", b)};
  EXPECT_EQ(merge_results(parts, 0, 10).total, 11u);
  EXPECT_EQ(order(parts, 0, 10), (Names{"a/2", "b/1", "b/3", "a/9"}));
  EXPECT_EQ(order(parts, 1, 2), (Names{"b/1", "b/3"}));
  EXPECT_EQ(order(parts, 3, 5), (Names{"a/9"}));
  EXPECT_EQ(order(parts, 4, 5), Names{});
  EXPECT_EQ(order(parts, 0, 0), Names{});
}

TEST(ServerMerge, OrdersByEachSortKeyWithMissingWhereAsked) {
  const auto hits = [](std::vector<query::Hit> held) { return query::Results{.total = held.size(), .hits = std::move(held), .aggregations = {}}; };
  const auto a = hits({{.id = "1", .score = 0, .sort = {5.0}}, {.id = "2", .score = 0, .sort = {query::SortValue{}}}});
  const auto b = hits({{.id = "1", .score = 0, .sort = {9.0}}, {.id = "2", .score = 0, .sort = {5.0}}});
  const std::string_view down = R"({"sort": [{"f": "desc"}]})", first = R"({"sort": [{"f": {"order": "desc", "missing": "_first"}}]})";
  const std::string_view up = R"({"sort": ["f"]})";
  EXPECT_EQ(order({part("a", down, "long", a), part("b", down, "long", b)}, 0, 10), (Names{"b/1", "a/1", "b/2", "a/2"}));
  EXPECT_EQ(order({part("a", first, "long", a), part("b", first, "long", b)}, 0, 10), (Names{"a/2", "b/1", "a/1", "b/2"}));
  EXPECT_EQ(order({part("a", up, "long", a), part("b", up, "long", b)}, 0, 10), (Names{"a/1", "b/2", "b/1", "a/2"}));
}

TEST(ServerMerge, AddsTermsBucketsAndPutsThemInOrderAgain) {
  const std::string_view body = R"({"aggs": {"x": {"terms": {"field": "f", "size": 1}}}})";
  const std::string x = "x", y = "y", z = "z";
  const auto found =
      merge_results({part("a", body, "keyword", aggregated(Buckets{{x, 3}, {y, 2}})), part("b", body, "keyword", aggregated(Buckets{{z, 4}, {y, 2}}))}, 0, 0);
  ASSERT_EQ(found.aggregations.size(), 1u);
  EXPECT_EQ(found.aggregations[0].name, "x");
  // Every bucket, as the library gives them: the reply cuts them to the size asked.
  EXPECT_EQ(pairs(found.aggregations[0]), (Pairs{{y, 4}, {z, 4}, {x, 3}}));
  EXPECT_EQ(found.shapes[0].size, 1u);
}

// Whole keys are added exactly, past 2^53 and at the ends of their types, a long's with an unsigned long's of the same
// value; where one index's keys are doubles, every key is, as Elasticsearch merges lterms with dterms.
TEST(ServerMerge, AddsWholeTermsKeysExactlyUnlessOneIndexsAreDoubles) {
  const std::string_view body = R"({"aggs": {"x": {"terms": {"field": "f"}}}})";
  const std::int64_t two_53 = std::int64_t{1} << 53;
  const std::uint64_t top = std::numeric_limits<std::uint64_t>::max();
  const auto longs = part("a", body, "long", aggregated(Buckets{{std::int64_t{two_53 + 1}, 1}, {std::int64_t{two_53}, 1}, {top, 2}}));
  const auto unsigned_longs = part("b", body, "unsigned_long", aggregated(Buckets{{std::uint64_t(two_53 + 1), 1}, {top, 1}}));
  const auto whole = merge_results({longs, unsigned_longs}, 0, 0);
  ASSERT_EQ(whole.aggregations.size(), 1u);
  EXPECT_EQ(pairs(whole.aggregations[0]), (Pairs{{top, 3}, {std::int64_t{two_53 + 1}, 2}, {std::int64_t{two_53}, 1}}));

  const auto doubles = part("c", body, "double", aggregated(Buckets{{1.5, 1}}));
  const auto floating = merge_results({longs, unsigned_longs, doubles}, 0, 0);
  ASSERT_EQ(floating.aggregations.size(), 1u);
  // 2^53 + 1 is 2^53 as a double, so the two keys are one.
  EXPECT_EQ(pairs(floating.aggregations[0]), (Pairs{{0x1p53, 3}, {0x1p64, 3}, {1.5, 1}}));
}

TEST(ServerMerge, FillsAHistogramsGapsBetweenIndexes) {
  const std::string_view body = R"({"aggs": {"x": {"histogram": {"field": "f", "interval": 0.1}}}})";
  const auto found = merge_results({part("a", body, "double", aggregated(Buckets{{-2 * 0.1, 1}, {-1 * 0.1, 0}, {0.0, 2}})),
                                    part("b", body, "double", aggregated(Buckets{{3 * 0.1, 5}})), part("c", body, "", aggregated(Buckets{}))},
                                   0, 0);
  EXPECT_EQ(pairs(found.aggregations[0]), (Pairs{{-2 * 0.1, 1}, {-1 * 0.1, 0}, {0.0, 2}, {1 * 0.1, 0}, {2 * 0.1, 0}, {3 * 0.1, 5}}));

  const std::string_view days = R"({"aggs": {"x": {"date_histogram": {"field": "f", "fixed_interval": "1d"}}}})";
  const auto dated = merge_results(
      {part("a", days, "date", aggregated(Buckets{{1704067200000.0, 1}})), part("b", days, "date", aggregated(Buckets{{1704240000000.0, 1}}))}, 0, 0);
  EXPECT_EQ(pairs(dated.aggregations[0]), (Pairs{{1704067200000.0, 1}, {1704153600000.0, 0}, {1704240000000.0, 1}}));
  EXPECT_EQ(dated.shapes[0].field_type, "date");

  // Each index is within the bound, and the gap between them is not.
  EXPECT_EQ(refused({part("a", body, "double", aggregated(Buckets{{0.0, 1}})), part("b", body, "double", aggregated(Buckets{{6553.6, 1}}))}),
            "illegal_argument_exception");
}

TEST(ServerMerge, AddsStatsAndLeavesOutAnIndexWithNoValues) {
  const std::string_view body = R"({"aggs": {"x": {"stats": {"field": "f"}}}})";
  const auto found = merge_results({part("a", body, "long", aggregated(query::Stats{})),
                                    part("b", body, "long", aggregated(query::Stats{.count = 1, .min = 5, .max = 5, .sum = 5, .avg = 5})),
                                    part("c", body, "long", aggregated(query::Stats{.count = 3, .min = 7, .max = 9, .sum = 25, .avg = 25.0 / 3}))},
                                   0, 0);
  const auto& stats = std::get<query::Stats>(found.aggregations[0].value);
  EXPECT_EQ(stats.count, 4u);
  EXPECT_EQ(stats.min, 5);
  EXPECT_EQ(stats.max, 9);
  EXPECT_EQ(stats.sum, 30);
  EXPECT_EQ(stats.avg, 7.5);
}

TEST(ServerMerge, JoinsAFieldsTypesAndRefusesThoseWithNoOrderInCommon) {
  const std::string_view sort = R"({"sort": ["f"]})", terms = R"({"aggs": {"x": {"terms": {"field": "f"}}}})";
  for (const auto body : {sort, terms}) {
    EXPECT_EQ(refused({part("a", body, "long"), part("b", body, "keyword")}), "illegal_argument_exception") << body;
    EXPECT_EQ(refused({part("a", body, "keyword"), part("b", body, ""), part("c", body, "date")}), "illegal_argument_exception") << body;
    EXPECT_EQ(refused({part("a", body, "boolean"), part("b", body, "keyword")}), "illegal_argument_exception") << body;
  }
  // An aggregation widens a whole-number type to a floating one.
  EXPECT_EQ(refused({part("a", terms, "long"), part("b", terms, "double"), part("c", terms, "")}), "<taken>");
  const auto type = [&](const std::string& a, const std::string& b) {
    return merge_results({part("a", terms, a), part("b", terms, b)}, 0, 0).shapes[0].field_type;
  };
  EXPECT_EQ(type("", "boolean"), "boolean");
  EXPECT_EQ(type("long", "double"), "double");
  EXPECT_EQ(type("double", "long"), "double");
  EXPECT_EQ(type("long", "integer"), "long");
  EXPECT_EQ(type("", ""), "");
}

// A sort across indexes merges the types Elasticsearch's merge does, and refuses the others in its words.
TEST(ServerMerge, RefusesASortAcrossIncompatibleNumberTypesAsElasticsearchDoes) {
  const std::string_view sort = R"({"sort": ["f"]})";
  const auto reason = [&](const std::string& a, const std::string& b) -> std::string {
    try {
      merge_results({part("a", sort, a), part("b", sort, b), part("c", sort, "")}, 0, 10);
    } catch (const EsError& e) {
      return e.type() + ": " + e.what();
    }
    return "<taken>";
  };
  EXPECT_EQ(reason("long", "double"),
            "illegal_argument_exception: Can't sort on field [f]; the field has incompatible sort types: [LONG] and [DOUBLE] across shards!");
  EXPECT_EQ(reason("float", "integer"),
            "illegal_argument_exception: Can't sort on field [f]; the field has incompatible sort types: [FLOAT] and [INT] across shards!");
  EXPECT_EQ(reason("date", "half_float"),
            "illegal_argument_exception: Can't sort on field [f]; the field has incompatible sort types: [LONG] and [FLOAT] across shards!");
  const std::string across =
      "illegal_argument_exception: Can't do sort across indices, as a field has [unsigned_long] type in one index, and different type in another index!";
  EXPECT_EQ(reason("unsigned_long", "long"), across);
  EXPECT_EQ(reason("byte", "unsigned_long"), across);
  for (const auto& [a, b] : std::vector<std::pair<std::string, std::string>>{{"long", "integer"},
                                                                             {"byte", "short"},
                                                                             {"date", "long"},
                                                                             {"date", "date_nanos"},
                                                                             {"float", "double"},
                                                                             {"half_float", "float"},
                                                                             {"unsigned_long", "unsigned_long"}})
    EXPECT_EQ(reason(a, b), "<taken>") << a << " " << b;
}

TEST(ServerMerge, AnIndexWithNoResultsStillGivesEachAggregationEmpty) {
  const auto found = merge_results({part("", R"({"aggs": {"t": {"terms": {"field": "f"}}, "s": {"stats": {"field": "f"}}}})", "")}, 0, 10);
  EXPECT_EQ(found.total, 0u);
  ASSERT_EQ(found.aggregations.size(), 2u);
  EXPECT_TRUE(std::get<Buckets>(found.aggregations[0].value).empty());
  EXPECT_EQ(std::get<query::Stats>(found.aggregations[1].value).count, 0u);
}

TEST(ServerMerge, TurnsACursorAcrossIndexesIntoEachIndexsOwn) {
  const auto body = parsed(R"({"sort": ["f"], "search_after": [5, "m", "7"]})");
  const auto cursor = [&](std::string_view index) { return parse_search(body, typed("long"), index).request.search_after->id; };
  EXPECT_EQ(cursor("m"), "7");
  EXPECT_EQ(cursor("n"), "");
  EXPECT_GT(cursor("a"), std::string(fintan::schema::kMaxDocumentId, '\xff'));
  EXPECT_EQ(parse_search(body, typed("long"), "a").request.search_after->values, (std::vector<query::SortValue>{std::int64_t{5}}));
  // One index named outright keeps the shorter form, and neither form is taken for the other.
  EXPECT_THROW(parse_search(body, typed("long")), EsError);
  EXPECT_EQ(parse_search(parsed(R"({"sort": ["f"], "search_after": [5, "7"]})"), typed("long")).request.search_after->id, "7");
  EXPECT_THROW(parse_search(parsed(R"({"sort": ["f"], "search_after": [5, "7"]})"), typed("long"), "a"), EsError);
  EXPECT_THROW(parse_search(parsed(R"({"sort": ["f"], "search_after": [5, 6, "7"]})"), typed("long"), "a"), EsError);
}

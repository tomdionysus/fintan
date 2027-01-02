//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "fintan/query/query.h"
#include "fintan/query/search.h"
#include "server/highlight.h"
#include "server/mapping.h"
#include "server/merge.h"
#include "server/plain_highlighter.h"
#include "server/search.h"

// A search body in Elasticsearch's words, read under the index's mapping into the library's request: the Query DSL by
// each field's type (a term on a long is an equality range, a date's value is parsed), the sort, the window and the
// cursor, the aggregations with what their answer's shape needs, and the _source filter.

using fintan::server::AggregationKind;
using fintan::server::EsError;
using fintan::server::Mapping;
using fintan::server::parse_mapping;
using fintan::server::parse_query;
using fintan::server::parse_search;
namespace json = dannan::json;
namespace query = fintan::query;

namespace {

json::value parsed(std::string_view text) {
  auto value = json::parse(text);
  EXPECT_TRUE(value) << text;
  return value ? *value : json::value();
}

Mapping mapping() {
  return parse_mapping(parsed(R"({"properties": {
    "title": {"type": "text", "fields": {"keyword": {"type": "keyword"}}},
    "tag": {"type": "keyword"},
    "count": {"type": "long"},
    "price": {"type": "double"},
    "at": {"type": "date"},
    "flag": {"type": "boolean"},
    "path": {"type": "wildcard"}
  }})"));
}

std::string number(double value) {
  char out[32];
  std::snprintf(out, sizeof out, "%.17g", value);
  return out;
}

std::string number(const query::Number& value) {
  if (const auto* whole = std::get_if<std::int64_t>(&value)) return std::to_string(*whole);
  if (const auto* whole = std::get_if<std::uint64_t>(&value)) return std::to_string(*whole);
  return number(std::get<double>(value));
}

std::string describe(const query::Query& query);

std::string list(const std::vector<query::Query>& queries) {
  std::string out;
  for (const auto& query : queries) out += (out.empty() ? "" : ",") + describe(query);
  return "[" + out + "]";
}

std::string folded(bool case_insensitive) { return case_insensitive ? ",ci" : ""; }

// A query in short words, for comparison: term(tag,x), range(count,[5,5]), bool(must=[...]); ",ci" marks case_insensitive.
std::string describe(const query::Query& query) {
  return std::visit(
      [](const auto& node) -> std::string {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, query::Term>) return "term(" + node.field + "," + node.value + folded(node.case_insensitive) + ")";
        if constexpr (std::is_same_v<T, query::Match>) return "match(" + node.field + "," + node.text + ")";
        if constexpr (std::is_same_v<T, query::Phrase>) return "phrase(" + node.field + "," + node.text + ")";
        if constexpr (std::is_same_v<T, query::PhrasePrefix>)
          return "phrase_prefix(" + node.field + "," + node.text + "," + std::to_string(node.max_expansions) + ")";
        if constexpr (std::is_same_v<T, query::Prefix>) return "prefix(" + node.field + "," + node.value + folded(node.case_insensitive) + ")";
        if constexpr (std::is_same_v<T, query::Wildcard>) return "wildcard(" + node.field + "," + node.pattern + folded(node.case_insensitive) + ")";
        if constexpr (std::is_same_v<T, query::Regexp>) return "regexp(" + node.field + "," + node.pattern + folded(node.case_insensitive) + ")";
        if constexpr (std::is_same_v<T, query::Fuzzy>)
          return "fuzzy(" + node.field + "," + node.value + "," + std::to_string(node.edits) + "," + std::to_string(node.prefix_length) + "," +
                 (node.transpositions ? "t" : "f") + ")";
        if constexpr (std::is_same_v<T, query::Range>) {
          const auto lower = node.lower ? (node.lower->inclusive ? "[" : "(") + number(node.lower->value) : std::string("(*");
          const auto upper = node.upper ? number(node.upper->value) + (node.upper->inclusive ? "]" : ")") : std::string("*)");
          return "range(" + node.field + "," + lower + "," + upper + ")";
        }
        if constexpr (std::is_same_v<T, query::Exists>) return "exists(" + node.field + ")";
        if constexpr (std::is_same_v<T, query::MatchAll>) return "all()";
        if constexpr (std::is_same_v<T, query::Ids>) {
          std::string ids;
          for (const auto& id : node.values) ids += (ids.empty() ? "" : ",") + id;
          return "ids(" + ids + ")";
        }
        if constexpr (std::is_same_v<T, query::Bool>) {
          std::string out;
          const auto part = [&](std::string_view name, const std::vector<query::Query>& clauses) {
            if (!clauses.empty()) out += (out.empty() ? "" : ";") + std::string(name) + "=" + list(clauses);
          };
          part("must", node.must);
          part("filter", node.filter);
          part("should", node.should);
          part("must_not", node.must_not);
          if (node.minimum_should_match) out += (out.empty() ? "" : ";") + std::string("msm=") + std::to_string(*node.minimum_should_match);
          return "bool(" + out + ")";
        }
      },
      query.node);
}

std::string translated(std::string_view text) { return describe(parse_query(parsed(text), mapping())); }

// The EsError type `run` throws, or "none".
std::string refusal(const std::function<void()>& run) {
  try {
    run();
  } catch (const EsError& error) {
    return error.type();
  }
  return "none";
}

}  // namespace

TEST(ServerSearch, ReadsTheQueryDslByEachFieldsType) {
  EXPECT_EQ(translated(R"({"match_all": {}})"), "all()");
  EXPECT_EQ(translated(R"({"match_none": {}})"), "bool(must_not=[bool()])");
  EXPECT_EQ(translated(R"({"term": {"tag": "red"}})"), "term(tag,red)");
  EXPECT_EQ(translated(R"({"term": {"tag": {"value": "red", "boost": 1.0}}})"), "term(tag,red)");
  EXPECT_EQ(translated(R"({"term": {"count": 5}})"), "range(count,[5,5])");
  EXPECT_EQ(translated(R"({"term": {"count": "5"}})"), "range(count,[5,5])");
  EXPECT_EQ(translated(R"({"term": {"flag": true}})"), "term(flag,true)");
  EXPECT_EQ(translated(R"({"term": {"at": "2024-01-01"}})"), "range(at,[1704067200000,1704153599999])");
  EXPECT_EQ(translated(R"({"term": {"at": "2024-01-01T00:00:00.000Z"}})"), "range(at,[1704067200000,1704067200000])");
  EXPECT_EQ(translated(R"({"term": {"at": 1704067200000}})"), "range(at,[1704067200000,1704067200000])");
  EXPECT_EQ(translated(R"({"terms": {"tag": ["a", "b"]}})"), "bool(filter=[bool(should=[term(tag,a),term(tag,b)];msm=1)])");
  EXPECT_EQ(translated(R"({"match": {"title": "quick fox"}})"), "match(title,quick fox)");
  EXPECT_EQ(translated(R"({"match": {"title": {"query": "quick fox", "operator": "or"}}})"), "match(title,quick fox)");
  EXPECT_EQ(translated(R"({"match": {"price": 2.5}})"), "range(price,[2.5,2.5])");
  EXPECT_EQ(translated(R"({"match_phrase": {"title": "quick fox"}})"), "phrase(title,quick fox)");
  EXPECT_EQ(translated(R"({"match_phrase_prefix": {"title": "quick br"}})"), "phrase_prefix(title,quick br,50)");
  EXPECT_EQ(translated(R"({"match_phrase_prefix": {"title": {"query": "quick br", "max_expansions": 10, "slop": 0}}})"), "phrase_prefix(title,quick br,10)");
  EXPECT_EQ(translated(R"({"match_phrase_prefix": {"count": 5}})"), "range(count,[5,5])");
  EXPECT_EQ(translated(R"({"multi_match": {"query": "fox", "fields": ["title", "tag"]}})"), "bool(should=[match(title,fox),match(tag,fox)];msm=1)");
  EXPECT_EQ(translated(R"({"prefix": {"tag": "re"}})"), "prefix(tag,re)");
  EXPECT_EQ(translated(R"({"prefix": {"tag": {"value": "re"}}})"), "prefix(tag,re)");
  EXPECT_EQ(translated(R"({"wildcard": {"tag": {"wildcard": "r*d"}}})"), "wildcard(tag,r*d)");
  EXPECT_EQ(translated(R"({"regexp": {"tag": "r.d"}})"), "regexp(tag,r.d)");
  EXPECT_EQ(translated(R"({"fuzzy": {"tag": "red"}})"), "fuzzy(tag,red,1,0,t)");
  EXPECT_EQ(translated(R"({"fuzzy": {"tag": {"value": "re", "fuzziness": "AUTO"}}})"), "fuzzy(tag,re,0,0,t)");
  EXPECT_EQ(translated(R"({"fuzzy": {"tag": {"value": "reddish", "fuzziness": 1, "prefix_length": 2, "transpositions": false}}})"), "fuzzy(tag,reddish,1,2,f)");
  EXPECT_EQ(translated(R"({"range": {"count": {"gte": 1, "lt": 10}}})"), "range(count,[1,10))");
  EXPECT_EQ(translated(R"({"range": {"count": {"gt": 1}}})"), "range(count,(1,*))");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": "2024-01-02T00:00:00Z"}}})"), "range(at,(*,1704153600999])");
  // A partial date rounds up as an inclusive upper bound or an exclusive lower one, Elasticsearch's missing date
  // components: month and day 1, then 23:59:59.999.
  EXPECT_EQ(translated(R"({"range": {"at": {"gte": "2024-01-01", "lte": "2024-01-01"}}})"), "range(at,[1704067200000,1704153599999])");
  EXPECT_EQ(translated(R"({"range": {"at": {"gt": "2024-01-01", "lt": "2024-01-03"}}})"), "range(at,(1704153599999,1704240000000))");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": "2024"}}})"), "range(at,(*,1704153599999])");
  EXPECT_EQ(translated(R"({"range": {"at": {"gt": "2024-01"}}})"), "range(at,(1704153599999,*))");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": "2024-01-01T10"}}})"), "range(at,(*,1704106799999])");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": "2024-01-01T10:30"}}})"), "range(at,(*,1704105059999])");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": "2024-01-01T10+01:00"}}})"), "range(at,(*,1704103199999])");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": "2024-01-01T00:00:00.5Z"}}})"), "range(at,(*,1704067200500])");
  EXPECT_EQ(translated(R"({"range": {"at": {"lte": 1704067200000}}})"), "range(at,(*,1704067200000])");
  // A string of four digits is a year, as strict_date_optional_time comes first in the default format.
  EXPECT_EQ(translated(R"({"range": {"at": {"gte": "2024"}}})"), "range(at,[1704067200000,*))");
  EXPECT_EQ(translated(R"({"exists": {"field": "tag"}})"), "exists(tag)");
  EXPECT_EQ(translated(R"({"ids": {"values": ["1", "2"]}})"), "ids(1,2)");
  EXPECT_EQ(translated(R"({"constant_score": {"filter": {"term": {"tag": "red"}}}})"), "bool(filter=[term(tag,red)])");
  EXPECT_EQ(translated(R"({"bool": {"must": {"match": {"title": "fox"}}, "filter": [{"term": {"tag": "red"}}],
                                    "should": [{"term": {"flag": true}}], "must_not": [{"exists": {"field": "price"}}],
                                    "minimum_should_match": "1"}})"),
            "bool(must=[match(title,fox)];filter=[term(tag,red)];should=[term(flag,true)];must_not=[exists(price)];msm=1)");
  // A field the mapping lacks matches nothing in the library: its query passes as written.
  EXPECT_EQ(translated(R"({"term": {"absent": 5}})"), "term(absent,5)");
}

// A number query under Elasticsearch 8.17.0's rules for the field's type: on a whole-number field a fraction or a value
// past the type matches nothing in a term, is dropped from terms, and past the long's (or the int's) range is an error
// in terms and range; a float's value is at the float's precision.
TEST(ServerSearch, ReadsANumberQueryByItsFieldsType) {
  const auto typed = parse_mapping(parsed(R"({"properties": {"b": {"type": "byte"}, "l": {"type": "long"}, "u": {"type": "unsigned_long"},
    "f": {"type": "float"}, "h": {"type": "half_float"}, "d": {"type": "double"}}})"));
  const auto read = [&](std::string_view text) { return describe(parse_query(parsed(text), typed)); };
  const auto reason = [&](std::string_view text) -> std::string {
    try {
      parse_query(parsed(text), typed);
    } catch (const EsError& error) {
      return error.type() + ": " + error.what();
    }
    return "none";
  };
  const std::string none = "bool(must_not=[bool()])";
  EXPECT_EQ(read(R"({"term": {"l": 1.5}})"), none);
  EXPECT_EQ(read(R"({"term": {"l": 1e30}})"), none);
  EXPECT_EQ(read(R"({"term": {"u": -1}})"), none);
  EXPECT_EQ(read(R"({"term": {"b": 300}})"), "range(b,[300,300])");  // within an int: matches nothing a byte holds
  EXPECT_EQ(read(R"({"match": {"l": 2.5}})"), none);
  EXPECT_EQ(read(R"({"terms": {"l": [1, 1.5, 2]}})"), "bool(filter=[bool(should=[range(l,[1,1]),range(l,[2,2])];msm=1)])");
  EXPECT_EQ(read(R"({"terms": {"l": [1.5]}})"), none);
  EXPECT_EQ(read(R"({"terms": {"u": [-1, 3]}})"), "bool(filter=[bool(should=[range(u,[3,3])];msm=1)])");
  EXPECT_EQ(reason(R"({"terms": {"l": [1e30]}})"), "illegal_argument_exception: Value [1.0E30] is out of range for a long");
  EXPECT_EQ(reason(R"({"terms": {"b": ["3000000000"]}})"), "illegal_argument_exception: Value [3000000000] is out of range for an integer");
  EXPECT_EQ(reason(R"({"range": {"l": {"gte": 1e30}}})"), "illegal_argument_exception: Value [1.0E30] is out of range for a long");
  EXPECT_EQ(reason(R"({"range": {"l": {"lt": "1e30"}}})"), "illegal_argument_exception: Value [1e30] is out of range for a long");
  EXPECT_EQ(read(R"({"range": {"u": {"gte": -5}}})"), "range(u,[-5,*))");
  EXPECT_EQ(read(R"({"term": {"f": 0.1}})"), "range(f,[" + number(static_cast<double>(0.1f)) + "," + number(static_cast<double>(0.1f)) + "])");
  EXPECT_EQ(read(R"({"term": {"h": 0.1}})"), "range(h,[0.0999755859375,0.0999755859375])");
  EXPECT_EQ(read(R"({"range": {"h": {"gt": 0.1}}})"), "range(h,(" + number(static_cast<double>(0.1f)) + ",*))");
  EXPECT_EQ(read(R"({"term": {"d": 0.1}})"), "range(d,[0.10000000000000001,0.10000000000000001])");
  EXPECT_EQ(reason(R"({"term": {"f": 1e39}})"), "illegal_argument_exception: [float] supports only finite values, but got [Infinity]");
  EXPECT_EQ(read(R"({"query_string": {"query": "l:[1 TO 5]"}})"), "range(l,[1,5])");
  EXPECT_EQ(reason(R"({"query_string": {"query": "l:[1 TO 1e30]"}})"), "illegal_argument_exception: Value [1e30] is out of range for a long");
}

// Elasticsearch's wildcard field, and case_insensitive on the term-level queries: a wildcard field's value is one term,
// as a keyword's, and its queries pass to the library, which matches them by trigrams and the stored values.
TEST(ServerSearch, ReadsAWildcardFieldAndCaseInsensitiveQueries) {
  EXPECT_EQ(translated(R"({"term": {"path": "src/a.c"}})"), "term(path,src/a.c)");
  EXPECT_EQ(translated(R"({"term": {"path": {"value": "SRC/a.c", "case_insensitive": true}}})"), "term(path,SRC/a.c,ci)");
  EXPECT_EQ(translated(R"({"term": {"tag": {"value": "Red", "case_insensitive": true}}})"), "term(tag,Red,ci)");
  EXPECT_EQ(translated(R"({"term": {"tag": {"value": "Red", "case_insensitive": false}}})"), "term(tag,Red)");
  EXPECT_EQ(translated(R"({"terms": {"path": ["a", "b"]}})"), "bool(filter=[bool(should=[term(path,a),term(path,b)];msm=1)])");
  EXPECT_EQ(translated(R"({"prefix": {"path": {"value": "Src/", "case_insensitive": true}}})"), "prefix(path,Src/,ci)");
  EXPECT_EQ(translated(R"({"wildcard": {"path": {"value": "*.C", "case_insensitive": true}}})"), "wildcard(path,*.C,ci)");
  EXPECT_EQ(translated(R"({"wildcard": {"path": "*.c"}})"), "wildcard(path,*.c)");
  EXPECT_EQ(translated(R"({"regexp": {"path": {"value": "src/[a-z]+", "case_insensitive": true}}})"), "regexp(path,src/[a-z]+,ci)");
  EXPECT_EQ(translated(R"({"match": {"path": "src/a b.c"}})"), "term(path,src/a b.c)");
  EXPECT_EQ(translated(R"({"match_phrase": {"path": "src/a b.c"}})"), "term(path,src/a b.c)");
  EXPECT_EQ(translated(R"({"match_phrase_prefix": {"path": "src/a"}})"), "prefix(path,src/a)");
  EXPECT_EQ(translated(R"({"exists": {"field": "path"}})"), "exists(path)");
  EXPECT_EQ(translated(R"({"query_string": {"query": "path:src*"}})"), "prefix(path,src)");

  const auto query = [](std::string_view text) { return refusal([&] { parse_query(parsed(text), mapping()); }); };
  EXPECT_EQ(query(R"({"range": {"path": {"gte": "a"}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"term": {"count": {"value": 5, "case_insensitive": true}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"fuzzy": {"tag": {"value": "red", "case_insensitive": true}}})"), "illegal_argument_exception");
}

TEST(ServerSearch, RefusesWhatItCannotAnswerExactly) {
  const auto query = [](std::string_view text) { return refusal([&] { parse_query(parsed(text), mapping()); }); };
  EXPECT_EQ(query(R"({"nonsense": {}})"), "parsing_exception");
  EXPECT_EQ(query(R"({"term": {"tag": "a"}, "match": {"tag": "b"}})"), "parsing_exception");
  EXPECT_EQ(query(R"("text")"), "parsing_exception");
  EXPECT_EQ(query(R"({"term": {"tag": {"value": "a", "boost": 2}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"match": {"title": {"query": "a b", "operator": "and"}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"term": {"count": "many"}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"range": {"at": {"gte": "now-1d"}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"range": {"count": {"gte": 1, "format": "x"}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"bool": {"minimum_should_match": "50%", "should": [{"term": {"tag": "a"}}]}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"multi_match": {"query": "a", "fields": ["title^2"]}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"fuzzy": {"tag": {"value": "a", "fuzziness": 3}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"match_phrase_prefix": {"title": {"query": "a b", "slop": 1}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"match_phrase_prefix": {"title": {"query": "a b", "max_expansions": 5000}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"match_phrase_prefix": {"title": {"query": "a b", "max_expansions": -1}}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"match_bool_prefix": {"title": "a"}})"), "illegal_argument_exception");
}

TEST(ServerSearch, ReadsAQueryStringAsLucenesClassicParser) {
  const auto qs = [](std::string_view options) { return translated(std::string(R"({"query_string": {)") + std::string(options) + "}}"); };
  EXPECT_EQ(qs(R"("query": "fox", "default_field": "title")"), "match(title,fox)");
  EXPECT_EQ(qs(R"("query": "fox", "fields": ["title", "tag"])"), "bool(should=[match(title,fox),match(tag,fox)];msm=1)");
  // With no field named, every field (Elasticsearch's default_field of *), leniently: a wildcard field's is a term.
  EXPECT_EQ(qs(R"("query": "fox")"), "bool(should=[match(title,fox),match(title.keyword,fox),match(tag,fox),term(path,fox)];msm=1)");
  EXPECT_EQ(qs(R"("query": "tag:red count:5 flag:true")"), "bool(should=[match(tag,red),range(count,[5,5]),term(flag,true)])");
  EXPECT_EQ(qs(R"("query": "tag:red AND tag:blue")"), "bool(must=[match(tag,red),match(tag,blue)])");
  EXPECT_EQ(qs(R"("query": "tag:red && tag:blue || tag:green")"), "bool(must=[match(tag,red),match(tag,blue)];should=[match(tag,green)])");
  EXPECT_EQ(qs(R"("query": "+tag:red -tag:blue tag:green")"), "bool(must=[match(tag,red)];should=[match(tag,green)];must_not=[match(tag,blue)])");
  EXPECT_EQ(qs(R"("query": "NOT tag:red")"), "bool(must_not=[match(tag,red)])");
  EXPECT_EQ(qs(R"("query": "tag:red tag:blue", "default_operator": "AND")"), "bool(must=[match(tag,red),match(tag,blue)])");
  EXPECT_EQ(qs(R"("query": "tag:red OR tag:blue", "default_operator": "and")"), "bool(should=[match(tag,red),match(tag,blue)])");
  EXPECT_EQ(qs(R"("query": "title:(quick OR fox) tag:x")"), "bool(should=[bool(should=[match(title,quick),match(title,fox)]),match(tag,x)])");
  EXPECT_EQ(qs(R"("query": "title:\"quick fox\"")"), "phrase(title,quick fox)");
  EXPECT_EQ(qs(R"("query": "tag:re*")"), "prefix(tag,re)");
  EXPECT_EQ(qs(R"("query": "tag:r?d*")"), "wildcard(tag,r?d*)");
  EXPECT_EQ(qs(R"("query": "tag:re\\*")"), "match(tag,re*)");
  EXPECT_EQ(qs(R"("query": "tag:red~")"), "fuzzy(tag,red,1,0,t)");
  EXPECT_EQ(qs(R"("query": "tag:reddish~2")"), "fuzzy(tag,reddish,2,0,t)");
  EXPECT_EQ(qs(R"("query": "tag:/r.d/")"), "regexp(tag,r.d)");
  EXPECT_EQ(qs(R"("query": "count:[1 TO 5}")"), "range(count,[1,5))");
  EXPECT_EQ(qs(R"("query": "count:{* TO 5]")"), "range(count,(*,5])");
  EXPECT_EQ(qs(R"("query": "count:>=3")"), "range(count,[3,*))");
  EXPECT_EQ(qs(R"("query": "at:<2024-01-02")"), "range(at,(*,1704153600000))");
  EXPECT_EQ(qs(R"("query": "at:<=2024-01-01")"), "range(at,(*,1704153599999])");
  EXPECT_EQ(qs(R"("query": "at:[2024-01-01 TO 2024-01-01]")"), "range(at,[1704067200000,1704153599999])");
  EXPECT_EQ(qs(R"("query": "at:{2024-01-01 TO *]")"), "range(at,(1704153599999,*))");
  EXPECT_EQ(qs(R"("query": "at:2024-01-01")"), "range(at,[1704067200000,1704153599999])");
  EXPECT_EQ(qs(R"("query": "_exists_:tag")"), "exists(tag)");
  EXPECT_EQ(qs(R"("query": "tag:*")"), "exists(tag)");
  EXPECT_EQ(qs(R"("query": "*")"), "all()");
  EXPECT_EQ(qs(R"("query": "*:*", "fields": ["tag"])"), "all()");
  // Consecutive plain words are one query per field, as Lucene's MultiTerm joins them; a text field asks for each word.
  EXPECT_EQ(qs(R"("query": "quick fox", "fields": ["title", "tag"])"),
            "bool(should=[bool(should=[match(title,quick),match(title,fox)]),match(tag,quick fox)];msm=1)");
  // Under AND a word the analyser splits must match in each of its parts.
  EXPECT_EQ(qs(R"("query": "wi-fi", "default_field": "title", "default_operator": "AND")"), "bool(must=[match(title,wi),match(title,fi)])");
  EXPECT_EQ(qs(R"("query": "tag:wi-fi^1")"), "match(tag,wi-fi)");
  EXPECT_EQ(qs(R"("query": "")"), "bool(must_not=[bool()])");

  const auto query = [](std::string_view text) { return refusal([&] { parse_query(parsed(text), mapping()); }); };
  EXPECT_EQ(query(R"({"query_string": {"query": "tag:(red"}})"), "query_shard_exception");
  EXPECT_EQ(query(R"x({"query_string": {"query": "tag:red)"}})x"), "query_shard_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "tag:\"red"}})"), "query_shard_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "AND tag:red"}})"), "query_shard_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "tag:red^2"}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "title:\"a b\"~2"}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "a", "fields": ["ti*"]}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "a", "time_zone": "+01:00"}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"query_string": {"query": "a", "nonsense": 1}})"), "parsing_exception");
  EXPECT_EQ(query(R"({"query_string": {}})"), "parsing_exception");
}

TEST(ServerSearch, ReadsASimpleQueryStringAsLucenesSimpleParser) {
  const auto sqs = [](std::string_view text, std::string_view more = "") {
    return translated(std::string(R"({"simple_query_string": {"fields": ["tag"], "query": )") + std::string(text) + std::string(more) + "}}");
  };
  EXPECT_EQ(sqs(R"("red")"), "match(tag,red)");
  EXPECT_EQ(sqs(R"("red blue")"), "bool(should=[match(tag,red),match(tag,blue)])");
  EXPECT_EQ(sqs(R"("red + blue")"), "bool(must=[match(tag,red),match(tag,blue)])");
  EXPECT_EQ(sqs(R"("red | blue")"), "bool(should=[match(tag,red),match(tag,blue)])");
  EXPECT_EQ(sqs(R"("red blue", "default_operator": "and")"), "bool(must=[match(tag,red),match(tag,blue)])");
  // A change of operator wraps what came before, as Lucene's SimpleQueryParser does.
  EXPECT_EQ(sqs(R"("red + blue | green")"), "bool(should=[bool(must=[match(tag,red),match(tag,blue)]),match(tag,green)])");
  EXPECT_EQ(sqs(R"("-red")"), "bool(should=[all()];must_not=[match(tag,red)])");
  EXPECT_EQ(sqs(R"("\"quick fox\"")"), "phrase(tag,quick fox)");
  EXPECT_EQ(sqs(R"("re*")"), "prefix(tag,re)");
  EXPECT_EQ(sqs(R"("red~1")"), "fuzzy(tag,red,1,0,t)");
  EXPECT_EQ(sqs(R"("(red | blue) + green")"), "bool(must=[bool(should=[match(tag,red),match(tag,blue)]),match(tag,green)])");
  EXPECT_EQ(sqs(R"("wi-fi")"), "match(tag,wi-fi)");
  EXPECT_EQ(translated(R"({"simple_query_string": {"query": "fox"}})"),
            "bool(should=[match(title,fox),match(title.keyword,fox),match(tag,fox),term(path,fox)];msm=1)");

  const auto query = [](std::string_view text) { return refusal([&] { parse_query(parsed(text), mapping()); }); };
  EXPECT_EQ(query(R"({"simple_query_string": {"query": "\"a b\"~2", "fields": ["title"]}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"simple_query_string": {"query": "a", "flags": "AND|OR"}})"), "illegal_argument_exception");
  EXPECT_EQ(query(R"({"simple_query_string": {"query": "a", "fields": ["title^3"]}})"), "illegal_argument_exception");
}

TEST(ServerSearch, ReadsTheSortTheWindowAndTheCursor) {
  const auto search = parse_search(parsed(R"({"query": {"match": {"title": "fox"}}, "from": 5, "size": 20,
                                              "sort": ["tag", {"count": "desc"}, {"at": {"order": "asc", "missing": "_first"}}, "_score"],
                                              "track_total_hits": true, "timeout": "1s"})"),
                                   mapping());
  EXPECT_EQ(describe(search.request.query), "match(title,fox)");
  EXPECT_EQ(search.request.from, 5u);
  EXPECT_EQ(search.request.size, 20u);
  ASSERT_EQ(search.request.sort.size(), 4u);
  EXPECT_EQ(search.request.sort[0].field, "tag");
  EXPECT_TRUE(search.request.sort[0].ascending);
  EXPECT_EQ(search.request.sort[1].field, "count");
  EXPECT_FALSE(search.request.sort[1].ascending);
  EXPECT_TRUE(search.request.sort[2].missing_first);
  EXPECT_EQ(search.request.sort[3].field, "");
  EXPECT_FALSE(search.request.sort[3].ascending);
  EXPECT_TRUE(search.sorted);

  // With no body, every document, best first, ten at a time.
  const auto every = parse_search(json::value(), mapping());
  EXPECT_EQ(describe(every.request.query), "all()");
  EXPECT_EQ(every.request.size, 10u);
  EXPECT_FALSE(every.sorted);

  // A cursor is the sort values a hit gives, then its id, as fintand's hits give them.
  const auto after = parse_search(parsed(R"({"sort": [{"count": "asc"}, "tag"], "search_after": [5, null, "doc-9"]})"), mapping());
  ASSERT_TRUE(after.request.search_after);
  ASSERT_EQ(after.request.search_after->values.size(), 2u);
  EXPECT_EQ(std::get<std::int64_t>(after.request.search_after->values[0]), 5);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(after.request.search_after->values[1]));
  EXPECT_EQ(after.request.search_after->id, "doc-9");

  const auto search_of = [](std::string_view text) { return refusal([&] { parse_search(parsed(text), mapping()); }); };
  EXPECT_EQ(search_of(R"({"from": 9990, "size": 11})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"size": -1})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"search_after": [1, "x"]})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"sort": ["tag"], "search_after": [1]})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"sort": ["tag"], "search_after": ["a", "x"], "from": 1})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"sort": ["_doc"]})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"sort": [{"tag": "sideways"}]})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"post_filter": {"match_all": {}}})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"querry": {}})"), "parsing_exception");
}

TEST(ServerSearch, ReadsTheAggregationsAndTheSourceFilter) {
  const auto search = parse_search(parsed(R"({"size": 0, "_source": ["title", "user.*"],
    "aggs": {
      "tags": {"terms": {"field": "tag", "size": 3}},
      "counts": {"histogram": {"field": "count", "interval": 10}},
      "days": {"date_histogram": {"field": "at", "fixed_interval": "12h"}},
      "hours": {"date_histogram": {"field": "at", "calendar_interval": "hour"}},
      "prices": {"stats": {"field": "price"}},
      "cheapest": {"min": {"field": "price"}},
      "flags": {"terms": {"field": "flag"}}
    }})"),
                                   mapping());
  EXPECT_EQ(search.request.size, 0u);
  ASSERT_EQ(search.request.aggregations.size(), 7u);
  ASSERT_EQ(search.shapes.size(), 7u);
  EXPECT_EQ(search.request.aggregations[0].name, "tags");
  // A terms aggregation asks for every bucket, so its answer can count the documents in those it leaves out.
  EXPECT_EQ(std::get<query::TermsAggregation>(search.request.aggregations[0].kind).size, query::kMaxBuckets);
  EXPECT_EQ(search.shapes[0].kind, AggregationKind::kTerms);
  EXPECT_EQ(search.shapes[0].size, 3u);
  EXPECT_EQ(std::get<query::HistogramAggregation>(search.request.aggregations[1].kind).interval, 10);
  EXPECT_EQ(std::get<query::DateHistogramAggregation>(search.request.aggregations[2].kind).interval_milliseconds, 43200000);
  EXPECT_EQ(std::get<query::DateHistogramAggregation>(search.request.aggregations[3].kind).interval_milliseconds, 3600000);
  EXPECT_EQ(search.shapes[3].field_type, "date");
  EXPECT_EQ(search.shapes[4].kind, AggregationKind::kStats);
  EXPECT_EQ(search.shapes[5].kind, AggregationKind::kMin);
  EXPECT_TRUE(std::holds_alternative<query::StatsAggregation>(search.request.aggregations[5].kind));
  EXPECT_EQ(search.shapes[6].field_type, "boolean");
  EXPECT_TRUE(search.source.enabled);
  EXPECT_EQ(search.source.includes, (std::vector<std::string>{"title", "user.*"}));

  EXPECT_FALSE(parse_search(parsed(R"({"_source": false})"), mapping()).source.enabled);
  const auto filtered = parse_search(parsed(R"({"_source": {"includes": "a*", "excludes": ["ab"]}})"), mapping());
  EXPECT_EQ(filtered.source.includes, (std::vector<std::string>{"a*"}));
  EXPECT_EQ(filtered.source.excludes, (std::vector<std::string>{"ab"}));

  const auto search_of = [](std::string_view text) { return refusal([&] { parse_search(parsed(text), mapping()); }); };
  EXPECT_EQ(search_of(R"({"aggs": {"x": {"cardinality": {"field": "tag"}}}})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"aggs": {"x": {"terms": {"field": "tag"}, "aggs": {"y": {"min": {"field": "count"}}}}}})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"aggs": {"x": {"date_histogram": {"field": "at", "calendar_interval": "month"}}}})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"aggs": {"x": {"histogram": {"field": "count", "interval": 0}}}})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"aggs": {"x": {"terms": {"field": "tag", "size": 70000}}}})"), "illegal_argument_exception");
  EXPECT_EQ(search_of(R"({"aggs": {"x": {}}})"), "parsing_exception");
}

namespace {

// A page's fetch made of one hit's: each (index, id) asked of `one` in turn, and `pages` counting the calls for a page.
template <typename One>
fintan::server::Fetch page_of(One one, std::size_t* pages = nullptr) {
  return [one, pages](const std::vector<std::pair<std::string, std::string>>& hits) {
    if (pages) ++*pages;
    std::vector<std::optional<fintan::server::Stored>> out;
    for (const auto& [index, id] : hits) out.push_back(one(index, id));
    return out;
  };
}

}  // namespace

TEST(ServerSearch, AnswersInElasticsearchsShape) {
  const auto search = parse_search(parsed(R"({"sort": [{"count": "desc"}], "_source": {"excludes": ["secret", "user.pass*"]}, "seq_no_primary_term": true,
    "aggs": {"tags": {"terms": {"field": "tag", "size": 1}}, "days": {"date_histogram": {"field": "at", "fixed_interval": "1d"}},
             "flags": {"terms": {"field": "flag"}}, "prices": {"stats": {"field": "price"}}, "none": {"max": {"field": "price"}}}})"),
                                   mapping());
  query::Results results;
  results.total = 3;
  results.hits = {query::Hit{.id = "a", .score = 0, .sort = {query::SortValue{7.0}}}, query::Hit{.id = "gone", .score = 0, .sort = {query::SortValue{}}}};
  results.aggregations = {query::AggregationResult{.name = "tags", .value = std::vector<query::Bucket>{{std::string("red"), 2}, {std::string("blue"), 1}}},
                          query::AggregationResult{.name = "days", .value = std::vector<query::Bucket>{{1704067200000.0, 2}, {1704153600000.0, 0}}},
                          query::AggregationResult{.name = "flags", .value = std::vector<query::Bucket>{{std::string("true"), 3}}},
                          query::AggregationResult{.name = "prices", .value = query::Stats{.count = 2, .min = 1, .max = 2.5, .sum = 3.5, .avg = 1.75}},
                          query::AggregationResult{.name = "none", .value = query::Stats{}}};
  std::size_t pages = 0;
  const auto fetch = page_of(
      [](std::string_view index, std::string_view id) -> std::optional<fintan::server::Stored> {
        EXPECT_EQ(index, "idx");
        if (id != "a") return std::nullopt;
        return fintan::server::Stored{
            .source = R"({"title": "t", "secret": 1, "user": {"name": "n", "password": "p"}})", .seq_no = 4, .primary_term = 2, .version = 3};
      },
      &pages);
  const std::vector<fintan::server::SearchedIndex> parts{{.index = "idx", .search = search, .results = results}};
  const auto found = fintan::server::merge_results(parts, 0, 10);
  const auto reply = fintan::server::search_reply(parts, found, fetch, {}, {.shards = 2, .typed_keys = false, .total_as_int = false});
  EXPECT_EQ(pages, 1u);  // the page's two hits asked of the store at once
  EXPECT_EQ(json::value(reply), parsed(R"({
    "took": 0, "timed_out": false, "_shards": {"total": 2, "successful": 2, "skipped": 0, "failed": 0},
    "hits": {"total": {"value": 3, "relation": "eq"}, "max_score": null, "hits": [
      {"_index": "idx", "_id": "a", "_score": null, "_seq_no": 4, "_primary_term": 2, "_source": {"title": "t", "user": {"name": "n"}}, "sort": [7, "a"]}]},
    "aggregations": {
      "tags": {"doc_count_error_upper_bound": 0, "sum_other_doc_count": 1, "buckets": [{"key": "red", "doc_count": 2}]},
      "days": {"buckets": [{"key_as_string": "2024-01-01T00:00:00.000Z", "key": 1704067200000, "doc_count": 2},
                           {"key_as_string": "2024-01-02T00:00:00.000Z", "key": 1704153600000, "doc_count": 0}]},
      "flags": {"doc_count_error_upper_bound": 0, "sum_other_doc_count": 0, "buckets": [{"key": 1, "key_as_string": "true", "doc_count": 3}]},
      "prices": {"count": 2, "min": 1, "max": 2.5, "avg": 1.75, "sum": 3.5},
      "none": {"value": null}}})"));

  // typed_keys names each aggregation by its type, as the Java client asks; rest_total_hits_as_int gives the total bare.
  const auto typed = fintan::server::search_reply(parts, found, fetch, {}, {.shards = 1, .typed_keys = true, .total_as_int = true});
  EXPECT_TRUE(typed.at("aggregations").as_object().contains("sterms#tags"));
  EXPECT_TRUE(typed.at("aggregations").as_object().contains("date_histogram#days"));
  EXPECT_TRUE(typed.at("aggregations").as_object().contains("lterms#flags"));
  EXPECT_TRUE(typed.at("aggregations").as_object().contains("max#none"));
  EXPECT_EQ(typed.at("hits").at("total"), json::value(3));
}

// A search that asks nothing of the store costs it nothing: no hit is fetched, and each is what the index holds.
TEST(ServerSearch, FetchesNoHitThatAsksNothingOfTheStore) {
  const auto search = parse_search(parsed(R"({"_source": false})"), mapping());
  query::Results results;
  results.total = 2;
  results.hits = {query::Hit{.id = "a", .score = 2, .sort = {2.0}}, query::Hit{.id = "b", .score = 1, .sort = {1.0}}};  // a score order's value is the score
  std::size_t fetched = 0;
  const auto fetch = page_of([&](std::string_view, std::string_view) -> std::optional<fintan::server::Stored> {
    ++fetched;
    return std::nullopt;
  });
  const std::vector<fintan::server::SearchedIndex> parts{{.index = "idx", .search = search, .results = results}};
  const auto reply = fintan::server::search_reply(parts, fintan::server::merge_results(parts, 0, 10), fetch, {}, {});
  EXPECT_EQ(fetched, 0u);
  EXPECT_EQ(json::value(reply.at("hits").as_object().at("hits")),
            parsed(R"([{"_index": "idx", "_id": "a", "_score": 2.0}, {"_index": "idx", "_id": "b", "_score": 1.0}])"));
}

// docvalue_fields, as Elasticsearch gives them: each hit's doc values under "fields", a date's as its text, a boolean's
// as true or false, a field the hit lacks left out. With _source false the store is asked nothing: the values are the
// index's, as the code-search host reads path and blob.
TEST(ServerSearch, GivesDocValueFieldsFromTheIndexWithoutTheStore) {
  const auto search =
      parse_search(parsed(R"({"_source": false, "docvalue_fields": ["tag", {"field": "count"}, "at", "flag", "price", "tag", "unmapped"]})"), mapping());
  EXPECT_EQ(search.request.fields, (std::vector<std::string>{"tag", "count", "at", "flag", "price", "unmapped"}));  // each once, in order
  query::Results results;
  results.total = 1;
  results.hits = {query::Hit{
      .id = "a", .score = 1, .sort = {1.0}, .fields = {{std::string("blue"), std::string("red")}, {7.0}, {1704067200000.0}, {std::string("true")}, {}, {}}}};
  std::size_t fetched = 0;
  const auto fetch = page_of([&](std::string_view, std::string_view) -> std::optional<fintan::server::Stored> {
    ++fetched;
    return std::nullopt;
  });
  const std::vector<fintan::server::SearchedIndex> parts{{.index = "idx", .search = search, .results = results}};
  const auto reply = fintan::server::search_reply(parts, fintan::server::merge_results(parts, 0, 10), fetch, {}, {});
  EXPECT_EQ(fetched, 0u);
  EXPECT_EQ(json::value(reply.at("hits").as_object().at("hits")), parsed(R"([{"_index": "idx", "_id": "a", "_score": 1.0,
    "fields": {"tag": ["blue", "red"], "count": [7], "at": ["2024-01-01T00:00:00.000Z"], "flag": [true]}}])"));

  // A text field has no doc values, as in Elasticsearch; a wildcard field's, a pattern, a format and the body's "fields"
  // (values as the source holds them) are not taken yet.
  const auto refused = [](std::string_view body) { return refusal([&] { parse_search(parsed(body), mapping()); }); };
  EXPECT_EQ(refused(R"({"docvalue_fields": ["title"]})"), "illegal_argument_exception");
  EXPECT_EQ(refused(R"({"docvalue_fields": ["path"]})"), "illegal_argument_exception");
  EXPECT_EQ(refused(R"({"docvalue_fields": ["ta*"]})"), "illegal_argument_exception");
  EXPECT_EQ(refused(R"({"docvalue_fields": [{"field": "at", "format": "epoch_millis"}]})"), "illegal_argument_exception");
  EXPECT_EQ(refused(R"({"docvalue_fields": "tag"})"), "parsing_exception");
  EXPECT_EQ(refused(R"({"fields": ["tag"]})"), "illegal_argument_exception");
  EXPECT_EQ(refused(R"({"docvalue_fields": ["title.keyword"]})"), "none");
}

TEST(ServerSearch, FiltersTheSourceByDottedPatterns) {
  const auto source = parsed(R"({"a": 1, "ab": 2, "user": {"name": "n", "pass": "p", "deep": {"x": 1}}, "b": [1, 2]})").as_object();
  const auto filtered = [&](std::string_view body) { return json::value(fintan::server::filter_source(source, parse_search(parsed(body), mapping()).source)); };
  EXPECT_EQ(filtered(R"({"_source": "a"})"), parsed(R"({"a": 1})"));
  EXPECT_EQ(filtered(R"({"_source": ["a*"]})"), parsed(R"({"a": 1, "ab": 2})"));
  EXPECT_EQ(filtered(R"({"_source": "user.name"})"), parsed(R"({"user": {"name": "n"}})"));
  EXPECT_EQ(filtered(R"({"_source": "user"})"), parsed(R"({"user": {"name": "n", "pass": "p", "deep": {"x": 1}}})"));
  EXPECT_EQ(filtered(R"({"_source": "user.*"})"), parsed(R"({"user": {"name": "n", "pass": "p", "deep": {"x": 1}}})"));
  EXPECT_EQ(filtered(R"({"_source": {"includes": ["user"], "excludes": ["user.deep.x", "user.pass"]}})"), parsed(R"({"user": {"name": "n", "deep": {}}})"));
  EXPECT_EQ(filtered(R"({"_source": {"excludes": ["*b"]}})"), parsed(R"({"a": 1, "user": {"name": "n", "pass": "p", "deep": {"x": 1}}})"));
  EXPECT_EQ(fintan::server::format_date(-1), "1969-12-31T23:59:59.999Z");
  EXPECT_EQ(fintan::server::format_date(951782400000), "2000-02-29T00:00:00.000Z");
}

// As Elasticsearch 8.17.0 writes a date (DocValueFormat.DateTime, strict_date_optional_time): the year in four digits
// or more, a plus sign past 9999 and a minus sign before 0000, over the whole range of a long; and an aggregation's
// value (a double: an avg, a sum) made a long as Java casts it, toward zero, saturating, NaN as 0.
TEST(ServerSearch, WritesEveryDateAsElasticsearchDoes) {
  using fintan::server::format_date;
  using fintan::server::format_date_value;
  EXPECT_EQ(format_date(253402300799999), "9999-12-31T23:59:59.999Z");
  EXPECT_EQ(format_date(253402300800000), "+10000-01-01T00:00:00.000Z");
  EXPECT_EQ(format_date(-62167219200000), "0000-01-01T00:00:00.000Z");
  EXPECT_EQ(format_date(-62167219200001), "-0001-12-31T23:59:59.999Z");
  EXPECT_EQ(format_date(std::numeric_limits<std::int64_t>::max()), "+292278994-08-17T07:12:55.807Z");
  EXPECT_EQ(format_date(std::numeric_limits<std::int64_t>::min()), "-292275055-05-16T16:47:04.192Z");
  EXPECT_EQ(format_date_value(1.5), "1970-01-01T00:00:00.001Z");
  EXPECT_EQ(format_date_value(2.9), "1970-01-01T00:00:00.002Z");
  EXPECT_EQ(format_date_value(-1.5), "1969-12-31T23:59:59.999Z");
  EXPECT_EQ(format_date_value(1e30), "+292278994-08-17T07:12:55.807Z");
  EXPECT_EQ(format_date_value(-1e30), "-292275055-05-16T16:47:04.192Z");
  EXPECT_EQ(format_date_value(std::numeric_limits<double>::quiet_NaN()), "1970-01-01T00:00:00.000Z");
}

namespace {

// The "highlight" of the one hit `source` is, under a search body; null when it has none.
json::value highlighted(std::string_view body, std::string_view source) {
  const auto fields = parse_mapping(parsed(R"({"properties": {
    "title": {"type": "text", "fields": {"keyword": {"type": "keyword", "ignore_above": 20}, "en": {"type": "text", "analyzer": "english"}}},
    "tag": {"type": "keyword", "normalizer": "lowercase"},
    "user": {"properties": {"name": {"type": "text"}}},
    "count": {"type": "long"}
  }})"));
  const fintan::server::PlainHighlighter plain;
  query::Results results;
  results.total = 1;
  results.hits = {query::Hit{.id = "a", .score = 1, .sort = {}}};
  const auto fetch = page_of([&](std::string_view, std::string_view) -> std::optional<fintan::server::Stored> {
    return fintan::server::Stored{.source = std::string(source), .seq_no = 0, .primary_term = 1, .version = 1};
  });
  const std::vector<fintan::server::SearchedIndex> parts{{.index = "idx", .search = parse_search(parsed(body), fields), .results = results}};
  const auto reply =
      fintan::server::search_reply(parts, fintan::server::merge_results(parts, 0, 10), fetch, {.engines = {{"plain", &plain}}, .fallback = "plain"}, {});
  const auto& hit = reply.at("hits").at("hits").as_array().at(0).as_object();
  return hit.contains("highlight") ? hit.at("highlight") : json::value(nullptr);
}

// The title's fragments for one query, with options; the query and the options as JSON.
json::value titled(const std::string& query, const std::string& options, const std::string& title) {
  const auto out = highlighted(R"({"query": )" + query + R"(, "highlight": {"fields": {"title": )" + options + "}}}", R"({"title": )" + title + "}");
  return out.is_null() ? out : out.at("title");
}

}  // namespace

TEST(ServerSearch, HighlightsWhatEachQueryMatches) {
  const std::string text = R"("The Quick brown fox, quick")";
  EXPECT_EQ(titled(R"({"match": {"title": "QUICK"}})", "{}", text), parsed(R"(["The <em>Quick</em> brown fox, <em>quick</em>"])"));
  EXPECT_EQ(titled(R"({"match_phrase": {"title": "quick brown"}})", "{}", text), parsed(R"(["The <em>Quick</em> <em>brown</em> fox, quick"])"));
  EXPECT_EQ(titled(R"({"match_phrase": {"title": "quick fox"}})", "{}", text), json::value(nullptr));
  EXPECT_EQ(titled(R"({"match_phrase_prefix": {"title": "brown fo"}})", "{}", text), parsed(R"(["The Quick <em>brown</em> <em>fox</em>, quick"])"));
  EXPECT_EQ(titled(R"({"prefix": {"title": "bro"}})", "{}", text), parsed(R"(["The Quick <em>brown</em> fox, quick"])"));
  EXPECT_EQ(titled(R"({"wildcard": {"title": "f?x"}})", "{}", text), parsed(R"(["The Quick brown <em>fox</em>, quick"])"));
  EXPECT_EQ(titled(R"({"regexp": {"title": "b.*n"}})", "{}", text), parsed(R"(["The Quick <em>brown</em> fox, quick"])"));
  EXPECT_EQ(titled(R"({"fuzzy": {"title": "fix"}})", "{}", text), parsed(R"(["The Quick brown <em>fox</em>, quick"])"));
  EXPECT_EQ(titled(R"({"query_string": {"query": "title:fox"}})", "{}", text), parsed(R"(["The Quick brown <em>fox</em>, quick"])"));
  EXPECT_EQ(titled(R"({"match_all": {}})", "{}", text), json::value(nullptr));
  // A filter's terms are marked and a must_not's are not.
  EXPECT_EQ(titled(R"({"bool": {"filter": [{"term": {"title": "fox"}}], "must_not": [{"term": {"title": "brown"}}]}})", "{}", text),
            parsed(R"(["The Quick brown <em>fox</em>, quick"])"));
}

TEST(ServerSearch, HighlightsTheFieldsAskedFromTheSource) {
  const std::string source = R"({"title": ["Red foxes", "none", "a fox"], "tag": "Fox", "user.name": "fox", "user": {"name": ["x", "fox y"]}, "count": 3})";
  // Each matching value; a multi-field reads its parent's values with its own analyser.
  EXPECT_EQ(highlighted(R"({"query": {"match": {"title.en": "fox"}}, "highlight": {"fields": {"title.en": {}, "title": {}}}})", source),
            parsed(R"({"title.en": ["Red <em>foxes</em>", "a <em>fox</em>"]})"));
  EXPECT_EQ(highlighted(R"({"query": {"term": {"title.keyword": "a fox"}}, "highlight": {"fields": {"title*": {}}}})", source),
            parsed(R"({"title.keyword": ["<em>a fox</em>"]})"));
  EXPECT_EQ(highlighted(R"({"query": {"match": {"user.name": "fox"}}, "highlight": {"fields": {"user.name": {}}}})", source),
            parsed(R"({"user.name": ["<em>fox</em>", "<em>fox</em> y"]})"));
  // The normalised keyword; without require_field_match, every field's terms in each field.
  EXPECT_EQ(highlighted(R"({"query": {"term": {"tag": "FOX"}}, "highlight": {"fields": [{"tag": {}}, {"title": {}}]}})", source),
            parsed(R"({"tag": ["<em>Fox</em>"]})"));
  EXPECT_EQ(highlighted(R"({"query": {"term": {"tag": "FOX"}}, "highlight": {"require_field_match": false, "fields": {"tag": {}, "title": {}}}})", source),
            parsed(R"({"tag": ["<em>Fox</em>"], "title": ["a <em>fox</em>"]})"));
  // A number, or a field the mapping lacks, gives nothing; nor does a value past ignore_above.
  EXPECT_EQ(highlighted(R"({"query": {"term": {"count": 3}}, "highlight": {"fields": {"count": {}, "absent": {}}}})", source), json::value(nullptr));
  EXPECT_EQ(highlighted(R"({"query": {"prefix": {"title.keyword": "a"}}, "highlight": {"fields": {"title.keyword": {}}}})",
                        R"({"title": "a value of more than twenty"})"),
            json::value(nullptr));
}

TEST(ServerSearch, CutsHighlightsIntoFragmentsAsThePlainHighlighterDoes) {
  const std::string text = R"("one fox two three fox four five six")";
  const std::string fox = R"({"match": {"title": "fox"}})";
  const std::string both = R"({"match": {"title": "fox four"}})";
  // Best first, the earlier first of equals; the span fragmenter leaves no short tail, the simple one cuts it.
  EXPECT_EQ(titled(fox, R"({"fragment_size": 10})", text), parsed(R"(["one <em>fox</em>", " <em>fox</em> four five six"])"));
  EXPECT_EQ(titled(both, R"({"fragment_size": 10})", text), parsed(R"([" <em>fox</em> <em>four</em> five six", "one <em>fox</em>"])"));
  EXPECT_EQ(titled(both, R"({"fragment_size": 10, "number_of_fragments": 1})", text), parsed(R"([" <em>fox</em> <em>four</em> five six"])"));
  EXPECT_EQ(titled(fox, R"({"fragment_size": 10, "fragmenter": "simple"})", text), parsed(R"(["one <em>fox</em>", " <em>fox</em> four"])"));
  EXPECT_EQ(titled(fox, R"({"fragment_size": 10, "number_of_fragments": 0})", text), parsed(R"(["one <em>fox</em> two three <em>fox</em> four five six"])"));
  // No cut falls inside a phrase.
  EXPECT_EQ(titled(R"({"match_phrase": {"title": "two three fox"}})", R"({"fragment_size": 10})", text),
            parsed(R"([" <em>two</em> <em>three</em> <em>fox</em>"])"));
  // Sizes count UTF-16 units: the clef is two.
  EXPECT_EQ(titled(fox, R"({"fragment_size": 8})", R"("\uD834\uDD1E a fox bb cc")"), parsed(R"([" <em>fox</em> bb cc"])"));
  // Values in order, or by score across them.
  const std::string many = R"(["a fox", "fox four"])";
  EXPECT_EQ(titled(both, "{}", many), parsed(R"(["a <em>fox</em>", "<em>fox</em> <em>four</em>"])"));
  EXPECT_EQ(titled(both, R"({"order": "score"})", many), parsed(R"(["<em>fox</em> <em>four</em>", "a <em>fox</em>"])"));
  // What is given when nothing matches: whole words of the first value.
  EXPECT_EQ(titled(R"({"match": {"title": "absent"}})", R"({"no_match_size": 8})", text), parsed(R"(["one fox"])"));
  EXPECT_EQ(titled(R"({"match": {"title": "absent"}})", R"({"no_match_size": 2})", text), json::value(nullptr));
  // A field's options over the body's; the text escaped and the tags not.
  EXPECT_EQ(highlighted(R"({"query": {"match": {"title": "fox"}}, "highlight": {"encoder": "html", "pre_tags": ["<x>"], "post_tags": ["</x>"],
                            "fields": {"title": {"pre_tags": "<b>", "post_tags": "</b>"}}}})",
                        R"({"title": "a <i> fox & 'x'/"})"),
            parsed(R"({"title": ["a &lt;i&gt; <b>fox</b> &amp; &#x27;x&#x27;&#x2F;"]})"));
}

TEST(ServerSearch, RefusesAHighlightItCannotGive) {
  const auto highlight = [](const std::string& options) {
    return refusal([&] { highlighted(R"({"highlight": {"fields": {"title": )" + options + "}}}", R"({"title": "a"})"); });
  };
  EXPECT_EQ(highlight(R"({"type": "plain"})"), "none");
  EXPECT_EQ(highlight(R"({"type": "unified"})"), "illegal_argument_exception");
  EXPECT_EQ(highlight(R"({"highlight_query": {"match_all": {}}})"), "illegal_argument_exception");
  EXPECT_EQ(highlight(R"({"boundary_scanner": "word"})"), "illegal_argument_exception");
  EXPECT_EQ(highlight(R"({"fragmenter": "other"})"), "illegal_argument_exception");
  EXPECT_EQ(highlight(R"({"pre_tags": ["<b>"]})"), "illegal_argument_exception");
  EXPECT_EQ(highlight(R"({"fragment_size": -1})"), "illegal_argument_exception");
  EXPECT_EQ(highlight(R"({"nonsense": 1})"), "parsing_exception");
  EXPECT_EQ(highlight("3"), "parsing_exception");
  EXPECT_EQ(refusal([] { highlighted(R"({"highlight": {"fields": {"title": {}}}})", R"({"title": ")" + std::string(1000001, 'a') + R"("})"); }),
            "illegal_argument_exception");
}

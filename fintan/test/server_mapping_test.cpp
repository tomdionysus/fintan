//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"
#include "server/mapping.h"

// Elasticsearch's mappings and sources as fintand reads them: parsed in Elasticsearch's words, refused where the
// library cannot keep what was given, written back, merged, and documents decoded under them, dynamic mapping included.

using fintan::schema::FieldType;
using fintan::schema::Time;
using fintan::schema::Value;
using fintan::server::decode_mapping;
using fintan::server::decode_source;
using fintan::server::Dynamic;
using fintan::server::encode_mapping;
using fintan::server::EsError;
using fintan::server::fields_of;
using fintan::server::MappedField;
using fintan::server::Mapping;
using fintan::server::merge;
using fintan::server::parse_date;
using fintan::server::parse_mapping;
using fintan::server::read_source;
using fintan::server::to_json;
namespace json = dannan::json;

namespace {

json::value parsed(std::string_view text) {
  auto value = json::parse(text);
  EXPECT_TRUE(value) << text;
  return value ? *value : json::value();
}

// The EsError type `run` throws, or "none".
std::string refusal(const std::function<void()>& run) {
  try {
    run();
  } catch (const EsError& error) {
    return error.type();
  }
  return "none";
}

std::vector<std::string> names_of(const Mapping& mapping) {
  std::vector<std::string> names;
  for (const auto& field : mapping.fields) names.push_back(field.name);
  return names;
}

const std::string_view kBody = R"({
  "dynamic": "strict",
  "properties": {
    "title": {"type": "text", "analyzer": "english", "fields": {"keyword": {"type": "keyword", "ignore_above": 256}}},
    "tag": {"type": "keyword", "normalizer": "lowercase", "ignore_above": 5, "store": true},
    "count": {"type": "long"},
    "at": {"type": "date"},
    "flag": {"type": "boolean"},
    "user": {"properties": {"name": {"type": "text", "analyzer": "whitespace"}}}
  }
})";

}  // namespace

TEST(ServerMapping, ParsesAMappingInItsOrder) {
  const auto mapping = parse_mapping(parsed(kBody));
  EXPECT_EQ(mapping.dynamic, Dynamic::kStrict);
  EXPECT_EQ(names_of(mapping), (std::vector<std::string>{"title", "title.keyword", "tag", "count", "at", "flag", "user.name"}));
  EXPECT_EQ(mapping.fields[1], (MappedField{"title.keyword", "keyword", "title", "", "", 256, false, true}));
  EXPECT_EQ(mapping.fields[2], (MappedField{"tag", "keyword", "", "", "lowercase", 5, true, true}));

  const auto fields = fields_of(mapping);
  ASSERT_EQ(fields.size(), 7u);
  EXPECT_EQ(fields[0].type, FieldType::kText);
  EXPECT_EQ(fields[0].analyser.stemming, fintan::analysis::Stemming::kEnglish);
  EXPECT_TRUE(fields[0].analyser.fold);
  EXPECT_EQ(fields[1].type, FieldType::kKeyword);
  EXPECT_FALSE(fields[1].fold_keyword);
  EXPECT_TRUE(fields[2].fold_keyword);
  EXPECT_TRUE(fields[2].stored);
  EXPECT_EQ(fields[3].type, FieldType::kLong);
  EXPECT_EQ(fields[4].type, FieldType::kTime);
  EXPECT_EQ(fields[5].type, FieldType::kKeyword);
  EXPECT_FALSE(fields[6].analyser.fold);
  EXPECT_NO_THROW(fintan::schema::Schema{fields});

  EXPECT_FALSE(parse_mapping(parsed(R"({"properties": {}})")).dynamic);
  EXPECT_EQ(parse_mapping(parsed(R"({"dynamic": false})")).dynamic, Dynamic::kFalse);
  EXPECT_EQ(parse_mapping(parsed(R"({"dynamic": "true"})")).dynamic, Dynamic::kTrue);
  EXPECT_EQ(names_of(parse_mapping(parsed(R"({"properties": {"a.b": {"type": "long"}, "c": {"type": "object", "properties": {"d": {"type": "date"}}}}})"))),
            (std::vector<std::string>{"a.b", "c.d"}));
}

TEST(ServerMapping, RefusesWhatTheLibraryCannotKeep) {
  for (const auto* body : {
           R"([])",
           R"({"properties": {"x": {"type": "geo_point"}}})",
           R"({"properties": {"x": {"type": "nested", "properties": {}}}})",
           R"({"properties": {"x": {"type": "text", "analyzer": "french"}}})",
           R"({"properties": {"x": {"type": "text", "search_analyzer": "english"}}})",
           R"({"properties": {"x": {"type": "text", "fielddata": true}}})",
           R"({"properties": {"x": {"type": "keyword", "normalizer": "ascii"}}})",
           R"({"properties": {"x": {"type": "keyword", "doc_values": false}}})",
           R"({"properties": {"x": {"type": "long", "index": false}}})",
           R"({"properties": {"x": {"type": "keyword", "ignore_above": -1}}})",
           R"({"properties": {"x": {"type": "date", "format": "yyyy"}}})",
           R"({"properties": {"x": {"type": 3}}})",
           R"({"properties": {"_x": {"type": "long"}}})",
           R"({"properties": {"": {"type": "long"}}})",
           R"({"properties": {"x": {"type": "text", "fields": {"k": {"type": "keyword", "fields": {}}}}}})",
           R"({"properties": {"x": {"type": "long", "properties": {}}}})",
           R"({"_meta": {}})",
           R"({"dynamic": "runtime"})",
           R"({"date_detection": false})",
       }) {
    EXPECT_EQ(refusal([&] { parse_mapping(parsed(body)); }), "mapper_parsing_exception") << body;
  }
  // Past the depth bound, by a dotted name (Dannan's parser bounds nesting below it).
  std::string deep = "o";
  for (int i = 0; i < 20; ++i) deep += ".o";
  EXPECT_EQ(refusal([&] { parse_mapping(parsed(R"({"properties": {")" + deep + R"(": {"type": "long"}}})")); }), "mapper_parsing_exception");
  // The default date formats are taken.
  EXPECT_EQ(refusal([] { parse_mapping(parsed(R"({"properties": {"x": {"type": "date", "format": "strict_date_optional_time||epoch_millis"}}})")); }), "none");
}

TEST(ServerMapping, WritesTheMappingBackAsItWasGiven) {
  const auto mapping = parse_mapping(parsed(kBody));
  const json::value expected = parsed(R"({
    "dynamic": "strict",
    "properties": {
      "at": {"type": "date"},
      "count": {"type": "long"},
      "flag": {"type": "boolean"},
      "tag": {"type": "keyword", "normalizer": "lowercase", "ignore_above": 5, "store": true},
      "title": {"type": "text", "analyzer": "english", "fields": {"keyword": {"type": "keyword", "ignore_above": 256}}},
      "user": {"properties": {"name": {"type": "text", "analyzer": "whitespace"}}}
    }
  })");
  EXPECT_EQ(json::value(to_json(mapping)), expected);
  const auto again = parse_mapping(json::value(to_json(mapping)));
  EXPECT_EQ(again.dynamic, mapping.dynamic);
  auto sorted = [](std::vector<MappedField> fields) {
    std::sort(fields.begin(), fields.end(), [](const MappedField& a, const MappedField& b) { return a.name < b.name; });
    return fields;
  };
  EXPECT_EQ(sorted(again.fields), sorted(mapping.fields));
  EXPECT_EQ(decode_mapping(encode_mapping(mapping)), mapping);  // its own order kept
  EXPECT_EQ(refusal([] { decode_mapping("not a mapping"); }), "mapper_parsing_exception");
  EXPECT_EQ(json::value(to_json(Mapping{})), parsed(R"({"properties": {}})"));
}

TEST(ServerMapping, MergesAnUpdate) {
  const auto standing = parse_mapping(parsed(kBody));
  const auto same = merge(standing, parse_mapping(parsed(R"({"properties": {"count": {"type": "long"}}})")));
  EXPECT_EQ(same, standing);

  const auto grown = merge(
      standing, parse_mapping(parsed(R"({"dynamic": false, "properties": {"z": {"type": "double"}, "user": {"properties": {"age": {"type": "integer"}}}}})")));
  EXPECT_EQ(grown.dynamic, Dynamic::kFalse);
  EXPECT_EQ(names_of(grown), (std::vector<std::string>{"title", "title.keyword", "tag", "count", "at", "flag", "user.name", "z", "user.age"}));

  for (const auto* body : {
           R"({"properties": {"count": {"type": "double"}}})",
           R"({"properties": {"tag": {"type": "keyword"}}})",
           R"({"properties": {"count": {"properties": {"x": {"type": "long"}}}}})",
           R"({"properties": {"user": {"type": "keyword"}}})",
       }) {
    EXPECT_EQ(refusal([&] { merge(standing, parse_mapping(parsed(body))); }), "illegal_argument_exception") << body;
  }
}

TEST(ServerMapping, DecodesASourceUnderItsMapping) {
  const auto mapping = parse_mapping(parsed(kBody));
  const auto decoded = decode_source(parsed(R"({
    "title": "Red Fox", "tag": ["A", "toolong", null], "count": "5", "at": "2026-12-15T01:02:03.5+01:00",
    "flag": "false", "user": {"name": "Ann"}, "user.name": "Bo"
  })"),
                                     mapping);
  EXPECT_TRUE(decoded.added.empty());
  const std::vector<std::pair<std::string, Value>> want{
      {"title", std::string("Red Fox")}, {"title.keyword", std::string("Red Fox")},
      {"tag", std::string("A")},         {"count", std::int64_t{5}},
      {"at", Time{1797292923500}},       {"flag", std::string("false")},
      {"user.name", std::string("Ann")}, {"user.name", std::string("Bo")},
  };
  EXPECT_EQ(decoded.document.values, want);

  // Values a field's type reads.
  const auto numbers = decode_source(parsed(R"({"count": [1, 2.5, "3"], "at": [0, "-1", 86400000.9], "flag": [true, ""], "title": [12, true]})"), mapping);
  const std::vector<std::pair<std::string, Value>> read{
      {"count", std::int64_t{1}},
      {"count", std::int64_t{2}},  // an integer type truncates, as Elasticsearch coerces
      {"count", std::int64_t{3}},
      {"at", Time{0}},
      {"at", Time{-1}},
      {"at", Time{86400000}},
      {"flag", std::string("true")},
      {"flag", std::string("false")},
      {"title", std::string("12")},
      {"title.keyword", std::string("12")},
      {"title", std::string("true")},
      {"title.keyword", std::string("true")},
  };
  EXPECT_EQ(numbers.document.values, read);
}

TEST(ServerMapping, DynamicMappingAddsFields) {
  Mapping mapping;  // dynamic, as by default
  const auto decoded = decode_source(
      parsed(R"({"s": "hello", "n": 3, "f": 1.5, "b": true, "d": "2026-12-15", "o": {"x": "y"}, "nil": null, "arr": [1, 2], "e": [], "s2": "2026/12/15"})"),
      mapping);
  std::vector<std::string> added;
  for (const auto& field : decoded.added) added.push_back(field.name + ":" + field.type);
  EXPECT_EQ(added, (std::vector<std::string>{"s:text", "s.keyword:keyword", "n:long", "f:float", "b:boolean", "d:date", "o.x:text", "o.x.keyword:keyword",
                                             "arr:long", "s2:text", "s2.keyword:keyword"}));
  EXPECT_EQ(decoded.added[1], (MappedField{"s.keyword", "keyword", "s", "", "", 256, false, true}));
  const std::vector<std::pair<std::string, Value>> want{
      {"s", std::string("hello")},
      {"s.keyword", std::string("hello")},
      {"n", std::int64_t{3}},
      {"f", 1.5},
      {"b", std::string("true")},
      {"d", Time{1797292800000}},
      {"o.x", std::string("y")},
      {"o.x.keyword", std::string("y")},
      {"arr", std::int64_t{1}},
      {"arr", std::int64_t{2}},
      {"s2", std::string("2026/12/15")},
      {"s2.keyword", std::string("2026/12/15")},
  };
  EXPECT_EQ(decoded.document.values, want);
  // The added fields make a mapping the next source of the same shape adds nothing to.
  const auto grown = merge(mapping, Mapping{std::nullopt, decoded.added});
  EXPECT_NO_THROW(fintan::schema::Schema{fields_of(grown)});
  EXPECT_TRUE(decode_source(parsed(R"({"s": "again", "o": {"x": "z"}})"), grown).added.empty());

  const Mapping closed{Dynamic::kFalse, {}};
  const auto ignored = decode_source(parsed(R"({"s": "hello"})"), closed);
  EXPECT_TRUE(ignored.added.empty());
  EXPECT_TRUE(ignored.document.values.empty());
  const Mapping strict{Dynamic::kStrict, {}};
  EXPECT_EQ(refusal([&] { decode_source(parsed(R"({"s": "hello"})"), strict); }), "strict_dynamic_mapping_exception");
  EXPECT_EQ(refusal([&] { decode_source(parsed(R"({"s": null})"), strict); }), "none");
}

TEST(ServerMapping, RefusesValuesItsFieldsCannotRead) {
  const auto mapping = parse_mapping(parsed(kBody));
  for (const auto* source : {
           R"([1])",
           R"("text")",
           R"({"count": "abc"})",
           R"({"count": true})",
           R"({"count": {"x": 1}})",
           R"({"flag": "maybe"})",
           R"({"flag": 1})",
           R"({"at": "not a date"})",
           R"({"at": "2026-02-30"})",
           R"({"title": {"x": "y"}})",
           R"({"user": "flat"})",
           R"({"_id": "x"})",
           R"({"": 1})",
       }) {
    EXPECT_EQ(refusal([&] { decode_source(parsed(source), mapping); }), "document_parsing_exception") << source;
  }
  std::string deep = "1";
  for (int i = 0; i < 21; ++i) deep = R"({"o": )" + deep + "}";
  EXPECT_EQ(refusal([&] { decode_source(parsed(deep), Mapping{}); }), "document_parsing_exception");
  // A keyword term past the library's bound is left out of the index, not refused.
  const auto long_tag = decode_source(parsed(R"({"title": ")" + std::string(300, 'a') + R"("})"), mapping);
  ASSERT_EQ(long_tag.document.values.size(), 1u);
  EXPECT_EQ(long_tag.document.values[0].first, "title");
}

// Elasticsearch 8.17.0's refusals of a value its field's type cannot hold, under fintand's wrapper.
TEST(ServerMapping, RefusesNumbersPastTheirTypeAsElasticsearchDoes) {
  const auto mapping = parse_mapping(parsed(R"({"properties": {
    "b": {"type": "byte"}, "s": {"type": "short"}, "i": {"type": "integer"}, "l": {"type": "long"},
    "u": {"type": "unsigned_long"}, "f": {"type": "float"}, "h": {"type": "half_float"}, "d": {"type": "double"},
    "ic": {"type": "integer", "coerce": false}, "lc": {"type": "long", "coerce": false}, "n": {"type": "date_nanos"}}})"));
  const auto reason = [&](std::string_view source) -> std::string {
    try {
      decode_source(parsed(source), mapping);
    } catch (const EsError& error) {
      return error.type() + ": " + error.what();
    }
    return "none";
  };
  const auto refused = [](std::string_view field, std::string_view type, std::string_view why) {
    return "document_parsing_exception: failed to parse field [" + std::string(field) + "] of type [" + std::string(type) + "]: " + std::string(why);
  };
  EXPECT_EQ(reason(R"({"b": 300})"), refused("b", "byte", "Value [300] is out of range for a byte"));
  EXPECT_EQ(reason(R"({"b": 300.7})"), refused("b", "byte", "Value [300] is out of range for a byte"));
  EXPECT_EQ(reason(R"({"b": "1e30"})"), refused("b", "byte", "Value [1e30] is out of range for an integer"));
  EXPECT_EQ(reason(R"({"s": 40000})"), refused("s", "short", "Value [40000] is out of range for a short"));
  EXPECT_EQ(reason(R"({"i": 2147483648})"), refused("i", "integer", "Value [2147483648] is out of range for an integer"));
  EXPECT_EQ(reason(R"({"l": 9223372036854775808})"), refused("l", "long", "Value [9223372036854775808] is out of range for a long"));
  EXPECT_EQ(reason(R"({"u": -1})"), refused("u", "unsigned_long", "Value [-1] is out of range for unsigned long."));
  EXPECT_EQ(reason(R"({"u": "-1"})"), refused("u", "unsigned_long", "Value [-1] is out of range for unsigned long"));
  EXPECT_EQ(reason(R"({"u": 1.5})"), refused("u", "unsigned_long", "Value \"1.5\" has a decimal part"));
  EXPECT_EQ(reason(R"({"ic": 1.5})"), refused("ic", "integer", "1.5 cannot be converted to Integer without data loss"));
  EXPECT_EQ(reason(R"({"lc": "2"})"), refused("lc", "long", "Long value passed as String"));
  EXPECT_EQ(reason(R"({"f": 1e39})"), refused("f", "float", "[float] supports only finite values, but got [Infinity]"));
  EXPECT_EQ(reason(R"({"h": 65520})"), refused("h", "half_float", "[half_float] supports only finite values, but got [Infinity]"));
  EXPECT_EQ(reason(R"({"n": "1969-12-31T23:59:59Z"})"),
            refused("n", "date_nanos", "date[1969-12-31T23:59:59Z] is before the epoch in 1970 and cannot be stored in nanosecond resolution"));
  EXPECT_EQ(reason(R"({"n": "2262-04-12T00:00:00Z"})"),
            refused("n", "date_nanos", "date[2262-04-12T00:00:00Z] is after 2262-04-11T23:47:16.854775807 and cannot be stored in nanosecond resolution"));

  // What each type keeps of what it takes.
  const auto taken = decode_source(parsed(R"({"b": -128, "i": "7", "l": 9223372036854775807, "u": 18446744073709551615, "f": 0.1, "h": 0.1, "d": 0.1,
                                              "ic": 3, "n": "2262-04-11T23:47:16.854Z"})"),
                                   mapping);
  const std::vector<std::pair<std::string, Value>> kept{
      {"b", std::int64_t{-128}},
      {"i", std::int64_t{7}},
      {"l", std::int64_t{9223372036854775807}},
      {"u", std::uint64_t{18446744073709551615U}},
      {"f", static_cast<double>(0.1f)},
      {"h", 0.0999755859375},  // the nearest half_float
      {"d", 0.1},
      {"ic", std::int64_t{3}},
      {"n", Time{9223372036854}},
  };
  EXPECT_EQ(taken.document.values, kept);

  // coerce is written back, read back, and may change under a merge.
  const auto round = decode_mapping(encode_mapping(mapping));
  EXPECT_EQ(round, mapping);
  const auto written = json::value(to_json(mapping));
  const auto* properties = written.as_object().if_contains("properties");
  ASSERT_NE(properties, nullptr);
  const auto* ic = properties->as_object().if_contains("ic");
  ASSERT_NE(ic, nullptr);
  EXPECT_EQ(*ic, parsed(R"({"type": "integer", "coerce": false})"));
  const auto loosened = merge(mapping, parse_mapping(parsed(R"({"properties": {"ic": {"type": "integer"}}})")));
  EXPECT_EQ(refusal([&] { decode_source(parsed(R"({"ic": 1.5})"), loosened); }), "none");
  EXPECT_EQ(refusal([&] { parse_mapping(parsed(R"({"properties": {"u": {"type": "unsigned_long", "coerce": false}}})")); }), "mapper_parsing_exception");
  EXPECT_EQ(refusal([&] { parse_mapping(parsed(R"({"properties": {"i": {"type": "integer", "coerce": "no"}}})")); }), "mapper_parsing_exception");
}

// A stored source is indexed as it was taken (B11): no range checks, a whole number truncated and, past 64 bits, at
// the nearest end of the type, and a float infinite at its precision at the type's nearest finite end, its
// multi-fields kept beside it.
TEST(ServerMapping, ReplaysNumbersPastTheirTypeWithoutRefusal) {
  const auto mapping = parse_mapping(parsed(R"({"properties": {"b": {"type": "byte"}, "l": {"type": "long"}, "u": {"type": "unsigned_long"},
    "ic": {"type": "integer", "coerce": false}, "f": {"type": "float", "fields": {"k": {"type": "keyword"}}}, "h": {"type": "half_float"}}})"));
  const auto document = read_source(R"({"b": 300, "l": 1e30, "u": -5, "ic": 1.5, "f": 1e39, "h": -65520})", mapping);
  std::vector<std::string> names;
  for (const auto& [name, value] : document.values) names.push_back(name);
  EXPECT_EQ(names, (std::vector<std::string>{"b", "l", "u", "ic", "f", "f.k", "h"}));
  const std::vector<std::pair<std::string, Value>> numbers{
      {"b", std::int64_t{300}},
      {"l", std::numeric_limits<std::int64_t>::max()},
      {"u", std::uint64_t{0}},
      {"ic", std::int64_t{1}},
      {"f", static_cast<double>(std::numeric_limits<float>::max())},
  };
  ASSERT_EQ(document.values.size(), 7u);
  EXPECT_EQ(std::vector(document.values.begin(), document.values.begin() + 5), numbers);
  EXPECT_EQ(document.values[6], (std::pair<std::string, Value>{"h", -65504.0}));
}

TEST(ServerMapping, ReadsAStoredSourceLeniently) {
  const auto mapping = parse_mapping(parsed(kBody));
  const auto document = read_source(R"({"count": "abc", "flag": true, "unmapped": 1, "_id": "x", "title": {"x": 1}})", mapping);
  const std::vector<std::pair<std::string, Value>> want{{"flag", std::string("true")}};
  EXPECT_EQ(document.values, want);
  EXPECT_TRUE(read_source("not json", mapping).values.empty());
  EXPECT_TRUE(read_source("[1, 2]", mapping).values.empty());
}

TEST(ServerMapping, ParsesStrictDateOptionalTime) {
  const std::vector<std::pair<std::string_view, std::int64_t>> good{
      {"2026", 1767225600000},
      {"2026-12", 1796083200000},
      {"2026-12-15", 1797292800000},
      {"2026-12-15T01", 1797296400000},
      {"2026-12-15T01:02", 1797296520000},
      {"2026-12-15T01:02:03Z", 1797296523000},
      {"2026-12-15T01:02:03", 1797296523000},
      {"2026-12-15T01:02:03.5+01:00", 1797292923500},
      {"2026-12-15T01:02:03.5+0100", 1797292923500},
      {"2026-12-15T02:02:03.5+01", 1797296523500},
      {"2026-12-15T01:02:03.123456789-05:30", 1797316323123},
      {"2024-02-29", 1709164800000},
      {"1969-12-31T23:59:59.999Z", -1},
      {"0001-01-01", -62135596800000},
  };
  for (const auto& [text, ms] : good) EXPECT_EQ(parse_date(text), ms) << text;
  // Rounded up, as an inclusive upper bound reads it: the month and day missing are 1, the time missing 23:59:59.999.
  const std::vector<std::pair<std::string_view, std::int64_t>> up{
      {"2026", 1767311999999},
      {"2026-12", 1796169599999},
      {"2026-12-15", 1797379199999},
      {"2026-12-15T01", 1797299999999},
      {"2026-12-15T01:02", 1797296579999},
      {"2026-12-15T01:02:03Z", 1797296523999},
      {"2026-12-15T01:02:03.5+01:00", 1797292923500},
      {"2026-12-15T02+01", 1797299999999},
  };
  for (const auto& [text, ms] : up) EXPECT_EQ(parse_date(text, true), ms) << text;
  for (const auto* text : {"", "26-12-15", "2026-13-01", "2026-00-10", "2026-02-30", "2023-02-29", "2026-12-15T24:00", "2026-12-15T01:60",
                           "2026-12-15T01:02:60", "2026-12-15T01:02:03.", "2026-12-15T01:02:03.1234567890", "2026-12-15T", "2026-12-15 01:02",
                           "2026-12-15T01:02:03+1", "2026-12-15T01:02:03Zx", "2026/12/15", "+2026-12-15", "12345"}) {
    EXPECT_FALSE(parse_date(text)) << text;
  }
}

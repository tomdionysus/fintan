//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <boost/beast/http/verb.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/test/api_node.h"
#include "fintan/test/fake_store.h"
#include "server/access.h"
#include "server/api.h"

// _search, _count and _msearch over lists and patterns of indexes, _all and no index at all, through the API: what each
// names, what the caller may see, the order and the pages across indexes, and every aggregation against one index that
// holds every document.

using dannan::http::Status;
using dannan::http::Verb;
using fintan::server::Access;
using fintan::server::ApiReply;
using fintan::server::ApiRequest;
using fintan::test::ApiNode;
using fintan::test::FakeCluster;
namespace json = dannan::json;
namespace server = fintan::server;

namespace {

using Query = std::vector<std::pair<std::string, std::string>>;

json::value parsed(std::string_view text) {
  auto value = json::parse(text);
  EXPECT_TRUE(value) << text;
  return value ? *value : json::value();
}

struct Several : testing::Test {
  FakeCluster documents, space;
  ApiNode node{documents, space, "a"};
  std::int64_t now = 0;

  ApiReply call(std::vector<std::string> segments, std::string body = "", const Query& query = {}, const Access& access = Access::everything(),
                Verb method = Verb::post) {
    ApiRequest request;
    request.method = method;
    request.segments = std::move(segments);
    for (const auto& [name, value] : query) request.query.emplace(name, value);
    request.body = std::move(body);
    request.access = access;
    // Held by the callback, so an answer given after the call returns lands in a live slot (Valgrind, 2026-12-25).
    const auto out = std::make_shared<std::optional<ApiReply>>();
    node.api.handle(request, [out](ApiReply reply) { *out = std::move(reply); });
    EXPECT_TRUE(*out);
    return std::exchange(*out, std::nullopt).value_or(ApiReply{});
  }

  void create(const std::string& index, const std::string& properties) {
    EXPECT_EQ(call({index}, R"({"mappings": {"properties": )" + properties + "}}", {}, Access::everything(), Verb::put).status, Status::ok);
  }

  void put(const std::string& index, const std::string& id, const std::string& source) {
    EXPECT_EQ(call({index, "_doc", id}, source, {}, Access::everything(), Verb::put).status, Status::created);
  }

  void commit() {
    node.indexes.tick(now);
    node.indexes.tick(now += 2000);
    node.api.tick(now);
  }

  // The hits as "index/id", in order; the error's type when refused.
  std::vector<std::string> found(const std::string& names, const std::string& body = "", const Query& query = {}, const Access& access = Access::everything()) {
    const auto reply = names.empty() ? call({"_search"}, body, query, access) : call({names, "_search"}, body, query, access);
    if (reply.status != Status::ok) return {error(reply)};
    return hits(*reply.body);
  }

  static std::vector<std::string> hits(const json::value& reply) {
    std::vector<std::string> out;
    for (const auto& hit : reply.at("hits").at("hits").as_array())
      out.push_back(std::string(hit.at("_index").as_string()) + "/" + std::string(hit.at("_id").as_string()));
    return out;
  }

  static std::string error(const ApiReply& reply) { return std::string(reply.body->at("error").at("type").as_string()); }

  // Three indexes, with the same ids in each, and one nobody but an administrator is granted.
  void three() {
    const std::string fields = R"({"n": {"type": "long"}, "t": {"type": "text"}, "tag": {"type": "keyword"}})";
    for (const auto* index : {"log-a", "log-b", "other", "secret"}) create(index, fields);
    put("log-a", "1", R"({"n": 1, "t": "fox", "tag": "x"})");
    put("log-a", "2", R"({"n": 2, "t": "dog", "tag": "y"})");
    put("log-b", "1", R"({"n": 1, "t": "fox", "tag": "y"})");
    put("log-b", "2", R"({"n": 3, "t": "fox", "tag": "y"})");
    put("other", "1", R"({"n": 1, "t": "cat", "tag": "z"})");
    put("secret", "1", R"({"n": 9, "t": "fox", "tag": "x"})");
    commit();
  }

  const Access reader{"bob", {{.indices = {"log-*", "other"}, .privileges = {server::Privilege::read}}}};
};

using Names = std::vector<std::string>;
const std::string kByN = R"({"sort": ["n"]})";

}  // namespace

TEST_F(Several, FindsTheIndexesAListAPatternAllOrNothingNames) {
  three();
  const Names logs{"log-a/1", "log-b/1", "log-a/2", "log-b/2"};
  EXPECT_EQ(found("log-a,log-b", kByN), logs);
  EXPECT_EQ(found("log-b,log-a,log-b", kByN), logs);
  EXPECT_EQ(found("log-*", kByN), logs);
  EXPECT_EQ(found("log-*,log-a", kByN), logs);
  const Names every{"log-a/1", "log-b/1", "other/1", "log-a/2", "log-b/2", "secret/1"};
  EXPECT_EQ(found("", kByN), every);
  EXPECT_EQ(found("_all", kByN), every);
  EXPECT_EQ(found("*", kByN), every);
  EXPECT_EQ(found("*,-log-*,-secret", kByN), Names{"other/1"});
  EXPECT_EQ(found("*,-log-*,log-b,-secret", kByN), (Names{"log-b/1", "other/1", "log-b/2"}));
  // Before any pattern, a name beginning with '-' is a name, and no index's.
  EXPECT_EQ(found("-log-a,log-*", kByN), Names{"invalid_index_name_exception"});
}

TEST_F(Several, APatternTellsOnlyOfTheIndexesTheCallerMayRead) {
  three();
  const Names readable{"log-a/1", "log-b/1", "other/1", "log-a/2", "log-b/2"};
  EXPECT_EQ(found("", kByN, {}, reader), readable);
  EXPECT_EQ(found("*", kByN, {}, reader), readable);
  EXPECT_EQ(found("s*", kByN, {}, reader), Names{});
  EXPECT_EQ(found("s*", kByN, {{"allow_no_indices", "false"}}, reader), Names{"index_not_found_exception"});
  EXPECT_EQ(found("log-a,secret", kByN, {}, reader), Names{"security_exception"});
  // Whether or not it stands, and whatever is asked of missing ones.
  EXPECT_EQ(found("log-a,nowhere", kByN, {{"ignore_unavailable", "true"}}, reader), Names{"security_exception"});
  EXPECT_EQ(call({"_count"}, "", {}, reader).body->at("count"), json::value(5));
}

TEST_F(Several, TakesMissingNamesAsTheOptionsSay) {
  three();
  EXPECT_EQ(found("log-a,nowhere", kByN), Names{"index_not_found_exception"});
  EXPECT_EQ(found("log-a,nowhere", kByN, {{"ignore_unavailable", "true"}}), (Names{"log-a/1", "log-a/2"}));
  EXPECT_EQ(found("nowhere", kByN, {{"ignore_unavailable", "true"}}), Names{});
  EXPECT_EQ(found("nowhere", kByN, {{"ignore_unavailable", "true"}, {"allow_no_indices", "false"}}), Names{"index_not_found_exception"});
  EXPECT_EQ(found("log-*,no*", kByN, {{"allow_no_indices", "false"}}), Names{"index_not_found_exception"});
  EXPECT_EQ(found("log-*", kByN, {{"expand_wildcards", "none"}}), Names{});
  EXPECT_EQ(found("log-*", kByN, {{"expand_wildcards", "closed"}}), Names{});
  EXPECT_EQ(found("log-a,other", kByN, {{"expand_wildcards", "none"}}), (Names{"log-a/1", "other/1", "log-a/2"}));
  EXPECT_EQ(found("log-*", kByN, {{"expand_wildcards", "open,hidden"}}).size(), 4u);
  EXPECT_EQ(found("log-*", kByN, {{"expand_wildcards", "some"}}), Names{"illegal_argument_exception"});

  // Nothing found: an empty answer of no shards, its aggregations with it, and a malformed body refused all the same.
  const auto none = call({"no*", "_search"}, R"({"aggs": {"t": {"terms": {"field": "tag"}}}})");
  EXPECT_EQ(*none.body, parsed(R"({"took": 0, "timed_out": false, "_shards": {"total": 0, "successful": 0, "skipped": 0, "failed": 0},
    "hits": {"total": {"value": 0, "relation": "eq"}, "max_score": null, "hits": []},
    "aggregations": {"t": {"doc_count_error_upper_bound": 0, "sum_other_doc_count": 0, "buckets": []}}})"));
  EXPECT_EQ(found("no*", R"({"query": {"nonsense": {}}})"), Names{"parsing_exception"});
  EXPECT_EQ(error(call({"no*", "_count"}, R"({"query": {"nonsense": {}}})")), "parsing_exception");
}

TEST_F(Several, AddsTotalsShardsAndCounts) {
  three();
  const auto reply = call({"log-*", "_search"}, R"({"query": {"match": {"t": "fox"}}, "size": 1})");
  EXPECT_EQ(reply.body->at("hits").at("total").at("value"), json::value(3));
  EXPECT_EQ(reply.body->at("_shards").at("total"), json::value(2));
  ASSERT_EQ(hits(*reply.body).size(), 1u);
  // The best score of the hits given is the greatest of all.
  EXPECT_EQ(reply.body->at("hits").at("max_score"), reply.body->at("hits").at("hits").as_array()[0].at("_score"));
  EXPECT_EQ(*call({"log-*", "_count"}, R"({"query": {"match": {"t": "fox"}}})").body,
            parsed(R"({"count": 3, "_shards": {"total": 2, "successful": 2, "skipped": 0, "failed": 0}})"));
  EXPECT_EQ(call({"_count"}).body->at("count"), json::value(6));
  EXPECT_EQ(call({"_all", "_count"}, "", {{"q", "fox"}}).body->at("count"), json::value(4));
}

TEST_F(Several, PagesNeitherSkipNorRepeatADocument) {
  create("p-a", R"({"n": {"type": "long"}})");
  create("p-b", R"({"n": {"type": "long"}})");
  create("p-c", R"({"n": {"type": "long"}})");
  // The same ids in every index, three values between them, and some with none.
  for (const std::string index : {"p-a", "p-b", "p-c"})
    for (int id = 0; id < 8; ++id) put(index, std::to_string(id), id % 4 == 3 ? "{}" : R"({"n": )" + std::to_string(id % 3) + "}");
  commit();
  for (const std::string order : {"asc", "desc"}) {
    const auto sort = R"("sort": [{"n": ")" + order + R"("}])";
    const auto all = found("p-*", "{" + sort + R"(, "size": 100})");
    ASSERT_EQ(all.size(), 24u);
    for (const int size : {1, 5, 7}) {
      Names cursor, window;
      std::string after;
      for (int page = 0; page < 40; ++page) {
        const auto reply = call({"p-*", "_search"}, "{" + sort + R"(, "size": )" + std::to_string(size) + after + "}");
        ASSERT_EQ(reply.status, Status::ok);
        const auto got = hits(*reply.body);
        if (got.empty()) break;
        cursor.insert(cursor.end(), got.begin(), got.end());
        const auto bytes = json::to_bytes(reply.body->at("hits").at("hits").as_array().back().at("sort"));
        after = R"(, "search_after": )" + std::string(bytes.begin(), bytes.end());
      }
      for (int from = 0; from < 24; from += size) {
        const auto got = found("p-*", "{" + sort + R"(, "size": )" + std::to_string(size) + R"(, "from": )" + std::to_string(from) + "}");
        window.insert(window.end(), got.begin(), got.end());
      }
      EXPECT_EQ(cursor, all) << order << " by " << size;
      EXPECT_EQ(window, all) << order << " by " << size;
    }
  }
}

TEST_F(Several, AHitsSortNamesItsIndexUnlessOneWasNamedOutright) {
  three();
  const auto sort = [&](const std::string& names) { return call({names, "_search"}, kByN).body->at("hits").at("hits").as_array().at(0).at("sort"); };
  EXPECT_EQ(sort("log-a"), parsed(R"([1, "1"])"));
  EXPECT_EQ(sort("log-a,other"), parsed(R"([1, "log-a", "1"])"));
  // A pattern that finds one index today may find two tomorrow.
  EXPECT_EQ(sort("log-a*"), parsed(R"([1, "log-a", "1"])"));
}

TEST_F(Several, ReadsTheBodyUnderEachIndexsOwnMapping) {
  create("m-a", R"({"v": {"type": "long"}, "t": {"type": "text"}})");
  create("m-b", R"({"v": {"type": "keyword"}, "t": {"type": "text", "analyzer": "english"}})");
  create("m-c", R"({"other": {"type": "long"}})");
  put("m-a", "1", R"({"v": 5, "t": "foxes"})");
  put("m-b", "1", R"({"v": "5", "t": "foxes"})");
  put("m-c", "1", R"({"other": 5})");
  commit();
  EXPECT_EQ(call({"m-*", "_count"}, R"({"query": {"term": {"v": 5}}})").body->at("count"), json::value(2));
  // Only the English index stems; each hit is highlighted as its own index reads it.
  const auto lit = call({"m-*", "_search"}, R"({"query": {"match": {"t": "fox"}}, "highlight": {"fields": {"t": {}}}})");
  ASSERT_EQ(hits(*lit.body), Names{"m-b/1"});
  EXPECT_EQ(lit.body->at("hits").at("hits").as_array()[0].at("highlight"), parsed(R"({"t": ["<em>foxes</em>"]})"));
  EXPECT_EQ(found("m-*", R"({"sort": ["v"]})"), Names{"illegal_argument_exception"});
  EXPECT_EQ(found("m-a,m-c", R"({"sort": ["v"]})"), (Names{"m-a/1", "m-c/1"}));
}

TEST_F(Several, AggregatesAsOneIndexHoldingEveryDocument) {
  const std::string fields =
      R"({"n": {"type": "long"}, "d": {"type": "double"}, "at": {"type": "date"}, "tag": {"type": "keyword"}, "ok": {"type": "boolean"}})";
  for (const auto* index : {"s-0", "s-1", "s-2", "whole"}) create(index, fields);
  create("s-empty", "{}");
  for (int i = 0; i < 60; ++i) {
    const auto text = std::to_string(i);
    // Values drawn so that the indexes hold different, overlapping and far apart ones; every quarter is exact in a double.
    const auto source = R"({"n": )" + std::to_string((i * 7) % 13 + (i % 3) * 20) + R"(, "d": )" + std::to_string(i % 11) + ".25" + R"(, "at": ")" +
                        (i % 3 == 0 ? "2024-01-0" : "2024-01-1") + std::to_string(i % 9 + 1) + R"(", "tag": ["t)" + std::to_string(i * i % 17) +
                        R"(", "every"], "ok": )" + (i % 4 == 0 ? "true" : "false") + "}";
    put("s-" + std::to_string(i % 3), text, source);
    put("whole", text, source);
  }
  commit();
  const std::string body = R"({"size": 0, "query": {"range": {"n": {"gte": 3}}}, "aggs": {
    "tags": {"terms": {"field": "tag", "size": 5}}, "oks": {"terms": {"field": "ok"}}, "numbers": {"terms": {"field": "n", "size": 1000}},
    "bars": {"histogram": {"field": "n", "interval": 4}}, "halves": {"histogram": {"field": "d", "interval": 0.5}},
    "days": {"date_histogram": {"field": "at", "fixed_interval": "1d"}}, "stats": {"stats": {"field": "d"}}, "least": {"min": {"field": "at"}},
    "most": {"max": {"field": "n"}}, "sum": {"sum": {"field": "n"}}, "mean": {"avg": {"field": "d"}}, "count": {"value_count": {"field": "d"}}}})";
  const auto one = call({"whole", "_search"}, body), several = call({"s-*", "_search"}, body);
  ASSERT_EQ(one.status, Status::ok);
  ASSERT_EQ(several.status, Status::ok) << error(several);
  EXPECT_EQ(several.body->at("hits").at("total"), one.body->at("hits").at("total"));
  for (const auto& [name, value] : one.body->at("aggregations").as_object()) EXPECT_EQ(several.body->at("aggregations").at(name), value) << name;
}

TEST_F(Several, MultiSearchesWhatEachHeaderNames) {
  three();
  const auto many = [&](const Names& path, const std::string& header, const Access& access = Access::everything()) {
    auto segments = path;
    segments.push_back("_msearch");
    const auto reply = call(std::move(segments), header + "\n" + kByN + "\n", {}, access);
    const auto& response = reply.body->at("responses").as_array().at(0);
    return response.as_object().contains("error") ? Names{std::string(response.at("error").at("type").as_string())} : hits(response);
  };
  const Names logs{"log-a/1", "log-b/1", "log-a/2", "log-b/2"};
  EXPECT_EQ(many({}, R"({"index": ["log-a", "log-b"]})"), logs);
  EXPECT_EQ(many({}, R"({"index": "log-a,log-b"})"), logs);
  EXPECT_EQ(many({}, R"({"index": "log-*"})"), logs);
  EXPECT_EQ(many({}, "{}", reader).size(), 5u);
  EXPECT_EQ(many({}, "").size(), 6u);
  EXPECT_EQ(many({"log-*"}, "{}"), logs);
  EXPECT_EQ(many({"log-*"}, R"({"index": "other"})"), Names{"other/1"});
  EXPECT_EQ(many({}, R"({"index": ["other", "nowhere"]})"), Names{"index_not_found_exception"});
  EXPECT_EQ(many({}, R"({"index": ["other", "nowhere"], "ignore_unavailable": true})"), Names{"other/1"});
  EXPECT_EQ(many({}, R"({"index": "no*"})"), Names{});
  EXPECT_EQ(many({}, R"({"index": "no*", "allow_no_indices": "false"})"), Names{"index_not_found_exception"});
  EXPECT_EQ(many({}, R"({"index": "log-*", "expand_wildcards": ["none"]})"), Names{});
  EXPECT_EQ(many({}, R"({"index": 5})"), Names{"illegal_argument_exception"});
  EXPECT_EQ(many({}, R"({"index": "secret"})", reader), Names{"security_exception"});
}

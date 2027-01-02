//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "server/shard_codec.h"

namespace fintan::test {
namespace {

using server::ShardFailure;

query::Query of(auto node) { return query::Query{std::move(node)}; }

// Every kind of query, each part away from its default.
query::Query every_query() {
  query::Bool all;
  all.must = {of(query::Term{"t", std::string("a\0b", 3), true}), of(query::Match{"m", "two words"}), of(query::Phrase{"p", "in order"})};
  all.filter = {of(query::PhrasePrefix{"pp", "begins wi", 7}), of(query::Prefix{"x", "pre", true}), of(query::Wildcard{"w", "a*?", true}),
                of(query::Regexp{"r", "a.+", true})};
  all.should = {of(query::Fuzzy{"f", "fuzy", 1, 3, false}),
                of(query::Range{"n", query::Bound{-0.1, false}, std::nullopt}),
                of(query::Range{"n", std::nullopt, query::Bound{std::numeric_limits<double>::infinity(), true}}),
                of(query::Exists{"e"}),
                of(query::Range{"l", query::Bound{std::numeric_limits<std::int64_t>::min(), true}, query::Bound{(std::int64_t{1} << 53) + 1, false}}),
                of(query::Range{"u", query::Bound{std::uint64_t{1} << 63, false}, query::Bound{std::numeric_limits<std::uint64_t>::max(), true}})};
  all.must_not = {of(query::MatchAll{}), of(query::Ids{{"1", ""}}), of(query::Bool{})};
  all.minimum_should_match = 2;
  return of(all);
}

query::Request every_request() {
  query::Request out;
  out.query = every_query();
  out.sort = {{"a", false, true}, {"", true, false}};
  out.from = 3;
  out.size = 10000;
  out.search_after = query::Cursor{
      {std::monostate{}, 0.1 + 0.2, std::string("k"), std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::uint64_t>::max()}, "last"};
  out.aggregations = {{"t", query::TermsAggregation{"k", 65536}},
                      {"h", query::HistogramAggregation{"n", 0.25}},
                      {"d", query::DateHistogramAggregation{"at", 3600000}},
                      {"s", query::StatsAggregation{"n"}}};
  out.fields = {"path", "blob"};
  return out;
}

segment::Statistics some_statistics() {
  segment::Statistics out;
  auto& field = out.fields[{"t", schema::FieldType::kKeyword}];
  field.totals = {.documents = 12, .total_length = std::uint64_t{1} << 40};
  field.frequencies = {{"a", 0}, {"ab", 3}};
  field.prefixes["a"] = {"a", "ab"};
  field.prefixes["z"] = {};
  out.fields[{"t", schema::FieldType::kText}];
  out.fields[{"w", schema::FieldType::kWildcard}].frequencies = {{"", 2}, {"abc", 1}};
  return out;
}

// The last bit of a number is carried, so two values are the same when their bytes are.
template <typename T, typename Decode>
void round(const T& value, Decode decode) {
  const auto bytes = server::encode(value);
  const auto back = decode(std::span(bytes));
  ASSERT_TRUE(back);
  EXPECT_EQ(server::encode(*back), bytes);
  // Cut short anywhere, or with a byte more, it is none.
  for (std::size_t length = 0; length < bytes.size(); ++length) EXPECT_FALSE(decode(std::span(bytes).first(length))) << length;
  auto longer = bytes;
  longer.push_back(0);
  EXPECT_FALSE(decode(std::span(longer)));
  for (const unsigned before : {1u, 2u}) {
    auto other = bytes;
    other[0] = static_cast<std::uint8_t>(before);
    EXPECT_FALSE(decode(std::span(other))) << "the version " << before << ", before a hit's fields";
  }
  // No byte changed makes it throw or run away.
  for (std::size_t at = 0; at < bytes.size(); ++at) {
    for (const unsigned to : {0u, 1u, 127u, 128u, 255u}) {
      auto changed = bytes;
      changed[at] = static_cast<std::uint8_t>(to);
      (void)decode(std::span(changed));
    }
  }
}

TEST(ServerShardCodec, CarriesWhatIsAsked) {
  const server::GatherAsk gather{.index = "mail", .incarnation = std::numeric_limits<std::uint64_t>::max(), .shards = {0, 4294967295}, .query = every_query()};
  round(gather, server::decode_gather_ask);
  const auto bytes = server::encode(gather);
  const auto back = server::decode_gather_ask(bytes);
  ASSERT_TRUE(back);
  EXPECT_EQ(back->index, gather.index);
  EXPECT_EQ(back->incarnation, gather.incarnation);
  EXPECT_EQ(back->shards, gather.shards);
  const auto* all = std::get_if<query::Bool>(&back->query.node);
  ASSERT_NE(all, nullptr);
  ASSERT_EQ(all->must.size(), 3u);
  EXPECT_EQ(std::get<query::Term>(all->must[0].node).value, std::string("a\0b", 3));
  EXPECT_TRUE(std::get<query::Term>(all->must[0].node).case_insensitive);
  ASSERT_EQ(all->filter.size(), 4u);
  EXPECT_TRUE(std::get<query::Prefix>(all->filter[1].node).case_insensitive);
  EXPECT_TRUE(std::get<query::Wildcard>(all->filter[2].node).case_insensitive);
  EXPECT_TRUE(std::get<query::Regexp>(all->filter[3].node).case_insensitive);
  ASSERT_EQ(all->should.size(), 6u);
  EXPECT_EQ(std::get<query::Fuzzy>(all->should[0].node).prefix_length, 3u);
  EXPECT_FALSE(std::get<query::Range>(all->should[1].node).lower->inclusive);
  // Whole bounds as they were given, exactly: not turned into doubles.
  const auto& longs = std::get<query::Range>(all->should[4].node);
  EXPECT_EQ(longs.lower->value, query::Number{std::numeric_limits<std::int64_t>::min()});
  EXPECT_EQ(longs.upper->value, query::Number{(std::int64_t{1} << 53) + 1});
  const auto& unsigned_longs = std::get<query::Range>(all->should[5].node);
  EXPECT_EQ(unsigned_longs.lower->value, query::Number{std::uint64_t{1} << 63});
  EXPECT_EQ(unsigned_longs.upper->value, query::Number{std::numeric_limits<std::uint64_t>::max()});
  EXPECT_EQ(all->minimum_should_match, 2u);

  const server::ShareAsk share{.index = "mail", .incarnation = 7, .shards = {{3, 9}, {4, 0}}, .statistics = some_statistics(), .request = every_request()};
  round(share, server::decode_share_ask);
  const auto sent = server::encode(share);
  const auto asked = server::decode_share_ask(sent);
  ASSERT_TRUE(asked);
  EXPECT_EQ(asked->shards, share.shards);
  EXPECT_EQ(asked->statistics, share.statistics);
  EXPECT_EQ(asked->request.from, 3u);
  ASSERT_TRUE(asked->request.search_after);
  EXPECT_EQ(asked->request.search_after->values, share.request.search_after->values);
  ASSERT_EQ(asked->request.aggregations.size(), 4u);
  EXPECT_EQ(std::get<query::DateHistogramAggregation>(asked->request.aggregations[2].kind).interval_milliseconds, 3600000);
  EXPECT_EQ(asked->request.fields, share.request.fields);
}

TEST(ServerShardCodec, CarriesWhatIsAnswered) {
  const server::GatherAnswer gathered{.value = index::Gathered{.statistics = some_statistics(), .read = {{1, 2}}, .missing = {5}}, .failure = {}, .why = ""};
  round(gathered, server::decode_gather_answer);
  const auto bytes = server::encode(gathered);
  const auto back = server::decode_gather_answer(bytes);
  ASSERT_TRUE(back && back->value);
  EXPECT_EQ(back->value->statistics, gathered.value->statistics);
  EXPECT_EQ(back->value->read, gathered.value->read);
  EXPECT_EQ(back->value->missing, gathered.value->missing);

  segment::AggregationCounts counts;
  counts.terms = {{std::monostate{}, 1}, {0.1, 2}, {std::string("k"), 3}, {(std::int64_t{1} << 53) + 1, 4}, {std::numeric_limits<std::uint64_t>::max(), 5}};
  counts.histogram = {{-2, 1}, {0.5, 4}};
  counts.stats = {.count = 2, .min = -1, .max = 0.1, .sum = -0.9, .avg = 0};
  counts.whole_sum.add(std::numeric_limits<std::uint64_t>::max());
  counts.whole_sum.add(std::numeric_limits<std::uint64_t>::max());
  server::ShareAnswer shared;
  shared.value = index::Shared{.share = {.total = 9,
                                         .hits = {{"a",
                                                   std::nextafter(1.5, 2),
                                                   {0.1, std::monostate{}, std::int64_t{-1}, std::numeric_limits<std::uint64_t>::max()},
                                                   {{std::string("src/a.cpp")}, {}, {-0.5, 2.0}}}},
                                         .counts = {counts}},
                               .missing = {2}};
  round(shared, server::decode_share_answer);
  const auto sent = server::encode(shared);
  const auto share = server::decode_share_answer(sent);
  ASSERT_TRUE(share && share->value);
  EXPECT_EQ(share->value->share.total, 9u);
  ASSERT_EQ(share->value->share.hits.size(), 1u);
  EXPECT_EQ(share->value->share.hits[0].score, std::nextafter(1.5, 2));
  EXPECT_EQ(share->value->share.hits[0].sort, shared.value->share.hits[0].sort);
  EXPECT_EQ(share->value->share.hits[0].fields, shared.value->share.hits[0].fields);
  ASSERT_EQ(share->value->share.counts.size(), 1u);
  EXPECT_EQ(share->value->share.counts[0].terms, counts.terms);
  EXPECT_EQ(share->value->share.counts[0].histogram, counts.histogram);
  EXPECT_EQ(share->value->share.counts[0].whole_sum, counts.whole_sum);  // past 64 bits
  EXPECT_EQ(share->value->missing, shared.value->missing);

  const server::ShareAnswer refused{.value = std::nullopt, .failure = ShardFailure::kRefused, .why = "a window too far"};
  round(refused, server::decode_share_answer);
  const auto failure = server::decode_share_answer(server::encode(refused));
  ASSERT_TRUE(failure);
  EXPECT_EQ(failure->failure, ShardFailure::kRefused);
  EXPECT_EQ(failure->why, "a window too far");
}

TEST(ServerShardCodec, RefusesWhatNoNodeSends) {
  // Neither a value nor a failure, and both.
  EXPECT_FALSE(server::decode_gather_answer(server::encode(server::GatherAnswer{})));
  EXPECT_FALSE(server::decode_gather_answer(server::encode(server::GatherAnswer{.value = index::Gathered{}, .failure = ShardFailure::kFailed, .why = ""})));
  // A number that is none, which no order holds.
  server::ShareAnswer shared;
  shared.value = index::Shared{.share = {.total = 1, .hits = {{"a", std::nan(""), {}}}, .counts = {}}, .missing = {}};
  EXPECT_FALSE(server::decode_share_answer(server::encode(shared)));
  // A query nested past any that is read.
  auto deep = of(query::MatchAll{});
  for (int at = 0; at < 1000; ++at) {
    query::Bool around;
    around.must.push_back(std::move(deep));
    deep = of(std::move(around));
  }
  EXPECT_FALSE(server::decode_gather_ask(server::encode(server::GatherAsk{.index = "x", .incarnation = 1, .shards = {0}, .query = std::move(deep)})));
  EXPECT_FALSE(server::decode_gather_ask({}));
}

}  // namespace
}  // namespace fintan::test

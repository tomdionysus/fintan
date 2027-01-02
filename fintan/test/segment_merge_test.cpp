//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/segment/segment.h"
#include "fintan/segment/writer.h"
#include "fintan/test/differential.h"

// Segments merged (design 4): the merge of segments, less their deleted documents, is the very segment the writer
// gives for the live documents written whole, under the newest schema; and what cannot be merged is refused.

using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;
using fintan::segment::merge;
using fintan::segment::MergeSource;
using fintan::segment::Segment;
using fintan::segment::SegmentWriter;
using fintan::test::differential::Generator;

namespace {

std::string write(const Schema& schema, const std::vector<Document>& documents) {
  SegmentWriter writer(schema);
  for (const auto& document : documents) writer.add(document);
  return writer.finish();
}

TEST(SegmentMerge, IsTheLiveDocumentsWrittenWhole) {
  const Schema schema = fintan::test::differential::schema();
  for (std::uint64_t seed = 1; seed <= 40; ++seed) {
    Generator generator(seed);
    const auto corpus = generator.corpus(60);
    // Each document goes to one of up to four segments; some also leave an older copy, deleted, in another.
    const std::size_t count = 1 + generator.below(4);
    std::vector<std::vector<Document>> parts(count);
    std::vector<std::map<std::string, bool>> dead(count);
    std::vector<Document> live;
    for (const auto& document : corpus) {
      const std::size_t home = generator.below(count);
      if (generator.chance(15) && count > 1) {
        Document older = document;
        older.version = 0;
        older.values.emplace_back("tag", std::string("old"));
        const std::size_t other = (home + 1 + generator.below(count - 1)) % count;
        parts[other].push_back(older);
        dead[other][older.id] = true;
      }
      parts[home].push_back(document);
      if (generator.chance(20))
        dead[home][document.id] = true;
      else
        live.push_back(document);
    }
    std::vector<Segment> segments;
    for (const auto& part : parts) segments.push_back(Segment::open(write(schema, part)));
    std::vector<MergeSource> sources;
    for (std::size_t s = 0; s < count; ++s) {
      std::vector<bool> deleted(segments[s].size(), false);
      for (std::uint32_t d = 0; d < segments[s].size(); ++d) deleted[d] = dead[s].contains(segments[s].id(d));
      sources.push_back({&segments[s], std::move(deleted)});
    }
    EXPECT_EQ(merge(schema, sources), write(schema, live)) << "seed " << seed;
  }
}

TEST(SegmentMerge, TakesAnEmptyBitmapAsNoneDeleted) {
  const Schema schema = fintan::test::differential::schema();
  Generator generator(7);
  const auto first = generator.corpus(10), second = generator.corpus(10);
  std::vector<Document> renamed;
  for (auto document : second) {
    document.id = "e" + document.id;
    renamed.push_back(std::move(document));
  }
  const Segment a = Segment::open(write(schema, first)), b = Segment::open(write(schema, renamed));
  std::vector<Document> all = first;
  all.insert(all.end(), renamed.begin(), renamed.end());
  EXPECT_EQ(merge(schema, {{&a, {}}, {&b, {}}}), write(schema, all));
}

TEST(SegmentMerge, OfNothingLiveIsAnEmptySegment) {
  const Schema schema = fintan::test::differential::schema();
  Generator generator(3);
  const auto corpus = generator.corpus(10);
  const Segment a = Segment::open(write(schema, corpus));
  EXPECT_EQ(merge(schema, {{&a, std::vector<bool>(a.size(), true)}}), write(schema, {}));
  EXPECT_EQ(merge(schema, {}), write(schema, {}));
}

TEST(SegmentMerge, WritesSegmentsOfAnOlderSchemaUnderTheNewest) {
  const Schema first({Field{"body", FieldType::kText, true, {}, false}, Field{"tag", FieldType::kKeyword, false, {}, false}});
  const Schema second = first.evolve({Field{"body", FieldType::kText, true, {}, false}, Field{"tag", FieldType::kKeyword, false, {}, false},
                                      Field{"when", FieldType::kTime, false, {}, false}});
  ASSERT_EQ(second.version(), 2u);
  const std::vector<Document> old = {{"a", 1, {{"body", std::string("red fox")}, {"tag", std::string("x")}}}, {"c", 1, {{"body", std::string("")}}}};
  const std::vector<Document> recent = {{"b", 2, {{"body", std::string("blue dog")}, {"when", Time{5}}}}};
  const Segment a = Segment::open(write(first, old)), b = Segment::open(write(second, recent));
  std::vector<Document> all = old;
  all.push_back(recent[0]);
  EXPECT_EQ(merge(second, {{&a, {}}, {&b, {}}}), write(second, all));
}

TEST(SegmentMerge, KeepsTimesExactPastADoublesPrecision) {
  const Schema schema({Field{"when", FieldType::kTime, false, {}, false}});
  constexpr std::int64_t kLate = std::numeric_limits<std::int64_t>::max() - 1, kEarly = std::numeric_limits<std::int64_t>::min() + 3;
  const std::vector<Document> documents = {{"a", 1, {{"when", Time{kLate}}, {"when", Time{kEarly}}, {"when", Time{(std::int64_t{1} << 53) + 1}}}}};
  const Segment a = Segment::open(write(schema, documents));
  EXPECT_EQ(merge(schema, {{&a, {}}}), write(schema, documents));
}

TEST(SegmentMerge, KeepsLongsAndUnsignedLongsExactAtTheEndsOfTheirTypes) {
  // Two segments, each document with several values at the ends of each type and past 2^53, merged into one with a
  // deletion between: the same bytes as the live documents written at once.
  const Schema schema({Field{"n", FieldType::kLong, false, {}, false}, Field{"u", FieldType::kUnsignedLong, false, {}, false}});
  constexpr std::int64_t kLongMin = std::numeric_limits<std::int64_t>::min(), kLongMax = std::numeric_limits<std::int64_t>::max();
  constexpr std::uint64_t kUnsignedMax = std::numeric_limits<std::uint64_t>::max();
  const std::vector<Document> first = {
      {"a", 1, {{"n", kLongMax}, {"n", kLongMin}, {"n", (std::int64_t{1} << 53) + 1}, {"u", kUnsignedMax}, {"u", std::uint64_t{0}}}},
      {"c", 1, {{"n", std::int64_t{-1}}}}};
  const std::vector<Document> second = {
      {"b", 1, {{"u", std::uint64_t{1} << 63}, {"u", (std::uint64_t{1} << 63) - 1}, {"u", kUnsignedMax - 1}, {"n", kLongMin + 1}, {"n", kLongMax - 1}}},
      {"d", 1, {{"u", (std::uint64_t{1} << 53) + 1}}}};
  const Segment a = Segment::open(write(schema, first)), b = Segment::open(write(schema, second));
  EXPECT_EQ(merge(schema, {{&a, {false, true}}, {&b, {}}}), write(schema, {first[0], second[0], second[1]}));
}

TEST(SegmentMerge, RefusesWhatCannotBeMerged) {
  const Schema first({Field{"body", FieldType::kText, false, {}, false}});
  const Schema second = first.evolve({Field{"body", FieldType::kText, false, {}, false}, Field{"tag", FieldType::kKeyword, false, {}, false}});
  const Schema other({Field{"body", FieldType::kKeyword, false, {}, false}});
  const Segment a = Segment::open(write(first, {{"a", 1, {{"body", std::string("red")}}}}));
  const Segment again = Segment::open(write(first, {{"a", 2, {{"body", std::string("blue")}}}}));
  const Segment later = Segment::open(write(second, {{"b", 1, {{"tag", std::string("x")}}}}));
  const Segment differs = Segment::open(write(other, {{"c", 1, {{"body", std::string("x")}}}}));
  EXPECT_THROW(merge(first, {{&a, {}}, {&again, {}}}), std::invalid_argument);  // a live id twice
  EXPECT_NO_THROW(merge(first, {{&a, {true}}, {&again, {}}}));                  // once deleted, it is not
  EXPECT_THROW(merge(first, {{&a, {false, false}}}), std::invalid_argument);    // a bitmap of another size
  EXPECT_THROW(merge(first, {{&later, {}}}), std::invalid_argument);            // a later schema's segment
  EXPECT_THROW(merge(first, {{&differs, {}}}), std::invalid_argument);          // a field defined otherwise
  EXPECT_THROW(merge(first, {{nullptr, {}}}), std::invalid_argument);           // no segment
}

}  // namespace

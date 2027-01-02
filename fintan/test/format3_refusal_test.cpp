//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "data/store_0_1_0.h"
#include "fintan/index/indexes.h"
#include "fintan/index/manifest.h"
#include "fintan/index/record.h"
#include "fintan/schema/codec.h"
#include "fintan/segment/encoding.h"
#include "fintan/segment/segment.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_source.h"
#include "fintan/test/fake_store.h"

// Format 3 refuses what 0.1.0 wrote (the format 3 design, section 6): each kind of file, by name, with the format it
// found, the release that wrote it and what to do; and the refusal leaves the store as it was, starting no rebuild. The
// store is the tagged 0.1.0's own (data/store_0_1_0.h, written by data/make_store_0_1_0.cpp against that build).

using fintan::index::Indexes;
using fintan::segment::FormatError;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
using fintan::test::FakeRegister;
using fintan::test::FakeSource;
namespace old = fintan::test::store_0_1_0;
namespace query = fintan::query;

namespace {

fintan::test::InlineBackground at_once;

void hold_old_store(FakeCluster& cluster) {
  std::vector<std::pair<std::string, FakeRegister>> registers;
  for (const auto& held : old::kRegisters) registers.emplace_back(held.key, FakeRegister{held.value, held.refs});
  cluster.hold(old::kObjects, registers);
}

std::string object(const std::string& id) {
  for (const auto& [held, bytes] : old::kObjects)
    if (held == id) return bytes;
  ADD_FAILURE() << "the fixture holds no object " << id;
  return {};
}

std::string register_value(const std::string& key) {
  for (const auto& held : old::kRegisters)
    if (held.key == key) return held.value;
  ADD_FAILURE() << "the fixture holds no register " << key;
  return {};
}

std::string refusal(std::string_view kind, int format) {
  return std::string(kind) + " of format " + std::to_string(format) +
         ", written by Fintan 0.1.0, is not read by this release; rebuild the index from its source";
}

// Runs `read`, which must throw FormatError naming the refusal.
template <typename Read>
void expect_refused(Read read, const std::string& expected) {
  try {
    read();
    ADD_FAILURE() << "read, where it should refuse with: " << expected;
  } catch (const FormatError& error) {
    EXPECT_NE(std::string(error.what()).find(expected), std::string::npos) << error.what();
  }
}

// The store whole: every object, and every register with the objects it names.
std::map<std::string, std::string> whole(const FakeCluster& cluster) {
  std::map<std::string, std::string> out;
  for (const auto& [id, bytes] : cluster.objects()) out["object " + id] = bytes;
  for (const auto& [key, held] : cluster.registers()) {
    std::string value = held.value;
    for (const auto& ref : held.refs) value += "\n" + ref;
    out["register " + key] = value;
  }
  return out;
}

// The host's source as it stood when 0.1.0 wrote the fixture (make_store_0_1_0.cpp), and one change past the manifest's
// cursor, so a writer that got past the refusal would have something to write.
void old_history(FakeSource& source) {
  for (const auto* id : {"a", "b", "c", "e", "f"}) source.put("old", id);
  source.remove("old", "a", 2);
  source.changes["old"].push_back(fintan::index::Change{"d", 1, fintan::schema::Document{"d", 1, {{"tag", std::string(300, 'x')}}}});
  source.put("old", "g");
}

query::Request everything() {
  query::Request request;
  request.query.node = query::Bool{};
  request.size = 100;
  return request;
}

}  // namespace

TEST(Format3Refusal, RefusesASegmentOfFormat1) {
  expect_refused([] { fintan::segment::Segment::open(object(old::kFormat1Segment)); }, refusal("segment", 1));
}

TEST(Format3Refusal, RefusesASegmentOfFormat2) {
  expect_refused([] { fintan::segment::Segment::open(object(old::kFormat2Segment)); }, refusal("segment", 2));
}

TEST(Format3Refusal, RefusesDeletedDocumentsOfFormat1) {
  expect_refused([] { fintan::index::decode_deletes(object(old::kDeletes), old::kDeletesDocuments); }, refusal("deleted documents", 1));
}

TEST(Format3Refusal, RefusesAManifestOfFormat1) {
  expect_refused([] { fintan::index::decode(register_value(old::kManifestKey)); }, refusal("manifest", 1));
}

TEST(Format3Refusal, RefusesAnIndexRecordOfFormat1) {
  expect_refused([] { fintan::index::decode_record(register_value(old::kRecordKey)); }, refusal("index record", 1));
}

TEST(Format3Refusal, RefusesASchemaOfFormat1) {
  expect_refused([] { fintan::schema::decode(old::kSchema); }, refusal("schema", 1));
}

// The refusal changes nothing: a search fails visibly, the writer's ticks neither catch up nor start a rebuild (either
// would ask the source), and every object and register is as 0.1.0 left it, none added, though the source holds a
// change past the manifest's cursor for a writer that got past the refusal to write.
TEST(Format3Refusal, LeavesTheOldStoreAsItWas) {
  FakeCluster cluster;
  hold_old_store(cluster);
  const auto before = whole(cluster);
  ASSERT_EQ(before.size(), old::kObjects.size() + old::kRegisters.size());
  FakeSource source;
  old_history(source);
  FakeNode node(cluster, "n1");
  Indexes indexes(node, node, node, at_once, source);
  expect_refused([&] { indexes.search("old", everything()); }, "written by Fintan 0.1.0");
  for (int turn = 0; turn < 10; ++turn) {
    indexes.changed("old");
    indexes.tick(turn * 10000);
  }
  expect_refused([&] { indexes.search("old", everything()); }, "written by Fintan 0.1.0");
  EXPECT_TRUE(source.asked.empty()) << "the source was asked, as a rebuild asks it";
  EXPECT_EQ(whole(cluster), before);
}

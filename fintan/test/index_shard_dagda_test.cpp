//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dagda/test/fixtures/cluster.h"
#include "fintan/index/manifest.h"
#include "fintan/index/shard.h"
#include "fintan/reference/reference_index.h"
#include "fintan/store/dagda_store.h"
#include "fintan/test/differential.h"
#include "fintan/test/fake_background.h"

// One shard over Dagda on three in-process nodes (design 4): a writer losing its lease in the middle of a flush, a stale
// writer's register coming back, and a node rejoining with old manifests. Each reader answers as the reference index.

using fintan::index::LostLease;
using fintan::index::ShardName;
using fintan::index::ShardReader;
using fintan::index::ShardWriter;
using fintan::index::WriterLease;
namespace query = fintan::query;
namespace store = fintan::store;

namespace {

// The background that runs a merge at once, within the call that starts it.
fintan::test::InlineBackground at_once;

using namespace fintan::test::differential;

constexpr auto kDeadline = std::chrono::milliseconds(10000);
constexpr auto kSettle = std::chrono::seconds(30);
constexpr std::size_t kExtent = 16u << 20;
constexpr auto kAbsence = std::chrono::milliseconds(500);  // the lease's own window, far under the node's ten minutes
const ShardName kShard{"mail", 0};
const std::string kLease = "fintan/mail/0";

dagda::heads::SpaceId open_space(dagda::test::ClusterNode& node) {
  const auto opened = node.api().registers().open("fintan/registers", dagda::Context::Registers::defaults(), kDeadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  return opened.space;
}

// Objects that call `before_put` once, ahead of the next put: the moment inside a flush, after a writer's checks and before its
// commit, where its lease can be lost.
class Interrupted final : public store::Objects {
 public:
  explicit Interrupted(store::Objects& inner) : _inner(inner) {}
  std::string put(std::string_view bytes) override {
    if (auto once = std::exchange(before_put, nullptr)) once();
    return _inner.put(bytes);
  }
  std::optional<std::string> get(std::string_view id) override { return _inner.get(id); }
  std::size_t max_bytes() const override { return _inner.max_bytes(); }
  std::function<void()> before_put;

 private:
  store::Objects& _inner;
};

// The ports on one node.
struct On {
  explicit On(dagda::test::ClusterNode& node)
      : objects(node.api(), kDeadline, kExtent, node.context().time().executor()),
        registers(node.api(), open_space(node), kDeadline, node.context().time().executor()),
        leases(node.api(), "fintan", kDeadline, kAbsence) {}
  store::DagdaObjects objects;
  store::DagdaRegisters registers;
  store::DagdaLeases leases;

  ShardWriter writer(const WriterLease& lease) { return ShardWriter(objects, registers, leases, at_once, kLease, lease, schema(), kShard, {}); }
  std::vector<std::string> keys() {
    std::vector<std::string> out;
    for (const auto& [key, value] : registers.list(fintan::index::shard_prefix(kShard.index, kShard.shard))) out.push_back(key);
    return out;
  }
};

// Whether the reader comes to the cursor within the settling time, refreshing as the node's view moves.
bool reaches(ShardReader& reader, const std::string& cursor) {
  return dagda::test::wait_until(
      [&] {
        try {
          reader.refresh();
        } catch (const store::Unavailable&) {
          return false;
        }
        return reader.cursor() == cursor;
      },
      kSettle);
}

Searcher reader_of(ShardReader& reader) {
  return [&reader](const query::Request& request) { return reader.search(request); };
}

struct Three {
  dagda::test::Cluster cluster;
  Three() {
    for (const auto* name : {"a", "b", "c"}) cluster.add(name);
    cluster.start_all();
  }
};

}  // namespace

// The writer on a loses its lease to b after its checks and before its commit: it commits nothing, and b resumes from
// the last manifest committed.
TEST(ShardDagda, AWriterLosingItsLeaseMidFlushCommitsNothing) {
  Three three;
  ASSERT_TRUE(three.cluster.converged());
  On a(three.cluster[0]), b(three.cluster[1]), c(three.cluster[2]);
  Generator generate(701);
  const auto documents = generate.corpus(20);

  const auto lease = a.leases.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  Interrupted objects(a.objects);
  ShardWriter old(objects, a.registers, a.leases, at_once, kLease, *lease, schema(), kShard, {});
  for (std::size_t d = 0; d < documents.size() / 2; ++d) old.put(documents[d], 0);
  old.flush("half");

  std::optional<WriterLease> successor;
  objects.before_put = [&] {
    ASSERT_TRUE(dagda::test::wait_until([&] { return three.cluster[1].api().leases().read("fintan", kLease).has_value(); }, kSettle));
    const auto taken = three.cluster[1].api().leases().take_over("fintan", kLease, kDeadline);
    ASSERT_EQ(std::string(dagda::lease::outcome_name(taken.outcome)), "taken") << taken.why;
    ASSERT_TRUE(taken.lease);
    successor = store::to_writer_lease(*taken.lease);
    // As a sees it before it commits.
    ASSERT_TRUE(dagda::test::wait_until([&] { return !a.leases.stands(kLease, *lease); }, kSettle));
  };
  for (std::size_t d = documents.size() / 2; d < documents.size(); ++d) old.put(documents[d], 1);
  EXPECT_THROW(old.flush("lost"), LostLease);
  ASSERT_TRUE(successor);
  EXPECT_EQ(old.pending(), documents.size() - documents.size() / 2);

  auto next = b.writer(*successor);
  EXPECT_EQ(next.manifest().cursor, "half");
  ReferenceIndex reference(schema());
  for (const auto& document : documents) {
    reference.put(document);
    next.put(document, 2);
  }
  next.flush("all");

  ShardReader reader(c.objects, c.registers, kShard);
  ASSERT_TRUE(reaches(reader, "all"));
  EXPECT_EQ(reader.generation(), 2u);
  Tally tally;
  for (int r = 0; r < 40; ++r) differ(tally, reference, reader_of(reader), generate.request(false), false, "request " + std::to_string(r));
  EXPECT_GT(tally.hits, 0);
}

// A stale writer's register comes back on a after b's commit: readers keep to b's manifest, and b's next flush removes it.
TEST(ShardDagda, AStaleWritersRegisterIsIgnoredThenRemoved) {
  Three three;
  ASSERT_TRUE(three.cluster.converged());
  On a(three.cluster[0]), b(three.cluster[1]), c(three.cluster[2]);
  Generator generate(702);
  const auto documents = generate.corpus(10);

  const auto lease = a.leases.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto old = a.writer(*lease);
  old.put(documents[0], 0);
  old.flush("old");
  const auto key = fintan::index::register_key(kShard.index, kShard.shard, *lease);
  const auto stale = a.registers.read(key);
  ASSERT_TRUE(stale);

  ASSERT_TRUE(dagda::test::wait_until([&] { return three.cluster[1].api().leases().read("fintan", kLease).has_value(); }, kSettle));
  const auto taken = three.cluster[1].api().leases().take_over("fintan", kLease, kDeadline);
  ASSERT_EQ(std::string(dagda::lease::outcome_name(taken.outcome)), "taken") << taken.why;
  ASSERT_TRUE(taken.lease);
  auto next = b.writer(store::to_writer_lease(*taken.lease));
  next.put(documents[1], 0);
  next.flush("new");

  // The old writer, once a sees the takeover, commits nothing.
  ASSERT_TRUE(dagda::test::wait_until([&] { return !a.leases.stands(kLease, *lease); }, kSettle));
  old.put(documents[2], 1);
  EXPECT_THROW(old.flush("late"), LostLease);

  // Its register comes back, as a late put would bring it.
  a.registers.commit({store::RegisterOp::put(key, *stale, fintan::index::refs(fintan::index::decode(*stale)))});
  ASSERT_TRUE(dagda::test::wait_until([&] { return c.keys().size() == 2; }, kSettle));
  ShardReader reader(c.objects, c.registers, kShard);
  ASSERT_TRUE(reaches(reader, "new"));
  EXPECT_EQ(reader.generation(), 2u);

  next.flush("again");
  EXPECT_TRUE(dagda::test::wait_until([&] { return c.keys().size() == 1; }, kSettle));
}

// c is stopped while the shard moves on, then rejoins holding only old manifests: its reader comes to the newest.
TEST(ShardDagda, ANodeRejoiningWithOldManifestsComesToTheNewest) {
  Three three;
  ASSERT_TRUE(three.cluster.converged());
  On a(three.cluster[0]);
  Generator generate(703);
  const auto documents = generate.corpus(30);
  const auto lease = a.leases.acquire(kLease).mine;
  ASSERT_TRUE(lease);
  auto writer = a.writer(*lease);
  ReferenceIndex reference(schema());
  for (std::size_t d = 0; d < 10; ++d) {
    reference.put(documents[d]);
    writer.put(documents[d], 0);
  }
  writer.flush("first");
  {
    On c(three.cluster[2]);
    ShardReader reader(c.objects, c.registers, kShard);
    ASSERT_TRUE(reaches(reader, "first"));
  }

  three.cluster[2].stop();
  // As Dagda's own rejoin tests do: the others see c gone before the shard moves on.
  ASSERT_TRUE(three.cluster.dead_to(three.cluster[0], three.cluster[2].id()));
  ASSERT_TRUE(three.cluster.dead_to(three.cluster[1], three.cluster[2].id()));
  for (std::size_t d = 10; d < documents.size(); ++d) {
    reference.put(documents[d]);
    writer.put(documents[d], 0);
    if (d == (10 + documents.size()) / 2) writer.flush("middle");
  }
  writer.flush("end");

  three.cluster[2].start();
  ASSERT_TRUE(three.cluster.converged());
  On c(three.cluster[2]);
  ShardReader reader(c.objects, c.registers, kShard);
  const auto heads_of = [&](std::size_t n) {
    auto& node = three.cluster[n];
    const auto space = node.api().heads().id_of("fintan/registers");
    const auto held = node.api().heads().heads(space);
    std::string out = std::string(node.name()) + " preferred " + std::to_string(held.report.preferred.generation) + " usable";
    for (const auto& head : held.report.usable) out += " " + std::to_string(head.generation);
    return out + "; ";
  };
  ASSERT_TRUE(reaches(reader, "end")) << "at " << reader.cursor() << ", " << c.keys().size() << " registers on c, " << a.keys().size() << " on a; "
                                      << heads_of(0) << heads_of(1) << heads_of(2);
  EXPECT_EQ(reader.generation(), 3u);
  Tally tally;
  for (int r = 0; r < 40; ++r) differ(tally, reference, reader_of(reader), generate.request(true), true, "request " + std::to_string(r));
  EXPECT_GT(tally.hits, 0);
}

// a's node stops while it holds the shard's lease: once the others see it gone, b takes the lease after the lease's own
// short window, not the node's ten minutes, and resumes from a's last manifest.
TEST(ShardDagda, ALostWritersLeaseIsTakenAfterItsOwnWindow) {
  Three three;
  ASSERT_TRUE(three.cluster.converged());
  Generator generate(704);
  const auto documents = generate.corpus(10);
  {
    On a(three.cluster[0]);
    const auto lease = a.leases.acquire(kLease).mine;
    ASSERT_TRUE(lease);
    auto writer = a.writer(*lease);
    for (const auto& document : documents) writer.put(document, 0);
    writer.flush("a");
  }
  On b(three.cluster[1]);
  ShardReader reader(b.objects, b.registers, kShard);
  ASSERT_TRUE(reaches(reader, "a"));            // b has a's manifest before a goes
  EXPECT_FALSE(b.leases.acquire(kLease).mine);  // a holds it
  three.cluster[0].stop();
  ASSERT_TRUE(three.cluster.dead_to(three.cluster[1], three.cluster[0].id()));
  std::optional<WriterLease> taken;
  ASSERT_TRUE(dagda::test::wait_until([&] { return (taken = b.leases.acquire(kLease).mine).has_value(); }, std::chrono::seconds(20)));
  EXPECT_EQ(b.writer(*taken).manifest().cursor, "a");
}

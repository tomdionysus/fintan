//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>

#include "dagda/test/fixtures/cluster.h"
#include "fintan/store/dagda_store.h"
#include "fintan/test/store_contract.h"

// Dagda's adapter meets the ports' contract on an in-process Dagda node, and maps what Dagda refuses as the ports say.

namespace fintan::test {
namespace {

constexpr auto kDeadline = std::chrono::milliseconds(10000);
constexpr std::size_t kExtent = 16u << 20;

dagda::heads::SpaceId open_space(dagda::test::ClusterNode& node, const std::string& name) {
  const auto opened = node.api().registers().open(name, dagda::Context::Registers::defaults(), kDeadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  return opened.space;
}

const auto settle = [](const std::function<bool()>& done) { dagda::test::wait_until(done); };

// Three nodes, as a cluster runs.
TEST(StoreDagda, MeetsTheContract) {
  dagda::test::Cluster cluster;
  auto& a = cluster.add("a");
  cluster.add("b");
  cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  store::DagdaObjects objects(a.api(), kDeadline, kExtent, a.context().time().executor());
  check_objects(objects);
  // Every node asked and none holds it: not found, where one node alone could not say.
  EXPECT_EQ(objects.get(std::string(64, '0')), std::nullopt);
  store::DagdaRegisters registers(a.api(), open_space(a, "fintan/test"), kDeadline, a.context().time().executor());
  check_registers(registers, "i/0/", settle);
  store::DagdaLeases leases(a.api(), "fintan", kDeadline);
  check_leases(leases, "fintan/i/0");
}

// A put is taken at `persisted`: with two of the three members stopped the one disk left takes it, and put and put_many
// answer that it is written; Dagda pays the copies owed once the others are back. Who is up decides it, never a clock: the
// stopped members are known gone before the put, and its deadline is an hour, one no run reaches.
TEST(StoreDagda, APutIsTakenOnTheOneDiskLeft) {
  dagda::test::Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  auto& c = cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  store::DagdaObjects objects(a.api(), std::chrono::hours(1), kExtent, a.context().time().executor());

  b.stop();
  c.stop();
  ASSERT_TRUE(cluster.converged());
  const auto id = objects.put("alone");
  EXPECT_EQ(objects.get(id), "alone");
  for (const auto& put : objects.put_many({"alone, one", "alone, two"})) EXPECT_FALSE(put.failed) << put.id;
}

// A put no disk can take is not written: the one member up holds no disk, so put throws Unavailable and put_many fails
// each item, as the port says.
TEST(StoreDagda, APutNoDiskCanTakeIsUnavailable) {
  dagda::test::Cluster cluster;
  dagda::test::ClusterNodeOptions no_disk;
  no_disk.hosts_extents = false;
  auto& a = cluster.add("a", no_disk);
  auto& b = cluster.add("b");
  auto& c = cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  store::DagdaObjects objects(a.api(), std::chrono::hours(1), kExtent, a.context().time().executor());

  b.stop();
  c.stop();
  ASSERT_TRUE(cluster.converged());
  EXPECT_THROW(objects.put("nowhere"), store::Unavailable);
  const auto many = objects.put_many({"nowhere, one", "nowhere, two"});
  ASSERT_EQ(many.size(), 2u);
  for (const auto& put : many) EXPECT_TRUE(put.failed);
}

TEST(StoreDagda, RefusesWhatIsNotItsToTake) {
  dagda::test::Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  store::DagdaObjects objects(a.api(), kDeadline, 4, a.context().time().executor());
  EXPECT_THROW(objects.put("12345"), std::invalid_argument);
  const auto puts = objects.put_many({"12345"});
  ASSERT_EQ(puts.size(), 1u);
  EXPECT_THROW(std::rethrow_exception(puts[0].failed), std::invalid_argument);
  EXPECT_EQ(objects.get("not an id"), std::nullopt);

  store::DagdaRegisters registers(a.api(), open_space(a, "fintan/test"), kDeadline, a.context().time().executor());
  EXPECT_THROW(registers.commit({store::RegisterOp::put("k", "v", {"not an id"})}), std::invalid_argument);
  EXPECT_EQ(registers.read("k"), std::nullopt);

  // A lease whose holder is no node id never stands, and releasing it does nothing.
  store::DagdaLeases leases(a.api(), "fintan", kDeadline);
  const auto mine = leases.acquire("fintan/i/1").mine;
  ASSERT_TRUE(mine);
  auto stranger = *mine;
  stranger.holder = "someone";
  EXPECT_FALSE(leases.stands("fintan/i/1", stranger));
  leases.release("fintan/i/1", stranger);
  EXPECT_TRUE(leases.stands("fintan/i/1", *mine));
}

TEST(StoreDagda, ALeaseConvertsBothWays) {
  dagda::lease::Lease lease;
  lease.holder.bytes.fill(7);
  lease.epoch = 3;
  lease.since_unix_ms = 1765000000000;
  const auto writer = store::to_writer_lease(lease);
  EXPECT_EQ(writer.holder, std::string(lease.holder.bytes.size(), '\x07'));
  EXPECT_EQ(writer.epoch, 3u);
  EXPECT_EQ(writer.since_unix_ms, 1765000000000);
  EXPECT_EQ(store::to_dagda_lease(writer), lease);
  auto other = writer;
  other.holder = "short";
  EXPECT_EQ(store::to_dagda_lease(other), std::nullopt);
}

}  // namespace
}  // namespace fintan::test

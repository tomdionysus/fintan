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

// Three nodes, so a write meets Dagda's default acknowledgement level.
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

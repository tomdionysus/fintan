//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>

#include "fintan/test/fake_store.h"
#include "server/cluster_uuid.h"

using fintan::server::cluster_uuid;
using fintan::server::kClusterLease;
using fintan::server::kClusterRegister;
using fintan::server::uuid_from;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;

TEST(ServerClusterUuid, TheFirstNodeMakesItAndLetsTheLeaseGo) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  int made = 0;
  const auto uuid = cluster_uuid(a, a, [&] {
    ++made;
    return std::string("first");
  });
  EXPECT_EQ(uuid, "first");
  EXPECT_EQ(made, 1);
  EXPECT_EQ(a.read(kClusterRegister), "first");
  EXPECT_TRUE(b.acquire(kClusterLease).mine);  // let go
}

TEST(ServerClusterUuid, EveryOtherNodeReadsIt) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  ASSERT_EQ(cluster_uuid(a, a, [] { return std::string("first"); }), "first");
  int made = 0;
  const auto uuid = cluster_uuid(b, b, [&] {
    ++made;
    return std::string("second");
  });
  EXPECT_EQ(uuid, "first");
  EXPECT_EQ(made, 0);
  EXPECT_EQ(cluster_uuid(a, a, [] { return std::string("third"); }), "first");  // and again, alike
}

TEST(ServerClusterUuid, NoneWhileAnotherNodeMakesIt) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  ASSERT_TRUE(b.acquire(kClusterLease).mine);
  int made = 0;
  EXPECT_EQ(cluster_uuid(a, a,
                         [&] {
                           ++made;
                           return std::string("first");
                         }),
            std::nullopt);
  EXPECT_EQ(made, 0);
  EXPECT_FALSE(a.read(kClusterRegister));
}

TEST(ServerClusterUuid, IsMadeAsElasticsearchMakesOne) {
  std::array<std::uint8_t, 16> ones{};
  ones.fill(0xff);
  EXPECT_EQ(uuid_from(ones), "________T_-__________w");
  std::array<std::uint8_t, 16> counted{};
  for (std::uint8_t at = 0; at < 16; ++at) counted[at] = at;
  EXPECT_EQ(uuid_from(counted), "AAECAwQFRgeICQoLDA0ODw");
}

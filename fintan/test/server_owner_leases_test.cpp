//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>

#include "fintan/test/fake_store.h"
#include "server/owner_leases.h"

using fintan::server::OwnerLeases;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;

TEST(ServerOwnerLeases, EveryNameOfAnIndexIsItsOwnersLease) {
  FakeCluster cluster;
  FakeNode a(cluster, "a");
  OwnerLeases leases(a);
  const auto record = leases.acquire("fintan/mail").mine;
  ASSERT_TRUE(record);
  EXPECT_EQ(record->holder, "a");
  EXPECT_EQ(leases.acquire("fintan/mail/0").mine, record);
  EXPECT_EQ(leases.acquire("fintan/mail/17").mine, record);
  EXPECT_EQ(a.acquire("mail").mine, record);  // the owner's lease, named by the index alone
  EXPECT_NE(leases.acquire("fintan/news").mine, record);
}

TEST(ServerOwnerLeases, AnIndexOwnedElsewhereIsNotTaken) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  const auto owner = a.acquire("mail").mine;
  ASSERT_TRUE(owner);
  OwnerLeases on_b(b);
  EXPECT_FALSE(on_b.acquire("fintan/mail").mine);
  EXPECT_FALSE(on_b.acquire("fintan/mail/3").mine);
  EXPECT_TRUE(on_b.stands("fintan/mail/3", *owner));  // standing is the owner's, wherever it is asked
}

TEST(ServerOwnerLeases, StandingIsTheOwnersAndReleaseLeavesItHeld) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  OwnerLeases leases(a);
  const auto mine = leases.acquire("fintan/mail/2").mine;
  ASSERT_TRUE(mine);
  EXPECT_TRUE(leases.stands("fintan/mail/2", *mine));
  EXPECT_TRUE(leases.stands("fintan/mail", *mine));

  // The library lets a writer go when it idles; the owner's lease is not the library's to let go.
  leases.release("fintan/mail/2", *mine);
  leases.release("fintan/mail", *mine);
  EXPECT_TRUE(a.stands("mail", *mine));
  EXPECT_FALSE(b.acquire("mail").mine);

  a.release("mail", *mine);  // the owner's side lets go
  EXPECT_FALSE(leases.stands("fintan/mail/2", *mine));
}

TEST(ServerOwnerLeases, NamesNotTheLibrarysAreRefused) {
  FakeCluster cluster;
  FakeNode a(cluster, "a");
  OwnerLeases leases(a);
  for (const char* name : {"", "fintan", "fintan/", "mail", "other/mail", "fintan//0", "fintan/mail/", "fintan/mail/x", "fintan/mail/0/1", "fintan/mail/-1",
                           "fintan/mail/01", "fintan/mail/4294967296", "fintan/Mail"})
    EXPECT_THROW(leases.acquire(name), std::invalid_argument) << name;
}

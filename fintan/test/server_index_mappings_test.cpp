//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <string>

#include "fintan/test/fake_store.h"
#include "server/index_mappings.h"

// Each index's mapping kept in the documents space: the greatest version's is read, a put removes the earlier ones, and
// a read is decoded again only when its key or bytes changed.

using fintan::server::IndexMappings;
using fintan::server::MappedField;
using fintan::server::Mapping;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
namespace server = fintan::server;

namespace {

Mapping with(std::initializer_list<std::string> names) {
  Mapping out;
  for (const auto& name : names)
    out.fields.push_back(MappedField{
        .name = name, .type = "keyword", .parent = "", .analyzer = "", .normalizer = "", .ignore_above = std::nullopt, .store = false, .coerce = true});
  return out;
}

}  // namespace

TEST(ServerIndexMappings, KeepsTheGreatestVersionsMapping) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  IndexMappings mine(a), theirs(b);
  EXPECT_FALSE(mine.get("mail"));

  mine.put("mail", 1, with({"a"}));
  EXPECT_EQ(mine.get("mail"), with({"a"}));
  EXPECT_EQ(theirs.get("mail"), with({"a"}));
  mine.put("mail", 12, with({"a", "b"}));
  EXPECT_EQ(theirs.get("mail"), with({"a", "b"}));
  EXPECT_EQ(a.list("mail/mapping/").size(), 1u);
  EXPECT_EQ(a.list("mail/mapping/").front().first, "mail/mapping/00000000000000000012");

  // A stale owner's late write of an earlier version is passed over.
  theirs.put("mail", 3, with({"c"}));
  EXPECT_EQ(mine.get("mail"), with({"a", "b"}));
  EXPECT_FALSE(mine.get("mailbox"));

  // Another index's mapping is its own.
  mine.put("mailbox", 1, with({"x"}));
  EXPECT_EQ(mine.get("mailbox"), with({"x"}));
  EXPECT_EQ(mine.get("mail"), with({"a", "b"}));
}

TEST(ServerIndexMappings, RefusesBytesNotOfItsFormat) {
  FakeCluster cluster;
  FakeNode a(cluster, "a");
  IndexMappings mappings(a);
  a.commit({fintan::store::RegisterOp::put("mail/mapping/00000000000000000001", "not a mapping", {})});
  EXPECT_THROW(mappings.get("mail"), server::EsError);

  cluster.refuse_next(1);
  EXPECT_THROW(mappings.get("other"), fintan::store::Unavailable);
}

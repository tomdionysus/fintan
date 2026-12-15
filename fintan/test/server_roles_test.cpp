//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "dannan/json/json.h"
#include "fintan/test/fake_store.h"
#include "server/mapping.h"
#include "server/roles.h"

// The cluster's roles: Elasticsearch's role bodies read and refused, and kept in the documents space for every node.

using fintan::server::EsError;
using fintan::server::Privilege;
using fintan::server::role_body;
using fintan::server::role_of;
using fintan::server::Roles;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;
namespace json = dannan::json;

namespace {

json::value parsed(std::string_view text) {
  auto value = json::parse(text);
  EXPECT_TRUE(value) << text;
  return value ? *value : json::value();
}

constexpr std::string_view kReaders =
    R"({"indices": [{"names": ["logs-*"], "privileges": ["read"]}], "metadata": {"scopes": ["logs.read"], "groups": ["ops"], "note": 7}})";

}  // namespace

TEST(ServerRoles, ReadsElasticsearchsRoleBody) {
  const auto body = role_body(parsed(kReaders));
  EXPECT_EQ(json::value(body), parsed(R"({"cluster": [], "indices": [{"names": ["logs-*"], "privileges": ["read"], "allow_restricted_indices": false}],
      "applications": [], "run_as": [], "metadata": {"scopes": ["logs.read"], "groups": ["ops"], "note": 7}, "transient_metadata": {"enabled": true}})"));
  // What GET answers can be put back.
  EXPECT_EQ(role_body(json::value(body)), body);

  const auto role = role_of(body);
  EXPECT_EQ(role.holders.scopes, (std::set<std::string>{"logs.read"}));
  EXPECT_EQ(role.holders.groups, (std::set<std::string>{"ops"}));
  ASSERT_EQ(role.grants.size(), 1u);
  EXPECT_EQ(role.grants[0].indices, (std::vector<std::string>{"logs-*"}));
  EXPECT_EQ(role.grants[0].privileges, (std::set<Privilege>{Privilege::read}));

  const auto all = role_of(role_body(parsed(R"({"indices": [{"names": "*", "privileges": ["all"]}], "description": "d"})")));
  EXPECT_EQ(all.grants.at(0).privileges, (std::set<Privilege>{Privilege::read, Privilege::write, Privilege::manage}));
  EXPECT_TRUE(all.holders.scopes.empty() && all.holders.groups.empty());
  EXPECT_TRUE(role_of(role_body(parsed("{}"))).grants.empty());
}

TEST(ServerRoles, RefusesWhatItCannotEnforce) {
  for (const auto* body : {
           "[]",
           R"({"cluster": ["all"]})",
           R"({"applications": [{"application": "x"}]})",
           R"({"run_as": ["bob"]})",
           R"({"global": {"application": {}}})",
           R"({"remote_indices": [{}]})",
           R"({"transient_metadata": {"enabled": false}})",
           R"({"indexes": []})",
           R"({"indices": {}})",
           R"({"indices": [{"names": ["a"]}]})",
           R"({"indices": [{"names": [], "privileges": ["read"]}]})",
           R"({"indices": [{"privileges": ["read"]}]})",
           R"({"indices": [{"names": ["a"], "privileges": ["monitor"]}]})",
           R"({"indices": [{"names": ["a"], "privileges": ["read"], "query": {"match_all": {}}}]})",
           R"({"indices": [{"names": ["a"], "privileges": ["read"], "query": "{}"}]})",
           R"({"indices": [{"names": ["a"], "privileges": ["read"], "field_security": {"grant": ["t"]}}]})",
           R"({"indices": [{"names": ["a"], "privileges": ["read"], "allow_restricted_indices": true}]})",
           R"({"indices": [{"names": ["/a.*/"], "privileges": ["read"]}]})",
           R"({"indices": [{"names": ["a?"], "privileges": ["read"]}]})",
           R"({"indices": [{"names": ["Logs"], "privileges": ["read"]}]})",
           R"({"indices": [{"names": ["-a"], "privileges": ["read"]}]})",
           R"({"indices": [{"names": ["_security"], "privileges": ["read"]}]})",
           R"({"metadata": {"_reserved": true}})",
           R"({"metadata": {"scopes": [""]}})",
           R"({"metadata": {"groups": [1]}})",
       })
    EXPECT_THROW(role_body(parsed(body)), EsError) << body;
}

TEST(ServerRoles, KeepsThemForEveryNode) {
  FakeCluster cluster;
  FakeNode a(cluster, "a"), b(cluster, "b");
  Roles mine(a), theirs(b);
  EXPECT_FALSE(mine.get("readers"));
  EXPECT_TRUE(mine.granted().empty());

  EXPECT_TRUE(mine.put("readers", parsed(kReaders)));
  EXPECT_FALSE(theirs.put("readers", parsed(kReaders)));
  EXPECT_TRUE(theirs.put("Ops.1", parsed("{}")));
  EXPECT_EQ(theirs.get("readers"), role_body(parsed(kReaders)));
  ASSERT_EQ(mine.list().size(), 2u);
  EXPECT_EQ(mine.list()[0].first, "Ops.1");
  EXPECT_EQ(mine.granted().size(), 2u);
  EXPECT_THROW(mine.put("readers", parsed(R"({"run_as": ["bob"]})")), EsError);
  EXPECT_EQ(mine.get("readers"), role_body(parsed(kReaders)));

  for (const auto* name : {"", "a/b", "a b", "a*", "a,b"}) EXPECT_THROW(mine.put(name, parsed("{}")), EsError) << name;
  EXPECT_THROW(mine.put(std::string(257, 'a'), parsed("{}")), EsError);

  // Deleted by a value, as a register removed can come back.
  EXPECT_TRUE(mine.remove("readers"));
  EXPECT_FALSE(theirs.remove("readers"));
  EXPECT_FALSE(theirs.get("readers"));
  EXPECT_EQ(theirs.list().size(), 1u);
  EXPECT_EQ(theirs.granted().size(), 1u);
  EXPECT_TRUE(a.read("_security/role/readers"));
  EXPECT_TRUE(theirs.put("readers", parsed(kReaders)));
  EXPECT_EQ(mine.granted().size(), 2u);
}

TEST(ServerRoles, OneThatCannotBeReadGrantsNothingAndHidesNoOther) {
  FakeCluster cluster;
  FakeNode a(cluster, "a");
  Roles roles(a);
  roles.put("readers", parsed(kReaders));
  a.commit({fintan::store::RegisterOp::put("_security/role/broken", "not a role", {})});
  EXPECT_EQ(roles.granted().size(), 1u);
  EXPECT_EQ(roles.list().size(), 1u);
  EXPECT_ANY_THROW(roles.get("broken"));
  // It can be replaced.
  EXPECT_FALSE(roles.put("broken", parsed("{}")));
  EXPECT_EQ(roles.granted().size(), 2u);

  // A store that does not answer is never taken for no roles, nor for those read before.
  cluster.refuse_next(1);
  EXPECT_THROW(roles.granted(), fintan::store::Unavailable);
}

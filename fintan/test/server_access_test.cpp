//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "server/access.h"

// What a caller may do: the roles its scopes and groups hold, the indexes their patterns match, the administrators.

using fintan::server::Access;
using fintan::server::access_of;
using fintan::server::Holders;
using fintan::server::matches_index;
using fintan::server::Principal;
using fintan::server::Privilege;
using fintan::server::Role;

TEST(ServerAccess, APatternsStarStandsForAnyRun) {
  EXPECT_TRUE(matches_index("logs", "logs"));
  EXPECT_TRUE(matches_index("logs-*", "logs-"));
  EXPECT_TRUE(matches_index("logs-*", "logs-2026"));
  EXPECT_TRUE(matches_index("*", "anything"));
  EXPECT_TRUE(matches_index("*-a*-b", "x-aa-a-b"));
  EXPECT_TRUE(matches_index("a**b", "ab"));
  EXPECT_FALSE(matches_index("logs-*", "logs"));
  EXPECT_FALSE(matches_index("logs", "logs2"));
  EXPECT_FALSE(matches_index("logs", "alogs"));
  EXPECT_FALSE(matches_index("*-b", "a-bc"));
  EXPECT_FALSE(matches_index("", "a"));
}

TEST(ServerAccess, NothingSaidGrantsNothing) {
  const Access none;
  for (const auto privilege : {Privilege::read, Privilege::write, Privilege::manage}) EXPECT_FALSE(none.may(privilege, "a"));
  EXPECT_FALSE(none.may_see("a"));
  EXPECT_FALSE(none.administers());
  const auto all = Access::everything("root");
  EXPECT_TRUE(all.may(Privilege::manage, "a"));
  EXPECT_TRUE(all.may_see("a"));
  EXPECT_TRUE(all.administers());
}

TEST(ServerAccess, ACallerHasWhatTheRolesItHoldsGrant) {
  const std::vector<Role> roles{
      {.holders = {.scopes = {"logs.read"}, .groups = {}}, .grants = {{.indices = {"logs-*", "audit"}, .privileges = {Privilege::read}}}},
      {.holders = {.scopes = {}, .groups = {"ops"}}, .grants = {{.indices = {"logs-*"}, .privileges = {Privilege::write}}}},
      {.holders = {}, .grants = {{.indices = {"*"}, .privileges = {Privilege::manage}}}},
  };
  const Holders administrators{.scopes = {}, .groups = {"admins"}};

  const auto scoped = access_of(Principal{.subject = "a", .scopes = {"logs.read", "other"}, .groups = {}}, roles, administrators);
  EXPECT_EQ(scoped.subject(), "a");
  EXPECT_TRUE(scoped.may(Privilege::read, "logs-1"));
  EXPECT_TRUE(scoped.may(Privilege::read, "audit"));
  EXPECT_FALSE(scoped.may(Privilege::write, "logs-1"));
  EXPECT_FALSE(scoped.may(Privilege::read, "mail"));
  EXPECT_TRUE(scoped.may_see("audit"));
  EXPECT_FALSE(scoped.may_see("mail"));

  const auto both = access_of(Principal{.subject = "b", .scopes = {"logs.read"}, .groups = {"ops"}}, roles, administrators);
  EXPECT_TRUE(both.may(Privilege::read, "logs-1"));
  EXPECT_TRUE(both.may(Privilege::write, "logs-1"));
  EXPECT_FALSE(both.may(Privilege::write, "audit"));
  EXPECT_FALSE(both.may(Privilege::manage, "logs-1"));  // a role nobody holds gives nothing

  // A scope is not a group of the same name, nor a group a scope.
  const auto crossed = access_of(Principal{.subject = "c", .scopes = {"ops", "admins"}, .groups = {"logs.read"}}, roles, administrators);
  EXPECT_FALSE(crossed.may_see("logs-1"));
  EXPECT_FALSE(crossed.administers());

  const auto admin = access_of(Principal{.subject = "d", .scopes = {}, .groups = {"admins"}}, roles, administrators);
  EXPECT_TRUE(admin.administers());
  EXPECT_TRUE(admin.may(Privilege::manage, "mail"));
  // No administrators configured: no caller is one.
  EXPECT_FALSE(access_of(Principal{.subject = "e", .scopes = {}, .groups = {}}, roles, Holders{}).administers());
}

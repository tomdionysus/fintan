//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dannan/json/json.h"
#include "fintan/store/store.h"
#include "server/access.h"

// The cluster's roles (design 9.2), in Elasticsearch's words, kept in the documents space under `_security/role/{name}`,
// apart from every index's keys, as no index name starts with '_'. Who holds a role is in its metadata, which
// Elasticsearch leaves to its user: `"metadata": {"scopes": [...], "groups": [...]}`. One with neither is held by nobody.
//
// A role is deleted by a value that says so, never by removing its register: a removed register can come back, and a
// role that came back would grant again what was taken away. One caller at a time, as the document store.

namespace fintan::server {

// A role's body as Elasticsearch takes it, checked, in the form GET answers. Its index names are patterns with '*'
// alone, its privileges read, write, manage and all. What fintand cannot enforce (cluster and application privileges,
// run_as, a query, field_security, restricted or remote indexes) is refused unless it is empty, as a role that
// seemed to narrow a grant and did not would grant more than it says. Throws EsError.
dannan::json::object role_body(const dannan::json::value& body);

// What a checked body grants, and to whom.
Role role_of(const dannan::json::object& body);

class Roles {
 public:
  // `documents`: the server's register space, the document store's.
  explicit Roles(store::Registers& documents) : _documents(documents) {}

  // The role's body; none when there is none. These throw EsError for a name or body not of its form and
  // store::Unavailable.
  std::optional<dannan::json::object> get(std::string_view name);
  // Every role that can be read, by name.
  std::vector<std::pair<std::string, dannan::json::object>> list();
  // Keeps the role, replacing the one that stands; whether none did.
  bool put(std::string_view name, const dannan::json::value& body);
  // Whether there was one.
  bool remove(std::string_view name);

  // Every role, for access_of(); read again only when one changed. One that cannot be read grants nothing. Throws
  // store::Unavailable.
  const std::vector<Role>& granted();

 private:
  store::Registers& _documents;
  std::vector<std::pair<std::string, std::string>> _registers;  // those _granted was read from
  std::vector<Role> _granted;
};

}  // namespace fintan::server

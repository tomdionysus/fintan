//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <set>
#include <string>
#include <string_view>
#include <vector>

// What a caller may do (design 9.2). An authenticator says who the caller is, a Principal; the cluster's roles and the
// configured administrators say what it may do, an Access, worked out for each request and carried by it. An Access made
// with nothing said grants nothing, so a path that forgets to set one is refused, never let through.

namespace fintan::server {

// On an index: read searches it and gets its documents; write indexes, updates and deletes its documents; manage
// creates and drops it and changes its mapping. None implies another. Any of them shows the index's mapping and settings.
enum class Privilege { read, write, manage };

std::string_view privilege_name(Privilege privilege);

// Who a caller is, as the authenticator answered.
struct Principal {
  std::string subject;
  std::set<std::string> scopes;
  std::set<std::string> groups;
};

// Who holds a role, or is an administrator: a caller with any of the scopes or in any of the groups. Empty: nobody.
struct Holders {
  std::set<std::string> scopes;
  std::set<std::string> groups;

  bool include(const Principal& principal) const;
};

// Privileges on the indexes the patterns match, `*` standing for any run of characters.
struct Grant {
  std::vector<std::string> indices;
  std::set<Privilege> privileges;
};

struct Role {
  Holders holders;
  std::vector<Grant> grants;
};

class Access {
 public:
  // Nothing is granted, to nobody named.
  Access() = default;
  // Every permission, those on roles included: an administrator's, and every caller's when no authenticator is set.
  static Access everything(std::string subject = {});
  // What the grants allow, and nothing on roles.
  Access(std::string subject, std::vector<Grant> grants) : _subject(std::move(subject)), _grants(std::move(grants)) {}

  bool may(Privilege privilege, std::string_view index) const;
  // Any privilege on the index.
  bool may_see(std::string_view index) const;
  // Whether the caller may read and change the roles themselves: never by a role.
  bool administers() const { return _everything; }
  const std::string& subject() const { return _subject; }
  // What it was made with; none for everything().
  const std::vector<Grant>& grants() const { return _grants; }

 private:
  std::string _subject;
  std::vector<Grant> _grants;
  bool _everything = false;
};

// Whether `index` matches `pattern`, `*` standing for any run of characters, the empty one included.
bool matches_index(std::string_view pattern, std::string_view index);

// The principal's access: everything when `administrators` include it, else the grants of every role it holds.
Access access_of(const Principal& principal, const std::vector<Role>& roles, const Holders& administrators);

}  // namespace fintan::server

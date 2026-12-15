//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/access.h"

#include <algorithm>
#include <utility>

namespace fintan::server {

namespace {

bool share(const std::set<std::string>& a, const std::set<std::string>& b) {
  return std::any_of(a.begin(), a.end(), [&](const std::string& name) { return b.contains(name); });
}

}  // namespace

std::string_view privilege_name(Privilege privilege) {
  switch (privilege) {
    case Privilege::read:
      return "read";
    case Privilege::write:
      return "write";
    case Privilege::manage:
      return "manage";
  }
  return "manage";
}

bool Holders::include(const Principal& principal) const { return share(scopes, principal.scopes) || share(groups, principal.groups); }

Access Access::everything(std::string subject) {
  Access out;
  out._subject = std::move(subject);
  out._everything = true;
  return out;
}

bool Access::may(Privilege privilege, std::string_view index) const {
  if (_everything) return true;
  return std::any_of(_grants.begin(), _grants.end(), [&](const Grant& grant) {
    return grant.privileges.contains(privilege) &&
           std::any_of(grant.indices.begin(), grant.indices.end(), [&](const std::string& pattern) { return matches_index(pattern, index); });
  });
}

bool Access::may_see(std::string_view index) const { return may(Privilege::read, index) || may(Privilege::write, index) || may(Privilege::manage, index); }

bool matches_index(std::string_view pattern, std::string_view index) {
  std::size_t p = 0, i = 0;
  // Where to go on from when a run was cut too short: past the last '*', and one more character into its run.
  auto star = std::string_view::npos;
  std::size_t run = 0;
  while (i < index.size()) {
    if (p < pattern.size() && pattern[p] == '*') {
      star = ++p;
      run = i;
    } else if (p < pattern.size() && pattern[p] == index[i]) {
      ++p;
      ++i;
    } else if (star != std::string_view::npos) {
      p = star;
      i = ++run;
    } else {
      return false;
    }
  }
  return pattern.find_first_not_of('*', p) == std::string_view::npos;
}

Access access_of(const Principal& principal, const std::vector<Role>& roles, const Holders& administrators) {
  if (administrators.include(principal)) return Access::everything(principal.subject);
  std::vector<Grant> grants;
  for (const auto& role : roles)
    if (role.holders.include(principal)) grants.insert(grants.end(), role.grants.begin(), role.grants.end());
  return Access(principal.subject, std::move(grants));
}

}  // namespace fintan::server

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// What fintand's auth.plugin.settings gives this plugin (design 9.3).

namespace fintan::auth_lugh {

// Where a user and password are checked.
struct Ldap {
  std::string host;
  std::uint16_t port = 636;
  // The top of Lugh's tree, its own ldap.base_dn.
  std::string base_dn;
};

// The plugin's own client at each issuer, which may read the directory there.
struct Client {
  std::string id;
  // A PEM file: the private key its assertions are signed with, and that key's kid as registered.
  std::string key;
  std::string kid;
};

struct Settings {
  // Each trusted Lugh, as its tokens name it (iss): an https URL.
  std::vector<std::string> issuers;
  // What a token must be for (aud).
  std::string audience;
  // The roots the issuers' and the LDAP host's certificates chain to, a PEM bundle; empty: the system's.
  std::string ca;
  // None: a user and password are refused.
  std::optional<Ldap> ldap;
  // None: a token brings no groups.
  std::optional<Client> client;
};

// The settings, or why they cannot be used. A key it does not know is refused: a misspelt one would otherwise be a check
// nobody knew was missing.
std::variant<Settings, std::string> read_settings(const std::string& yaml);

}  // namespace fintan::auth_lugh

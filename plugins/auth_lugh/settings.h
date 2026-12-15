//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <variant>
#include <vector>

// What fintand's auth.plugin.settings gives this plugin (design 9.3).

namespace fintan::auth_lugh {

struct Settings {
  // Each trusted Lugh, as its tokens name it (iss): an https URL.
  std::vector<std::string> issuers;
  // What a token must be for (aud).
  std::string audience;
  // The roots the issuers' certificates chain to, a PEM bundle; empty: the system's.
  std::string ca;
};

// The settings, or why they cannot be used. A key it does not know is refused: a misspelt one would otherwise be a check
// nobody knew was missing.
std::variant<Settings, std::string> read_settings(const std::string& yaml);

}  // namespace fintan::auth_lugh

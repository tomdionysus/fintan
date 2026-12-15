//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <vector>

// What a check found, as the C ABI's fintand_identity.

namespace fintan::auth_lugh {

struct Answer {
  enum class Verdict { accepted, refused, unavailable };
  // Unavailable until something is known, so an answer left unfilled lets nobody in.
  Verdict verdict = Verdict::unavailable;
  std::string subject;
  std::vector<std::string> scopes;
  std::vector<std::string> groups;
  // For the log: never a token or a password.
  std::string why;
};

}  // namespace fintan::auth_lugh

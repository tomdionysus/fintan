//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <functional>
#include <string>

#include "plugins/auth_lugh/answer.h"

namespace fintan::auth_lugh {

// The directory a user and password are checked against: Lugh's over LDAPS (ldaps_directory.h), or a test's.
class Directory {
 public:
  virtual ~Directory() = default;
  // Signs in as the entry `dn` and reads it: its subject and groups, refused, or unavailable. `done` is told once, within
  // the deadline, on the io context's thread, and never before this returns.
  virtual void sign_in(std::string dn, std::string password, std::chrono::milliseconds deadline, std::function<void(Answer)> done) = 0;
};

}  // namespace fintan::auth_lugh

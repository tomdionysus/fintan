//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "server/access.h"

// The authenticator port (design 9): who a request's credentials name. Its adapter is a plugin loaded at run time (the
// Lugh one first); fintand keeps no users of its own.

namespace fintan::server {

struct Credentials {
  enum class Kind { basic, bearer };
  Kind kind = Kind::bearer;
  std::string user;    // basic's
  std::string secret;  // basic's password, or the bearer token
};

enum class Verdict { accepted, refused, unavailable };

struct Identity {
  Verdict verdict = Verdict::unavailable;
  Principal principal;  // when accepted, its subject never empty
};

class Authenticator {
 public:
  virtual ~Authenticator() = default;

  // Says who the credentials name, through `done`, once, from any thread, within the adapter's own deadline
  // (unavailable past it).
  virtual void authenticate(const Credentials& credentials, std::function<void(Identity)> done) = 0;
};

// An Authorization field's credentials: Basic (RFC 7617) or Bearer (RFC 6750), the scheme in either case. None for
// another scheme or a malformed value, and none for an empty user name or password: an LDAP bind with an empty
// password is an anonymous one that succeeds (RFC 4513 5.1.2), so one must never reach a directory.
std::optional<Credentials> credentials_of(std::string_view authorization);

}  // namespace fintan::server

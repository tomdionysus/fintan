//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <string_view>

#include "lugh/client/relying_party.h"
#include "plugins/auth_lugh/answer.h"

// Whom a bearer token names (design 9.3), checked offline against the keys the relying party holds.

namespace fintan::auth_lugh {

struct CheckedToken {
  Answer answer;
  // When accepted: who issued it, and whether its subject is a person rather than the application itself, which has no
  // entry in the directory.
  std::string issuer;
  bool person = false;
};

// Accepted: the token's subject and scopes. Unavailable while its issuer's first keys have not come, as it may be good.
// Refused otherwise, and always when it is bound to a key or certificate: the proof of that does not reach a plugin, so to
// take it would be to undo the binding. Waits on nothing; from any thread.
CheckedToken check_token(const lugh::client::RelyingParty& tokens, std::string_view token);

}  // namespace fintan::auth_lugh

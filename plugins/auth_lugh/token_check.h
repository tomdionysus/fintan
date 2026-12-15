//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "lugh/client/relying_party.h"

// Whom a bearer token names (design 9.3), checked offline against the keys the relying party holds.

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

// Accepted: the token's subject and scopes. Unavailable while its issuer's first keys have not come, as it may be good.
// Refused otherwise, and always when it is bound to a key or certificate: the proof of that does not reach a plugin, so to
// take it would be to undo the binding. Waits on nothing; from any thread.
Answer check_token(const lugh::client::RelyingParty& tokens, std::string_view token);

}  // namespace fintan::auth_lugh

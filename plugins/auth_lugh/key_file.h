//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>

#include "dannan/identity/signing.h"

namespace fintan::auth_lugh {

// The private key in a PEM file, P-256 or Ed25519. Throws std::runtime_error naming the file for one that cannot be read,
// is encrypted, or holds any other kind of key, RSA included.
dannan::identity::SigningKey read_key(const std::string& path);

}  // namespace fintan::auth_lugh

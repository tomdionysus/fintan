//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <string_view>

#include "fintan/schema/schema.h"

// A schema's bytes, as an index's record keeps them, so any node opens an index with the schema its segments were
// written under. Magic "FNTS", a format number, the version and the fields, then a CRC-32C of all before it, as the
// manifest is sealed.

namespace fintan::schema {

std::string encode(const Schema& schema);

// Bytes from a store, untrusted. Throws segment::FormatError (fintan/segment/encoding.h) for bytes that are not a
// schema of this format: truncated, corrupt, out of its bounds, or naming fields no Schema can hold.
Schema decode(std::string_view bytes);

}  // namespace fintan::schema

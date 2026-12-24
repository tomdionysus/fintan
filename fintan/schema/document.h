//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "fintan/schema/schema.h"

namespace fintan::schema {

// A time field's value: milliseconds since the Unix epoch.
struct Time {
  std::int64_t milliseconds = 0;

  bool operator==(const Time&) const = default;
};

// A text or keyword field's value is a string, a number field's a double, a time field's a Time.
using Value = std::variant<std::string, double, Time>;

// The longest host id, in bytes; any bytes.
inline constexpr std::size_t kMaxDocumentId = 256;

struct Document {
  std::string id;
  std::uint64_t version = 0;                          // the host's: a lower one never overwrites a higher
  std::vector<std::pair<std::string, Value>> values;  // a name given more than once is a field with several values
};

// Throws std::invalid_argument if the document cannot be indexed under the schema: an id empty or past
// kMaxDocumentId, a field the schema lacks, a value of the wrong kind for its field, or a number that is not finite;
// throws analysis::ImmenseTerm for a keyword, or a piece of text, whose term is past analysis::kMaxTermBytes.
void validate(const Document& document, const Schema& schema);

}  // namespace fintan::schema

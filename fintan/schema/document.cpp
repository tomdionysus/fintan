//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/schema/document.h"

#include <cmath>
#include <stdexcept>

#include "fintan/analysis/analyser.h"

namespace fintan::schema {

void validate(const Document& document, const Schema& schema) {
  if (document.id.empty() || document.id.size() > kMaxDocumentId)
    throw std::invalid_argument("a document id is 1 to " + std::to_string(kMaxDocumentId) + " bytes");
  for (const auto& [name, value] : document.values) {
    const auto* field = schema.find(name);
    if (!field) throw std::invalid_argument("the schema has no field " + name);
    const auto wrong = [&](const char* kind) { return std::invalid_argument("field " + name + " takes " + kind); };
    switch (field->type) {
      case FieldType::kText:
        if (!std::holds_alternative<std::string>(value)) throw wrong("text");
        // A piece of at most kMaxBytesPerUnit bytes a unit always fits; a longer token length may not, so is analysed.
        if (field->analyser.max_token_length * analysis::kMaxBytesPerUnit > analysis::kMaxTermBytes) {
          try {
            analysis::analyse(std::get<std::string>(value), field->analyser);
          } catch (const analysis::ImmenseTerm& immense) {
            throw analysis::ImmenseTerm("field " + name + ": " + immense.what());
          }
        }
        break;
      case FieldType::kKeyword: {
        const auto* text = std::get_if<std::string>(&value);
        if (!text) throw wrong("a keyword");
        if (const auto bytes = analysis::analyse_keyword(*text, field->fold_keyword).size(); bytes > analysis::kMaxTermBytes)
          throw analysis::ImmenseTerm("field " + name + ": a term of " + std::to_string(bytes) + " bytes is past the bound of " +
                                      std::to_string(analysis::kMaxTermBytes) + " (an immense term)");
        break;
      }
      case FieldType::kNumber: {
        const auto* number = std::get_if<double>(&value);
        if (!number) throw wrong("a number");
        if (!std::isfinite(*number)) throw std::invalid_argument("field " + name + ": a number is finite");
        break;
      }
      case FieldType::kTime:
        if (!std::holds_alternative<Time>(value)) throw wrong("a time");
        break;
      case FieldType::kWildcard:
        if (!std::holds_alternative<std::string>(value)) throw wrong("a string");
        break;
      case FieldType::kLong:
        if (!std::holds_alternative<std::int64_t>(value)) throw wrong("a long");
        break;
      case FieldType::kUnsignedLong:
        if (!std::holds_alternative<std::uint64_t>(value)) throw wrong("an unsigned long");
        break;
    }
  }
}

}  // namespace fintan::schema

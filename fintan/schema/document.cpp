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
        break;
      case FieldType::kKeyword: {
        const auto* text = std::get_if<std::string>(&value);
        if (!text) throw wrong("a keyword");
        if (analysis::analyse_keyword(*text, field->fold_keyword).size() > analysis::kMaxTermBytes)
          throw std::invalid_argument("field " + name + ": a keyword's term is at most " + std::to_string(analysis::kMaxTermBytes) + " bytes");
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
    }
  }
}

}  // namespace fintan::schema

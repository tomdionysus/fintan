//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/schema/schema.h"

#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "fintan/unicode/utf8.h"

namespace fintan::schema {
namespace {

void check_field(const Field& field) {
  if (field.name.empty() || field.name.size() > kMaxFieldName) throw std::invalid_argument("a field name is 1 to " + std::to_string(kMaxFieldName) + " bytes");
  if (field.name[0] == '_') throw std::invalid_argument("field " + field.name + ": a name starting with '_' is Elasticsearch's metadata");
  if (unicode::encode_utf8(unicode::decode_utf8(field.name)) != field.name) throw std::invalid_argument("a field name is well-formed UTF-8");
  if (field.type == FieldType::kText) {
    try {
      analysis::validate(field.analyser);
    } catch (const std::invalid_argument& error) {
      throw std::invalid_argument("field " + field.name + ": " + error.what());
    }
  } else if (field.analyser != analysis::AnalyserOptions{}) {
    throw std::invalid_argument("field " + field.name + ": only a text field has an analyser");
  }
  if (field.fold_keyword && field.type != FieldType::kKeyword) throw std::invalid_argument("field " + field.name + ": only a keyword field is folded whole");
  if (field.type == FieldType::kWildcard && !field.stored)
    throw std::invalid_argument("field " + field.name + ": a wildcard field is stored, since its matches are checked on the value");
}

void check_fields(const std::vector<Field>& fields) {
  if (fields.size() > kMaxFields) throw std::invalid_argument("a schema has at most " + std::to_string(kMaxFields) + " fields");
  std::unordered_set<std::string_view> names;
  for (const auto& field : fields) {
    check_field(field);
    if (!names.insert(field.name).second) throw std::invalid_argument("field " + field.name + " is named twice");
  }
}

}  // namespace

Schema::Schema(std::vector<Field> fields) : Schema(std::move(fields), 1) {}

Schema::Schema(std::vector<Field> fields, std::uint32_t version) : _fields(std::move(fields)), _version(version) {
  if (_version == 0) throw std::invalid_argument("a schema's versions start at 1");
  check_fields(_fields);
}

const Field* Schema::find(std::string_view name) const {
  for (const auto& field : _fields)
    if (field.name == name) return &field;
  return nullptr;
}

Schema Schema::evolve(const std::vector<Field>& fields) const {
  const Schema given(fields, _version);
  for (const auto& field : _fields) {
    const auto* now = given.find(field.name);
    if (!now) throw std::invalid_argument("field " + field.name + " cannot be removed; that is a new index");
    if (!(*now == field)) throw std::invalid_argument("field " + field.name + " cannot be changed; that is a new index");
  }
  auto next = _fields;
  for (const auto& field : fields)
    if (!find(field.name)) next.push_back(field);
  if (next.size() == _fields.size()) return *this;
  return Schema(std::move(next), _version + 1);
}

}  // namespace fintan::schema

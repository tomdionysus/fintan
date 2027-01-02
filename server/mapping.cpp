//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/mapping.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <system_error>
#include <variant>

#include "fintan/analysis/analyser.h"

namespace fintan::server {

namespace json = dannan::json;

namespace {

const std::string kMapper = "mapper_parsing_exception";
const std::string kDocument = "document_parsing_exception";
const std::string kStrict = "strict_dynamic_mapping_exception";
const std::string kIllegal = "illegal_argument_exception";

std::string text_json(const json::value& value) {
  const auto bytes = json::to_bytes(value);
  return std::string(bytes.begin(), bytes.end());
}

[[noreturn]] void refuse(const std::string& type, const std::string& reason) { throw EsError(type, reason); }

enum class Kind { kText, kKeyword, kBoolean, kNumber, kInteger, kDate, kWildcard };

std::optional<Kind> kind_of(std::string_view type) {
  if (type == "text" || type == "match_only_text") return Kind::kText;
  if (type == "keyword") return Kind::kKeyword;
  if (type == "wildcard") return Kind::kWildcard;
  if (type == "boolean") return Kind::kBoolean;
  if (type == "double" || type == "float" || type == "half_float") return Kind::kNumber;
  if (type == "long" || type == "integer" || type == "short" || type == "byte" || type == "unsigned_long") return Kind::kInteger;
  if (type == "date" || type == "date_nanos") return Kind::kDate;
  return std::nullopt;
}

Kind kind_or_refuse(const MappedField& field, const std::string& error) {
  const auto kind = kind_of(field.type);
  if (!kind) refuse(error, "No handler for type [" + field.type + "] declared on field [" + field.name + "]");
  return *kind;
}

std::size_t depth_of(std::string_view path) { return 1 + static_cast<std::size_t>(std::count(path.begin(), path.end(), '.')); }

// A field name a document or a mapping may hold as one key: not empty, and no empty part between dots.
bool well_formed(std::string_view key) { return !key.empty() && key.front() != '.' && key.back() != '.' && key.find("..") == std::string_view::npos; }

std::string join(const std::string& prefix, std::string_view key) { return prefix.empty() ? std::string(key) : prefix + "." + std::string(key); }

// Refuses, as `error`, fields the schema cannot hold, and a field under another that is not its multi-field's parent.
void check_fields(const std::vector<MappedField>& fields, const std::string& error) {
  std::set<std::string, std::less<>> names;
  for (const auto& field : fields) names.insert(field.name);
  for (const auto& field : fields) {
    for (std::size_t dot = field.name.find('.'); dot != std::string::npos; dot = field.name.find('.', dot + 1)) {
      const std::string_view above(field.name.data(), dot);
      if (names.contains(above) && above != field.parent) refuse(error, "can't merge a non object mapping [" + std::string(above) + "] with an object mapping");
    }
  }
  try {
    schema::Schema checked(fields_of(Mapping{.dynamic = std::nullopt, .fields = fields}));
  } catch (const EsError&) {
    throw;
  } catch (const std::invalid_argument& error_) {
    refuse(error, error_.what());
  }
}

Dynamic parse_dynamic(const json::value& value) {
  if (value.is_bool()) return value.as_bool() ? Dynamic::kTrue : Dynamic::kFalse;
  if (value.is_string()) {
    const std::string_view text = value.as_string();
    if (text == "true") return Dynamic::kTrue;
    if (text == "false") return Dynamic::kFalse;
    if (text == "strict") return Dynamic::kStrict;
  }
  refuse(kMapper, "[dynamic] must be true, false or strict; runtime is not supported");
}

std::string_view dynamic_name(Dynamic dynamic) {
  switch (dynamic) {
    case Dynamic::kTrue:
      return "true";
    case Dynamic::kFalse:
      return "false";
    case Dynamic::kStrict:
      return "strict";
  }
  return "true";
}

void parse_properties(const json::value& value, const std::string& prefix, std::vector<MappedField>& fields);

void parse_field(const json::value& definition, const std::string& path, const std::string& parent, std::vector<MappedField>& fields) {
  if (depth_of(path) > kMaxDepth) refuse(kMapper, "Limit of mapping depth [" + std::to_string(kMaxDepth) + "] has been exceeded due to field [" + path + "]");
  if (!definition.is_object()) refuse(kMapper, "the mapping of field [" + path + "] is not an object");
  const auto& object = definition.as_object();
  std::string type = "object";
  if (const auto* given = object.if_contains("type")) {
    if (!given->is_string()) refuse(kMapper, "the type of field [" + path + "] is not a string");
    type = std::string(given->as_string());
  }
  if (type == "object") {
    if (!parent.empty()) refuse(kMapper, "multi-field [" + path + "] must be a field, not an object");
    for (const auto& member : object) {
      if (member.key() == "type") continue;
      if (member.key() != "properties") refuse(kMapper, "unknown parameter [" + std::string(member.key()) + "] on mapper [" + path + "] of type [object]");
      parse_properties(member.value(), path, fields);
    }
    return;
  }
  const auto kind = kind_of(type);
  if (!kind) refuse(kMapper, "No handler for type [" + type + "] declared on field [" + path + "]");
  MappedField field{
      .name = path, .type = type, .parent = parent, .analyzer = "", .normalizer = "", .ignore_above = std::nullopt, .store = false, .coerce = true};
  std::optional<std::string> search_analyzer;
  const json::value* multi = nullptr;
  for (const auto& member : object) {
    const std::string key(member.key());
    const auto& value = member.value();
    const auto unknown = [&] { refuse(kMapper, "unknown parameter [" + key + "] on mapper [" + path + "] of type [" + type + "]"); };
    if (key == "type") continue;
    if (key == "store") {
      if (!value.is_bool()) refuse(kMapper, "[store] on field [" + path + "] must be true or false");
      field.store = value.as_bool();
    } else if (key == "coerce" && (*kind == Kind::kNumber || (*kind == Kind::kInteger && type != "unsigned_long"))) {
      if (!value.is_bool()) refuse(kMapper, "[coerce] on field [" + path + "] must be true or false");
      field.coerce = value.as_bool();
    } else if (key == "index" || key == "doc_values") {
      if (!value.is_bool() || !value.as_bool()) refuse(kMapper, "[" + key + "] on field [" + path + "] is supported only as true");
    } else if (key == "fields") {
      if (!parent.empty()) refuse(kMapper, "multi-field [" + path + "] cannot hold fields of its own");
      if (!value.is_object()) refuse(kMapper, "[fields] on field [" + path + "] must be an object");
      multi = &value;
    } else if ((key == "analyzer" || key == "search_analyzer") && *kind == Kind::kText) {
      if (!value.is_string()) refuse(kMapper, "[" + key + "] on field [" + path + "] must be a string");
      const std::string name(value.as_string());
      if (name != "standard" && name != "simple" && name != "whitespace" && name != "english")
        refuse(kMapper, "analyzer [" + name + "] has not been configured in mappings");
      const std::string kept = name == "standard" ? "" : name;
      if (key == "analyzer")
        field.analyzer = kept;
      else
        search_analyzer = kept;
    } else if (key == "normalizer" && *kind == Kind::kKeyword) {
      if (!value.is_string() || value.as_string() != "lowercase") refuse(kMapper, "normalizer [" + text_json(value) + "] not found for field [" + path + "]");
      field.normalizer = "lowercase";
    } else if (key == "ignore_above" && (*kind == Kind::kKeyword || *kind == Kind::kWildcard)) {
      if (value.is_uint64())
        field.ignore_above = value.as_uint64();
      else if (value.is_int64() && value.as_int64() >= 0)
        field.ignore_above = static_cast<std::uint64_t>(value.as_int64());
      else
        refuse(kMapper, "[ignore_above] on field [" + path + "] must be a whole number, 0 or more");
    } else if (key == "format" && *kind == Kind::kDate) {
      if (!value.is_string() || value.as_string() != "strict_date_optional_time||epoch_millis")
        refuse(kMapper, "only the default date format, strict_date_optional_time||epoch_millis, is supported, on field [" + path + "]");
    } else {
      unknown();
    }
  }
  if (search_analyzer && *search_analyzer != field.analyzer) refuse(kMapper, "[search_analyzer] on field [" + path + "] must be its analyzer");
  fields.push_back(field);
  if (multi != nullptr) {
    for (const auto& member : multi->as_object()) {
      if (!well_formed(member.key()) || member.key().find('.') != std::string_view::npos)
        refuse(kMapper, "multi-field name [" + std::string(member.key()) + "] on field [" + path + "] is not a name");
      parse_field(member.value(), path + "." + std::string(member.key()), path, fields);
    }
  }
}

void parse_properties(const json::value& value, const std::string& prefix, std::vector<MappedField>& fields) {
  if (!value.is_object()) refuse(kMapper, "[properties] must be an object");
  for (const auto& member : value.as_object()) {
    if (!well_formed(member.key())) refuse(kMapper, "field name [" + std::string(member.key()) + "] is not a name");
    parse_field(member.value(), join(prefix, member.key()), "", fields);
  }
}

json::object leaf_json(const MappedField& field) {
  json::object out;
  out["type"] = field.type;
  if (!field.analyzer.empty()) out["analyzer"] = field.analyzer;
  if (!field.normalizer.empty()) out["normalizer"] = field.normalizer;
  if (field.ignore_above) out["ignore_above"] = *field.ignore_above;
  if (field.store) out["store"] = true;
  if (!field.coerce) out["coerce"] = false;
  return out;
}

// The object for a path under `properties`, the objects above it made as they are met.
json::object& place(json::object& properties, std::string_view path) {
  json::object* at = &properties;
  for (;;) {
    const auto dot = path.find('.');
    const auto part = path.substr(0, dot);
    auto& slot = (*at)[part];
    if (!slot.is_object()) slot = json::object();
    if (dot == std::string_view::npos) return slot.as_object();
    auto& inner = slot.as_object()["properties"];
    if (!inner.is_object()) inner = json::object();
    at = &inner.as_object();
    path.remove_prefix(dot + 1);
  }
}

std::size_t code_points(std::string_view text) {
  return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

std::string number_text(double value) {
  char buffer[64];
  const auto written = std::to_chars(buffer, buffer + sizeof buffer, value);
  return std::string(buffer, written.ptr);
}

std::optional<double> parse_number(std::string_view text) {
  double value = 0;
  const auto read = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || read.ec != std::errc() || read.ptr != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
  return value;
}

// Java's Double.toString, as Elasticsearch names a double in a refusal: 1.5, 300.0, 1.0E30, 1.0E-5.
std::string java_double(double value) {
  char buffer[64];
  const double magnitude = std::fabs(value);
  if (magnitude == 0 || (magnitude >= 1e-3 && magnitude < 1e7)) {
    std::string out(buffer, std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::fixed).ptr);
    if (out.find('.') == std::string::npos) out += ".0";
    return out;
  }
  const std::string text(buffer, std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::scientific).ptr);
  const auto e = text.find('e');
  std::string mantissa = text.substr(0, e);
  if (mantissa.find('.') == std::string::npos) mantissa += ".0";
  return mantissa + "E" + std::to_string(std::stoi(text.substr(e + 1)));
}

// A value as Elasticsearch names it in a refusal: a string as written, an integer in decimal, a double as Java writes
// it.
std::string named(const json::value& value) {
  if (value.is_string()) return std::string(value.as_string());
  if (value.is_int64()) return std::to_string(value.as_int64());
  if (value.is_uint64()) return std::to_string(value.as_uint64());
  if (value.is_double()) return java_double(value.as_double());
  return text_json(value);
}

constexpr double kTwoTo63 = 9223372036854775808.0;
constexpr double kTwoTo64 = 18446744073709551616.0;

// A whole-number type's range, least <= value < past, and its name in a refusal.
struct Span {
  double least;
  double past;
  std::string_view name;
};

std::optional<Span> span_of(std::string_view type) {
  if (type == "byte") return Span{-128, 128, "a byte"};
  if (type == "short") return Span{-32768, 32768, "a short"};
  if (type == "integer") return Span{-2147483648.0, 2147483648.0, "an integer"};
  if (type == "long") return Span{-kTwoTo63, kTwoTo63, "a long"};
  if (type == "unsigned_long") return Span{0, kTwoTo64, "unsigned long"};
  return std::nullopt;
}

// A JSON number, or a string holding one, as given: an integer exactly, any other as a double; `value` is it as a
// double.
struct Given {
  std::variant<std::int64_t, std::uint64_t, double> number;
  bool string = false;
  double value = 0;

  bool integer() const { return !std::holds_alternative<double>(number); }

  // Exactly as a long or an unsigned long: an integer as it is, a double truncated; past the type, its nearest end.
  std::int64_t as_long() const {
    constexpr auto most = std::numeric_limits<std::int64_t>::max();
    if (const auto* whole = std::get_if<std::int64_t>(&number)) return *whole;
    if (const auto* whole = std::get_if<std::uint64_t>(&number)) return *whole > static_cast<std::uint64_t>(most) ? most : static_cast<std::int64_t>(*whole);
    const double whole = std::trunc(value);
    if (std::isnan(whole)) return 0;
    if (whole < -kTwoTo63) return std::numeric_limits<std::int64_t>::min();
    return whole >= kTwoTo63 ? most : static_cast<std::int64_t>(whole);
  }
  std::uint64_t as_unsigned_long() const {
    if (const auto* whole = std::get_if<std::int64_t>(&number)) return *whole < 0 ? 0 : static_cast<std::uint64_t>(*whole);
    if (const auto* whole = std::get_if<std::uint64_t>(&number)) return *whole;
    const double whole = std::trunc(value);
    if (std::isnan(whole) || whole <= 0) return 0;
    return whole >= kTwoTo64 ? std::numeric_limits<std::uint64_t>::max() : static_cast<std::uint64_t>(whole);
  }
  bool fractional() const { return !integer() && value != std::trunc(value); }

  // Whether its whole part is within the span, exactly for an integer.
  bool within(const Span& span) const {
    if (const auto* whole = std::get_if<std::int64_t>(&number)) {
      if (span.past == kTwoTo63) return true;
      if (span.past == kTwoTo64) return *whole >= 0;
      return static_cast<double>(*whole) >= span.least && static_cast<double>(*whole) < span.past;
    }
    if (const auto* whole = std::get_if<std::uint64_t>(&number)) {
      if (span.past == kTwoTo64) return true;
      if (span.past == kTwoTo63) return *whole <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
      return static_cast<double>(*whole) < span.past;
    }
    const double whole = std::trunc(value);
    return whole >= span.least && whole < span.past;
  }
};

std::optional<Given> given_number(const json::value& value) {
  if (value.is_int64()) return Given{value.as_int64(), false, static_cast<double>(value.as_int64())};
  if (value.is_uint64()) return Given{value.as_uint64(), false, static_cast<double>(value.as_uint64())};
  if (value.is_double()) return Given{value.as_double(), false, value.as_double()};
  if (!value.is_string()) return std::nullopt;
  const std::string_view text = value.as_string();
  const auto whole = [&](auto out) -> std::optional<Given> {
    const auto read = std::from_chars(text.data(), text.data() + text.size(), out);
    if (text.empty() || read.ec != std::errc() || read.ptr != text.data() + text.size()) return std::nullopt;
    return Given{out, true, static_cast<double>(out)};
  };
  if (auto out = whole(std::int64_t{0})) return out;
  if (auto out = whole(std::uint64_t{0})) return out;
  if (const auto number = parse_number(text)) return Given{*number, true, *number};
  return std::nullopt;
}

// The Java class Elasticsearch's parser reads a type's value as, in a coerce refusal.
std::string_view java_class(std::string_view type) {
  if (type == "short") return "Short";
  if (type == "long") return "Long";
  if (type == "double") return "Double";
  if (type == "float" || type == "half_float") return "Float";
  return "Integer";
}

// Java's Instant.toString, as a date_nanos refusal names a date: the milliseconds left out when they are 0.
std::string instant_text(std::int64_t milliseconds) {
  auto text = format_date(milliseconds);
  if (text.ends_with(".000Z")) text.replace(text.size() - 5, 5, "Z");
  return text;
}

// The last millisecond date_nanos holds: 2262-04-11T23:47:16.854775807 is a long's nanoseconds.
constexpr std::int64_t kLastNanosMillis = 9223372036854;

std::int64_t days_from_civil(std::int64_t year, int month, int day) {
  year -= month <= 2;
  const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
  const std::int64_t of_era = year - era * 400;
  const std::int64_t of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const std::int64_t days = of_era * 365 + of_era / 4 - of_era / 100 + of_year;
  return era * 146097 + days - 719468;
}

int days_in_month(int year, int month) {
  static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  return month == 2 && leap ? 29 : kDays[month - 1];
}

// Reads a source's values under a mapping. Writing (strict) refuses what it cannot read and adds what dynamic mapping
// adds; reading leaves either out.
class Walker {
 public:
  Walker(const Mapping& mapping, bool writing) : _mapping(mapping), _writing(writing) {
    for (const auto& field : mapping.fields) know(field);
  }

  void walk_root(const json::object& source) { walk_object(source, ""); }

  Decoded take() {
    Decoded out;
    out.document.values = std::move(_values);
    out.added.assign(_added.begin(), _added.end());
    return out;
  }

 private:
  void know(const MappedField& field) {
    _by_name[field.name] = &field;
    if (!field.parent.empty()) {
      _multi[field.parent].push_back(&field);
      return;
    }
    for (std::size_t dot = field.name.find('.'); dot != std::string::npos; dot = field.name.find('.', dot + 1)) _objects.insert(field.name.substr(0, dot));
  }

  void walk_object(const json::object& object, const std::string& prefix) {
    for (const auto& member : object) {
      const std::string_view key = member.key();
      if (!_writing) {
        try {
          member_at(prefix, key, member.value());
        } catch (const EsError&) {
          // left out of the index; the source keeps it
        }
      } else {
        member_at(prefix, key, member.value());
      }
    }
  }

  void member_at(const std::string& prefix, std::string_view key, const json::value& value) {
    if (prefix.empty() && key.starts_with('_'))
      refuse(kDocument, "Field [" + std::string(key) + "] is a metadata field and cannot be added inside a document. Use the index API request parameters.");
    if (!well_formed(key)) refuse(kDocument, "field name [" + std::string(key) + "] is not a name");
    const auto path = join(prefix, key);
    if (depth_of(path) > kMaxDepth)
      refuse(kDocument, "Limit of mapping depth [" + std::to_string(kMaxDepth) + "] has been exceeded due to field [" + path + "]");
    value_at(path, value);
  }

  void value_at(const std::string& path, const json::value& value) {
    if (value.is_null()) return;
    if (value.is_object()) {
      if (const auto found = _by_name.find(path); found != _by_name.end())
        refuse(kDocument, "failed to parse field [" + path + "] of type [" + found->second->type + "]: an object, not a value");
      walk_object(value.as_object(), path);
      return;
    }
    if (value.is_array()) {
      for (const auto& element : value.as_array()) {
        if (!_writing) {
          try {
            value_at(path, element);
          } catch (const EsError&) {
            // left out of the index
          }
        } else {
          value_at(path, element);
        }
      }
      return;
    }
    leaf(path, value);
  }

  void leaf(const std::string& path, const json::value& value) {
    auto found = _by_name.find(path);
    if (found == _by_name.end()) {
      if (_objects.contains(path))
        refuse(kDocument, "object mapping for [" + path + "] tried to parse field [" + path + "] as object, but found a concrete value");
      if (!_writing) return;
      const auto dynamic = _mapping.dynamic.value_or(Dynamic::kTrue);
      if (dynamic == Dynamic::kFalse) return;
      for (std::size_t dot = path.find('.'); dot != std::string::npos; dot = path.find('.', dot + 1)) {
        if (const auto above = _by_name.find(std::string_view(path.data(), dot)); above != _by_name.end())
          refuse(kDocument, "Could not dynamically add mapping for field [" + path + "]. Existing mapping for [" + above->first +
                                "] must be of type object but found [" + above->second->type + "].");
      }
      if (dynamic == Dynamic::kStrict) {
        const auto dot = path.rfind('.');
        const std::string within = dot == std::string::npos ? "_doc" : path.substr(0, dot);
        refuse(kStrict, "mapping set to strict, dynamic introduction of [" + (dot == std::string::npos ? path : path.substr(dot + 1)) + "] within [" + within +
                            "] is not allowed");
      }
      add_dynamic(path, value);
      found = _by_name.find(path);
    }
    std::vector<std::pair<std::string, schema::Value>> values;
    emit(*found->second, value, _writing, values);
    if (const auto multi = _multi.find(path); multi != _multi.end())
      for (const auto* field : multi->second) emit(*field, value, _writing, values);
    for (auto& each : values) _values.push_back(std::move(each));
  }

  void add(MappedField field) {
    if (field.name.size() > schema::kMaxFieldName)
      refuse(kDocument, "field name [" + field.name + "] is longer than " + std::to_string(schema::kMaxFieldName) + " bytes");
    if (_mapping.fields.size() + _added.size() >= schema::kMaxFields)
      refuse(kIllegal, "Limit of total fields [" + std::to_string(schema::kMaxFields) + "] has been exceeded while adding new fields");
    _added.push_back(std::move(field));
    know(_added.back());
  }

  void add_dynamic(const std::string& path, const json::value& value) {
    const auto field = [&](std::string type) {
      return MappedField{
          .name = path, .type = std::move(type), .parent = "", .analyzer = "", .normalizer = "", .ignore_above = std::nullopt, .store = false, .coerce = true};
    };
    if (value.is_string()) {
      const std::string_view text = value.as_string();
      if (text.size() >= 10 && text[4] == '-' && text[7] == '-' && parse_date(text)) {
        add(field("date"));
        return;
      }
      add(field("text"));
      add(MappedField{
          .name = path + ".keyword", .type = "keyword", .parent = path, .analyzer = "", .normalizer = "", .ignore_above = 256, .store = false, .coerce = true});
    } else if (value.is_bool()) {
      add(field("boolean"));
    } else if (value.is_int64() || value.is_uint64()) {
      add(field("long"));
    } else {
      add(field("float"));
    }
  }

  static std::string text_of(const json::value& value) {
    if (value.is_string()) return std::string(value.as_string());
    if (value.is_bool()) return value.as_bool() ? "true" : "false";
    if (value.is_int64()) return std::to_string(value.as_int64());
    if (value.is_uint64()) return std::to_string(value.as_uint64());
    return number_text(value.as_double());
  }

  static void emit(const MappedField& field, const json::value& value, bool writing, std::vector<std::pair<std::string, schema::Value>>& out) {
    const auto unreadable = [&](const std::string& why) -> void {
      refuse(kDocument, "failed to parse field [" + field.name + "] of type [" + field.type + "]: " + why + ", given " + text_json(value));
    };
    // Elasticsearch's own reason, under fintand's wrapper.
    const auto refused = [&](const std::string& reason) -> void {
      refuse(kDocument, "failed to parse field [" + field.name + "] of type [" + field.type + "]: " + reason);
    };
    switch (kind_or_refuse(field, kDocument)) {
      case Kind::kText:
        out.emplace_back(field.name, text_of(value));
        return;
      case Kind::kKeyword: {
        auto text = text_of(value);
        if (field.ignore_above && code_points(text) > *field.ignore_above) return;
        if (const auto bytes = analysis::analyse_keyword(text, field.normalizer == "lowercase").size(); bytes > analysis::kMaxTermBytes)
          refuse(kDocument,
                 "Document contains at least one immense term in field=\"" + field.name + "\" (whose UTF8 encoding is longer than the max length " +
                     std::to_string(analysis::kMaxTermBytes) + "), all of which were skipped. Please correct the analyzer to not produce such terms. " +
                     "original message: bytes can be at most " + std::to_string(analysis::kMaxTermBytes) + " in length; got " + std::to_string(bytes));
        out.emplace_back(field.name, std::move(text));
        return;
      }
      case Kind::kWildcard: {
        // The whole value, of any length: a wildcard field keeps trigrams, not the value as one term.
        auto text = text_of(value);
        if (field.ignore_above && code_points(text) > *field.ignore_above) return;
        out.emplace_back(field.name, std::move(text));
        return;
      }
      case Kind::kBoolean: {
        if (value.is_bool()) {
          out.emplace_back(field.name, std::string(value.as_bool() ? "true" : "false"));
          return;
        }
        if (value.is_string()) {
          const std::string_view text = value.as_string();
          if (text == "true" || text == "false" || text.empty()) {
            out.emplace_back(field.name, std::string(text == "true" ? "true" : "false"));
            return;
          }
        }
        unreadable("only [true] or [false] are allowed");
        return;
      }
      case Kind::kNumber: {
        const auto given = given_number(value);
        if (!given) {
          unreadable("not a number");
          return;
        }
        if (writing && !field.coerce && given->string) refused(std::string(java_class(field.type)) + " value passed as String");
        double number = at_precision(field.type, given->value);
        // A document taken once keeps its value at replay (B11): past the type, at its nearest finite end.
        if (!writing && !std::isfinite(number))
          number = std::copysign(field.type == "half_float" ? 65504.0 : static_cast<double>(std::numeric_limits<float>::max()), number);
        if (!std::isfinite(number)) refused("[" + field.type + "] supports only finite values, but got [" + (number > 0 ? "Infinity" : "-Infinity") + "]");
        out.emplace_back(field.name, number);
        return;
      }
      case Kind::kInteger: {
        const auto given = given_number(value);
        if (!given) {
          unreadable("not a number");
          return;
        }
        const bool unsigned_type = field.type == "unsigned_long";
        // The checks run where a document enters (B11): a document taken once is indexed as it was taken, its value
        // truncated and, past 64 bits, at the nearest end of the 64-bit type.
        if (writing && unsigned_type) {
          if (given->fractional()) refused("Value \"" + named(value) + "\" has a decimal part");
          if (!given->within(*span_of("unsigned_long")))
            refused("Value [" + named(value) + "] is out of range for unsigned long" + (given->integer() && !given->string ? "." : ""));
        } else if (writing) {
          if (!field.coerce && given->string) refused(std::string(java_class(field.type)) + " value passed as String");
          if (!field.coerce && given->fractional())
            refused(java_double(given->value) + " cannot be converted to " + std::string(java_class(field.type)) + " without data loss");
          // A byte, short or integer is read as an int first, as Elasticsearch's parser reads it, and then named as
          // that int; a long is named as given.
          const bool as_int = field.type != "long";
          if (as_int && !given->within(*span_of("integer"))) refused("Value [" + named(value) + "] is out of range for an integer");
          const auto span = *span_of(field.type);
          if (!given->within(span)) {
            const auto shown = as_int ? std::to_string(static_cast<std::int64_t>(std::trunc(given->value))) : named(value);
            refused("Value [" + shown + "] is out of range for " + std::string(span.name));
          }
        }
        if (unsigned_type)
          out.emplace_back(field.name, given->as_unsigned_long());
        else
          out.emplace_back(field.name, given->as_long());
        return;
      }
      case Kind::kDate: {
        std::optional<std::int64_t> ms;
        if (value.is_int64()) {
          ms = value.as_int64();
        } else if (value.is_uint64()) {
          if (value.as_uint64() <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) ms = static_cast<std::int64_t>(value.as_uint64());
        } else if (value.is_double()) {
          const double whole = std::trunc(value.as_double());
          if (std::isfinite(whole) && std::fabs(whole) < 9.2e18) ms = static_cast<std::int64_t>(whole);
        } else if (value.is_string()) {
          const std::string_view text = value.as_string();
          ms = parse_date(text);
          if (!ms) {
            std::int64_t epoch = 0;
            const auto read = std::from_chars(text.data(), text.data() + text.size(), epoch);
            if (!text.empty() && read.ec == std::errc() && read.ptr == text.data() + text.size()) ms = epoch;
          }
        }
        if (!ms) {
          unreadable("not a date in strict_date_optional_time||epoch_millis");
          return;
        }
        if (writing && field.type == "date_nanos") {
          if (*ms < 0) refused("date[" + instant_text(*ms) + "] is before the epoch in 1970 and cannot be stored in nanosecond resolution");
          if (*ms > kLastNanosMillis)
            refused("date[" + instant_text(*ms) + "] is after 2262-04-11T23:47:16.854775807 and cannot be stored in nanosecond resolution");
        }
        out.emplace_back(field.name, schema::Time{*ms});
        return;
      }
    }
  }

  const Mapping& _mapping;
  bool _writing;
  std::map<std::string, const MappedField*, std::less<>> _by_name;
  std::map<std::string, std::vector<const MappedField*>, std::less<>> _multi;  // by parent
  std::set<std::string, std::less<>> _objects;                                 // paths that are objects
  std::deque<MappedField> _added;                                              // its elements stay where they are
  std::vector<std::pair<std::string, schema::Value>> _values;
};

}  // namespace

schema::Field field_of(const MappedField& field) {
  schema::Field out{.name = field.name, .type = schema::FieldType::kText, .stored = field.store, .analyser = {}, .fold_keyword = false};
  switch (kind_or_refuse(field, kMapper)) {
    case Kind::kText:
      out.analyser.fold = field.analyzer != "whitespace";
      if (field.analyzer == "english") out.analyser.stemming = analysis::Stemming::kEnglish;
      break;
    case Kind::kKeyword:
      out.type = schema::FieldType::kKeyword;
      out.fold_keyword = field.normalizer == "lowercase";
      break;
    case Kind::kBoolean:
      out.type = schema::FieldType::kKeyword;
      break;
    case Kind::kNumber:
      out.type = schema::FieldType::kNumber;
      break;
    case Kind::kInteger:
      out.type = field.type == "unsigned_long" ? schema::FieldType::kUnsignedLong : schema::FieldType::kLong;
      break;
    case Kind::kDate:
      out.type = schema::FieldType::kTime;
      break;
    case Kind::kWildcard:
      out.type = schema::FieldType::kWildcard;
      out.stored = true;  // its matches are checked on the value
      break;
  }
  return out;
}

std::vector<schema::Field> fields_of(const Mapping& mapping) {
  std::vector<schema::Field> out;
  out.reserve(mapping.fields.size());
  for (const auto& field : mapping.fields) out.push_back(field_of(field));
  return out;
}

Mapping parse_mapping(const json::value& body) {
  if (!body.is_object()) refuse(kMapper, "a mapping is a JSON object");
  Mapping out;
  for (const auto& member : body.as_object()) {
    if (member.key() == "dynamic")
      out.dynamic = parse_dynamic(member.value());
    else if (member.key() == "properties")
      parse_properties(member.value(), "", out.fields);
    else
      refuse(kMapper, "Root mapping definition has unsupported parameters: [" + std::string(member.key()) + "]");
  }
  check_fields(out.fields, kMapper);
  return out;
}

json::object to_json(const Mapping& mapping) {
  json::object root;
  if (mapping.dynamic) root["dynamic"] = dynamic_name(*mapping.dynamic);
  json::object properties;
  auto sorted = mapping.fields;
  std::sort(sorted.begin(), sorted.end(), [](const MappedField& a, const MappedField& b) { return a.name < b.name; });
  for (const auto& field : sorted) {
    if (field.parent.empty()) {
      place(properties, field.name) = leaf_json(field);
      continue;
    }
    auto& fields = place(properties, field.parent)["fields"];
    if (!fields.is_object()) fields = json::object();
    fields.as_object()[std::string_view(field.name).substr(field.parent.size() + 1)] = leaf_json(field);
  }
  root["properties"] = std::move(properties);
  return root;
}

Mapping merge(const Mapping& standing, const Mapping& update) {
  Mapping out = standing;
  if (update.dynamic) out.dynamic = update.dynamic;
  for (const auto& field : update.fields) {
    const auto found = std::find_if(out.fields.begin(), out.fields.end(), [&](const MappedField& each) { return each.name == field.name; });
    if (found == out.fields.end()) {
      out.fields.push_back(field);
    } else if (*found != field) {
      auto same = *found;
      same.coerce = field.coerce;
      if (same == field) {  // coerce may change, as Elasticsearch's is updateable
        found->coerce = field.coerce;
        continue;
      }
      if (found->type != field.type) refuse(kIllegal, "mapper [" + field.name + "] cannot be changed from type [" + found->type + "] to [" + field.type + "]");
      refuse(kIllegal, "Mapper for [" + field.name + "] conflicts with existing mapper");
    }
  }
  check_fields(out.fields, kIllegal);
  return out;
}

std::string encode_mapping(const Mapping& mapping) {
  json::object root;
  if (mapping.dynamic) root["dynamic"] = dynamic_name(*mapping.dynamic);
  json::array fields;
  for (const auto& field : mapping.fields) {
    json::object each = leaf_json(field);
    each["name"] = field.name;
    if (!field.parent.empty()) each["parent"] = field.parent;
    fields.push_back(std::move(each));
  }
  root["fields"] = std::move(fields);
  const auto bytes = json::to_bytes(root);
  return std::string(bytes.begin(), bytes.end());
}

Mapping decode_mapping(std::string_view bytes) {
  const auto malformed = [] { refuse(kMapper, "a stored mapping is not of its format"); };
  const auto root = json::parse(bytes);
  if (!root || !root->is_object()) malformed();
  Mapping out;
  for (const auto& member : root->as_object()) {
    if (member.key() == "dynamic") {
      out.dynamic = parse_dynamic(member.value());
      continue;
    }
    if (member.key() != "fields" || !member.value().is_array()) malformed();
    for (const auto& each : member.value().as_array()) {
      if (!each.is_object()) malformed();
      const auto& object = each.as_object();
      const auto text = [&](std::string_view key) -> std::string {
        const auto* value = object.if_contains(key);
        if (value == nullptr) return "";
        if (!value->is_string()) malformed();
        return std::string(value->as_string());
      };
      MappedField field{.name = text("name"),
                        .type = text("type"),
                        .parent = text("parent"),
                        .analyzer = text("analyzer"),
                        .normalizer = text("normalizer"),
                        .ignore_above = std::nullopt,
                        .store = false,
                        .coerce = true};
      if (const auto* above = object.if_contains("ignore_above")) {
        if (!above->is_uint64() && !(above->is_int64() && above->as_int64() >= 0)) malformed();
        field.ignore_above = above->to_number<std::uint64_t>();
      }
      if (const auto* store = object.if_contains("store")) {
        if (!store->is_bool()) malformed();
        field.store = store->as_bool();
      }
      if (const auto* coerce = object.if_contains("coerce")) {
        if (!coerce->is_bool()) malformed();
        field.coerce = coerce->as_bool();
      }
      if (field.name.empty() || !kind_of(field.type)) malformed();
      out.fields.push_back(std::move(field));
    }
  }
  check_fields(out.fields, kMapper);
  return out;
}

Decoded decode_source(const json::value& source, const Mapping& mapping) {
  if (!source.is_object()) refuse(kDocument, "a document's source is a JSON object");
  Walker walker(mapping, true);
  walker.walk_root(source.as_object());
  return walker.take();
}

schema::Document read_source(std::string_view source, const Mapping& mapping) {
  const auto parsed = json::parse(source);
  if (!parsed || !parsed->is_object()) return {};
  Walker walker(mapping, false);
  walker.walk_root(parsed->as_object());
  return walker.take().document;
}

std::optional<std::int64_t> parse_date(std::string_view text, bool round_up) {
  std::size_t at = 0;
  const auto digits = [&](std::size_t count, int& out) {
    if (at + count > text.size()) return false;
    int value = 0;
    for (std::size_t i = 0; i < count; ++i) {
      const char c = text[at + i];
      if (c < '0' || c > '9') return false;
      value = value * 10 + (c - '0');
    }
    at += count;
    out = value;
    return true;
  };
  const auto next = [&](char c) {
    if (at < text.size() && text[at] == c) {
      ++at;
      return true;
    }
    return false;
  };
  int year = 0, month = 1, day = 1, hour = 0, minute = 0, second = 0, millis = 0, offset = 0;
  // How much of the time is given: none, the hour, the minute, the second, the fraction.
  int given = 0;
  if (!digits(4, year)) return std::nullopt;
  if (next('-')) {
    if (!digits(2, month)) return std::nullopt;
    if (next('-')) {
      if (!digits(2, day)) return std::nullopt;
      if (next('T')) {
        if (!digits(2, hour)) return std::nullopt;
        given = 1;
        if (next(':')) {
          if (!digits(2, minute)) return std::nullopt;
          given = 2;
          if (next(':')) {
            if (!digits(2, second)) return std::nullopt;
            given = 3;
            if (next('.')) {
              given = 4;
              std::size_t count = 0;
              while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
                if (count < 3) millis = millis * 10 + (text[at] - '0');
                ++count;
                ++at;
              }
              if (count == 0 || count > 9) return std::nullopt;
              for (std::size_t i = count; i < 3; ++i) millis *= 10;
            }
          }
        }
        if (!next('Z') && at < text.size()) {
          const int sign = text[at] == '+' ? 1 : text[at] == '-' ? -1 : 0;
          if (sign == 0) return std::nullopt;
          ++at;
          int hours = 0, minutes = 0;
          if (!digits(2, hours)) return std::nullopt;
          if (next(':')) {
            if (!digits(2, minutes)) return std::nullopt;
          } else if (at < text.size() && !digits(2, minutes)) {
            return std::nullopt;
          }
          if (hours > 23 || minutes > 59) return std::nullopt;
          offset = sign * (hours * 60 + minutes);
        }
      }
    }
  }
  if (at != text.size()) return std::nullopt;
  if (round_up) {
    if (given < 1) hour = 23;
    if (given < 2) minute = 59;
    if (given < 3) second = 59;
    if (given < 4) millis = 999;
  }
  if (month < 1 || month > 12 || day < 1 || day > days_in_month(year, month) || hour > 23 || minute > 59 || second > 59) return std::nullopt;
  const std::int64_t seconds = days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second - static_cast<std::int64_t>(offset) * 60;
  return seconds * 1000 + millis;
}

std::string format_date(std::int64_t milliseconds) {
  auto days = milliseconds / 86400000;
  auto rest = milliseconds % 86400000;
  if (rest < 0) {
    rest += 86400000;
    --days;
  }
  // Howard Hinnant's civil_from_days.
  days += 719468;
  const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const auto day_of_era = days - era * 146097;
  const auto year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
  const auto day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const auto shifted = (5 * day_of_year + 2) / 153;
  const auto day = day_of_year - (153 * shifted + 2) / 5 + 1;
  const auto month = shifted < 10 ? shifted + 3 : shifted - 9;
  const auto year = year_of_era + era * 400 + (month <= 2 ? 1 : 0);
  // The year as strict_date_optional_time prints it: four digits at least, a plus sign past 9999, a minus sign before 0.
  // A long's milliseconds reach years of nine digits, so out holds every date; it is sized for seven long longs at
  // their widest all the same.
  const char* const sign = year > 9999 ? "+" : year < 0 ? "-" : "";
  char out[160];
  std::snprintf(out, sizeof out, "%s%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%03lldZ", sign, static_cast<long long>(year < 0 ? -year : year),
                static_cast<long long>(month), static_cast<long long>(day), static_cast<long long>(rest / 3600000), static_cast<long long>(rest / 60000 % 60),
                static_cast<long long>(rest / 1000 % 60), static_cast<long long>(rest % 1000));
  return out;
}

double at_precision(std::string_view type, double value) {
  if ((type != "float" && type != "half_float") || std::isnan(value)) return value;
  // A float's nearest, without casting a double past the float's range: from FLT_MAX and half its last step on, the
  // nearest is infinite (FLT_MAX's last digit is odd, so the tie goes up).
  constexpr double kFloatMax = std::numeric_limits<float>::max();
  const double past_float = kFloatMax + std::ldexp(1.0, 103);
  const double magnitude = std::fabs(value);
  double rounded = magnitude >= past_float ? std::numeric_limits<double>::infinity()
                   : magnitude > kFloatMax ? kFloatMax
                                           : static_cast<double>(static_cast<float>(magnitude));
  if (type == "half_float" && std::isfinite(rounded)) {
    if (rounded >= 65520.0) {
      rounded = std::numeric_limits<double>::infinity();
    } else {
      int exponent = 0;
      std::frexp(rounded, &exponent);
      const double step = std::ldexp(1.0, std::max(exponent - 1, -14) - 10);
      rounded = std::nearbyint(rounded / step) * step;  // ties to even, in the default rounding mode
    }
  }
  return std::copysign(rounded, value);
}

std::optional<QueryNumber> query_number(const MappedField& field, const json::value& value, bool bound) {
  const auto given = given_number(value);
  if (!given) return std::nullopt;
  QueryNumber out;
  if (kind_of(field.type) == Kind::kNumber) {
    const double as_float = at_precision("float", given->value);
    if (field.type != "double" && !std::isfinite(as_float))
      refuse(kIllegal, "[" + field.type + "] supports only finite values, but got [" + (as_float > 0 ? "Infinity" : "-Infinity") + "]");
    out.value = bound && field.type != "double" ? as_float : at_precision(field.type, given->value);
    return out;
  }
  out.value = std::visit([](auto number) { return query::Number(number); }, given->number);
  out.fraction = given->fractional();
  const bool unsigned_type = field.type == "unsigned_long";
  const auto span = *span_of(unsigned_type ? "unsigned_long" : field.type == "long" ? "long" : "integer");
  if (!given->within(span)) {
    out.beyond = "Value [" + named(value) + "] is out of range for " + std::string(span.name);
    out.refused = !unsigned_type;
  }
  return out;
}

}  // namespace fintan::server

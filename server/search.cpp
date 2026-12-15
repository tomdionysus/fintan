//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/search.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fintan::server {

namespace {

namespace json = dannan::json;

// The deepest a query nests, and the most queries one search holds (Elasticsearch's indices.query.bool.max_nested_depth
// and indices.query.bool.max_clause_count).
constexpr std::size_t kMaxNesting = 30;
constexpr std::size_t kMaxClauses = 4096;

EsError parsing(const std::string& reason) { return EsError("parsing_exception", reason); }
EsError unsupported(const std::string& reason) { return EsError("illegal_argument_exception", reason); }

std::string text_of(const json::value& value) {
  const auto bytes = json::to_bytes(value);
  return std::string(bytes.begin(), bytes.end());
}

// The queries Elasticsearch has that fintand does not answer yet: refused as unsupported, not as unknown.
constexpr std::string_view kNotYet[] = {"query_string",
                                        "simple_query_string",
                                        "match_phrase_prefix",
                                        "match_bool_prefix",
                                        "combined_fields",
                                        "dis_max",
                                        "function_score",
                                        "script_score",
                                        "script",
                                        "nested",
                                        "has_child",
                                        "has_parent",
                                        "parent_id",
                                        "boosting",
                                        "more_like_this",
                                        "intervals",
                                        "span_term",
                                        "span_near",
                                        "span_or",
                                        "span_not",
                                        "span_first",
                                        "span_multi",
                                        "span_containing",
                                        "span_within",
                                        "field_masking_span",
                                        "wrapper",
                                        "pinned",
                                        "distance_feature",
                                        "rank_feature",
                                        "terms_set",
                                        "knn",
                                        "percolate",
                                        "geo_bounding_box",
                                        "geo_distance",
                                        "geo_polygon",
                                        "geo_shape",
                                        "shape",
                                        "sparse_vector",
                                        "semantic",
                                        "text_expansion",
                                        "rule",
                                        "type"};

// The search body's keys Elasticsearch has that fintand does not take yet.
constexpr std::string_view kBodyNotYet[] = {"highlight", "post_filter", "script_fields", "docvalue_fields", "stored_fields", "fields",           "suggest",
                                            "collapse",  "rescore",     "min_score",     "indices_boost",   "pit",           "runtime_mappings", "knn",
                                            "rank",      "slice",       "stats",         "terminate_after", "ext",           "retriever"};

bool among(std::string_view name, std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), name) != names.end(); }

template <std::size_t N>
bool among(std::string_view name, const std::string_view (&names)[N]) {
  return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

// A field's kind as the library's queries see it, from its Elasticsearch type; none for a field the mapping lacks.
enum class Kind { kNone, kText, kKeyword, kBoolean, kNumber, kDate };

const MappedField* field_in(const Mapping& mapping, std::string_view name) {
  for (const auto& field : mapping.fields)
    if (field.name == name) return &field;
  return nullptr;
}

Kind kind_of(const Mapping& mapping, std::string_view name) {
  const auto* field = field_in(mapping, name);
  if (field == nullptr) return Kind::kNone;
  const auto& type = field->type;
  if (type == "text" || type == "match_only_text") return Kind::kText;
  if (type == "keyword") return Kind::kKeyword;
  if (type == "boolean") return Kind::kBoolean;
  if (type == "date" || type == "date_nanos") return Kind::kDate;
  return Kind::kNumber;
}

std::optional<double> number_of(const json::value& value) {
  if (value.is_int64()) return static_cast<double>(value.as_int64());
  if (value.is_uint64()) return static_cast<double>(value.as_uint64());
  if (value.is_double()) return value.as_double();
  if (value.is_string()) {
    const std::string_view text = value.as_string();
    double out = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    if (!text.empty() && error == std::errc() && end == text.data() + text.size() && std::isfinite(out)) return out;
  }
  return std::nullopt;
}

std::optional<std::uint64_t> count_of(const json::value& value) {
  if (value.is_uint64()) return value.as_uint64();
  if (value.is_int64() && value.as_int64() >= 0) return static_cast<std::uint64_t>(value.as_int64());
  if (value.is_string()) {
    const std::string_view text = value.as_string();
    std::uint64_t out = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    if (!text.empty() && error == std::errc() && end == text.data() + text.size()) return out;
  }
  return std::nullopt;
}

std::uint64_t count(const json::value& value, std::string_view name) {
  const auto out = count_of(value);
  if (!out) throw unsupported("[" + std::string(name) + "] must be a whole number of zero or more, not [" + text_of(value) + "]");
  return *out;
}

std::string string_of(const json::value& value, std::string_view what) {
  if (!value.is_string()) throw parsing("[" + std::string(what) + "] must be a string, not [" + text_of(value) + "]");
  return std::string(value.as_string());
}

bool flag(const json::value& value, std::string_view what) {
  if (value.is_bool()) return value.as_bool();
  if (value.is_string() && (value.as_string() == "true" || value.as_string() == "false")) return value.as_string() == "true";
  throw parsing("[" + std::string(what) + "] must be true or false, not [" + text_of(value) + "]");
}

const json::object& object_of(const json::value& value, std::string_view what) {
  if (!value.is_object()) throw parsing("[" + std::string(what) + "] must be an object, not [" + text_of(value) + "]");
  return value.as_object();
}

void check_boost(const json::value& value) {
  const auto boost = number_of(value);
  if (!boost || *boost != 1) throw unsupported("boost [" + text_of(value) + "] is not supported by fintand yet: its scores are not weighted");
}

// A value as a term's text: a string as it is, true or false, a number as JSON writes it.
std::string term_text(const json::value& value, std::string_view field) {
  if (value.is_string()) return std::string(value.as_string());
  if (value.is_bool()) return value.as_bool() ? "true" : "false";
  if (value.is_number()) return text_of(value);
  throw parsing("[" + std::string(field) + "]: a string, number or boolean value, not [" + text_of(value) + "]");
}

double number_value(const json::value& value, std::string_view field) {
  const auto out = number_of(value);
  if (!out) throw unsupported("failed to read [" + text_of(value) + "] as a number for the field [" + std::string(field) + "]");
  return *out;
}

// A date's milliseconds since the Unix epoch, from strict_date_optional_time or epoch_millis.
double date_value(const json::value& value, std::string_view field) {
  if (const auto millis = number_of(value)) return *millis;
  if (value.is_string()) {
    const std::string_view text = value.as_string();
    if (const auto millis = parse_date(text)) return static_cast<double>(*millis);
    if (text.starts_with("now") || text.find("||") != std::string_view::npos)
      throw unsupported("date math [" + std::string(text) + "] on the field [" + std::string(field) + "] is not supported by fintand yet");
  }
  throw unsupported("failed to parse date field [" + text_of(value) + "] of [" + std::string(field) +
                    "] with format [strict_date_optional_time||epoch_millis]");
}

std::string boolean_text(const json::value& value, std::string_view field) {
  if (value.is_bool()) return value.as_bool() ? "true" : "false";
  if (value.is_string() && (value.as_string() == "true" || value.as_string() == "false")) return std::string(value.as_string());
  throw unsupported("Can't parse boolean value [" + term_text(value, field) + "] of the field [" + std::string(field) + "], expected [true] or [false]");
}

query::Query equal(const std::string& field, double value) { return query::Query{query::Range{field, query::Bound{value, true}, query::Bound{value, true}}}; }

// The query asking a field for one value, not analysed: a term, or on a number or date field an equality range.
query::Query value_query(const Mapping& mapping, const std::string& field, const json::value& value) {
  switch (kind_of(mapping, field)) {
    case Kind::kNumber:
      return equal(field, number_value(value, field));
    case Kind::kDate:
      return equal(field, date_value(value, field));
    case Kind::kBoolean:
      return query::Query{query::Term{field, boolean_text(value, field)}};
    default:
      return query::Query{query::Term{field, term_text(value, field)}};
  }
}

query::Query nothing() {
  return query::Query{query::Bool{.must = {}, .filter = {}, .should = {}, .must_not = {query::Query{query::Bool{}}}, .minimum_should_match = {}}};
}

// A field query's one field and its value, given bare or as an object of options holding it under `value_key`.
struct FieldClause {
  std::string field;
  const json::value* value = nullptr;
  const json::object* options = nullptr;
};

FieldClause field_clause(const json::value& body, std::string_view name, std::initializer_list<std::string_view> value_keys) {
  const auto& object = object_of(body, name);
  if (object.size() != 1) throw parsing("[" + std::string(name) + "] query takes one field, not " + std::to_string(object.size()));
  const auto& [field, inner] = *object.begin();
  FieldClause clause{.field = std::string(field), .value = &inner, .options = nullptr};
  if (inner.is_object()) {
    clause.options = &inner.as_object();
    clause.value = nullptr;
    for (const auto key : value_keys)
      if (const auto* value = clause.options->if_contains(key)) clause.value = value;
    if (clause.value == nullptr) throw parsing("[" + std::string(name) + "] query on [" + clause.field + "] has no value");
  }
  return clause;
}

// Refuses an option the query does not take; boost must be 1, and case_insensitive false.
void check_options(const json::object* options, std::string_view name, std::initializer_list<std::string_view> taken) {
  if (options == nullptr) return;
  for (const auto& [key, value] : *options) {
    if (key == "boost") {
      check_boost(value);
    } else if (key == "case_insensitive") {
      if (flag(value, key)) throw unsupported("[" + std::string(name) + "] query's case_insensitive is not supported by fintand yet");
    } else if (!among(key, taken)) {
      throw parsing("[" + std::string(name) + "] query does not support [" + std::string(key) + "]");
    }
  }
}

// How many edits a fuzzy query's fuzziness allows for the value: 0 to 2, or AUTO by its length in code points.
unsigned edits_of(const json::value& fuzziness, std::string_view value) {
  std::size_t length = 0;
  for (const auto byte : value) length += (static_cast<unsigned char>(byte) & 0xC0) != 0x80 ? 1 : 0;
  if (fuzziness.is_string() && fuzziness.as_string().starts_with("AUTO")) {
    std::string_view text = fuzziness.as_string();
    std::size_t low = 3;
    std::size_t high = 6;
    if (text.size() > 4) {
      const auto comma = text.find(',');
      if (text[4] != ':' || comma == std::string_view::npos) throw unsupported("fuzziness [" + std::string(text) + "]: AUTO or AUTO:low,high");
      const auto read = [&](std::string_view part) {
        std::size_t out = 0;
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), out);
        if (part.empty() || error != std::errc() || end != part.data() + part.size()) throw unsupported("fuzziness [" + std::string(text) + "]: AUTO:low,high");
        return out;
      };
      low = read(text.substr(5, comma - 5));
      high = read(text.substr(comma + 1));
    }
    return length < low ? 0 : length < high ? 1 : 2;
  }
  const auto edits = number_of(fuzziness);
  if (!edits || (*edits != 0 && *edits != 1 && *edits != 2)) throw unsupported("fuzziness [" + text_of(fuzziness) + "]: 0, 1, 2 or AUTO");
  return static_cast<unsigned>(*edits);
}

class QueryReader {
 public:
  explicit QueryReader(const Mapping& mapping) : _mapping(mapping) {}

  query::Query read(const json::value& value, std::size_t depth = 0) {
    if (depth > kMaxNesting) throw parsing("the query nests deeper than " + std::to_string(kMaxNesting));
    if (++_clauses > kMaxClauses) throw unsupported("the search holds more than " + std::to_string(kMaxClauses) + " queries");
    if (!value.is_object()) throw parsing("a query must be an object, not [" + text_of(value) + "]");
    const auto& object = value.as_object();
    if (object.empty()) throw parsing("query malformed, empty clause found");
    if (object.size() != 1)
      throw parsing("[" + std::string(std::next(object.begin())->key()) + "] malformed query, expected [END_OBJECT] but found [FIELD_NAME]");
    const auto& [name, body] = *object.begin();
    return node(name, body, depth);
  }

 private:
  query::Query node(std::string_view name, const json::value& body, std::size_t depth) {
    if (name == "match_all" || name == "match_none") {
      check_options(&object_of(body, name), name, {"_name"});
      return name == "match_all" ? query::Query{query::Bool{}} : nothing();
    }
    if (name == "term") {
      const auto clause = field_clause(body, name, {"value"});
      check_options(clause.options, name, {"value"});
      return value_query(_mapping, clause.field, *clause.value);
    }
    if (name == "terms") return terms(body);
    if (name == "match" || name == "match_phrase") {
      const auto clause = field_clause(body, name, {"query"});
      if (clause.options != nullptr) {
        check_options(clause.options, name, {"query", "operator", "zero_terms_query", "auto_generate_synonyms_phrase_query", "slop"});
        if (const auto* op = clause.options->if_contains("operator")) {
          const auto text = string_of(*op, "operator");
          if (text != "or" && text != "OR") throw unsupported("[" + std::string(name) + "] query's operator [" + text + "] is not supported by fintand yet");
        }
        if (const auto* zero = clause.options->if_contains("zero_terms_query"); zero != nullptr && string_of(*zero, "zero_terms_query") != "none")
          throw unsupported("zero_terms_query [" + text_of(*zero) + "] is not supported by fintand yet");
        if (const auto* slop = clause.options->if_contains("slop"); slop != nullptr && (name != "match_phrase" || count(*slop, "slop") != 0))
          throw unsupported("[" + std::string(name) + "] query's slop [" + text_of(*slop) + "] is not supported by fintand yet");
      }
      return text_query(clause.field, *clause.value, name == "match_phrase");
    }
    if (name == "multi_match") return multi_match(body);
    if (name == "prefix" || name == "regexp") {
      const auto clause = field_clause(body, name, {"value"});
      check_options(clause.options, name, {"value", "rewrite", "flags", "max_determinized_states"});
      if (clause.options != nullptr) {
        if (clause.options->contains("rewrite")) throw unsupported("[" + std::string(name) + "] query's rewrite is not supported by fintand yet");
        if (const auto* flags = clause.options->if_contains("flags"); flags != nullptr && string_of(*flags, "flags") != "ALL")
          throw unsupported("regexp flags [" + text_of(*flags) + "] are not supported by fintand yet");
      }
      const auto value = term_text(*clause.value, clause.field);
      return name == "prefix" ? query::Query{query::Prefix{clause.field, value}} : query::Query{query::Regexp{clause.field, value}};
    }
    if (name == "wildcard") {
      const auto clause = field_clause(body, name, {"value", "wildcard"});
      check_options(clause.options, name, {"value", "wildcard"});
      return query::Query{query::Wildcard{clause.field, term_text(*clause.value, clause.field)}};
    }
    if (name == "fuzzy") return fuzzy(body);
    if (name == "range") return range(body);
    if (name == "exists") {
      const auto& object = object_of(body, name);
      check_options(&object, name, {"field", "_name"});
      const auto* field = object.if_contains("field");
      if (field == nullptr) throw parsing("[exists] must be provided with a [field]");
      return query::Query{query::Exists{string_of(*field, "field")}};
    }
    if (name == "ids") {
      const auto& object = object_of(body, name);
      check_options(&object, name, {"values", "_name"});
      query::Ids ids;
      if (const auto* values = object.if_contains("values")) {
        if (!values->is_array()) throw parsing("[ids] values must be an array");
        for (const auto& id : values->as_array()) ids.values.push_back(term_text(id, "_id"));
      }
      return query::Query{std::move(ids)};
    }
    if (name == "bool") return boolean(body, depth);
    if (name == "constant_score") {
      const auto& object = object_of(body, name);
      check_options(&object, name, {"filter", "_name"});
      const auto* filter = object.if_contains("filter");
      if (filter == nullptr) throw parsing("[constant_score] requires a 'filter' element");
      return query::Query{query::Bool{.must = {}, .filter = {read(*filter, depth + 1)}, .should = {}, .must_not = {}, .minimum_should_match = {}}};
    }
    if (among(name, kNotYet)) throw unsupported("the [" + std::string(name) + "] query is not supported by fintand yet");
    throw parsing("unknown query [" + std::string(name) + "]");
  }

  query::Query terms(const json::value& body) {
    const auto& object = object_of(body, "terms");
    const json::value* values = nullptr;
    std::string field;
    for (const auto& [key, value] : object) {
      if (key == "boost") {
        check_boost(value);
      } else if (key == "_name") {
      } else if (values != nullptr) {
        throw parsing("[terms] query does not support more than one field. Already got: [" + field + "] but also found [" + std::string(key) + "]");
      } else {
        field = key;
        values = &value;
      }
    }
    if (values == nullptr) throw parsing("[terms] query requires a field");
    if (!values->is_array()) throw unsupported("a [terms] lookup is not supported by fintand yet: give the values as an array");
    query::Bool any{.must = {}, .filter = {}, .should = {}, .must_not = {}, .minimum_should_match = 1};
    for (const auto& value : values->as_array()) any.should.push_back(value_query(_mapping, field, value));
    if (any.should.empty()) return nothing();
    return query::Query{query::Bool{.must = {}, .filter = {query::Query{std::move(any)}}, .should = {}, .must_not = {}, .minimum_should_match = {}}};
  }

  // A match or match_phrase on one field: analysed on text and keyword fields, one value on any other.
  query::Query text_query(const std::string& field, const json::value& value, bool phrase) {
    const auto kind = kind_of(_mapping, field);
    if (kind == Kind::kNumber || kind == Kind::kDate || kind == Kind::kBoolean) return value_query(_mapping, field, value);
    const auto text = term_text(value, field);
    return phrase ? query::Query{query::Phrase{field, text}} : query::Query{query::Match{field, text}};
  }

  query::Query multi_match(const json::value& body) {
    const auto& object = object_of(body, "multi_match");
    check_options(&object, "multi_match", {"query", "fields", "type", "operator", "_name"});
    const auto* text = object.if_contains("query");
    if (text == nullptr) throw parsing("[multi_match] requires query value");
    const auto* fields = object.if_contains("fields");
    if (fields == nullptr || !fields->is_array() || fields->as_array().empty())
      throw unsupported("[multi_match] without its fields is not supported by fintand yet: name them");
    auto phrase = false;
    if (const auto* type = object.if_contains("type")) {
      const auto name = string_of(*type, "type");
      if (name == "phrase")
        phrase = true;
      else if (name != "best_fields" && name != "most_fields")
        throw unsupported("[multi_match] type [" + name + "] is not supported by fintand yet");
    }
    if (const auto* op = object.if_contains("operator"); op != nullptr && string_of(*op, "operator") != "or" && string_of(*op, "operator") != "OR")
      throw unsupported("[multi_match] query's operator [" + text_of(*op) + "] is not supported by fintand yet");
    query::Bool any{.must = {}, .filter = {}, .should = {}, .must_not = {}, .minimum_should_match = 1};
    for (const auto& entry : fields->as_array()) {
      const auto field = string_of(entry, "fields");
      if (field.find('^') != std::string::npos || field.find('*') != std::string::npos)
        throw unsupported("[multi_match] field [" + field + "]: boosts and patterns are not supported by fintand yet");
      if (++_clauses > kMaxClauses) throw unsupported("the search holds more than " + std::to_string(kMaxClauses) + " queries");
      any.should.push_back(text_query(field, *text, phrase));
    }
    return query::Query{std::move(any)};
  }

  query::Query fuzzy(const json::value& body) {
    const auto clause = field_clause(body, "fuzzy", {"value"});
    check_options(clause.options, "fuzzy", {"value", "fuzziness", "prefix_length", "transpositions", "max_expansions", "rewrite"});
    query::Fuzzy out{.field = clause.field, .value = term_text(*clause.value, clause.field), .edits = 2, .prefix_length = 0, .transpositions = true};
    const json::value automatic("AUTO");
    const auto* fuzziness = clause.options != nullptr ? clause.options->if_contains("fuzziness") : nullptr;
    out.edits = edits_of(fuzziness != nullptr ? *fuzziness : automatic, out.value);
    if (clause.options != nullptr) {
      if (clause.options->contains("rewrite")) throw unsupported("[fuzzy] query's rewrite is not supported by fintand yet");
      if (const auto* prefix = clause.options->if_contains("prefix_length")) out.prefix_length = static_cast<std::size_t>(count(*prefix, "prefix_length"));
      if (const auto* transpositions = clause.options->if_contains("transpositions")) out.transpositions = flag(*transpositions, "transpositions");
    }
    return query::Query{std::move(out)};
  }

  query::Query range(const json::value& body) {
    const auto& object = object_of(body, "range");
    if (object.size() != 1) throw parsing("[range] query takes one field, not " + std::to_string(object.size()));
    const auto& [key, inner] = *object.begin();
    const std::string field(key);
    const auto& options = object_of(inner, "range");
    const auto kind = kind_of(_mapping, field);
    if (kind == Kind::kText || kind == Kind::kKeyword || kind == Kind::kBoolean)
      throw unsupported("a [range] query on the " + field_in(_mapping, field)->type + " field [" + field + "] is not supported by fintand yet");
    const auto bound = [&](const json::value& value, bool inclusive) {
      return query::Bound{kind == Kind::kDate ? date_value(value, field) : number_value(value, field), inclusive};
    };
    query::Range out{.field = field, .lower = {}, .upper = {}};
    for (const auto& [name, value] : options) {
      if (name == "gt" || name == "gte") {
        if (out.lower) throw parsing("[range] query on [" + field + "] gives its lower bound twice");
        if (!value.is_null()) out.lower = bound(value, name == "gte");
      } else if (name == "lt" || name == "lte") {
        if (out.upper) throw parsing("[range] query on [" + field + "] gives its upper bound twice");
        if (!value.is_null()) out.upper = bound(value, name == "lte");
      } else if (name == "boost") {
        check_boost(value);
      } else if (name == "format" || name == "time_zone" || name == "relation" || name == "from" || name == "to" || name == "include_lower" ||
                 name == "include_upper") {
        throw unsupported("[range] query's [" + std::string(name) + "] is not supported by fintand yet");
      } else {
        throw parsing("[range] query does not support [" + std::string(name) + "]");
      }
    }
    return query::Query{std::move(out)};
  }

  query::Query boolean(const json::value& body, std::size_t depth) {
    const auto& object = object_of(body, "bool");
    query::Bool out;
    const auto clauses = [&](const json::value& value, std::vector<query::Query>& into) {
      if (value.is_array())
        for (const auto& clause : value.as_array()) into.push_back(read(clause, depth + 1));
      else
        into.push_back(read(value, depth + 1));
    };
    for (const auto& [key, value] : object) {
      if (key == "must") {
        clauses(value, out.must);
      } else if (key == "filter") {
        clauses(value, out.filter);
      } else if (key == "should") {
        clauses(value, out.should);
      } else if (key == "must_not" || key == "mustNot") {
        clauses(value, out.must_not);
      } else if (key == "minimum_should_match") {
        const auto least = count_of(value);
        if (!least) throw unsupported("minimum_should_match [" + text_of(value) + "] is not supported by fintand yet: give a whole number");
        out.minimum_should_match = static_cast<std::size_t>(*least);
      } else if (key == "boost") {
        check_boost(value);
      } else if (key == "adjust_pure_negative" || key == "_name") {
      } else {
        throw parsing("[bool] query does not support [" + std::string(key) + "]");
      }
    }
    return query::Query{std::move(out)};
  }

  const Mapping& _mapping;
  std::size_t _clauses = 0;
};

query::SortKey sort_key(std::string_view name, const json::value* options) {
  if (name == "_doc") throw unsupported("sorting by [_doc] is not supported by fintand yet: sort by a field or _score");
  query::SortKey key{.field = name == "_score" ? "" : std::string(name), .ascending = name != "_score", .missing_first = false};
  const auto order = [&](const json::value& value) {
    const auto text = string_of(value, "order");
    if (text != "asc" && text != "desc") throw unsupported("Unknown SortOrder [" + text + "]");
    key.ascending = text == "asc";
  };
  if (options == nullptr) return key;
  if (options->is_string()) {
    order(*options);
    return key;
  }
  for (const auto& [option, value] : object_of(*options, name)) {
    if (option == "order") {
      order(value);
    } else if (option == "missing") {
      const auto text = string_of(value, "missing");
      if (text != "_first" && text != "_last") throw unsupported("a sort's missing value [" + text + "] is not supported by fintand yet: _first or _last");
      key.missing_first = text == "_first";
    } else if (option == "unmapped_type") {
    } else {
      throw unsupported("a sort's [" + std::string(option) + "] is not supported by fintand yet");
    }
  }
  return key;
}

void add_sort(const json::value& entry, std::vector<query::SortKey>& into) {
  if (entry.is_string()) {
    into.push_back(sort_key(entry.as_string(), nullptr));
    return;
  }
  const auto& object = object_of(entry, "sort");
  if (object.size() != 1) throw parsing("a sort entry names one field, not " + std::to_string(object.size()));
  into.push_back(sort_key(object.begin()->key(), &object.begin()->value()));
}

std::vector<std::string> patterns_of(const json::value& value, std::string_view what) {
  std::vector<std::string> out;
  if (value.is_array())
    for (const auto& entry : value.as_array()) out.push_back(string_of(entry, what));
  else
    out.push_back(string_of(value, what));
  return out;
}

SourceFilter source_filter(const json::value& value) {
  SourceFilter out;
  if (value.is_bool() || (value.is_string() && (value.as_string() == "true" || value.as_string() == "false"))) {
    out.enabled = flag(value, "_source");
  } else if (value.is_object()) {
    for (const auto& [key, entry] : value.as_object()) {
      if (key == "includes" || key == "include")
        out.includes = patterns_of(entry, key);
      else if (key == "excludes" || key == "exclude")
        out.excludes = patterns_of(entry, key);
      else
        throw parsing("[_source] does not support [" + std::string(key) + "]");
    }
  } else {
    out.includes = patterns_of(value, "_source");
  }
  return out;
}

// A fixed interval, a whole number and a unit (ms, s, m, h, d), in milliseconds.
std::optional<std::int64_t> fixed_interval(std::string_view text) {
  std::int64_t amount = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), amount);
  if (error != std::errc() || amount <= 0) return std::nullopt;
  const std::string_view unit(end, static_cast<std::size_t>(text.data() + text.size() - end));
  std::int64_t scale = 0;
  if (unit == "ms") scale = 1;
  if (unit == "s") scale = 1000;
  if (unit == "m") scale = 60000;
  if (unit == "h") scale = 3600000;
  if (unit == "d") scale = 86400000;
  if (scale == 0 || amount > INT64_MAX / scale) return std::nullopt;
  return amount * scale;
}

std::string field_option(const json::object& options, std::string_view kind) {
  const auto* field = options.if_contains("field");
  if (field == nullptr) throw unsupported("[" + std::string(kind) + "] aggregation needs a [field]: scripts are not supported by fintand");
  return string_of(*field, "field");
}

void check_aggregation_options(const json::object& options, std::string_view kind, std::initializer_list<std::string_view> taken) {
  for (const auto& [key, value] : options)
    if (!among(key, taken)) throw unsupported("[" + std::string(kind) + "] aggregation's [" + std::string(key) + "] is not supported by fintand yet");
}

void add_aggregation(std::string_view name, const json::value& body, const Mapping& mapping, Search& into) {
  const auto& object = object_of(body, name);
  const json::object* options = nullptr;
  std::string kind;
  for (const auto& [key, value] : object) {
    if (key == "aggs" || key == "aggregations") throw unsupported("sub-aggregations, under [" + std::string(name) + "], are not supported by fintand yet");
    if (key == "meta") throw unsupported("an aggregation's meta is not supported by fintand yet");
    if (options != nullptr)
      throw parsing("Found two aggregation type definitions in [" + std::string(name) + "]: [" + kind + "] and [" + std::string(key) + "]");
    kind = key;
    options = &object_of(value, key);
  }
  if (options == nullptr) throw parsing("Missing definition for aggregation [" + std::string(name) + "]");
  const auto field = field_option(*options, kind);
  const auto* mapped = field_in(mapping, field);
  AggregationShape shape{.kind = AggregationKind::kStats, .field_type = mapped != nullptr ? mapped->type : "", .size = 0};
  query::Aggregation aggregation{.name = std::string(name), .kind = query::StatsAggregation{field}};
  if (kind == "terms") {
    check_aggregation_options(*options, kind, {"field", "size", "shard_size", "min_doc_count", "order"});
    shape.kind = AggregationKind::kTerms;
    shape.size = 10;
    if (const auto* size = options->if_contains("size")) shape.size = static_cast<std::size_t>(count(*size, "size"));
    if (shape.size == 0 || shape.size > query::kMaxBuckets)
      throw unsupported("[size] of the [terms] aggregation [" + std::string(name) + "] must be 1 to " + std::to_string(query::kMaxBuckets));
    if (const auto* least = options->if_contains("min_doc_count"); least != nullptr && count(*least, "min_doc_count") != 1)
      throw unsupported("a [terms] aggregation's min_doc_count other than 1 is not supported by fintand yet");
    if (const auto* order = options->if_contains("order");
        order != nullptr && !(order->is_object() && order->as_object().size() == 1 && order->as_object().contains("_count") &&
                              order->as_object().at("_count") == json::value("desc")))
      throw unsupported("a [terms] aggregation's order other than {\"_count\": \"desc\"} is not supported by fintand yet");
    aggregation.kind = query::TermsAggregation{.field = field, .size = query::kMaxBuckets};
  } else if (kind == "histogram") {
    check_aggregation_options(*options, kind, {"field", "interval", "min_doc_count"});
    shape.kind = AggregationKind::kHistogram;
    const auto* interval = options->if_contains("interval");
    const auto width = interval != nullptr ? number_of(*interval) : std::nullopt;
    if (!width || !(*width > 0)) throw unsupported("[interval] of the [histogram] aggregation [" + std::string(name) + "] must be a number above 0");
    if (const auto* least = options->if_contains("min_doc_count"); least != nullptr && count(*least, "min_doc_count") != 0)
      throw unsupported("a [histogram] aggregation's min_doc_count other than 0 is not supported by fintand yet");
    aggregation.kind = query::HistogramAggregation{.field = field, .interval = *width};
  } else if (kind == "date_histogram") {
    check_aggregation_options(*options, kind, {"field", "fixed_interval", "calendar_interval", "min_doc_count", "time_zone"});
    shape.kind = AggregationKind::kDateHistogram;
    std::optional<std::int64_t> width;
    if (const auto* fixed = options->if_contains("fixed_interval")) {
      width = fixed_interval(string_of(*fixed, "fixed_interval"));
      if (!width) throw unsupported("[fixed_interval] [" + text_of(*fixed) + "]: a whole number and ms, s, m, h or d");
    } else if (const auto* calendar = options->if_contains("calendar_interval")) {
      const auto text = string_of(*calendar, "calendar_interval");
      if (text == "minute" || text == "1m") width = 60000;
      if (text == "hour" || text == "1h") width = 3600000;
      if (text == "day" || text == "1d") width = 86400000;
      if (!width) throw unsupported("[calendar_interval] [" + text + "] is not supported by fintand yet: minute, hour or day, or a fixed_interval");
    } else {
      throw unsupported("[date_histogram] aggregation [" + std::string(name) + "] needs a fixed_interval or calendar_interval");
    }
    if (const auto* least = options->if_contains("min_doc_count"); least != nullptr && count(*least, "min_doc_count") != 0)
      throw unsupported("a [date_histogram] aggregation's min_doc_count other than 0 is not supported by fintand yet");
    if (const auto* zone = options->if_contains("time_zone")) {
      const auto text = string_of(*zone, "time_zone");
      if (text != "UTC" && text != "Z" && text != "+00:00" && text != "Etc/UTC")
        throw unsupported("time_zone [" + text + "] is not supported by fintand yet: UTC");
    }
    aggregation.kind = query::DateHistogramAggregation{.field = field, .interval_milliseconds = *width};
  } else if (kind == "stats" || kind == "min" || kind == "max" || kind == "sum" || kind == "avg" || kind == "value_count") {
    check_aggregation_options(*options, kind, {"field"});
    shape.kind = kind == "stats" ? AggregationKind::kStats
                 : kind == "min" ? AggregationKind::kMin
                 : kind == "max" ? AggregationKind::kMax
                 : kind == "sum" ? AggregationKind::kSum
                 : kind == "avg" ? AggregationKind::kAvg
                                 : AggregationKind::kValueCount;
  } else {
    throw unsupported("the [" + kind + "] aggregation is not supported by fintand yet");
  }
  into.request.aggregations.push_back(std::move(aggregation));
  into.shapes.push_back(shape);
}

query::SortValue cursor_value(const json::value& value) {
  if (value.is_null()) return std::monostate{};
  if (const auto number = number_of(value); number && !value.is_string()) return *number;
  if (value.is_string()) return std::string(value.as_string());
  if (value.is_bool()) return std::string(value.as_bool() ? "true" : "false");
  throw unsupported("search_after value [" + text_of(value) + "]: a number, a string or null");
}

}  // namespace

query::Query parse_query(const dannan::json::value& query, const Mapping& mapping) { return QueryReader(mapping).read(query); }

Search parse_search(const dannan::json::value& body, const Mapping& mapping) {
  Search out;
  out.request.query = query::Query{query::Bool{}};
  if (body.is_null()) return out;
  const auto& object = object_of(body, "search");
  QueryReader queries(mapping);
  const json::value* after = nullptr;
  auto aggregations_given = false;
  for (const auto& [key, value] : object) {
    if (key == "query") {
      out.request.query = queries.read(value);
    } else if (key == "from") {
      out.request.from = static_cast<std::size_t>(count(value, key));
    } else if (key == "size") {
      out.request.size = static_cast<std::size_t>(count(value, key));
    } else if (key == "sort") {
      out.sorted = true;
      if (value.is_array())
        for (const auto& entry : value.as_array()) add_sort(entry, out.request.sort);
      else
        add_sort(value, out.request.sort);
    } else if (key == "search_after") {
      after = &value;
    } else if (key == "aggs" || key == "aggregations") {
      if (aggregations_given) throw parsing("Found two aggregation definitions: aggs and aggregations");
      aggregations_given = true;
      for (const auto& [name, definition] : object_of(value, key)) add_aggregation(name, definition, mapping, out);
    } else if (key == "_source") {
      out.source = source_filter(value);
    } else if (key == "version") {
      out.version = flag(value, key);
    } else if (key == "seq_no_primary_term") {
      out.seq_no_primary_term = flag(value, key);
    } else if (key == "track_total_hits" || key == "timeout" || key == "track_scores") {
    } else if ((key == "explain" || key == "profile") && !flag(value, key)) {
    } else if (key == "explain" || key == "profile" || among(key, kBodyNotYet)) {
      throw unsupported("[" + std::string(key) + "] is not supported by fintand yet");
    } else {
      throw parsing("Unknown key for a " +
                    std::string(value.is_object()  ? "START_OBJECT"
                                : value.is_array() ? "START_ARRAY"
                                                   : "VALUE") +
                    " in [" + std::string(key) + "].");
    }
  }
  const auto window = out.request.from + out.request.size;
  if (out.request.from > query::kMaxResultWindow || out.request.size > query::kMaxResultWindow || window > query::kMaxResultWindow)
    throw unsupported("Result window is too large, from + size must be less than or equal to: [" + std::to_string(query::kMaxResultWindow) + "] but was [" +
                      std::to_string(window) + "].");
  if (after != nullptr) {
    if (!out.sorted) throw unsupported("search_after needs a sort: fintand's hits give their sort values, then their id, only when sorted");
    if (out.request.from != 0) throw unsupported("[from] parameter must be set to 0 when [search_after] is used");
    if (!after->is_array() || after->as_array().size() != out.request.sort.size() + 1 || !after->as_array().back().is_string())
      throw unsupported("search_after takes " + std::to_string(out.request.sort.size() + 1) +
                        " values: a hit's value for each sort key, then its id, as fintand's hits give them in \"sort\"");
    query::Cursor cursor;
    const auto& values = after->as_array();
    for (std::size_t at = 0; at + 1 < values.size(); ++at) cursor.values.push_back(cursor_value(values[at]));
    cursor.id = std::string(values.back().as_string());
    out.request.search_after = std::move(cursor);
  }
  return out;
}

}  // namespace fintan::server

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
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "fintan/analysis/analyser.h"
#include "fintan/schema/document.h"
#include "fintan/unicode/utf8.h"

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
constexpr std::string_view kNotYet[] = {"match_bool_prefix",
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
constexpr std::string_view kBodyNotYet[] = {"post_filter", "script_fields",   "stored_fields", "fields",           "suggest", "collapse", "rescore",
                                            "min_score",   "indices_boost",   "pit",           "runtime_mappings", "knn",     "rank",     "slice",
                                            "stats",       "terminate_after", "ext",           "retriever"};

bool among(std::string_view name, std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), name) != names.end(); }

template <std::size_t N>
bool among(std::string_view name, const std::string_view (&names)[N]) {
  return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

// A field's kind as the library's queries see it, from its Elasticsearch type; none for a field the mapping lacks.
enum class Kind { kNone, kText, kKeyword, kBoolean, kNumber, kDate, kWildcard };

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
  if (type == "wildcard") return Kind::kWildcard;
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

// A date's milliseconds since the Unix epoch, from strict_date_optional_time or epoch_millis, in that order as
// Elasticsearch's default format reads a string. Rounded up, a partial date stands for its last millisecond, as
// parse_date rounds it.
query::Number date_value(const json::value& value, std::string_view field, bool round_up = false) {
  if (value.is_string()) {
    const std::string_view text = value.as_string();
    if (const auto millis = parse_date(text, round_up)) return *millis;
  }
  if (value.is_int64()) return value.as_int64();
  if (const auto millis = number_of(value)) return *millis;
  if (value.is_string()) {
    const std::string_view text = value.as_string();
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

// A number field's value as a query holds it, under Elasticsearch's rules for the field's type: see query_number.
QueryNumber query_value(const Mapping& mapping, const std::string& field, const json::value& value, bool bound) {
  const auto* mapped = field_in(mapping, field);
  // A field the index lacks matches nothing whatever the value: it is read as a plain number.
  std::optional<QueryNumber> out;
  if (mapped != nullptr)
    out = query_number(*mapped, value, bound);
  else if (const auto number = number_of(value))
    out.emplace().value = *number;
  if (!out) throw unsupported("failed to read [" + text_of(value) + "] as a number for the field [" + field + "]");
  return *out;
}

// A range's bound on a number field: past a whole-number type's range it is an error, as in Elasticsearch, but for
// unsigned_long's, which holds every value on its side.
query::Number range_number(const Mapping& mapping, const std::string& field, const json::value& value) {
  const auto out = query_value(mapping, field, value, true);
  if (out.beyond && out.refused) throw unsupported(*out.beyond);
  return out.value;
}

query::Query nothing();

query::Query equal(const std::string& field, const query::Number& value) {
  return query::Query{query::Range{field, query::Bound{value, true}, query::Bound{value, true}}};
}

// The query asking a field for one value, not analysed: a term, or on a number or date field an equality range.
query::Query value_query(const Mapping& mapping, const std::string& field, const json::value& value) {
  switch (kind_of(mapping, field)) {
    case Kind::kNumber: {
      // A fraction or a value past a whole-number type matches nothing, as Elasticsearch's term does.
      const auto number = query_value(mapping, field, value, false);
      return number.fraction || number.beyond ? nothing() : equal(field, number.value);
    }
    case Kind::kDate:
      return query::Query{query::Range{field, query::Bound{date_value(value, field), true}, query::Bound{date_value(value, field, true), true}}};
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

// Refuses an option the query does not take; boost must be 1, and case_insensitive false unless taken.
void check_options(const json::object* options, std::string_view name, std::initializer_list<std::string_view> taken) {
  if (options == nullptr) return;
  for (const auto& [key, value] : *options) {
    if (key == "boost") {
      check_boost(value);
    } else if (key == "case_insensitive") {
      if (flag(value, key) && !among(key, taken)) throw unsupported("[" + std::string(name) + "] query's case_insensitive is not supported by fintand yet");
    } else if (!among(key, taken)) {
      throw parsing("[" + std::string(name) + "] query does not support [" + std::string(key) + "]");
    }
  }
}

// A term-level query's case_insensitive: ASCII letters match either case (Elasticsearch 8's).
bool case_insensitive(const json::object* options) {
  if (options == nullptr) return false;
  const auto* value = options->if_contains("case_insensitive");
  return value != nullptr && flag(*value, "case_insensitive");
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

// A query string's syntax error, as Elasticsearch names it.
EsError syntax_error(std::string_view text, const std::string& reason) {
  return EsError("query_shard_exception", "Failed to parse query [" + std::string(text) + "]: " + reason);
}

// The tokens of Lucene's classic query parser (QueryParser.jj), and the range and boost tokens of its lexical states.
enum class Lex {
  kAnd,
  kOr,
  kNot,
  kPlus,
  kMinus,
  kBareOper,
  kOpen,
  kClose,
  kColon,
  kStar,
  kCarat,
  kQuoted,
  kTerm,
  kFuzzySlop,
  kPrefixTerm,
  kWildTerm,
  kRegexpTerm,
  kRangeStart,
  kRangeTo,
  kRangeEnd,
  kRangeQuoted,
  kRangeGoop,
  kNumber,
  kEnd
};

struct Lexeme {
  Lex kind = Lex::kEnd;
  std::string image;
  bool inclusive = false;  // a range's bracket is [ or ], not { or }
};

// The bytes of Lucene's whitespace at `at` (space, tab, newline, return, U+3000), or 0.
std::size_t space_at(std::string_view text, std::size_t at) {
  if (at >= text.size()) return 0;
  const char c = text[at];
  if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return 1;
  return text.substr(at, 3) == "\xE3\x80\x80" ? 3 : 0;
}

// The bytes of one term character at `at`: an escaped byte (with its backslash), or a byte that is no operator; inside
// a term also - and +, and in a wildcard term * and ?. 0 when there is none.
std::size_t term_char(std::string_view text, std::size_t at, bool inner, bool wild) {
  if (at >= text.size() || space_at(text, at) != 0) return 0;
  const char c = text[at];
  if (c == '\\') return at + 1 < text.size() ? 2 : 0;
  if (wild && (c == '*' || c == '?')) return 1;
  if (inner && (c == '-' || c == '+')) return 1;
  return std::string_view("+-!():^[]\"{}~*?\\/").find(c) == std::string_view::npos ? 1 : 0;
}

std::size_t term_run(std::string_view text, std::size_t at, bool wild) {
  auto end = at + term_char(text, at, false, wild);
  if (end == at) return 0;
  while (const auto more = term_char(text, end, true, wild)) end += more;
  return end - at;
}

std::size_t digits_at(std::string_view text, std::size_t at) {
  auto end = at;
  while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
  return end - at;
}

// The text as Lucene's classic parser reads it into tokens: the longest token wins, and of two as long the one
// QueryParser.jj declares first. After ^ a number must follow at once; after [ or { the range's own tokens are read.
std::vector<Lexeme> lex_classic(std::string_view text) {
  enum class State { kDefault, kBoost, kRange };
  std::vector<Lexeme> out;
  auto state = State::kDefault;
  std::size_t at = 0;
  while (true) {
    if (state != State::kBoost)
      while (const auto n = space_at(text, at)) at += n;
    if (at >= text.size()) break;
    const auto rest = text.substr(at);
    if (state == State::kBoost) {
      auto n = digits_at(text, at);
      if (n > 0 && n + 1 < rest.size() && rest[n] == '.' && digits_at(text, at + n + 1) > 0) n += 1 + digits_at(text, at + n + 1);
      if (n == 0) throw syntax_error(text, "a boost needs a number at " + std::to_string(at));
      out.push_back({Lex::kNumber, std::string(rest.substr(0, n)), false});
      at += n;
      state = State::kDefault;
      continue;
    }
    if (state == State::kRange) {
      if (rest[0] == ']' || rest[0] == '}') {
        out.push_back({Lex::kRangeEnd, std::string(rest.substr(0, 1)), rest[0] == ']'});
        ++at;
        state = State::kDefault;
        continue;
      }
      std::size_t quoted = 0;
      if (rest[0] == '"') {
        std::size_t i = 1;
        while (i < rest.size() && rest[i] != '"') i += rest[i] == '\\' && i + 1 < rest.size() && rest[i + 1] == '"' ? 2 : 1;
        if (i < rest.size() && i > 1) quoted = i + 1;
      }
      std::size_t goop = 0;
      while (goop < rest.size() && rest[goop] != ' ' && rest[goop] != ']' && rest[goop] != '}') ++goop;
      const auto kind = rest.starts_with("TO") && goop == 2 ? Lex::kRangeTo : quoted > 0 && quoted >= goop ? Lex::kRangeQuoted : Lex::kRangeGoop;
      const auto n = kind == Lex::kRangeTo ? std::size_t{2} : kind == Lex::kRangeQuoted ? quoted : goop;
      out.push_back({kind, std::string(rest.substr(0, n)), false});
      at += n;
      continue;
    }
    auto best = Lex::kEnd;
    std::size_t length = 0;
    const auto consider = [&](Lex kind, std::size_t n) {
      if (n > length) {
        best = kind;
        length = n;
      }
    };
    const auto first = rest[0];
    consider(Lex::kAnd, rest.starts_with("AND") ? 3 : rest.starts_with("&&") ? 2 : 0);
    consider(Lex::kOr, rest.starts_with("OR") || rest.starts_with("||") ? 2 : 0);
    consider(Lex::kNot, rest.starts_with("NOT") ? 3 : first == '!' ? 1 : 0);
    consider(Lex::kPlus, first == '+' ? 1 : 0);
    consider(Lex::kMinus, first == '-' ? 1 : 0);
    if (first == '+' || first == '-' || first == '!')
      if (const auto n = space_at(text, at + 1)) consider(Lex::kBareOper, 1 + n);
    consider(Lex::kOpen, first == '(' ? 1 : 0);
    consider(Lex::kClose, first == ')' ? 1 : 0);
    consider(Lex::kColon, first == ':' ? 1 : 0);
    consider(Lex::kStar, first == '*' ? 1 : 0);
    consider(Lex::kCarat, first == '^' ? 1 : 0);
    if (first == '"') {
      std::size_t i = 1;
      while (i < rest.size() && rest[i] != '"') i += rest[i] == '\\' ? 2 : 1;
      if (i < rest.size()) consider(Lex::kQuoted, i + 1);
    }
    const auto term = term_run(text, at, false);
    consider(Lex::kTerm, term);
    if (first == '~') {
      std::size_t n = 1;
      while (const auto more = term_char(text, at + n, true, false)) n += more;
      consider(Lex::kFuzzySlop, n);
    }
    consider(Lex::kPrefixTerm, first == '*' ? 1 : term > 0 && term < rest.size() && rest[term] == '*' ? term + 1 : 0);
    consider(Lex::kWildTerm, term_run(text, at, true));
    if (first == '/') {
      std::size_t i = 1;
      while (i < rest.size() && rest[i] != '/') i += rest[i] == '\\' && i + 1 < rest.size() && rest[i + 1] == '/' ? 2 : 1;
      if (i >= rest.size()) i = rest.find('/', 1);
      if (i != std::string_view::npos && i < rest.size()) consider(Lex::kRegexpTerm, i + 1);
    }
    consider(Lex::kRangeStart, first == '[' || first == '{' ? 1 : 0);
    if (length == 0) throw syntax_error(text, "cannot read the query at " + std::to_string(at));
    out.push_back({best, std::string(rest.substr(0, length)), first == '['});
    at += length;
    if (best == Lex::kCarat) state = State::kBoost;
    if (best == Lex::kRangeStart) state = State::kRange;
  }
  out.push_back({Lex::kEnd, "", false});
  return out;
}

// A term's text with Lucene's escapes taken out: a backslash keeps the byte after it, and \uXXXX is that code unit.
std::string unescape(std::string_view text, std::string_view query) {
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '\\') {
      out += text[i];
      continue;
    }
    if (++i == text.size()) throw syntax_error(query, "a term cannot end with an escape character");
    if (text[i] != 'u') {
      out += text[i];
      continue;
    }
    if (i + 4 >= text.size()) throw syntax_error(query, "a truncated unicode escape sequence");
    unsigned unit = 0;
    for (std::size_t k = 1; k <= 4; ++k) {
      const char c = text[i + k];
      const auto digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (digit < 0) throw syntax_error(query, "a non-hex character in a unicode escape sequence");
      unit = unit * 16 + static_cast<unsigned>(digit);
    }
    i += 4;
    if (unit >= 0xD800 && unit <= 0xDFFF) unit = 0xFFFD;
    if (unit < 0x80) {
      out += static_cast<char>(unit);
    } else if (unit < 0x800) {
      out += static_cast<char>(0xC0 | (unit >> 6));
      out += static_cast<char>(0x80 | (unit & 0x3F));
    } else {
      out += static_cast<char>(0xE0 | (unit >> 12));
      out += static_cast<char>(0x80 | ((unit >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (unit & 0x3F));
    }
  }
  return out;
}

// The text with every character Lucene's classic parser reads as an operator escaped (its QueryParser.escape).
std::string escaped(std::string_view text) {
  std::string out;
  for (const auto c : text) {
    if (std::string_view("\\+-!():^[]\"{}~*?|&/").find(c) != std::string_view::npos) out += '\\';
    out += c;
  }
  return out;
}

// A JSON string holding the text.
json::value json_string(std::string_view text) { return json::value(json::string(text.data(), text.size())); }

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
      return name == "match_all" ? query::Query{query::MatchAll{}} : nothing();
    }
    if (name == "term") {
      const auto clause = field_clause(body, name, {"value"});
      check_options(clause.options, name, {"value", "case_insensitive"});
      auto out = value_query(_mapping, clause.field, *clause.value);
      if (case_insensitive(clause.options)) {
        auto* term = std::get_if<query::Term>(&out.node);
        if (term == nullptr)
          throw unsupported("[term] query's case_insensitive on the " + field_in(_mapping, clause.field)->type + " field [" + clause.field +
                            "] is not supported");
        term->case_insensitive = true;
      }
      return out;
    }
    if (name == "terms") return terms(body);
    if (name == "match" || name == "match_phrase" || name == "match_phrase_prefix") {
      const auto clause = field_clause(body, name, {"query"});
      std::size_t expansions = 50;
      if (clause.options != nullptr) {
        check_options(clause.options, name, {"query", "operator", "zero_terms_query", "auto_generate_synonyms_phrase_query", "slop", "max_expansions"});
        if (const auto* most = clause.options->if_contains("max_expansions")) {
          if (name != "match_phrase_prefix") throw parsing("[" + std::string(name) + "] query does not support [max_expansions]");
          const auto value = count(*most, "max_expansions");
          if (value > query::kMaxExpansions)
            throw unsupported("[max_expansions] [" + std::to_string(value) + "] is past fintand's bound of " + std::to_string(query::kMaxExpansions));
          expansions = static_cast<std::size_t>(value);
        }
        if (const auto* op = clause.options->if_contains("operator")) {
          const auto text = string_of(*op, "operator");
          if (text != "or" && text != "OR") throw unsupported("[" + std::string(name) + "] query's operator [" + text + "] is not supported by fintand yet");
        }
        if (const auto* zero = clause.options->if_contains("zero_terms_query"); zero != nullptr && string_of(*zero, "zero_terms_query") != "none")
          throw unsupported("zero_terms_query [" + text_of(*zero) + "] is not supported by fintand yet");
        if (const auto* slop = clause.options->if_contains("slop"); slop != nullptr && (name == "match" || count(*slop, "slop") != 0))
          throw unsupported("[" + std::string(name) + "] query's slop [" + text_of(*slop) + "] is not supported by fintand yet");
      }
      if (name == "match_phrase_prefix") {
        const auto kind = kind_of(_mapping, clause.field);
        if (kind == Kind::kNumber || kind == Kind::kDate || kind == Kind::kBoolean) return value_query(_mapping, clause.field, *clause.value);
        // A wildcard field's value is one word, as a keyword analyser gives it: a phrase prefix is its prefix.
        if (kind == Kind::kWildcard) return query::Query{query::Prefix{clause.field, term_text(*clause.value, clause.field)}};
        return query::Query{query::PhrasePrefix{clause.field, term_text(*clause.value, clause.field), expansions}};
      }
      return text_query(clause.field, *clause.value, name == "match_phrase");
    }
    if (name == "multi_match") return multi_match(body);
    if (name == "prefix" || name == "regexp") {
      const auto clause = field_clause(body, name, {"value"});
      check_options(clause.options, name, {"value", "rewrite", "flags", "max_determinized_states", "case_insensitive"});
      if (clause.options != nullptr) {
        if (clause.options->contains("rewrite")) throw unsupported("[" + std::string(name) + "] query's rewrite is not supported by fintand yet");
        if (const auto* flags = clause.options->if_contains("flags"); flags != nullptr && string_of(*flags, "flags") != "ALL")
          throw unsupported("regexp flags [" + text_of(*flags) + "] are not supported by fintand yet");
      }
      const auto value = term_text(*clause.value, clause.field);
      const bool fold = case_insensitive(clause.options);
      return name == "prefix" ? query::Query{query::Prefix{clause.field, value, fold}} : query::Query{query::Regexp{clause.field, value, fold}};
    }
    if (name == "wildcard") {
      const auto clause = field_clause(body, name, {"value", "wildcard"});
      check_options(clause.options, name, {"value", "wildcard", "case_insensitive"});
      return query::Query{query::Wildcard{clause.field, term_text(*clause.value, clause.field), case_insensitive(clause.options)}};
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
    if (name == "query_string") return query_string(body);
    if (name == "simple_query_string") return simple_query_string(body);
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
    const bool number = kind_of(_mapping, field) == Kind::kNumber;
    for (const auto& value : values->as_array()) {
      if (!number) {
        any.should.push_back(value_query(_mapping, field, value));
        continue;
      }
      // Elasticsearch drops a fraction from the list, and refuses a value past the long's range (the int's, on
      // integer, short and byte); unsigned_long drops it.
      const auto given = query_value(_mapping, field, value, false);
      if (given.beyond && given.refused) throw unsupported(*given.beyond);
      if (!given.fraction && !given.beyond) any.should.push_back(equal(field, given.value));
    }
    if (any.should.empty()) return nothing();
    return query::Query{query::Bool{.must = {}, .filter = {query::Query{std::move(any)}}, .should = {}, .must_not = {}, .minimum_should_match = {}}};
  }

  // A match or match_phrase on one field: analysed on text and keyword fields, one value on any other.
  query::Query text_query(const std::string& field, const json::value& value, bool phrase) {
    const auto kind = kind_of(_mapping, field);
    if (kind == Kind::kNumber || kind == Kind::kDate || kind == Kind::kBoolean) return value_query(_mapping, field, value);
    const auto text = term_text(value, field);
    // A wildcard field analyses as a keyword: the whole text is the one term.
    if (kind == Kind::kWildcard) return query::Query{query::Term{field, text}};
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
    if (kind == Kind::kText || kind == Kind::kKeyword || kind == Kind::kBoolean || kind == Kind::kWildcard)
      throw unsupported("a [range] query on the " + field_in(_mapping, field)->type + " field [" + field + "] is not supported by fintand yet");
    // A date bound rounds up where it is an inclusive upper bound or an exclusive lower one.
    const auto bound = [&](const json::value& value, bool inclusive, bool upper) {
      return query::Bound{kind == Kind::kDate ? date_value(value, field, inclusive == upper) : range_number(_mapping, field, value), inclusive};
    };
    query::Range out{.field = field, .lower = {}, .upper = {}};
    for (const auto& [name, value] : options) {
      if (name == "gt" || name == "gte") {
        if (out.lower) throw parsing("[range] query on [" + field + "] gives its lower bound twice");
        if (!value.is_null()) out.lower = bound(value, name == "gte", false);
      } else if (name == "lt" || name == "lte") {
        if (out.upper) throw parsing("[range] query on [" + field + "] gives its upper bound twice");
        if (!value.is_null()) out.upper = bound(value, name == "lte", true);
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

  // query_string and simple_query_string: what a term asks of a field, before it meets one.
  enum class Shape { kText, kPhrase, kPrefix, kWildcard, kRegexp, kFuzzy, kRange, kStar };

  struct Piece {
    Shape shape = Shape::kText;
    std::string text;
    unsigned edits = 0;                // a fuzzy term's
    std::optional<std::string> lower;  // a range's bounds; none is open
    std::optional<std::string> upper;
    bool lower_inclusive = true;
    bool upper_inclusive = true;
  };

  static Piece piece_of(Shape shape, std::string text) {
    Piece out;
    out.shape = shape;
    out.text = std::move(text);
    return out;
  }

  static std::string_view shape_name(Shape shape) {
    switch (shape) {
      case Shape::kPrefix:
        return "prefix";
      case Shape::kWildcard:
        return "wildcard";
      case Shape::kRegexp:
        return "regexp";
      default:
        return "fuzzy";
    }
  }

  // The options both parsers share.
  struct StringOptions {
    std::vector<std::string> fields;  // empty: every mapped field
    bool conjunctive = false;         // default_operator AND
    std::optional<bool> lenient;
    bool leading_wildcard = true;
    json::value fuzziness = json::value("AUTO");
    std::size_t prefix_length = 0;
    bool transpositions = true;
  };

  enum class Occur { kMust, kShould, kNot };

  struct Clause {
    query::Query query;
    Occur occur = Occur::kShould;
  };

  // A term's query over its fields, and whether it is one field's words as the analyser split them, whose clauses
  // Lucene's MultiTerm adds one by one.
  struct Built {
    query::Query query;
    bool split = false;
  };

  static bool conjunctive(const json::value& value) {
    auto text = string_of(value, "default_operator");
    std::transform(text.begin(), text.end(), text.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    if (text != "or" && text != "and") throw unsupported("default_operator [" + text + "]: OR or AND");
    return text == "and";
  }

  static std::vector<std::string> default_fields(const json::value* one, const json::value* many, std::string_view name) {
    std::vector<std::string> out;
    if (one != nullptr) {
      out.push_back(string_of(*one, "default_field"));
    } else if (many != nullptr) {
      if (!many->is_array()) throw parsing("[" + std::string(name) + "] [fields] must be an array");
      for (const auto& entry : many->as_array()) out.push_back(string_of(entry, "fields"));
    }
    if (std::find(out.begin(), out.end(), "*") != out.end()) return {};
    for (const auto& field : out)
      if (field.find('*') != std::string::npos || field.find('^') != std::string::npos)
        throw unsupported("[" + std::string(name) + "] field [" + field + "]: boosts and patterns are not supported by fintand yet");
    return out;
  }

  query::Query query_string(const json::value& body) {
    const auto& object = object_of(body, "query_string");
    StringOptions options;
    const json::value* text = nullptr;
    const json::value* default_field = nullptr;
    const json::value* fields = nullptr;
    auto escape = false;
    for (const auto& [key, value] : object) {
      if (key == "query") {
        text = &value;
      } else if (key == "default_field") {
        default_field = &value;
      } else if (key == "fields") {
        fields = &value;
      } else if (key == "default_operator") {
        options.conjunctive = conjunctive(value);
      } else if (key == "lenient") {
        options.lenient = flag(value, key);
      } else if (key == "analyze_wildcard") {
        if (flag(value, key)) throw unsupported("[query_string] analyze_wildcard is not supported by fintand yet");
      } else if (key == "allow_leading_wildcard") {
        options.leading_wildcard = flag(value, key);
      } else if (key == "fuzziness") {
        options.fuzziness = value;
      } else if (key == "fuzzy_prefix_length") {
        options.prefix_length = static_cast<std::size_t>(count(value, key));
      } else if (key == "fuzzy_transpositions") {
        options.transpositions = flag(value, key);
      } else if (key == "phrase_slop") {
        if (count(value, key) != 0) throw unsupported("[query_string] phrase_slop [" + text_of(value) + "] is not supported by fintand yet");
      } else if (key == "escape") {
        escape = flag(value, key);
      } else if (key == "boost") {
        check_boost(value);
      } else if (key == "type") {
        const auto type = string_of(value, key);
        if (type != "best_fields" && type != "most_fields") throw unsupported("[query_string] type [" + type + "] is not supported by fintand yet");
      } else if (among(key,
                       {"fuzzy_max_expansions", "auto_generate_synonyms_phrase_query", "max_determinized_states", "enable_position_increments", "_name"})) {
      } else if (among(key,
                       {"time_zone", "rewrite", "fuzzy_rewrite", "minimum_should_match", "quote_field_suffix", "analyzer", "quote_analyzer", "tie_breaker"})) {
        throw unsupported("[query_string] query's [" + std::string(key) + "] is not supported by fintand yet");
      } else {
        throw parsing("[query_string] query does not support [" + std::string(key) + "]");
      }
    }
    if (text == nullptr) throw parsing("[query_string] must be provided with a [query]");
    options.fields = default_fields(default_field, fields, "query_string");
    _string = std::move(options);
    _source = string_of(*text, "query");
    if (escape) _source = escaped(_source);
    _tokens = lex_classic(_source);
    _at = 0;
    if (peek(0) == Lex::kEnd) return nothing();
    auto out = classic_query(std::nullopt, 0);
    if (peek(0) != Lex::kEnd) throw syntax_error(_source, "unexpected [" + _tokens[_at].image + "]");
    return out ? std::move(*out) : nothing();
  }

  Lex peek(std::size_t ahead) const { return _tokens[std::min(_at + ahead, _tokens.size() - 1)].kind; }

  static bool begins_clause(Lex kind) {
    switch (kind) {
      case Lex::kAnd:
      case Lex::kOr:
      case Lex::kNot:
      case Lex::kPlus:
      case Lex::kMinus:
      case Lex::kBareOper:
      case Lex::kOpen:
      case Lex::kStar:
      case Lex::kQuoted:
      case Lex::kTerm:
      case Lex::kPrefixTerm:
      case Lex::kWildTerm:
      case Lex::kRegexpTerm:
      case Lex::kRangeStart:
      case Lex::kNumber:
        return true;
      default:
        return false;
    }
  }

  // Whether a token may follow a word that joins the words before it (Lucene's allowedPostMultiTerm).
  static bool after_multi_term(Lex kind) {
    return kind != Lex::kColon && kind != Lex::kStar && kind != Lex::kFuzzySlop && kind != Lex::kCarat && kind != Lex::kAnd && kind != Lex::kOr;
  }

  enum class Conj { kNone, kAnd, kOr };
  enum class Mod { kNone, kRequired, kNot };

  // Lucene's QueryParser.jj Query: clauses, each joined by AND, OR or nothing and marked by +, - or NOT; plain words
  // in a row are one query.
  std::optional<query::Query> classic_query(const std::optional<std::string>& field, std::size_t depth) {
    if (depth > kMaxNesting) throw parsing("the query string nests deeper than " + std::to_string(kMaxNesting));
    std::vector<Clause> clauses;
    std::optional<query::Query> first;
    for (auto start = true;; start = false) {
      if (peek(0) == Lex::kTerm && peek(1) == Lex::kTerm && after_multi_term(peek(2))) {
        multi_term(field, clauses);
        continue;
      }
      if (!start && !begins_clause(peek(0))) break;
      auto conj = Conj::kNone;
      if (!start && (peek(0) == Lex::kAnd || peek(0) == Lex::kOr)) conj = _tokens[_at++].kind == Lex::kAnd ? Conj::kAnd : Conj::kOr;
      auto mod = Mod::kNone;
      if (peek(0) == Lex::kPlus) mod = Mod::kRequired;
      if (peek(0) == Lex::kMinus || peek(0) == Lex::kNot) mod = Mod::kNot;
      if (mod != Mod::kNone) ++_at;
      auto one = classic_clause(field, depth);
      if (start && mod == Mod::kNone) first = one;
      add_clause(clauses, conj, mod, std::move(one));
    }
    if (clauses.size() == 1 && first) return first;
    return bool_of(std::move(clauses));
  }

  // Lucene's addClause.
  void add_clause(std::vector<Clause>& clauses, Conj conj, Mod mod, std::optional<query::Query> one) const {
    if (!clauses.empty() && conj == Conj::kAnd && clauses.back().occur != Occur::kNot) clauses.back().occur = Occur::kMust;
    if (!clauses.empty() && _string.conjunctive && conj == Conj::kOr && clauses.back().occur != Occur::kNot) clauses.back().occur = Occur::kShould;
    if (!one) return;
    const auto prohibited = mod == Mod::kNot;
    const auto required = _string.conjunctive ? !prohibited && conj != Conj::kOr : mod == Mod::kRequired || (conj == Conj::kAnd && !prohibited);
    clauses.push_back({std::move(*one), prohibited ? Occur::kNot : required ? Occur::kMust : Occur::kShould});
  }

  // The clauses as one query: none is no query, and one that is not negated is itself.
  static std::optional<query::Query> bool_of(std::vector<Clause> clauses) {
    if (clauses.empty()) return std::nullopt;
    if (clauses.size() == 1 && clauses.front().occur != Occur::kNot) return std::move(clauses.front().query);
    query::Bool out;
    for (auto& clause : clauses)
      (clause.occur == Occur::kMust ? out.must : clause.occur == Occur::kShould ? out.should : out.must_not).push_back(std::move(clause.query));
    return query::Query{std::move(out)};
  }

  void multi_term(const std::optional<std::string>& field, std::vector<Clause>& clauses) {
    auto text = _tokens[_at++].image;
    while (peek(0) == Lex::kTerm && after_multi_term(peek(1))) text += " " + _tokens[_at++].image;
    auto built = over_fields(field, piece_of(Shape::kText, unescape(text, _source)));
    if (!built) return;
    const auto occur = _string.conjunctive ? Occur::kMust : Occur::kShould;
    if (!built->split) {
      clauses.push_back({std::move(built->query), occur});
      return;
    }
    auto& words = std::get<query::Bool>(built->query.node);
    for (auto& word : _string.conjunctive ? words.must : words.should) clauses.push_back({std::move(word), occur});
  }

  std::optional<query::Query> classic_clause(std::optional<std::string> field, std::size_t depth) {
    if ((peek(0) == Lex::kTerm || peek(0) == Lex::kStar) && peek(1) == Lex::kColon) {
      field = peek(0) == Lex::kStar ? std::string("*") : unescape(_tokens[_at].image, _source);
      _at += 2;
    }
    if (peek(0) == Lex::kOpen) {
      ++_at;
      auto out = classic_query(field, depth + 1);
      if (peek(0) != Lex::kClose) throw syntax_error(_source, "a ( without its )");
      ++_at;
      if (peek(0) == Lex::kCarat) classic_boost();
      return out;
    }
    return classic_term(field);
  }

  void classic_boost() {
    ++_at;
    if (peek(0) != Lex::kNumber) throw syntax_error(_source, "a ^ without its number");
    check_boost(json_string(_tokens[_at++].image));
  }

  // A term's optional ^boost and ~slop, in either order.
  std::optional<std::string> boost_and_slop() {
    std::optional<std::string> slop;
    if (peek(0) == Lex::kCarat) {
      classic_boost();
      if (peek(0) == Lex::kFuzzySlop) slop = _tokens[_at++].image;
    } else if (peek(0) == Lex::kFuzzySlop) {
      slop = _tokens[_at++].image;
      if (peek(0) == Lex::kCarat) classic_boost();
    }
    return slop;
  }

  std::optional<query::Query> classic_term(const std::optional<std::string>& field) {
    const auto token = _tokens[_at];
    Piece piece;
    switch (token.kind) {
      case Lex::kTerm:
      case Lex::kStar:
      case Lex::kPrefixTerm:
      case Lex::kWildTerm:
      case Lex::kRegexpTerm:
      case Lex::kBareOper: {
        ++_at;
        const auto slop = boost_and_slop();
        const auto image = token.kind == Lex::kBareOper ? token.image.substr(0, 1) : token.image;
        if (token.kind == Lex::kStar || token.kind == Lex::kWildTerm) {
          if (image == "*") {
            piece.shape = Shape::kStar;
          } else {
            if (!_string.leading_wildcard && (image[0] == '*' || image[0] == '?')) throw syntax_error(_source, "a leading wildcard is not allowed: " + image);
            piece.shape = Shape::kWildcard;
            piece.text = image;
          }
        } else if (token.kind == Lex::kPrefixTerm) {
          piece.shape = Shape::kPrefix;
          piece.text = unescape(std::string_view(image).substr(0, image.size() - 1), _source);
        } else if (token.kind == Lex::kRegexpTerm) {
          piece.shape = Shape::kRegexp;
          piece.text = image.substr(1, image.size() - 2);
        } else if (slop) {
          piece.shape = Shape::kFuzzy;
          piece.text = unescape(image, _source);
          piece.edits = edits_of(slop->size() == 1 ? _string.fuzziness : json_string(std::string_view(*slop).substr(1)), piece.text);
        } else {
          piece.text = unescape(image, _source);
        }
        break;
      }
      case Lex::kRangeStart: {
        ++_at;
        piece.shape = Shape::kRange;
        piece.lower_inclusive = token.inclusive;
        piece.lower = range_bound();
        if (peek(0) == Lex::kRangeTo) ++_at;
        piece.upper = range_bound();
        if (peek(0) != Lex::kRangeEnd) throw syntax_error(_source, "a range without its ] or }");
        piece.upper_inclusive = _tokens[_at++].inclusive;
        if (peek(0) == Lex::kCarat) classic_boost();
        break;
      }
      case Lex::kQuoted: {
        ++_at;
        const auto slop = boost_and_slop();
        if (slop && slop->size() > 1) {
          double distance = 0;
          const auto text = std::string_view(*slop).substr(1);
          const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), distance);
          if (error == std::errc() && end == text.data() + text.size() && distance != 0)
            throw unsupported("a phrase's slop [" + std::string(text) + "] is not supported by fintand yet");
        }
        piece.shape = Shape::kPhrase;
        piece.text = unescape(std::string_view(token.image).substr(1, token.image.size() - 2), _source);
        break;
      }
      default:
        throw syntax_error(_source, token.kind == Lex::kEnd ? std::string("the query ends too soon") : "unexpected [" + token.image + "]");
    }
    auto built = over_fields(field, std::move(piece));
    if (!built) return std::nullopt;
    return std::move(built->query);
  }

  // A range's bound: quoted, as given; * is open.
  std::optional<std::string> range_bound() {
    const auto kind = peek(0);
    if (kind != Lex::kRangeGoop && kind != Lex::kRangeQuoted && kind != Lex::kRangeTo) throw syntax_error(_source, "a range without its bounds");
    const auto image = _tokens[_at++].image;
    if (kind == Lex::kRangeQuoted) return unescape(std::string_view(image).substr(1, image.size() - 2), _source);
    if (image == "*") return std::nullopt;
    return unescape(image, _source);
  }

  bool all_fields(const std::optional<std::string>& named) const { return named ? *named == "*" : _string.fields.empty(); }

  // A term's query over the fields it is asked of: one field's alone, several fields' as any of them; a value a field
  // cannot take is skipped when lenient, and when every field skipped it, matches nothing.
  std::optional<Built> over_fields(const std::optional<std::string>& named, Piece piece) {
    if (piece.shape == Shape::kStar && all_fields(named)) return Built{query::Query{query::MatchAll{}}, false};
    if (named && *named == "_exists_") return Built{query::Query{query::Exists{piece.text}}, false};
    if (piece.shape == Shape::kText && piece.text.size() > 1 && (piece.text[0] == '>' || piece.text[0] == '<')) {
      const auto inclusive = piece.text[1] == '=';
      auto bound = piece.text.substr(inclusive ? 2 : 1);
      if (piece.text[0] == '>') {
        piece.lower = std::move(bound);
        piece.lower_inclusive = inclusive;
      } else {
        piece.upper = std::move(bound);
        piece.upper_inclusive = inclusive;
      }
      piece.shape = Shape::kRange;
    }
    std::vector<std::string> fields;
    auto lenient = _string.lenient.value_or(false);
    if (all_fields(named)) {
      for (const auto& field : _mapping.fields) fields.push_back(field.name);
      lenient = _string.lenient.value_or(true);
    } else if (named) {
      if (named->find('*') != std::string::npos) throw unsupported("the field pattern [" + *named + "] is not supported by fintand yet");
      fields.push_back(*named);
    } else {
      fields = _string.fields;
    }
    std::vector<Built> found;
    auto failed = false;
    for (const auto& field : fields) {
      if (++_clauses > kMaxClauses) throw unsupported("the search holds more than " + std::to_string(kMaxClauses) + " queries");
      const auto kind = kind_of(_mapping, field);
      if (piece.shape == Shape::kRange && (kind == Kind::kText || kind == Kind::kKeyword || kind == Kind::kBoolean || kind == Kind::kWildcard))
        throw unsupported("a range on the " + field_in(_mapping, field)->type + " field [" + field + "] is not supported by fintand yet");
      try {
        auto split = false;
        if (auto one = on_field(field, piece, split)) found.push_back(Built{std::move(*one), split});
      } catch (const EsError&) {
        if (!lenient) throw;
        failed = true;
      }
    }
    if (found.empty()) return failed ? std::optional<Built>(Built{nothing(), false}) : std::nullopt;
    if (found.size() == 1) return std::move(found.front());
    query::Bool any{.must = {}, .filter = {}, .should = {}, .must_not = {}, .minimum_should_match = 1};
    for (auto& one : found) any.should.push_back(std::move(one.query));
    return Built{query::Query{std::move(any)}, false};
  }

  // A term's query on one field, as Elasticsearch's query string parsers build it; none when the analyser leaves no
  // word. `split` is set when a text field's words are asked of one by one.
  std::optional<query::Query> on_field(const std::string& field, const Piece& piece, bool& split) {
    const auto* mapped = field_in(_mapping, field);
    const auto kind = kind_of(_mapping, field);
    const auto value_kind = kind == Kind::kNumber || kind == Kind::kDate || kind == Kind::kBoolean;
    switch (piece.shape) {
      case Shape::kStar:
        return query::Query{query::Exists{field}};
      case Shape::kRange: {
        if (kind == Kind::kNone) return nothing();
        const auto bound = [&](const std::optional<std::string>& text, bool inclusive, bool upper) -> std::optional<query::Bound> {
          if (!text) return std::nullopt;
          const auto value = json_string(*text);
          return query::Bound{kind == Kind::kDate ? date_value(value, field, inclusive == upper) : range_number(_mapping, field, value), inclusive};
        };
        return query::Query{query::Range{field, bound(piece.lower, piece.lower_inclusive, false), bound(piece.upper, piece.upper_inclusive, true)}};
      }
      case Shape::kText:
      case Shape::kPhrase: {
        const auto value = json_string(piece.text);
        if (value_kind) return value_query(_mapping, field, value);
        if (kind != Kind::kText) return text_query(field, value, piece.shape == Shape::kPhrase);
        const auto tokens = analysis::analyse(piece.text, field_of(*mapped).analyser);
        if (tokens.empty()) return std::nullopt;
        if (piece.shape == Shape::kPhrase) return query::Query{query::Phrase{field, piece.text}};
        std::vector<std::string> words;
        for (std::size_t i = 0; i < tokens.size(); ++i)
          if (i == 0 || tokens[i].position != tokens[i - 1].position) words.push_back(piece.text.substr(tokens[i].begin, tokens[i].end - tokens[i].begin));
        if (words.size() == 1) return query::Query{query::Match{field, piece.text}};
        split = true;
        query::Bool out;
        for (auto& word : words) (_string.conjunctive ? out.must : out.should).push_back(query::Query{query::Match{field, std::move(word)}});
        return query::Query{std::move(out)};
      }
      default:
        break;
    }
    if (value_kind)
      throw unsupported("a [" + std::string(shape_name(piece.shape)) + "] query on the " + mapped->type + " field [" + field + "] is not supported");
    auto value = piece.text;
    if (kind == Kind::kText && piece.shape != Shape::kRegexp && field_of(*mapped).analyser.fold) value = analysis::analyse_keyword(value, true);
    switch (piece.shape) {
      case Shape::kPrefix:
        return query::Query{query::Prefix{field, std::move(value)}};
      case Shape::kWildcard:
        return query::Query{query::Wildcard{field, std::move(value)}};
      case Shape::kRegexp:
        return query::Query{query::Regexp{field, std::move(value)}};
      default:
        return query::Query{query::Fuzzy{
            .field = field, .value = std::move(value), .edits = piece.edits, .prefix_length = _string.prefix_length, .transpositions = _string.transpositions}};
    }
  }

  // Lucene's SimpleQueryParser, which never refuses its text: whitespace splits it, + and | join, - negates, "..." is
  // a phrase, a trailing * a prefix, ~N fuzzy, and (...) groups; a change of operator wraps what came before.
  query::Query simple_query_string(const json::value& body) {
    const auto& object = object_of(body, "simple_query_string");
    StringOptions options;
    const json::value* text = nullptr;
    const json::value* fields = nullptr;
    for (const auto& [key, value] : object) {
      if (key == "query") {
        text = &value;
      } else if (key == "fields") {
        fields = &value;
      } else if (key == "default_operator") {
        options.conjunctive = conjunctive(value);
      } else if (key == "lenient") {
        options.lenient = flag(value, key);
      } else if (key == "analyze_wildcard") {
        if (flag(value, key)) throw unsupported("[simple_query_string] analyze_wildcard is not supported by fintand yet");
      } else if (key == "flags") {
        if (!value.is_string() || value.as_string() != "ALL")
          throw unsupported("[simple_query_string] flags [" + text_of(value) + "] are not supported by fintand yet");
      } else if (key == "fuzzy_prefix_length") {
        options.prefix_length = static_cast<std::size_t>(count(value, key));
      } else if (key == "fuzzy_transpositions") {
        options.transpositions = flag(value, key);
      } else if (key == "boost") {
        check_boost(value);
      } else if (among(key, {"fuzzy_max_expansions", "auto_generate_synonyms_phrase_query", "_name"})) {
      } else if (among(key, {"minimum_should_match", "quote_field_suffix", "analyzer"})) {
        throw unsupported("[simple_query_string] query's [" + std::string(key) + "] is not supported by fintand yet");
      } else {
        throw parsing("[simple_query_string] query does not support [" + std::string(key) + "]");
      }
    }
    if (text == nullptr) throw parsing("[simple_query_string] requires query value");
    options.fields = default_fields(nullptr, fields, "simple_query_string");
    _string = std::move(options);
    _source = string_of(*text, "query");
    auto out = simple_part(0, _source.size(), 0);
    return out ? std::move(*out) : nothing();
  }

  struct SimpleTree {
    std::optional<query::Query> top;
    std::optional<Occur> current;
    std::optional<Occur> previous;
    unsigned negations = 0;
  };

  static bool ends_simple_token(char c) { return c == '"' || c == '|' || c == '+' || c == '(' || c == ')' || c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

  std::optional<query::Query> simple_part(std::size_t at, std::size_t end, std::size_t depth) {
    if (depth > kMaxNesting) throw parsing("the query string nests deeper than " + std::to_string(kMaxNesting));
    const std::string_view data(_source);
    SimpleTree tree;
    while (at < end) {
      const auto c = data[at];
      if (c == '(') {
        const auto start = ++at;
        std::size_t open = 1;
        auto escaping = false;
        for (; at < end; ++at) {
          if (escaping) {
            escaping = false;
          } else if (data[at] == '\\') {
            escaping = true;
          } else if (data[at] == '(') {
            ++open;
          } else if (data[at] == ')' && --open == 0) {
            break;
          }
        }
        if (at >= end) {
          at = start;
        } else if (at == start) {
          tree.current.reset();
          ++at;
        } else {
          simple_branch(tree, simple_part(start, at, depth + 1));
          ++at;
        }
      } else if (c == ')') {
        ++at;
      } else if (c == '"') {
        const auto start = ++at;
        std::string text;
        auto escaping = false;
        auto slop = false;
        for (; at < end; ++at) {
          if (!escaping && data[at] == '\\') {
            escaping = true;
            continue;
          }
          if (!escaping && data[at] == '"') {
            if (at + 1 < end && data[at + 1] == '~') {
              ++at;
              slop = at + 1 < end;
            }
            break;
          }
          escaping = false;
          text += data[at];
        }
        if (at >= end) {
          at = start;
        } else if (at == start) {
          tree.current.reset();
          ++at;
        } else {
          if (slop && simple_fuzziness(at, end) != 0) throw unsupported("a phrase's slop is not supported by fintand yet");
          simple_branch(tree, simple_query(piece_of(Shape::kPhrase, std::move(text))));
          ++at;
        }
      } else if (c == '+' || c == '|') {
        if (!tree.current && tree.top) tree.current = c == '+' ? Occur::kMust : Occur::kShould;
        ++at;
      } else if (c == '-') {
        ++tree.negations;
        ++at;
        continue;
      } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++at;
      } else {
        std::string token;
        auto escaping = false;
        auto prefix = false;
        auto fuzzy = false;
        for (; at < end; ++at) {
          if (!escaping) {
            if (data[at] == '\\') {
              escaping = true;
              prefix = false;
              continue;
            }
            if (ends_simple_token(data[at])) break;
            if (!token.empty() && data[at] == '~') {
              fuzzy = true;
              break;
            }
            prefix = !token.empty() && data[at] == '*';
          }
          escaping = false;
          token += data[at];
        }
        if (!token.empty()) {
          auto piece = piece_of(Shape::kText, std::move(token));
          if (fuzzy) {
            piece.edits = std::min(simple_fuzziness(at, end), 2u);
            if (piece.edits != 0) piece.shape = Shape::kFuzzy;
          } else if (prefix) {
            piece.shape = Shape::kPrefix;
            piece.text.pop_back();
          }
          simple_branch(tree, simple_query(std::move(piece)));
        }
      }
      tree.negations = 0;
    }
    return std::move(tree.top);
  }

  // The number after a ~ at `at`, up to the token's end, which `at` is left on: none is 2, and what does not read as
  // a whole number 0 or more is 0 (Lucene's parseFuzziness).
  unsigned simple_fuzziness(std::size_t& at, std::size_t end) const {
    const std::string_view data(_source);
    if (at >= end || data[at] != '~') return 0;
    const auto start = ++at;
    while (at < end && !ends_simple_token(data[at])) ++at;
    const auto text = data.substr(start, at - start);
    if (text.empty()) return 2;
    int out = 0;
    const auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    if (error != std::errc() || last != text.data() + text.size() || out < 0) return 0;
    return static_cast<unsigned>(std::min(out, 2));
  }

  std::optional<query::Query> simple_query(Piece piece) {
    auto built = over_fields(std::nullopt, std::move(piece));
    if (!built) return std::nullopt;
    return std::move(built->query);
  }

  // Lucene's buildQueryTree.
  void simple_branch(SimpleTree& tree, std::optional<query::Query> branch) const {
    if (!branch) return;
    if (tree.negations % 2 == 1)
      branch = query::Query{
          query::Bool{.must = {}, .filter = {}, .should = {query::Query{query::MatchAll{}}}, .must_not = {std::move(*branch)}, .minimum_should_match = {}}};
    if (!tree.top) {
      tree.top = std::move(branch);
    } else {
      if (!tree.current) tree.current = _string.conjunctive ? Occur::kMust : Occur::kShould;
      const auto occur = *tree.current;
      if (tree.previous != tree.current) {
        query::Bool wrapped;
        (occur == Occur::kMust ? wrapped.must : wrapped.should).push_back(std::move(*tree.top));
        tree.top = query::Query{std::move(wrapped)};
      }
      auto& top = std::get<query::Bool>(tree.top->node);
      (occur == Occur::kMust ? top.must : top.should).push_back(std::move(*branch));
      tree.previous = tree.current;
    }
    tree.current.reset();
  }

  const Mapping& _mapping;
  std::size_t _clauses = 0;
  StringOptions _string;  // the query string being read
  std::string _source;
  std::vector<Lexeme> _tokens;
  std::size_t _at = 0;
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

bool is_date(const std::string& type);

// A search_after value: on a whole-number or date field an integer exactly, and a fraction truncated, as Elasticsearch
// reads a long.
query::SortValue cursor_value(const json::value& value, const std::string& field_type) {
  if (value.is_null()) return std::monostate{};
  if (value.is_int64()) return value.as_int64();
  if (value.is_uint64()) return value.as_uint64();
  const bool whole =
      is_date(field_type) || field_type == "long" || field_type == "integer" || field_type == "short" || field_type == "byte" || field_type == "unsigned_long";
  if (const auto number = number_of(value); number && !value.is_string()) return whole ? std::trunc(*number) : *number;
  if (value.is_string()) return std::string(value.as_string());
  if (value.is_bool()) return std::string(value.as_bool() ? "true" : "false");
  throw unsupported("search_after value [" + text_of(value) + "]: a number, a string or null");
}

// A highlight option's whole number, within Elasticsearch's int.
std::size_t highlight_size(const json::value& value, std::string_view name) {
  const auto out = count(value, name);
  if (out > 0x7FFFFFFFU) throw unsupported("[" + std::string(name) + "] is too large: [" + std::to_string(out) + "]");
  return static_cast<std::size_t>(out);
}

// The first of a list of tags, or the one given bare.
std::string first_tag(const json::value& value, std::string_view name) {
  if (!value.is_array()) return string_of(value, name);
  if (value.as_array().empty()) throw unsupported("[" + std::string(name) + "] must give a tag");
  for (const auto& tag : value.as_array()) string_of(tag, name);
  return std::string(value.as_array().front().as_string());
}

struct HighlightSettings {
  HighlightOptions options;
  std::string type;
  bool require_field_match = true;
};

// The options of a highlight body, or of one of its fields, over those it starts from.
HighlightSettings highlight_settings(const json::object& body, HighlightSettings out, bool field) {
  auto pre = false;
  auto post = false;
  for (const auto& [key, value] : body) {
    if (key == "fields" && !field) {
    } else if (key == "pre_tags") {
      out.options.pre_tag = first_tag(value, key);
      pre = true;
    } else if (key == "post_tags") {
      out.options.post_tag = first_tag(value, key);
      post = true;
    } else if (key == "fragment_size") {
      out.options.fragment_size = highlight_size(value, key);
    } else if (key == "number_of_fragments") {
      out.options.number_of_fragments = highlight_size(value, key);
    } else if (key == "no_match_size") {
      out.options.no_match_size = highlight_size(value, key);
    } else if (key == "require_field_match") {
      out.require_field_match = flag(value, key);
    } else if (key == "type") {
      out.type = string_of(value, key);
    } else if (key == "order") {
      const auto order = string_of(value, key);
      if (order != "score" && order != "none") throw unsupported("[order] must be score or none, not [" + order + "]");
      out.options.by_score = order == "score";
    } else if (key == "encoder" && !field) {
      const auto encoder = string_of(value, key);
      if (encoder != "html" && encoder != "default") throw unsupported("[encoder] must be default or html, not [" + encoder + "]");
      out.options.html = encoder == "html";
    } else if (key == "fragmenter") {
      const auto fragmenter = string_of(value, key);
      if (fragmenter != "span" && fragmenter != "simple") throw unsupported("unknown fragmenter option [" + fragmenter + "]");
      out.options.fragmenter = fragmenter == "simple" ? Fragmenter::kSimple : Fragmenter::kSpan;
    } else if (among(key, {"highlight_query", "matched_fields", "phrase_limit", "force_source", "boundary_scanner", "boundary_scanner_locale", "boundary_chars",
                           "boundary_max_scan", "fragment_offset", "tags_schema", "max_analyzed_offset"})) {
      throw unsupported("highlight's [" + std::string(key) + "] is not supported by fintand yet");
    } else {
      throw parsing("[highlight] unknown field [" + std::string(key) + "]");
    }
  }
  if (pre != post) throw unsupported(pre ? "pre_tags are set but post_tags are not set" : "post_tags are set but pre_tags are not set");
  return out;
}

bool glob(std::string_view pattern, std::string_view text, bool prefix);

std::vector<HighlightField> highlights_of(const json::value& value, const query::Query& query, const Mapping& mapping) {
  const auto& body = object_of(value, "highlight");
  const auto shared = highlight_settings(body, {}, false);
  std::vector<HighlightField> out;
  const auto add = [&](std::string_view name, const json::value& options) {
    const auto settings = highlight_settings(object_of(options, name), shared, true);
    const auto pattern = name.find('*') != std::string_view::npos;
    for (const auto& mapped : mapping.fields) {
      if (pattern ? !glob(name, mapped.name, false) : mapped.name != name) continue;
      const auto kind = kind_of(mapping, mapped.name);
      if (kind != Kind::kText && kind != Kind::kKeyword) continue;
      out.push_back(
          HighlightField{.name = mapped.name,
                         .source = mapped.parent.empty() ? mapped.name : mapped.parent,
                         .type = settings.type,
                         .field = field_of(mapped),
                         .ignore_above = mapped.ignore_above,
                         .options = settings.options,
                         .marks = highlight_marks(query, mapping, settings.require_field_match ? std::optional<std::string_view>(mapped.name) : std::nullopt)});
    }
  };
  for (const auto& [key, fields] : body) {
    if (key != "fields") continue;
    if (fields.is_array()) {
      for (const auto& entry : fields.as_array()) {
        const auto& one = object_of(entry, "fields");
        if (one.size() != 1) throw parsing("[highlight] [fields] given as an array must hold objects of one field each");
        for (const auto& [name, options] : one) add(name, options);
      }
    } else {
      for (const auto& [name, options] : object_of(fields, "fields")) add(name, options);
    }
  }
  return out;
}

// A body's docvalue_fields: each a field's name, or an object naming one, whose doc values each hit carries, from the
// index's columns as Elasticsearch's come from its doc values: a keyword's normalised, ascending and distinct. A keyword,
// boolean, number or date field only; a name not mapped gives nothing, as in Elasticsearch. (The body's "fields" is
// another thing, values as the source holds them, and is not taken yet.)
void add_fields(const json::value& value, std::string_view key, const Mapping& mapping, Search& out) {
  if (!value.is_array()) throw parsing("[" + std::string(key) + "] must be an array of fields");
  for (const auto& entry : value.as_array()) {
    std::string name;
    if (entry.is_string()) {
      name = std::string(entry.as_string());
    } else if (entry.is_object()) {
      for (const auto& [option, given] : entry.as_object()) {
        if (option != "field") throw unsupported("[" + std::string(key) + "] takes only a field's name from fintand yet, not [" + std::string(option) + "]");
        name = string_of(given, "field");
      }
      if (name.empty()) throw parsing("[" + std::string(key) + "] needs a field");
    } else {
      throw parsing("[" + std::string(key) + "] must be an array of fields");
    }
    if (name.find('*') != std::string::npos)
      throw unsupported("[" + std::string(key) + "] takes a field's whole name from fintand yet, not a pattern: " + name);
    if (std::find(out.request.fields.begin(), out.request.fields.end(), name) != out.request.fields.end()) continue;
    const auto* mapped = field_in(mapping, name);
    if (mapped != nullptr) {
      const auto type = field_of(*mapped).type;
      if (type == schema::FieldType::kText)
        throw unsupported(
            "Text fields are not optimised for operations that require per-document field data like aggregations and sorting, so these "
            "operations are disabled by default. Please use a keyword field instead. Alternatively, set fielddata=true on [" +
            name + "] in order to load field data by uninverting the inverted index. Note that this can use significant memory.");
      if (type == schema::FieldType::kWildcard)
        throw unsupported("[" + std::string(key) + "] gives a keyword, boolean, number or date field's doc values from fintand yet, and [" + name + "] is " +
                          mapped->type);
    }
    out.request.fields.push_back(name);
    out.field_types.push_back(mapped != nullptr ? mapped->type : "");
  }
}

}  // namespace

query::Query parse_query(const dannan::json::value& query, const Mapping& mapping) { return QueryReader(mapping).read(query); }

Search parse_search(const dannan::json::value& body, const Mapping& mapping, std::optional<std::string_view> member) {
  Search out;
  out.request.query = query::Query{query::MatchAll{}};
  if (body.is_null()) return out;
  const auto& object = object_of(body, "search");
  QueryReader queries(mapping);
  const json::value* after = nullptr;
  const json::value* highlight = nullptr;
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
    } else if (key == "highlight") {
      highlight = &value;
    } else if (key == "aggs" || key == "aggregations") {
      if (aggregations_given) throw parsing("Found two aggregation definitions: aggs and aggregations");
      aggregations_given = true;
      for (const auto& [name, definition] : object_of(value, key)) add_aggregation(name, definition, mapping, out);
    } else if (key == "docvalue_fields") {
      add_fields(value, key, mapping, out);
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
  if (highlight != nullptr) out.highlights = highlights_of(*highlight, out.request.query, mapping);
  for (const auto& key : out.request.sort) {
    const auto* mapped = key.field.empty() ? nullptr : field_in(mapping, key.field);
    out.sort_types.push_back(mapped != nullptr ? mapped->type : "");
  }
  const auto window = out.request.from + out.request.size;
  if (out.request.from > query::kMaxResultWindow || out.request.size > query::kMaxResultWindow || window > query::kMaxResultWindow)
    throw unsupported("Result window is too large, from + size must be less than or equal to: [" + std::to_string(query::kMaxResultWindow) + "] but was [" +
                      std::to_string(window) + "].");
  if (after != nullptr) {
    if (!out.sorted) throw unsupported("search_after needs a sort: fintand's hits give their sort values, then their id, only when sorted");
    if (out.request.from != 0) throw unsupported("[from] parameter must be set to 0 when [search_after] is used");
    const auto keys = out.request.sort.size();
    const std::size_t last = member ? 2 : 1;
    if (!after->is_array() || after->as_array().size() != keys + last || !after->as_array().back().is_string() || !after->as_array()[keys].is_string())
      throw unsupported("search_after takes " + std::to_string(keys + last) + " values: a hit's value for each sort key, then its " +
                        (member ? "index and id, as a search of a list or pattern of indexes" : "id, as a search of one index named outright") +
                        " gives them in \"sort\"");
    query::Cursor cursor;
    const auto& values = after->as_array();
    for (std::size_t at = 0; at < keys; ++at) cursor.values.push_back(cursor_value(values[at], out.sort_types[at]));
    cursor.id = std::string(values.back().as_string());
    if (member) {
      // Where the sort values tie, an index before the cursor's has been given whole and one after it not at all.
      const std::string_view index = values[keys].as_string();
      if (*member < index) cursor.id = std::string(schema::kMaxDocumentId + 1, '\xff');
      if (*member > index) cursor.id.clear();
    }
    out.request.search_after = std::move(cursor);
  }
  return out;
}

namespace {

// A whole number within a double's exact range as an integer, as Elasticsearch writes a long; any other as a double.
json::value number_json(double value) {
  if (std::isfinite(value) && value == std::floor(value) && std::fabs(value) < 9007199254740992.0) return static_cast<std::int64_t>(value);
  return value;
}

json::value count_json(std::uint64_t value) { return static_cast<std::int64_t>(value); }

bool is_date(const std::string& type) { return type == "date" || type == "date_nanos"; }

// Whether the pattern matches the text, '*' standing for any run of characters (dots included); with `prefix`, whether
// it matches some text that begins with this one.
bool glob(std::string_view pattern, std::string_view text, bool prefix) {
  std::size_t p = 0;
  std::size_t t = 0;
  std::size_t star = std::string_view::npos;
  std::size_t mark = 0;
  while (t < text.size()) {
    if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      mark = t;
    } else if (p < pattern.size() && pattern[p] == text[t]) {
      ++p;
      ++t;
    } else if (star != std::string_view::npos) {
      p = star + 1;
      t = ++mark;
    } else {
      return false;
    }
  }
  if (prefix) return true;
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

bool any_match(const std::vector<std::string>& patterns, std::string_view path, bool prefix) {
  return std::any_of(patterns.begin(), patterns.end(), [&](const std::string& pattern) { return glob(pattern, path, prefix); });
}

json::object filter_object(const json::object& from, const std::string& prefix, bool whole, const SourceFilter& filter);

// A value under `path` as the filter keeps it: whole when included (excludes still apply within), else only what its
// objects' fields keep.
json::value filter_value(const json::value& value, const std::string& path, bool whole, const SourceFilter& filter) {
  if (value.is_object()) return filter_object(value.as_object(), path + ".", whole, filter);
  if (value.is_array()) {
    json::array out;
    for (const auto& entry : value.as_array()) {
      if (entry.is_object()) {
        auto kept = filter_object(entry.as_object(), path + ".", whole, filter);
        if (whole || !kept.empty()) out.push_back(std::move(kept));
      } else if (whole) {
        out.push_back(entry);
      }
    }
    return out;
  }
  return value;
}

json::object filter_object(const json::object& from, const std::string& prefix, bool whole, const SourceFilter& filter) {
  json::object out;
  for (const auto& [key, value] : from) {
    const auto path = prefix + std::string(key);
    if (any_match(filter.excludes, path, false)) continue;
    if (whole || any_match(filter.includes, path, false)) {
      out[key] = filter_value(value, path, true, filter);
    } else if (any_match(filter.includes, path + ".", true)) {
      auto kept = filter_value(value, path, false, filter);
      if ((kept.is_object() && !kept.as_object().empty()) || (kept.is_array() && !kept.as_array().empty())) out[key] = std::move(kept);
    }
  }
  return out;
}

// The values at a dotted path as text, arrays flattened: each key may itself hold dots, as a source may give them.
void values_at(const json::value& value, std::string_view path, std::vector<std::string>& into) {
  if (value.is_array()) {
    for (const auto& entry : value.as_array()) values_at(entry, path, into);
  } else if (value.is_object()) {
    for (const auto& [key, inner] : value.as_object()) {
      const std::string_view name = key;
      if (path == name)
        values_at(inner, "", into);
      else if (!name.empty() && path.size() > name.size() && path.starts_with(name) && path[name.size()] == '.')
        values_at(inner, path.substr(name.size() + 1), into);
    }
  } else if (path.empty() && !value.is_null()) {
    into.push_back(value.is_string() ? std::string(value.as_string()) : text_of(value));
  }
}

json::object highlight_json(const json::value& source, const std::vector<HighlightField>& fields, const Highlighters& highlighters) {
  json::object out;
  for (const auto& field : fields) {
    std::vector<std::string> values;
    values_at(source, field.source, values);
    if (field.ignore_above) std::erase_if(values, [&](const std::string& value) { return unicode::decode_utf8(value).size() > *field.ignore_above; });
    for (const auto& value : values)
      if (const auto length = utf16_length(value); length > kMaxAnalyzedOffset)
        throw unsupported("The length [" + std::to_string(length) + "] of field [" + field.name +
                          "] exceeds the [index.highlight.max_analyzed_offset] limit [" + std::to_string(kMaxAnalyzedOffset) + "].");
    const auto fragments = highlighter(highlighters, field.type, field.name).fragments(values, field);
    if (fragments.empty()) continue;
    json::array list;
    for (const auto& fragment : fragments) list.push_back(json::value(fragment));
    out[field.name] = std::move(list);
  }
  return out;
}

json::value sort_json(const query::SortValue& value) {
  if (const auto* number = std::get_if<double>(&value)) return number_json(*number);
  if (const auto* whole = std::get_if<std::int64_t>(&value)) return json::value(*whole);
  if (const auto* whole = std::get_if<std::uint64_t>(&value)) return json::value(*whole);
  if (const auto* term = std::get_if<std::string>(&value)) return json::value(*term);
  return nullptr;
}

// A value of a hit's fields, as Elasticsearch gives it: a date's as its text, a boolean's as true or false.
json::value field_json(const query::SortValue& value, const std::string& field_type) {
  if (const auto* term = std::get_if<std::string>(&value)) return field_type == "boolean" ? json::value(*term == "true") : json::value(*term);
  if (const auto* number = std::get_if<double>(&value)) return is_date(field_type) ? json::value(format_date_value(*number)) : number_json(*number);
  if (const auto* whole = std::get_if<std::int64_t>(&value)) return is_date(field_type) ? json::value(format_date(*whole)) : json::value(*whole);
  if (const auto* whole = std::get_if<std::uint64_t>(&value)) return json::value(*whole);
  return nullptr;
}

// A bucket's key: a boolean's as 1 or 0 with its term as key_as_string, a date's as milliseconds with the date.
void put_key(json::object& bucket, const query::SortValue& key, const std::string& field_type) {
  if (const auto* term = std::get_if<std::string>(&key)) {
    if (field_type == "boolean") {
      bucket["key"] = *term == "true" ? 1 : 0;
      bucket["key_as_string"] = *term;
    } else {
      bucket["key"] = *term;
    }
  } else if (const auto* number = std::get_if<double>(&key)) {
    if (is_date(field_type)) bucket["key_as_string"] = format_date_value(*number);
    bucket["key"] = number_json(*number);
  } else if (const auto* whole = std::get_if<std::int64_t>(&key)) {
    if (is_date(field_type)) bucket["key_as_string"] = format_date(*whole);
    bucket["key"] = *whole;
  } else if (const auto* unsigned_whole = std::get_if<std::uint64_t>(&key)) {
    bucket["key"] = *unsigned_whole;
  } else {
    bucket["key"] = nullptr;
  }
}

std::string_view terms_type(const std::string& field_type) {
  if (field_type == "boolean" || field_type == "long" || field_type == "integer" || field_type == "short" || field_type == "byte" ||
      field_type == "unsigned_long" || is_date(field_type))
    return "lterms";
  if (field_type == "double" || field_type == "float" || field_type == "half_float") return "dterms";
  return "sterms";
}

// One aggregation's answer, and the type typed_keys names it by.
std::pair<std::string, json::object> aggregation_json(const AggregationShape& shape, const query::AggregationResult& result) {
  json::object out;
  if (const auto* buckets = std::get_if<std::vector<query::Bucket>>(&result.value)) {
    json::array list;
    std::uint64_t other = 0;
    for (std::size_t at = 0; at < buckets->size(); ++at) {
      const auto& bucket = (*buckets)[at];
      if (shape.kind == AggregationKind::kTerms && at >= shape.size) {
        other += bucket.count;
        continue;
      }
      json::object entry;
      put_key(entry, bucket.key, shape.field_type);
      entry["doc_count"] = count_json(bucket.count);
      list.push_back(std::move(entry));
    }
    if (shape.kind == AggregationKind::kTerms) {
      out["doc_count_error_upper_bound"] = 0;
      out["sum_other_doc_count"] = count_json(other);
    }
    out["buckets"] = std::move(list);
    if (shape.kind == AggregationKind::kTerms) return {std::string(terms_type(shape.field_type)), std::move(out)};
    return {shape.kind == AggregationKind::kHistogram ? "histogram" : "date_histogram", std::move(out)};
  }
  const auto stats = std::get_if<query::Stats>(&result.value) != nullptr ? std::get<query::Stats>(result.value) : query::Stats{};
  const auto empty = stats.count == 0;
  const auto date = is_date(shape.field_type);
  // A value null when no value was seen (a sum is then 0), and its date beside it on a date field.
  const auto put = [&](std::string_view name, double value, bool nullable) {
    out[name] = empty && nullable ? json::value(nullptr) : number_json(value);
    if (date && !empty) out[std::string(name) + "_as_string"] = format_date_value(value);
  };
  switch (shape.kind) {
    case AggregationKind::kStats:
      out["count"] = count_json(stats.count);
      put("min", stats.min, true);
      put("max", stats.max, true);
      put("avg", stats.avg, true);
      put("sum", stats.sum, false);
      return {"stats", std::move(out)};
    case AggregationKind::kMin:
      put("value", stats.min, true);
      return {"min", std::move(out)};
    case AggregationKind::kMax:
      put("value", stats.max, true);
      return {"max", std::move(out)};
    case AggregationKind::kSum:
      put("value", stats.sum, false);
      return {"sum", std::move(out)};
    case AggregationKind::kAvg:
      put("value", stats.avg, true);
      return {"avg", std::move(out)};
    default:
      out["value"] = count_json(stats.count);
      return {"value_count", std::move(out)};
  }
}

}  // namespace

std::string format_date_value(double milliseconds) {
  constexpr double kPast = 9223372036854775808.0;  // 2^63, the first double past a long
  if (std::isnan(milliseconds)) return format_date(0);
  if (milliseconds >= kPast) return format_date(std::numeric_limits<std::int64_t>::max());
  if (milliseconds <= -kPast) return format_date(std::numeric_limits<std::int64_t>::min());
  return format_date(static_cast<std::int64_t>(milliseconds));  // toward zero, as Java's cast
}

SourceFilter parse_source(const json::value& value) { return source_filter(value); }

dannan::json::object filter_source(const dannan::json::object& source, const SourceFilter& filter) {
  return filter_object(source, "", filter.includes.empty(), filter);
}

dannan::json::object search_shards(std::size_t shards, const dannan::json::array& failures) {
  json::object out{
      {"total", count_json(shards)}, {"successful", count_json(shards - failures.size())}, {"skipped", 0}, {"failed", count_json(failures.size())}};
  if (!failures.empty()) out["failures"] = failures;
  return out;
}

dannan::json::object search_reply(const std::vector<SearchedIndex>& parts, const Found& found, const Fetch& fetch, const Highlighters& highlighters,
                                  const ReplyOptions& options) {
  for (const auto& part : parts)
    for (const auto& field : part.search.highlights) highlighter(highlighters, field.type, field.name);
  // What the body asks is the same for every index, but for the fields its highlights name.
  const auto& search = parts.front().search;
  const auto scored =
      !search.sorted || std::any_of(search.request.sort.begin(), search.request.sort.end(), [](const query::SortKey& key) { return key.field.empty(); });
  const auto filtered = !search.source.includes.empty() || !search.source.excludes.empty();
  // The store is asked only for what the reply shows of it, and once for the page.
  const auto fetched = [&](std::size_t part) {
    return search.source.enabled || !parts[part].search.highlights.empty() || search.version || search.seq_no_primary_term;
  };
  std::vector<std::pair<std::string, std::string>> wanted;
  for (const auto& [part, hit] : found.hits)
    if (fetched(part)) wanted.emplace_back(parts[part].index, hit.id);
  auto stores = wanted.empty() ? std::vector<std::optional<Stored>>{} : fetch(wanted);
  if (stores.size() != wanted.size())
    throw std::logic_error("search_reply: the fetch answered " + std::to_string(stores.size()) + " of " + std::to_string(wanted.size()));
  std::size_t next = 0;
  json::array hits;
  std::optional<double> best;
  for (const auto& [part, hit] : found.hits) {
    const auto& index = parts[part].index;
    const auto& highlights = parts[part].search.highlights;
    std::optional<Stored> stored;
    if (fetched(part)) {
      stored = std::move(stores[next++]);
      if (!stored) continue;
    }
    json::object entry{{"_index", index}, {"_id", hit.id}};
    if (search.version) entry["_version"] = count_json(stored->version);
    if (search.seq_no_primary_term) {
      entry["_seq_no"] = count_json(stored->seq_no);
      entry["_primary_term"] = count_json(stored->primary_term);
    }
    entry["_score"] = scored ? json::value(hit.score) : json::value(nullptr);
    if (scored) best = std::max(best.value_or(hit.score), hit.score);
    std::uint64_t bytes = search.source.enabled ? stored->source.size() : 0;  // filtered, no longer
    if (search.source.enabled || !highlights.empty()) {
      if (auto source = json::parse(stored->source); source && source->is_object()) {
        if (auto highlight = highlight_json(*source, highlights, highlighters); !highlight.empty()) {
          json::value shown(std::move(highlight));
          bytes += json::to_bytes(shown).size();
          entry["highlight"] = std::move(shown);
        }
        if (search.source.enabled) entry["_source"] = filtered ? json::value(filter_source(source->as_object(), search.source)) : std::move(*source);
      }
    }
    if (!hit.fields.empty()) {
      const auto& asked = parts[part].search;
      json::object fields;
      for (std::size_t n = 0; n < hit.fields.size() && n < asked.request.fields.size(); ++n) {
        if (hit.fields[n].empty()) continue;
        json::array values;
        for (const auto& value : hit.fields[n]) values.push_back(field_json(value, asked.field_types[n]));
        fields[asked.request.fields[n]] = std::move(values);
      }
      if (!fields.empty()) {
        json::value shown(std::move(fields));
        bytes += json::to_bytes(shown).size();
        entry["fields"] = std::move(shown);
      }
    }
    if (search.sorted) {
      json::array sort;
      for (const auto& value : hit.sort) sort.push_back(sort_json(value));
      if (options.index_in_sort) sort.push_back(json::value(index));
      sort.push_back(json::value(hit.id));
      entry["sort"] = std::move(sort);
    }
    if (options.hold) options.hold(index, bytes);
    hits.push_back(std::move(entry));
  }
  json::object out{{"took", options.took ? options.took() : 0},
                   {"timed_out", false},
                   {"_shards", search_shards(options.shards, options.failures)},
                   {"hits", json::object{{"total", options.total_as_int ? count_json(found.total)
                                                                        : json::value(json::object{{"value", count_json(found.total)}, {"relation", "eq"}})},
                                         {"max_score", best ? json::value(*best) : json::value(nullptr)},
                                         {"hits", std::move(hits)}}}};
  if (!found.shapes.empty()) {
    json::object aggregations;
    for (std::size_t at = 0; at < found.shapes.size() && at < found.aggregations.size(); ++at) {
      const auto& result = found.aggregations[at];
      auto [type, body] = aggregation_json(found.shapes[at], result);
      aggregations[options.typed_keys ? type + "#" + result.name : result.name] = std::move(body);
    }
    out["aggregations"] = std::move(aggregations);
  }
  return out;
}

}  // namespace fintan::server

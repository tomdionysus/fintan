//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/highlight.h"

#include <algorithm>
#include <type_traits>
#include <utility>
#include <variant>

#include "fintan/analysis/analyser.h"
#include "fintan/query/term_match.h"
#include "fintan/unicode/utf8.h"

namespace fintan::server {

namespace {

class MarkReader {
 public:
  MarkReader(const Mapping& mapping, std::optional<std::string_view> name, HighlightMarks& out) : _mapping(mapping), _name(name), _out(out) {}

  void read(const query::Query& query) {
    std::visit([&](const auto& node) { take(node); }, query.node);
  }

 private:
  // The text or keyword field a clause names, when its terms are marked here.
  std::optional<schema::Field> field_of_clause(const std::string& name) const {
    if (_name && *_name != name) return std::nullopt;
    const auto at = std::find_if(_mapping.fields.begin(), _mapping.fields.end(), [&](const MappedField& field) { return field.name == name; });
    if (at == _mapping.fields.end() || at->type == "boolean") return std::nullopt;
    auto field = field_of(*at);
    if (field.type != schema::FieldType::kText && field.type != schema::FieldType::kKeyword) return std::nullopt;
    return field;
  }

  static bool is_keyword(const schema::Field& field) { return field.type == schema::FieldType::kKeyword; }

  // A keyword field that folds folds what a query gives it, as it folded the values; a text field takes it as it is.
  static std::string folded(const schema::Field& field, const std::string& value) {
    return is_keyword(field) ? analysis::analyse_keyword(value, field.fold_keyword) : value;
  }

  void take(const query::Term& node) {
    if (const auto field = field_of_clause(node.field)) _out.terms.insert(folded(*field, node.value));
  }

  void take(const query::Match& node) {
    const auto field = field_of_clause(node.field);
    if (!field) return;
    if (is_keyword(*field)) {
      _out.terms.insert(folded(*field, node.text));
    } else {
      for (auto& token : analysis::analyse(node.text, field->analyser)) _out.terms.insert(std::move(token.term));
    }
  }

  void take(const query::Phrase& node) { phrase(node.field, node.text, false); }
  void take(const query::PhrasePrefix& node) { phrase(node.field, node.text, true); }

  void phrase(const std::string& name, const std::string& text, bool prefix) {
    const auto field = field_of_clause(name);
    if (!field) return;
    if (is_keyword(*field)) {
      if (prefix)
        begins(folded(*field, text));
      else
        _out.terms.insert(folded(*field, text));
      return;
    }
    // A word's whole term comes first at its position; its edge n-grams play no part.
    MarkedPhrase marked;
    marked.prefix = prefix;
    for (auto& token : analysis::analyse(text, field->analyser)) {
      if (!marked.positions.empty() && marked.positions.back() == token.position) continue;
      marked.positions.push_back(token.position);
      marked.words.push_back(std::move(token.term));
    }
    if (marked.words.empty()) return;
    const auto first = marked.positions.front();
    for (auto& position : marked.positions) position -= first;
    _out.phrases.push_back(std::move(marked));
  }

  void begins(std::string prefix) {
    _out.patterns.emplace_back([prefix = std::move(prefix)](std::string_view term) { return term.starts_with(prefix); });
  }

  void take(const query::Prefix& node) {
    if (const auto field = field_of_clause(node.field)) begins(folded(*field, node.value));
  }

  void take(const query::Wildcard& node) {
    if (const auto field = field_of_clause(node.field))
      _out.patterns.emplace_back([pattern = folded(*field, node.pattern)](std::string_view term) { return query::wildcard_matches(pattern, term); });
  }

  void take(const query::Regexp& node) {
    if (field_of_clause(node.field))
      _out.patterns.emplace_back([regexp = query::CompiledRegexp(node.pattern)](std::string_view term) { return regexp.matches(term); });
  }

  void take(const query::Fuzzy& node) {
    const auto field = field_of_clause(node.field);
    if (!field) return;
    const auto value = unicode::decode_utf8(folded(*field, node.value));
    const auto fixed = std::min(node.prefix_length, value.size());
    _out.patterns.emplace_back([prefix = value.substr(0, fixed), rest = unicode::encode_utf8(std::u32string_view(value).substr(fixed)), edits = node.edits,
                                transpositions = node.transpositions](std::string_view bytes) {
      const auto term = unicode::decode_utf8(bytes);
      if (!term.starts_with(prefix)) return false;
      return query::within_edits(rest, unicode::encode_utf8(std::u32string_view(term).substr(prefix.size())), edits, transpositions);
    });
  }

  void take(const query::Bool& node) {
    for (const auto* clauses : {&node.must, &node.filter, &node.should})
      for (const auto& clause : *clauses) read(clause);
  }

  void take(const query::Range&) {}
  void take(const query::Exists&) {}
  void take(const query::MatchAll&) {}
  void take(const query::Ids&) {}

  const Mapping& _mapping;
  std::optional<std::string_view> _name;
  HighlightMarks& _out;
};

}  // namespace

const Highlighter& highlighter(const Highlighters& highlighters, const std::string& type, const std::string& field) {
  const auto at = highlighters.engines.find(type.empty() ? highlighters.fallback : type);
  if (at == highlighters.engines.end())
    throw EsError("illegal_argument_exception", "unknown highlighter type [" + type + "] for the field [" + field + "]: fintand does not have it yet");
  return *at->second;
}

HighlightMarks highlight_marks(const query::Query& query, const Mapping& mapping, std::optional<std::string_view> name) {
  HighlightMarks out;
  MarkReader(mapping, name, out).read(query);
  return out;
}

std::size_t utf16_length(std::string_view text) {
  std::size_t units = 0;
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if ((byte & 0xC0U) != 0x80U) units += byte >= 0xF0U ? 2 : 1;
  }
  return units;
}

}  // namespace fintan::server

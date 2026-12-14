//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/reference/reference_index.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "fintan/query/term_match.h"
#include "fintan/unicode/normalize.h"
#include "fintan/unicode/utf8.h"

namespace fintan::reference {
namespace {

// The gap between the positions of one field's values, so no phrase spans two (Elasticsearch's
// position_increment_gap).
constexpr std::uint32_t kValueGap = 100;

}  // namespace

ReferenceIndex::ReferenceIndex(schema::Schema schema) : _schema(std::move(schema)) {}

ReferenceIndex::Entry ReferenceIndex::index(const schema::Document& document) const {
  Entry entry{document, {}};
  // Where each field's next value starts: 0 for its first, past the last position plus the gap for the rest.
  std::map<std::string, std::uint32_t, std::less<>> next_base;
  for (const auto& [name, value] : document.values) {
    const auto& field = *_schema.find(name);
    auto& indexed = entry.fields[name];
    auto& base = next_base[name];
    std::uint32_t last = base;
    if (field.type == schema::FieldType::kText) {
      std::set<std::uint32_t> used;
      for (const auto& token : analysis::analyse(std::get<std::string>(value), field.analyser)) {
        last = base + token.position;
        indexed.positions[token.term].push_back(last);
        used.insert(token.position);
      }
      indexed.length += used.size();
    } else if (field.type == schema::FieldType::kKeyword) {
      indexed.positions[analysis::analyse_keyword(std::get<std::string>(value), field.fold_keyword)].push_back(base);
      indexed.length += 1;
    }
    base = last + kValueGap;
  }
  return entry;
}

PutOutcome ReferenceIndex::put(const schema::Document& document) {
  schema::validate(document, _schema);
  const auto held = _versions.find(document.id);
  if (held != _versions.end() && document.version < held->second) return PutOutcome::kStale;
  const bool added = !_entries.contains(document.id);
  _entries.insert_or_assign(document.id, index(document));
  _versions.insert_or_assign(document.id, document.version);
  return added ? PutOutcome::kAdded : PutOutcome::kReplaced;
}

RemoveOutcome ReferenceIndex::remove(std::string_view id, std::uint64_t version) {
  const auto held = _versions.find(id);
  if (held != _versions.end() && version < held->second) return RemoveOutcome::kStale;
  _versions.insert_or_assign(std::string(id), version);
  const auto entry = _entries.find(id);
  if (entry == _entries.end()) return RemoveOutcome::kAbsent;
  _entries.erase(entry);
  return RemoveOutcome::kRemoved;
}

std::size_t ReferenceIndex::size() const { return _entries.size(); }

std::optional<schema::Document> ReferenceIndex::get(std::string_view id) const {
  const auto entry = _entries.find(id);
  if (entry == _entries.end()) return std::nullopt;
  return entry->second.document;
}

const schema::Field* ReferenceIndex::text_or_keyword(std::string_view name, const char* query) const {
  const auto* field = _schema.find(name);
  if (field && field->type != schema::FieldType::kText && field->type != schema::FieldType::kKeyword)
    throw std::invalid_argument(std::string("a ") + query + " query takes a text or keyword field, and " + field->name + " is neither");
  return field;
}

const schema::Field* ReferenceIndex::number_or_time(std::string_view name, const char* query) const {
  const auto* field = _schema.find(name);
  if (field && field->type != schema::FieldType::kNumber && field->type != schema::FieldType::kTime)
    throw std::invalid_argument(std::string("a ") + query + " query takes a number or time field, and " + field->name + " is neither");
  return field;
}

ReferenceIndex::Statistics ReferenceIndex::statistics(const schema::Field& field) const {
  Statistics out;
  double total_length = 0;
  for (const auto& [id, entry] : _entries) {
    const auto indexed = entry.fields.find(field.name);
    if (indexed == entry.fields.end() || indexed->second.positions.empty()) continue;
    out.documents += 1;
    total_length += static_cast<double>(indexed->second.length);
  }
  if (out.documents > 0) out.average_length = total_length / out.documents;
  return out;
}

double ReferenceIndex::idf(const schema::Field& field, std::string_view term, const Statistics& statistics) const {
  double holding = 0;
  for (const auto& [id, entry] : _entries) {
    const auto indexed = entry.fields.find(field.name);
    if (indexed != entry.fields.end() && indexed->second.positions.contains(term)) holding += 1;
  }
  return std::log(1 + (statistics.documents - holding + 0.5) / (holding + 0.5));
}

double ReferenceIndex::saturation(const schema::Field& field, double frequency, std::size_t length, const Statistics& statistics) const {
  const double norm =
      field.type == schema::FieldType::kText ? kBm25K1 * (1 - kBm25B + kBm25B * static_cast<double>(length) / statistics.average_length) : kBm25K1;
  return frequency / (frequency + norm);
}

ReferenceIndex::Scores ReferenceIndex::score_terms(const schema::Field& field, const std::vector<std::string>& terms) const {
  const Statistics stats = statistics(field);
  Scores scores;
  for (const auto& term : terms) {
    const double term_idf = idf(field, term, stats);
    for (const auto& [id, entry] : _entries) {
      const auto indexed = entry.fields.find(field.name);
      if (indexed == entry.fields.end()) continue;
      const auto positions = indexed->second.positions.find(term);
      if (positions == indexed->second.positions.end()) continue;
      scores[id] += term_idf * saturation(field, static_cast<double>(positions->second.size()), indexed->second.length, stats);
    }
  }
  return scores;
}

ReferenceIndex::Scores ReferenceIndex::score_phrase(const schema::Field& field, const std::vector<analysis::Token>& words) const {
  Scores scores;
  if (words.empty()) return scores;
  const Statistics stats = statistics(field);
  double idf_sum = 0;
  for (const auto& word : words) idf_sum += idf(field, word.term, stats);
  for (const auto& [id, entry] : _entries) {
    const auto indexed = entry.fields.find(field.name);
    if (indexed == entry.fields.end()) continue;
    const auto& positions = indexed->second.positions;
    // Each place the first word stands is a match if every other word stands at the same distance from it as in the
    // query.
    std::vector<const std::vector<std::uint32_t>*> lists;
    for (const auto& word : words) {
      const auto found = positions.find(word.term);
      if (found == positions.end()) break;
      lists.push_back(&found->second);
    }
    if (lists.size() != words.size()) continue;
    double frequency = 0;
    for (const std::uint32_t start : *lists.front()) {
      bool all = true;
      for (std::size_t k = 1; k < words.size() && all; ++k) {
        const std::uint32_t want = start + (words[k].position - words.front().position);
        all = std::binary_search(lists[k]->begin(), lists[k]->end(), want);
      }
      if (all) frequency += 1;
    }
    if (frequency > 0) scores[id] = idf_sum * saturation(field, frequency, indexed->second.length, stats);
  }
  return scores;
}

ReferenceIndex::Scores ReferenceIndex::matching_terms(const schema::Field& field, const std::function<bool(std::string_view)>& matches) const {
  Scores scores;
  for (const auto& [id, entry] : _entries) {
    const auto indexed = entry.fields.find(field.name);
    if (indexed == entry.fields.end()) continue;
    for (const auto& [term, positions] : indexed->second.positions) {
      if (matches(term)) {
        scores[id] = 1;
        break;
      }
    }
  }
  return scores;
}

ReferenceIndex::Scores ReferenceIndex::evaluate_bool(const query::Bool& node) const {
  const std::size_t minimum = node.minimum_should_match.value_or(!node.should.empty() && node.must.empty() && node.filter.empty() ? 1 : 0);
  std::map<std::string, std::size_t, std::less<>> matched;
  Scores should_scores;
  for (const auto& clause : node.should) {
    for (const auto& [id, score] : evaluate(clause)) {
      matched[id] += 1;
      should_scores[id] += score;
    }
  }
  // The candidates: those every must and filter clause matches, scored by the must clauses; with no such clause,
  // every document, or, when a should clause is needed, those some should clause matches.
  std::optional<Scores> required;
  const auto require = [&](const query::Query& clause, bool scoring) {
    const Scores found = evaluate(clause);
    Scores kept;
    if (!required) {
      for (const auto& [id, score] : found) kept[id] = scoring ? score : 0.0;
    } else {
      for (const auto& [id, score] : *required)
        if (const auto hit = found.find(id); hit != found.end()) kept[id] = score + (scoring ? hit->second : 0.0);
    }
    required = std::move(kept);
  };
  for (const auto& clause : node.must) require(clause, true);
  for (const auto& clause : node.filter) require(clause, false);
  Scores result;
  if (required) {
    result = std::move(*required);
  } else if (minimum == 0) {
    for (const auto& [id, entry] : _entries) result[id] = 0;
  } else {
    for (const auto& [id, score] : should_scores) result[id] = 0;
  }
  Scores kept;
  for (const auto& [id, score] : result) {
    const auto count = matched.find(id);
    const std::size_t n = count == matched.end() ? 0 : count->second;
    if (n < minimum) continue;
    kept[id] = score + (n > 0 ? should_scores[id] : 0.0);
  }
  for (const auto& clause : node.must_not)
    for (const auto& [id, score] : evaluate(clause)) kept.erase(id);
  return kept;
}

ReferenceIndex::Scores ReferenceIndex::evaluate(const query::Query& query) const {
  // A keyword field that folds folds what a query gives it, as it folded the values.
  const auto folded = [](const schema::Field& field, std::string_view value) {
    if (field.type != schema::FieldType::kKeyword || !field.fold_keyword) return std::string(value);
    return unicode::encode_utf8(unicode::nfkc_casefold(unicode::decode_utf8(value)));
  };
  return std::visit(
      [&](const auto& node) -> Scores {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, query::Bool>) {
          return evaluate_bool(node);
        } else if constexpr (std::is_same_v<Node, query::Term>) {
          const auto* field = text_or_keyword(node.field, "term");
          if (!field) return {};
          return score_terms(*field, {folded(*field, node.value)});
        } else if constexpr (std::is_same_v<Node, query::Match>) {
          const auto* field = text_or_keyword(node.field, "match");
          if (!field) return {};
          if (field->type == schema::FieldType::kKeyword) return score_terms(*field, {folded(*field, node.text)});
          std::vector<std::string> terms;
          for (auto& token : analysis::analyse(node.text, field->analyser)) terms.push_back(std::move(token.term));
          return score_terms(*field, terms);
        } else if constexpr (std::is_same_v<Node, query::Phrase>) {
          const auto* field = text_or_keyword(node.field, "phrase");
          if (!field) return {};
          if (field->type == schema::FieldType::kKeyword) return score_terms(*field, {folded(*field, node.text)});
          // A word's whole term comes first at its position; its edge n-grams play no part.
          std::vector<analysis::Token> words;
          for (auto& token : analysis::analyse(node.text, field->analyser))
            if (words.empty() || words.back().position != token.position) words.push_back(std::move(token));
          return score_phrase(*field, words);
        } else if constexpr (std::is_same_v<Node, query::Prefix>) {
          const auto* field = text_or_keyword(node.field, "prefix");
          if (!field) return {};
          const std::string prefix = folded(*field, node.value);
          return matching_terms(*field, [&](std::string_view term) { return term.starts_with(prefix); });
        } else if constexpr (std::is_same_v<Node, query::Wildcard>) {
          const auto* field = text_or_keyword(node.field, "wildcard");
          if (!field) return {};
          const std::string pattern = folded(*field, node.pattern);
          query::wildcard_matches(pattern, "");  // refuses an overlong pattern even when no term is held
          return matching_terms(*field, [&](std::string_view term) { return query::wildcard_matches(pattern, term); });
        } else if constexpr (std::is_same_v<Node, query::Regexp>) {
          const auto* field = text_or_keyword(node.field, "regexp");
          if (!field) return {};
          const query::CompiledRegexp regexp(node.pattern);
          return matching_terms(*field, [&](std::string_view term) { return regexp.matches(term); });
        } else if constexpr (std::is_same_v<Node, query::Fuzzy>) {
          const auto* field = text_or_keyword(node.field, "fuzzy");
          if (node.edits > query::kMaxEdits)
            throw std::invalid_argument("fuzzy edits " + std::to_string(node.edits) + " past " + std::to_string(query::kMaxEdits));
          if (!field) return {};
          const std::u32string value = unicode::decode_utf8(folded(*field, node.value));
          const std::size_t fixed = std::min(node.prefix_length, value.size());
          const std::u32string prefix = value.substr(0, fixed);
          const std::string rest = unicode::encode_utf8(std::u32string_view(value).substr(fixed));
          return matching_terms(*field, [&](std::string_view term_bytes) {
            const std::u32string term = unicode::decode_utf8(term_bytes);
            if (term.size() < fixed || term.compare(0, fixed, prefix) != 0) return false;
            return query::within_edits(rest, unicode::encode_utf8(std::u32string_view(term).substr(fixed)), node.edits, node.transpositions);
          });
        } else if constexpr (std::is_same_v<Node, query::Range>) {
          const auto* field = number_or_time(node.field, "range");
          if (!field) return {};
          const auto inside = [&](double value) {
            if (node.lower && (node.lower->inclusive ? value < node.lower->value : value <= node.lower->value)) return false;
            if (node.upper && (node.upper->inclusive ? value > node.upper->value : value >= node.upper->value)) return false;
            return true;
          };
          Scores scores;
          for (const auto& [id, entry] : _entries) {
            for (const auto& [name, value] : entry.document.values) {
              if (name != field->name) continue;
              const double number =
                  std::holds_alternative<double>(value) ? std::get<double>(value) : static_cast<double>(std::get<schema::Time>(value).milliseconds);
              if (inside(number)) {
                scores[id] = 1;
                break;
              }
            }
          }
          return scores;
        } else if constexpr (std::is_same_v<Node, query::Exists>) {
          Scores scores;
          for (const auto& [id, entry] : _entries) {
            const auto& values = entry.document.values;
            if (std::any_of(values.begin(), values.end(), [&](const auto& value) { return value.first == node.field; })) scores[id] = 1;
          }
          return scores;
        } else {
          static_assert(std::is_same_v<Node, query::Ids>);
          Scores scores;
          for (const auto& id : node.values)
            if (_entries.contains(id)) scores[id] = 1;
          return scores;
        }
      },
      query.node);
}

Results ReferenceIndex::search(const query::Query& query, std::size_t from, std::size_t size) const {
  const auto scores = evaluate(query);
  std::vector<Hit> hits;
  hits.reserve(scores.size());
  for (const auto& [id, score] : scores) hits.push_back({id, score});
  std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
  Results results;
  results.total = hits.size();
  for (std::size_t i = from; i < hits.size() && i - from < size; ++i) results.hits.push_back(std::move(hits[i]));
  return results;
}

}  // namespace fintan::reference

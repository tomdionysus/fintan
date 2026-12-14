//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/reference/reference_index.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "fintan/analysis/analyser.h"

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

ReferenceIndex::Scores ReferenceIndex::score_terms(const schema::Field& field, const std::vector<std::string>& terms) const {
  // The field's statistics, exact: the documents holding it, and their lengths.
  double documents = 0, total_length = 0;
  for (const auto& [id, entry] : _entries) {
    const auto indexed = entry.fields.find(field.name);
    if (indexed == entry.fields.end() || indexed->second.positions.empty()) continue;
    documents += 1;
    total_length += static_cast<double>(indexed->second.length);
  }
  Scores scores;
  if (documents == 0) return scores;
  const double average_length = total_length / documents;
  const bool normalised = field.type == schema::FieldType::kText;
  for (const auto& term : terms) {
    double holding = 0;
    for (const auto& [id, entry] : _entries) {
      const auto indexed = entry.fields.find(field.name);
      if (indexed != entry.fields.end() && indexed->second.positions.contains(term)) holding += 1;
    }
    if (holding == 0) continue;
    const double idf = std::log(1 + (documents - holding + 0.5) / (holding + 0.5));
    for (const auto& [id, entry] : _entries) {
      const auto indexed = entry.fields.find(field.name);
      if (indexed == entry.fields.end()) continue;
      const auto positions = indexed->second.positions.find(term);
      if (positions == indexed->second.positions.end()) continue;
      const double frequency = static_cast<double>(positions->second.size());
      const double norm = normalised ? kBm25K1 * (1 - kBm25B + kBm25B * static_cast<double>(indexed->second.length) / average_length) : kBm25K1;
      scores[id] += idf * frequency / (frequency + norm);
    }
  }
  return scores;
}

ReferenceIndex::Scores ReferenceIndex::evaluate(const query::Query& query) const {
  return std::visit(
      [&](const auto& node) -> Scores {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, query::Bool>) {
          const std::size_t minimum = node.minimum_should_match.value_or(node.must.empty() && !node.should.empty() ? 1 : 0);
          std::map<std::string, std::size_t, std::less<>> matched;
          Scores should_scores;
          for (const auto& clause : node.should)
            for (const auto& [id, score] : evaluate(clause)) {
              matched[id] += 1;
              should_scores[id] += score;
            }
          // The candidates: those every must clause matches; with none, every document (or, when a should clause is
          // needed, those some should clause matches).
          Scores result;
          if (!node.must.empty()) {
            result = evaluate(node.must.front());
            for (std::size_t i = 1; i < node.must.size(); ++i) {
              const auto next = evaluate(node.must[i]);
              Scores both;
              for (const auto& [id, score] : result)
                if (const auto found = next.find(id); found != next.end()) both[id] = score + found->second;
              result = std::move(both);
            }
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
        } else {
          const auto* field = _schema.find(node.field);
          if (!field) return {};
          if (field->type == schema::FieldType::kNumber || field->type == schema::FieldType::kTime)
            throw std::invalid_argument("field " + node.field + " is not text or keyword: query it with a range");
          std::vector<std::string> terms;
          if (field->type == schema::FieldType::kKeyword) {
            if constexpr (std::is_same_v<Node, query::Term>)
              terms.push_back(analysis::analyse_keyword(node.value, field->fold_keyword));
            else
              terms.push_back(analysis::analyse_keyword(node.text, field->fold_keyword));
          } else if constexpr (std::is_same_v<Node, query::Term>) {
            terms.push_back(node.value);
          } else {
            for (auto& token : analysis::analyse(node.text, field->analyser)) terms.push_back(std::move(token.term));
          }
          return score_terms(*field, terms);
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

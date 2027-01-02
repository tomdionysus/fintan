//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/reference/reference_index.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "fintan/query/term_match.h"
#include "fintan/query/trigram.h"
#include "fintan/unicode/normalize.h"
#include "fintan/unicode/utf8.h"

namespace fintan::reference {
namespace {

// The gap between the positions of one field's values, so no phrase spans two (Elasticsearch's
// position_increment_gap).
constexpr std::uint32_t kValueGap = 100;

// A number or whole field's value as the exact number it is (a time as its milliseconds), and as a double.
query::Number number_of(const schema::Value& value) {
  if (const auto* number = std::get_if<double>(&value)) return *number;
  if (const auto* time = std::get_if<schema::Time>(&value)) return time->milliseconds;
  if (const auto* unsigned_long = std::get_if<std::uint64_t>(&value)) return *unsigned_long;
  return std::get<std::int64_t>(value);
}

query::SortValue sort_value_of(const schema::Value& value) {
  return std::visit([](auto number) { return query::SortValue(number); }, number_of(value));
}

double as_double(const schema::Value& value) {
  return std::visit([](auto number) { return static_cast<double>(number); }, number_of(value));
}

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
  if (field && field->type != schema::FieldType::kNumber && !schema::whole(field->type))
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

ReferenceIndex::Scores ReferenceIndex::score_phrase(const schema::Field& field, const std::vector<std::uint32_t>& positions,
                                                    const std::vector<std::vector<std::string>>& terms) const {
  Scores scores;
  if (terms.empty()) return scores;
  const Statistics stats = statistics(field);
  double idf_sum = 0;
  for (const auto& word : terms)
    for (const auto& term : word) idf_sum += idf(field, term, stats);
  for (const auto& [id, entry] : _entries) {
    const auto indexed = entry.fields.find(field.name);
    if (indexed == entry.fields.end()) continue;
    // Where each word stands: wherever any of its terms does.
    std::vector<std::vector<std::uint32_t>> lists;
    for (const auto& word : terms) {
      std::set<std::uint32_t> at;
      for (const auto& term : word)
        if (const auto found = indexed->second.positions.find(term); found != indexed->second.positions.end())
          at.insert(found->second.begin(), found->second.end());
      if (at.empty()) break;
      lists.emplace_back(at.begin(), at.end());
    }
    if (lists.size() != terms.size()) continue;
    // Each place the first word stands is a match if every other word stands at the same distance from it as in the
    // query.
    double frequency = 0;
    for (const std::uint32_t start : lists.front()) {
      bool all = true;
      for (std::size_t k = 1; k < terms.size() && all; ++k) all = std::binary_search(lists[k].begin(), lists[k].end(), start + (positions[k] - positions[0]));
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
  // Term, prefix, wildcard and regexp take a wildcard field too; it is checked on every document's whole values.
  const auto any_field = [&](std::string_view name, const char* kind) -> const schema::Field* {
    const auto* field = _schema.find(name);
    if (field && field->type == schema::FieldType::kWildcard) return field;
    if (field && field->type != schema::FieldType::kText && field->type != schema::FieldType::kKeyword)
      throw std::invalid_argument(std::string("a ") + kind + " query takes a text, keyword or wildcard field, and " + field->name + " is none of them");
    return field;
  };
  const auto whole_values = [&](const schema::Field& field, const std::function<bool(std::string_view)>& matches) {
    Scores scores;
    for (const auto& [id, entry] : _entries)
      for (const auto& [name, value] : entry.document.values)
        if (name == field.name && matches(std::get<std::string>(value))) {
          scores[id] = 1;
          break;
        }
    return scores;
  };
  const auto ascii = [](std::string_view value, bool fold) { return fold ? query::fold_ascii(value) : std::string(value); };
  return std::visit(
      [&](const auto& node) -> Scores {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, query::Bool>) {
          return evaluate_bool(node);
        } else if constexpr (std::is_same_v<Node, query::Term>) {
          const auto* field = any_field(node.field, "term");
          if (!field) return {};
          if (field->type == schema::FieldType::kWildcard)
            return whole_values(*field,
                                [&](std::string_view value) { return ascii(value, node.case_insensitive) == ascii(node.value, node.case_insensitive); });
          if (node.case_insensitive) {
            const std::string want = query::fold_ascii(folded(*field, node.value));
            return matching_terms(*field, [&](std::string_view term) { return query::fold_ascii(term) == want; });
          }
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
          std::vector<std::uint32_t> positions;
          std::vector<std::vector<std::string>> terms;
          for (auto& token : analysis::analyse(node.text, field->analyser))
            if (positions.empty() || positions.back() != token.position) {
              positions.push_back(token.position);
              terms.push_back({std::move(token.term)});
            }
          return score_phrase(*field, positions, terms);
        } else if constexpr (std::is_same_v<Node, query::PhrasePrefix>) {
          const auto* field = text_or_keyword(node.field, "phrase prefix");
          if (node.max_expansions > query::kMaxExpansions)
            throw std::invalid_argument("phrase prefix expansions " + std::to_string(node.max_expansions) + " past " + std::to_string(query::kMaxExpansions));
          if (!field) return {};
          std::vector<std::uint32_t> positions;
          std::vector<std::vector<std::string>> terms;
          if (field->type == schema::FieldType::kKeyword) {
            positions.push_back(0);
            terms.push_back({folded(*field, node.text)});
          } else {
            for (auto& token : analysis::analyse(node.text, field->analyser))
              if (positions.empty() || positions.back() != token.position) {
                positions.push_back(token.position);
                terms.push_back({std::move(token.term)});
              }
          }
          if (terms.empty()) return {};
          // The last word stands for the first terms of the field, in byte order, that begin with it.
          const std::string prefix = std::move(terms.back().front());
          std::set<std::string, std::less<>> held;
          for (const auto& [id, entry] : _entries)
            if (const auto indexed = entry.fields.find(field->name); indexed != entry.fields.end())
              for (const auto& [term, where] : indexed->second.positions)
                if (term.starts_with(prefix)) held.insert(term);
          terms.back().clear();
          for (const auto& term : held) {
            if (terms.back().size() == node.max_expansions) break;
            terms.back().push_back(term);
          }
          if (terms.back().empty()) return {};
          return score_phrase(*field, positions, terms);
        } else if constexpr (std::is_same_v<Node, query::Prefix>) {
          const auto* field = any_field(node.field, "prefix");
          if (!field) return {};
          const std::string prefix = ascii(folded(*field, node.value), node.case_insensitive);
          const auto matches = [&](std::string_view term) { return ascii(term, node.case_insensitive).starts_with(prefix); };
          if (field->type == schema::FieldType::kWildcard) return whole_values(*field, matches);
          return matching_terms(*field, matches);
        } else if constexpr (std::is_same_v<Node, query::Wildcard>) {
          const auto* field = any_field(node.field, "wildcard");
          if (!field) return {};
          const std::string pattern = folded(*field, node.pattern);
          query::wildcard_matches(pattern, "");  // refuses an overlong pattern even when no term is held
          const auto matches = [&](std::string_view term) { return query::wildcard_matches(pattern, term, node.case_insensitive); };
          if (field->type == schema::FieldType::kWildcard) return whole_values(*field, matches);
          return matching_terms(*field, matches);
        } else if constexpr (std::is_same_v<Node, query::Regexp>) {
          const auto* field = any_field(node.field, "regexp");
          if (!field) return {};
          const query::CompiledRegexp regexp(node.pattern, node.case_insensitive);
          const auto matches = [&](std::string_view term) { return regexp.matches(term); };
          if (field->type == schema::FieldType::kWildcard) return whole_values(*field, matches);
          return matching_terms(*field, matches);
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
          const auto inside = [&](const query::Number& value) {
            if (node.lower && query::compare(value, node.lower->value) < (node.lower->inclusive ? 0 : 1)) return false;
            if (node.upper && query::compare(value, node.upper->value) > (node.upper->inclusive ? 0 : -1)) return false;
            return true;
          };
          Scores scores;
          for (const auto& [id, entry] : _entries) {
            for (const auto& [name, value] : entry.document.values) {
              if (name != field->name) continue;
              if (inside(number_of(value))) {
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
        } else if constexpr (std::is_same_v<Node, query::MatchAll>) {
          Scores scores;
          for (const auto& [id, entry] : _entries) scores[id] = 1;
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

AggregationResult ReferenceIndex::aggregate(const query::Aggregation& aggregation, const Scores& matched) const {
  constexpr std::size_t kMaxBuckets = query::kMaxBuckets;
  // The field, checked against the types the aggregation takes; null if the schema lacks it.
  const auto field_for = [&](const std::string& name, std::initializer_list<schema::FieldType> types) -> const schema::Field* {
    const auto* field = _schema.find(name);
    if (field && std::find(types.begin(), types.end(), field->type) == types.end())
      throw std::invalid_argument("aggregation " + aggregation.name + " cannot take field " + field->name + " of its type");
    return field;
  };
  // A document's numeric values for a number or time field, ascending (so stats sum them in Lucene's order).
  const auto numbers = [&](const Entry& entry, const schema::Field& field) {
    std::vector<double> out;
    for (const auto& [name, held] : entry.document.values) {
      if (name != field.name) continue;
      out.push_back(as_double(held));
    }
    std::sort(out.begin(), out.end());
    return out;
  };
  // Buckets of a fixed interval, keyed by floor(value / interval), from the least key held to the greatest.
  const auto histogram = [&](const schema::Field* field, double interval) {
    if (!(interval > 0) || !std::isfinite(interval)) throw std::invalid_argument("aggregation " + aggregation.name + " needs a positive interval");
    std::map<double, std::size_t> counts;
    if (field) {
      for (const auto& [id, score] : matched) {
        std::set<double> keys;
        for (const double value : numbers(_entries.find(id)->second, *field)) keys.insert(std::floor(value / interval));
        for (const double key : keys) counts[key] += 1;
      }
    }
    std::vector<Bucket> buckets;
    if (counts.empty()) return buckets;
    const double first = counts.begin()->first, last = counts.rbegin()->first;
    if (last - first + 1 > static_cast<double>(kMaxBuckets))
      throw std::invalid_argument("aggregation " + aggregation.name + " gives more than " + std::to_string(kMaxBuckets) + " buckets");
    for (double key = first; key <= last; key += 1) {
      const auto found = counts.find(key);
      buckets.push_back({key * interval, found == counts.end() ? 0 : found->second});
    }
    return buckets;
  };

  AggregationResult result;
  result.name = aggregation.name;
  std::visit(
      [&](const auto& kind) {
        using Kind = std::decay_t<decltype(kind)>;
        using schema::FieldType;
        if constexpr (std::is_same_v<Kind, query::TermsAggregation>) {
          const auto* field = field_for(kind.field, {FieldType::kKeyword, FieldType::kNumber, FieldType::kTime, FieldType::kLong, FieldType::kUnsignedLong});
          if (kind.size > kMaxBuckets)
            throw std::invalid_argument("aggregation " + aggregation.name + " asks more than " + std::to_string(kMaxBuckets) + " buckets");
          std::map<query::SortValue, std::size_t> counts;
          if (field) {
            for (const auto& [id, score] : matched) {
              const Entry& entry = _entries.find(id)->second;
              std::set<query::SortValue> values;
              if (field->type == FieldType::kKeyword) {
                if (const auto indexed = entry.fields.find(field->name); indexed != entry.fields.end())
                  for (const auto& [term, positions] : indexed->second.positions) values.insert(term);
              } else {
                for (const auto& [name, held] : entry.document.values)
                  if (name == field->name) values.insert(sort_value_of(held));
              }
              for (const auto& value : values) counts[value] += 1;
            }
          }
          std::vector<Bucket> buckets;
          for (const auto& [key, count] : counts) buckets.push_back({key, count});
          std::stable_sort(buckets.begin(), buckets.end(), [](const Bucket& a, const Bucket& b) { return a.count > b.count; });
          if (buckets.size() > kind.size) buckets.resize(kind.size);
          result.value = std::move(buckets);
        } else if constexpr (std::is_same_v<Kind, query::HistogramAggregation>) {
          result.value = histogram(field_for(kind.field, {FieldType::kNumber, FieldType::kTime, FieldType::kLong, FieldType::kUnsignedLong}), kind.interval);
        } else if constexpr (std::is_same_v<Kind, query::DateHistogramAggregation>) {
          const auto* field = field_for(kind.field, {FieldType::kTime});
          if (kind.interval_milliseconds <= 0) throw std::invalid_argument("aggregation " + aggregation.name + " needs a positive interval");
          result.value = histogram(field, static_cast<double>(kind.interval_milliseconds));
        } else {
          static_assert(std::is_same_v<Kind, query::StatsAggregation>);
          const auto* field = field_for(kind.field, {FieldType::kNumber, FieldType::kTime, FieldType::kLong, FieldType::kUnsignedLong});
          Stats stats;
          query::WholeSum whole_sum;  // a whole field's sum, exact and rounded once
          if (field) {
            for (const auto& [id, score] : matched) {
              const Entry& entry = _entries.find(id)->second;
              for (const double value : numbers(entry, *field)) {
                stats.min = stats.count == 0 ? value : std::min(stats.min, value);
                stats.max = stats.count == 0 ? value : std::max(stats.max, value);
                if (field->type == FieldType::kNumber) stats.sum += value;
                stats.count += 1;
              }
              if (field->type != FieldType::kNumber)
                for (const auto& [name, held] : entry.document.values)
                  if (name == field->name) whole_sum.add(number_of(held));
            }
          }
          stats.sum += whole_sum.value();
          if (stats.count > 0) stats.avg = stats.sum / static_cast<double>(stats.count);
          result.value = stats;
        }
      },
      aggregation.kind);
  return result;
}

Results ReferenceIndex::search(const query::Request& request) const {
  query::check_numbers(request);
  constexpr std::size_t kMax = query::kMaxResultWindow;
  if (request.search_after) {
    if (request.from != 0) throw std::invalid_argument("a request with a cursor takes no from");
    if (request.size > kMax) throw std::invalid_argument("size " + std::to_string(request.size) + " is past " + std::to_string(kMax));
  } else if (request.from > kMax || request.size > kMax - request.from) {
    throw std::invalid_argument("from + size is past " + std::to_string(kMax));
  }
  const std::vector<query::SortKey> keys = request.sort.empty() ? std::vector<query::SortKey>{{"", false, false}} : request.sort;
  if (request.search_after && request.search_after->values.size() != keys.size()) throw std::invalid_argument("a cursor gives one value per sort key");
  std::vector<const schema::Field*> fields;
  for (const auto& key : keys) {
    const schema::Field* field = key.field.empty() ? nullptr : _schema.find(key.field);
    if (field && field->type == schema::FieldType::kText) throw std::invalid_argument("text field " + field->name + " cannot be sorted");
    if (field && field->type == schema::FieldType::kWildcard) throw std::invalid_argument("wildcard field " + field->name + " cannot be sorted");
    fields.push_back(field);
  }

  // Each hit's value for each key: the score, or the least value ascending and the greatest descending.
  const auto values_of = [&](const std::string& id, double score) {
    std::vector<query::SortValue> out;
    const Entry& entry = _entries.find(id)->second;
    for (std::size_t k = 0; k < keys.size(); ++k) {
      query::SortValue value;
      if (keys[k].field.empty()) {
        value = score;
      } else if (fields[k] && fields[k]->type == schema::FieldType::kKeyword) {
        const auto indexed = entry.fields.find(fields[k]->name);
        if (indexed != entry.fields.end() && !indexed->second.positions.empty())
          value = keys[k].ascending ? indexed->second.positions.begin()->first : indexed->second.positions.rbegin()->first;
      } else if (fields[k]) {
        for (const auto& [name, held] : entry.document.values) {
          if (name != fields[k]->name) continue;
          const auto number = sort_value_of(held);
          if (std::holds_alternative<std::monostate>(value) || (keys[k].ascending ? query::compare(number, value) < 0 : query::compare(number, value) > 0))
            value = number;
        }
      }
      out.push_back(std::move(value));
    }
    return out;
  };
  // The order: each key in turn, missing first or last whichever the direction, then the id.
  const auto compare = [&](const std::vector<query::SortValue>& a, std::string_view a_id, const std::vector<query::SortValue>& b, std::string_view b_id) {
    for (std::size_t k = 0; k < keys.size(); ++k) {
      const bool a_missing = std::holds_alternative<std::monostate>(a[k]), b_missing = std::holds_alternative<std::monostate>(b[k]);
      if (a_missing && b_missing) continue;
      if (a_missing != b_missing) return (a_missing == keys[k].missing_first) ? -1 : 1;
      const int order = query::compare(a[k], b[k]);
      if (order == 0) continue;
      return ((order < 0) == keys[k].ascending) ? -1 : 1;
    }
    return a_id < b_id ? -1 : (a_id == b_id ? 0 : 1);
  };

  const Scores matched = evaluate(request.query);
  std::vector<Hit> hits;
  for (const auto& [id, score] : matched) hits.push_back({id, score, values_of(id, score), {}});
  std::sort(hits.begin(), hits.end(), [&](const Hit& a, const Hit& b) { return compare(a.sort, a.id, b.sort, b.id) < 0; });

  Results results;
  results.total = hits.size();
  for (const auto& aggregation : request.aggregations) results.aggregations.push_back(aggregate(aggregation, matched));
  std::size_t first = request.from;
  if (request.search_after) {
    const auto& cursor = *request.search_after;
    first = static_cast<std::size_t>(
        std::partition_point(hits.begin(), hits.end(), [&](const Hit& hit) { return compare(hit.sort, hit.id, cursor.values, cursor.id) <= 0; }) -
        hits.begin());
  }
  for (std::size_t i = first; i < hits.size() && i - first < request.size; ++i) results.hits.push_back(std::move(hits[i]));
  return results;
}

Results ReferenceIndex::search(const query::Query& query, std::size_t from, std::size_t size) const {
  query::Request request;
  request.query = query;
  request.from = from;
  request.size = size;
  return search(request);
}

}  // namespace fintan::reference

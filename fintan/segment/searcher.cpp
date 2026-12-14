//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/searcher.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "fintan/analysis/analyser.h"
#include "fintan/query/term_match.h"
#include "fintan/unicode/normalize.h"
#include "fintan/unicode/utf8.h"

namespace fintan::segment {
namespace {

using schema::FieldType;

// Matching documents ascending by number, which is id order, each with its score. A vector merged in order rather
// than a map: a large index's queries spent most of their time making tree nodes (docs/measurements.md).
struct Scored {
  std::uint32_t document;
  double score;
};
using Scores = std::vector<Scored>;

// Every document of a and of b, in order; one in both scores a's plus b's, the sum the map's += made, in its order.
Scores unite(const Scores& a, const Scores& b) {
  Scores out;
  out.reserve(a.size() + b.size());
  std::size_t i = 0, j = 0;
  while (i < a.size() || j < b.size()) {
    if (j == b.size() || (i < a.size() && a[i].document < b[j].document)) {
      out.push_back(a[i++]);
    } else if (i == a.size() || b[j].document < a[i].document) {
      out.push_back(b[j++]);
    } else {
      out.push_back({a[i].document, a[i].score + b[j].score});
      ++i, ++j;
    }
  }
  return out;
}

// Documents given in any order, once each, ascending, each scoring 1.
Scores ones(std::vector<std::uint32_t> documents) {
  std::sort(documents.begin(), documents.end());
  documents.erase(std::unique(documents.begin(), documents.end()), documents.end());
  Scores out;
  out.reserve(documents.size());
  for (const std::uint32_t document : documents) out.push_back({document, 1});
  return out;
}

// BM25's parts, as the reference index computes them.
double average_length(const FieldStatistics& statistics) {
  return statistics.documents > 0 ? static_cast<double>(statistics.total_length) / static_cast<double>(statistics.documents) : 0;
}
double idf(const FieldStatistics& statistics, std::uint64_t holding) {
  const double documents = static_cast<double>(statistics.documents), n = static_cast<double>(holding);
  return std::log(1 + (documents - n + 0.5) / (n + 0.5));
}

// The statistics BM25 takes, summed over every part searched, deleted documents included. A field is the same type in
// every segment of a shard (its schema); a segment of another type for it is left out.
class Statistics {
 public:
  explicit Statistics(const std::vector<Part>& parts) : _parts(parts) {}

  FieldStatistics field(const schema::Field& field) const {
    FieldStatistics sum;
    for (const auto& part : _parts)
      if (const auto number = same(part.segment, field)) {
        const auto held = part.segment.statistics(*number);
        sum.documents += held.documents;
        sum.total_length += held.total_length;
      }
    return sum;
  }

  std::uint64_t frequency(const schema::Field& field, std::string_view term) const {
    std::uint64_t sum = 0;
    for (const auto& part : _parts)
      if (const auto number = same(part.segment, field)) sum += part.segment.document_frequency(*number, term);
    return sum;
  }

 private:
  static std::optional<std::size_t> same(const Segment& segment, const schema::Field& field) {
    const auto number = segment.field_number(field.name);
    if (number && segment.fields()[*number].type != field.type) return std::nullopt;
    return number;
  }

  const std::vector<Part>& _parts;
};

// An aggregation's counts over the parts so far: what finish() makes its result from.
struct Counts {
  std::map<query::SortValue, std::size_t> terms;
  std::map<double, std::size_t> histogram;
  query::Stats stats;
};

// One search's view of one segment: its live documents, its fields by name, and the shard's statistics.
class Run {
 public:
  Run(const Segment& segment, const std::vector<bool>& deleted, const Statistics& statistics) : _segment(segment), _deleted(deleted), _statistics(statistics) {}

  bool live(std::uint32_t document) const { return _deleted.empty() || !_deleted[document]; }

  // The field's number, or none if the segment lacks it; throws "<before><name><after>" if its type is not one the
  // query takes.
  std::optional<std::size_t> field(std::string_view name, std::initializer_list<FieldType> types, const std::string& before, const char* after) const {
    const auto number = _segment.field_number(name);
    if (number && std::find(types.begin(), types.end(), _segment.fields()[*number].type) == types.end())
      throw std::invalid_argument(before + _segment.fields()[*number].name + after);
    return number;
  }

  Scores evaluate(const query::Query& query) const;
  void count(const query::Aggregation& aggregation, const Scores& matched, Counts& counts) const;
  std::vector<query::SortValue> sort_values(const std::vector<query::SortKey>& keys, const std::vector<std::optional<std::size_t>>& fields,
                                            std::uint32_t document, double score) const;

 private:
  const schema::Field& at(std::size_t field) const { return _segment.fields()[field]; }
  Scores evaluate_bool(const query::Bool& node) const;
  Scores score_terms(std::size_t field, const std::vector<std::string>& terms) const;
  Scores score_phrase(std::size_t field, const std::vector<analysis::Token>& words) const;
  Scores matching_terms(std::size_t field, std::string_view prefix, const std::function<bool(std::string_view)>& matches) const;
  Scores every(const std::function<bool(std::uint32_t)>& matches) const;
  double saturation(std::size_t field, double frequency, std::uint32_t document, double average_length) const;

  const Segment& _segment;
  const std::vector<bool>& _deleted;
  const Statistics& _statistics;
};

Scores Run::every(const std::function<bool(std::uint32_t)>& matches) const {
  Scores scores;
  for (std::uint32_t d = 0; d < _segment.size(); ++d)
    if (live(d) && matches(d)) scores.push_back({d, 1});
  return scores;
}

double Run::saturation(std::size_t field, double frequency, std::uint32_t document, double average_length) const {
  const double norm = at(field).type == FieldType::kText
                          ? query::kBm25K1 * (1 - query::kBm25B + query::kBm25B * static_cast<double>(_segment.length(field, document)) / average_length)
                          : query::kBm25K1;
  return frequency / (frequency + norm);
}

Scores Run::score_terms(std::size_t field, const std::vector<std::string>& terms) const {
  const FieldStatistics statistics = _statistics.field(at(field));
  const double average = average_length(statistics);
  Scores scores;
  for (const auto& term : terms) {
    const double term_idf = idf(statistics, _statistics.frequency(at(field), term));
    Scores held;
    for (const auto& posting : _segment.documents(field, term))
      if (live(posting.document)) held.push_back({posting.document, term_idf * saturation(field, posting.frequency, posting.document, average)});
    scores = scores.empty() ? std::move(held) : unite(scores, held);
  }
  return scores;
}

Scores Run::score_phrase(std::size_t field, const std::vector<analysis::Token>& words) const {
  Scores scores;
  if (words.empty()) return scores;
  const FieldStatistics statistics = _statistics.field(at(field));
  const double average = average_length(statistics);
  double idf_sum = 0;
  std::vector<std::vector<Posting>> postings;
  for (const auto& word : words) {
    idf_sum += idf(statistics, _statistics.frequency(at(field), word.term));
    postings.push_back(_segment.postings(field, word.term));
  }
  // Each document's positions for each word, for those holding every word.
  std::map<std::uint32_t, std::vector<const std::vector<std::uint32_t>*>> lists;
  for (const auto& posting : postings.front())
    if (live(posting.document)) lists[posting.document].push_back(&posting.positions);
  for (std::size_t k = 1; k < words.size(); ++k)
    for (const auto& posting : postings[k])
      if (const auto found = lists.find(posting.document); found != lists.end() && found->second.size() == k) found->second.push_back(&posting.positions);
  for (const auto& [document, held] : lists) {
    if (held.size() != words.size()) continue;
    double frequency = 0;
    for (const std::uint32_t start : *held.front()) {
      bool all = true;
      for (std::size_t k = 1; k < words.size() && all; ++k) {
        const std::uint32_t want = start + (words[k].position - words.front().position);
        all = std::binary_search(held[k]->begin(), held[k]->end(), want);
      }
      if (all) frequency += 1;
    }
    if (frequency > 0) scores.push_back({document, idf_sum * saturation(field, frequency, document, average)});
  }
  return scores;
}

Scores Run::matching_terms(std::size_t field, std::string_view prefix, const std::function<bool(std::string_view)>& matches) const {
  std::vector<std::string> terms;
  _segment.walk(field, prefix, [&](std::string_view term, std::uint32_t) {
    if (matches(term)) terms.emplace_back(term);
    return true;
  });
  std::vector<std::uint32_t> documents;
  for (const auto& term : terms)
    for (const auto& posting : _segment.documents(field, term))
      if (live(posting.document)) documents.push_back(posting.document);
  return ones(std::move(documents));
}

Scores Run::evaluate_bool(const query::Bool& node) const {
  const std::size_t minimum = node.minimum_should_match.value_or(!node.should.empty() && node.must.empty() && node.filter.empty() ? 1 : 0);
  // The should clauses' documents, each with the clauses it matched and their scores summed in clause order.
  struct Should {
    std::uint32_t document;
    double score;
    std::size_t matched;
  };
  std::vector<Should> should;
  for (const auto& clause : node.should) {
    const Scores found = evaluate(clause);
    std::vector<Should> next;
    next.reserve(should.size() + found.size());
    std::size_t i = 0, j = 0;
    while (i < should.size() || j < found.size()) {
      if (j == found.size() || (i < should.size() && should[i].document < found[j].document)) {
        next.push_back(should[i++]);
      } else if (i == should.size() || found[j].document < should[i].document) {
        next.push_back({found[j].document, found[j].score, 1});
        ++j;
      } else {
        next.push_back({should[i].document, should[i].score + found[j].score, should[i].matched + 1});
        ++i, ++j;
      }
    }
    should = std::move(next);
  }
  std::optional<Scores> required;
  const auto require = [&](const query::Query& clause, bool scoring) {
    const Scores found = evaluate(clause);
    Scores kept;
    if (!required) {
      kept.reserve(found.size());
      for (const auto& [document, score] : found) kept.push_back({document, scoring ? score : 0.0});
    } else {
      std::size_t j = 0;
      for (const auto& [document, score] : *required) {
        while (j < found.size() && found[j].document < document) ++j;
        if (j < found.size() && found[j].document == document) kept.push_back({document, score + (scoring ? found[j].score : 0.0)});
      }
    }
    required = std::move(kept);
  };
  for (const auto& clause : node.must) require(clause, true);
  for (const auto& clause : node.filter) require(clause, false);
  Scores result;
  if (required) {
    result = std::move(*required);
  } else if (minimum == 0) {
    result = every([](std::uint32_t) { return true; });
    for (auto& [document, score] : result) score = 0;
  } else {
    for (const auto& one : should) result.push_back({one.document, 0});
  }
  Scores kept;
  std::size_t j = 0;
  for (const auto& [document, score] : result) {
    while (j < should.size() && should[j].document < document) ++j;
    const bool held = j < should.size() && should[j].document == document;
    const std::size_t n = held ? should[j].matched : 0;
    if (n < minimum) continue;
    kept.push_back({document, score + (n > 0 ? should[j].score : 0.0)});
  }
  for (const auto& clause : node.must_not) {
    const Scores found = evaluate(clause);
    Scores left;
    std::size_t k = 0;
    for (const auto& one : kept) {
      while (k < found.size() && found[k].document < one.document) ++k;
      if (k == found.size() || found[k].document != one.document) left.push_back(one);
    }
    kept = std::move(left);
  }
  return kept;
}

Scores Run::evaluate(const query::Query& query) const {
  const auto folded = [&](std::size_t field, std::string_view value) {
    if (at(field).type != FieldType::kKeyword || !at(field).fold_keyword) return std::string(value);
    return unicode::encode_utf8(unicode::nfkc_casefold(unicode::decode_utf8(value)));
  };
  const auto terms_field = [&](const std::string& name, const char* kind) {
    return field(name, {FieldType::kText, FieldType::kKeyword}, std::string("a ") + kind + " query takes a text or keyword field, and ", " is neither");
  };
  return std::visit(
      [&](const auto& node) -> Scores {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, query::Bool>) {
          return evaluate_bool(node);
        } else if constexpr (std::is_same_v<Node, query::Term>) {
          const auto f = terms_field(node.field, "term");
          if (!f) return {};
          return score_terms(*f, {folded(*f, node.value)});
        } else if constexpr (std::is_same_v<Node, query::Match>) {
          const auto f = terms_field(node.field, "match");
          if (!f) return {};
          if (at(*f).type == FieldType::kKeyword) return score_terms(*f, {folded(*f, node.text)});
          std::vector<std::string> terms;
          for (auto& token : analysis::analyse(node.text, at(*f).analyser)) terms.push_back(std::move(token.term));
          return score_terms(*f, terms);
        } else if constexpr (std::is_same_v<Node, query::Phrase>) {
          const auto f = terms_field(node.field, "phrase");
          if (!f) return {};
          if (at(*f).type == FieldType::kKeyword) return score_terms(*f, {folded(*f, node.text)});
          std::vector<analysis::Token> words;
          for (auto& token : analysis::analyse(node.text, at(*f).analyser))
            if (words.empty() || words.back().position != token.position) words.push_back(std::move(token));
          return score_phrase(*f, words);
        } else if constexpr (std::is_same_v<Node, query::Prefix>) {
          const auto f = terms_field(node.field, "prefix");
          if (!f) return {};
          const std::string prefix = folded(*f, node.value);
          return matching_terms(*f, prefix, [](std::string_view) { return true; });
        } else if constexpr (std::is_same_v<Node, query::Wildcard>) {
          const auto f = terms_field(node.field, "wildcard");
          if (!f) return {};
          const std::string pattern = folded(*f, node.pattern);
          query::wildcard_matches(pattern, "");  // refuses an overlong pattern even when no term is held
          return matching_terms(*f, "", [&](std::string_view term) { return query::wildcard_matches(pattern, term); });
        } else if constexpr (std::is_same_v<Node, query::Regexp>) {
          const auto f = terms_field(node.field, "regexp");
          if (!f) return {};
          const query::CompiledRegexp regexp(node.pattern);
          return matching_terms(*f, "", [&](std::string_view term) { return regexp.matches(term); });
        } else if constexpr (std::is_same_v<Node, query::Fuzzy>) {
          const auto f = terms_field(node.field, "fuzzy");
          if (node.edits > query::kMaxEdits)
            throw std::invalid_argument("fuzzy edits " + std::to_string(node.edits) + " past " + std::to_string(query::kMaxEdits));
          if (!f) return {};
          const std::u32string value = unicode::decode_utf8(folded(*f, node.value));
          const std::size_t fixed = std::min(node.prefix_length, value.size());
          const std::u32string prefix = value.substr(0, fixed);
          const std::string rest = unicode::encode_utf8(std::u32string_view(value).substr(fixed));
          return matching_terms(*f, unicode::encode_utf8(prefix), [&](std::string_view term_bytes) {
            const std::u32string term = unicode::decode_utf8(term_bytes);
            if (term.size() < fixed || term.compare(0, fixed, prefix) != 0) return false;
            return query::within_edits(rest, unicode::encode_utf8(std::u32string_view(term).substr(fixed)), node.edits, node.transpositions);
          });
        } else if constexpr (std::is_same_v<Node, query::Range>) {
          const auto f = field(node.field, {FieldType::kNumber, FieldType::kTime}, "a range query takes a number or time field, and ", " is neither");
          if (!f) return {};
          const auto inside = [&](double value) {
            if (node.lower && (node.lower->inclusive ? value < node.lower->value : value <= node.lower->value)) return false;
            if (node.upper && (node.upper->inclusive ? value > node.upper->value : value >= node.upper->value)) return false;
            return true;
          };
          return every([&](std::uint32_t d) {
            const auto& values = _segment.values(*f, d);
            return std::any_of(values.begin(), values.end(), inside);
          });
        } else if constexpr (std::is_same_v<Node, query::Exists>) {
          const auto f = _segment.field_number(node.field);
          if (!f) return {};
          return every([&](std::uint32_t d) { return _segment.holds(*f, d); });
        } else {
          static_assert(std::is_same_v<Node, query::Ids>);
          std::vector<std::uint32_t> documents;
          for (const auto& id : node.values)
            if (const auto d = _segment.find(id); d && live(*d)) documents.push_back(*d);
          return ones(std::move(documents));
        }
      },
      query.node);
}

void check_interval(const query::Aggregation& aggregation, double interval) {
  if (!(interval > 0) || !std::isfinite(interval)) throw std::invalid_argument("aggregation " + aggregation.name + " needs a positive interval");
}

void check_size(const query::Aggregation& aggregation, std::size_t size) {
  if (size > query::kMaxBuckets)
    throw std::invalid_argument("aggregation " + aggregation.name + " asks more than " + std::to_string(query::kMaxBuckets) + " buckets");
}

void Run::count(const query::Aggregation& aggregation, const Scores& matched, Counts& counts) const {
  const auto field_for = [&](const std::string& name, std::initializer_list<FieldType> types) {
    return field(name, types, "aggregation " + aggregation.name + " cannot take field ", " of its type");
  };
  const auto histogram = [&](std::optional<std::size_t> f, double interval) {
    check_interval(aggregation, interval);
    if (!f) return;
    for (const auto& [document, score] : matched) {
      std::set<double> keys;
      for (const double value : _segment.values(*f, document)) keys.insert(std::floor(value / interval));
      for (const double key : keys) counts.histogram[key] += 1;
    }
  };

  std::visit(
      [&](const auto& kind) {
        using Kind = std::decay_t<decltype(kind)>;
        if constexpr (std::is_same_v<Kind, query::TermsAggregation>) {
          const auto f = field_for(kind.field, {FieldType::kKeyword, FieldType::kNumber, FieldType::kTime});
          check_size(aggregation, kind.size);
          if (f && at(*f).type == FieldType::kKeyword) {
            std::map<std::uint32_t, std::size_t> by_ordinal;
            for (const auto& [document, score] : matched)
              for (const std::uint32_t ordinal : _segment.ordinals(*f, document)) by_ordinal[ordinal] += 1;
            for (const auto& [ordinal, count] : by_ordinal) counts.terms[_segment.term(*f, ordinal)] += count;
          } else if (f) {
            for (const auto& [document, score] : matched) {
              const auto& held = _segment.values(*f, document);
              const std::set<double> values(held.begin(), held.end());
              for (const double value : values) counts.terms[value] += 1;
            }
          }
        } else if constexpr (std::is_same_v<Kind, query::HistogramAggregation>) {
          histogram(field_for(kind.field, {FieldType::kNumber, FieldType::kTime}), kind.interval);
        } else if constexpr (std::is_same_v<Kind, query::DateHistogramAggregation>) {
          const auto f = field_for(kind.field, {FieldType::kTime});
          if (kind.interval_milliseconds <= 0) throw std::invalid_argument("aggregation " + aggregation.name + " needs a positive interval");
          histogram(f, static_cast<double>(kind.interval_milliseconds));
        } else {
          static_assert(std::is_same_v<Kind, query::StatsAggregation>);
          const auto f = field_for(kind.field, {FieldType::kNumber, FieldType::kTime});
          if (!f) return;
          auto& stats = counts.stats;
          for (const auto& [document, score] : matched) {
            for (const double value : _segment.values(*f, document)) {
              stats.min = stats.count == 0 ? value : std::min(stats.min, value);
              stats.max = stats.count == 0 ? value : std::max(stats.max, value);
              stats.sum += value;
              stats.count += 1;
            }
          }
        }
      },
      aggregation.kind);
}

// The aggregation's result from its counts over every part; its checks again, for a search no part of which held the
// field.
query::AggregationResult finish(const query::Aggregation& aggregation, Counts counts) {
  const auto histogram = [&](double interval) {
    check_interval(aggregation, interval);
    std::vector<query::Bucket> buckets;
    if (counts.histogram.empty()) return buckets;
    const double first = counts.histogram.begin()->first, last = counts.histogram.rbegin()->first;
    if (last - first + 1 > static_cast<double>(query::kMaxBuckets))
      throw std::invalid_argument("aggregation " + aggregation.name + " gives more than " + std::to_string(query::kMaxBuckets) + " buckets");
    for (double key = first; key <= last; key += 1) {
      const auto found = counts.histogram.find(key);
      buckets.push_back({key * interval, found == counts.histogram.end() ? 0 : found->second});
    }
    return buckets;
  };

  query::AggregationResult result;
  result.name = aggregation.name;
  std::visit(
      [&](const auto& kind) {
        using Kind = std::decay_t<decltype(kind)>;
        if constexpr (std::is_same_v<Kind, query::TermsAggregation>) {
          check_size(aggregation, kind.size);
          std::vector<query::Bucket> buckets;
          for (const auto& [key, count] : counts.terms) buckets.push_back({key, count});
          std::stable_sort(buckets.begin(), buckets.end(), [](const query::Bucket& a, const query::Bucket& b) { return a.count > b.count; });
          if (buckets.size() > kind.size) buckets.resize(kind.size);
          result.value = std::move(buckets);
        } else if constexpr (std::is_same_v<Kind, query::HistogramAggregation>) {
          result.value = histogram(kind.interval);
        } else if constexpr (std::is_same_v<Kind, query::DateHistogramAggregation>) {
          if (kind.interval_milliseconds <= 0) throw std::invalid_argument("aggregation " + aggregation.name + " needs a positive interval");
          result.value = histogram(static_cast<double>(kind.interval_milliseconds));
        } else {
          if (counts.stats.count > 0) counts.stats.avg = counts.stats.sum / static_cast<double>(counts.stats.count);
          result.value = counts.stats;
        }
      },
      aggregation.kind);
  return result;
}

std::vector<query::SortValue> Run::sort_values(const std::vector<query::SortKey>& keys, const std::vector<std::optional<std::size_t>>& fields,
                                               std::uint32_t document, double score) const {
  std::vector<query::SortValue> out;
  for (std::size_t k = 0; k < keys.size(); ++k) {
    query::SortValue value;
    if (keys[k].field.empty()) {
      value = score;
    } else if (fields[k] && at(*fields[k]).type == FieldType::kKeyword) {
      const auto& ordinals = _segment.ordinals(*fields[k], document);
      if (!ordinals.empty()) value = _segment.term(*fields[k], keys[k].ascending ? ordinals.front() : ordinals.back());
    } else if (fields[k]) {
      const auto& values = _segment.values(*fields[k], document);
      if (!values.empty()) value = keys[k].ascending ? values.front() : values.back();
    }
    out.push_back(std::move(value));
  }
  return out;
}

}  // namespace

query::Results search(const Segment& segment, const std::vector<bool>& deleted, const query::Request& request) {
  return search(std::vector<Part>{{segment, deleted}}, request);
}

query::Results search(const std::vector<Part>& parts, const query::Request& request) {
  for (const auto& part : parts)
    if (!part.deleted.empty() && part.deleted.size() != part.segment.size())
      throw std::invalid_argument("a deleted set of " + std::to_string(part.deleted.size()) + " flags for a segment of " + std::to_string(part.segment.size()));
  constexpr std::size_t kMax = query::kMaxResultWindow;
  if (request.search_after) {
    if (request.from != 0) throw std::invalid_argument("a request with a cursor takes no from");
    if (request.size > kMax) throw std::invalid_argument("size " + std::to_string(request.size) + " is past " + std::to_string(kMax));
  } else if (request.from > kMax || request.size > kMax - request.from) {
    throw std::invalid_argument("from + size is past " + std::to_string(kMax));
  }
  const std::vector<query::SortKey> keys = request.sort.empty() ? std::vector<query::SortKey>{{"", false, false}} : request.sort;
  if (request.search_after && request.search_after->values.size() != keys.size()) throw std::invalid_argument("a cursor gives one value per sort key");
  // Each part's sort fields by number.
  std::vector<std::vector<std::optional<std::size_t>>> fields(parts.size());
  for (const auto& key : keys) {
    for (std::size_t p = 0; p < parts.size(); ++p) {
      const auto& segment = parts[p].segment;
      const auto field = key.field.empty() ? std::nullopt : segment.field_number(key.field);
      if (field && segment.fields()[*field].type == FieldType::kText)
        throw std::invalid_argument("text field " + segment.fields()[*field].name + " cannot be sorted");
      fields[p].push_back(field);
    }
  }
  const auto compare = [&](const std::vector<query::SortValue>& a, std::string_view a_id, const std::vector<query::SortValue>& b, std::string_view b_id) {
    for (std::size_t k = 0; k < keys.size(); ++k) {
      const bool a_missing = std::holds_alternative<std::monostate>(a[k]), b_missing = std::holds_alternative<std::monostate>(b[k]);
      if (a_missing && b_missing) continue;
      if (a_missing != b_missing) return (a_missing == keys[k].missing_first) ? -1 : 1;
      if (a[k] == b[k]) continue;
      const bool less = a[k] < b[k];
      return (less == keys[k].ascending) ? -1 : 1;
    }
    return a_id < b_id ? -1 : (a_id == b_id ? 0 : 1);
  };

  const Statistics statistics(parts);
  std::vector<Run> runs;
  std::vector<Scores> matched;
  std::vector<query::Hit> hits;
  for (std::size_t p = 0; p < parts.size(); ++p) {
    runs.emplace_back(parts[p].segment, parts[p].deleted, statistics);
    matched.push_back(runs.back().evaluate(request.query));
    for (const auto& [document, score] : matched.back())
      hits.push_back({parts[p].segment.id(document), score, runs.back().sort_values(keys, fields[p], document, score)});
  }
  query::Results results;
  results.total = hits.size();
  for (const auto& aggregation : request.aggregations) {
    Counts counts;
    for (std::size_t p = 0; p < parts.size(); ++p) runs[p].count(aggregation, matched[p], counts);
    results.aggregations.push_back(finish(aggregation, std::move(counts)));
  }
  // Past the cursor, if any; then only the window is put in order, as the order is total.
  if (request.search_after) {
    const auto& cursor = *request.search_after;
    hits.erase(std::remove_if(hits.begin(), hits.end(), [&](const query::Hit& hit) { return compare(hit.sort, hit.id, cursor.values, cursor.id) <= 0; }),
               hits.end());
  }
  const std::size_t first = request.from, end = std::min(hits.size(), request.from + request.size);
  if (first < end) {
    std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(end), hits.end(),
                      [&](const query::Hit& a, const query::Hit& b) { return compare(a.sort, a.id, b.sort, b.id) < 0; });
    for (std::size_t i = first; i < end; ++i) results.hits.push_back(std::move(hits[i]));
  }
  return results;
}

}  // namespace fintan::segment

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
#include <variant>

#include "fintan/analysis/analyser.h"
#include "fintan/query/term_match.h"
#include "fintan/query/trigram.h"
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

using FieldKey = std::pair<std::string, FieldType>;

FieldKey key_of(const schema::Field& field) { return {field.name, field.type}; }

// The field of this name and type: a field is the same type in every segment of an index (its schema), and a segment of
// another type for it is left out.
std::optional<std::size_t> number_of(const Segment& segment, const FieldKey& field) {
  const auto number = segment.field_number(field.first);
  if (number && segment.fields()[*number].type != field.second) return std::nullopt;
  return number;
}

bool live(const Part& part, std::uint32_t document) { return part.deleted.empty() || !part.deleted[document]; }

// The fields a range, a histogram and stats take: a number field and the whole fields.
constexpr std::initializer_list<FieldType> kOrdered = {FieldType::kNumber, FieldType::kTime, FieldType::kLong, FieldType::kUnsignedLong};

// A whole field's value, as the segment holds it (schema::sortable), as the exact number it is.
query::Number number(FieldType type, std::int64_t held) {
  if (type == FieldType::kUnsignedLong) return schema::unsortable(held);
  return held;
}

query::SortValue sort_value(FieldType type, std::int64_t held) {
  if (type == FieldType::kUnsignedLong) return schema::unsortable(held);
  return held;
}

// Whether two byte strings are the same, ASCII letters in either case when folding; neither is copied.
bool same(std::string_view a, std::string_view b, bool fold) {
  if (!fold) return a == b;
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}

// A value as a keyword field indexes it; a text field's, as it is.
std::string folded(const schema::Field& field, std::string_view value) {
  if (field.type != FieldType::kKeyword || !field.fold_keyword) return std::string(value);
  return unicode::encode_utf8(unicode::nfkc_casefold(unicode::decode_utf8(value)));
}

std::vector<std::string> match_terms(const schema::Field& field, std::string_view text) {
  std::vector<std::string> terms;
  for (auto& token : analysis::analyse(text, field.analyser)) terms.push_back(std::move(token.term));
  return terms;
}

// A phrase's words: the first term at each position, and the position.
struct Words {
  std::vector<std::uint32_t> positions;
  std::vector<std::string> terms;
};

Words phrase_words(const schema::Field& field, std::string_view text) {
  Words words;
  for (auto& token : analysis::analyse(text, field.analyser))
    if (words.positions.empty() || words.positions.back() != token.position) {
      words.positions.push_back(token.position);
      words.terms.push_back(std::move(token.term));
    }
  return words;
}

// What a query looks up in one field: its terms, and its prefixes, each with the most terms it may stand for.
struct Wanted {
  std::set<std::string> terms;
  std::map<std::string, std::size_t> prefixes;
};

// Adds what the query looks up as this segment's fields read it, as Run::evaluate will. A clause the search refuses adds
// nothing, or no more than one it takes.
void want(const Segment& segment, const query::Query& query, std::map<FieldKey, Wanted>& wanted) {
  const auto scored = [&](const std::string& name) -> const schema::Field* {
    const auto number = segment.field_number(name);
    if (!number) return nullptr;
    const auto& field = segment.fields()[*number];
    return field.type == FieldType::kText || field.type == FieldType::kKeyword ? &field : nullptr;
  };
  std::visit(
      [&](const auto& node) {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, query::Bool>) {
          for (const auto* clauses : {&node.must, &node.filter, &node.should, &node.must_not})
            for (const auto& clause : *clauses) want(segment, clause, wanted);
        } else if constexpr (std::is_same_v<Node, query::Term>) {
          if (const auto* field = scored(node.field)) wanted[key_of(*field)].terms.insert(folded(*field, node.value));
        } else if constexpr (std::is_same_v<Node, query::Match> || std::is_same_v<Node, query::Phrase>) {
          const auto* field = scored(node.field);
          if (!field) return;
          auto& terms = wanted[key_of(*field)].terms;
          if (field->type == FieldType::kKeyword) {
            terms.insert(folded(*field, node.text));
          } else {
            for (auto& term : std::is_same_v<Node, query::Match> ? match_terms(*field, node.text) : phrase_words(*field, node.text).terms)
              terms.insert(std::move(term));
          }
        } else if constexpr (std::is_same_v<Node, query::PhrasePrefix>) {
          const auto* field = scored(node.field);
          if (!field) return;
          auto& out = wanted[key_of(*field)];
          auto terms = field->type == FieldType::kKeyword ? std::vector<std::string>{folded(*field, node.text)} : phrase_words(*field, node.text).terms;
          if (terms.empty()) return;
          auto& most = out.prefixes[terms.back()];
          most = std::max(most, std::min(node.max_expansions, query::kMaxExpansions));
          terms.pop_back();
          for (auto& term : terms) out.terms.insert(std::move(term));
        }
      },
      query.node);
}

// The first `most` terms of the field in byte order that begin with prefix and that a live document holds, in any part:
// a deleted document's terms crowd out none.
std::set<std::string, std::less<>> expand(const std::vector<Part>& parts, const FieldKey& field, std::string_view prefix, std::size_t most) {
  std::set<std::string, std::less<>> found;
  if (most == 0) return found;
  for (const auto& part : parts) {
    const auto number = number_of(part.segment, field);
    if (!number) continue;
    part.segment.walk(*number, prefix, [&](std::string_view term, std::uint32_t) {
      if (found.size() == most && term > *found.rbegin()) return false;
      if (found.contains(term)) return true;
      const auto held = part.segment.documents(*number, term);
      if (std::none_of(held.begin(), held.end(), [&](const Posting& posting) { return live(part, posting.document); })) return true;
      found.emplace(term);
      if (found.size() > most) found.erase(std::prev(found.end()));
      return true;
    });
  }
  return found;
}

// The statistics a search scores by, as the query takes them: what it takes and they lack is refused, not taken as 0.
class Given {
 public:
  explicit Given(const Statistics& statistics) : _statistics(statistics) {}

  const FieldStatistics& field(const schema::Field& field) const { return of(field).totals; }

  std::uint64_t frequency(const schema::Field& field, std::string_view term) const {
    const auto& held = of(field);
    const auto at = held.frequencies.find(term);
    if (at == held.frequencies.end()) throw std::invalid_argument("statistics without a term of field " + field.name);
    // More than the field's documents is no index's, and has no idf.
    if (at->second > held.totals.documents) throw std::invalid_argument("statistics of field " + field.name + " count a term past its documents");
    return at->second;
  }

  std::vector<std::string> expand(const schema::Field& field, std::string_view prefix, std::size_t most) const {
    const auto& held = of(field);
    const auto at = held.prefixes.find(prefix);
    if (at == held.prefixes.end()) throw std::invalid_argument("statistics without a prefix of field " + field.name);
    const auto& terms = at->second;
    return {terms.begin(), std::next(terms.begin(), static_cast<std::ptrdiff_t>(std::min(most, terms.size())))};
  }

 private:
  const Statistics::Field& of(const schema::Field& field) const {
    const auto at = _statistics.fields.find(key_of(field));
    if (at == _statistics.fields.end()) throw std::invalid_argument("statistics without field " + field.name);
    return at->second;
  }

  const Statistics& _statistics;
};

// One search's view of one segment: its live documents, its fields by name, and the shard's statistics.
class Run {
 public:
  Run(const Segment& segment, const std::vector<bool>& deleted, const Given& statistics, Work* work)
      : _segment(segment), _deleted(deleted), _statistics(statistics), _work(work) {}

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
  void count(const query::Aggregation& aggregation, const Scores& matched, AggregationCounts& counts) const;
  std::vector<query::SortValue> sort_values(const std::vector<query::SortKey>& keys, const std::vector<std::optional<std::size_t>>& fields,
                                            std::uint32_t document, double score) const;

 private:
  const schema::Field& at(std::size_t field) const { return _segment.fields()[field]; }
  // A number or whole field's values in a document as doubles, for a histogram and stats, which Elasticsearch answers
  // as doubles too.
  std::vector<double> doubles(std::size_t field, std::uint32_t document) const;
  Scores evaluate_bool(const query::Bool& node) const;
  Scores score_terms(std::size_t field, const std::vector<std::string>& terms) const;
  Scores score_phrase(std::size_t field, const std::vector<std::uint32_t>& positions, const std::vector<std::vector<std::string>>& terms) const;
  Scores matching_terms(std::size_t field, std::string_view prefix, const std::function<bool(std::string_view)>& matches) const;
  Scores every(const std::function<bool(std::uint32_t)>& matches) const;
  Scores checked(std::size_t field, const query::TrigramQuery& plan, const std::function<bool(std::string_view)>& matches, bool proven = false) const;
  std::vector<std::uint32_t> candidates(std::size_t field, const query::TrigramQuery& plan) const;
  double saturation(std::size_t field, double frequency, std::uint32_t document, double average_length) const;

  const Segment& _segment;
  const std::vector<bool>& _deleted;
  const Given& _statistics;
  Work* _work;
};

std::vector<double> Run::doubles(std::size_t field, std::uint32_t document) const {
  const auto type = at(field).type;
  if (type == FieldType::kNumber) return _segment.values(field, document);
  std::vector<double> out;
  for (const std::int64_t held : _segment.integers(field, document))
    out.push_back(type == FieldType::kUnsignedLong ? static_cast<double>(schema::unsortable(held)) : static_cast<double>(held));
  return out;
}

Scores Run::every(const std::function<bool(std::uint32_t)>& matches) const {
  Scores scores;
  for (std::uint32_t d = 0; d < _segment.size(); ++d)
    if (live(d) && matches(d)) scores.push_back({d, 1});
  return scores;
}

// The documents a wildcard field's plan admits, ascending: its trigrams' postings intersected or united; all, every
// document holding the field.
std::vector<std::uint32_t> Run::candidates(std::size_t field, const query::TrigramQuery& plan) const {
  const auto of = [&](std::string_view term) {
    std::vector<std::uint32_t> out;
    for (const auto& posting : _segment.documents(field, term)) out.push_back(posting.document);
    return out;
  };
  if (plan.op == query::TrigramQuery::Op::all) return of("");
  std::vector<std::vector<std::uint32_t>> lists;
  for (const std::uint32_t t : plan.trigrams)
    lists.push_back(of(std::string{static_cast<char>((t >> 16) & 0xFF), static_cast<char>((t >> 8) & 0xFF), static_cast<char>(t & 0xFF)}));
  for (const auto& sub : plan.subs) lists.push_back(candidates(field, sub));
  if (lists.empty()) return plan.op == query::TrigramQuery::Op::all_of ? of("") : std::vector<std::uint32_t>{};
  std::vector<std::uint32_t> out = std::move(lists.front());
  for (std::size_t i = 1; i < lists.size(); ++i) {
    std::vector<std::uint32_t> next;
    if (plan.op == query::TrigramQuery::Op::all_of)
      std::set_intersection(out.begin(), out.end(), lists[i].begin(), lists[i].end(), std::back_inserter(next));
    else
      std::set_union(out.begin(), out.end(), lists[i].begin(), lists[i].end(), std::back_inserter(next));
    out = std::move(next);
  }
  return out;
}

// A wildcard field's matches: the plan's candidates whose stored values, any of them, match; when the plan proves the
// match, the candidates themselves, and no value is read. Each scores 1.
Scores Run::checked(std::size_t field, const query::TrigramQuery& plan, const std::function<bool(std::string_view)>& matches, bool proven) const {
  Scores scores;
  for (const std::uint32_t d : candidates(field, plan)) {
    if (!live(d)) continue;
    if (proven) {
      scores.push_back({d, 1});
      continue;
    }
    if (_work) _work->documents_checked += 1;
    for (const auto& [held, value] : _segment.stored_of(d)) {
      if (held == field && matches(std::get<std::string>(value))) {
        scores.push_back({d, 1});
        break;
      }
    }
  }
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

// A phrase: each word's position in the query, and the terms that may stand for it.
Scores Run::score_phrase(std::size_t field, const std::vector<std::uint32_t>& positions, const std::vector<std::vector<std::string>>& terms) const {
  Scores scores;
  if (terms.empty()) return scores;
  const FieldStatistics statistics = _statistics.field(at(field));
  const double average = average_length(statistics);
  double idf_sum = 0;
  // Each word's live documents, ascending, each with where any of the word's terms stands in it.
  using Places = std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>>;
  std::vector<Places> words;
  for (const auto& word : terms) {
    Places places;
    if (word.size() == 1) {
      idf_sum += idf(statistics, _statistics.frequency(at(field), word.front()));
      for (auto& posting : _segment.postings(field, word.front()))
        if (live(posting.document)) places.emplace_back(posting.document, std::move(posting.positions));
    } else {
      std::map<std::uint32_t, std::vector<std::uint32_t>> merged;
      for (const auto& term : word) {
        idf_sum += idf(statistics, _statistics.frequency(at(field), term));
        for (const auto& posting : _segment.postings(field, term))
          if (live(posting.document)) merged[posting.document].insert(merged[posting.document].end(), posting.positions.begin(), posting.positions.end());
      }
      for (auto& [document, where] : merged) {
        std::sort(where.begin(), where.end());
        where.erase(std::unique(where.begin(), where.end()), where.end());
        places.emplace_back(document, std::move(where));
      }
    }
    words.push_back(std::move(places));
  }
  std::vector<std::size_t> next(words.size(), 0);
  for (const auto& [document, starts] : words.front()) {
    // The other words' places in this document, if each stands in it.
    std::vector<const std::vector<std::uint32_t>*> held{&starts};
    for (std::size_t k = 1; k < words.size(); ++k) {
      while (next[k] < words[k].size() && words[k][next[k]].first < document) ++next[k];
      if (next[k] == words[k].size() || words[k][next[k]].first != document) break;
      held.push_back(&words[k][next[k]].second);
    }
    if (held.size() != words.size()) continue;
    double frequency = 0;
    for (const std::uint32_t start : starts) {
      bool all = true;
      for (std::size_t k = 1; k < words.size() && all; ++k) all = std::binary_search(held[k]->begin(), held[k]->end(), start + (positions[k] - positions[0]));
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
  const auto terms_field = [&](const std::string& name, const char* kind) {
    return field(name, {FieldType::kText, FieldType::kKeyword}, std::string("a ") + kind + " query takes a text or keyword field, and ", " is neither");
  };
  // Term, prefix, wildcard and regexp take a wildcard field too, matching its whole values.
  const auto any_field = [&](const std::string& name, const char* kind) {
    return field(name, {FieldType::kText, FieldType::kKeyword, FieldType::kWildcard},
                 std::string("a ") + kind + " query takes a text, keyword or wildcard field, and ", " is none of them");
  };
  return std::visit(
      [&](const auto& node) -> Scores {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, query::Bool>) {
          return evaluate_bool(node);
        } else if constexpr (std::is_same_v<Node, query::Term>) {
          const auto f = any_field(node.field, "term");
          if (!f) return {};
          if (at(*f).type == FieldType::kWildcard)
            return checked(*f, query::plan_term(node.value), [&](std::string_view value) { return same(value, node.value, node.case_insensitive); });
          if (node.case_insensitive) {
            const std::string want = query::fold_ascii(folded(at(*f), node.value));
            return matching_terms(*f, "", [&](std::string_view term) { return query::fold_ascii(term) == want; });
          }
          return score_terms(*f, {folded(at(*f), node.value)});
        } else if constexpr (std::is_same_v<Node, query::Match>) {
          const auto f = terms_field(node.field, "match");
          if (!f) return {};
          if (at(*f).type == FieldType::kKeyword) return score_terms(*f, {folded(at(*f), node.text)});
          return score_terms(*f, match_terms(at(*f), node.text));
        } else if constexpr (std::is_same_v<Node, query::Phrase>) {
          const auto f = terms_field(node.field, "phrase");
          if (!f) return {};
          if (at(*f).type == FieldType::kKeyword) return score_terms(*f, {folded(at(*f), node.text)});
          auto words = phrase_words(at(*f), node.text);
          std::vector<std::vector<std::string>> terms;
          for (auto& term : words.terms) terms.push_back({std::move(term)});
          return score_phrase(*f, words.positions, terms);
        } else if constexpr (std::is_same_v<Node, query::PhrasePrefix>) {
          const auto f = terms_field(node.field, "phrase prefix");
          if (node.max_expansions > query::kMaxExpansions)
            throw std::invalid_argument("phrase prefix expansions " + std::to_string(node.max_expansions) + " past " + std::to_string(query::kMaxExpansions));
          if (!f) return {};
          if (at(*f).type == FieldType::kKeyword) {
            // One word, the whole value; a keyword keeps no positions, and each of a document's values is its own place.
            const auto expanded = _statistics.expand(at(*f), folded(at(*f), node.text), node.max_expansions);
            const FieldStatistics statistics = _statistics.field(at(*f));
            double idf_sum = 0;
            std::map<std::uint32_t, double> frequency;
            for (const auto& term : expanded) {
              idf_sum += idf(statistics, _statistics.frequency(at(*f), term));
              for (const auto& posting : _segment.documents(*f, term))
                if (live(posting.document)) frequency[posting.document] += posting.frequency;
            }
            Scores scores;
            for (const auto& [document, held] : frequency) scores.push_back({document, idf_sum * saturation(*f, held, document, average_length(statistics))});
            return scores;
          }
          auto words = phrase_words(at(*f), node.text);
          if (words.terms.empty()) return {};
          std::vector<std::vector<std::string>> terms;
          for (auto& term : words.terms) terms.push_back({std::move(term)});
          terms.back() = _statistics.expand(at(*f), terms.back().front(), node.max_expansions);
          if (terms.back().empty()) return {};
          return score_phrase(*f, words.positions, terms);
        } else if constexpr (std::is_same_v<Node, query::Prefix>) {
          const auto f = any_field(node.field, "prefix");
          if (!f) return {};
          if (at(*f).type == FieldType::kWildcard) {
            return checked(*f, query::plan_prefix(node.value), [&](std::string_view value) {
              return value.size() >= node.value.size() && same(value.substr(0, node.value.size()), node.value, node.case_insensitive);
            });
          }
          const std::string prefix = folded(at(*f), node.value);
          if (node.case_insensitive) {
            const std::string want = query::fold_ascii(prefix);
            return matching_terms(*f, "", [&](std::string_view term) { return query::fold_ascii(term).starts_with(want); });
          }
          return matching_terms(*f, prefix, [](std::string_view) { return true; });
        } else if constexpr (std::is_same_v<Node, query::Wildcard>) {
          const auto f = any_field(node.field, "wildcard");
          if (!f) return {};
          const std::string pattern = at(*f).type == FieldType::kWildcard ? node.pattern : folded(at(*f), node.pattern);
          const query::WildcardPattern wildcard(pattern, node.case_insensitive);  // refuses an overlong pattern even when no term is held
          const auto matches = [&](std::string_view term) { return wildcard.matches(term); };
          if (at(*f).type == FieldType::kWildcard)
            return checked(*f, query::plan_wildcard(pattern), matches, query::proven_by_trigrams(pattern, node.case_insensitive));
          return matching_terms(*f, "", matches);
        } else if constexpr (std::is_same_v<Node, query::Regexp>) {
          const auto f = any_field(node.field, "regexp");
          if (!f) return {};
          const query::CompiledRegexp regexp(node.pattern, node.case_insensitive);
          const auto matches = [&](std::string_view term) { return regexp.matches(term); };
          if (at(*f).type == FieldType::kWildcard) return checked(*f, regexp.plan(), matches);
          return matching_terms(*f, "", matches);
        } else if constexpr (std::is_same_v<Node, query::Fuzzy>) {
          const auto f = terms_field(node.field, "fuzzy");
          if (node.edits > query::kMaxEdits)
            throw std::invalid_argument("fuzzy edits " + std::to_string(node.edits) + " past " + std::to_string(query::kMaxEdits));
          if (!f) return {};
          const std::u32string value = unicode::decode_utf8(folded(at(*f), node.value));
          const std::size_t fixed = std::min(node.prefix_length, value.size());
          const std::u32string prefix = value.substr(0, fixed);
          const std::string rest = unicode::encode_utf8(std::u32string_view(value).substr(fixed));
          return matching_terms(*f, unicode::encode_utf8(prefix), [&](std::string_view term_bytes) {
            const std::u32string term = unicode::decode_utf8(term_bytes);
            if (term.size() < fixed || term.compare(0, fixed, prefix) != 0) return false;
            return query::within_edits(rest, unicode::encode_utf8(std::u32string_view(term).substr(fixed)), node.edits, node.transpositions);
          });
        } else if constexpr (std::is_same_v<Node, query::Range>) {
          const auto f = field(node.field, kOrdered, "a range query takes a number or time field, and ", " is neither");
          if (!f) return {};
          const auto inside = [&](const query::Number& value) {
            if (node.lower && query::compare(value, node.lower->value) < (node.lower->inclusive ? 0 : 1)) return false;
            if (node.upper && query::compare(value, node.upper->value) > (node.upper->inclusive ? 0 : -1)) return false;
            return true;
          };
          const auto type = at(*f).type;
          if (type == FieldType::kNumber)
            return every([&](std::uint32_t d) {
              const auto& values = _segment.values(*f, d);
              return std::any_of(values.begin(), values.end(), [&](double value) { return inside(value); });
            });
          return every([&](std::uint32_t d) {
            const auto& values = _segment.integers(*f, d);
            return std::any_of(values.begin(), values.end(), [&](std::int64_t value) { return inside(number(type, value)); });
          });
        } else if constexpr (std::is_same_v<Node, query::Exists>) {
          const auto f = _segment.field_number(node.field);
          if (!f) return {};
          return every([&](std::uint32_t d) { return _segment.holds(*f, d); });
        } else if constexpr (std::is_same_v<Node, query::MatchAll>) {
          return every([](std::uint32_t) { return true; });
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

void Run::count(const query::Aggregation& aggregation, const Scores& matched, AggregationCounts& counts) const {
  const auto field_for = [&](const std::string& name, std::initializer_list<FieldType> types) {
    return field(name, types, "aggregation " + aggregation.name + " cannot take field ", " of its type");
  };
  const auto histogram = [&](std::optional<std::size_t> f, double interval) {
    check_interval(aggregation, interval);
    if (!f) return;
    for (const auto& [document, score] : matched) {
      std::set<double> keys;
      for (const double value : doubles(*f, document)) keys.insert(std::floor(value / interval));
      for (const double key : keys) counts.histogram[key] += 1;
    }
  };

  std::visit(
      [&](const auto& kind) {
        using Kind = std::decay_t<decltype(kind)>;
        if constexpr (std::is_same_v<Kind, query::TermsAggregation>) {
          const auto f = field_for(kind.field, {FieldType::kKeyword, FieldType::kNumber, FieldType::kTime, FieldType::kLong, FieldType::kUnsignedLong});
          check_size(aggregation, kind.size);
          if (f && at(*f).type == FieldType::kKeyword) {
            std::map<std::uint32_t, std::size_t> by_ordinal;
            for (const auto& [document, score] : matched)
              for (const std::uint32_t ordinal : _segment.ordinals(*f, document)) by_ordinal[ordinal] += 1;
            for (const auto& [ordinal, count] : by_ordinal) counts.terms[_segment.term(*f, ordinal)] += count;
          } else if (f && at(*f).type == FieldType::kNumber) {
            for (const auto& [document, score] : matched) {
              const auto& held = _segment.values(*f, document);
              const std::set<double> values(held.begin(), held.end());
              for (const double value : values) counts.terms[value] += 1;
            }
          } else if (f) {
            const auto type = at(*f).type;
            for (const auto& [document, score] : matched) {
              const auto& held = _segment.integers(*f, document);
              const std::set<std::int64_t> values(held.begin(), held.end());
              for (const std::int64_t value : values) counts.terms[sort_value(type, value)] += 1;
            }
          }
        } else if constexpr (std::is_same_v<Kind, query::HistogramAggregation>) {
          histogram(field_for(kind.field, kOrdered), kind.interval);
        } else if constexpr (std::is_same_v<Kind, query::DateHistogramAggregation>) {
          const auto f = field_for(kind.field, {FieldType::kTime});
          if (kind.interval_milliseconds <= 0) throw std::invalid_argument("aggregation " + aggregation.name + " needs a positive interval");
          histogram(f, static_cast<double>(kind.interval_milliseconds));
        } else {
          static_assert(std::is_same_v<Kind, query::StatsAggregation>);
          const auto f = field_for(kind.field, kOrdered);
          if (!f) return;
          auto& stats = counts.stats;
          const auto type = at(*f).type;
          for (const auto& [document, score] : matched) {
            for (const double value : doubles(*f, document)) {
              stats.min = stats.count == 0 ? value : std::min(stats.min, value);
              stats.max = stats.count == 0 ? value : std::max(stats.max, value);
              if (type == FieldType::kNumber) stats.sum += value;
              stats.count += 1;
            }
            if (type != FieldType::kNumber)
              for (const std::int64_t held : _segment.integers(*f, document)) counts.whole_sum.add(number(type, held));
          }
        }
      },
      aggregation.kind);
}

// Refuses a histogram whose buckets, the empty ones between included, are too many: one share's alone, or all of them.
void check_span(const query::Aggregation& aggregation, const AggregationCounts& counts) {
  if (counts.histogram.empty()) return;
  if (counts.histogram.rbegin()->first - counts.histogram.begin()->first + 1 > static_cast<double>(query::kMaxBuckets))
    throw std::invalid_argument("aggregation " + aggregation.name + " gives more than " + std::to_string(query::kMaxBuckets) + " buckets");
}

// The aggregation's result from its counts over every part; its checks again, for a search no part of which held the
// field.
query::AggregationResult finish(const query::Aggregation& aggregation, AggregationCounts counts) {
  const auto histogram = [&](double interval) {
    check_interval(aggregation, interval);
    check_span(aggregation, counts);
    std::vector<query::Bucket> buckets;
    if (counts.histogram.empty()) return buckets;
    const double first = counts.histogram.begin()->first, last = counts.histogram.rbegin()->first;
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
          counts.stats.sum += counts.whole_sum.value();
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
    } else if (fields[k] && at(*fields[k]).type == FieldType::kNumber) {
      const auto& values = _segment.values(*fields[k], document);
      if (!values.empty()) value = keys[k].ascending ? values.front() : values.back();
    } else if (fields[k]) {
      const auto& values = _segment.integers(*fields[k], document);
      if (!values.empty()) value = sort_value(at(*fields[k]).type, keys[k].ascending ? values.front() : values.back());
    }
    out.push_back(std::move(value));
  }
  return out;
}

void add_counts(AggregationCounts& sum, const AggregationCounts& more) {
  for (const auto& [key, count] : more.terms) sum.terms[key] += count;
  for (const auto& [key, count] : more.histogram) sum.histogram[key] += count;
  sum.whole_sum.add(more.whole_sum);
  if (more.stats.count == 0) return;
  sum.stats.min = sum.stats.count == 0 ? more.stats.min : std::min(sum.stats.min, more.stats.min);
  sum.stats.max = sum.stats.count == 0 ? more.stats.max : std::max(sum.stats.max, more.stats.max);
  sum.stats.sum += more.stats.sum;
  sum.stats.count += more.stats.count;
}

void check_deleted(const std::vector<Part>& parts) {
  for (const auto& part : parts)
    if (!part.deleted.empty() && part.deleted.size() != part.segment.size())
      throw std::invalid_argument("a deleted set of " + std::to_string(part.deleted.size()) + " flags for a segment of " + std::to_string(part.segment.size()));
}

// The order of a request's hits, its window and cursor checked.
class Order {
 public:
  explicit Order(const query::Request& request) : _keys(request.sort.empty() ? std::vector<query::SortKey>{{"", false, false}} : request.sort) {
    query::check_numbers(request);
    constexpr std::size_t kMax = query::kMaxResultWindow;
    if (request.search_after) {
      if (request.from != 0) throw std::invalid_argument("a request with a cursor takes no from");
      if (request.size > kMax) throw std::invalid_argument("size " + std::to_string(request.size) + " is past " + std::to_string(kMax));
    } else if (request.from > kMax || request.size > kMax - request.from) {
      throw std::invalid_argument("from + size is past " + std::to_string(kMax));
    }
    if (request.search_after && request.search_after->values.size() != _keys.size()) throw std::invalid_argument("a cursor gives one value per sort key");
  }

  const std::vector<query::SortKey>& keys() const { return _keys; }

  int compare(const std::vector<query::SortValue>& a, std::string_view a_id, const std::vector<query::SortValue>& b, std::string_view b_id) const {
    for (std::size_t k = 0; k < _keys.size(); ++k) {
      const bool a_missing = std::holds_alternative<std::monostate>(a[k]), b_missing = std::holds_alternative<std::monostate>(b[k]);
      if (a_missing && b_missing) continue;
      if (a_missing != b_missing) return (a_missing == _keys[k].missing_first) ? -1 : 1;
      const int order = query::compare(a[k], b[k]);
      if (order == 0) continue;
      return ((order < 0) == _keys[k].ascending) ? -1 : 1;
    }
    return a_id < b_id ? -1 : (a_id == b_id ? 0 : 1);
  }

  // Puts the first `end` hits in order and drops the rest; the order is total.
  void first(std::vector<query::Hit>& hits, std::size_t end) const {
    end = std::min(end, hits.size());
    std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(end), hits.end(),
                      [&](const query::Hit& a, const query::Hit& b) { return compare(a.sort, a.id, b.sort, b.id) < 0; });
    hits.erase(hits.begin() + static_cast<std::ptrdiff_t>(end), hits.end());
  }

 private:
  std::vector<query::SortKey> _keys;
};

}  // namespace

void Statistics::add(const Statistics& other) {
  for (const auto& [key, more] : other.fields) {
    auto& sum = fields[key];
    sum.totals.documents += more.totals.documents;
    sum.totals.total_length += more.totals.total_length;
    for (const auto& [term, frequency] : more.frequencies) sum.frequencies[term] += frequency;
    for (const auto& [prefix, terms] : more.prefixes) sum.prefixes[prefix].insert(terms.begin(), terms.end());
  }
}

Statistics gather(const std::vector<Part>& parts, const query::Query& query) {
  query::check_numbers(query);
  check_deleted(parts);
  std::map<FieldKey, Wanted> wanted;
  for (const auto& part : parts) want(part.segment, query, wanted);
  Statistics out;
  for (const auto& [key, asked] : wanted) {
    auto& field = out.fields[key];
    for (const auto& term : asked.terms) field.frequencies[term] = 0;
    for (const auto& part : parts) {
      const auto number = number_of(part.segment, key);
      if (!number) continue;
      const auto held = part.segment.statistics(*number);
      field.totals.documents += held.documents;
      field.totals.total_length += held.total_length;
      for (const auto& term : asked.terms) field.frequencies[term] += part.segment.document_frequency(*number, term);
    }
    for (const auto& [prefix, most] : asked.prefixes) {
      auto& terms = field.prefixes[prefix];
      terms = expand(parts, key, prefix, most);
      // With its terms, those between them that only deleted documents hold here: live in another shard, such a term may
      // be among the index's first, and its frequency counts these documents. With fewer terms than asked, any may be.
      if (most == 0) continue;
      std::map<std::string, std::uint64_t, std::less<>> frequencies;
      for (const auto& part : parts)
        if (const auto number = number_of(part.segment, key))
          part.segment.walk(*number, prefix, [&](std::string_view term, std::uint32_t frequency) {
            if (terms.size() == most && term > *terms.rbegin()) return false;
            frequencies[std::string(term)] += frequency;
            return true;
          });
      // Each is the term's whole frequency in these parts, so one asked for twice is not counted twice.
      for (const auto& [term, frequency] : frequencies) field.frequencies[term] = frequency;
    }
  }
  return out;
}

query::Results search(const Segment& segment, const std::vector<bool>& deleted, const query::Request& request, Work* work) {
  return search(std::vector<Part>{{segment, deleted}}, request, work);
}

query::Results search(const std::vector<Part>& parts, const query::Request& request, Work* work) {
  std::vector<Share> shares;
  shares.push_back(share(parts, gather(parts, request.query), request, work));
  return merge(std::move(shares), request);
}

namespace {

// Each hit's values of the fields named, from the part that holds it live: the window only
// (from + size, the hits share gives), each found by its id; a page deep in a scattered search reads each shard's window.
void fill_fields(const std::vector<Part>& parts, const std::vector<std::string>& names, std::vector<query::Hit>& hits, Work* work) {
  for (const auto& part : parts)
    for (const auto& name : names)
      if (const auto field = part.segment.field_number(name)) {
        const auto type = part.segment.fields()[*field].type;
        if (type == FieldType::kText || type == FieldType::kWildcard)
          throw std::invalid_argument("field " + name + " has no values to give: it is not a keyword, number or time");
      }
  for (auto& hit : hits) {
    if (work) ++work->fields_read;
    hit.fields.assign(names.size(), {});
    for (const auto& part : parts) {
      const auto document = part.segment.find(hit.id);
      if (!document || (!part.deleted.empty() && part.deleted[*document])) continue;
      for (std::size_t n = 0; n < names.size(); ++n) {
        const auto field = part.segment.field_number(names[n]);
        if (!field) continue;
        auto& out = hit.fields[n];
        switch (part.segment.fields()[*field].type) {
          case FieldType::kKeyword:
            for (const auto ordinal : part.segment.ordinals(*field, *document)) out.emplace_back(part.segment.term(*field, ordinal));
            break;
          case FieldType::kNumber:
            for (const auto value : part.segment.values(*field, *document)) out.emplace_back(value);
            break;
          default:
            for (const auto value : part.segment.integers(*field, *document)) out.push_back(sort_value(part.segment.fields()[*field].type, value));
        }
      }
      break;
    }
  }
}

}  // namespace

Share share(const std::vector<Part>& parts, const Statistics& statistics, const query::Request& request, Work* work) {
  check_deleted(parts);
  const Order order(request);
  const auto& keys = order.keys();
  // Each part's sort fields by number.
  std::vector<std::vector<std::optional<std::size_t>>> fields(parts.size());
  for (const auto& key : keys) {
    for (std::size_t p = 0; p < parts.size(); ++p) {
      const auto& segment = parts[p].segment;
      const auto field = key.field.empty() ? std::nullopt : segment.field_number(key.field);
      if (field && segment.fields()[*field].type == FieldType::kText)
        throw std::invalid_argument("text field " + segment.fields()[*field].name + " cannot be sorted");
      if (field && segment.fields()[*field].type == FieldType::kWildcard)
        throw std::invalid_argument("wildcard field " + segment.fields()[*field].name + " cannot be sorted");
      fields[p].push_back(field);
    }
  }

  const Given given(statistics);
  std::vector<Run> runs;
  std::vector<Scores> matched;
  Share out;
  for (std::size_t p = 0; p < parts.size(); ++p) {
    runs.emplace_back(parts[p].segment, parts[p].deleted, given, work);
    matched.push_back(runs.back().evaluate(request.query));
    for (const auto& [document, score] : matched.back())
      out.hits.push_back({parts[p].segment.id(document), score, runs.back().sort_values(keys, fields[p], document, score), {}});
  }
  out.total = out.hits.size();
  for (const auto& aggregation : request.aggregations) {
    auto& counts = out.counts.emplace_back();
    for (std::size_t p = 0; p < parts.size(); ++p) runs[p].count(aggregation, matched[p], counts);
    check_span(aggregation, counts);
  }
  // Past the cursor, if any; then only the window is put in order.
  if (request.search_after) {
    const auto& cursor = *request.search_after;
    std::erase_if(out.hits, [&](const query::Hit& hit) { return order.compare(hit.sort, hit.id, cursor.values, cursor.id) <= 0; });
  }
  order.first(out.hits, request.from + request.size);
  if (!request.fields.empty()) fill_fields(parts, request.fields, out.hits, work);
  return out;
}

query::Results merge(std::vector<Share> shares, const query::Request& request) {
  const Order order(request);
  query::Results results;
  std::vector<AggregationCounts> counts(request.aggregations.size());
  for (auto& one : shares) {
    if (one.counts.size() != counts.size()) throw std::invalid_argument("a share with another number of aggregations than the request");
    results.total += one.total;
    for (std::size_t a = 0; a < counts.size(); ++a) add_counts(counts[a], one.counts[a]);
    for (auto& hit : one.hits) {
      if (hit.sort.size() != order.keys().size()) throw std::invalid_argument("a share's hit without one value per sort key");
      results.hits.push_back(std::move(hit));
    }
  }
  for (std::size_t a = 0; a < counts.size(); ++a) results.aggregations.push_back(finish(request.aggregations[a], std::move(counts[a])));
  order.first(results.hits, request.from + request.size);
  results.hits.erase(results.hits.begin(), results.hits.begin() + static_cast<std::ptrdiff_t>(std::min(request.from, results.hits.size())));
  return results;
}

}  // namespace fintan::segment

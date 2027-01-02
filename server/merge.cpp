//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/merge.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "server/mapping.h"

namespace fintan::server {

namespace {

// What a field's values are in the index: none when it is not mapped, and the same for every index then.
enum class Values { kNone, kNumbers, kBooleans, kTerms };

bool is_floating(std::string_view type) { return type == "double" || type == "float" || type == "half_float"; }

bool is_integer(std::string_view type) { return type == "long" || type == "integer" || type == "short" || type == "byte" || type == "unsigned_long"; }

Values values_of(std::string_view type) {
  if (type.empty()) return Values::kNone;
  if (type == "boolean") return Values::kBooleans;
  if (is_floating(type) || is_integer(type) || type == "date" || type == "date_nanos") return Values::kNumbers;
  return Values::kTerms;
}

// One field's type over the indexes: `standing` is what the ones before gave.
void join_type(std::string& standing, const std::string& type, const std::string& what) {
  const auto held = values_of(standing), next = values_of(type);
  if (next == Values::kNone) return;
  if (held == Values::kNone) {
    standing = type;
  } else if (held != next) {
    throw EsError("illegal_argument_exception", what + " is [" + standing + "] in one index searched and [" + type + "] in another, which cannot be merged");
  } else if (is_integer(standing) && is_floating(type)) {
    standing = type;
  }
}

// The sort type Elasticsearch's field data gives a number or date field: byte, short and integer sort as INT, long
// and the dates as LONG.
std::string_view sort_type(std::string_view type) {
  if (type == "double") return "DOUBLE";
  if (type == "float" || type == "half_float") return "FLOAT";
  if (type == "integer" || type == "short" || type == "byte") return "INT";
  return "LONG";
}

// One sort field's type over the indexes, as Elasticsearch's merge checks it: INT with LONG and FLOAT with DOUBLE are
// merged, a whole-number type with a floating one is refused, and unsigned_long with any other is refused.
void join_sort(std::string& standing, const std::string& type, const std::string& field) {
  if (values_of(standing) == Values::kNumbers && values_of(type) == Values::kNumbers && standing != type) {
    if (standing == "unsigned_long" || type == "unsigned_long")
      throw EsError("illegal_argument_exception",
                    "Can't do sort across indices, as a field has [unsigned_long] type in one index, and different type in another index!");
    const auto held = sort_type(standing), next = sort_type(type);
    const auto whole = [](std::string_view sort) { return sort == "INT" || sort == "LONG"; };
    if (whole(held) != whole(next))
      throw EsError("illegal_argument_exception", "Can't sort on field [" + field + "]; the field has incompatible sort types: [" + std::string(held) +
                                                      "] and [" + std::string(next) + "] across shards!");
  }
  join_type(standing, type, "sort field [" + field + "]");
}

// The library's order within one index (fintan/segment/searcher.cpp), before the index's name and the id.
int compare_values(const std::vector<query::SortKey>& keys, const std::vector<query::SortValue>& a, const std::vector<query::SortValue>& b) {
  for (std::size_t k = 0; k < keys.size(); ++k) {
    const bool a_missing = std::holds_alternative<std::monostate>(a[k]), b_missing = std::holds_alternative<std::monostate>(b[k]);
    if (a_missing && b_missing) continue;
    if (a_missing != b_missing) return a_missing == keys[k].missing_first ? -1 : 1;
    const int order = query::compare(a[k], b[k]);
    if (order == 0) continue;
    return (order < 0) == keys[k].ascending ? -1 : 1;
  }
  return 0;
}

using Buckets = std::vector<query::Bucket>;

// Keys in numeric order, exactly. Where one index's keys are doubles (a field floating there and whole in another), all
// are doubles, as Elasticsearch merges lterms with dterms.
Buckets merge_terms(const std::vector<const query::AggregationResult*>& results) {
  const auto order = [](const query::SortValue& a, const query::SortValue& b) { return query::compare(a, b) < 0; };
  std::map<query::SortValue, std::size_t, decltype(order)> counts(order);
  bool floating = false;
  for (const auto* result : results)
    for (const auto& bucket : std::get<Buckets>(result->value)) floating = floating || std::holds_alternative<double>(bucket.key);
  const auto key_of = [&](const query::SortValue& key) -> query::SortValue {
    if (!floating) return key;
    if (const auto* whole = std::get_if<std::int64_t>(&key)) return static_cast<double>(*whole);
    if (const auto* whole = std::get_if<std::uint64_t>(&key)) return static_cast<double>(*whole);
    return key;
  };
  for (const auto* result : results)
    for (const auto& bucket : std::get<Buckets>(result->value)) counts[key_of(bucket.key)] += bucket.count;
  Buckets out;
  for (const auto& [key, count] : counts) out.push_back({key, count});
  std::stable_sort(out.begin(), out.end(), [](const query::Bucket& a, const query::Bucket& b) { return a.count > b.count; });
  if (out.size() > query::kMaxBuckets) out.resize(query::kMaxBuckets);
  return out;
}

Buckets merge_histogram(const std::string& name, double interval, const std::vector<const query::AggregationResult*>& results) {
  std::map<double, std::size_t> counts;  // by the bucket's number, which a key is the interval's multiple of
  for (const auto* result : results)
    for (const auto& bucket : std::get<Buckets>(result->value)) counts[std::round(std::get<double>(bucket.key) / interval)] += bucket.count;
  Buckets out;
  if (counts.empty()) return out;
  const double first = counts.begin()->first, last = counts.rbegin()->first;
  if (last - first + 1 > static_cast<double>(query::kMaxBuckets))
    throw EsError("illegal_argument_exception", "aggregation " + name + " gives more than " + std::to_string(query::kMaxBuckets) + " buckets");
  for (double number = first; number <= last; number += 1) {
    const auto found = counts.find(number);
    // Made in place: moving a Bucket in is a path GCC 14 misreads as using an unset string.
    auto& bucket = out.emplace_back();
    bucket.key = number * interval;
    bucket.count = found == counts.end() ? 0 : found->second;
  }
  return out;
}

query::Stats merge_stats(const std::vector<const query::AggregationResult*>& results) {
  query::Stats out;
  for (const auto* result : results) {
    const auto& stats = std::get<query::Stats>(result->value);
    if (stats.count == 0) continue;
    out.min = out.count == 0 ? stats.min : std::min(out.min, stats.min);
    out.max = out.count == 0 ? stats.max : std::max(out.max, stats.max);
    out.sum += stats.sum;
    out.count += stats.count;
  }
  if (out.count > 0) out.avg = out.sum / static_cast<double>(out.count);
  return out;
}

query::AggregationResult merge_aggregation(const query::Aggregation& aggregation, const std::vector<const query::AggregationResult*>& results) {
  query::AggregationResult out{.name = aggregation.name, .value = Buckets{}};
  if (std::holds_alternative<query::TermsAggregation>(aggregation.kind))
    out.value = merge_terms(results);
  else if (const auto* histogram = std::get_if<query::HistogramAggregation>(&aggregation.kind))
    out.value = merge_histogram(aggregation.name, histogram->interval, results);
  else if (const auto* dates = std::get_if<query::DateHistogramAggregation>(&aggregation.kind))
    out.value = merge_histogram(aggregation.name, static_cast<double>(dates->interval_milliseconds), results);
  else
    out.value = merge_stats(results);
  return out;
}

}  // namespace

Found merge_results(const std::vector<SearchedIndex>& parts, std::size_t from, std::size_t size) {
  Found out;
  const auto& first = parts.front().search;
  for (std::size_t k = 0; k < first.sort_types.size(); ++k) {
    std::string type;
    for (const auto& part : parts) join_sort(type, part.search.sort_types[k], first.request.sort[k].field);
  }
  out.shapes = first.shapes;
  for (std::size_t at = 0; at < out.shapes.size(); ++at) {
    const auto& aggregation = first.request.aggregations[at];
    auto& type = out.shapes[at].field_type;
    type.clear();
    std::vector<const query::AggregationResult*> results;
    for (const auto& part : parts) {
      join_type(type, part.search.shapes[at].field_type, "the field of aggregation [" + aggregation.name + "]");
      if (at < part.results.aggregations.size()) results.push_back(&part.results.aggregations[at]);
    }
    out.aggregations.push_back(merge_aggregation(aggregation, results));
  }

  const auto keys = first.request.sort.empty() ? std::vector<query::SortKey>{{.field = "", .ascending = false, .missing_first = false}} : first.request.sort;
  std::vector<std::pair<std::size_t, const query::Hit*>> hits;
  for (std::size_t part = 0; part < parts.size(); ++part) {
    out.total += parts[part].results.total;
    for (const auto& hit : parts[part].results.hits) hits.emplace_back(part, &hit);
  }
  const auto end = std::min(hits.size(), from + size);
  if (from >= end) return out;
  std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(end), hits.end(), [&](const auto& a, const auto& b) {
    if (const auto order = compare_values(keys, a.second->sort, b.second->sort); order != 0) return order < 0;
    return a.first != b.first ? a.first < b.first : a.second->id < b.second->id;
  });
  for (auto at = from; at < end; ++at) out.hits.push_back({hits[at].first, *hits[at].second});
  return out;
}

}  // namespace fintan::server

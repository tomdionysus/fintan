//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/shard_codec.h"

#include <cmath>
#include <concepts>
#include <cstddef>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "fintan/schema/schema.h"
#include "fintan/segment/encoding.h"

namespace fintan::server {

namespace {

using segment::FormatError;

constexpr std::uint8_t kVersion = 4;  // 2: case_insensitive on term, prefix, wildcard and regexp; 3: a hit's fields; 4: exact longs
// The deepest queries nest; a deeper one is refused before it can exhaust the stack.
constexpr std::size_t kMaxNesting = 256;

// Each value's parts, in order, for both directions: `V` is the type, const when it is written.
template <typename V, typename T>
concept Is = std::same_as<std::remove_const_t<V>, T>;

void parts(auto& each, Is<query::Term> auto& v) { each(v.field, v.value, v.case_insensitive); }
void parts(auto& each, Is<query::Match> auto& v) { each(v.field, v.text); }
void parts(auto& each, Is<query::Phrase> auto& v) { each(v.field, v.text); }
void parts(auto& each, Is<query::PhrasePrefix> auto& v) { each(v.field, v.text, v.max_expansions); }
void parts(auto& each, Is<query::Prefix> auto& v) { each(v.field, v.value, v.case_insensitive); }
void parts(auto& each, Is<query::Wildcard> auto& v) { each(v.field, v.pattern, v.case_insensitive); }
void parts(auto& each, Is<query::Regexp> auto& v) { each(v.field, v.pattern, v.case_insensitive); }
void parts(auto& each, Is<query::Fuzzy> auto& v) { each(v.field, v.value, v.edits, v.prefix_length, v.transpositions); }
void parts(auto& each, Is<query::Bound> auto& v) { each(v.value, v.inclusive); }
void parts(auto& each, Is<query::Range> auto& v) { each(v.field, v.lower, v.upper); }
void parts(auto& each, Is<query::Exists> auto& v) { each(v.field); }
void parts(auto&, Is<query::MatchAll> auto&) {}
void parts(auto& each, Is<query::Ids> auto& v) { each(v.values); }
void parts(auto& each, Is<query::Bool> auto& v) { each(v.must, v.filter, v.should, v.must_not, v.minimum_should_match); }
void parts(auto& each, Is<query::Query> auto& v) { each(v.node); }

void parts(auto& each, Is<query::SortKey> auto& v) { each(v.field, v.ascending, v.missing_first); }
void parts(auto& each, Is<query::Cursor> auto& v) { each(v.values, v.id); }
void parts(auto& each, Is<query::TermsAggregation> auto& v) { each(v.field, v.size); }
void parts(auto& each, Is<query::HistogramAggregation> auto& v) { each(v.field, v.interval); }
void parts(auto& each, Is<query::DateHistogramAggregation> auto& v) { each(v.field, v.interval_milliseconds); }
void parts(auto& each, Is<query::StatsAggregation> auto& v) { each(v.field); }
void parts(auto& each, Is<query::Aggregation> auto& v) { each(v.name, v.kind); }
void parts(auto& each, Is<query::Request> auto& v) { each(v.query, v.sort, v.from, v.size, v.search_after, v.aggregations, v.fields); }
void parts(auto& each, Is<query::Hit> auto& v) { each(v.id, v.score, v.sort, v.fields); }
void parts(auto& each, Is<query::Stats> auto& v) { each(v.count, v.min, v.max, v.sum, v.avg); }

void parts(auto& each, Is<segment::FieldStatistics> auto& v) { each(v.documents, v.total_length); }
void parts(auto& each, Is<segment::Statistics::Field> auto& v) { each(v.totals, v.frequencies, v.prefixes); }
void parts(auto& each, Is<segment::Statistics> auto& v) { each(v.fields); }
void parts(auto& each, Is<query::WholeSum> auto& v) { each(v.low, v.high); }
void parts(auto& each, Is<segment::AggregationCounts> auto& v) { each(v.terms, v.histogram, v.stats, v.whole_sum); }
void parts(auto& each, Is<segment::Share> auto& v) { each(v.total, v.hits, v.counts); }

void parts(auto& each, Is<index::ShardRead> auto& v) { each(v.shard, v.generation); }
void parts(auto& each, Is<index::Gathered> auto& v) { each(v.statistics, v.read, v.missing); }
void parts(auto& each, Is<index::Shared> auto& v) { each(v.share, v.missing); }

void parts(auto& each, Is<GatherAsk> auto& v) { each(v.index, v.incarnation, v.shards, v.query); }
void parts(auto& each, Is<ShareAsk> auto& v) { each(v.index, v.incarnation, v.shards, v.statistics, v.request); }
void parts(auto& each, Is<GatherAnswer> auto& v) { each(v.value, v.failure, v.why); }
void parts(auto& each, Is<ShareAnswer> auto& v) { each(v.value, v.failure, v.why); }

class Put {
 public:
  template <typename... T>
  void operator()(const T&... values) {
    (put(values), ...);
  }
  std::vector<std::uint8_t> take() const { return {_out.out().begin(), _out.out().end()}; }

 private:
  void put(const std::string& value) { _out.bytes(value); }
  void put(bool value) { _out.u8(value ? 1 : 0); }
  void put(double value) { _out.f64(value); }
  void put(std::monostate) {}
  void put(schema::FieldType value) { _out.u8(static_cast<std::uint8_t>(value)); }
  void put(ShardFailure value) { _out.u8(static_cast<std::uint8_t>(value)); }
  void put(std::int64_t value) { _out.zigzag(value); }
  template <std::unsigned_integral T>
  void put(T value) {
    _out.varint(value);
  }
  template <typename A, typename B>
  void put(const std::pair<A, B>& value) {
    (*this)(value.first, value.second);
  }
  template <typename T>
  void put(const std::optional<T>& value) {
    put(value.has_value());
    if (value) put(*value);
  }
  template <typename... T>
  void put(const std::variant<T...>& value) {
    _out.u8(static_cast<std::uint8_t>(value.index()));
    std::visit([this](const auto& held) { this->put(held); }, value);
  }
  template <typename T>
  void put(const std::vector<T>& values) {
    put_all(values);
  }
  template <typename T, typename C>
  void put(const std::set<T, C>& values) {
    put_all(values);
  }
  template <typename K, typename V, typename C>
  void put(const std::map<K, V, C>& values) {
    put_all(values);
  }
  template <typename T>
  void put(const T& value)
    requires requires(Put& self) { parts(self, value); }
  {
    parts(*this, value);
  }
  void put_all(const auto& values) {
    _out.varint(values.size());
    for (const auto& value : values) put(value);
  }

  segment::ByteWriter _out;
};

// Throws FormatError for bytes that are not the value asked. Every element is at least a byte, so a count past what is
// left is refused before anything is made for it.
class Take {
 public:
  explicit Take(std::string_view bytes) : _in(bytes) {}

  template <typename... T>
  void operator()(T&... values) {
    (take(values), ...);
  }
  void expect_done() const { _in.expect_done(); }

 private:
  void take(std::string& value) { value = _in.bytes(_in.remaining()); }
  void take(bool& value) { value = choice(2) == 1; }
  void take(double& value) {
    value = _in.f64();
    if (std::isnan(value)) throw FormatError("not a number");
  }
  void take(std::monostate&) {}
  void take(schema::FieldType& value) { value = static_cast<schema::FieldType>(choice(static_cast<std::size_t>(schema::FieldType::kUnsignedLong) + 1)); }
  void take(ShardFailure& value) { value = static_cast<ShardFailure>(choice(static_cast<std::size_t>(ShardFailure::kFailed) + 1)); }
  void take(std::int64_t& value) { value = _in.zigzag(); }
  template <std::unsigned_integral T>
  void take(T& value) {
    value = static_cast<T>(_in.count(std::numeric_limits<T>::max()));
  }
  template <typename A, typename B>
  void take(std::pair<A, B>& value) {
    (*this)(value.first, value.second);
  }
  template <typename T>
  void take(std::optional<T>& value) {
    bool held = false;
    take(held);
    if (held) take(value.emplace());
  }
  template <typename... T>
  void take(std::variant<T...>& value) {
    take_variant(value, choice(sizeof...(T)), std::index_sequence_for<T...>{});
  }
  template <typename... T, std::size_t... At>
  void take_variant(std::variant<T...>& value, std::size_t index, std::index_sequence<At...>) {
    ((At == index ? take(value.template emplace<At>()) : void()), ...);
  }
  template <typename T>
  void take(std::vector<T>& values) {
    for (auto left = _in.count(_in.remaining()); left != 0; --left) take(values.emplace_back());
  }
  template <typename T, typename C>
  void take(std::set<T, C>& values) {
    for (auto left = _in.count(_in.remaining()); left != 0; --left) {
      T value;
      take(value);
      if (!values.insert(std::move(value)).second) throw FormatError("a value twice");
    }
  }
  template <typename K, typename V, typename C>
  void take(std::map<K, V, C>& values) {
    for (auto left = _in.count(_in.remaining()); left != 0; --left) {
      K key;
      take(key);
      const auto [at, added] = values.try_emplace(std::move(key));
      if (!added) throw FormatError("a key twice");
      take(at->second);
    }
  }
  void take(query::Query& value) {
    if (++_nesting > kMaxNesting) throw FormatError("a query nested too deep");
    parts(*this, value);
    --_nesting;
  }
  template <typename T>
  void take(T& value)
    requires requires(Take& self) { parts(self, value); }
  {
    parts(*this, value);
  }
  std::size_t choice(std::size_t among) {
    const std::size_t value = _in.u8();
    if (value >= among) throw FormatError("no such choice");
    return value;
  }

  segment::ByteReader _in;
  std::size_t _nesting = 0;
};

template <typename T>
std::vector<std::uint8_t> written(const T& value) {
  Put put;
  put(std::uint64_t{kVersion}, value);
  return put.take();
}

template <typename T>
std::optional<T> read(std::span<const std::uint8_t> bytes) {
  try {
    Take take(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    std::uint64_t version = 0;
    take(version);
    if (version != kVersion) return std::nullopt;
    T out;
    take(out);
    take.expect_done();
    return out;
  } catch (const FormatError&) {
    return std::nullopt;
  }
}

// A value and no failure, or a failure and no value.
template <typename T>
std::optional<ShardAnswer<T>> read_answer(std::span<const std::uint8_t> bytes) {
  auto out = read<ShardAnswer<T>>(bytes);
  if (out && out->value.has_value() != (out->failure == ShardFailure::kNone)) return std::nullopt;
  return out;
}

}  // namespace

std::vector<std::uint8_t> encode(const GatherAsk& ask) { return written(ask); }
std::vector<std::uint8_t> encode(const GatherAnswer& answer) { return written(answer); }
std::vector<std::uint8_t> encode(const ShareAsk& ask) { return written(ask); }
std::vector<std::uint8_t> encode(const ShareAnswer& answer) { return written(answer); }

std::optional<GatherAsk> decode_gather_ask(std::span<const std::uint8_t> bytes) { return read<GatherAsk>(bytes); }
std::optional<GatherAnswer> decode_gather_answer(std::span<const std::uint8_t> bytes) { return read_answer<index::Gathered>(bytes); }
std::optional<ShareAsk> decode_share_ask(std::span<const std::uint8_t> bytes) { return read<ShareAsk>(bytes); }
std::optional<ShareAnswer> decode_share_answer(std::span<const std::uint8_t> bytes) { return read_answer<index::Shared>(bytes); }

}  // namespace fintan::server

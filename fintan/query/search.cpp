//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/query/search.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>

#include "fintan/query/query.h"

namespace fintan::query {

namespace {

constexpr double kTwo63 = 9223372036854775808.0;  // 2^63, exact as a double
constexpr double kTwo64 = 18446744073709551616.0;

template <typename T>
int order(const T& a, const T& b) {
  return a < b ? -1 : (b < a ? 1 : 0);
}

// A whole number against a double: the double's whole part, where the whole type can hold it, then its fraction.
int compare_whole(std::int64_t whole, double number) {
  if (number < -kTwo63) return 1;
  if (number >= kTwo63) return -1;
  const double part = std::trunc(number);
  const auto truncated = static_cast<std::int64_t>(part);
  if (whole != truncated) return order(whole, truncated);
  return order(0.0, number - part);
}

int compare_whole(std::uint64_t whole, double number) {
  if (number < 0) return 1;
  if (number >= kTwo64) return -1;
  const double part = std::trunc(number);
  const auto truncated = static_cast<std::uint64_t>(part);
  if (whole != truncated) return order(whole, truncated);
  return order(0.0, number - part);
}

int compare_whole(std::int64_t a, std::uint64_t b) { return a < 0 ? -1 : order(static_cast<std::uint64_t>(a), b); }

// The position of a sort value's kind in the order: none, a number, a term.
int rank(const SortValue& value) {
  if (std::holds_alternative<std::monostate>(value)) return 0;
  return std::holds_alternative<std::string>(value) ? 2 : 1;
}

std::optional<Number> number_of(const SortValue& value) {
  if (const auto* number = std::get_if<double>(&value)) return *number;
  if (const auto* number = std::get_if<std::int64_t>(&value)) return *number;
  if (const auto* number = std::get_if<std::uint64_t>(&value)) return *number;
  return std::nullopt;
}

bool is_nan(const Number& number) {
  const auto* value = std::get_if<double>(&number);
  return value && std::isnan(*value);
}

void check_numbers(const Query& query) {
  std::visit(
      [](const auto& node) {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, Range>) {
          if ((node.lower && is_nan(node.lower->value)) || (node.upper && is_nan(node.upper->value)))
            throw std::invalid_argument("a range on field " + node.field + " has a bound that is not a number");
        } else if constexpr (std::is_same_v<Node, Bool>) {
          for (const auto* clauses : {&node.must, &node.filter, &node.should, &node.must_not})
            for (const auto& clause : *clauses) check_numbers(clause);
        }
      },
      query.node);
}

// 128-bit integers for the arithmetic, held in WholeSum's two words; the extension keeps -Wpedantic quiet. The adding
// is unsigned, so it wraps rather than overflows (no sum of 64-bit terms a segment can hold comes near 2^127).
__extension__ using Int128 = __int128;
__extension__ using UInt128 = unsigned __int128;

UInt128 of(const WholeSum& sum) { return static_cast<UInt128>(static_cast<std::uint64_t>(sum.high)) << 64 | sum.low; }

void set(WholeSum& sum, UInt128 value) {
  sum.low = static_cast<std::uint64_t>(value);
  sum.high = static_cast<std::int64_t>(static_cast<std::uint64_t>(value >> 64));
}

}  // namespace

void WholeSum::add(const Number& whole) {
  if (std::holds_alternative<double>(whole)) throw std::invalid_argument("a whole sum takes no double");
  const auto term = std::visit([](const auto& value) { return static_cast<UInt128>(static_cast<Int128>(value)); }, whole);
  set(*this, of(*this) + term);
}

void WholeSum::add(const WholeSum& more) { set(*this, of(*this) + of(more)); }

double WholeSum::value() const { return static_cast<double>(static_cast<Int128>(of(*this))); }

void check_numbers(const Request& request) {
  check_numbers(request.query);
  if (!request.search_after) return;
  for (const auto& value : request.search_after->values)
    if (const auto* number = std::get_if<double>(&value); number && std::isnan(*number)) throw std::invalid_argument("a cursor value is not a number");
}

int compare(const Number& a, const Number& b) {
  return std::visit(
      [](const auto& x, const auto& y) -> int {
        using X = std::decay_t<decltype(x)>;
        using Y = std::decay_t<decltype(y)>;
        if constexpr (std::is_same_v<X, Y>) {
          return order(x, y);
        } else if constexpr (std::is_same_v<Y, double>) {
          return compare_whole(x, y);
        } else if constexpr (std::is_same_v<X, double>) {
          return -compare_whole(y, x);
        } else if constexpr (std::is_same_v<X, std::int64_t>) {
          return compare_whole(x, y);
        } else {
          return -compare_whole(y, x);
        }
      },
      a, b);
}

int compare(const SortValue& a, const SortValue& b) {
  if (const int by_rank = order(rank(a), rank(b)); by_rank != 0) return by_rank;
  if (const auto x = number_of(a)) return compare(*x, *number_of(b));
  if (const auto* text = std::get_if<std::string>(&a)) return order(*text, std::get<std::string>(b));
  return 0;
}

}  // namespace fintan::query

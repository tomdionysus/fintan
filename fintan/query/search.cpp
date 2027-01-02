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

}  // namespace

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

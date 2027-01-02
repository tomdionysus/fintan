//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

#include "fintan/query/query.h"
#include "fintan/query/search.h"

// The exact order of numbers across their kinds, and the exact sum of whole numbers.

namespace query = fintan::query;
using query::Number;

namespace {

constexpr std::int64_t kTwo53 = std::int64_t{1} << 53;
constexpr double kDoubleTwo53 = 9007199254740992.0;
constexpr double kDoubleTwo63 = 9223372036854775808.0;
constexpr double kDoubleTwo64 = 18446744073709551616.0;
constexpr std::int64_t kLongMin = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t kLongMax = std::numeric_limits<std::int64_t>::max();
constexpr std::uint64_t kUnsignedMax = std::numeric_limits<std::uint64_t>::max();

struct Case {
  Number a;
  Number b;
  int order;  // compare(a, b)
};

}  // namespace

TEST(QuerySearch, NumbersCompareExactlyAcrossTheirKindsEitherWayRound) {
  const double infinity = std::numeric_limits<double>::infinity();
  const std::vector<Case> cases = {
      // Each pair of kinds, the same kind included.
      {1.5, 2.5, -1},
      {std::int64_t{-3}, std::int64_t{4}, -1},
      {std::uint64_t{0}, kUnsignedMax, -1},
      {std::int64_t{5}, std::uint64_t{5}, 0},
      {std::int64_t{5}, 5.0, 0},
      {std::uint64_t{5}, 5.0, 0},
      // Past 2^53, where a double no longer holds every whole number.
      {kTwo53 + 1, kDoubleTwo53, 1},
      {std::uint64_t{kTwo53 + 1}, kDoubleTwo53, 1},
      {kTwo53, kDoubleTwo53, 0},
      // The ends of the types, against the doubles just past them.
      {kLongMax, kDoubleTwo63, -1},
      {kLongMax, kDoubleTwo64, -1},
      {kUnsignedMax, kDoubleTwo64, -1},
      {kUnsignedMax, kDoubleTwo63, 1},
      {std::uint64_t{1} << 63, kDoubleTwo63, 0},
      {kLongMin, -kDoubleTwo63, 0},
      {kLongMin, -kDoubleTwo64, 1},
      {kLongMax, std::uint64_t{1} << 63, -1},
      {kLongMin, std::uint64_t{0}, -1},
      {kUnsignedMax, infinity, -1},
      {kLongMin, -infinity, 1},
      // A fraction either side of a negative whole number.
      {-2.5, std::int64_t{-2}, -1},
      {-1.5, std::int64_t{-2}, 1},
      {-2.0, std::int64_t{-2}, 0},
      {-0.5, std::uint64_t{0}, -1},
      {0.5, std::uint64_t{0}, 1},
      // A negative long is below every unsigned long.
      {std::int64_t{-1}, std::uint64_t{0}, -1},
  };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    EXPECT_EQ(query::compare(cases[i].a, cases[i].b), cases[i].order) << "case " << i;
    EXPECT_EQ(query::compare(cases[i].b, cases[i].a), -cases[i].order) << "case " << i << ", the other way round";
  }
}

TEST(QuerySearch, AWholeSumIsExactWhateverTheOrderOfItsTerms) {
  // (2^63 - 1) + (2^63 - 1) - 2^63 - 1 is 2^63 - 3, whichever order the terms come in, and rounds once.
  const std::vector<Number> terms = {kLongMax, kLongMax, kLongMin, std::int64_t{-1}};
  query::WholeSum forward, backward;
  for (const auto& term : terms) forward.add(term);
  for (auto at = terms.rbegin(); at != terms.rend(); ++at) backward.add(*at);
  EXPECT_EQ(forward, backward);
  EXPECT_EQ(forward.value(), static_cast<double>(kLongMax - 2));

  // Past 64 bits, and added sum to sum as the parts of a search are.
  query::WholeSum high, more;
  high.add(kUnsignedMax);
  more.add(std::uint64_t{1});
  high.add(more);
  EXPECT_EQ(high.value(), kDoubleTwo64);
  query::WholeSum low;
  low.add(kLongMin);
  low.add(kLongMin);
  EXPECT_EQ(low.value(), -kDoubleTwo64);

  EXPECT_THROW(query::WholeSum().add(Number{1.0}), std::invalid_argument);
}

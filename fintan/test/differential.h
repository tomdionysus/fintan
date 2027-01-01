//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/query/search.h"
#include "fintan/reference/reference_index.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"
#include "fintan/test/generator.h"

// The differential gates' comparison of two answers, the reference index's and another index's, over the corpora and
// requests of generator.h.

namespace fintan::test::differential {

using reference::ReferenceIndex;
using schema::Document;
using schema::Field;
using schema::FieldType;
using schema::Schema;

// An answer, or the refusal: both must give the same.
struct Answer {
  std::optional<query::Results> results;
  std::string error;
};

template <typename Search>
Answer answer(Search search) {
  try {
    return {search(), ""};
  } catch (const std::invalid_argument& error) {
    return {std::nullopt, error.what()};
  }
}

inline bool close(double a, double b) { return a == b || std::fabs(a - b) <= 1e-9 * std::max(std::fabs(a), std::fabs(b)); }

inline void expect_same(const Answer& want, const Answer& got, bool scores, const std::string& context) {
  ASSERT_EQ(want.results.has_value(), got.results.has_value()) << context << ": " << want.error << " / " << got.error;
  if (!want.results) {
    EXPECT_EQ(want.error, got.error) << context;
    return;
  }
  const auto& a = *want.results;
  const auto& b = *got.results;
  EXPECT_EQ(a.total, b.total) << context;
  ASSERT_EQ(a.hits.size(), b.hits.size()) << context;
  for (std::size_t i = 0; i < a.hits.size(); ++i) {
    EXPECT_EQ(a.hits[i].id, b.hits[i].id) << context << " hit " << i;
    ASSERT_EQ(a.hits[i].sort.size(), b.hits[i].sort.size()) << context;
    if (scores) {
      EXPECT_TRUE(close(a.hits[i].score, b.hits[i].score)) << context << " hit " << i << ": " << a.hits[i].score << " / " << b.hits[i].score;
    }
    for (std::size_t k = 0; k < a.hits[i].sort.size(); ++k) {
      const auto* x = std::get_if<double>(&a.hits[i].sort[k]);
      const auto* y = std::get_if<double>(&b.hits[i].sort[k]);
      if (x && y)
        EXPECT_TRUE(close(*x, *y)) << context << " hit " << i << " key " << k;
      else
        EXPECT_EQ(a.hits[i].sort[k], b.hits[i].sort[k]) << context << " hit " << i << " key " << k;
    }
  }
  ASSERT_EQ(a.aggregations.size(), b.aggregations.size()) << context;
  for (std::size_t i = 0; i < a.aggregations.size(); ++i) {
    EXPECT_EQ(a.aggregations[i].name, b.aggregations[i].name) << context;
    if (const auto* x = std::get_if<std::vector<query::Bucket>>(&a.aggregations[i].value)) {
      const auto& y = std::get<std::vector<query::Bucket>>(b.aggregations[i].value);
      ASSERT_EQ(x->size(), y.size()) << context << " aggregation " << i;
      for (std::size_t j = 0; j < x->size(); ++j) {
        EXPECT_EQ((*x)[j].key, y[j].key) << context << " aggregation " << i << " bucket " << j;
        EXPECT_EQ((*x)[j].count, y[j].count) << context << " aggregation " << i << " bucket " << j;
      }
    } else {
      const auto& s = std::get<query::Stats>(a.aggregations[i].value);
      const auto& t = std::get<query::Stats>(b.aggregations[i].value);
      EXPECT_EQ(s.count, t.count) << context;
      EXPECT_EQ(s.min, t.min) << context;
      EXPECT_EQ(s.max, t.max) << context;
      EXPECT_EQ(s.sum, t.sum) << context;
      EXPECT_EQ(s.avg, t.avg) << context;
    }
  }
}

// How many requests gave hits, and how many were refused, so a gate that compares nothing fails.
struct Tally {
  int hits = 0;
  int refused = 0;
};

// The index under test, as a request takes it.
using Searcher = std::function<query::Results(const query::Request&)>;

// Each request, then the page after the middle hit of its answer, from both.
inline void differ(Tally& tally, const ReferenceIndex& reference, const Searcher& search, query::Request request, bool scores, const std::string& context) {
  const Answer want = answer([&] { return reference.search(request); });
  const Answer got = answer([&] { return search(request); });
  expect_same(want, got, scores, context);
  tally.refused += want.results ? 0 : 1;
  tally.hits += want.results && !want.results->hits.empty() ? 1 : 0;
  if (!want.results || want.results->hits.empty() || !got.results || got.results->hits.empty()) return;
  const auto& middle = want.results->hits[want.results->hits.size() / 2];
  request.from = 0;
  request.search_after = query::Cursor{middle.sort, middle.id};
  expect_same(answer([&] { return reference.search(request); }), answer([&] { return search(request); }), scores, context + " after " + middle.id);
}

}  // namespace fintan::test::differential

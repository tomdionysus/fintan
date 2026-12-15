//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <vector>

#include "server/search.h"

// One answer from a search of several indexes (design 9.4). Each index reads the body under its own mapping and is
// searched by itself, for its first from + size hits; scores are by each index's own statistics, as Elasticsearch's are
// by each shard's. Pure: nothing is searched or fetched here.

namespace fintan::server {

// The window of `size` hits after `from` in the order across the indexes, with the totals added and the aggregations
// merged: terms and histogram buckets by key (a histogram's gaps between indexes filled), stats by value. The order is
// the body's sort, or the best score, then the index's name, then the id. `parts` are one body's, in their indexes'
// order, and never empty; a part without results counts for nothing. A field's type is the first index's that maps it, or a double
// when integers and floating numbers meet. Throws EsError (illegal_argument_exception) for a sort key or a terms
// aggregation whose values are of another kind (numbers and dates, booleans, or terms) in one index than in another, as
// they have no order or key in common, and for a histogram past query::kMaxBuckets.
Found merge_results(const std::vector<SearchedIndex>& parts, std::size_t from, std::size_t size);

}  // namespace fintan::server

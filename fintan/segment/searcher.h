//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <vector>

#include "fintan/query/search.h"
#include "fintan/segment/segment.h"

namespace fintan::segment {

// The request over one segment, its deleted documents left out: the reference index's answer for the same documents
// (fintan/reference/reference_index.h), with its bounds and its errors. BM25 takes its statistics from the segment,
// deleted documents included, as Lucene does. `deleted` is empty (none deleted) or holds one flag per document number;
// any other size throws std::invalid_argument.
query::Results search(const Segment& segment, const std::vector<bool>& deleted, const query::Request& request);

}  // namespace fintan::segment

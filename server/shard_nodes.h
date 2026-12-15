//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "fintan/index/indexes.h"
#include "fintan/query/search.h"
#include "fintan/segment/searcher.h"

// The port to the other nodes as searchers of a large index's shards (design 9.4): any node can read any shard. A search
// asks in two rounds, the shards' statistics for the query and then their share of the answer by the sums. Dannan's
// messages are behind it. Called on the worker, and answers there.

namespace fintan::server {

struct GatherAsk {
  std::string index;
  std::uint64_t incarnation = 0;
  std::vector<std::uint32_t> shards;
  query::Query query;
};

struct ShareAsk {
  std::string index;
  std::uint64_t incarnation = 0;
  std::vector<index::ShardRead> shards;  // at the manifests the first round read
  segment::Statistics statistics;        // the whole index's
  query::Request request;
};

enum class ShardFailure {
  kNone,
  kAbsent,   // that node does not see the index's incarnation
  kRefused,  // the request is the caller's mistake, as Indexes::search throws std::invalid_argument
  kCrowded,  // its share has more buckets than are sent between nodes
  kFailed,   // the node or its store did not answer, or what it holds cannot be read
};

// What a node answered, or why it did not: a value, or a failure other than kNone.
template <typename T>
struct ShardAnswer {
  std::optional<T> value;
  ShardFailure failure = ShardFailure::kNone;
  std::string why;
};

using GatherAnswer = ShardAnswer<index::Gathered>;
using ShareAnswer = ShardAnswer<index::Shared>;

class ShardNodes {
 public:
  virtual ~ShardNodes() = default;
  // Has `node` answer. `done` is called once, whatever becomes of the node, no later than `within` from now but for the
  // worker's own delay.
  virtual void gather(const std::string& node, const GatherAsk& ask, std::chrono::milliseconds within, std::function<void(GatherAnswer)> done) = 0;
  virtual void share(const std::string& node, const ShareAsk& ask, std::chrono::milliseconds within, std::function<void(ShareAnswer)> done) = 0;
};

}  // namespace fintan::server

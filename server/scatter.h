//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/contract/time_source.h"
#include "fintan/index/indexes.h"
#include "fintan/query/search.h"
#include "server/owners.h"
#include "server/shard_nodes.h"

// One index searched, over the cluster's nodes when it is large (design 9.4): an index of more than one shard, with at
// least scatter_documents live documents, while another node is active. Each shard goes to the node rendezvous hashing
// picks, this one among them, in two rounds: the shards' statistics for the query, then their share of the answer by the
// sums. Any other index is searched here.
//
// A shard that fails has the search begun again, without the node that failed, while enough of the deadline is left;
// each round waits half of what is left, so a silent node leaves time for that. What still fails at the last is named
// in the answer, whose hits are the other shards'. Called on the worker, and answers there.

namespace fintan::server {

struct ScatterOptions {
  std::uint64_t documents = 1000000;
  std::chrono::milliseconds deadline{20000};  // under the 30 s an HTTP connection may stand idle, so a partial answer reaches it
};

struct FailedShard {
  std::uint32_t shard = 0;
  std::string node;
  std::string why;
};

// The index's answer. With neither results nor an error, this node sees no such index.
struct IndexAnswer {
  std::optional<query::Results> results;
  std::size_t shards = 0;           // the index's, those failed included
  std::vector<FailedShard> failed;  // by shard; never all of them, which is an error
  std::exception_ptr error;         // as Indexes::search throws
};

class Scatter {
 public:
  using Done = std::function<void(IndexAnswer)>;

  Scatter(index::Indexes& indexes, ShardNodes& others, Owners& cluster, const dannan::contract::TimeSource& time, ScatterOptions options = {})
      : _indexes(indexes), _others(others), _cluster(cluster), _time(time), _options(options) {}

  // Answers through `done`, once: before it returns when the index is searched here. Throws nothing.
  void search(const std::string& index, query::Request request, Done done);

 private:
  struct Running;

  void begin(const std::shared_ptr<Running>& run);
  void whole(Running& run);
  void gathered(const std::shared_ptr<Running>& run);
  void shared(const std::shared_ptr<Running>& run);
  bool again(Running& run) const;
  std::chrono::milliseconds round(const Running& run) const;

  index::Indexes& _indexes;
  ShardNodes& _others;
  Owners& _cluster;
  const dannan::contract::TimeSource& _time;
  ScatterOptions _options;
};

// What a node asked answers, from its own view of the index. A share with more than query::kMaxBuckets terms is crowded.
GatherAnswer answer(index::Indexes& indexes, const GatherAsk& ask);
ShareAnswer answer(index::Indexes& indexes, const ShareAsk& ask);

// Which of the nodes searches the shard, by rendezvous hashing: a node leaving moves only its own shards. Of none, "".
std::string node_for(const std::vector<std::string>& nodes, std::string_view index, std::uint64_t incarnation, std::uint32_t shard);

}  // namespace fintan::server

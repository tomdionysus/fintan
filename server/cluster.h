//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string_view>

#include "server/api_request.h"

// The port to this node's standing in the cluster (Dannan's cluster design, draft 4f, 4.4 and 5; docs/cluster.md,
// "Founding and waiting"): what Dannan's node states say, in the terms the API answers by. Dannan's states are behind
// it; tests take a fake. Read on the worker, at once: it never waits.

namespace fintan::server {

// What this node stands as now.
struct Standing {
  // It has adopted a founding: founded here, joined, or founded over. A node that has not serves nothing (R27), unless
  // it holds stores from before (below).
  bool founded = false;
  // Not founded, and holding stores from an older version, waiting for a founding over them: it serves what it holds,
  // alone, and refuses a decided call (R27.2).
  bool holds_stores = false;
};

class ClusterState {
 public:
  virtual ~ClusterState() = default;
  virtual Standing standing() const = 0;
};

// The answer to a call the cluster's state refuses: 503, cluster_block_exception, naming the reason as the design
// spells it ("not_founded") and saying in words what the node waits for.
ApiReply blocked_reply(std::string_view reason, std::string_view words);

}  // namespace fintan::server

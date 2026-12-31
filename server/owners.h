//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "server/api_request.h"

// The port to the nodes that own the other indexes (design 9.4): a write goes to its index's owner. Dannan's messages
// and Dagda's leases are behind it (server/node_owners.h). Called on the worker, and answers there.

namespace fintan::server {

// What a node answered, or why it did not. One that did not may still have done what it was asked.
struct OwnerAnswer {
  std::optional<ApiReply> reply;
  std::string why;
};

// A node of the cluster heard of lately. Its record holds no name.
struct ClusterNode {
  std::string id;
  std::string host;
  std::uint16_t port = 0;
  bool here = false;   // this node
  bool hosts = false;  // it holds DATA: its record carries Dagda's extents advert
};

class Owners {
 public:
  using Done = std::function<void(OwnerAnswer)>;

  virtual ~Owners() = default;
  // The other node that owns the index; none when this one does, when nobody does, and when its owner is gone.
  virtual std::optional<std::string> elsewhere(std::string_view index) = 0;
  // The active node other than this one whose id is `holder`, as its bytes, named as `ask` takes it; none for any other.
  virtual std::optional<std::string> node_of(std::string_view holder) = 0;
  // Has `node` answer the request as one forwarded. `done` is called once, in time, whatever becomes of the node.
  virtual void ask(const std::string& node, const ApiRequest& request, Done done) = 0;
  // The cluster's active nodes, this one first.
  virtual std::vector<ClusterNode> nodes() = 0;
};

}  // namespace fintan::server

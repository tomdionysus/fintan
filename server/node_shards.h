//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>

#include "dannan/context.h"
#include "fintan/index/indexes.h"
#include "server/shard_nodes.h"

// The scattered search's port over Dannan's messages (design 9.4). An adapter, listed in the IoC check. A node is named by
// its id. Each round is one message type, which every node registers before it starts.

namespace fintan::server {

// Registers the message types. Before the node starts, on every node.
void register_shard_search(dannan::Routes& routes);

// The asking side. Every call is made on the worker; an answer comes back through its executor.
class NodeShards : public ShardNodes {
 public:
  NodeShards(dannan::Context& node, boost::asio::any_io_executor worker) : _node(node), _worker(std::move(worker)) {}

  void gather(const std::string& node, const GatherAsk& ask, std::chrono::milliseconds within, std::function<void(GatherAnswer)> done) override;
  void share(const std::string& node, const ShareAsk& ask, std::chrono::milliseconds within, std::function<void(ShareAnswer)> done) override;

 private:
  // What each call under way answers, kept here and not in the call: the worker's executor lets go of what it holds too
  // late for an HTTP exchange (server/worker.h).
  template <typename T>
  using Asked = std::map<std::uint64_t, std::function<void(ShardAnswer<T>)>>;

  template <typename T, typename Ask, typename Decode>
  void ask_node(const std::string& node, const Ask& ask, std::chrono::milliseconds within, std::function<void(ShardAnswer<T>)> done, Asked<T>& asked,
                Decode decode);

  dannan::Context& _node;
  boost::asio::any_io_executor _worker;
  Asked<index::Gathered> _gathers;
  Asked<index::Shared> _shares;
  std::uint64_t _next = 1;
};

// The answering side: other nodes' questions, each answered from this node's indexes on the worker.
class ShardQuestions {
 public:
  // `post` runs a job on the worker, and lets go of one it will not run.
  ShardQuestions(dannan::Context& node, std::function<void(std::function<void()>)> post, index::Indexes& indexes);
  // Stops, if not stopped.
  ~ShardQuestions() { stop(); }
  ShardQuestions(const ShardQuestions&) = delete;
  ShardQuestions& operator=(const ShardQuestions&) = delete;

  // Takes no more. One on the worker is still answered. Never from the worker. Twice does nothing.
  void stop();

 private:
  dannan::Context& _node;
  bool _stopped = false;
};

}  // namespace fintan::server

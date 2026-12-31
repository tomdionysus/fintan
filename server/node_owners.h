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
#include <optional>
#include <string>
#include <string_view>

#include "dagda/context.h"
#include "dannan/context.h"
#include "server/owners.h"

// The owners' port over Dannan's messages and Dagda's leases (design 9.4). An adapter, listed in the IoC check. A node is
// named by its id. The forwarded request is one message type, which every node registers before it starts.

namespace fintan::server {

// Registers the message type. Before the node starts, on every node.
void register_forwarding(dannan::Routes& routes);

// The asking side. Every call is made on the worker; an answer comes back through its executor.
class NodeOwners : public Owners {
 public:
  // `scope` is the owners' leases', each named by its index. `deadline` is how long an answer is waited for: longer than
  // a refresh waits on the owner.
  NodeOwners(dannan::Context& node, dagda::Context& store, std::string scope, std::chrono::milliseconds deadline, boost::asio::any_io_executor worker)
      : _node(node), _store(store), _scope(std::move(scope)), _deadline(deadline), _worker(std::move(worker)) {}

  std::optional<std::string> elsewhere(std::string_view index) override;
  std::optional<std::string> node_of(std::string_view holder) override;
  void ask(const std::string& node, const ApiRequest& request, Done done) override;
  std::vector<ClusterNode> nodes() override;

 private:
  void answered(std::uint64_t call, OwnerAnswer answer);

  dannan::Context& _node;
  dagda::Context& _store;
  std::string _scope;
  std::chrono::milliseconds _deadline;
  boost::asio::any_io_executor _worker;
  // What each call under way answers, kept here and not in the call: the worker's executor lets go of what it holds too
  // late for an HTTP exchange (server/worker.h).
  std::map<std::uint64_t, Done> _asked;
  std::uint64_t _next = 1;
};

// The answering side: other nodes' requests, each handed to `handle` on the worker, as the API takes them.
class ForwardedRequests {
 public:
  using Handle = std::function<void(const ApiRequest&, std::function<void(ApiReply)>)>;

  // `post` runs a job on the worker, and lets go of one it will not run.
  ForwardedRequests(dannan::Context& node, std::function<void(std::function<void()>)> post, Handle handle);
  // Stops, if not stopped.
  ~ForwardedRequests() { stop(); }
  ForwardedRequests(const ForwardedRequests&) = delete;
  ForwardedRequests& operator=(const ForwardedRequests&) = delete;

  // Takes no more. One on the worker is still answered. Never from the worker. Twice does nothing.
  void stop();

 private:
  dannan::Context& _node;
  bool _stopped = false;
};

}  // namespace fintan::server

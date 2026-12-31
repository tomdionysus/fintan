//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/test/fake_store.h"
#include "server/api_codec.h"
#include "server/owners.h"

// The owners' port in memory, for tests: the nodes that can be asked, and one node's view of them. A request and its
// answer go through the codec, as between real nodes. Faults to step: a node that does not answer, and an index whose
// owner the nodes' views do not yet hold (as a Dagda lease read that waits on nothing).

namespace fintan::test {

struct FakePeers {
  using Handle = std::function<void(const server::ApiRequest&, std::function<void(server::ApiReply)>)>;
  std::map<std::string, Handle> nodes;
  std::set<std::string> silent;
  std::set<std::string, std::less<>> unseen;  // indexes whose owner no view holds yet
  std::size_t asked = 0;
};

class FakeOwners : public server::Owners {
 public:
  // With no peers, every index is this node's to try.
  FakeOwners(FakeCluster& leases, std::string id, FakePeers* peers) : _leases(leases), _id(std::move(id)), _peers(peers) {}

  std::optional<std::string> elsewhere(std::string_view index) override {
    if (_peers == nullptr || _peers->unseen.contains(index)) return std::nullopt;
    const auto holder = _leases.holder(index);
    if (!holder) return std::nullopt;
    return node_of(*holder);
  }

  std::optional<std::string> node_of(std::string_view holder) override {
    if (_peers == nullptr || holder == _id || !_peers->nodes.contains(std::string(holder))) return std::nullopt;
    return std::string(holder);
  }

  void ask(const std::string& node, const server::ApiRequest& request, Done done) override {
    ++_peers->asked;
    if (_peers->silent.contains(node)) {
      done(server::OwnerAnswer{std::nullopt, "no reply in time"});
      return;
    }
    const auto sent = server::decode_request(server::encode_request(request));
    if (!sent) {
      done(server::OwnerAnswer{std::nullopt, "not a forwarded request"});
      return;
    }
    _peers->nodes.at(node)(*sent, [done](server::ApiReply reply) { done(server::OwnerAnswer{server::decode_reply(server::encode_reply(reply)), ""}); });
  }

  std::vector<server::ClusterNode> nodes() override {
    std::vector<server::ClusterNode> out{{.id = _id, .host = "host-" + _id, .port = 1, .here = true, .hosts = true}};
    if (_peers != nullptr)
      for (const auto& [id, handle] : _peers->nodes)
        if (id != _id) out.push_back({.id = id, .host = "host-" + id, .port = 1, .here = false, .hosts = true});
    return out;
  }

 private:
  FakeCluster& _leases;
  std::string _id;
  FakePeers* _peers;
};

}  // namespace fintan::test

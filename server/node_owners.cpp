//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/node_owners.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "dannan/identity/node_id.h"
#include "dannan/net/message.h"
#include "dannan/net/routes.h"
#include "dannan/net/scheduler.h"
#include "server/api_codec.h"

namespace fintan::server {

namespace {

// A type's number is its name's (Dannan 0.16.0), so it cannot meet Dagda's or another system's.
constexpr std::string_view kForwardName = "fintan/forward";
constexpr auto kForward = dannan::net::message_type(kForwardName);

}  // namespace

void register_forwarding(dannan::Routes& routes) {
  // Data frames on the data lane, for a _bulk's size. An owner holding a refresh sends nothing meanwhile, so a call is
  // bounded by its deadline alone.
  routes.add(dannan::net::Registration{.name = std::string(kForwardName),
                                       .lanes = dannan::net::Lanes::data,
                                       .frames = dannan::net::Frames::not_control,
                                       .no_progress = std::chrono::milliseconds(0),
                                       .stall_notice = std::chrono::milliseconds(0)});
}

std::optional<std::string> NodeOwners::elsewhere(std::string_view index) {
  const auto lease = _store.leases().read(_scope, std::string(index));
  if (!lease || lease->holder == _node.nodes().self().id) return std::nullopt;
  // A released lease's holder is no node's id, and a dead owner's is not active.
  const auto active = _node.nodes().active();
  if (std::none_of(active.begin(), active.end(), [&](const auto& record) { return record.id == lease->holder; })) return std::nullopt;
  return dannan::identity::to_string(lease->holder);
}

void NodeOwners::ask(const std::string& node, const ApiRequest& request, Done done) {
  const auto call = _next++;
  _asked.emplace(call, std::move(done));
  const auto active = _node.nodes().active();
  const auto peer = std::find_if(active.begin(), active.end(), [&](const auto& record) { return dannan::identity::to_string(record.id) == node; });
  if (peer == active.end()) {
    answered(call, OwnerAnswer{std::nullopt, "the node is gone"});
    return;
  }
  _node.routes().call(*peer, kForward, encode_request(request), dannan::sched::FrameType::foreground, _deadline, _worker,
                      [this, call](dannan::net::CallOutcome outcome) {
                        if (!outcome.reply) {
                          answered(call, OwnerAnswer{std::nullopt, outcome.failure});
                        } else if (const auto refusal = dannan::net::refusal_of(*outcome.reply)) {
                          answered(call, OwnerAnswer{std::nullopt, refusal->code + ": " + refusal->message});
                        } else {
                          auto reply = decode_reply(outcome.reply->payload);
                          const std::string why = reply ? "" : "its answer could not be read";
                          answered(call, OwnerAnswer{std::move(reply), why});
                        }
                      });
}

std::vector<ClusterNode> NodeOwners::nodes() {
  const auto self = _node.nodes().self().id;
  std::vector<ClusterNode> out;
  for (const auto& record : _node.nodes().active())
    out.push_back({.id = dannan::identity::to_string(record.id), .host = record.host, .port = record.port, .here = record.id == self});
  return out;
}

void NodeOwners::answered(std::uint64_t call, OwnerAnswer answer) {
  const auto found = _asked.find(call);
  if (found == _asked.end()) return;
  const auto done = std::move(found->second);
  _asked.erase(found);
  done(std::move(answer));
}

ForwardedRequests::ForwardedRequests(dannan::Context& node, std::function<void(std::function<void()>)> post, Handle handle) : _node(node) {
  _node.routes().bind_deferred(
      kForward, [post = std::move(post), handle = std::move(handle)](const dannan::membership::NodeRecord&, dannan::sched::FrameType,
                                                                     const dannan::net::Message& message, dannan::net::Answer& answer) {
        auto request = decode_request(message.payload);
        if (!request) return dannan::net::Handled::failed(400, "bad_request", "not a forwarded request");
        // Shared, as a job is copied; dropped ungiven, it refuses the call.
        const auto later = std::make_shared<dannan::net::Answer>(std::move(answer));
        post([handle, later, request = std::make_shared<const ApiRequest>(std::move(*request))] {
          handle(*request, [later](ApiReply reply) { (*later)(dannan::net::Message{dannan::net::message::ok, encode_reply(reply), {}}); });
        });
        return dannan::net::Handled::deferred();
      });
}

void ForwardedRequests::stop() {
  if (std::exchange(_stopped, true)) return;
  _node.routes().unbind(kForward);
}

}  // namespace fintan::server

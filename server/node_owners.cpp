//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/node_owners.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "dagda/store/placement.h"
#include "dannan/identity/node_id.h"
#include "dannan/net/message.h"
#include "dannan/net/routes.h"
#include "dannan/net/scheduler.h"
#include "server/api_codec.h"

namespace fintan::server {

namespace {

// Clear of Dagda's types, 515 to 798.
constexpr auto kForward = static_cast<dannan::net::MessageType>(1024);

}  // namespace

void register_forwarding(dannan::Routes& routes) {
  // Data frames on the data lane, for a _bulk's size. An owner holding a refresh sends nothing meanwhile, so a call is
  // bounded by its deadline alone.
  routes.add(kForward, dannan::net::Registration{.name = "fintan.forward",
                                                 .lanes = dannan::net::Lanes::data,
                                                 .frames = dannan::net::Frames::not_control,
                                                 .no_progress = std::chrono::milliseconds(0),
                                                 .stall_notice = std::chrono::milliseconds(0)});
}

std::optional<std::string> NodeOwners::elsewhere(std::string_view index) {
  const auto lease = _store.leases().read(_scope, std::string(index));
  if (!lease) return std::nullopt;
  return node_of(std::string(lease->holder.bytes.begin(), lease->holder.bytes.end()));
}

std::optional<std::string> NodeOwners::node_of(std::string_view holder) {
  // A released lease's holder is no node's id, and a dead owner's is not active.
  const auto self = _node.nodes().self().id;
  for (const auto& record : _node.nodes().active())
    if (record.id != self && std::equal(record.id.bytes.begin(), record.id.bytes.end(), holder.begin(), holder.end(),
                                        [](auto a, char b) { return static_cast<unsigned char>(a) == static_cast<unsigned char>(b); }))
      return dannan::identity::to_string(record.id);
  return std::nullopt;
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
    out.push_back({.id = dannan::identity::to_string(record.id),
                   .host = record.host,
                   .port = record.port,
                   .here = record.id == self,
                   .hosts = record.advert(dagda::store::extents_advert).has_value()});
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

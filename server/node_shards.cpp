//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/node_shards.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "dannan/identity/node_id.h"
#include "dannan/net/message.h"
#include "dannan/net/routes.h"
#include "dannan/net/scheduler.h"
#include "server/scatter.h"
#include "server/shard_codec.h"

namespace fintan::server {

namespace {

// A type's number is its name's (Dannan 0.16.0).
constexpr std::string_view kGatherName = "fintan/gather";
constexpr std::string_view kShareName = "fintan/share";
constexpr auto kGather = dannan::net::message_type(kGatherName);
constexpr auto kShare = dannan::net::message_type(kShareName);

constexpr dannan::net::MessageType type_of(const GatherAsk&) { return kGather; }
constexpr dannan::net::MessageType type_of(const ShareAsk&) { return kShare; }

template <typename T>
ShardAnswer<T> failed(std::string why) {
  return {.value = std::nullopt, .failure = ShardFailure::kFailed, .why = std::move(why)};
}

template <typename Decode>
void answer_on(dannan::Context& node, dannan::net::MessageType type, const std::function<void(std::function<void()>)>& post, index::Indexes& indexes,
               Decode decode) {
  node.routes().bind_deferred(type, [post, &indexes, decode](const dannan::membership::NodeRecord&, dannan::sched::FrameType,
                                                             const dannan::net::Message& message, dannan::net::Answer& given) {
    auto ask = decode(message.payload);
    if (!ask) return dannan::net::Handled::failed(400, "bad_request", "not a question about shards");
    // Shared, as a job is copied; dropped ungiven, it refuses the call.
    const auto later = std::make_shared<dannan::net::Answer>(std::move(given));
    post([&indexes, later, ask = std::make_shared<const typename decltype(ask)::value_type>(std::move(*ask))] {
      (*later)(dannan::net::Message{dannan::net::message::ok, encode(answer(indexes, *ask)), {}});
    });
    return dannan::net::Handled::deferred();
  });
}

}  // namespace

void register_shard_search(dannan::Routes& routes) {
  // Data frames on the data lane, for the statistics' and the hits' size. A node searching sends nothing meanwhile, so a
  // call is bounded by its deadline alone.
  for (const auto name : {kGatherName, kShareName})
    routes.add(dannan::net::Registration{.name = std::string(name),
                                         .lanes = dannan::net::Lanes::data,
                                         .frames = dannan::net::Frames::not_control,
                                         .no_progress = std::chrono::milliseconds(0),
                                         .stall_notice = std::chrono::milliseconds(0)});
}

void NodeShards::gather(const std::string& node, const GatherAsk& ask, std::chrono::milliseconds within, std::function<void(GatherAnswer)> done) {
  ask_node<index::Gathered>(node, ask, within, std::move(done), _gathers, decode_gather_answer);
}

void NodeShards::share(const std::string& node, const ShareAsk& ask, std::chrono::milliseconds within, std::function<void(ShareAnswer)> done) {
  ask_node<index::Shared>(node, ask, within, std::move(done), _shares, decode_share_answer);
}

template <typename T, typename Ask, typename Decode>
void NodeShards::ask_node(const std::string& node, const Ask& ask, std::chrono::milliseconds within, std::function<void(ShardAnswer<T>)> done, Asked<T>& asked,
                          Decode decode) {
  const auto active = _node.nodes().active();
  const auto peer = std::find_if(active.begin(), active.end(), [&](const auto& record) { return dannan::identity::to_string(record.id) == node; });
  if (peer == active.end()) {
    done(failed<T>("the node is gone"));
    return;
  }
  const auto call = _next++;
  asked.emplace(call, std::move(done));
  _node.routes().call(*peer, type_of(ask), encode(ask), dannan::sched::FrameType::foreground, within, _worker,
                      [&asked, call, decode](dannan::net::CallOutcome outcome) {
                        auto waiting = asked.extract(call);
                        if (waiting.empty()) return;
                        const auto& give = waiting.mapped();
                        if (!outcome.reply) {
                          give(failed<T>(outcome.failure));
                        } else if (const auto refusal = dannan::net::refusal_of(*outcome.reply)) {
                          give(failed<T>(refusal->code + ": " + refusal->message));
                        } else {
                          auto got = decode(outcome.reply->payload);
                          give(got ? std::move(*got) : failed<T>("its answer could not be read"));
                        }
                      });
}

ShardQuestions::ShardQuestions(dannan::Context& node, std::function<void(std::function<void()>)> post, index::Indexes& indexes) : _node(node) {
  answer_on(_node, kGather, post, indexes, decode_gather_ask);
  answer_on(_node, kShare, post, indexes, decode_share_ask);
}

void ShardQuestions::stop() {
  if (std::exchange(_stopped, true)) return;
  _node.routes().unbind(kGather);
  _node.routes().unbind(kShare);
}

}  // namespace fintan::server

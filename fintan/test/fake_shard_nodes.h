//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "dannan/contract/time_source.h"
#include "fintan/index/indexes.h"
#include "server/scatter.h"
#include "server/shard_codec.h"
#include "server/shard_nodes.h"

// The other nodes as searchers in memory, for tests: each answers from its own Indexes, and what is asked and answered
// goes through the codec, as between real nodes. Faults to step: a node that does not answer, which takes the time it
// was given and `late` more, a step run before a round's questions are answered, and answers held until release().

namespace fintan::test {

struct SetTime final : dannan::contract::TimeSource {
  dannan::contract::TimePoint at{};
  dannan::contract::TimePoint now() const noexcept override { return at; }
};

class FakeShardNodes final : public server::ShardNodes {
 public:
  explicit FakeShardNodes(SetTime& time) : _time(time) {}

  std::map<std::string, index::Indexes*> nodes;
  std::set<std::string> silent;
  std::chrono::milliseconds late{0};
  std::function<void(const std::string& node)> before_gather, before_share;
  std::size_t gathers = 0;
  std::size_t shares = 0;
  bool hold = false;
  std::deque<std::function<void()>> held;

  // Answers what is held, and what that asks in turn.
  void release() {
    while (!held.empty()) {
      const auto next = std::move(held.front());
      held.pop_front();
      next();
    }
  }

  void gather(const std::string& node, const server::GatherAsk& ask, std::chrono::milliseconds within,
              std::function<void(server::GatherAnswer)> done) override {
    ++gathers;
    if (before_gather) before_gather(node);
    now_or_held([this, node, ask, within, done] {
      if (silence(node, within, done)) return;
      done(*server::decode_gather_answer(server::encode(server::answer(*nodes.at(node), *server::decode_gather_ask(server::encode(ask))))));
    });
  }

  void share(const std::string& node, const server::ShareAsk& ask, std::chrono::milliseconds within, std::function<void(server::ShareAnswer)> done) override {
    ++shares;
    if (before_share) before_share(node);
    now_or_held([this, node, ask, within, done] {
      if (silence(node, within, done)) return;
      done(*server::decode_share_answer(server::encode(server::answer(*nodes.at(node), *server::decode_share_ask(server::encode(ask))))));
    });
  }

 private:
  void now_or_held(std::function<void()> answer) {
    if (hold)
      held.push_back(std::move(answer));
    else
      answer();
  }

  template <typename T>
  bool silence(const std::string& node, std::chrono::milliseconds within, const std::function<void(server::ShardAnswer<T>)>& done) {
    if (!silent.contains(node)) return false;
    _time.at += within + late;
    done({.value = std::nullopt, .failure = server::ShardFailure::kFailed, .why = "no reply in time"});
    return true;
  }

  SetTime& _time;
};

}  // namespace fintan::test

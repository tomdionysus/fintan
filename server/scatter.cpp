//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/scatter.h"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "fintan/segment/searcher.h"
#include "fintan/store/store.h"

namespace fintan::server {

namespace {

// How often one search is begun, at most.
constexpr int kAttempts = 3;

// What a node asked answers, by `ask`, its throws made failures.
template <typename T>
ShardAnswer<T> attempt(const std::function<std::optional<T>()>& ask) {
  try {
    auto value = ask();
    if (!value) return {.value = std::nullopt, .failure = ShardFailure::kAbsent, .why = "the node does not see the index"};
    return {.value = std::move(value), .failure = ShardFailure::kNone, .why = ""};
  } catch (const std::invalid_argument& refused) {
    return {.value = std::nullopt, .failure = ShardFailure::kRefused, .why = refused.what()};
  } catch (const std::exception& failed) {
    return {.value = std::nullopt, .failure = ShardFailure::kFailed, .why = failed.what()};
  }
}

}  // namespace

GatherAnswer answer(index::Indexes& indexes, const GatherAsk& ask) {
  return attempt<index::Gathered>([&] { return indexes.gather(ask.index, ask.incarnation, ask.shards, ask.query); });
}

ShareAnswer answer(index::Indexes& indexes, const ShareAsk& ask) {
  auto out = attempt<index::Shared>([&] { return indexes.share(ask.index, ask.incarnation, ask.shards, ask.statistics, ask.request); });
  if (out.value && std::any_of(out.value->share.counts.begin(), out.value->share.counts.end(),
                               [](const segment::AggregationCounts& counts) { return counts.terms.size() > query::kMaxBuckets; }))
    return {.value = std::nullopt, .failure = ShardFailure::kCrowded, .why = "more buckets than are sent between nodes"};
  return out;
}

std::string node_for(const std::vector<std::string>& nodes, std::string_view index, std::uint64_t incarnation, std::uint32_t shard) {
  const std::string key = '/' + std::string(index) + '/' + std::to_string(incarnation) + '/' + std::to_string(shard);
  std::pair<std::uint64_t, std::string> best;
  for (const auto& node : nodes) {
    // FNV-1a, then MurmurHash3's finaliser, as FNV's high bits hardly change with the last bytes.
    std::uint64_t hash = 0xcbf29ce484222325;
    for (const auto c : node + key) hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3;
    hash = (hash ^ (hash >> 33)) * 0xff51afd7ed558ccd;
    hash = (hash ^ (hash >> 33)) * 0xc4ceb9fe1a85ec53;
    best = std::max(best, {hash ^ (hash >> 33), node});
  }
  return best.second;
}

struct Scatter::Running {
  struct Group {
    std::string node;
    bool here = false;
    std::vector<std::uint32_t> shards;
    std::vector<index::ShardRead> read;
    GatherAnswer gathered;
    ShareAnswer shared;
  };

  std::string index;
  query::Request request;
  Done done;
  dannan::contract::TimePoint deadline;
  int attempts = 0;
  std::set<std::string> avoided;  // nodes that failed

  // This attempt's.
  std::uint64_t incarnation = 0;
  std::size_t shards = 0;
  std::vector<Group> groups;
  std::size_t left = 0;  // groups yet to answer this round
  std::vector<FailedShard> failed;

  void fail(const Group& group, const std::vector<std::uint32_t>& lost, const std::string& why) {
    for (const auto shard : lost) failed.push_back({shard, group.node, why});
  }
};

void Scatter::search(const std::string& index, query::Request request, Done done) {
  const auto run = std::make_shared<Running>();
  run->index = index;
  run->request = std::move(request);
  run->done = std::move(done);
  run->deadline = _time.now() + _options.deadline;
  begin(run);
}

std::chrono::milliseconds Scatter::round(const Running& run) const {
  return std::max(std::chrono::milliseconds(1), std::chrono::duration_cast<std::chrono::milliseconds>(run.deadline - _time.now()) / 2);
}

bool Scatter::again(Running& run) const { return run.attempts < kAttempts && run.deadline - _time.now() >= _options.deadline / 8; }

void Scatter::whole(Running& run) {
  IndexAnswer out;
  out.shards = run.shards;
  try {
    out.results = _indexes.search(run.index, run.request);
  } catch (const std::exception&) {
    out.error = std::current_exception();
  }
  run.done(std::move(out));
}

void Scatter::begin(const std::shared_ptr<Running>& run) {
  ++run->attempts;
  run->groups.clear();
  run->failed.clear();
  std::optional<index::IndexStatus> status;
  try {
    status = _indexes.status(run->index);
  } catch (const std::exception&) {
    run->done(IndexAnswer{.results = std::nullopt, .shards = 0, .failed = {}, .error = std::current_exception()});
    return;
  }
  if (!status) {
    run->done(IndexAnswer{});
    return;
  }
  run->shards = status->shards.size();
  run->incarnation = status->incarnation;
  const auto active = run->shards > 1 && status->documents >= _options.documents ? _cluster.nodes() : std::vector<ClusterNode>{};
  if (active.size() < 2) {
    whole(*run);
    return;
  }

  std::vector<std::string> nodes;
  for (const auto& node : active)
    if (!run->avoided.contains(node.id)) nodes.push_back(node.id);
  if (nodes.empty())
    for (const auto& node : active) nodes.push_back(node.id);
  std::map<std::string, std::vector<std::uint32_t>> by_node;
  for (const auto& shard : status->shards) by_node[node_for(nodes, run->index, run->incarnation, shard.range.shard)].push_back(shard.range.shard);
  for (auto& [node, shards] : by_node) {
    const auto here = std::any_of(active.begin(), active.end(), [&](const ClusterNode& each) { return each.here && each.id == node; });
    run->groups.push_back({.node = node, .here = here, .shards = std::move(shards), .read = {}, .gathered = {}, .shared = {}});
  }

  // The others are asked before this node's own shards are read, so that all work at once.
  run->left = run->groups.size();
  const auto within = round(*run);
  const auto ask = [&](const Running::Group& group) {
    return GatherAsk{.index = run->index, .incarnation = run->incarnation, .shards = group.shards, .query = run->request.query};
  };
  const auto settle = [this, run](std::size_t at, GatherAnswer got) {
    run->groups[at].gathered = std::move(got);
    if (--run->left == 0) gathered(run);
  };
  std::optional<std::size_t> mine;
  const auto count = run->groups.size();
  for (std::size_t at = 0; at < count; ++at) {
    if (run->groups[at].here)
      mine = at;
    else
      _others.gather(std::string(run->groups[at].node), ask(run->groups[at]), within, [settle, at](GatherAnswer got) { settle(at, std::move(got)); });
  }
  if (mine) settle(*mine, answer(_indexes, ask(run->groups[*mine])));
}

void Scatter::gathered(const std::shared_ptr<Running>& run) {
  segment::Statistics sums;
  for (auto& group : run->groups) {
    if (!group.gathered.value) {
      run->avoided.insert(group.node);
      run->fail(group, group.shards, group.gathered.why);
      continue;
    }
    auto& got = *group.gathered.value;
    // That node's view of the index is behind this one's, or ahead of it.
    if (!got.missing.empty()) run->avoided.insert(group.node);
    run->fail(group, got.missing, "the node does not hold the shard");
    sums.add(got.statistics);
    group.read = std::move(got.read);
  }
  if (!run->failed.empty() && again(*run)) {
    begin(run);
    return;
  }
  std::erase_if(run->groups, [](const Running::Group& group) { return group.read.empty(); });
  run->left = run->groups.size();
  if (run->left == 0) {
    shared(run);
    return;
  }
  const auto within = round(*run);
  const auto ask = [&](const Running::Group& group) {
    return ShareAsk{.index = run->index, .incarnation = run->incarnation, .shards = group.read, .statistics = sums, .request = run->request};
  };
  const auto settle = [this, run](std::size_t at, ShareAnswer got) {
    run->groups[at].shared = std::move(got);
    if (--run->left == 0) shared(run);
  };
  std::optional<std::size_t> mine;
  const auto count = run->groups.size();
  for (std::size_t at = 0; at < count; ++at) {
    if (run->groups[at].here)
      mine = at;
    else
      _others.share(std::string(run->groups[at].node), ask(run->groups[at]), within, [settle, at](ShareAnswer got) { settle(at, std::move(got)); });
  }
  if (mine) settle(*mine, answer(_indexes, ask(run->groups[*mine])));
}

void Scatter::shared(const std::shared_ptr<Running>& run) {
  std::vector<segment::Share> shares;
  for (auto& group : run->groups) {
    if (group.shared.failure == ShardFailure::kRefused) {
      run->done(
          IndexAnswer{.results = std::nullopt, .shards = run->shards, .failed = {}, .error = std::make_exception_ptr(std::invalid_argument(group.shared.why))});
      return;
    }
    if (group.shared.failure == ShardFailure::kCrowded) {
      whole(*run);
      return;
    }
    if (!group.shared.value) {
      run->avoided.insert(group.node);
      std::vector<std::uint32_t> lost;
      for (const auto& read : group.read) lost.push_back(read.shard);
      run->fail(group, lost, group.shared.why);
      continue;
    }
    // Not the node's fault: the shard was written between the rounds.
    run->fail(group, group.shared.value->missing, "the shard changed while it was searched");
    shares.push_back(std::move(group.shared.value->share));
  }
  if (!run->failed.empty() && again(*run)) {
    begin(run);
    return;
  }
  IndexAnswer out;
  out.shards = run->shards;
  try {
    if (run->failed.size() >= run->shards)
      throw store::Unavailable("no shard of the index [" + run->index + "] answered: " + (run->failed.empty() ? "" : run->failed.front().why));
    out.results = segment::merge(std::move(shares), run->request);
    std::sort(run->failed.begin(), run->failed.end(), [](const FailedShard& a, const FailedShard& b) { return a.shard < b.shard; });
    out.failed = std::move(run->failed);
  } catch (const std::exception&) {
    out.error = std::current_exception();
  }
  run->done(std::move(out));
}

}  // namespace fintan::server

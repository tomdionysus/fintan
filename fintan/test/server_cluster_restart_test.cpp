//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "dagda/test/fixtures/cluster.h"
#include "dannan/contract/time_source.h"
#include "fintan/index/indexes.h"
#include "fintan/store/dagda_store.h"
#include "server/api.h"
#include "server/cluster_uuid.h"
#include "server/document_store.h"
#include "server/index_mappings.h"
#include "server/mapping.h"
#include "server/node_background.h"
#include "server/node_owners.h"
#include "server/node_shards.h"
#include "server/owner_leases.h"
#include "server/plain_highlighter.h"
#include "server/roles.h"
#include "server/scatter.h"
#include "server/settings.h"
#include "server/worker.h"

// A cluster of fintand nodes over real Dagda nodes, each wired as tools/fintand.cpp wires it, keeping as many copies as
// it has nodes: it founds, takes writes, stops every node, and opened again over the same directories serves from each
// node what it held and writes on. Three nodes, and one as a case of the same. And three nodes with one down, to what
// the level promises: the two left answer from what they hold, write on once one of them takes the index, and the
// third, back, answers the same.

namespace fintan::test {
namespace {

using dannan::http::Status;
using dannan::http::Verb;
namespace json = dannan::json;

constexpr auto kDeadline = std::chrono::milliseconds(10000);
constexpr std::size_t kExtent = 16u << 20;

class NoEnvironment : public dannan::config::Environment {
 public:
  std::optional<std::string> get(const std::string&) const override { return std::nullopt; }
};

// The Dagda node's options as fintand reads them from `storage.copies`.
dagda::NodeOptions with_copies(std::size_t copies) {
  const NoEnvironment none;
  auto reader = server::program_reader(none);
  reader.default_path.clear();
  const auto settings = reader.read(
      {"--cluster-key", std::string(64, 'a'), "--storage-data-path", "/unused", "--storage-data-limit", "1", "--storage-copies", std::to_string(copies)});
  dannan::NodeConfig node;
  node.state_path = "/unused";
  return server::store_options(settings, node);
}

// A process's node and worker: the node opened, with fintand's messages registered before its routes freeze, and
// started. The worker goes after the node, which may post a late answer to it.
struct Host {
  explicit Host(dagda::test::ClusterNode& given) : node(given) {
    node.open();
    server::register_forwarding(node.context().routes());
    server::register_shard_search(node.context().routes());
    node.start();
    worker.start();
  }
  ~Host() {
    worker.stop();
    node.stop();
  }
  server::Worker worker;
  dagda::test::ClusterNode& node;
};

dagda::heads::SpaceId space(dagda::Context& dagda, const std::string& name) {
  const auto opened = dagda.registers().open(name, dagda::Context::Registers::defaults(), kDeadline);
  if (!opened.opened) throw std::runtime_error("the register space " + name + " did not open: " + opened.why);
  return opened.space;
}

// One fintand over its host, as the root builds it, in its order; let go of in reverse once its worker has stopped.
struct Fintand {
  // `marked` tells this node's UUID from another's, were each made. `absence` is the owners' leases' window, the root's
  // unless a case shortens it.
  Fintand(Host& host, std::string called, std::uint8_t marked, std::chrono::milliseconds absence = std::chrono::seconds(30))
      : worker(host.worker),
        name(std::move(called)),
        mark(marked),
        dagda(host.node.api()),
        background(host.node.context().workers()),
        objects(dagda, kDeadline, kExtent, host.node.context().time().executor()),
        index_registers(dagda, space(dagda, "fintand.indexes"), kDeadline, worker.executor()),
        document_registers(dagda, space(dagda, "fintand.documents"), kDeadline, worker.executor()),
        owners(dagda, "fintand", kDeadline, absence),
        leases(owners),
        mappings(document_registers),
        roles(document_registers),
        documents(
            objects, document_registers, owners,
            [this](std::string_view index, std::string_view source) { return server::read_source(source, mappings.get(index).value_or(server::Mapping{})); },
            [this](std::string_view index) { indexes.changed(index); }),
        indexes(objects, index_registers, leases, background, documents),
        other_owners(host.node.context(), dagda, "fintand", std::chrono::seconds(20), worker.executor()),
        other_shards(host.node.context(), worker.executor()),
        scatter(indexes, other_shards, other_owners, steady),
        api(
            indexes, documents, mappings, roles, other_owners, scatter, server::Highlighters{.engines = {{"plain", &plain}}, .fallback = "plain"},
            [this] { return "id-" + std::to_string(++ids); }, [this](std::function<void()> job) { worker.post(std::move(job)); }, wall, steady, options()),
        forwarded(
            host.node.context(), [this](std::function<void()> job) { worker.post(std::move(job)); },
            [this](const server::ApiRequest& request, std::function<void(server::ApiReply)> respond) { api.handle(request, std::move(respond)); }),
        shard_questions(
            host.node.context(), [this](std::function<void()> job) { worker.post(std::move(job)); }, indexes),
        timer(worker.executor()) {
    worker.post([this] { tick(); });
  }
  ~Fintand() { background.stop(); }

  // What other nodes ask of this one, refused from here on: before the worker stops, as the root's on_stop does.
  void stop_answering() {
    forwarded.stop();
    shard_questions.stop();
  }

  server::ApiOptions options() {
    server::ApiOptions out;
    out.node_name = name;
    out.cluster_name = "restart";
    out.refresh_wait_ms = 5000;
    for (int tries = 0; tries < 300; ++tries) {
      const auto made = [this] {
        std::array<std::uint8_t, 16> bytes{};
        bytes.fill(mark);
        return server::uuid_from(bytes);
      };
      if (auto uuid = server::cluster_uuid(index_registers, owners, made)) {
        out.cluster_uuid = *uuid;
        return out;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw std::runtime_error("the cluster's UUID was not made");
  }

  void tick() {
    timer.expires_after(std::chrono::milliseconds(50));
    timer.async_wait([this](const boost::system::error_code& error) {
      if (error) return;
      const auto now = static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(steady.now().time_since_epoch()).count());
      try {
        (void)indexes.tick(now);
        api.tick(now);
      } catch (const std::exception&) {  // tried again at the next, as the root does
      }
      tick();
    });
  }

  // The answer, from the worker, within 60 s.
  server::ApiReply call(Verb method, std::string target, std::string body = "") {
    server::ApiRequest request;
    request.method = method;
    const auto question = target.find('?');
    std::string_view path = std::string_view(target).substr(0, question);
    for (std::size_t at = 0; at < path.size();) {
      const auto slash = std::min(path.find('/', at), path.size());
      if (slash > at) request.segments.emplace_back(path.substr(at, slash - at));
      at = slash + 1;
    }
    if (question != std::string::npos) {
      const auto item = target.substr(question + 1);
      const auto eq = item.find('=');
      request.query.emplace(item.substr(0, eq), eq == std::string::npos ? "" : item.substr(eq + 1));
    }
    request.body = std::move(body);
    request.access = server::Access::everything();
    const auto answered = std::make_shared<std::promise<server::ApiReply>>();
    auto reply = answered->get_future();
    worker.post([this, request, answered] { api.handle(request, [answered](server::ApiReply given) { answered->set_value(std::move(given)); }); });
    if (reply.wait_for(std::chrono::seconds(60)) != std::future_status::ready) {
      ADD_FAILURE() << target << " was not answered";
      return {};
    }
    return reply.get();
  }

  std::vector<std::string> ids_of(const std::string& query) {
    const auto found = call(Verb::post, "/code/_search", R"({"query": )" + query + "}");
    std::vector<std::string> out;
    EXPECT_EQ(found.status, Status::ok) << query;
    if (!found.body || !found.body->as_object().contains("hits")) return out;
    for (const auto& hit : found.body->at("hits").at("hits").as_array()) out.emplace_back(hit.at("_id").as_string());
    std::sort(out.begin(), out.end());
    return out;
  }

  server::Worker& worker;
  std::string name;
  std::uint8_t mark;
  dagda::Context& dagda;
  const dannan::contract::SteadyTimeSource steady;
  const dannan::contract::SystemWallClock wall;
  server::NodeBackground background;
  store::DagdaObjects objects;
  store::DagdaRegisters index_registers;
  store::DagdaRegisters document_registers;
  store::DagdaLeases owners;
  server::OwnerLeases leases;
  server::IndexMappings mappings;
  server::Roles roles;
  server::DocumentStore documents;
  index::Indexes indexes;
  server::NodeOwners other_owners;
  server::NodeShards other_shards;
  server::Scatter scatter;
  const server::PlainHighlighter plain;
  int ids = 0;
  server::Api api;
  server::ForwardedRequests forwarded;
  server::ShardQuestions shard_questions;
  boost::asio::steady_timer timer;
};

using Ids = std::vector<std::string>;

// Every node's process, started together and stopped together, the workers first so no job outlives its fintand.
struct Processes {
  Processes(dagda::test::Cluster& cluster, const std::vector<dagda::test::ClusterNode*>& nodes, std::uint8_t run,
            std::chrono::milliseconds window = std::chrono::seconds(30))
      : absence(window) {
    for (auto* node : nodes) hosts.push_back(std::make_unique<Host>(*node));
    EXPECT_TRUE(cluster.converged());
    for (std::size_t at = 0; at < hosts.size(); ++at)
      fintands.push_back(std::make_unique<Fintand>(*hosts[at], "n" + std::to_string(at), static_cast<std::uint8_t>(run * 16 + at + 1), absence));
  }
  // The last process ends, as its own would: it stops answering, its worker stops, then its fintand and its node go.
  void down_last() {
    fintands.back()->stop_answering();
    hosts.back()->worker.stop();
    fintands.pop_back();
    hosts.pop_back();
  }
  // A process opens `node` again, over the directories its earlier self left, as the last of them.
  void back(dagda::test::Cluster& cluster, dagda::test::ClusterNode& node, std::uint8_t run) {
    hosts.push_back(std::make_unique<Host>(node));
    EXPECT_TRUE(cluster.converged());
    const auto at = hosts.size() - 1;
    fintands.push_back(std::make_unique<Fintand>(*hosts[at], "n" + std::to_string(at), static_cast<std::uint8_t>(run * 16 + at + 1), absence));
  }
  std::chrono::milliseconds absence;
  ~Processes() {
    for (auto& fintand : fintands) fintand->stop_answering();
    for (auto& host : hosts) host->worker.stop();
    while (!fintands.empty()) fintands.pop_back();
    while (!hosts.empty()) hosts.pop_back();
  }
  std::vector<std::unique_ptr<Host>> hosts;
  std::vector<std::unique_ptr<Fintand>> fintands;
};

class ServerClusterRestart : public testing::TestWithParam<std::size_t> {};

TEST_P(ServerClusterRestart, FoundsWritesStopsAndOpensAgainWithItsData) {
  const std::size_t count = GetParam();
  dagda::test::Cluster cluster;
  dagda::test::ClusterNodeOptions options;
  const auto copies = with_copies(count);
  options.store = copies.store;
  options.exchange = copies.exchange;
  std::vector<dagda::test::ClusterNode*> nodes;
  for (std::size_t at = 0; at < count; ++at) nodes.push_back(&cluster.add("n" + std::to_string(at), options));
  const auto drained = [&] {
    for (auto* node : nodes) dagda::test::wait_until([&] { return node->store().owed_count() == 0; });
    for (auto* node : nodes) EXPECT_EQ(node->store().owed_count(), 0u) << node->name();
  };

  std::string uuid;
  json::value source;
  {
    Processes up(cluster, nodes, 0);
    auto& first = *up.fintands.front();
    const auto made = first.call(Verb::put, "/code", R"({"mappings": {"properties": {"path": {"type": "keyword"}, "blob": {"type": "keyword"},
                                                                                     "content": {"type": "wildcard"}}}})");
    ASSERT_EQ(made.status, Status::ok);
    const auto bulk = first.call(Verb::post, "/code/_bulk?refresh=wait_for",
                                 "{\"index\": {\"_id\": \"a\"}}\n{\"path\": \"src/a.c\", \"blob\": \"b1\", \"content\": \"int main() { fox(); }\"}\n"
                                 "{\"index\": {\"_id\": \"b\"}}\n{\"path\": \"src/b.h\", \"blob\": \"b2\", \"content\": \"void fox(void);\"}\n"
                                 "{\"index\": {\"_id\": \"c\"}}\n{\"path\": \"docs/c.md\", \"blob\": \"b3\", \"content\": \"# The dog\"}\n");
    ASSERT_EQ(bulk.status, Status::ok);
    ASSERT_TRUE(bulk.body);
    EXPECT_FALSE(bulk.body->at("errors").as_bool()) << boost::json::serialize(*bulk.body);
    const auto deleted = up.fintands.back()->call(Verb::delete_, "/code/_doc/b?refresh=wait_for");
    EXPECT_EQ(deleted.status, Status::ok) << (deleted.body ? boost::json::serialize(*deleted.body) : "");
    for (auto& fintand : up.fintands) {
      EXPECT_EQ(fintand->ids_of(R"({"wildcard": {"content": "*fox*"}})"), (Ids{"a"})) << fintand->name;
      const auto root = fintand->call(Verb::get, "/");
      ASSERT_TRUE(root.body);
      if (uuid.empty()) uuid = std::string(root.body->at("cluster_uuid").as_string());
      EXPECT_EQ(root.body->at("cluster_uuid").as_string(), uuid) << fintand->name;
    }
    const auto got = first.call(Verb::get, "/code/_doc/c");
    ASSERT_EQ(got.status, Status::ok);
    source = got.body->at("_source");
    drained();
  }

  // Every process ends; others open the same directories.
  {
    Processes up(cluster, nodes, 1);
    for (auto& fintand : up.fintands) {
      const auto root = fintand->call(Verb::get, "/");
      ASSERT_TRUE(root.body);
      EXPECT_EQ(root.body->at("cluster_uuid").as_string(), uuid) << fintand->name;
      const auto mapped = fintand->call(Verb::get, "/code/_mapping");
      ASSERT_TRUE(mapped.body);
      EXPECT_EQ(mapped.body->at("code").at("mappings").at("properties").at("content").at("type").as_string(), "wildcard") << fintand->name;
      EXPECT_EQ(fintand->ids_of(R"({"wildcard": {"content": "*fox*"}})"), (Ids{"a"})) << fintand->name;
      EXPECT_EQ(fintand->ids_of(R"({"prefix": {"path": "docs/"}})"), (Ids{"c"})) << fintand->name;
      const auto got = fintand->call(Verb::get, "/code/_doc/c");
      ASSERT_EQ(got.status, Status::ok) << fintand->name;
      EXPECT_EQ(got.body->at("_source"), source) << fintand->name;
      EXPECT_EQ(fintand->call(Verb::get, "/code/_doc/b").status, Status::not_found) << fintand->name;
    }

    // And it writes on, from any node.
    const auto put = up.fintands.back()->call(Verb::put, "/code/_doc/d?refresh=wait_for", R"({"path": "src/d.c", "blob": "b4", "content": "fox again"})");
    EXPECT_EQ(put.status, Status::created) << (put.body ? boost::json::serialize(*put.body) : "");
    for (auto& fintand : up.fintands) EXPECT_EQ(fintand->ids_of(R"({"wildcard": {"content": "*fox*"}})"), (Ids{"a", "d"})) << fintand->name;
    drained();
  }
}

// R=3, and n2, which made the index and took its first writes, so holds the index's owner lease (every shard's lease is
// folded onto it), goes. What the level promises, and only that (design 2): what the two left hold they answer at once,
// never an error; once one of them takes the lease, the index writes on from either; and n2, back, answers the same,
// its old lease fenced. What only n2 held would be missing while it is down, which is the level too, and is held on the
// fake store (IndexesWriting's missing-segment cases): here every copy is paid before n2 goes, so the left hold it all.
TEST(ServerClusterOneDown, TheTwoLeftAnswerAndWriteOnAndTheThirdBackAnswersTheSame) {
  // Short windows, so the lease passes soon after n2 stops (Tom, 2027-01-01): Dannan drops a silent node after
  // dead_after, and the lease is takeable `absence` after that.
  constexpr auto kDeadAfter = std::chrono::milliseconds(500);
  constexpr auto kAbsence = std::chrono::milliseconds(500);
  // The wait for the lease to pass, a bound and never a timing: dead_after 0.5 s, plus absence 0.5 s, plus the taker's
  // majority lease commit (well under 0.5 s unloaded), is about 1.5 s; times 20, for a loaded machine, is 30 s.
  constexpr auto kLeasePasses = std::chrono::seconds(30);
  dagda::test::Cluster cluster(kDeadAfter);
  dagda::test::ClusterNodeOptions options;
  const auto copies = with_copies(3);
  options.store = copies.store;
  options.exchange = copies.exchange;
  std::vector<dagda::test::ClusterNode*> nodes;
  for (std::size_t at = 0; at < 3; ++at) nodes.push_back(&cluster.add("n" + std::to_string(at), options));
  const auto drained = [&] {
    for (auto* node : nodes) dagda::test::wait_until([&] { return node->store().owed_count() == 0; });
    for (auto* node : nodes) EXPECT_EQ(node->store().owed_count(), 0u) << node->name();
  };

  Processes up(cluster, nodes, 0, kAbsence);
  {
    auto& lost = *up.fintands[2];
    ASSERT_EQ(lost.call(Verb::put, "/code", R"({"mappings": {"properties": {"path": {"type": "keyword"}, "content": {"type": "wildcard"}}}})").status,
              Status::ok);
    const auto bulk = lost.call(Verb::post, "/code/_bulk?refresh=wait_for",
                                "{\"index\": {\"_id\": \"a\"}}\n{\"path\": \"src/a.c\", \"content\": \"int main() { fox(); }\"}\n"
                                "{\"index\": {\"_id\": \"b\"}}\n{\"path\": \"src/b.h\", \"content\": \"void fox(void);\"}\n"
                                "{\"index\": {\"_id\": \"c\"}}\n{\"path\": \"docs/c.md\", \"content\": \"# The dog\"}\n");
    ASSERT_EQ(bulk.status, Status::ok);
    ASSERT_TRUE(bulk.body);
    EXPECT_FALSE(bulk.body->at("errors").as_bool()) << boost::json::serialize(*bulk.body);
  }
  // Every copy paid, the two left searching what n2 wrote (their view follows n2's a little later, design 9.4, so it is
  // waited for, within the wait's own bound), and the owner lease n2's, as they see it.
  drained();
  auto& first = *up.fintands[0];
  auto& second = *up.fintands[1];
  for (auto* fintand : {&first, &second})
    ASSERT_TRUE(dagda::test::wait_until([&] { return fintand->ids_of(R"({"match_all": {}})") == Ids{"a", "b", "c"}; }))
        << fintand->name << " never saw n2's writes";
  const auto held = first.owners.acquire("code");
  ASSERT_FALSE(held.mine);
  ASSERT_TRUE(held.other);
  const auto n2_lease = *held.other;

  up.down_last();
  for (auto* fintand : {&first, &second}) {
    EXPECT_EQ(fintand->ids_of(R"({"wildcard": {"content": "*fox*"}})"), (Ids{"a", "b"})) << fintand->name;
    for (const auto* id : {"a", "b", "c"})
      EXPECT_EQ(fintand->call(Verb::get, std::string("/code/_doc/") + id).status, Status::ok) << fintand->name << " " << id;
  }
  // A write at once, before n1 knows n2 is gone: n1 forwards only to an owner still in its active roster (design 9.4),
  // so until n1 drops n2, at most its dead_after after it last heard n2, the forward meets a stopped process. Each item
  // answers created or 503 ("may have been made"), either, in any order; what it must never be is half made: each
  // document, at the end, is whole on every node or on none, and an item answered created is there.
  const auto early = second.call(Verb::post, "/code/_bulk?refresh=wait_for",
                                 "{\"index\": {\"_id\": \"e\"}}\n{\"path\": \"src/e.c\", \"content\": \"cat one\"}\n"
                                 "{\"index\": {\"_id\": \"f\"}}\n{\"path\": \"src/f.c\", \"content\": \"cat two\"}\n");
  std::map<std::string, bool> made;  // by id: answered created
  if (early.status == Status::ok) {
    ASSERT_TRUE(early.body);
    for (const auto& item : early.body->at("items").as_array()) {
      const auto& result = item.at("index");
      const auto status = result.at("status").to_number<int>();
      EXPECT_TRUE(status == 201 || status == 503) << boost::json::serialize(result);
      made[std::string(result.at("_id").as_string())] = status == 201;
    }
  } else {
    EXPECT_EQ(early.status, Status::service_unavailable) << (early.body ? boost::json::serialize(*early.body) : "");
  }

  // The lease passes to one of the two left, by fintand's own path, either of them, and both come to know it: the
  // taker's record spreads afterwards, and until it does a write on the other is forwarded to n2 and refused (503, it
  // may have been made), which is an answer, not a loss.
  const auto passed = dagda::test::wait_until(
      [&] {
        for (auto* fintand : {&first, &second}) {
          const auto now = fintand->owners.acquire("code");
          if (!now.mine && !(now.other && now.other->holder != n2_lease.holder)) return false;
        }
        return true;
      },
      kLeasePasses);
  ASSERT_TRUE(passed) << "n2's lease was not taken, as both nodes left see it";

  // Writes from each of the two left.
  const auto replaced = second.call(Verb::put, "/code/_doc/a?refresh=wait_for", R"({"path": "src/a.c", "content": "int main() { fox(); dog(); }"})");
  EXPECT_EQ(replaced.status, Status::ok) << (replaced.body ? boost::json::serialize(*replaced.body) : "");
  const auto deleted = first.call(Verb::delete_, "/code/_doc/b?refresh=wait_for");
  EXPECT_EQ(deleted.status, Status::ok) << (deleted.body ? boost::json::serialize(*deleted.body) : "");
  const auto added = second.call(Verb::put, "/code/_doc/d?refresh=wait_for", R"({"path": "src/d.c", "content": "fox again"})");
  EXPECT_EQ(added.status, Status::created) << (added.body ? boost::json::serialize(*added.body) : "");
  // Whether e and f are there, as the first node left answers; every other node must answer the same.
  std::map<std::string, bool> there;
  for (const auto* id : {"e", "f"}) {
    const auto status = first.call(Verb::get, std::string("/code/_doc/") + id).status;
    EXPECT_TRUE(status == Status::ok || status == Status::not_found) << id;
    there[id] = status == Status::ok;
    if (made[id]) {
      EXPECT_TRUE(there[id]) << id << " was answered created";
    }
  }
  const auto answers_the_same = [&](Fintand& fintand) {
    Ids cats, all{"a", "c", "d"};
    for (const auto* id : {"e", "f"}) {
      const auto got = fintand.call(Verb::get, std::string("/code/_doc/") + id);
      EXPECT_EQ(got.status, there[id] ? Status::ok : Status::not_found) << fintand.name << " " << id;
      if (!there[id]) continue;
      cats.push_back(id);
      all.push_back(id);
      if (got.status == Status::ok) {
        EXPECT_EQ(got.body->at("_source").at("content"), boost::json::value(id[0] == 'e' ? "cat one" : "cat two")) << fintand.name;
      }
    }
    std::sort(all.begin(), all.end());
    EXPECT_EQ(fintand.ids_of(R"({"wildcard": {"content": "*cat*"}})"), cats) << fintand.name;
    EXPECT_EQ(fintand.ids_of(R"({"wildcard": {"content": "*fox*"}})"), (Ids{"a", "d"})) << fintand.name;
    EXPECT_EQ(fintand.ids_of(R"({"wildcard": {"content": "*dog*"}})"), (Ids{"a", "c"})) << fintand.name;
    EXPECT_EQ(fintand.ids_of(R"({"match_all": {}})"), all) << fintand.name;
    const auto a = fintand.call(Verb::get, "/code/_doc/a");
    ASSERT_EQ(a.status, Status::ok) << fintand.name;
    EXPECT_EQ(a.body->at("_source").at("content"), "int main() { fox(); dog(); }") << fintand.name;
    EXPECT_EQ(fintand.call(Verb::get, "/code/_doc/b").status, Status::not_found) << fintand.name;
  };
  for (auto* fintand : {&first, &second}) answers_the_same(*fintand);

  // n2 back, over its own directories: it answers the same, and the lease it held no longer stands.
  up.back(cluster, *nodes[2], 1);
  auto& returned = *up.fintands[2];
  EXPECT_FALSE(returned.owners.stands("code", n2_lease));
  answers_the_same(returned);
  for (auto* fintand : {&first, &second}) answers_the_same(*fintand);
  drained();  // and the copies owed it while it was away are paid
}

INSTANTIATE_TEST_SUITE_P(Nodes, ServerClusterRestart, testing::Values(std::size_t{3}, std::size_t{1}),
                         [](const testing::TestParamInfo<std::size_t>& each) { return std::to_string(each.param) + "Nodes"; });

}  // namespace
}  // namespace fintan::test

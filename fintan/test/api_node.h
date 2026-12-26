//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include "dannan/contract/time_source.h"
#include "fintan/index/indexes.h"
#include "fintan/test/fake_background.h"
#include "fintan/test/fake_owners.h"
#include "fintan/test/fake_shard_nodes.h"
#include "fintan/test/fake_standing.h"
#include "fintan/test/fake_store.h"
#include "server/api.h"
#include "server/document_store.h"
#include "server/index_mappings.h"
#include "server/mapping.h"
#include "server/owner_leases.h"
#include "server/plain_highlighter.h"
#include "server/roles.h"
#include "server/scatter.h"

// One node of fintand for the API's tests, wired as the root wires it over the fake store: its documents space (with
// the owners' leases and the kept mappings) and its indexes space; new ids are "id-1", "id-2" and so on. Nodes given the
// same peers send each other the writes that are the other's. Its large indexes' searches ask the nodes a test puts in
// shard_nodes, by a clock the test moves.
//
// What the API leaves for later runs at once, or when the test says, between its other requests.

namespace fintan::test {

struct SetWallClock final : dannan::contract::WallClock {
  std::uint64_t ms = 1'700'000'000'000;  // 2023-11-14 22:13:20 UTC
  std::uint64_t unix_ms() const noexcept override { return ms; }
};

struct ApiNode {
  ApiNode(FakeCluster& documents, FakeCluster& index_space, const std::string& id, server::ApiOptions options = {}, FakePeers* peers = nullptr,
          server::ScatterOptions scatter_options = {})
      : docs(documents, id),
        space(index_space, id),
        mappings(docs),
        roles(docs),
        leases(docs),
        store(
            docs, docs, docs,
            [this](std::string_view index, std::string_view source) { return server::read_source(source, mappings.get(index).value_or(server::Mapping{})); },
            [this](std::string_view index) { indexes.changed(index); }),
        indexes(space, space, leases, at_once, store),
        owners(documents, id, peers),
        scatter(indexes, shard_nodes, owners, time, scatter_options),
        api(
            indexes, store, mappings, roles, owners, scatter, standing, server::Highlighters{.engines = {{"plain", &plain}}, .fallback = "plain"},
            [this] { return "id-" + std::to_string(++ids); },
            [this](std::function<void()> job) {
              if (holding)
                held.push_back(std::move(job));
              else
                job();
            },
            wall, time, std::move(options)) {
    if (peers != nullptr)
      peers->nodes[id] = [this](const server::ApiRequest& request, std::function<void(server::ApiReply)> respond) { api.handle(request, std::move(respond)); };
  }

  FakeNode docs;
  FakeNode space;
  server::IndexMappings mappings;
  server::Roles roles;
  server::OwnerLeases leases;
  server::DocumentStore store;
  // Merges at once, between the API's requests.
  InlineBackground at_once;
  index::Indexes indexes;
  FakeOwners owners;
  SetTime time;
  FakeShardNodes shard_nodes{time};
  server::Scatter scatter;
  // Founded, unless the test says otherwise.
  FakeStanding standing;
  server::PlainHighlighter plain;
  int ids = 0;
  bool holding = false;  // what the API leaves for later is put in `held`, for the test to run; otherwise it runs at once
  std::deque<std::function<void()>> held;
  SetWallClock wall;
  server::Api api;
};

}  // namespace fintan::test

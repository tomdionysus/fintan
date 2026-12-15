//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "fintan/index/indexes.h"
#include "fintan/test/fake_store.h"
#include "server/api.h"
#include "server/document_store.h"
#include "server/index_mappings.h"
#include "server/mapping.h"
#include "server/owner_leases.h"
#include "server/plain_highlighter.h"
#include "server/roles.h"

// One node of fintand for the API's tests, wired as the root wires it over the fake store: its documents space (with
// the owners' leases and the kept mappings) and its indexes space; new ids are "id-1", "id-2" and so on.

namespace fintan::test {

struct ApiNode {
  ApiNode(FakeCluster& documents, FakeCluster& index_space, const std::string& id, server::ApiOptions options = {})
      : docs(documents, id),
        space(index_space, id),
        mappings(docs),
        roles(docs),
        leases(docs),
        store(
            docs, docs, docs,
            [this](std::string_view index, std::string_view source) { return server::read_source(source, mappings.get(index).value_or(server::Mapping{})); },
            [this](std::string_view index) { indexes.changed(index); }),
        indexes(space, space, leases, store),
        api(
            indexes, store, mappings, roles, server::Highlighters{.engines = {{"plain", &plain}}, .fallback = "plain"},
            [this] { return "id-" + std::to_string(++ids); }, std::move(options)) {}

  FakeNode docs;
  FakeNode space;
  server::IndexMappings mappings;
  server::Roles roles;
  server::OwnerLeases leases;
  server::DocumentStore store;
  index::Indexes indexes;
  server::PlainHighlighter plain;
  int ids = 0;
  server::Api api;
};

}  // namespace fintan::test

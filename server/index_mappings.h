//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "fintan/store/store.h"
#include "server/mapping.h"

// Each index's mapping, in Elasticsearch's words (server/mapping.h), kept in the documents space beside the index's
// documents: `{index}/mapping/{schema version, twenty digits}`, so the index's clear removes it. The owner writes it
// after Indexes::evolve, under the schema version that stands; the greatest version's is the mapping, so a stale
// owner's late write of an earlier one is passed over. One caller at a time, as the document store.

namespace fintan::server {

class IndexMappings {
 public:
  // `documents`: the server's register space, the document store's.
  explicit IndexMappings(store::Registers& documents) : _documents(documents) {}

  // The index's mapping, the greatest version's; none when none is kept. Read again only when its key or bytes
  // changed. Throws EsError (mapper_parsing_exception) for one not of its format, store::Unavailable.
  std::optional<Mapping> get(std::string_view index);

  // Keeps the mapping under the schema version, removing the earlier versions' keys in the same commit; on the index's
  // owner. Throws store::Unavailable.
  void put(std::string_view index, std::uint64_t version, const Mapping& mapping);

 private:
  struct Cached {
    std::string key;
    std::string bytes;
    Mapping mapping;
  };

  store::Registers& _documents;
  std::map<std::string, Cached, std::less<>> _cache;
};

}  // namespace fintan::server

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/index/shard.h"
#include "fintan/query/search.h"
#include "fintan/schema/schema.h"
#include "fintan/store/store.h"

// The indexes in one register space (design 4, "Many indexes"): each index a record at `/index/{name}` holding its
// schema's bytes (fintan/schema/codec.h), and its shards' manifests under `{name}/`. A record's key starts with '/', which
// no index name does, so no manifest key is ever a record's. Searches go through shard readers held within a bound,
// the least recently searched let go first, so a node serving ten thousand small indexes does not hold them all open.

namespace fintan::index {

// The prefix every index record's key shares.
inline constexpr std::string_view kRecordPrefix = "/index/";

// The longest index name, in bytes.
inline constexpr std::size_t kMaxIndexName = 255;

// Throws std::invalid_argument for a name Elasticsearch refuses: empty or past kMaxIndexName, "." or "..", starting
// with '-', '_' or '+', or holding an uppercase ASCII letter, a space, or any of \ / * ? " < > | , # :.
void check_index_name(std::string_view name);

struct IndexesBounds {
  std::size_t readers = 256;  // the most indexes held open for search at once; at least 1
};

// One caller at a time: the host serialises its calls. Each call reads this node's view of the space; a store that does
// not answer throws store::Unavailable, and a record or manifest that is not of its format throws segment::FormatError.
class Indexes {
 public:
  // Throws std::invalid_argument for a bound of 0 readers.
  Indexes(store::Objects& objects, store::Registers& registers, IndexesBounds bounds = {});

  // Creates the index with this schema, its record committed together with the removal of any register left under its
  // name; false, changing nothing, when this node already sees one. Throws std::invalid_argument for a name
  // check_index_name refuses.
  bool create(std::string_view name, const schema::Schema& schema);

  // Removes the index's record and every register under its name in one commit, so the collector frees its objects;
  // false when this node sees no such index. Throws as create does.
  bool drop(std::string_view name);

  // The indexes this node sees, by name.
  std::vector<std::string> list();

  // The index's schema; none when this node sees no such index.
  std::optional<schema::Schema> schema(std::string_view name);

  // Searches the index's standing manifest; none when this node sees no such index. An index dropped, or dropped and
  // created again, since its reader was opened is read afresh.
  std::optional<query::Results> search(std::string_view name, const query::Request& request);

  // The indexes held open for search.
  std::size_t open_readers() const { return _open.size(); }

 private:
  struct Open {
    std::string record;  // the record the reader was opened under
    ShardReader reader;
    std::list<std::string>::iterator recent;
  };

  // The record's bytes, read under a checked name; none for none.
  std::optional<std::string> record(std::string_view name);
  void close(std::string_view name);

  store::Objects& _objects;
  store::Registers& _registers;
  IndexesBounds _bounds;
  std::map<std::string, Open, std::less<>> _open;
  std::list<std::string> _recent;  // the open indexes' names, most recently searched first
};

}  // namespace fintan::index

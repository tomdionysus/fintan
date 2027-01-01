//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/index/manifest.h"

// The store's ports (design 4): what a shard's writer and readers take through their constructors. Dagda's adapter
// (fintan/store/dagda_store.h) is the real one; tests take fakes. Each call is synchronous, on the caller's thread, and
// bounded by the adapter's deadline: a store that cannot answer in time throws Unavailable, and nothing is known of
// what it did. A caller's mistake throws std::invalid_argument.

namespace fintan::store {

// The store did not answer, or not in time: the operation may or may not have happened.
class Unavailable : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// What became of one object of several put together: its id, or why it was not put.
struct Put {
  std::string id;
  std::exception_ptr failed;
};

// Immutable objects by content: segments and delete bitmaps. Callable from the host's background (index::Background)
// beside the library's caller: an adapter keeps no state between calls, or locks what it keeps.
class Objects {
 public:
  virtual ~Objects() = default;
  // Writes the bytes, at most max_bytes(), and returns their id: the same bytes have the same id. Durable once
  // returned (Dagda: replicated, on disk on a majority of its copies). An object no register names may be collected.
  virtual std::string put(std::string_view bytes) = 0;
  // Each of `objects` put, in their order, each answering for itself. One after another here; an adapter whose store
  // takes several at once puts them side by side.
  virtual std::vector<Put> put_many(const std::vector<std::string_view>& objects) {
    std::vector<Put> out(objects.size());
    for (std::size_t at = 0; at < objects.size(); ++at) {
      try {
        out[at].id = put(objects[at]);
      } catch (const std::exception&) {
        out[at].failed = std::current_exception();
      }
    }
    return out;
  }
  // The bytes of the object `id` names; none when the store holds no such object.
  virtual std::optional<std::string> get(std::string_view id) = 0;
  // Each of `ids` got, in their order, as get would answer it; throws as get does, for the first that would throw. One
  // after another here; an adapter whose store reads several at once reads them side by side.
  virtual std::vector<std::optional<std::string>> get_many(const std::vector<std::string_view>& ids) {
    std::vector<std::optional<std::string>> out;
    out.reserve(ids.size());
    for (const auto id : ids) out.push_back(get(id));
    return out;
  }
  virtual std::size_t max_bytes() const = 0;
};

// One write in a commit: a put naming the objects it keeps alive, or a remove.
struct RegisterOp {
  enum class Kind { put, remove };
  Kind kind = Kind::put;
  std::string key;
  std::string value;
  std::vector<std::string> refs;

  static RegisterOp put(std::string key, std::string value, std::vector<std::string> refs) {
    return {Kind::put, std::move(key), std::move(value), std::move(refs)};
  }
  static RegisterOp remove(std::string key) { return {Kind::remove, std::move(key), {}, {}}; }
};

// The host's register space: keys to values, merged across nodes by time, so a register that was removed can come
// back. Reads are of this node's view.
class Registers {
 public:
  virtual ~Registers() = default;
  // The ops, all or none.
  virtual void commit(std::vector<RegisterOp> ops) = 0;
  // The register's value; none when the key holds nothing live.
  virtual std::optional<std::string> read(std::string_view key) = 0;
  // Every live register under the prefix, in key order.
  virtual std::vector<std::pair<std::string, std::string>> list(std::string_view prefix) = 0;
  // Each of `prefixes` listed, in their order, all from one view of the space: an adapter that must bring its view up
  // to date before it reads does so once for them all. Each list on its own here.
  virtual std::vector<std::vector<std::pair<std::string, std::string>>> list_many(const std::vector<std::string>& prefixes) {
    std::vector<std::vector<std::pair<std::string, std::string>>> out;
    out.reserve(prefixes.size());
    for (const auto& prefix : prefixes) out.push_back(list(prefix));
    return out;
  }
  // Calls `notice`, on a thread of the store's, after this node's view of the space has moved; until unwatch(). The
  // notice says only that something may have changed.
  virtual std::size_t watch(std::function<void()> notice) = 0;
  virtual void unwatch(std::size_t token) = 0;
};

// What an acquire found: this node's lease, held or just taken; or, refused, the lease another node holds when the store
// could name it. Neither when it could not: the record not yet known here, or its holder gone and not yet replaced.
struct Acquired {
  std::optional<index::WriterLease> mine;
  std::optional<index::WriterLease> other;
};

// A writer's lease by name (design 4: `fintan/{index}/{shard}`), Dagda's or a host's own.
class Leases {
 public:
  virtual ~Leases() = default;
  // This node's lease when it holds it or has just taken it; otherwise none, and another's when the store names it.
  virtual Acquired acquire(std::string_view name) = 0;
  // Whether `mine` still stands against the record as this node holds it.
  virtual bool stands(std::string_view name, const index::WriterLease& mine) = 0;
  // Lets the lease go, when `mine` still stands; otherwise nothing.
  virtual void release(std::string_view name, const index::WriterLease& mine) = 0;
};

}  // namespace fintan::store

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/index/manifest.h"
#include "fintan/store/store.h"

// The store's ports in memory, for tests: one Cluster holding what every node sees at once, and a Node per member
// implementing the ports as that node. Faults to step: the next calls refused with Unavailable, and a commit that lands
// and then reports Unavailable. Leases follow Dagda's rules as a writer meets them: a free lease is taken at the next
// epoch, a held one is not, and take_over moves it to another node at epoch + 1. Single-threaded, as the tests are;
// watch notices are called within the commit that moved the view.

namespace fintan::test {

// A register as the fake holds it: its value and the objects it names.
struct FakeRegister {
  std::string value;
  std::vector<std::string> refs;
};

class FakeCluster {
 public:
  // The next `calls` calls of any node throw Unavailable, having done nothing.
  void refuse_next(std::size_t calls) { _refusals = calls; }
  // The next commit lands, then throws Unavailable.
  void lose_next_commit_reply() { _lose_reply = true; }

  // Moves the lease `name` to `holder` at epoch + 1, as Dagda's take_over or an absence window would.
  index::WriterLease take_over(std::string_view name, std::string holder) {
    auto& record = _leases[std::string(name)];
    record = index::WriterLease{std::move(holder), record.epoch + 1, ++_clock};
    _released.erase(std::string(name));
    return record;
  }

  // Who holds the lease; none when it is free.
  std::optional<std::string> holder(std::string_view name) const {
    const auto found = _leases.find(std::string(name));
    if (found == _leases.end()) return std::nullopt;
    const auto released = _released.find(std::string(name));
    if (released != _released.end() && released->second) return std::nullopt;
    return found->second.holder;
  }

  // Takes every object held now out of reach, as a store whose holders are away: get answers none for each, as Dagda
  // 0.8.6 does when it asks no member holding it, and a put of the same bytes writes them again under a new id.
  void hide_objects() {
    _hidden.merge(_objects);
    _objects.clear();
    _ids.clear();
  }
  // Brings back what hide_objects took, as holders returning.
  void bring_back_objects() {
    for (auto& [id, bytes] : _hidden) {
      _ids.try_emplace(bytes, id);
      _objects.try_emplace(id, std::move(bytes));
    }
    _hidden.clear();
  }

  std::size_t object_count() const { return _objects.size(); }
  std::size_t commits() const { return _commits; }
  // How many objects each put_many took.
  const std::vector<std::size_t>& put_batches() const { return _put_batches; }
  // The round trips reads have cost: a get or a list is one, and so is a get_many or a list_many, whatever it holds.
  struct Trips {
    std::size_t gets = 0;
    std::size_t lists = 0;
    bool operator==(const Trips&) const = default;
  };
  const Trips& trips() const { return _trips; }
  // Called inside each get and get_many, before it answers: a test's clock stepped while the store reads.
  void on_get(std::function<void()> hook) { _on_get = std::move(hook); }
  const std::map<std::string, FakeRegister>& registers() const { return _registers; }
  const std::map<std::string, std::string>& objects() const { return _objects; }
  // Holds a store another release wrote: each object under its own id, each register as it was. Later puts take ids
  // past every id held.
  void hold(const std::vector<std::pair<std::string, std::string>>& objects, const std::vector<std::pair<std::string, FakeRegister>>& registers) {
    for (const auto& [id, bytes] : objects) {
      _objects[id] = bytes;
      _ids[bytes] = id;
      _next_object += 1;
    }
    for (const auto& [key, held] : registers) _registers[key] = held;
  }
  // Each object `change` gives new bytes for takes them under its id, as a store holding what another version wrote.
  void rewrite(const std::function<std::optional<std::string>(std::string_view id, const std::string& bytes)>& change) {
    for (auto& [id, bytes] : _objects) {
      auto changed = change(id, bytes);
      if (!changed) continue;
      _ids.erase(bytes);
      bytes = std::move(*changed);
      _ids[bytes] = id;
    }
  }

 private:
  friend class FakeNode;

  void refuse() {
    if (_refusals == 0) return;
    --_refusals;
    throw store::Unavailable("fake store: refused");
  }

  std::map<std::string, std::string> _objects;  // id to bytes
  std::map<std::string, std::string> _ids;      // bytes to id
  std::map<std::string, std::string> _hidden;   // id to bytes, out of reach
  std::size_t _next_object = 1;
  std::map<std::string, FakeRegister> _registers;
  std::map<std::string, index::WriterLease> _leases;
  std::map<std::string, bool> _released;
  std::map<std::size_t, std::function<void()>> _watches;
  std::function<void()> _on_get;
  std::size_t _next_watch = 1;
  std::size_t _refusals = 0;
  bool _lose_reply = false;
  std::size_t _commits = 0;
  std::vector<std::size_t> _put_batches;
  Trips _trips;
  std::int64_t _clock = 1000;
};

class FakeNode : public store::Objects, public store::Registers, public store::Leases {
 public:
  FakeNode(FakeCluster& cluster, std::string id, std::size_t max_bytes = 1u << 24) : _cluster(cluster), _id(std::move(id)), _max_bytes(max_bytes) {}

  std::string put(std::string_view bytes) override {
    _cluster.refuse();
    if (bytes.size() > _max_bytes) throw std::invalid_argument("fake store: an object past max_bytes");
    const auto found = _cluster._ids.find(std::string(bytes));
    if (found != _cluster._ids.end()) return found->second;
    auto id = "obj-" + std::to_string(_cluster._next_object++);
    _cluster._ids.emplace(std::string(bytes), id);
    _cluster._objects.emplace(id, std::string(bytes));
    return id;
  }

  std::vector<store::Put> put_many(const std::vector<std::string_view>& objects) override {
    _cluster._put_batches.push_back(objects.size());
    return store::Objects::put_many(objects);
  }

  std::optional<std::string> get(std::string_view id) override {
    ++_cluster._trips.gets;
    if (_cluster._on_get) _cluster._on_get();
    return got(id);
  }

  std::vector<std::optional<std::string>> get_many(const std::vector<std::string_view>& ids) override {
    ++_cluster._trips.gets;
    if (_cluster._on_get) _cluster._on_get();
    std::vector<std::optional<std::string>> out;
    for (const auto id : ids) out.push_back(got(id));
    return out;
  }

  std::size_t max_bytes() const override { return _max_bytes; }

  void commit(std::vector<store::RegisterOp> ops) override {
    _cluster.refuse();
    for (const auto& op : ops)
      if (op.key.empty()) throw std::invalid_argument("fake store: an empty key");
    for (auto& op : ops) {
      if (op.kind == store::RegisterOp::Kind::put)
        _cluster._registers[op.key] = FakeRegister{std::move(op.value), std::move(op.refs)};
      else
        _cluster._registers.erase(op.key);
    }
    ++_cluster._commits;
    const auto watches = _cluster._watches;
    for (const auto& [token, notice] : watches) notice();
    if (_cluster._lose_reply) {
      _cluster._lose_reply = false;
      throw store::Unavailable("fake store: the reply was lost");
    }
  }

  std::optional<std::string> read(std::string_view key) override {
    _cluster.refuse();
    const auto found = _cluster._registers.find(std::string(key));
    if (found == _cluster._registers.end()) return std::nullopt;
    return found->second.value;
  }

  std::vector<std::pair<std::string, std::string>> list(std::string_view prefix) override {
    ++_cluster._trips.lists;
    return listed(prefix);
  }

  std::vector<std::vector<std::pair<std::string, std::string>>> list_many(const std::vector<std::string>& prefixes) override {
    ++_cluster._trips.lists;
    std::vector<std::vector<std::pair<std::string, std::string>>> out;
    for (const auto& prefix : prefixes) out.push_back(listed(prefix));
    return out;
  }

  std::size_t watch(std::function<void()> notice) override {
    const auto token = _cluster._next_watch++;
    _cluster._watches.emplace(token, std::move(notice));
    return token;
  }

  void unwatch(std::size_t token) override { _cluster._watches.erase(token); }

  store::Acquired acquire(std::string_view name) override {
    _cluster.refuse();
    const std::string key(name);
    const auto found = _cluster._leases.find(key);
    const bool free = found == _cluster._leases.end() || _cluster._released[key];
    if (!free) {
      if (found->second.holder == _id) return {found->second, std::nullopt};
      return {std::nullopt, found->second};
    }
    const std::uint64_t epoch = found == _cluster._leases.end() ? 1 : found->second.epoch + 1;
    _cluster._leases[key] = index::WriterLease{_id, epoch, ++_cluster._clock};
    _cluster._released[key] = false;
    return {_cluster._leases[key], std::nullopt};
  }

  bool stands(std::string_view name, const index::WriterLease& mine) override {
    _cluster.refuse();
    const std::string key(name);
    const auto found = _cluster._leases.find(key);
    return found != _cluster._leases.end() && !_cluster._released[key] && found->second == mine;
  }

  void release(std::string_view name, const index::WriterLease& mine) override {
    _cluster.refuse();
    if (stands(name, mine)) _cluster._released[std::string(name)] = true;
  }

  const std::string& id() const { return _id; }

 private:
  std::optional<std::string> got(std::string_view id) {
    _cluster.refuse();
    const auto found = _cluster._objects.find(std::string(id));
    if (found == _cluster._objects.end()) return std::nullopt;
    return found->second;
  }

  std::vector<std::pair<std::string, std::string>> listed(std::string_view prefix) {
    _cluster.refuse();
    std::vector<std::pair<std::string, std::string>> out;
    for (auto at = _cluster._registers.lower_bound(std::string(prefix)); at != _cluster._registers.end() && at->first.starts_with(prefix); ++at)
      out.emplace_back(at->first, at->second.value);
    return out;
  }

  FakeCluster& _cluster;
  std::string _id;
  std::size_t _max_bytes;
};

}  // namespace fintan::test

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dagda/context.h"
#include "dannan/contract/thread_safety.h"
#include "fintan/store/store.h"

// Dagda's adapter for the store's ports (fintan/store/store.h, design 4): each port over the node's dagda::Context, its
// blocking forms waited for on the caller's thread, which must not be one of the node's io threads. Each call is bounded
// by the deadline the adapter is made with; a call Dagda could not finish in it, or refused, throws store::Unavailable.
// Object ids are an object's SHA-256 as sixty-four lowercase hex digits; a lease's holder is the Dannan node id's bytes.

namespace fintan::store {

// Objects in the node's domain, written at `persisted`, named: on the disk that took them
// before a put returns; Dagda pays the copies owed afterwards.
class DagdaObjects final : public Objects {
 public:
  // `max_bytes`: the node's extent size (dagda::store::DistributedStoreOptions::extent_size), the largest object.
  // put_many's writes and get_many's reads complete on `executor`, which must run on another thread than their caller's.
  DagdaObjects(dagda::Context& dagda, std::chrono::milliseconds deadline, std::size_t max_bytes, boost::asio::any_io_executor executor);

  std::string put(std::string_view bytes) override;
  // At most kPutsAtOnce under way, each with the whole deadline from when it starts.
  std::vector<Put> put_many(const std::vector<std::string_view>& objects) override;
  static constexpr std::size_t kPutsAtOnce = 32;
  std::optional<std::string> get(std::string_view id) override;
  // At most kGetsAtOnce under way, each with the whole deadline from when it starts; the reads complete on `executor`.
  std::vector<std::optional<std::string>> get_many(const std::vector<std::string_view>& ids) override;
  static constexpr std::size_t kGetsAtOnce = 32;
  std::size_t max_bytes() const override { return _max_bytes; }

 private:
  void check_size(std::string_view bytes) const;

  dagda::Context& _dagda;
  std::chrono::milliseconds _deadline;
  std::size_t _max_bytes;
  boost::asio::any_io_executor _executor;
};

// One register space, opened on this node by whoever made the adapter (Context::Registers::open). Notices are posted to
// `executor`, which outlives the adapter; unwatch() is not called from inside a notice.
class DagdaRegisters final : public Registers {
 public:
  DagdaRegisters(dagda::Context& dagda, dagda::heads::SpaceId space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor);
  ~DagdaRegisters() override;
  DagdaRegisters(const DagdaRegisters&) = delete;
  DagdaRegisters& operator=(const DagdaRegisters&) = delete;

  void commit(std::vector<RegisterOp> ops) override;
  std::optional<std::string> read(std::string_view key) override;
  std::vector<std::pair<std::string, std::string>> list(std::string_view prefix) override;
  // The converged head read once, then each prefix listed from it.
  std::vector<std::vector<std::pair<std::string, std::string>>> list_many(const std::vector<std::string>& prefixes) override;
  std::size_t watch(std::function<void()> notice) override;
  void unwatch(std::size_t token) override;

 private:
  // Reads the space's converged head: Dagda reads registers at the head this node last decoded, which a peer's commit
  // arriving does not move, and which a space opened here and not yet read has none of. Whether it now has one.
  bool decode();
  // The prefix listed at the head last decoded.
  std::vector<std::pair<std::string, std::string>> listed(std::string_view prefix);

  // A watch's notice, which no posted call reaches once unwatch() has returned.
  struct Watch {
    dannan::contract::Mutex mutex;
    std::function<void()> notice DANNAN_GUARDED_BY(mutex);
  };

  dagda::Context& _dagda;
  dagda::heads::SpaceId _space;
  std::chrono::milliseconds _deadline;
  boost::asio::any_io_executor _executor;
  dannan::contract::Mutex _mutex;
  std::map<std::size_t, std::shared_ptr<Watch>> _watches DANNAN_GUARDED_BY(_mutex);
};

// Dagda's leases, every name in one scope (design 4: the scope "fintan", the name `fintan/{index}/{shard}`), each taken
// with its own absence window (Dagda's contract 6): a holder gone that long, once Dannan's roster has dropped it, may be
// taken from, so a lost writer's shard is not left for the node's window (ten minutes by default).
class DagdaLeases final : public Leases {
 public:
  DagdaLeases(dagda::Context& dagda, std::string scope, std::chrono::milliseconds deadline, std::chrono::milliseconds absence = std::chrono::seconds(30));

  Acquired acquire(std::string_view name) override;
  bool stands(std::string_view name, const index::WriterLease& mine) override;
  void release(std::string_view name, const index::WriterLease& mine) override;

 private:
  dagda::Context& _dagda;
  std::string _scope;
  std::chrono::milliseconds _deadline;
  std::chrono::milliseconds _absence;
};

// The conversions, for the tests: a Dagda lease as a writer's, and back (none for a holder that is no node id).
index::WriterLease to_writer_lease(const dagda::lease::Lease& lease);
std::optional<dagda::lease::Lease> to_dagda_lease(const index::WriterLease& lease);

}  // namespace fintan::store

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>

#include "dannan/contract/thread_safety.h"
#include "dannan/sched/worker_pool.h"
#include "fintan/index/background.h"

// The library's background over the node's worker pool (law 2): each piece of work is a speculative task, run at that
// class's turn and paced by the node's gate, so a merge takes all of an idle node and gives way to clients and the
// loader. A merge is one task and does not yet yield between blocks within it (law 2's "a merge yields between
// blocks"; owed, TODO/ACTIVE.md): it holds a pool thread, never the worker. An adapter, listed in the IoC check.
//
// The root makes it after the node and stops it before it lets the indexes and the objects go. stop() waits only for
// work under way: the pool may hold a queued task, cancelled, until a worker next wakes or the node stops, so a task
// holds the state it shares with this rather than this, and one that comes to run after stop() runs nothing.

namespace fintan::server {

class NodeBackground final : public index::Background {
 public:
  explicit NodeBackground(dannan::sched::WorkerPool& pool);
  // Stops, if not stopped.
  ~NodeBackground() override;
  NodeBackground(const NodeBackground&) = delete;
  NodeBackground& operator=(const NodeBackground&) = delete;

  // From the worker. False once stopping, or when the pool refuses it.
  bool run(std::function<void()> work) override;
  // Refuses what comes next, cancels what is queued, and waits for what runs. Never from a task. Twice does nothing.
  void stop();

 private:
  // What the tasks share with this, and outlive it holding.
  struct Shared {
    std::atomic_bool cancelled{false};
    dannan::contract::Mutex mutex;
    std::condition_variable settled;
    std::size_t running DANNAN_GUARDED_BY(mutex) = 0;
    bool stopping DANNAN_GUARDED_BY(mutex) = false;
  };

  dannan::sched::WorkerPool& _pool;
  std::shared_ptr<Shared> _shared;
};

}  // namespace fintan::server

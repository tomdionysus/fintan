//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/node_background.h"

#include <utility>

namespace fintan::server {

using dannan::contract::Lock;

NodeBackground::NodeBackground(dannan::sched::WorkerPool& pool) : _pool(pool), _shared(std::make_shared<Shared>()) {}

NodeBackground::~NodeBackground() { stop(); }

bool NodeBackground::run(std::function<void()> work) {
  {
    Lock lock(_shared->mutex);
    if (_shared->stopping) return false;
  }
  const dannan::sched::WorkContext context(dannan::sched::FrameType::speculative, {}, &_shared->cancelled, "fintan/merge");
  auto task = [shared = _shared, work = std::move(work)](dannan::sched::WorkerPool::Turn&) {
    {
      Lock lock(shared->mutex);
      if (shared->stopping) return;
      ++shared->running;
    }
    // Under way until it leaves, by return or by a throw the pool records as a fault.
    struct Flight {
      Shared& shared;
      ~Flight() {
        Lock lock(shared.mutex);
        --shared.running;
        // Told while held, so stop() cannot return before the notice is done.
        shared.settled.notify_all();
      }
    } flight{*shared};
    work();
  };
  return _pool.submit(context, std::move(task)).accepted;
}

void NodeBackground::stop() {
  _shared->cancelled.store(true, std::memory_order_relaxed);
  Lock lock(_shared->mutex);
  _shared->stopping = true;
  while (_shared->running > 0) _shared->settled.wait(lock.native());
}

}  // namespace fintan::server

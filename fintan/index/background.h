//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <functional>

// Where a shard's background work runs (law 2): a merge's reading, merging and writing, off the thread that calls the
// library, so that a client's request never waits behind it. Only the commit comes back to the caller, at a later tick.
// The host's adapter runs the work at the background class of its scheduler (fintand: Dannan's node pool, speculative,
// paced by the node's gate); a host with no other thread may run it at once, within run(), and its merges then hold
// its calls as they did before.

namespace fintan::index {

class Background {
 public:
  virtual ~Background() = default;
  // Runs `work` once, on another thread or at once; never waits for it to end when it runs elsewhere. The work touches
  // only the store's objects (store::Objects, callable from it beside the library's caller) and state of its own, and
  // catches what it throws. False when the host refuses it (its queue is full): it never runs, and the library asks
  // again later. Work taken and then dropped unrun is only ever the host's stopping.
  virtual bool run(std::function<void()> work) = 0;
};

}  // namespace fintan::index

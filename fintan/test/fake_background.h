//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <utility>

#include "fintan/index/background.h"

// The background for tests, on the caller's thread as the fake store is: one that runs each job at once, within run(),
// and one that holds them until the test runs them, as a pool that has not yet reached them would.

namespace fintan::test {

class InlineBackground final : public index::Background {
 public:
  bool run(std::function<void()> work) override {
    work();
    return true;
  }
};

class HeldBackground final : public index::Background {
 public:
  bool run(std::function<void()> work) override {
    if (_refusing) return false;
    _held.push_back(std::move(work));
    return true;
  }
  // Refuses what comes next, as a full queue does, until told otherwise.
  void refuse(bool refusing) { _refusing = refusing; }

  std::size_t held() const { return _held.size(); }
  // Runs what is held, and what that holds in turn; how many ran.
  std::size_t run_all() {
    std::size_t ran = 0;
    while (!_held.empty()) {
      auto work = std::move(_held.front());
      _held.pop_front();
      work();
      ++ran;
    }
    return ran;
  }
  // Lets go of what is held unrun, as a stopping host does.
  void drop_all() { _held.clear(); }

 private:
  std::deque<std::function<void()>> _held;
  bool _refusing = false;
};

}  // namespace fintan::test

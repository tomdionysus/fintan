//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <exception>

namespace fintan::store {

// How a run of calls went: how many were started, and the failure of the first of them by position, if any failed.
struct AtOnceEnd {
  std::size_t started = 0;
  std::exception_ptr first;
};

// Runs calls 0 to count - 1 with at most `window` under way: start(at) begins call at, finish(at) waits for it, and each
// gives its failure or none. Every call started is finished, in order. With `stop`, once a failure is seen nothing more
// is started: what is under way is finished, and the run ends. As every call before a failing one was started, `first` is
// then the failure of the first call that would fail. Without it every call is made, each with its own answer.
template <typename Start, typename Finish>
AtOnceEnd at_once(std::size_t count, std::size_t window, bool stop, Start start, Finish finish) {
  AtOnceEnd end;
  std::size_t first_at = count;
  std::size_t finished = 0;
  const auto seen = [&](std::size_t at, std::exception_ptr failure) {
    if (failure && at < first_at) {
      first_at = at;
      end.first = std::move(failure);
    }
  };
  while (end.started < count && !(stop && end.first)) {
    if (end.started - finished >= window) {
      seen(finished, finish(finished));
      ++finished;
      continue;
    }
    seen(end.started, start(end.started));
    ++end.started;
  }
  for (; finished < end.started; ++finished) seen(finished, finish(finished));
  return end;
}

}  // namespace fintan::store

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstddef>
#include <exception>
#include <set>
#include <stdexcept>
#include <string>

#include "fintan/store/at_once.h"

// The run that get_many and put_many share, by count: what is started, what is finished, and which failure is given.

namespace {

using fintan::store::at_once;

constexpr std::size_t kWindow = 32;
constexpr std::size_t kCalls = 2 * kWindow + 7;  // more than two windows

// Calls that fail where `fails_at_start` and `fails_at_finish` say, each failure naming its call; counted.
struct Calls {
  std::set<std::size_t> fails_at_start, fails_at_finish;
  std::size_t started = 0, finished = 0, unfinished = 0;

  std::exception_ptr failure(std::size_t at) { return std::make_exception_ptr(std::runtime_error(std::to_string(at))); }
  auto start() {
    return [this](std::size_t at) -> std::exception_ptr {
      ++started;
      ++unfinished;
      EXPECT_LE(unfinished, kWindow) << "past the window at " << at;
      return fails_at_start.contains(at) ? failure(at) : nullptr;
    };
  }
  auto finish() {
    return [this](std::size_t at) -> std::exception_ptr {
      ++finished;
      --unfinished;
      return fails_at_finish.contains(at) ? failure(at) : nullptr;
    };
  }
};

std::string what(const std::exception_ptr& failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& e) {
    return e.what();
  }
}

TEST(StoreAtOnce, MakesEveryCallWithAtMostAWindowUnderWay) {
  Calls calls;
  const auto end = at_once(kCalls, kWindow, true, calls.start(), calls.finish());
  EXPECT_EQ(end.started, kCalls);
  EXPECT_EQ(calls.finished, kCalls);
  EXPECT_FALSE(end.first);
}

// A page whose first read never answers costs one deadline, not one for each window: nothing is started after the
// failure is seen, what was under way is finished, and the failure given is the first's.
TEST(StoreAtOnce, StopsStartingOnceACallHasFailed) {
  Calls calls;
  calls.fails_at_finish = {0};
  const auto end = at_once(kCalls, kWindow, true, calls.start(), calls.finish());
  EXPECT_EQ(end.started, kWindow);
  EXPECT_EQ(calls.finished, kWindow);
  EXPECT_EQ(what(end.first), "0");
}

// A call that fails as it starts stops the run too, but a call before it that fails later is the one given.
TEST(StoreAtOnce, GivesTheFailureOfTheFirstCallByPosition) {
  Calls calls;
  calls.fails_at_start = {kWindow + 3};
  calls.fails_at_finish = {10, kWindow + 1};
  const auto end = at_once(kCalls, kWindow, true, calls.start(), calls.finish());
  EXPECT_EQ(end.started, kWindow + 4);
  EXPECT_EQ(calls.finished, kWindow + 4);
  EXPECT_EQ(what(end.first), "10");
}

// Without stop, as put_many runs, every call is made: each is its own edit's answer.
TEST(StoreAtOnce, WithoutStopMakesEveryCall) {
  Calls calls;
  calls.fails_at_finish = {0, 40};
  const auto end = at_once(kCalls, kWindow, false, calls.start(), calls.finish());
  EXPECT_EQ(end.started, kCalls);
  EXPECT_EQ(calls.finished, kCalls);
  EXPECT_EQ(what(end.first), "0");
}

}  // namespace

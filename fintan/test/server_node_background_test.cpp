//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The library's background over a node's worker pool (server/node_background.h): work runs on the pool, off the
// caller's thread; a stop waits for work under way and for nothing queued; work that comes to run after the stop runs
// nothing, even once the background is gone; work that throws is no longer under way; and a pool that refuses work is
// answered false.

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

#include "dannan/sched/class_gate.h"
#include "dannan/sched/worker_pool.h"
#include "server/node_background.h"

namespace fintan::server {
namespace {

constexpr std::chrono::seconds kLong{10};

TEST(ServerNodeBackground, WorkRunsOnThePoolOffTheCallersThread) {
  dannan::sched::ClassGates gates;
  dannan::sched::WorkerPool pool(dannan::sched::WorkerPoolConfig{}, gates);
  pool.start();
  NodeBackground background(pool);
  std::promise<std::thread::id> ran;
  EXPECT_TRUE(background.run([&] { ran.set_value(std::this_thread::get_id()); }));
  auto where = ran.get_future();
  ASSERT_EQ(where.wait_for(kLong), std::future_status::ready);
  EXPECT_NE(where.get(), std::this_thread::get_id());
  background.stop();
  pool.stop();
}

TEST(ServerNodeBackground, AStopWaitsForWorkUnderWayAndRefusesWhatComesAfter) {
  dannan::sched::ClassGates gates;
  dannan::sched::WorkerPool pool(dannan::sched::WorkerPoolConfig{}, gates);
  pool.start();
  NodeBackground background(pool);
  std::promise<void> entered;
  std::promise<void> leave;
  bool finished = false;
  ASSERT_TRUE(background.run([&, released = leave.get_future().share()] {
    entered.set_value();
    released.wait_for(kLong);
    finished = true;
  }));
  ASSERT_EQ(entered.get_future().wait_for(kLong), std::future_status::ready);
  auto stopped = std::async(std::launch::async, [&] { background.stop(); });
  EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  leave.set_value();
  ASSERT_EQ(stopped.wait_for(kLong), std::future_status::ready);
  EXPECT_TRUE(finished);

  bool ran = false;
  EXPECT_FALSE(background.run([&] { ran = true; }));
  background.stop();  // twice does nothing
  pool.stop();
  EXPECT_FALSE(ran);
}

// Work must not throw (index/background.h), but nothing makes it keep that: work that throws anyway is no longer under
// way, and a stop does not wait on it. The pool records the fault.
TEST(ServerNodeBackground, WorkThatThrowsIsNoLongerUnderWay) {
  dannan::sched::ClassGates gates;
  dannan::sched::WorkerPool pool(dannan::sched::WorkerPoolConfig{}, gates);
  pool.start();
  NodeBackground background(pool);
  std::promise<void> entered;
  ASSERT_TRUE(background.run([&] {
    entered.set_value();
    throw std::runtime_error("against the port's contract");
  }));
  ASSERT_EQ(entered.get_future().wait_for(kLong), std::future_status::ready);
  auto stopped = std::async(std::launch::async, [&] { background.stop(); });
  EXPECT_EQ(stopped.wait_for(kLong), std::future_status::ready);
  pool.stop();
}

TEST(ServerNodeBackground, WorkStillQueuedAtTheStopNeverRunsEvenOnceTheBackgroundIsGone) {
  dannan::sched::ClassGates gates;
  dannan::sched::WorkerPool pool(dannan::sched::WorkerPoolConfig{}, gates);  // not started: what is submitted waits
  bool ran = false;
  {
    NodeBackground background(pool);
    ASSERT_TRUE(background.run([&] { ran = true; }));
    background.stop();  // returns: nothing is under way
  }
  pool.start();  // the task comes to its turn after the background has gone
  pool.stop();
  EXPECT_FALSE(ran);
}

TEST(ServerNodeBackground, APoolThatRefusesIsAnsweredFalse) {
  dannan::sched::WorkerPoolConfig config;
  config.queue_bound = {1, 1, 1, 1};
  dannan::sched::ClassGates gates;
  dannan::sched::WorkerPool pool(config, gates);  // not started: the first task fills the queue
  NodeBackground background(pool);
  EXPECT_TRUE(background.run([] {}));
  EXPECT_FALSE(background.run([] {}));
  background.stop();
  pool.stop();
}

}  // namespace
}  // namespace fintan::server

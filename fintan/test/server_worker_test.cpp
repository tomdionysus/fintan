//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The worker (server/worker.h): jobs run in order on one thread that is not the caller's, and a stop waits for the one
// under way and lets go of the rest, so nothing a job holds outlives the stop.

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include "server/worker.h"

namespace fintan::server {
namespace {

constexpr std::chrono::seconds kLong{10};

TEST(ServerWorker, JobsRunInOrderOnOneThreadOfItsOwn) {
  Worker worker;
  std::vector<int> order;
  std::vector<std::thread::id> threads;
  std::promise<void> last;
  const auto job = [&](int number) {
    return [&, number] {
      order.push_back(number);
      threads.push_back(std::this_thread::get_id());
      if (number == 3) last.set_value();
    };
  };
  worker.post(job(1));  // before the start: kept for it
  worker.start();
  worker.post(job(2));
  worker.post(job(3));
  ASSERT_EQ(last.get_future().wait_for(kLong), std::future_status::ready);
  worker.stop();
  EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
  EXPECT_NE(threads[0], std::this_thread::get_id());
  EXPECT_EQ(threads[0], threads[1]);
  EXPECT_EQ(threads[0], threads[2]);
}

TEST(ServerWorker, AStopWaitsForTheJobUnderWayAndLetsGoOfTheRest) {
  Worker worker;
  std::promise<void> entered;
  std::promise<void> leave;
  bool finished = false;
  bool ran = false;
  auto held = std::make_shared<int>(1);
  const std::weak_ptr<int> watch = held;
  worker.start();
  worker.post([&, released = leave.get_future().share()] {
    entered.set_value();
    released.wait_for(kLong);
    finished = true;
  });
  worker.post([&ran, held = std::move(held)] { ran = true; });
  ASSERT_EQ(entered.get_future().wait_for(kLong), std::future_status::ready);
  auto stopped = std::async(std::launch::async, [&] { worker.stop(); });
  EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  leave.set_value();
  ASSERT_EQ(stopped.wait_for(kLong), std::future_status::ready);
  EXPECT_TRUE(finished);
  EXPECT_FALSE(ran);
  EXPECT_TRUE(watch.expired());
}

TEST(ServerWorker, AJobPostedAfterTheStopIsLetGoOfAtOnce) {
  Worker worker;
  worker.start();
  worker.stop();
  worker.stop();
  bool ran = false;
  auto held = std::make_shared<int>(1);
  const std::weak_ptr<int> watch = held;
  worker.post([&ran, held = std::move(held)] { ran = true; });
  EXPECT_TRUE(watch.expired());
  EXPECT_FALSE(ran);
}

TEST(ServerWorker, OneNeverStartedStillLetsGo) {
  auto held = std::make_shared<int>(1);
  const std::weak_ptr<int> watch = held;
  Worker worker;
  worker.post([held = std::move(held)] {});
  worker.stop();
  EXPECT_TRUE(watch.expired());
}

}  // namespace
}  // namespace fintan::server

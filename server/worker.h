//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <deque>
#include <functional>
#include <thread>

#include "dannan/contract/thread_safety.h"

// fintand's one thread for the library: every call to the indexes, the document store and the API runs on it, one at a
// time. An adapter, listed in the IoC check.
//
// A job holds what it will answer, an HTTP exchange on another context. So stop() runs no job still queued, but lets go
// of each before it returns, while that context is there to be told; and a job posted later is let go of at once.

namespace fintan::server {

class Worker {
 public:
  Worker();
  // Stops, if not stopped.
  ~Worker();
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;

  // For timers and the store's notices. What is posted here itself is never run once stopped, and is let go of only with
  // the worker, so it may hold nothing of another context's.
  boost::asio::io_context::executor_type executor() { return _context.get_executor(); }

  // Runs what is queued, and what comes, on its own thread. Once.
  void start();
  // From any thread; jobs run in the order posted.
  void post(std::function<void()> job);
  // Waits for the job under way, then lets go of the rest unrun. Never from a job. Twice does nothing.
  void stop();

 private:
  void run_next();

  boost::asio::io_context _context{1};
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _keep;
  std::thread _thread;
  dannan::contract::Mutex _mutex;
  std::deque<std::function<void()>> _jobs DANNAN_GUARDED_BY(_mutex);
  bool _stopping DANNAN_GUARDED_BY(_mutex) = false;
};

}  // namespace fintan::server

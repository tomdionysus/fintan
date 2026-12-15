//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/worker.h"

#include <boost/asio/post.hpp>
#include <utility>

namespace fintan::server {

using dannan::contract::Lock;

Worker::Worker() : _keep(_context.get_executor()) {}

Worker::~Worker() { stop(); }

void Worker::start() {
  _thread = std::thread([this] { _context.run(); });
}

void Worker::post(std::function<void()> job) {
  {
    Lock lock(_mutex);
    // The job goes with the caller's argument, after the lock.
    if (_stopping) return;
    _jobs.push_back(std::move(job));
  }
  boost::asio::post(_context, [this] { run_next(); });
}

void Worker::run_next() {
  std::function<void()> job;
  {
    Lock lock(_mutex);
    if (_stopping || _jobs.empty()) return;
    job = std::move(_jobs.front());
    _jobs.pop_front();
  }
  job();
}

void Worker::stop() {
  std::deque<std::function<void()>> left;
  {
    Lock lock(_mutex);
    _stopping = true;
    left.swap(_jobs);
  }
  _context.stop();
  if (_thread.joinable()) _thread.join();
}

}  // namespace fintan::server

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"
#include "fintand/plugin/authenticator.h"
#include "server/authenticator.h"

// The authenticator port over a plugin's C table (design 9.2). It keeps the port's promise whatever the plugin does:
// each request is answered once, on the executor, within the deadline (unavailable when the plugin is late or silent), an
// answer that cannot be read is unavailable, and nothing is called in the plugin once its stop() has begun.
//
// It is handed the plugin's entry and calls no loader (server/plugin_library.h does). start() once, then requests from
// any thread, then stop(), before the library is closed. stop() waits for the calls into the plugin under way, so it is
// never called from inside one.

namespace fintan::server {

class PluginAuthenticator final : public Authenticator {
 public:
  // What the plugin's host is made of; the clocks outlive this.
  struct Host {
    const dannan::contract::TimeSource& time;
    const dannan::contract::WallClock& wall;
    // Where answers are given and deadlines kept.
    boost::asio::any_io_executor executor;
    dannan::status::ScopedLogger log;
    // Each request's.
    std::chrono::milliseconds deadline;
  };

  // The settings are the plugin's own, as YAML text.
  PluginAuthenticator(fintand_authenticator_plugin_entry entry, std::string settings, Host host);
  // Stops the plugin if stop() was not called.
  ~PluginAuthenticator() override;
  PluginAuthenticator(const PluginAuthenticator&) = delete;
  PluginAuthenticator& operator=(const PluginAuthenticator&) = delete;

  // Calls the entry and checks its table. Answers why the plugin cannot be used, or empty; not started, every request is
  // unavailable.
  std::string start();
  // Stops the plugin and answers every open request unavailable. Twice does nothing.
  void stop();

  void authenticate(const Credentials& credentials, std::function<void(Identity)> done) override;

 private:
  class Core;
  // Shared, as a deadline's task may still be queued when this goes.
  const std::shared_ptr<Core> _core;
};

}  // namespace fintan::server

//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>

#include "fintand/plugin/authenticator.h"

// The authenticator plugin's loader: the one place that opens a shared library, finds the plugin's entry and closes it
// again. An adapter, listed in the IoC check. Open it, hand entry() to a PluginAuthenticator, stop that, then close this
// (or let it go): closed first, the plugin's code would be unmapped under its calls.

namespace fintan::server {

class PluginLibrary {
 public:
  explicit PluginLibrary(std::string path);
  ~PluginLibrary();
  PluginLibrary(const PluginLibrary&) = delete;
  PluginLibrary& operator=(const PluginLibrary&) = delete;

  // Opens the library, resolving every symbol now, and finds the entry. Answers why it could not, or empty.
  std::string open();
  // Null unless open.
  fintand_authenticator_plugin_entry entry() const { return _entry; }
  // Twice does nothing.
  void close();

 private:
  const std::string _path;
  void* _handle = nullptr;
  fintand_authenticator_plugin_entry _entry = nullptr;
};

}  // namespace fintan::server

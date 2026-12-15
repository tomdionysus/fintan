//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/plugin_library.h"

#include <dlfcn.h>

#include <utility>

namespace fintan::server {

namespace {

std::string loader_error() {
  const char* said = dlerror();
  return said != nullptr ? said : "the loader did not say why";
}

}  // namespace

PluginLibrary::PluginLibrary(std::string path) : _path(std::move(path)) {}

PluginLibrary::~PluginLibrary() { close(); }

std::string PluginLibrary::open() {
  if (_handle != nullptr) return "the authenticator plugin " + _path + " is already open";
  // Every symbol now, so a plugin linked against something missing fails here and not at its first call; its own symbols
  // kept to itself.
  _handle = dlopen(_path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (_handle == nullptr) return "the authenticator plugin " + _path + " could not be loaded: " + loader_error();
  void* found = dlsym(_handle, FINTAND_AUTHENTICATOR_PLUGIN_ENTRY);
  if (found == nullptr) {
    auto why = "the authenticator plugin " + _path + " has no " FINTAND_AUTHENTICATOR_PLUGIN_ENTRY ": " + loader_error();
    close();
    return why;
  }
  _entry = reinterpret_cast<fintand_authenticator_plugin_entry>(found);
  return {};
}

void PluginLibrary::close() {
  _entry = nullptr;
  if (_handle != nullptr) dlclose(std::exchange(_handle, nullptr));
}

}  // namespace fintan::server

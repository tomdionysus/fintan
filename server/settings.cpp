//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/settings.h"

#include <cctype>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "dagda/domain/storage_key.h"
#include "dannan/supervise/node_program.h"

namespace fintan::server {

namespace config = dannan::config;
using Kind = config::Setting::Kind;

namespace {

// The flag and the variable made from the key, by Dannan's docs/config.md rule.
config::Setting setting(std::string key, Kind kind, std::string what) {
  std::string flag = "--";
  std::string variable = std::string(settings_prefix) + "_";
  for (const char c : key) {
    flag += (c == '.' || c == '_') ? '-' : c;
    variable += (c == '.' || c == '-') ? '_' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return {std::move(key), kind, std::move(flag), std::move(variable), std::move(what)};
}

}  // namespace

void add_settings(config::Reader& reader) {
  for (auto s : {
           setting("storage.data.path", Kind::value, "the store's DATA directory, where segments and documents' sources live"),
           setting("storage.data.limit", Kind::value, "the most bytes the DATA directory holds"),
           setting("storage.data.reserve_free", Kind::value, "free bytes the DATA directory's filesystem keeps"),
           setting("index.tick_ms", Kind::value, "how often the indexes are pulled, flushed, merged and split, 10 to 10000; default 200"),
           setting("store.deadline_ms", Kind::value, "the bound on each call to the store, 100 to 600000; default 10000"),
           setting("http.host", Kind::value, "the address the Elasticsearch API listens on over HTTP, loopback only; default 127.0.0.1"),
           setting("http.port", Kind::value, "the port the Elasticsearch API listens on over HTTP, 0 for any; default 9200"),
       })
    reader.settings.push_back(std::move(s));
}

config::Reader program_reader(const config::Environment& environment) {
  config::Reader reader;
  dannan::supervise::add_program_settings(reader, std::string(settings_prefix));
  add_settings(reader);
  reader.config_variable = std::string(settings_prefix) + "_CONFIG";
  reader.default_path = default_config;
  reader.environment = &environment;
  return reader;
}

void require_node(const config::Settings& settings, const dannan::NodeConfig& node) {
  if (node.state_path.empty()) throw config::ConfigError("cluster.state is required: the node's state directory");
  if (!settings.find("cluster.key")) throw config::ConfigError("cluster.key is required: the store's key is derived from it");
}

ServerSettings server_settings(const config::Settings& settings) {
  ServerSettings out;
  if (const auto tick = settings.number("index.tick_ms", 10, 10000)) out.tick = std::chrono::milliseconds(*tick);
  if (const auto deadline = settings.number("store.deadline_ms", 100, 600000)) out.deadline = std::chrono::milliseconds(*deadline);
  if (auto host = settings.text("http.host")) out.http_host = std::move(*host);
  if (out.http_host != "127.0.0.1" && out.http_host != "::1" && out.http_host != "localhost")
    throw config::ConfigError("http.host is a loopback address (127.0.0.1, ::1 or localhost), not \"" + out.http_host +
                              "\": plain HTTP is served to this machine only");
  if (const auto port = settings.number("http.port", 0, 65535)) out.http_port = static_cast<std::uint16_t>(*port);
  return out;
}

dagda::NodeOptions store_options(const config::Settings& settings, const dannan::NodeConfig& node) {
  require_node(settings, node);
  dagda::NodeOptions out;
  out.state = node.state_path / "dagda";
  out.key = std::make_shared<const dagda::domain::StorageKey>(dagda::domain::StorageKey::derive_v1(node.key));
  out.heads = true;
  constexpr std::int64_t most = std::numeric_limits<std::int64_t>::max();
  const auto path = settings.path_of("storage.data.path");
  const auto limit = settings.number("storage.data.limit", 1, most);
  const auto reserve = settings.number("storage.data.reserve_free", 0, most);
  if (!path) throw config::ConfigError("storage.data.path is required: segments and sources live in the store's DATA directory");
  if (!limit) throw config::ConfigError("storage.data.limit is required with storage.data.path");
  out.pool.backends.push_back({*path, static_cast<std::uint64_t>(*limit), static_cast<std::uint64_t>(reserve.value_or(0))});
  return out;
}

}  // namespace fintan::server

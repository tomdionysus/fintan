//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/settings.h"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "dagda/domain/storage_key.h"
#include "dannan/supervise/node_program.h"

namespace fintan::server {

namespace config = dannan::config;
using Kind = config::Setting::Kind;

namespace {

std::set<std::string> names(const config::Settings& settings, const std::string& key) {
  const auto given = settings.list(key);
  std::set<std::string> out(given.begin(), given.end());
  if (out.count("") != 0) throw config::ConfigError(key + " holds an empty name");
  return out;
}

// None without a plugin: then nothing else of auth.* may be given, so nobody thinks callers are checked when they are not.
std::optional<AuthenticationSettings> authentication_settings(const config::Settings& settings) {
  const auto own = settings.node("auth.plugin.settings");
  const auto path = settings.path_of("auth.plugin.path");
  if (!path) {
    for (const auto* key : {"auth.deadline_ms", "auth.administrators.scopes", "auth.administrators.groups"}) {
      if (settings.find(key) != nullptr) throw config::ConfigError(std::string(key) + " does nothing without auth.plugin.path");
    }
    if (own) throw config::ConfigError("auth.plugin.settings does nothing without auth.plugin.path");
    return std::nullopt;
  }
  // A bare name would be looked for along the loader's own path, wherever that leads.
  if (path->front() != '/') throw config::ConfigError("auth.plugin.path is an absolute path, not \"" + *path + "\"");
  AuthenticationSettings out;
  out.plugin = *path;
  if (own) {
    if (!own.IsMap()) throw config::ConfigError("auth.plugin.settings is a map");
    out.plugin_settings = YAML::Dump(own);
  }
  if (const auto deadline = settings.number("auth.deadline_ms", 100, 20000)) out.deadline = std::chrono::milliseconds(*deadline);
  out.administrators = {.scopes = names(settings, "auth.administrators.scopes"), .groups = names(settings, "auth.administrators.groups")};
  return out;
}

// The flag and the variable made from the key, by Dannan's docs/config.md rule.
config::Setting setting(std::string key, Kind kind, std::string what) {
  if (kind == Kind::node) return {std::move(key), kind, {}, {}, std::move(what)};  // from the files alone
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
           setting("storage.copies", Kind::value, "the nodes that keep each object and each register space, 1 to 16; default 3"),
           setting("index.tick_ms", Kind::value, "how often the indexes are pulled, flushed, merged and split, 10 to 10000; default 200"),
           setting("store.deadline_ms", Kind::value, "the bound on each call to the store, 100 to 600000; default 10000"),
           setting("search.scatter_documents", Kind::value,
                   "the documents from which an index of several shards is searched over the nodes, 1 to 1000000000000; default 1000000"),
           setting("http.body_limit", Kind::value, "the most bytes a request's body brings, 1024 to 2147483647; default 104857600"),
           setting("mget.answer_bytes.caller", Kind::value, "the bytes of _mget answers being built held per caller; default 134217728"),
           setting("mget.answer_bytes.index", Kind::value, "the bytes of _mget answers being built held per index; default 268435456"),
           setting("mget.answer_bytes.node", Kind::value, "the bytes of _mget answers being built held over the node; default 536870912"),
           setting("search.answer_bytes.caller", Kind::value, "the bytes of search answers being built held per caller; default 134217728"),
           setting("search.answer_bytes.index", Kind::value, "the bytes of search answers being built held per index; default 268435456"),
           setting("search.answer_bytes.node", Kind::value, "the bytes of search answers being built held over the node; default 536870912"),
           setting("auth.plugin.path", Kind::value, "the authenticator plugin's shared library, an absolute path"),
           setting("auth.plugin.settings", Kind::node, "the authenticator plugin's own settings, a map"),
           setting("auth.deadline_ms", Kind::value, "how long the authenticator plugin has to answer, 100 to 20000; default 10000"),
           setting("auth.administrators.scopes", Kind::list, "the scopes whose holders may do everything, the roles included"),
           setting("auth.administrators.groups", Kind::list, "the groups whose members may do everything, the roles included"),
           setting("auth.local_token", Kind::value,
                   "whether callers on loopback authenticate with the token kept in <cluster.state>/local-token, true or false; default false"),
       })
    reader.settings.push_back(std::move(s));
  dannan::supervise::add_listener_settings(reader, std::string(settings_prefix), "http", http_default_port);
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

namespace {

// storage.copies: the copies of each object, R. The store places that many; health counts the members that host them.
std::size_t copies_of(const config::Settings& settings) { return static_cast<std::size_t>(settings.number("storage.copies", 1, 16).value_or(3)); }

}  // namespace

ServerSettings server_settings(const config::Settings& settings) {
  ServerSettings out;
  out.api.copies = copies_of(settings);
  if (const auto tick = settings.number("index.tick_ms", 10, 10000)) out.tick = std::chrono::milliseconds(*tick);
  if (const auto deadline = settings.number("store.deadline_ms", 100, 600000)) out.deadline = std::chrono::milliseconds(*deadline);
  if (const auto documents = settings.number("search.scatter_documents", 1, 1000000000000)) out.scatter.documents = static_cast<std::uint64_t>(*documents);
  if (const auto body = settings.number("http.body_limit", 1024, 2147483647)) out.api.document_bytes = static_cast<std::uint64_t>(*body);
  const auto one = out.api.document_bytes + kAnswerFrame;
  for (auto [key, bound] : {std::pair<const char*, std::uint64_t*>{"mget.answer_bytes.caller", &out.api.answer_bytes_caller},
                            {"mget.answer_bytes.index", &out.api.answer_bytes_index},
                            {"mget.answer_bytes.node", &out.api.answer_bytes_node},
                            {"search.answer_bytes.caller", &out.api.search_answer_bytes_caller},
                            {"search.answer_bytes.index", &out.api.search_answer_bytes_index},
                            {"search.answer_bytes.node", &out.api.search_answer_bytes_node}}) {
    if (const auto given = settings.number(key, 1, std::numeric_limits<std::int64_t>::max())) *bound = static_cast<std::uint64_t>(*given);
    if (*bound < one)
      throw config::ConfigError(std::string(key) + " is " + std::to_string(*bound) + " bytes, less than one answer of a source of http.body_limit, " +
                                std::to_string(one));
  }
  out.http = dannan::supervise::listener_settings(settings, "http", http_default_port);
  if (out.http.address.empty()) out.http.address = "127.0.0.1";
  out.authentication = authentication_settings(settings);
  out.local_token = settings.toggle("auth.local_token").value_or(false);
  if (out.http.address != "127.0.0.1" && out.http.address != "::1" && out.http.address != "localhost") {
    const auto refuse = [&](const std::string& why) {
      throw config::ConfigError("http.listen.address is a loopback address (127.0.0.1, ::1 or localhost), not \"" + out.http.address + "\": " + why);
    };
    if (!out.authentication) refuse("with no authenticator (auth.plugin.path) the API is served to this machine only");
    if (!out.http.tls) refuse("without TLS (http.tls.certificate, http.tls.key) callers' passwords and tokens would cross the network in the clear");
  }
  if (out.http.tls && !out.http.tls->client_ca.empty()) throw config::ConfigError("http.tls.ca is not used yet: client certificates are not asked for");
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
  // Each object is placed on `copies` nodes. write_copies is a retention target, not a write quorum: a commit's claim barrier
  // (retain_data) claims each object on up to that many of the nodes holding it, first placing it again on ranked nodes that
  // lack it when fewer hold it. A write is acknowledged by its durability level, not by write_copies (Dagda, 0.8.6); Fintan
  // puts every object at persisted (fintan/store/dagda_store.cpp), so the copies beyond the first are owed and paid afterwards. A control claim
  // and a register space's merges, foundings and policy commits are sought on the same majority (Dagda's ruling, 2026-12-31).
  // Every member must run the same count: the exchange advertises it.
  const auto copies = copies_of(settings);
  out.store.replication = copies;
  out.store.write_copies = copies / 2 + 1;
  out.store.metadata_write_copies = out.store.write_copies;
  out.exchange.write_copies = out.store.write_copies;
  return out;
}

}  // namespace fintan::server

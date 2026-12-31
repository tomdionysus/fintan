//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// fintand's own settings, read by Dannan's node-program helper beside its cluster.*, log.* and node.*, each a flag
// (--storage-data-path), a variable (FINTAND_STORAGE_DATA_PATH) or a key in the file (FINTAND_CONFIG, else
// /etc/fintand/config.yaml):
//   storage.data.path, storage.data.limit, storage.data.reserve_free: the store's DATA directory, where segments and
//     documents' sources live, the most bytes it holds, and the free bytes its filesystem keeps. Path and limit are
//     required.
//   index.tick_ms: how often the indexes are ticked (pulled, flushed, merged, split), 10 to 10000, default 200.
//   store.deadline_ms: the bound on each call to the store, 100 to 600000, default 10000.
//   search.scatter_documents: the live documents from which an index of several shards is searched over the cluster's
//     nodes, not on the one asked alone (server/scatter.h), 1 to 1000000000000, default 1000000.
//   http.body_limit: the most bytes a request's body brings, and so the largest source a write brings (Elasticsearch's
//     http.max_content_length), 1024 to 2147483647, default 104857600 (100 MiB); past it, 413.
//   mget.answer_bytes.caller, mget.answer_bytes.index, mget.answer_bytes.node: the bytes of _mget answers being built
//     held per caller, per index and over the node, past which an _mget is refused whole, 429 (server/api.h); defaults
//     128, 256 and 512 MiB. Each must admit one answer of a source of http.body_limit (kAnswerFrame more).
//   search.answer_bytes.caller, search.answer_bytes.index, search.answer_bytes.node: the same for search answers, a
//     budget of their own: a _search's page, and an _msearch's pages until it is answered, past which the _search or
//     the whole _msearch is refused, 429; defaults and the least the same.
//   http.listen.address, http.listen.port: where the Elasticsearch API is served, default 127.0.0.1:9200 (port 0 for
//     any). An address that is not loopback needs both an authenticator (auth.plugin.path) and TLS, as callers'
//     passwords and tokens cross it.
//   http.tls.certificate, http.tls.key: the API's certificate chain (leaf first) and its key, PEM, ECDSA or Ed25519
//     (an RSA one is refused); given both, the API is served over TLS only, and reloaded on SIGHUP. http.tls.ca is
//     refused: client certificates are not asked for yet.
//   auth.plugin.path: the authenticator plugin's shared library (fintand/plugin/authenticator.h), an absolute path. None:
//     every caller may do everything, and the rest of auth.* is refused, as it would protect nothing.
//   auth.plugin.settings: the plugin's own settings, a map, from the file and secrets.yaml only, handed to it as YAML.
//   auth.deadline_ms: how long the plugin has to answer, 100 to 20000, default 10000: under the 30 s many
//     callers wait.
//   auth.administrators.scopes, auth.administrators.groups: who may do everything, the roles included.
//
// The Dagda store's state is "dagda" under the node's state directory, its key derived from the cluster key, heads on.
// Every refusal is a dannan::config::ConfigError naming the key, so a setting that cannot be used stops the start
// (exit 2).

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "dagda/node.h"
#include "dannan/config/config.h"
#include "dannan/node.h"
#include "dannan/supervise/node_program.h"
#include "server/access.h"
#include "server/api.h"
#include "server/scatter.h"

namespace fintan::server {

// The prefix of every variable: FINTAND_CLUSTER_KEY, FINTAND_CONFIG.
inline constexpr std::string_view settings_prefix = "FINTAND";
// The API's port when none is given: Elasticsearch's.
inline constexpr std::uint16_t http_default_port = 9200;
// The file read when none is named, if it exists.
inline constexpr const char* default_config = "/etc/fintand/config.yaml";

// How callers are authenticated, when they are.
struct AuthenticationSettings {
  std::string plugin;           // the library's path
  std::string plugin_settings;  // YAML text; empty when none are given
  std::chrono::milliseconds deadline{10000};
  Holders administrators;
};

// fintand's own settings, read.
struct ServerSettings {
  std::chrono::milliseconds tick{200};
  std::chrono::milliseconds deadline{10000};
  ScatterOptions scatter;
  dannan::supervise::ListenerSettings http;  // the address defaults to 127.0.0.1
  std::optional<AuthenticationSettings> authentication;
  // auth.local_token: callers on loopback authenticate with the token in <cluster.state>/local-token (design 9.2).
  bool local_token = false;
  ApiOptions api;  // its bounds on a body and on _mget answers and its copies (storage.copies) as given, the rest as ApiOptions has them
};

// Adds fintand's own settings to `reader`, beside the helper's.
void add_settings(dannan::config::Reader& reader);

// The reader the helper builds for fintand, every setting declared, variables read from `environment`: for tests,
// which read exactly what the node reads.
dannan::config::Reader program_reader(const dannan::config::Environment& environment);

// A node needs its state directory and the cluster key, from which the store's key is derived. Throws
// dannan::config::ConfigError naming what is missing.
void require_node(const dannan::config::Settings& settings, const dannan::NodeConfig& node);

// fintand's settings, checked. Throws dannan::config::ConfigError for a value that cannot be used.
ServerSettings server_settings(const dannan::config::Settings& settings);

// The Dagda node's options: its state, its key, its DATA backend and the copies kept (storage.copies). Throws dannan::config::ConfigError as
// require_node does, and without storage.data.path and storage.data.limit.
dagda::NodeOptions store_options(const dannan::config::Settings& settings, const dannan::NodeConfig& node);

}  // namespace fintan::server

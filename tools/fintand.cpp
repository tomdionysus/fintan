//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// fintand, the server: one node of it, a Dannan node with its Dagda store, every node the same. This is the
// composition root, the one place that names the concrete adapters, constructs them, wires them and stops them in
// reverse order. Its main is Dannan's node-program helper: the settings (cluster.*, log.*, node.* and fintand's own,
// server/settings.h; `fintand --help` lists them), the node, signals and the drain.
//
// The Dagda node is prepared before the Dannan node starts (its message types registered before the routes freeze)
// and opened once it has. Then the two register spaces are opened, fintand.indexes (the library's records and
// manifests) and fintand.documents (design 9.1), and the indexes and the document store are built over them, with the
// owners' leases in the scope "fintand". Every call to them runs on one thread of fintand's own, the worker, one at a
// time, as the library asks (docs/host-guide.md) and as Dagda's blocking forms need (no io thread); the tick runs there
// every index.tick_ms. A document's source is read under its index's mapping as it stands (server/index_mappings.h), kept
// in fintand.documents beside the documents. The Elasticsearch API (server/api.h) is served on http.listen.address and
// http.listen.port, over TLS when http.tls.certificate and http.tls.key are given (their files read again on SIGHUP) and
// plain HTTP otherwise (server/http_api.h): the HTTP server runs on the helper's io context and hands each request to the
// worker; the API is ticked after the indexes. New documents' ids are 20 base64url characters from the Suite's entropy.
//
// A large index is searched over the cluster's nodes, in rounds over Dannan's messages (server/scatter.h), from
// search.scatter_documents documents up; what another node asks of this one runs on the worker too.
//
// With auth.plugin.path, the authenticator plugin is loaded and started before anything else, and fintand does not start
// without it; every caller is then known by it, and may do what the stored roles and the administrators' setting allow.
// Without it every caller may do everything, and the address must be a loopback one.

#include <algorithm>
#include <array>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "dagda/context.h"
#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap.h"
#include "dagda/node.h"
#include "dagda/store/local_store_files.h"
#include "dannan/contract/time_source.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/encoding/base.h"
#include "dannan/http/server.h"
#include "dannan/identity/cluster_key.h"
#include "dannan/listen/certificates.h"
#include "dannan/listen/listener.h"
#include "dannan/storage/file_system.h"
#include "dannan/supervise/node_program.h"
#include "fintan/index/indexes.h"
#include "fintan/schema/document.h"
#include "fintan/store/dagda_store.h"
#include "fintan/store/store.h"
#include "fintan/version.h"
#include "server/access.h"
#include "server/api.h"
#include "server/cluster_uuid.h"
#include "server/document_store.h"
#include "server/http_api.h"
#include "server/index_mappings.h"
#include "server/mapping.h"
#include "server/node_owners.h"
#include "server/node_shards.h"
#include "server/owner_leases.h"
#include "server/plain_highlighter.h"
#include "server/plugin_authenticator.h"
#include "server/plugin_library.h"
#include "server/roles.h"
#include "server/scatter.h"
#include "server/settings.h"
#include "server/worker.h"

int main(int argc, char** argv) {
  using namespace fintan;

  // The process's ports, before anything that uses them, so they outlive every thread: the crypto Suite every signature,
  // seal, key exchange and random byte goes through (post-quantum, Dannan's StandardSuite), the file system and the
  // store's files. Dagda's wrap suite is lent from the same adapters.
  const dannan::crypto::openssl::StandardSuite crypto;
  const auto& suite = crypto.suite();
  dannan::storage::PosixFileSystem files;
  dagda::store::PosixLocalStoreFiles store_files;
  const dagda::domain::WrapSuite wrap{suite.exchange, suite.kdf, suite.frames, suite.entropy, suite.verifier, suite.hash};

  dannan::supervise::ProgramSpec spec;
  spec.name = "fintand";
  spec.prefix = std::string(server::settings_prefix);
  spec.version = std::string(kVersion);
  spec.default_config = server::default_config;
  spec.settings = [](dannan::config::Reader& reader) { server::add_settings(reader); };

  // Read and checked before any node is built, so a setting that cannot be used stops the start (exit 2), naming it.
  server::ServerSettings settings;
  dagda::NodeOptions store_options;
  std::size_t extent_size = 0;
  // The API's certificate, read with the settings, so one that cannot be served (RSA, or a key not the leaf's) stops
  // the start as a setting does, before any node is built.
  std::shared_ptr<dannan::listen::Certificates> certificates;
  std::filesystem::path key_file;
  spec.configure = [&](const dannan::config::Settings& read, dannan::NodeConfig& config) {
    server::require_node(read, config);
    key_file = read.path_of("cluster.key").value_or(std::filesystem::path{});
    settings = server::server_settings(read);
    store_options = server::store_options(read, config);
    extent_size = store_options.store.extent_size;
    if (settings.http.tls) {
      try {
        certificates = std::make_shared<dannan::listen::Certificates>(*settings.http.tls);
      } catch (const std::exception& failure) {
        throw dannan::config::ConfigError(std::string("http.tls.certificate and http.tls.key cannot be served: ") + failure.what());
      }
    }
  };
  // The steady clock the ticks and deadlines are measured by, and the wall clock the plugin checks tokens by, _cat tells
  // the time from and the store dates its files by.
  const dannan::contract::SteadyTimeSource steady_time;
  const dannan::contract::SystemWallClock wall_clock;
  std::unique_ptr<dagda::Node> dagda_node;
  spec.prepare = [&](dannan::Node& built) {
    server::register_forwarding(built.context().routes());
    server::register_shard_search(built.context().routes());
    store_options.wall = &wall_clock;
    store_options.files = &files;
    store_options.store_files = &store_files;
    // Domain v1's key, as Dagda 0.9.0 asks a root to make it: the cluster key file loaded as version 1 (SHA-256,
    // HKDF-SHA256), derived under Macha's label. The same bytes as before, so a store made under Dagda 0.8 opens; it moves
    // with Dagda's layout v20.
    const dannan::crypto::openssl::EvpHash sha256(dannan::crypto::algorithm::sha256);
    const auto v1 = dannan::identity::load_cluster_key(
        files, key_file, sha256, std::make_shared<const dannan::crypto::openssl::EvpHkdf>(dannan::crypto::algorithm::sha256), dannan::identity::cluster_key_v1);
    auto key = std::make_shared<const dagda::domain::StorageKey>(v1.derive(dagda::domain::storage_key_label_v1, 32));
    dagda_node = std::make_unique<dagda::Node>(built.context(), wrap, std::move(key), std::move(store_options), dagda::Node::OpenLater{});
  };

  // The worker: fintand's own thread, on which every call to the indexes and the document store runs.
  server::Worker worker;
  std::optional<boost::asio::steady_timer> timer;
  std::unique_ptr<store::DagdaObjects> objects;
  std::unique_ptr<store::DagdaRegisters> index_registers;
  std::unique_ptr<store::DagdaRegisters> document_registers;
  std::unique_ptr<store::DagdaLeases> owners;
  std::unique_ptr<server::OwnerLeases> leases;
  std::unique_ptr<server::IndexMappings> mappings;
  std::unique_ptr<server::Roles> roles;
  std::unique_ptr<server::DocumentStore> documents;
  std::unique_ptr<index::Indexes> indexes;
  // The engines a search may highlight with, by the type that names them; another is added here.
  const server::PlainHighlighter plain;
  // The other nodes' side of a write: theirs asked, and what they ask of this one.
  std::unique_ptr<server::NodeOwners> other_owners;
  // The other nodes' side of a large index's search, and the search itself.
  std::unique_ptr<server::NodeShards> other_shards;
  std::unique_ptr<server::Scatter> scatter;
  std::unique_ptr<server::Api> api;
  std::unique_ptr<server::ForwardedRequests> forwarded;
  std::unique_ptr<server::ShardQuestions> shard_questions;
  // The helper's io threads reach these until its context ends, after on_stop: there they are stopped, not destroyed.
  std::unique_ptr<server::PluginLibrary> plugin;
  std::unique_ptr<server::PluginAuthenticator> authenticator;
  std::unique_ptr<server::HttpApi> http_api;
  std::unique_ptr<dannan::listen::StreamListener> listener;
  std::unique_ptr<dannan::http::Server> http_server;

  const auto serve = [&](dannan::supervise::Program& program) {
    auto log = program.logger("fintand");
    // In reverse order of making, after the drain and before the node stops: the HTTP server and its listener stop; other
    // nodes' questions and requests are taken no more; the plugin stops and its library is closed; the worker stops (a tick or a request
    // under way finishes, one still queued is dropped). A request the drain left may lose its connection before its answer
    // is written. Then the HTTP server, the listener, the handlers of other nodes' questions and requests, the API, the
    // scattered search, its way to the other nodes and the API's to the other owners, the indexes, the document store, the
    // roles, the mappings, the leases, the register spaces' adapters and the objects', then the store.
    program.on_stop([&] {
      if (http_server) http_server->stop();
      if (listener) listener->stop();
      if (shard_questions) shard_questions->stop();
      if (forwarded) forwarded->stop();
      if (authenticator) authenticator->stop();
      if (plugin) plugin->close();
      worker.stop();
      timer.reset();
      http_server.reset();
      listener.reset();
      certificates.reset();
      shard_questions.reset();
      forwarded.reset();
      api.reset();
      scatter.reset();
      other_shards.reset();
      other_owners.reset();
      indexes.reset();
      documents.reset();
      roles.reset();
      mappings.reset();
      leases.reset();
      owners.reset();
      document_registers.reset();
      index_registers.reset();
      objects.reset();
      if (dagda_node) dagda_node->stop();
      dagda_node.reset();
    });

    if (settings.authentication) {
      const auto& given = *settings.authentication;
      plugin = std::make_unique<server::PluginLibrary>(given.plugin);
      if (const auto why = plugin->open(); !why.empty()) throw std::runtime_error(why);
      authenticator = std::make_unique<server::PluginAuthenticator>(
          plugin->entry(), given.plugin_settings,
          server::PluginAuthenticator::Host{
              .time = steady_time, .wall = wall_clock, .executor = program.io().get_executor(), .log = program.logger("auth"), .deadline = given.deadline});
      if (const auto why = authenticator->start(); !why.empty()) throw std::runtime_error(why);
      if (given.administrators.scopes.empty() && given.administrators.groups.empty())
        log.warn("auth.administrators names nobody, so no caller can read or change the roles");
    }

    // The store, opened on this thread (the helper's, not an io thread).
    dagda_node->open_store();
    auto& dagda = dagda_node->context();
    dagda.require_version(dagda::context_version);
    log.info("the store is open");

    const auto open = [&](const std::string& name) {
      const auto opened = dagda.registers().open(name, dagda::Context::Registers::defaults(), settings.deadline);
      if (!opened.opened) throw std::runtime_error("the register space " + name + " did not open: " + opened.why);
      return opened.space;
    };
    const auto index_space = open("fintand.indexes");
    const auto document_space = open("fintand.documents");

    objects = std::make_unique<store::DagdaObjects>(dagda, settings.deadline, extent_size, program.io().get_executor());
    index_registers = std::make_unique<store::DagdaRegisters>(dagda, index_space, settings.deadline, worker.executor());
    document_registers = std::make_unique<store::DagdaRegisters>(dagda, document_space, settings.deadline, worker.executor());
    owners = std::make_unique<store::DagdaLeases>(dagda, "fintand", settings.deadline);
    leases = std::make_unique<server::OwnerLeases>(*owners);
    mappings = std::make_unique<server::IndexMappings>(*document_registers);
    roles = std::make_unique<server::Roles>(*document_registers);
    // A source is read under its index's mapping as it stands; an index with none kept reads under the empty mapping.
    const auto decode = [&](std::string_view index, std::string_view source) -> schema::Document {
      return server::read_source(source, mappings->get(index).value_or(server::Mapping{}));
    };
    // A write is told to the indexes on the worker, where it was made.
    const auto changed = [&](std::string_view index) { indexes->changed(index); };
    documents = std::make_unique<server::DocumentStore>(*objects, *document_registers, *owners, decode, changed);
    indexes = std::make_unique<index::Indexes>(*objects, *index_registers, *leases, *documents);
    // A new document's id: 15 bytes from the Suite's entropy, 20 base64url characters, as Elasticsearch's are.
    const auto new_id = [&] {
      std::array<std::uint8_t, 15> bytes{};
      suite.entropy.fill(bytes);
      return dannan::encoding::base64url(bytes);
    };
    server::ApiOptions api_options = settings.api;
    // The cluster's UUID (server/cluster_uuid.h): made from 16 bytes of the Suite's entropy by the first node, read by the others;
    // while another node is making it, asked again a moment later, for at most 30 s.
    const auto new_uuid = [&] {
      std::array<std::uint8_t, 16> held{};
      suite.entropy.fill(held);
      return server::uuid_from(held);
    };
    for (int tries = 0;; ++tries) {
      if (auto uuid = server::cluster_uuid(*index_registers, *owners, new_uuid)) {
        api_options.cluster_uuid = std::move(*uuid);
        break;
      }
      if (tries == 300) throw std::runtime_error("another node held the lease of the cluster's UUID for 30 s");
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    // A write for another node's index goes to it over the node's messages, and is waited for longer than a refresh is.
    other_owners = std::make_unique<server::NodeOwners>(program.node().context(), dagda, "fintand",
                                                        std::chrono::milliseconds(api_options.refresh_wait_ms) + std::chrono::seconds(15), worker.executor());
    other_shards = std::make_unique<server::NodeShards>(program.node().context(), worker.executor());
    scatter = std::make_unique<server::Scatter>(*indexes, *other_shards, *other_owners, steady_time, settings.scatter);
    api = std::make_unique<server::Api>(
        *indexes, *documents, *mappings, *roles, *other_owners, *scatter, server::Highlighters{.engines = {{"plain", &plain}}, .fallback = "plain"}, new_id,
        [&](std::function<void()> job) { worker.post(std::move(job)); }, wall_clock, steady_time, api_options);
    forwarded = std::make_unique<server::ForwardedRequests>(
        program.node().context(), [&](std::function<void()> job) { worker.post(std::move(job)); },
        [&](const server::ApiRequest& request, std::function<void(server::ApiReply)> respond) { api->handle(request, std::move(respond)); });
    shard_questions =
        std::make_unique<server::ShardQuestions>(program.node().context(), [&](std::function<void()> job) { worker.post(std::move(job)); }, *indexes);

    // The tick, every index.tick_ms on the worker; what it could not do is logged, and tried again at the next.
    timer.emplace(worker.executor());
    const auto tick = [&, log](const auto& again) -> void {
      timer->expires_after(settings.tick);
      timer->async_wait([&, log, again](const boost::system::error_code& error) {
        if (error) return;
        try {
          const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(steady_time.now().time_since_epoch()).count();
          const auto report = indexes->tick(static_cast<std::int64_t>(now));
          for (const auto& name : report.unavailable) log.debug("the index " + name + " could not be written: its store or source did not answer");
          for (const auto& name : report.unreadable) log.error("the index " + name + " has a record or manifest not of its format");
          for (const auto& refused : report.refused) log.warn("the index " + refused.index + " refused the document " + refused.id + ": " + refused.why);
          api->tick(static_cast<std::int64_t>(now));
        } catch (const std::exception& failure) {
          log.error(std::string("a tick failed: ") + failure.what());
        }
        again(again);
      });
    };
    worker.post([tick] { tick(tick); });
    worker.start();
    log.info("the indexes are served from the spaces fintand.indexes and fintand.documents");

    // The Elasticsearch API on the helper's io context, over TLS when given its certificate; every request is handed to
    // the worker, where its caller's access is worked out.
    std::optional<server::Authentication> authentication;
    if (authenticator) {
      authentication.emplace(server::Authentication{*authenticator, [&](const server::Principal& principal) {
                                                      return server::access_of(principal, roles->granted(), settings.authentication->administrators);
                                                    }});
    }
    // A body brings at most the largest source the API's bounds on answers admit.
    server::HttpApiOptions http_api_options;
    http_api_options.body_limit = api_options.document_bytes;
    http_api =
        std::make_unique<server::HttpApi>(*api, std::move(authentication), [&](std::function<void()> job) { worker.post(std::move(job)); }, http_api_options);
    dannan::http::Router router;
    http_api->add_routes(router);
    dannan::http::ServerOptions http_options;
    http_options.default_headers.set(server::kProductHeader, server::kProduct);
    http_options.error_body = server::core_error;
    http_options.time = &steady_time;
    if (certificates) {
      program.on_reload([&, log] {
        try {
          certificates->reload();
          log.info("the API's certificate was read again");
        } catch (const std::exception& failure) {
          log.error(std::string("the API's certificate could not be read again, the one before is kept: ") + failure.what());
        }
      });
    }
    // Post-quantum first; X25519 and the operator's ECDSA or Ed25519 certificate each under its relaxation, WARNed at
    // every connection that uses it (Tom, 2026-12-25).
    auto tuning = server::http_tls_tuning(suite.tls, settings.http_groups, settings.http_certificate, program.logger("tls"));
    listener = std::make_unique<dannan::listen::StreamListener>(
        program.io(), server::http_listener(settings.http.address, settings.http.port, certificates, std::move(tuning)), &steady_time);
    http_server =
        std::make_unique<dannan::http::Server>(program.io().get_executor(), std::move(http_options), std::move(router), nullptr, program.logger("http"));
    http_server->serve(*listener);
    // A stop takes no new request and waits for those under way, as long as node.drain_ms.
    program.on_drain([&](dannan::contract::Deadline, std::function<void()> done) { http_server->stop(std::move(done)); });
    log.info(std::string("the Elasticsearch API is served over ") + (certificates ? "HTTPS" : "HTTP") + " on " + settings.http.address + ":" +
             std::to_string(listener->port()));
  };
  return dannan::supervise::run_node_program(argc, argv, suite, std::move(spec), serve);
}

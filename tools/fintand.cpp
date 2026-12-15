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
// in fintand.documents beside the documents. Nothing is served over HTTP yet: the API's adapter is step 9c's next part.

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "dagda/context.h"
#include "dagda/node.h"
#include "dannan/contract/time_source.h"
#include "dannan/supervise/node_program.h"
#include "fintan/index/indexes.h"
#include "fintan/schema/document.h"
#include "fintan/store/dagda_store.h"
#include "fintan/store/store.h"
#include "fintan/version.h"
#include "server/document_store.h"
#include "server/index_mappings.h"
#include "server/mapping.h"
#include "server/owner_leases.h"
#include "server/settings.h"

int main(int argc, char** argv) {
  using namespace fintan;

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
  spec.configure = [&](const dannan::config::Settings& read, dannan::NodeConfig& config) {
    server::require_node(read, config);
    settings = server::server_settings(read);
    store_options = server::store_options(read, config);
    extent_size = store_options.store.extent_size;
  };
  std::unique_ptr<dagda::Node> dagda_node;
  spec.prepare = [&](dannan::Node& built) { dagda_node = std::make_unique<dagda::Node>(built.context(), std::move(store_options), dagda::Node::OpenLater{}); };

  // The steady clock the ticks are measured by.
  const dannan::contract::SteadyTimeSource steady_time;
  // The worker: fintand's own thread, on which every call to the indexes and the document store runs.
  boost::asio::io_context work;
  std::optional<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> keep;
  std::thread worker;
  std::optional<boost::asio::steady_timer> timer;
  std::unique_ptr<store::DagdaObjects> objects;
  std::unique_ptr<store::DagdaRegisters> index_registers;
  std::unique_ptr<store::DagdaRegisters> document_registers;
  std::unique_ptr<store::DagdaLeases> owners;
  std::unique_ptr<server::OwnerLeases> leases;
  std::unique_ptr<server::IndexMappings> mappings;
  std::unique_ptr<server::DocumentStore> documents;
  std::unique_ptr<index::Indexes> indexes;

  const auto serve = [&](dannan::supervise::Program& program) {
    auto log = program.logger("fintand");
    // In reverse order of making, before the node stops: the worker (a tick under way finishes), then the indexes, the
    // document store, the mappings, the leases, the register spaces' adapters and the objects', then the store.
    program.on_stop([&] {
      work.stop();
      if (worker.joinable()) worker.join();
      timer.reset();
      keep.reset();
      indexes.reset();
      documents.reset();
      mappings.reset();
      leases.reset();
      owners.reset();
      document_registers.reset();
      index_registers.reset();
      objects.reset();
      if (dagda_node) dagda_node->stop();
      dagda_node.reset();
    });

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

    objects = std::make_unique<store::DagdaObjects>(dagda, settings.deadline, extent_size);
    index_registers = std::make_unique<store::DagdaRegisters>(dagda, index_space, settings.deadline, work.get_executor());
    document_registers = std::make_unique<store::DagdaRegisters>(dagda, document_space, settings.deadline, work.get_executor());
    owners = std::make_unique<store::DagdaLeases>(dagda, "fintand", settings.deadline);
    leases = std::make_unique<server::OwnerLeases>(*owners);
    mappings = std::make_unique<server::IndexMappings>(*document_registers);
    // A source is read under its index's mapping as it stands; an index with none kept reads under the empty mapping.
    const auto decode = [&](std::string_view index, std::string_view source) -> schema::Document {
      return server::read_source(source, mappings->get(index).value_or(server::Mapping{}));
    };
    // A write is told to the indexes on the worker, where it was made.
    const auto changed = [&](std::string_view index) { indexes->changed(index); };
    documents = std::make_unique<server::DocumentStore>(*objects, *document_registers, *owners, decode, changed);
    indexes = std::make_unique<index::Indexes>(*objects, *index_registers, *leases, *documents);

    // The tick, every index.tick_ms on the worker; what it could not do is logged, and tried again at the next.
    timer.emplace(work);
    keep.emplace(work.get_executor());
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
        } catch (const std::exception& failure) {
          log.error(std::string("a tick failed: ") + failure.what());
        }
        again(again);
      });
    };
    boost::asio::post(work, [tick] { tick(tick); });
    worker = std::thread([&] { work.run(); });
    log.info("the indexes are served from the spaces fintand.indexes and fintand.documents");
  };
  return dannan::supervise::run_node_program(argc, argv, std::move(spec), serve);
}

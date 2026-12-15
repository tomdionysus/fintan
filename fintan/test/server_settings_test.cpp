//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// fintand's own settings (server/settings.h), read as the node-program helper reads them: the node needs its state
// and the cluster key; the store's DATA directory is required; the tick and the store's deadline are bounded.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "server/settings.h"

namespace fintan::server {
namespace {

namespace config = dannan::config;

// No variables: the test process's environment never leaks into a read.
class NoEnvironment : public config::Environment {
 public:
  std::optional<std::string> get(const std::string&) const override { return std::nullopt; }
};

const NoEnvironment no_environment;

config::Settings read(const std::vector<std::string>& arguments) {
  auto reader = program_reader(no_environment);
  reader.default_path.clear();
  return reader.read(arguments);
}

dannan::NodeConfig a_node() {
  dannan::NodeConfig node;
  node.state_path = "/var/lib/fintand";
  return node;
}

std::vector<std::string> with(std::vector<std::string> more) {
  std::vector<std::string> out{"--cluster-key", std::string(64, 'a')};
  out.insert(out.end(), more.begin(), more.end());
  return out;
}

TEST(ServerSettings, ANodeNeedsItsStateAndTheClusterKey) {
  EXPECT_THROW(require_node(read({}), a_node()), config::ConfigError);
  EXPECT_THROW(require_node(read(with({})), dannan::NodeConfig{}), config::ConfigError);
  EXPECT_NO_THROW(require_node(read(with({})), a_node()));
}

TEST(ServerSettings, TheStoresDataDirectoryIsRequired) {
  EXPECT_THROW((void)store_options(read(with({})), a_node()), config::ConfigError);
  EXPECT_THROW((void)store_options(read(with({"--storage-data-path", "/srv/fintand"})), a_node()), config::ConfigError);
  const auto options =
      store_options(read(with({"--storage-data-path", "/srv/fintand", "--storage-data-limit", "1000000", "--storage-data-reserve-free", "5000"})), a_node());
  ASSERT_EQ(options.pool.backends.size(), 1u);
  EXPECT_EQ(options.pool.backends[0].path, std::filesystem::path("/srv/fintand"));
  EXPECT_EQ(options.pool.backends[0].limit, 1000000u);
  EXPECT_EQ(options.state, std::filesystem::path("/var/lib/fintand/dagda"));
  EXPECT_TRUE(options.heads);
  EXPECT_TRUE(options.key);
}

TEST(ServerSettings, TheTickAndTheDeadlineAreBounded) {
  const auto defaults = server_settings(read(with({})));
  EXPECT_EQ(defaults.tick, std::chrono::milliseconds(200));
  EXPECT_EQ(defaults.deadline, std::chrono::milliseconds(10000));
  const auto given = server_settings(read(with({"--index-tick-ms", "50", "--store-deadline-ms", "2000"})));
  EXPECT_EQ(given.tick, std::chrono::milliseconds(50));
  EXPECT_EQ(given.deadline, std::chrono::milliseconds(2000));
  EXPECT_THROW((void)server_settings(read(with({"--index-tick-ms", "9"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--index-tick-ms", "10001"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--store-deadline-ms", "99"}))), config::ConfigError);
}

TEST(ServerSettings, TheApiIsServedOnLoopbackOnly) {
  const auto defaults = server_settings(read(with({})));
  EXPECT_EQ(defaults.http.address, "127.0.0.1");
  EXPECT_EQ(defaults.http.port, 9200);
  EXPECT_FALSE(defaults.http.tls);
  const auto given = server_settings(read(with({"--http-listen-address", "::1", "--http-listen-port", "0"})));
  EXPECT_EQ(given.http.address, "::1");
  EXPECT_EQ(given.http.port, 0);
  EXPECT_THROW((void)server_settings(read(with({"--http-listen-address", "0.0.0.0"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--http-listen-address", "10.0.0.1"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--http-listen-port", "65536"}))), config::ConfigError);
}

TEST(ServerSettings, TheApiIsServedOverTlsGivenACertificateAndItsKey) {
  const auto tls = server_settings(read(with({"--http-tls-certificate", "/etc/fintand/chain.pem", "--http-tls-key", "/etc/fintand/key.pem"})));
  ASSERT_TRUE(tls.http.tls);
  EXPECT_EQ(tls.http.tls->chain, std::filesystem::path("/etc/fintand/chain.pem"));
  EXPECT_EQ(tls.http.tls->key, std::filesystem::path("/etc/fintand/key.pem"));
  EXPECT_THROW((void)server_settings(read(with({"--http-tls-certificate", "/etc/fintand/chain.pem"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with(
                   {"--http-tls-certificate", "/etc/fintand/chain.pem", "--http-tls-key", "/etc/fintand/key.pem", "--http-tls-ca", "/etc/fintand/ca.pem"}))),
               config::ConfigError);
  EXPECT_THROW((void)server_settings(read(
                   with({"--http-tls-certificate", "/etc/fintand/chain.pem", "--http-tls-key", "/etc/fintand/key.pem", "--http-listen-address", "0.0.0.0"}))),
               config::ConfigError);
}

}  // namespace
}  // namespace fintan::server

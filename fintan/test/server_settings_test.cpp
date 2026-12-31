//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// fintand's own settings (server/settings.h), read as the node-program helper reads them: the node needs its state
// and the cluster key; the store's DATA directory is required; the tick and the store's deadline are bounded; and the
// API leaves loopback only with both an authenticator and TLS.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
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

// As read from a file holding `text`.
config::Settings read_file(const std::string& text, std::vector<std::string> more = {}) {
  const auto path = std::filesystem::path(testing::TempDir()) / (std::string(testing::UnitTest::GetInstance()->current_test_info()->name()) + ".yaml");
  std::ofstream(path) << text;
  more.insert(more.begin(), {"--config", path.string()});
  const auto settings = read(more);
  std::filesystem::remove(path);
  return settings;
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

TEST(ServerSettings, ThreeCopiesAreKeptOrAsManyAsGivenAndAMajorityIsSought) {
  const auto data = std::vector<std::string>{"--storage-data-path", "/srv/fintand", "--storage-data-limit", "1000000"};
  const auto given = [&](std::vector<std::string> more) {
    more.insert(more.begin(), data.begin(), data.end());
    return store_options(read(with(more)), a_node());
  };
  const auto defaults = given({});
  EXPECT_EQ(defaults.store.replication, 3u);
  EXPECT_EQ(defaults.store.write_copies, 2u);
  EXPECT_EQ(defaults.store.metadata_write_copies, 2u);
  EXPECT_EQ(defaults.exchange.write_copies, 2u);
  const auto one = given({"--storage-copies", "1"});
  EXPECT_EQ(one.store.replication, 1u);
  EXPECT_EQ(one.store.write_copies, 1u);
  EXPECT_EQ(one.store.metadata_write_copies, 1u);
  EXPECT_EQ(one.exchange.write_copies, 1u);
  const auto five = given({"--storage-copies", "5"});
  EXPECT_EQ(five.store.replication, 5u);
  EXPECT_EQ(five.store.write_copies, 3u);
  EXPECT_EQ(five.store.metadata_write_copies, 3u);
  EXPECT_EQ(five.exchange.write_copies, 3u);
  const auto four = given({"--storage-copies", "4"});
  EXPECT_EQ(four.store.write_copies, 3u);
  EXPECT_THROW((void)given({"--storage-copies", "0"}), config::ConfigError);
  EXPECT_THROW((void)given({"--storage-copies", "17"}), config::ConfigError);
  // Health counts the members that host data against the same R.
  EXPECT_EQ(server_settings(read(with(data))).api.copies, 3u);
  EXPECT_EQ(server_settings(read(with({"--storage-copies", "5"}))).api.copies, 5u);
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

TEST(ServerSettings, TheBodyAndAnMgetsAnswersAreBoundedAsGiven) {
  const auto defaults = server_settings(read(with({}))).api;
  EXPECT_EQ(defaults.document_bytes, std::uint64_t{100} << 20);
  EXPECT_EQ(defaults.answer_bytes_caller, std::uint64_t{128} << 20);
  EXPECT_EQ(defaults.answer_bytes_index, std::uint64_t{256} << 20);
  EXPECT_EQ(defaults.answer_bytes_node, std::uint64_t{512} << 20);
  const auto given = server_settings(read(with({"--http-body-limit", "10000", "--mget-answer-bytes-caller", "20000", "--mget-answer-bytes-index", "30000",
                                                "--mget-answer-bytes-node", "40000"})))
                         .api;
  EXPECT_EQ(given.document_bytes, 10000u);
  EXPECT_EQ(given.answer_bytes_caller, 20000u);
  EXPECT_EQ(given.answer_bytes_index, 30000u);
  EXPECT_EQ(given.answer_bytes_node, 40000u);
  EXPECT_THROW((void)server_settings(read(with({"--http-body-limit", "1023"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--http-body-limit", "2147483648"}))), config::ConfigError);
  // Each bound admits one answer of the largest body's source, or the node does not start.
  const auto one = 10000 + kAnswerFrame;
  for (const auto* flag : {"--mget-answer-bytes-caller", "--mget-answer-bytes-index", "--mget-answer-bytes-node"}) {
    EXPECT_THROW((void)server_settings(read(with({"--http-body-limit", "10000", flag, std::to_string(one - 1)}))), config::ConfigError) << flag;
    EXPECT_NO_THROW((void)server_settings(read(with({"--http-body-limit", "10000", flag, std::to_string(one)})))) << flag;
  }
  EXPECT_THROW((void)server_settings(read(with({"--mget-answer-bytes-node", "1000"}))), config::ConfigError);
}

TEST(ServerSettings, ASearchsAnswersAreBoundedAsGiven) {
  const auto defaults = server_settings(read(with({}))).api;
  EXPECT_EQ(defaults.search_answer_bytes_caller, std::uint64_t{128} << 20);
  EXPECT_EQ(defaults.search_answer_bytes_index, std::uint64_t{256} << 20);
  EXPECT_EQ(defaults.search_answer_bytes_node, std::uint64_t{512} << 20);
  const auto given =
      server_settings(
          read(with({"--search-answer-bytes-caller", "200000000", "--search-answer-bytes-index", "300000000", "--search-answer-bytes-node", "400000000"})))
          .api;
  EXPECT_EQ(given.search_answer_bytes_caller, 200000000u);
  EXPECT_EQ(given.search_answer_bytes_index, 300000000u);
  EXPECT_EQ(given.search_answer_bytes_node, 400000000u);
  const auto one = 10000 + kAnswerFrame;
  for (const auto* flag : {"--search-answer-bytes-caller", "--search-answer-bytes-index", "--search-answer-bytes-node"}) {
    EXPECT_THROW((void)server_settings(read(with({"--http-body-limit", "10000", flag, std::to_string(one - 1)}))), config::ConfigError) << flag;
    EXPECT_NO_THROW((void)server_settings(read(with({"--http-body-limit", "10000", flag, std::to_string(one)})))) << flag;
  }
}

TEST(ServerSettings, AnIndexIsScatteredFromAMillionDocumentsOrAsGiven) {
  EXPECT_EQ(server_settings(read(with({}))).scatter.documents, 1000000u);
  EXPECT_EQ(server_settings(read(with({"--search-scatter-documents", "5000"}))).scatter.documents, 5000u);
  EXPECT_THROW((void)server_settings(read(with({"--search-scatter-documents", "0"}))), config::ConfigError);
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

const std::vector<std::string> kPlugin{"--auth-plugin-path", "/usr/lib/fintand/auth.so"};

std::vector<std::string> with_plugin(std::vector<std::string> more) {
  more.insert(more.begin(), kPlugin.begin(), kPlugin.end());
  return with(std::move(more));
}

TEST(ServerSettings, AuthenticationIsThePluginItsDeadlineAndTheAdministrators) {
  EXPECT_FALSE(server_settings(read(with({}))).authentication);
  const auto defaults = server_settings(read(with_plugin({}))).authentication;
  ASSERT_TRUE(defaults);
  EXPECT_EQ(defaults->plugin, "/usr/lib/fintand/auth.so");
  EXPECT_EQ(defaults->plugin_settings, "");
  EXPECT_EQ(defaults->deadline, std::chrono::milliseconds(10000));
  EXPECT_TRUE(defaults->administrators.scopes.empty());
  EXPECT_TRUE(defaults->administrators.groups.empty());
  const auto given = server_settings(read(with_plugin({"--auth-deadline-ms", "3000", "--auth-administrators-scopes", "search.admin",
                                                       "--auth-administrators-groups", "ops", "--auth-administrators-groups", "sre"})))
                         .authentication;
  ASSERT_TRUE(given);
  EXPECT_EQ(given->deadline, std::chrono::milliseconds(3000));
  EXPECT_EQ(given->administrators.scopes, (std::set<std::string>{"search.admin"}));
  EXPECT_EQ(given->administrators.groups, (std::set<std::string>{"ops", "sre"}));
  EXPECT_THROW((void)server_settings(read(with_plugin({"--auth-deadline-ms", "99"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with_plugin({"--auth-deadline-ms", "20001"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--auth-plugin-path", "auth.so"}))), config::ConfigError);
}

TEST(ServerSettings, ThePluginsOwnSettingsReachItAsYaml) {
  const auto given =
      server_settings(read_file("auth:\n  plugin:\n    path: /p.so\n    settings:\n      url: https://lugh\n      scopes: [a, b]\n")).authentication;
  ASSERT_TRUE(given);
  const auto own = YAML::Load(given->plugin_settings);
  EXPECT_EQ(own["url"].as<std::string>(), "https://lugh");
  EXPECT_EQ(own["scopes"][1].as<std::string>(), "b");
  EXPECT_EQ(own.size(), 2u);
  EXPECT_THROW((void)server_settings(read_file("auth:\n  plugin:\n    path: /p.so\n    settings: text\n")), config::ConfigError);
}

TEST(ServerSettings, AuthenticationSettingsWithNoPluginAreRefused) {
  EXPECT_THROW((void)server_settings(read(with({"--auth-deadline-ms", "3000"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--auth-administrators-scopes", "search.admin"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--auth-administrators-groups", "ops"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read_file("auth:\n  plugin:\n    settings:\n      url: https://lugh\n")), config::ConfigError);
}

// A local node's token (design 9.2): off unless asked for, given alone or beside the plugin, and never a reason to
// leave loopback.
TEST(ServerSettings, ALocalNodesTokenIsAskedForByAuthLocalToken) {
  EXPECT_FALSE(server_settings(read(with({}))).local_token);
  EXPECT_TRUE(server_settings(read(with({"--auth-local-token", "true"}))).local_token);
  EXPECT_FALSE(server_settings(read(with({"--auth-local-token", "false"}))).local_token);
  EXPECT_TRUE(server_settings(read_file("auth:\n  local_token: true\n", with({}))).local_token);
  const auto both = server_settings(read(with_plugin({"--auth-local-token", "yes"})));
  EXPECT_TRUE(both.local_token);
  EXPECT_TRUE(both.authentication);
  EXPECT_THROW((void)server_settings(read(with({"--auth-local-token", "maybe"}))), config::ConfigError);
  EXPECT_THROW((void)server_settings(read(with({"--auth-local-token", "true", "--http-listen-address", "0.0.0.0", "--http-tls-certificate",
                                                "/etc/fintand/chain.pem", "--http-tls-key", "/etc/fintand/key.pem"}))),
               config::ConfigError);
}

TEST(ServerSettings, AnAddressOffLoopbackNeedsAnAuthenticatorAndTls) {
  const std::vector<std::string> tls{"--http-tls-certificate", "/etc/fintand/chain.pem", "--http-tls-key", "/etc/fintand/key.pem"};
  std::vector<std::string> both{"--http-listen-address", "0.0.0.0"};
  EXPECT_THROW((void)server_settings(read(with_plugin(both))), config::ConfigError);
  both.insert(both.end(), tls.begin(), tls.end());
  EXPECT_THROW((void)server_settings(read(with(both))), config::ConfigError);
  EXPECT_EQ(server_settings(read(with_plugin(both))).http.address, "0.0.0.0");
  EXPECT_NO_THROW((void)server_settings(read(with_plugin({}))));  // loopback, in the clear
}

}  // namespace
}  // namespace fintan::server

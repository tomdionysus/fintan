//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "source_tree.h"

#ifndef FINTAN_SOURCE_DIR
#error "FINTAN_SOURCE_DIR must name the source tree"
#endif

// Inversion of control, enforced. Outside the composition root and the adapters, nothing names a clock, the
// environment, a thread, a process or a file write, a concrete adapter or sink, or a lock that is not Dannan's. As
// Anghammarad's, from Lugh's node_ioc_check_test.cpp, itself from T.O.M.S's ioc-acceptance; a rule from the first
// commit, so any hit fails. The library and the server (server/, tools/) and its plugins are checked; the tests and fuzz targets are not the service.

using fintan::test::strip_comments;

namespace {

struct Pattern {
  std::string name;
  // Plain text every match contains: only a line holding one goes to the regex, which is slow, and which stays the
  // judge.
  std::vector<std::string> needles;
  std::regex regex;
  // A line the pattern must catch, so a pattern that has stopped matching anything, or whose needles miss what its
  // regex catches, fails here rather than passing everything.
  std::string example;

  bool matches(const std::string& line) const {
    const auto holds = [&](const std::string& needle) { return line.find(needle) != std::string::npos; };
    return std::any_of(needles.begin(), needles.end(), holds) && std::regex_search(line, regex);
  }
};

std::vector<Pattern> patterns() {
  return {
      // A clock's now(), not a member of ours that happens to be called now.
      {"::now()", {"::now()"}, std::regex(R"(\b(?:\w+_clock|Clock)::now\(\))"), "auto t = std::chrono::system_clock::now();"},
      {"std::time(", {"std::time("}, std::regex(R"(std::time\()"), "const auto t = std::time(nullptr);"},
      {"getenv", {"getenv"}, std::regex(R"(\bgetenv\b)"), "const char* home = std::getenv(\"HOME\");"},
      {"gethostname", {"gethostname"}, std::regex(R"(\bgethostname\b)"), "gethostname(name, sizeof name);"},
      {"thread", {"thread"}, std::regex(R"(std::j?thread\b|\bthread_pool\b)"), "std::thread worker([] {});"},
      {"fork/exec/popen",
       {"fork", "exec", "popen", "posix_spawn", "system"},
       std::regex(R"(\b(?:fork|vfork|execv\w*|execl\w*|popen|posix_spawn\w*|system)\s*\()"),
       "if (fork() == 0) {"},
      {"file write",
       {"ofstream", "fopen", "filesystem::"},
       std::regex(
           R"(std::ofstream\b|\bfopen\s*\(|std::filesystem::(?:rename|remove|remove_all|create_directories|create_directory|copy|copy_file|permissions)\b)"),
       "std::filesystem::remove_all(path);"},
      {"randomness",
       {"RAND_bytes", "random_device", "random_bytes"},
       std::regex(R"(\bRAND_bytes\b|std::random_device\b|\brandom_bytes\s*\()"),
       "const auto drawn = dannan::identity::random_bytes(15);"},
      // A POSIX call on a file, at global scope: ::open, ::write, ::rename and the rest.
      {"POSIX file call",
       {"::open", "::creat", "::write", "::unlink", "::rename", "::link", "::mkdir", "::fsync", "::ftruncate"},
       std::regex(R"((?:^|[^\w.>:])::(?:open|creat|write|unlink|rename|link|mkdir|fsync|ftruncate)\s*\()"),
       "const auto put = ::write(fd, data, size);"},
      {"terminal", {"isatty", "tcgetattr", "tcsetattr"}, std::regex(R"(\b(?:isatty|tcgetattr|tcsetattr)\b)"), "if (::isatty(1) == 1) {"},
      {"shared library",
       {"dlopen", "dlmopen", "dlsym", "dlclose"},
       std::regex(R"(\b(?:dlopen|dlmopen|dlsym|dlclose)\s*\()"),
       "void* handle = dlopen(path, RTLD_NOW);"},
      // The process's own memory: locking, mapping and limits.
      {"process memory",
       {"CRYPTO_secure_malloc_init", "mlock", "mmap", "setrlimit"},
       std::regex(R"(\bCRYPTO_secure_malloc_init\b|\bmlock(?:all)?\b|\bmmap\b|\bsetrlimit\b)"),
       "setrlimit(RLIMIT_CORE, &none);"},
      // The concrete adapters and sinks, by name: everything else takes the port.
      {"concrete adapter",
       {"System", "ConsoleSink", "JsonSink", "console_sink"},
       std::regex(R"(\bSystem(?:Files|Console|Resolver|Processes)\b|\b(?:ConsoleSink|JsonSink|console_sink)\b)"),
       "auto files = std::make_shared<SystemFiles>(pool);"},
      // Dannan's clocks and environment are the process's: only the composition root reaches for them.
      {"Dannan clock or environment",
       {"SteadyTimeSource", "SystemWallClock", "steady_time_source", "system_wall_clock", "process_environment"},
       std::regex(R"(\b(?:SteadyTimeSource|SystemWallClock|steady_time_source|system_wall_clock|process_environment)\b)"),
       "const auto& wall = dannan::contract::system_wall_clock();"},
      // Dannan's and Dagda's concrete ports (Dannan 0.15.0: crypto, files and the environment behind ports): only the root makes them.
      {"Dannan or Dagda concrete port",
       {"StandardSuite", "EvpHash", "EvpHkdf", "PosixFileSystem", "PosixLocalStoreFiles", "ProcessEnvironment"},
       std::regex(R"(\b(?:StandardSuite|Evp[A-Z]\w*|PosixFileSystem|PosixLocalStoreFiles|ProcessEnvironment)\b)"),
       "const dannan::crypto::openssl::StandardSuite crypto;"},
      // Every lock is one of Dannan's (dannan/contract/thread_safety.h), so the thread-safety analysis sees every one.
      {"unchecked lock",
       {"std::mutex", "std::shared_mutex", "std::recursive_mutex", "std::lock_guard", "std::unique_lock", "std::scoped_lock", "std::shared_lock"},
       std::regex(R"(std::(?:mutex|shared_mutex|recursive_mutex|lock_guard|unique_lock|scoped_lock|shared_lock)\b)"),
       "std::lock_guard<std::mutex> lock(_mutex);"},
  };
}

// Exempt from every pattern: the composition root, and the adapters, whose job is to be the one place that names the
// real thing. Add each adapter here in the commit that writes it.
const std::set<std::string> kAdapters = {
    "tools/fintand.cpp",               // the server's composition root
    "fintan/store/dagda_store.h",      // the store's ports over Dagda
    "fintan/store/dagda_store.cpp",    // the store's ports over Dagda
    "plugins/auth_lugh/key_file.cpp",  // the Lugh plugin's own key, from its file
    "plugins/auth_lugh/ldaps_directory.h",
    "plugins/auth_lugh/ldaps_directory.cpp",  // Lugh over LDAPS
    "plugins/auth_lugh/plugin.cpp",           // the Lugh plugin's root: its thread, over the host's clocks
    "server/http_api.h",                      // the Elasticsearch API over Dannan's HTTP server
    "server/http_api.cpp",                    // the Elasticsearch API over Dannan's HTTP server
    "server/node_owners.h",                   // the indexes' other owners, over Dannan's messages and Dagda's leases
    "server/node_owners.cpp",                 // the indexes' other owners, over Dannan's messages and Dagda's leases
    "server/node_shards.h",                   // the other nodes as searchers of shards, over Dannan's messages
    "server/node_shards.cpp",                 // the other nodes as searchers of shards, over Dannan's messages
    "server/plugin_library.cpp",              // the authenticator plugin's shared library, over dlopen
    "server/worker.h",                        // the thread every call to the library runs on
    "server/worker.cpp",                      // the thread every call to the library runs on
    "tools/ucd_gen.cpp",                      // the build tool that writes the Unicode tables, its own root
    "tools/fintan_measure.cpp",               // the measurement tool, its own root over the in-memory store
};

const Pattern& named(const std::vector<Pattern>& all, const std::string& name) {
  return *std::find_if(all.begin(), all.end(), [&](const Pattern& p) { return p.name == name; });
}

}  // namespace

TEST(IocCheck, EveryPatternCatchesWhatItForbids) {
  for (const auto& pattern : patterns()) EXPECT_TRUE(pattern.matches(pattern.example)) << pattern.name;
}

TEST(IocCheck, OursAreNotTheirs) {
  // A member called now(), a namespace-qualified call, and a word that only contains one.
  const auto all = patterns();
  EXPECT_FALSE(named(all, "::now()").matches("const auto t = _time.now();"));
  EXPECT_FALSE(named(all, "POSIX file call").matches("socket.write(buffer);"));
  EXPECT_FALSE(named(all, "POSIX file call").matches("boost::asio::write(stream, buffer);"));
  EXPECT_FALSE(named(all, "unchecked lock").matches("dannan::contract::Lock lock(_mutex);"));
  EXPECT_FALSE(named(all, "fork/exec/popen").matches("const auto ecosystem = 1;"));
}

TEST(IocCheck, CommentsAreNotSearched) {
  EXPECT_EQ(strip_comments("a; // getenv\nb;"), "a; \nb;");
  EXPECT_EQ(strip_comments("a; /* getenv\n fork() */ b;"), "a; \n b;");
  EXPECT_EQ(strip_comments("auto s = \"// not a comment\";"), "auto s = \"// not a comment\";");
  EXPECT_EQ(strip_comments("auto s = \"a \\\" // b\"; // c"), "auto s = \"a \\\" // b\"; ");
}

TEST(IocCheck, NothingOutsideTheCompositionRootAndTheAdapters) {
  const std::filesystem::path root(FINTAN_SOURCE_DIR);
  const auto sources = fintan::test::service_sources(root, {"fintan", "server", "tools", "plugins"});
  // The tree is young: the version source and the root. Raise this as it grows, so a moved tree is noticed.
  ASSERT_GE(sources.size(), 2u) << "the source tree was not found at " << root;
  for (const auto& adapter : kAdapters) EXPECT_TRUE(std::filesystem::exists(root / adapter)) << adapter << " is listed as an adapter and does not exist";

  const auto all = patterns();
  std::vector<std::string> hits;
  for (const auto& relative : sources) {
    if (kAdapters.count(relative) != 0) continue;
    std::istringstream lines(strip_comments(fintan::test::read_file(root / relative)));
    std::string line;
    for (int number = 1; std::getline(lines, line); ++number) {
      for (const auto& pattern : all) {
        if (pattern.matches(line)) hits.push_back(relative + ":" + std::to_string(number) + ": " + pattern.name + ": " + line);
      }
    }
  }
  std::string report;
  for (const auto& hit : hits) report += hit + "\n";
  EXPECT_TRUE(hits.empty()) << "outside the composition root (tools/fintand.cpp) and the adapters, nothing may name these:\n" << report;
}

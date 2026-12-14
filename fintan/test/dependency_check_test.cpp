//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "source_tree.h"

#ifndef FINTAN_SOURCE_DIR
#error "FINTAN_SOURCE_DIR must name the source tree"
#endif

// What the library may depend on, enforced (the design, sections 1 and 9). The library links Dannan and Dagda only,
// so a host takes nothing else with it: its sources include Fintan's own headers, Dannan's, Dagda's and the standard
// library's, and nothing of the server's or of any authenticator's. Lugh is a plugin of the server's, a shared library
// loaded at run time: its headers are included in plugins/auth_lugh/ alone, so fintand never links Lugh.

using fintan::test::strip_comments;

namespace {

// The header an #include line names, or nothing for any other line.
std::optional<std::string> included(const std::string& line) {
  const std::regex include(R"(^\s*#\s*include\s*[<"]([^>"]+)[>"])");
  std::smatch match;
  if (!std::regex_search(line, match, include)) return std::nullopt;
  return match[1].str();
}

// The standard library's headers have no directory and no extension: <cstdint>, <string_view>.
bool standard(const std::string& header) {
  return !header.empty() && std::all_of(header.begin(), header.end(), [](char c) { return std::islower(static_cast<unsigned char>(c)) != 0 || c == '_'; });
}

bool library_may_include(const std::string& header) {
  for (const auto* prefix : {"fintan/", "dannan/", "dagda/"}) {
    if (header.rfind(prefix, 0) == 0) return true;
  }
  return standard(header);
}

bool names_lugh(const std::string& header) { return header.rfind("lugh/", 0) == 0; }

// The one place Lugh's headers may be included: the Lugh plugin, built only when Lugh's package is found.
bool in_lugh_plugin(const std::string& path) { return path.rfind("plugins/auth_lugh/", 0) == 0; }

// Every include of the given sources that fails the rule, as "path:line: header".
template <typename Rule>
std::vector<std::string> breaches(const std::filesystem::path& root, const std::vector<std::string>& sources, Rule allowed) {
  std::vector<std::string> out;
  for (const auto& relative : sources) {
    std::istringstream lines(strip_comments(fintan::test::read_file(root / relative)));
    std::string line;
    for (int number = 1; std::getline(lines, line); ++number) {
      const auto header = included(line);
      if (header && !allowed(relative, *header)) out.push_back(relative + ":" + std::to_string(number) + ": " + *header);
    }
  }
  return out;
}

std::string report(const std::vector<std::string>& hits) {
  std::string out;
  for (const auto& hit : hits) out += hit + "\n";
  return out;
}

}  // namespace

TEST(DependencyCheck, ReadsWhatAnIncludeNames) {
  EXPECT_EQ(included("#include \"fintan/version.h\""), "fintan/version.h");
  EXPECT_EQ(included("#include <string_view>"), "string_view");
  EXPECT_EQ(included("  #  include <lugh/client.h>"), "lugh/client.h");
  EXPECT_EQ(included("const char* s = \"#include <x>\";"), std::nullopt);
}

TEST(DependencyCheck, TheLibrarysRuleKeepsItsStackAndRefusesTheRest) {
  EXPECT_TRUE(library_may_include("fintan/version.h"));
  EXPECT_TRUE(library_may_include("dannan/version.h"));
  EXPECT_TRUE(library_may_include("dagda/context.h"));
  EXPECT_TRUE(library_may_include("cstdint"));
  EXPECT_TRUE(library_may_include("string_view"));
  EXPECT_FALSE(library_may_include("lugh/client.h"));
  EXPECT_FALSE(library_may_include("fintand/server.h"));
  EXPECT_FALSE(library_may_include("boost/asio.hpp"));
  EXPECT_FALSE(library_may_include("openssl/evp.h"));
  EXPECT_FALSE(library_may_include("stdio.h"));
  EXPECT_FALSE(library_may_include("version.h"));
}

TEST(DependencyCheck, TheLibraryIncludesOnlyItselfDannanDagdaAndTheStandardLibrary) {
  const std::filesystem::path root(FINTAN_SOURCE_DIR);
  const auto sources = fintan::test::service_sources(root, {"fintan"});
  ASSERT_GE(sources.size(), 1u) << "the source tree was not found at " << root;
  const auto hits = breaches(root, sources, [](const std::string&, const std::string& header) { return library_may_include(header); });
  EXPECT_TRUE(hits.empty()) << "the library includes only fintan/, dannan/, dagda/ and the standard library:\n" << report(hits);
}

TEST(DependencyCheck, OnlyTheLughPluginIncludesLugh) {
  const std::filesystem::path root(FINTAN_SOURCE_DIR);
  // The plugins are checked once they exist: a plugin other than Lugh's may not include Lugh either.
  std::vector<std::string> tops = {"fintan", "server", "tools"};
  if (std::filesystem::exists(root / "plugins")) tops.push_back("plugins");
  const auto sources = fintan::test::service_sources(root, tops);
  const auto hits = breaches(root, sources, [](const std::string& path, const std::string& header) { return !names_lugh(header) || in_lugh_plugin(path); });
  EXPECT_TRUE(hits.empty()) << "Lugh's headers are included in plugins/auth_lugh/ alone:\n" << report(hits);
}

TEST(DependencyCheck, TheLughPluginIsKnownByItsPath) {
  EXPECT_TRUE(in_lugh_plugin("plugins/auth_lugh/plugin.cpp"));
  EXPECT_FALSE(in_lugh_plugin("tools/fintand.cpp"));
  EXPECT_FALSE(in_lugh_plugin("plugins/auth_other/plugin.cpp"));
}

TEST(DependencyCheck, TheLibraryLinksNoAuthenticator) {
  // The library's target is defined in fintan/CMakeLists.txt; Lugh is found and linked by the server's alone.
  std::string text = fintan::test::read_file(std::filesystem::path(FINTAN_SOURCE_DIR) / "fintan" / "CMakeLists.txt");
  ASSERT_FALSE(text.empty());
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::istringstream lines(text);
  std::string line;
  std::vector<std::string> hits;
  for (int number = 1; std::getline(lines, line); ++number) {
    if (line.rfind("#", 0) != 0 && line.find("lugh") != std::string::npos) hits.push_back("fintan/CMakeLists.txt:" + std::to_string(number) + ": " + line);
  }
  EXPECT_TRUE(hits.empty()) << report(hits);
}

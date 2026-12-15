//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <atomic>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "dannan/test/fixtures/recording_sink.h"
#include "dannan/test/fixtures/stepped_time.h"
#include "server/plugin_authenticator.h"
#include "server/plugin_library.h"

#if !defined(FINTAN_TEST_PLUGIN) || !defined(FINTAN_TEST_NOT_A_PLUGIN)
#error "FINTAN_TEST_PLUGIN and FINTAN_TEST_NOT_A_PLUGIN must name the test plugins"
#endif

// The authenticator plugin's boundary, through the real loader and a plugin written in C
// (plugin/test_authenticator_plugin.c). Time is stepped, never slept.

namespace fintan::server {
namespace {

using namespace std::chrono_literals;
using dannan::status::LogLevel;

struct Fixture {
  // The clocks before the io context, whose queued waits unwatch them as it goes.
  dannan::test::SteppedTime time;
  dannan::test::SteppedWall wall;
  boost::asio::io_context io;
  std::shared_ptr<dannan::test::RecordingSink> sink = std::make_shared<dannan::test::RecordingSink>();
  PluginLibrary library{FINTAN_TEST_PLUGIN};
  std::unique_ptr<PluginAuthenticator> plugin;

  std::string start(std::string settings = "") {
    EXPECT_EQ(library.open(), "");
    plugin = std::make_unique<PluginAuthenticator>(library.entry(), std::move(settings),
                                                   PluginAuthenticator::Host{time, wall, io.get_executor(), {sink, "authenticator"}, 5s});
    return plugin->start();
  }

  void run() {
    io.restart();
    io.poll();
  }

  // Every answer the request gets, filled as they come.
  std::shared_ptr<std::vector<Identity>> ask(Credentials credentials) {
    auto got = std::make_shared<std::vector<Identity>>();
    plugin->authenticate(credentials, [got](Identity identity) { got->push_back(std::move(identity)); });
    run();
    return got;
  }
  std::shared_ptr<std::vector<Identity>> basic(std::string user, std::string password = "x") {
    return ask({Credentials::Kind::basic, std::move(user), std::move(password)});
  }
  std::string token_subject(std::string token) {
    const auto got = ask({Credentials::Kind::bearer, "", std::move(token)});
    return got->size() == 1 && got->front().verdict == Verdict::accepted ? got->front().principal.subject : "(not accepted)";
  }
};

TEST(ServerPluginAuthenticator, ThePluginSaysWhoCredentialsName) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto right = f.basic("alice", "right");
  ASSERT_EQ(right->size(), 1u);
  EXPECT_EQ(right->front().verdict, Verdict::accepted);
  EXPECT_EQ(right->front().principal.subject, "sub-alice");
  EXPECT_EQ(right->front().principal.scopes.size(), 2u);
  EXPECT_EQ(right->front().principal.groups.size(), 1u);
  const auto wrong = f.basic("alice", "wrong");
  ASSERT_EQ(wrong->size(), 1u);
  EXPECT_EQ(wrong->front().verdict, Verdict::refused);
  EXPECT_EQ(wrong->front().principal.subject, "");
  EXPECT_EQ(f.token_subject("ok"), "sub-token");
  EXPECT_EQ(f.token_subject("other"), "(not accepted)");
}

TEST(ServerPluginAuthenticator, ThePluginIsGivenClocksSettingsAndTheDeadline) {
  Fixture f;
  ASSERT_EQ(f.start("url: ldaps://directory"), "");
  EXPECT_EQ(f.token_subject("settings"), "url: ldaps://directory");
  EXPECT_EQ(f.token_subject("deadline"), "5000");
  EXPECT_EQ(f.token_subject("wall"), std::to_string(f.wall.unix_ms()));
  EXPECT_EQ(f.token_subject("steady"), std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(f.time.now().time_since_epoch()).count()));
}

TEST(ServerPluginAuthenticator, ASilentPluginIsUnavailableAtTheDeadline) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto got = f.basic("never");
  f.time.advance(4999ms);
  f.run();
  EXPECT_TRUE(got->empty());
  f.time.advance(1ms);
  f.run();
  ASSERT_EQ(got->size(), 1u);
  EXPECT_EQ(got->front().verdict, Verdict::unavailable);
  EXPECT_EQ(f.sink->count(LogLevel::warn, "within its deadline"), 1u);
}

TEST(ServerPluginAuthenticator, AnAnswerMayComeAfterTheCheckReturns) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto held = f.basic("hold");
  EXPECT_TRUE(held->empty());
  f.basic("flush");
  ASSERT_EQ(held->size(), 1u);
  EXPECT_EQ(held->front().principal.subject, "sub-held");
}

TEST(ServerPluginAuthenticator, ALateAnswerIsIgnored) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto held = f.basic("hold");
  f.time.advance(5s);
  f.run();
  f.basic("flush");
  ASSERT_EQ(held->size(), 1u);
  EXPECT_EQ(held->front().verdict, Verdict::unavailable);
}

TEST(ServerPluginAuthenticator, ASecondOrUnknownAnswerIsIgnored) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto twice = f.basic("twice");
  const auto unknown = f.basic("unknown");
  // The answered requests' deadlines went with them.
  f.time.advance(10s);
  f.run();
  ASSERT_EQ(twice->size(), 1u);
  EXPECT_EQ(twice->front().verdict, Verdict::accepted);
  ASSERT_EQ(unknown->size(), 1u);
  EXPECT_EQ(unknown->front().verdict, Verdict::refused);
  EXPECT_EQ(f.sink->count(LogLevel::debug, "which is not open"), 2u);
  EXPECT_EQ(f.sink->count(LogLevel::warn, "within its deadline"), 0u);
}

TEST(ServerPluginAuthenticator, AnAnswerThatCannotBeReadIsUnavailable) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  for (const auto* user : {"verdict", "nosubject", "nullsubject", "nullscopes", "emptygroup", "manygroups", "nullanswer"}) {
    const auto got = f.basic(user);
    ASSERT_EQ(got->size(), 1u) << user;
    EXPECT_EQ(got->front().verdict, Verdict::unavailable) << user;
    EXPECT_EQ(got->front().principal.subject, "") << user;
  }
  EXPECT_EQ(f.sink->count(LogLevel::warn, "could not be read"), 7u);
}

TEST(ServerPluginAuthenticator, WhyThePluginCouldNotCheckIsLogged) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto got = f.basic("down");
  ASSERT_EQ(got->size(), 1u);
  EXPECT_EQ(got->front().verdict, Verdict::unavailable);
  EXPECT_EQ(f.sink->count(LogLevel::warn, "the directory is down"), 1u);
}

TEST(ServerPluginAuthenticator, APluginThatCannotBeUsedIsRefusedAtStart) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"refuse", "did not start"}, {"version", "ABI version is 2"}, {"missing", "no check_basic"}, {"nameless", "name"}};
  for (const auto& [settings, why] : cases) {
    Fixture f;
    EXPECT_NE(f.start(settings).find(why), std::string::npos) << settings;
    // It serves nobody.
    const auto got = f.basic("alice", "right");
    ASSERT_EQ(got->size(), 1u) << settings;
    EXPECT_EQ(got->front().verdict, Verdict::unavailable) << settings;
  }
}

TEST(ServerPluginAuthenticator, StoppingAnswersWhatIsOpen) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  const auto open = f.basic("never");
  f.plugin->stop();
  f.plugin->stop();
  f.run();
  ASSERT_EQ(open->size(), 1u);
  EXPECT_EQ(open->front().verdict, Verdict::unavailable);
  EXPECT_EQ(f.sink->count(LogLevel::info, "the test plugin stopped"), 1u);
  const auto after = f.basic("alice", "right");
  ASSERT_EQ(after->size(), 1u);
  EXPECT_EQ(after->front().verdict, Verdict::unavailable);
  EXPECT_NE(f.plugin->start(), "");
}

TEST(ServerPluginAuthenticator, RequestsFromManyThreadsAreEachAnsweredOnceAcrossAStop) {
  Fixture f;
  ASSERT_EQ(f.start(), "");
  constexpr int kThreads = 4;
  constexpr int kEach = 500;
  std::vector<std::atomic<int>> answers(kThreads * kEach);
  std::atomic<int> asked{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        auto& count = answers[static_cast<std::size_t>(t * kEach + i)];
        f.plugin->authenticate({Credentials::Kind::bearer, "", "ok"}, [&count](const Identity&) { ++count; });
        ++asked;
      }
    });
  }
  while (asked < kEach) std::this_thread::yield();
  f.plugin->stop();
  for (auto& thread : threads) thread.join();
  f.run();
  for (const auto& count : answers) EXPECT_EQ(count, 1);
}

TEST(ServerPluginLibrary, SaysWhyALibraryCannotBeUsed) {
  PluginLibrary missing("/nonexistent/plugin.so");
  EXPECT_NE(missing.open().find("could not be loaded"), std::string::npos);
  EXPECT_EQ(missing.entry(), nullptr);
  PluginLibrary other(FINTAN_TEST_NOT_A_PLUGIN);
  EXPECT_NE(other.open().find(FINTAND_AUTHENTICATOR_PLUGIN_ENTRY), std::string::npos);
  EXPECT_EQ(other.entry(), nullptr);
}

TEST(ServerPluginLibrary, ClosingForgetsTheEntry) {
  PluginLibrary library(FINTAN_TEST_PLUGIN);
  ASSERT_EQ(library.open(), "");
  EXPECT_NE(library.entry(), nullptr);
  EXPECT_NE(library.open(), "");
  library.close();
  library.close();
  EXPECT_EQ(library.entry(), nullptr);
}

}  // namespace
}  // namespace fintan::server

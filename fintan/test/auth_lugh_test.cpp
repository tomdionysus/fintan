//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/json.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "dannan/contract/time_source.h"
#include "dannan/test/fixtures/recording_sink.h"
#include "dannan/test/fixtures/stepped_time.h"
#include "lugh/client/testing.h"
#include "plugins/auth_lugh/settings.h"
#include "plugins/auth_lugh/token_check.h"
#include "server/plugin_authenticator.h"
#include "server/plugin_library.h"

#ifndef FINTAN_LUGH_PLUGIN
#error "FINTAN_LUGH_PLUGIN must name the Lugh plugin"
#endif

// The Lugh authenticator plugin (design 9.3): its parts over a fake HTTPS and tokens signed as Lugh signs them, then the
// built library through fintand's own loader.

namespace fintan::auth_lugh {
namespace {

using namespace std::chrono_literals;
using dannan::identity::SigningAlgorithm;
using dannan::identity::SigningKey;
using Verdict = Answer::Verdict;
namespace fake = lugh::client::testing;

constexpr std::uint64_t kNow = 1'800'000'000;
const std::string kIssuer = "https://lugh.example";
const std::string kOther = "https://other.example";

std::string why_not(const std::string& yaml) {
  const auto read = read_settings(yaml);
  const auto* why = std::get_if<std::string>(&read);
  return why != nullptr ? *why : "(read)";
}

TEST(AuthLughSettings, IssuersAnAudienceAndRoots) {
  const auto read = read_settings("issuers: [https://a.example, 'https://b.example:8443']\naudience: fintan\nca: /etc/ca.pem\n");
  const auto* settings = std::get_if<Settings>(&read);
  ASSERT_NE(settings, nullptr);
  EXPECT_EQ(settings->issuers, (std::vector<std::string>{"https://a.example", "https://b.example:8443"}));
  EXPECT_EQ(settings->audience, "fintan");
  EXPECT_EQ(settings->ca, "/etc/ca.pem");
}

TEST(AuthLughSettings, WhatCannotBeUsedIsRefusedWithItsReason) {
  const std::string good = "issuers: [https://a.example]\naudience: fintan\n";
  EXPECT_EQ(why_not(good), "(read)");
  EXPECT_NE(why_not("").find("are a map"), std::string::npos);
  EXPECT_NE(why_not("audience: fintan").find("issuers is required"), std::string::npos);
  EXPECT_NE(why_not("issuers: []\naudience: fintan").find("issuers is required"), std::string::npos);
  EXPECT_NE(why_not("issuers: https://a.example\naudience: fintan").find("is a list"), std::string::npos);
  EXPECT_NE(why_not("issuers: ['http://a.example']\naudience: fintan").find("https URL"), std::string::npos);
  EXPECT_NE(why_not("issuers: [https://a.example, https://a.example]\naudience: fintan").find("twice"), std::string::npos);
  EXPECT_NE(why_not("issuers: [https://a.example]").find("audience is required"), std::string::npos);
  EXPECT_NE(why_not("issuers: [https://a.example]\naudience: ''").find("audience is empty"), std::string::npos);
  EXPECT_NE(why_not(good + "audiense: x").find("no setting \"audiense\""), std::string::npos);
  EXPECT_NE(why_not(good + "ca: [a]").find("cannot be read"), std::string::npos);
  EXPECT_NE(why_not("{").find("cannot be read"), std::string::npos);
}

struct Fixture {
  dannan::test::SteppedTime time;
  dannan::test::SteppedWall wall{kNow * 1000};
  boost::asio::io_context io;
  fake::FakeHttps https;
  SigningKey key = SigningKey::generate(SigningAlgorithm::ed25519);
  lugh::client::RelyingParty tokens{https, io.get_executor(), {.issuers = {kIssuer, kOther}, .audience = "fintan", .ca_path = {}, .keys = {}}, time, wall};

  // Only the first issuer answers.
  void serve() {
    https.answer(kIssuer + "/.well-known/openid-configuration", 200, {{"issuer", kIssuer}, {"jwks_uri", kIssuer + "/jwks"}});
    https.answer(kIssuer + "/jwks", 200, fake::jwks(key, "k1"));
  }
  void run() {
    tokens.start();
    for (int i = 0; i < 20; ++i) {
      io.restart();
      io.run_for(1ms);
    }
  }
  static boost::json::object claims(const std::string& issuer = kIssuer) {
    return {{"iss", issuer},     {"sub", "user-1"}, {"aud", "fintan"}, {"client_id", "app"},
            {"exp", kNow + 300}, {"iat", kNow},     {"jti", "j1"},     {"scope", "search logs"}};
  }
  Answer check(const boost::json::object& with, const std::string& kid = "k1") { return check_token(tokens, fake::sign_access_token(key, kid, with)); }
};

TEST(AuthLughToken, AGoodTokenGivesItsSubjectAndScopes) {
  Fixture f;
  f.serve();
  f.run();
  const auto got = f.check(Fixture::claims());
  EXPECT_EQ(got.verdict, Verdict::accepted) << got.why;
  EXPECT_EQ(got.subject, "user-1");
  EXPECT_EQ(got.scopes, (std::vector<std::string>{"search", "logs"}));
  EXPECT_TRUE(got.groups.empty());
}

TEST(AuthLughToken, ATokenNotForFintanOrNotInTimeOrNotSignedByItsIssuerIsRefused) {
  Fixture f;
  f.serve();
  f.run();
  auto audience = Fixture::claims();
  audience["aud"] = "another";
  EXPECT_EQ(f.check(audience).verdict, Verdict::refused);
  auto late = Fixture::claims();
  late["exp"] = kNow - 120;
  EXPECT_EQ(f.check(late).verdict, Verdict::refused);
  EXPECT_EQ(f.check(Fixture::claims(), "k2").verdict, Verdict::refused);
  EXPECT_EQ(f.check(Fixture::claims("https://unknown.example")).verdict, Verdict::refused);
  const auto forger = SigningKey::generate(SigningAlgorithm::ed25519);
  const auto forged = check_token(f.tokens, fake::sign_access_token(forger, "k1", Fixture::claims()));
  EXPECT_EQ(forged.verdict, Verdict::refused);
  EXPECT_TRUE(forged.subject.empty());
  EXPECT_TRUE(forged.scopes.empty());
  for (const auto* junk : {"junk", "a.b", "a.b.c", "..", "a.!!.c", "a.e30.c"}) EXPECT_EQ(check_token(f.tokens, junk).verdict, Verdict::refused) << junk;
}

TEST(AuthLughToken, ATokenBoundToAKeyOrCertificateIsRefused) {
  Fixture f;
  f.serve();
  f.run();
  for (const auto* binding : {"jkt", "x5t#S256"}) {
    auto bound = Fixture::claims();
    bound["cnf"] = boost::json::object{{binding, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"}};
    const auto got = f.check(bound);
    EXPECT_EQ(got.verdict, Verdict::refused) << binding;
    EXPECT_NE(got.why.find("bound to"), std::string::npos) << got.why;
  }
}

TEST(AuthLughToken, UntilItsIssuersKeysComeATokenIsUnavailableAndOthersAreStillRefused) {
  Fixture f;
  f.serve();
  f.run();
  const auto waiting = f.check(Fixture::claims(kOther));
  EXPECT_EQ(waiting.verdict, Verdict::unavailable);
  EXPECT_NE(waiting.why.find(kOther), std::string::npos) << waiting.why;
  EXPECT_EQ(check_token(f.tokens, "junk").verdict, Verdict::refused);
  EXPECT_EQ(f.check(Fixture::claims(), "k2").verdict, Verdict::refused);
}

struct Loaded {
  dannan::contract::SteadyTimeSource time;
  dannan::contract::SystemWallClock wall;
  boost::asio::io_context io;
  std::shared_ptr<dannan::test::RecordingSink> sink = std::make_shared<dannan::test::RecordingSink>();
  server::PluginLibrary library{FINTAN_LUGH_PLUGIN};
  std::unique_ptr<server::PluginAuthenticator> plugin;

  std::string start(const std::string& settings) {
    EXPECT_EQ(library.open(), "");
    plugin = std::make_unique<server::PluginAuthenticator>(library.entry(), settings,
                                                           server::PluginAuthenticator::Host{time, wall, io.get_executor(), {sink, "authenticator"}, 5s});
    return plugin->start();
  }
  server::Verdict ask(const server::Credentials& credentials) {
    auto out = server::Verdict::accepted;
    plugin->authenticate(credentials, [&](server::Identity identity) { out = identity.verdict; });
    io.restart();
    io.poll();
    return out;
  }
};

TEST(AuthLughPlugin, TheLibraryLoadsAnswersAndStops) {
  Loaded f;
  // Nothing listens there, so no keys come.
  ASSERT_EQ(f.start("issuers: ['https://127.0.0.1:1']\naudience: fintan"), "");
  const auto key = SigningKey::generate(SigningAlgorithm::ed25519);
  const auto token = fake::sign_access_token(key, "k1", Fixture::claims("https://127.0.0.1:1"));
  EXPECT_EQ(f.ask({server::Credentials::Kind::bearer, "", token}), server::Verdict::unavailable);
  EXPECT_EQ(f.ask({server::Credentials::Kind::bearer, "", "junk"}), server::Verdict::refused);
  EXPECT_EQ(f.ask({server::Credentials::Kind::basic, "alice", "x"}), server::Verdict::refused);
  f.plugin->stop();
}

TEST(AuthLughPlugin, SettingsItCannotUseStopItStartingAndSayWhy) {
  using dannan::status::LogLevel;
  Loaded unnamed;
  EXPECT_NE(unnamed.start("issuers: [https://a.example]"), "");
  EXPECT_EQ(unnamed.sink->count(LogLevel::error, "audience is required"), 1u);
  Loaded roots;
  EXPECT_NE(roots.start("issuers: [https://a.example]\naudience: fintan\nca: /nonexistent/ca.pem"), "");
  EXPECT_EQ(roots.sink->count(LogLevel::error, "/nonexistent/ca.pem"), 1u);
}

}  // namespace
}  // namespace fintan::auth_lugh
